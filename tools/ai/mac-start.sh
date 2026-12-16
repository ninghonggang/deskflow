#!/usr/bin/env bash
# Start Deskflow-TIS on Mac from Cursor Agent (or any short-lived shell).
#
# Prerequisite (one-time): 系统设置 → 隐私与安全性 → 辅助功能 → 勾选 **Cursor.app**
#   (and Deskflow-TIS.app for normal use). Without Cursor authorized, spawn may work
#   but core exits with FATAL assistive devices does not trust.
#
# Mechanism: Python subprocess.Popen(..., start_new_session=True) detaches the GUI from
# the agent process group (unlike nohup in a Cursor turn). GUI starts deskflow-core as
# QProcess child → TCC responsible-process chain (WorkBuddy skill §9.9).
#
# Usage:
#   bash tools/ai/mac-start.sh
#   bash tools/ai/mac-start.sh --status
#
# Env: DESKFLOW_MAC_APP, MAC_GUI_LOG (default /tmp/gui-launch.log)
set -euo pipefail

APP="${DESKFLOW_MAC_APP:-/Applications/Deskflow-TIS.app}"
MAC_GUI_LOG="${MAC_GUI_LOG:-/tmp/gui-launch.log}"
GUI="$APP/Contents/MacOS/Deskflow"
WAIT_SEC="${DESKFLOW_MAC_WAIT_SEC:-12}"

STATUS=0
RESTART=0
for arg in "$@"; do
  case "$arg" in
    --status) STATUS=1 ;;
    --restart) RESTART=1 ;;
    --uninstall-agent)
      UID_NUM="$(id -u)"
      launchctl bootout "gui/$UID_NUM/org.deskflow.deskflow-tis.core" 2>/dev/null || true
      rm -f "$HOME/Library/LaunchAgents/org.deskflow.deskflow-tis.core.plist"
      echo "removed legacy LaunchAgent if any"
      exit 0
      ;;
    -h|--help) sed -n '2,18p' "$0"; exit 0
      ;;
    *) echo "unknown arg: $arg" >&2; exit 2 ;;
  esac
done

log() { printf '[%s] %s\n' "$(date +%H:%M:%S)" "$*"; }
die() { printf '[%s] ERROR: %s\n' "$(date +%H:%M:%S)" "$*" >&2; exit 1; }

[ -x "$GUI" ] || die "missing GUI binary: $GUI"

listening() {
  lsof -nP -iTCP:24800 -sTCP:LISTEN >/dev/null 2>&1
}

gui_running() {
  pgrep -f "$GUI$" >/dev/null 2>&1
}

print_status() {
  echo "=== deskflow processes ==="
  pgrep -lf 'deskflow-core|/Deskflow$' 2>/dev/null || echo "(none)"
  echo "=== :24800 ==="
  lsof -nP -iTCP:24800 2>/dev/null || echo "(not listening)"
}

spawn_gui_detached() {
  log "spawning GUI (start_new_session) → log append $MAC_GUI_LOG"
  python3 - "$GUI" "$MAC_GUI_LOG" <<'PY'
import subprocess
import sys
gui, log_path = sys.argv[1], sys.argv[2]
subprocess.Popen(
    [gui],
    stdin=subprocess.DEVNULL,
    stdout=open(log_path, "ab"),
    stderr=subprocess.STDOUT,
    start_new_session=True,
)
PY
}

if [ "$STATUS" = 1 ]; then
  print_status
  exit 0
fi

stop_deskflow() {
  log "stopping deskflow-core and GUI for clean IPC"
  pkill -x deskflow-core 2>/dev/null || true
  pkill -f "$GUI$" 2>/dev/null || true
  for _ in $(seq 1 6); do
    if ! listening && ! gui_running; then
      return 0
    fi
    sleep 1
  done
}

if [ "$RESTART" = 1 ]; then
  stop_deskflow
elif listening && gui_running; then
  log "already up (GUI + :24800)"
  print_status
  exit 0
fi

if ! gui_running; then
  spawn_gui_detached
elif ! listening; then
  log "GUI up but core not on 24800 — spawning fresh GUI (previous core may have exited)"
  spawn_gui_detached
fi

for _ in $(seq 1 "$WAIT_SEC"); do
  listening && break
  sleep 1
done

print_status

if ! listening; then
  if tail -n 30 ~/deskflow.log 2>/dev/null | grep -q 'assistive devices does not trust'; then
    die "TCC: authorize Cursor.app AND Deskflow-TIS in Accessibility, then retry"
  fi
  die "24800 not listening after ${WAIT_SEC}s — see $MAC_GUI_LOG and ~/deskflow.log"
fi

if grep -q 'assistive devices does not trust' "$MAC_GUI_LOG" 2>/dev/null; then
  die "TCC FATAL in log — add Cursor.app to 辅助功能"
fi

log "ok — bash tools/ai/logs.sh --mac"