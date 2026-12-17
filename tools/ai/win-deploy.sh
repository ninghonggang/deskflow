#!/usr/bin/env bash
# One-shot Windows build + deploy for the Deskflow fork (run on the Mac dev machine).
#
#   1. push current branch to the fork
#   2. trigger GitHub Actions "Build Windows (clipboard images)"
#   3. wait for the run of the pushed commit and fail if it fails
#   4. download the artifact, upload it together with the deploy script to Windows
#   5. run deploy-final.ps1 on Windows and verify DEPLOY_OK / connected / hashes
#
# Usage:
#   bash tools/ai/win-deploy.sh            # push + build + deploy
#   bash tools/ai/win-deploy.sh --build-only   # push + build + download only
#   DESKFLOW_WIN_PASS=... bash tools/ai/win-deploy.sh   # override Windows password
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
eval "$(bash "$ROOT/tools/ai/resolve-win-host.sh")"
REPO="${DESKFLOW_GH_REPO:-ninghonggang/deskflow}"
BRANCH="${DESKFLOW_BRANCH:-feature/clipboard-images}"
WORKFLOW="${DESKFLOW_WORKFLOW:-Build Windows (clipboard images)}"
GIT_REMOTE="${DESKFLOW_GIT_REMOTE:-ninghonggang}"
WIN_HOST="${DESKFLOW_WIN_HOST}"
WIN_USER="${DESKFLOW_WIN_USER:-nhg}"
WIN_PASS="${DESKFLOW_WIN_PASS:-nhg211981}"

BUILD_ONLY=0
for arg in "$@"; do
  case "$arg" in
    --build-only) BUILD_ONLY=1 ;;
    -h|--help) sed -n '2,16p' "$0"; exit 0 ;;
    *) echo "unknown arg: $arg" >&2; exit 2 ;;
  esac
done

log() { printf '[%s] %s\n' "$(date +%H:%M:%S)" "$*"; }
die() { printf '[%s] ERROR: %s\n' "$(date +%H:%M:%S)" "$*" >&2; exit 1; }

for t in git gh jq sshpass ssh scp unzip curl; do
  command -v "$t" >/dev/null 2>&1 || die "missing local tool: $t"
done
gh auth status >/dev/null 2>&1 || die "gh is not logged in (run: gh auth login)"
[ -x /usr/local/bin/sshpass ] || [ -x "$(command -v sshpass)" ] || die "sshpass missing"

cd "$ROOT"
log "Windows deploy target: $WIN_USER@$WIN_HOST (override: DESKFLOW_WIN_HOST)"

HEAD_SHA="$(git rev-parse HEAD)"
CUR_BRANCH="$(git rev-parse --abbrev-ref HEAD)"
[ "$CUR_BRANCH" = "$BRANCH" ] || die "current branch is '$CUR_BRANCH', expected '$BRANCH'"
if [ -n "$(git status --porcelain -- src)" ]; then
  die "uncommitted changes under src/ — commit them before deploying (CI builds the pushed commit)"
fi
log "branch=$CUR_BRANCH head=$HEAD_SHA"

if ! lsof -nP -iTCP:24800 -sTCP:LISTEN >/dev/null 2>&1; then
  log "Mac is not listening on 24800 — trying tools/ai/mac-start.sh"
  if bash "$ROOT/tools/ai/mac-start.sh"; then
    log "Mac server is up"
  else
    log "WARNING: Mac server still down; deploy may finish with NO_CONNECTION until you start Deskflow-TIS from Dock or re-run mac-start.sh"
  fi
fi

log "pushing to $GIT_REMOTE/$BRANCH"
git push "$GIT_REMOTE" "$BRANCH"

log "triggering workflow: $WORKFLOW"
gh workflow run "$WORKFLOW" --repo "$REPO" --ref "$BRANCH"

RUN_ID=""
for _ in $(seq 1 30); do
  sleep 2
  RUN_ID="$(gh run list --repo "$REPO" --workflow "$WORKFLOW" --branch "$BRANCH" --limit 20 \
    --json databaseId,headSha,createdAt \
    | jq -r --arg sha "$HEAD_SHA" '[.[] | select(.headSha==$sha)] | sort_by(.createdAt) | last | .databaseId // empty')"
  [ -n "$RUN_ID" ] && break
done
[ -n "$RUN_ID" ] || die "no workflow run found for $HEAD_SHA"
log "run $RUN_ID — waiting for build (typically 5–9 min)"

WATCH_LOG="$(mktemp "${TMPDIR:-/tmp}/deskflow-ci-watch.XXXXXX")"
STATUS="$(gh run view "$RUN_ID" --repo "$REPO" --json status --jq '.status' 2>/dev/null || echo "")"
if [ "$STATUS" != "completed" ]; then
  gh run watch "$RUN_ID" --repo "$REPO" --exit-status >"$WATCH_LOG" 2>&1 || true
fi
CONCLUSION="$(gh run view "$RUN_ID" --repo "$REPO" --json conclusion --jq '.conclusion' 2>/dev/null || echo "")"
if [ "$CONCLUSION" != "success" ]; then
  tail -40 "$WATCH_LOG" 2>/dev/null || true
  log "failed job logs:"
  gh run view "$RUN_ID" --repo "$REPO" --log-failed 2>&1 | tail -100 || true
  die "CI run $RUN_ID did not succeed (conclusion=$CONCLUSION)"
fi
log "CI build succeeded"

ART_JSON="$(gh api "repos/$REPO/actions/runs/$RUN_ID/artifacts" --jq '.artifacts[0] | "\(.id) \(.size_in_bytes) \(.name)"')"
[ -n "$ART_JSON" ] || die "no artifact found for run $RUN_ID"
read -r ART_ID ART_SIZE ART_NAME <<<"$ART_JSON"
log "artifact: $ART_NAME id=$ART_ID size=$ART_SIZE"

ZIP="/tmp/deskflow-win-${HEAD_SHA:0:9}.zip"
if [ ! -f "$ZIP" ] || [ "$(stat -f%z "$ZIP")" != "$ART_SIZE" ]; then
  log "downloading artifact to $ZIP"
  bash "$ROOT/tools/ai/download-artifact.sh" "$REPO" "$ART_ID" "$ART_SIZE" "$ZIP"
else
  log "reusing already downloaded $ZIP"
fi
log "downloaded: $(shasum -a 256 "$ZIP" | awk '{print $1}') $ZIP"

if [ "$BUILD_ONLY" -eq 1 ]; then
  log "BUILD_ONLY done: $ZIP"
  exit 0
fi

SSH_OPTS=(-o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR -o ConnectTimeout=10)
export SSHPASS="$WIN_PASS"

log "uploading zip + deploy script to $WIN_USER@$WIN_HOST"
sshpass -e scp "${SSH_OPTS[@]}" "$ZIP" "$WIN_USER@$WIN_HOST:C:/Users/nhg/deskflow-final.zip"
sshpass -e scp "${SSH_OPTS[@]}" "$ROOT/tools/ai/windows/deploy-final.ps1" "$WIN_USER@$WIN_HOST:C:/Users/nhg/deploy-final.ps1"

log "running remote deploy-final.ps1 (about 45 s)"
sshpass -e ssh "${SSH_OPTS[@]}" "$WIN_USER@$WIN_HOST" \
  'powershell -NoProfile -ExecutionPolicy Bypass -File C:\Users\nhg\deploy-final.ps1' || true

OUT="$(sshpass -e ssh "${SSH_OPTS[@]}" "$WIN_USER@$WIN_HOST" \
  'powershell -NoProfile -Command "Get-Content C:\Users\nhg\deploy-final.out -Encoding UTF8"')"
printf '%s\n' "$OUT"

printf '%s\n' "$OUT" | grep -q 'ERROR:' && die "deploy script reported ERROR (see above)"
printf '%s\n' "$OUT" | grep -q 'DEPLOY_OK' || die "DEPLOY_OK missing — deploy may have failed"
printf '%s\n' "$OUT" | grep -q 'CONNECTED' || die "Windows is not connected to the Mac server (NO_CONNECTION)"

log "DEPLOYED $HEAD_SHA to Windows"
log "tip: bash tools/ai/logs.sh            # Windows log tail"
log "tip: bash tools/ai/logs.sh --errors   # Windows errors/warnings"
