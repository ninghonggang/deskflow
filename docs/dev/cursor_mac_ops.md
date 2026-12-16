# Cursor Agent：Mac 服务端拉起（2026-12-16）

WorkBuddy 时期用 **BashTool 后台任务** `exec deskflow-core` / `exec Deskflow`，进程不随 AI 回合结束被杀。Cursor 里没有同一机制，须用本文方案。

## 方案 1（推荐）：Cursor 辅助功能 + `mac-start.sh`

1. **系统设置 → 隐私与安全性 → 辅助功能**：勾选 **Cursor.app**、**Deskflow-TIS.app**。
2. 运行：

```bash
bash tools/ai/mac-start.sh
bash tools/ai/mac-start.sh --status
```

实现等价于你手写的：

```python
subprocess.Popen(
    ["/Applications/Deskflow-TIS.app/Contents/MacOS/Deskflow"],
    stdin=subprocess.DEVNULL,
    stdout=open("/tmp/gui-launch.log", "ab"),
    stderr=subprocess.STDOUT,
    start_new_session=True,
)
```

- **`start_new_session=True`**：脱离 Agent 终端进程组，减轻回合结束 SIGTERM。
- **只起 GUI**：`deskflow-core` 由 GUI 子进程启动 → 自签 TIS 当 Mac **服务端** 的 TCC 链（见 WorkBuddy `deskflow-troubleshooting` §9.9）。

## 不要用的方式

| 方式 | 结果 |
|------|------|
| Cursor 里 `nohup deskflow-core` / `nohup Deskflow` | 回合结束常被回收 |
| LaunchAgent / 裸 `deskflow-core` | `FATAL: assistive devices does not trust` |
| Agent `pkill -f Deskflow` | 用户侧「又退出」 |
| 沙箱里指望 `open -a` | 常起不来 GUI |

## 开机常驻（可选，WorkBuddy 也未自动做）

系统设置 → 通用 → **登录项** → 添加 Deskflow-TIS。

## 相关文件

- `tools/ai/mac-start.sh`
- `.cursor/skills/deskflow-cursor-ops/SKILL.md`
- `docs/dev/AI_HANDOVER.md` §0、§5.1