# 会话交接（deskflow-src · 2026-12-17）

> **本文件归属稳定线工作区** `deskflow-src`。Deskflow-Pro 交接在 `../Deskflow-Pro/docs/dev/SESSION_HANDOFF.md`。

## 边界

| 本会话 | 不在此改 |
|--------|----------|
| `ninghonggang/deskflow` → `feature/clipboard-images` | `Deskflow-Pro` / `Deskflow-Pro.app` |
| `/Applications/Deskflow-TIS.app` | Pro 架构 Phase 端口化 |

## 仓库状态（检查时刻）

- **分支**：`feature/clipboard-images`，HEAD **`3592efc6c`**（Mac lazy file clipboard phase）。
- **脏文件**：仅 `translations/deskflow_*.ts`（一般**不要**提交）；`src/` 应干净再跑 `win-deploy.sh`。
- **构建**：`build-clipboard/`；`mac-start.sh` 默认 `DESKFLOW_MAC_APP=/Applications/Deskflow-TIS.app`。

## 与 Pro 会话的交叉影响（已处理 / 待你做）

| 影响 | 说明 |
|------|------|
| Mac 24800 | Pro 会话可能跑过 **Deskflow-Pro**；稳定线应用 **TIS**：`bash tools/ai/mac-start.sh` |
| Windows 二进制 | Pro 会话曾把 **Deskflow-Pro CI** 制品部署到 `.17`；稳定线回归前应 **`bash tools/ai/win-deploy.sh`**（deskflow CI）覆盖 |
| IP `.51` 脚本默认 | 已在本仓库加入 **`resolve-win-host.sh`**，与 Pro 同级逻辑；台账 `001-Deskflow/CLIENTS.md` 当前 **`.17`** |
| `CLIENTS.md` | 在父目录，两仓库共用；仅 IP 表，无 Pro 代码 |

## 常用命令

```bash
cd /Volumes/NhgWork/01-work/99-我的资料/MyProgram/001-Deskflow/deskflow-src

bash tools/ai/mac-start.sh --status
bash tools/ai/mac-start.sh

bash tools/ai/resolve-win-host.sh --print
bash tools/ai/win-deploy.sh          # 需 src 已 commit + push
bash tools/ai/logs.sh --mac
```

## 未提交改动（本工作区 AI 刚加）

- `tools/ai/resolve-win-host.sh`
- `tools/ai/win-deploy.sh`、`tools/ai/logs.sh`
- `docs/dev/AI_HANDOVER.md`、`.cursor/skills/deskflow-cursor-ops/SKILL.md`
- `AGENTS.md`、`docs/dev/SESSION_HANDOFF.md`

需要时单独 commit（勿带进 `translations/*.ts`）。

---
*稳定线专用；Pro 请切 Pro 工作区 + 读 Pro 的 SESSION_HANDOFF。*