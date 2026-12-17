---
name: deskflow-cursor-ops
description: >-
  Deskflow fork Mac↔Windows 开发运维：Cursor Agent 拉起 Mac server、win-deploy、查日志。
  在改剪贴板/部署/ Mac 又退出、24800 无监听时使用。
---

# Deskflow（Cursor）运维

权威设计：`docs/dev/clipboard_lazy_transfer.md`、`docs/dev/AI_HANDOVER.md`。

## Mac server（Cursor Agent）

**一次性**：系统设置 → 隐私与安全性 → **辅助功能** → 勾选 **Cursor.app** 与 **Deskflow-TIS**。

**拉起**（勿 `nohup`、勿 LaunchAgent、勿裸 `deskflow-core`）：

```bash
bash tools/ai/mac-start.sh
bash tools/ai/mac-start.sh --status
```

脚本用 `python3` + `subprocess.Popen(..., start_new_session=True)` 起 GUI，由 GUI **QProcess** 拉 `deskflow-core`（TCC responsible process）。

成功：`lsof -nP -iTCP:24800 -sTCP:LISTEN`；`~/deskflow.log` 有 `accepted client connection`，无 `assistive devices does not trust`。

WorkBuddy 等价物是 BashTool **后台任务** `exec`（见 `~/.workbuddy/skills/deskflow-troubleshooting/SKILL.md` §9）。禁止 Agent `pkill -f Deskflow`。

## Windows 部署与日志

Windows IP 随 DHCP 变化：`bash tools/ai/resolve-win-host.sh --print`（或设 `DESKFLOW_WIN_HOST`）。台账 `001-Deskflow/CLIENTS.md`。

```bash
bash tools/ai/win-deploy.sh          # push + CI + 部署（src 须已 commit）
bash tools/ai/logs.sh --errors
bash tools/ai/logs.sh --grep 'file clip'
bash tools/ai/logs.sh --mac
```

部署前可选：Mac 未监听时跑 `mac-start.sh`（`win-deploy.sh` 会尝试）。

## Mac 本地构建（改 server/OSX 后）

```bash
NINJA="$HOME/.workbuddy/binaries/python/versions/3.13.12/bin/ninja"
cd <repo>
$NINJA -C build-clipboard Deskflow deskflow-core codesign-dev
ditto build-clipboard/bin/Deskflow.app /Applications/Deskflow-TIS.app
bash tools/ai/mac-start.sh
```

勿提交 `translations/deskflow_*.ts`。