#!/usr/bin/env bash
# Download a GitHub Actions artifact zip on this Mac.
# Usage: download-artifact.sh <repo> <artifact_id> <size_in_bytes> <out_zip>
# Verified 15-way parallel Range download with per-segment size check.
set -euo pipefail

if [ $# -ne 4 ]; then
  echo "usage: $0 <repo> <artifact_id> <size_in_bytes> <out_zip>" >&2
  exit 2
fi

REPO="$1"
ART_ID="$2"
TOTAL="$3"
OUT="$4"
TOKEN="$(gh auth token)"
URL="https://api.github.com/repos/${REPO}/actions/artifacts/${ART_ID}/zip"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/dlz.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT
N=15
CHUNK=$(( (TOTAL + N - 1) / N ))

download_seg() {
  local i="$1" s="$2" e="$3"
  local f="$WORK/seg_$i"
  local actual expected
  expected=$(( e - s + 1 ))
  for attempt in 1 2 3 4 5 6; do
    curl -s -L --max-time 300 \
      -H "Authorization: Bearer $TOKEN" \
      -H "Accept: application/vnd.github+json" \
      -r "${s}-${e}" "$URL" -o "$f"
    actual=$(stat -f%z "$f" 2>/dev/null || stat -c%s "$f" 2>/dev/null || echo 0)
    if [ "$actual" -eq "$expected" ]; then
      return 0
    fi
    echo "seg $i attempt $attempt got $actual expected $expected, retry" >&2
    sleep 2
  done
  echo "seg $i FAILED" >&2
  return 1
}

pids=()
for i in $(seq 0 $((N-1))); do
  s=$(( i * CHUNK )); e=$(( s + CHUNK - 1 ))
  [ "$e" -ge "$TOTAL" ] && e=$((TOTAL - 1))
  if [ "$s" -le $((TOTAL - 1)) ]; then
    download_seg "$i" "$s" "$e" &
    pids+=("$!")
  fi
done
fail=0
for p in "${pids[@]}"; do wait "$p" || fail=1; done
[ "$fail" -eq 1 ] && { echo "SOME SEGMENTS FAILED" >&2; exit 1; }

cat $(for i in $(seq 0 $((N-1))); do [ -f "$WORK/seg_$i" ] && echo -n "$WORK/seg_$i "; done) > "$OUT"
SIZE=$(stat -f%z "$OUT" 2>/dev/null || stat -c%s "$OUT")
echo "SIZE=$SIZE EXPECTED=$TOTAL"
[ "$SIZE" -eq "$TOTAL" ] || { echo "SIZE MISMATCH" >&2; exit 1; }
unzip -t "$OUT" >/dev/null || { echo "ZIP CORRUPT" >&2; exit 1; }
echo "ZIP_OK"
