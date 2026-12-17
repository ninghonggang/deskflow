# AI 开发交接文档（2026-12-16）

> 面向接手本项目（Deskflow fork：Mac server ↔ Windows client）的 AI 开发助手（Cursor / Claude Code / Codex 等）。
> 设计细节与验收清单的权威来源是 `docs/dev/clipboard_lazy_transfer.md`；本文件是当前状态、踩坑记录与操作手册。

## 0. 给 AI 助手：必须自动完成构建、部署和查日志

**不要只改代码，也不要让用户手工跑部署。** 本仓库已提供可直接执行的脚本（都在 `tools/ai/`，路径相对项目根目录）：

| 目的 | 命令 |
|---|---|
| **一键构建并部署 Windows**（自动 `git push` → 触发 GitHub Actions → 等 CI → 下载 artifact → scp + 远程执行 `deploy-final.ps1` → 校验 `DEPLOY_OK`/`CONNECTED`） | `bash tools/ai/win-deploy.sh` |
| 只构建+下载 zip、不部署 | `bash tools/ai/win-deploy.sh --build-only` |
| 查看 Windows 日志（默认最后 80 行） | `bash tools/ai/logs.sh` |
| 查看 Windows 错误/警告/超时/卡住相关行 | `bash tools/ai/logs.sh --errors` |
| 过滤 Windows 日志 | `bash tools/ai/logs.sh --grep 'file clip'` |
| 查看 Windows 部署输出 | `bash tools/ai/logs.sh --deploy-out` |
| 查看 Mac core + GUI 日志 | `bash tools/ai/logs.sh --mac`（可用 `-n` / `--errors` / `--grep`） |
| **Cursor 拉起 Mac server**（先给 **Cursor.app** 辅助功能；`start_new_session` 脱离 Agent） | `bash tools/ai/mac-start.sh`（`--status`） |
| **Mac 键鼠/崩溃/TCC 专题**（WorkBuddy 实测心法，比本文更全） | `~/.workbuddy/skills/deskflow-troubleshooting/SKILL.md` §9 |

脚本前置条件（当前这台 Mac 上已满足）：

- 在项目根目录执行；`gh auth status` 正常（账户 `ninghonggang`）；`jq`、`python3`、`sshpass`（`/usr/local/bin/sshpass`）、`ssh`/`scp`、`unzip`、`curl` 已安装。
- 与 Windows 客户端在同一局域网（能 ssh 通，用户 `nhg`；密码默认内置在脚本里，可用 `DESKFLOW_WIN_PASS=...` 覆盖）。
- **Windows IP（DHCP）**：`win-deploy.sh` / `logs.sh` 在未设置 `DESKFLOW_WIN_HOST` 时用 `tools/ai/resolve-win-host.sh`（优先 `deskflow-core server` 的 ESTABLISHED `lsof`）；无连接时回退 `CLIENTS.md` 当前 IP。台账：`../001-Deskflow/CLIENTS.md`。日志 `accepted client connection` **不含 IP**。
- **与 Deskflow-Pro 分离**：实验架构在 sibling 仓库 `Deskflow-Pro`（另开会话 / 另开工作区）；本仓库默认 **Mac = Deskflow-TIS**，CI = `ninghonggang/deskflow` `feature/clipboard-images`。
- Windows 上存在计划任务 `deskflowcore` / `deskflowgui`，且 `C:\Program Files\Deskflow\` 可写（脚本用它们重启两端进程）。
- 已 push 到 `ninghonggang/feature/clipboard-images`；CI 只构建**已推送的 commit**，所以工作区 `src/` 的改动必须先 commit。`tools/ai/win-deploy.sh` 会在检测到 `src/` 有未提交改动时直接报错退出。
- 命令行运行需要终端网络/文件权限（Cursor 若弹出命令审批，选择允许/always allow；沙箱模式可能拦 ssh，需切到普通终端模式）。

典型 AI 工作流：

```bash
# 1. 改代码后先本地验证（Mac 单测）
ninja -C build-clipboard deskflow deskflow-core
./build-clipboard/src/unittests/deskflow/FileClipboardTests
./build-clipboard/src/unittests/client/ServerProxyTests
# 2. 提交并推送（只 add 自己改的文件，不要提交 translations/*.ts）
git add <改动文件> && git commit -m "..." && git push ninghonggang feature/clipboard-images
# 3. 一键部署 Windows（~6-9 分钟，CI 构建 + 部署）
bash tools/ai/win-deploy.sh
# 4. 查日志确认（部署脚本会打印 deploy-final.out，包括哈希和 CONNECTED）
bash tools/ai/logs.sh --errors
bash tools/ai/logs.sh --grep 'WM_RENDERFORMAT|file promise|file clip'
```

注意：`win-deploy.sh` 自己会执行 `git push`；若 CI 失败，脚本会打印失败 job 的最后 100 行日志并退出非 0。Windows 远端日志固定是 `C:\Users\nhg\core-interactive.log`（每次部署前归档为 `core-interactive.before-final.log`）。Windows 端已知问题与排查见 §4、§6。

**Mac 服务端（Cursor 推荐）**：
1. 一次性：**系统设置 → 隐私与安全性 → 辅助功能** 勾选 **Cursor.app** 和 **Deskflow-TIS**（TCC；见 WorkBuddy skill §9.9）。
2. Agent 执行 `bash tools/ai/mac-start.sh`（内部 `python3` + `Popen(..., start_new_session=True)` 起 GUI，由 GUI QProcess 拉 `deskflow-core`）。**不要用** `nohup`、**不要** LaunchAgent/裸 `deskflow-core`（自签 TIS 会 `FATAL: assistive devices does not trust`）。
3. 成功标志：`lsof -iTCP:24800 -sTCP:LISTEN`；`~/deskflow.log` 有 `accepted client connection`，无 assistive FATAL。
4. WorkBuddy 时期等价物是 BashTool **后台任务** `exec`（见 `~/.workbuddy/skills/deskflow-troubleshooting/SKILL.md` §9）；回合结束后进程仍可能存活，应用 `--status` 验证，勿 `pkill -f Deskflow`。
5. 开机常驻：用户可把 Deskflow-TIS 加入 **登录项**（WorkBuddy 也未自动做）。

## 1. 一页速览

| 项 | 内容 |
|---|---|
| 仓库（本机开发目录） | `/Volumes/NhgWork/01-work/99-我的资料/MyProgram/001-Deskflow/deskflow-src` |
| 远端 / 分支 | `ninghonggang/deskflow` → `feature/clipboard-images`（已 push） |
| 当前 HEAD | 见 `git log -1`（例：`3592efc6c` Mac lazy phase 修复）；以 `git log` 为准 |
| 构建目录（Mac） | 同上仓库下 `build-clipboard/`（CMake + Ninja） |
| Mac 运行程序 | `/Applications/Deskflow-TIS.app`（由 `build-clipboard/bin/Deskflow.app` 覆盖而来） |
| Windows 运行程序 | `C:\Program Files\Deskflow\deskflow-core.exe` / `deskflow.exe`（CI 产物解压替换） |
| 设备 | Mac（server）`192.168.0.53`：24800，screen `NhgMacBook`；Windows（client）screen `DESKTOP-0J9OKKC`，**IP 见 `resolve-win-host.sh` / `CLIENTS.md`** |
| Mac 配置 | `~/Library/Deskflow/Deskflow.conf`、`~/Library/Deskflow/deskflow-server.conf` |
| 设计文档 | `docs/dev/clipboard_lazy_transfer.md`（§3.3 触发时机、§10 M4/门控、§13 协议顺序与回归、§11 风险、§12 M0 实测） |
| 协议参考 | `docs/dev/protocol_reference.md`（新增 1.9 消息） |

目标需求（已确认，2026-12-16）：

1. **剪贴板文件传输改为"粘贴时才传输"**：在 A 机复制文件只发文件描述符元数据，不发送文件内容；鼠标移到 B 机不传输；只在 B 机用户真正执行粘贴（`Ctrl+V` / `⌘V` / Shift+Insert / 右键菜单 Paste）时才发起传输。
2. **文本、图片保持原有 eager 同步，不弹窗**。
3. **弹窗必须真实反映传输**：只有真的发生文件传输才显示进度、完成后关闭；失败时弹窗红色 + 状态栏提示（不自动关），可点取消。
4. 失败/超时/取消要收敛，不挂起、不泄漏。

## 2. 协议与核心实现（本分支新增）

- **协议 1.9 `deskflow::fileclip`**：`COFR`（offer，`filedrag::Manifest` 描述符）、`CFET`（fetch 请求）、`FCHK`（64 KiB 分块）、`FFIN`（32 字节 SHA-256 校验）、`FCNL`（cancel，`User/Superseded/SourceFailed/VerifyFailed/Timeout`）。常量登记在 `src/lib/deskflow/ProtocolTypes.{h,cpp}`，消息常量 `kMsgC*`。
- **核心状态机**：`src/lib/deskflow/FileClipboard.{h,cpp}`：`Source`（按需读文件、分块、逐文件 SHA-256）、`Sink`（`.part` 写入、偏移/大小/摘要校验、改名、`complete()/stagedItems()/abort()/keep()`）、`Receiver`/`Sender`（含 30 s 无活动超时 `kInactivityTimeoutSeconds`、`stalledFor()`、一次性超时定时器、`CancelReason` 令牌）、`requestTransferCancel()` 原子计数。
- **懒模式开关**：`fileclip::setLazyFileClipboard(bool)` / `lazyFileClipboard()`。Client 端在 `setupComputer(minor>=9)` 打开，`cleanupComputer` 关闭；Server 端在 `updateLazyFileClipboard()`（add/removeClient）中仅当**所有**对端支持 1.9 时才在 primary 启用。`IClipboard::copy` 懒模式跳过 `FileList`；OSX/MSWindows 的 `get(FileList)` 在懒模式返回空。
- **Mac（Server）**：`OSXComputer.mm` — Mac **作文件源**时 `getClipboardFilePaths` + `handlePrimaryFileOffer`；**Win→Mac 接收**时 `setFilePromise`（内存 offer + 文本提示）+ **⌘V** `fulfillPendingFileOfferForPaste`（见 §3.7、`clipboard_lazy_transfer.md` §10.4）。`OSXClipboard.cpp`/`IClipboard.cpp` 懒模式适配。
- **Windows（Client，文件目标端）**：
  - 延迟 `CF_HDROP`：`SetClipboardData(CF_HDROP, NULL)` + `WM_RENDERALLFORMATS`；`MSWindowsComputer::onRenderFormat(CF_HDROP)` 同步拉取后 `SetClipboardData(真实 DROPFILES)`（`makeComputerDropFiles`）。
  - **粘贴手势门控**（见 §4，当前为无钩子轮询方案）：只放行真实粘贴。
  - 后台读取剪贴板文件路径（`m_readingPaths`/`m_clipboardFilePaths`、`m_clipboardReader` 线程）以支持"只复制文件"场景。
  - 相关文件：`src/lib/platform/MSWindowsComputer.{h,cpp}`、`MSWindowsDesks.cpp`（中继输入注入点：`fakeKeyEvent`/`fakeMouseButton`）、`MSWindowsClipboard.{h,cpp}`。
- **Server 编排**：`src/lib/server/Server.{h,cpp}`：`FileOffer` / `FileFetchState`、`m_primaryReceiver` / `m_primaryFetch` / `m_primaryPromiseId|Seq` / `m_fileSenders`、`m_receiveWatchdogTimer`（1 s `checkPrimaryReceiveTimeout`）、`handlePrimaryFileOffer`、`syncClipboards`、`installPrimaryFilePromise`、`handleFileFetchRequest`、`onFileClipboardOffer/Fetch/Chunk/Finish/Cancel`、`failPrimaryReceive`、`resetFileOffer`、`stopFileSender(s)`、`cleanupFileClipboardForClient`、`notifyClipboardFailed`、`updateLazyFileClipboard()`；所有失败路径都推 IPC `clipboardFailed`。ClientProxy 1.9：`ClientProxy1_9.*`、`BaseClientProxy`、`PrimaryClient.*`、`ProtocolTypes`、`EventTypes`（`ServerFileFetchRequest`）。
- **Client 编排**：`src/lib/client/ServerProxy1_9.{h,cpp}`：offer 状态、`ReceiveState`（`started/done/failed/staged`+mutex）、`fetchFilePathsFor` 阻塞轮询（Windows 泵事件、macOS sleep 5ms；30 s 无进展发 `FCNL Timeout`）、`recvFileOfferFromServer/Fetch/Chunk/Finish/Cancel`、`stopSender/resetReceive`；失败发 `clipboardFailed`。`src/lib/client/Client.{h,cpp}`：`setupComputer` 按 minor>=9 置 `m_serverFileClipboard` 与懒开关；`sendClipboard` 懒分支（`getClipboardFilePaths` → `manifestFromPaths` → `onFileOffer`）；`getClipboardFilePaths/setFilePromise/clearFilePromise`；`m_fileOfferPaths/Descriptor/Seq`。
- **IPC / GUI**：
  - `CoreIpc`：新增进度消息、`clipboardFailed = peer,direction,reason`（`source_unavailable/verify_failed/timeout/disconnected/superseded/cancelled/failed`）、`clipboardPreparingCancelled`、`clipboardCancel`（GUI→core，触发 `fileclip::requestTransferCancel()`）、`clipboardProgress` 等。
  - `src/lib/gui/ipc/CoreIpcClient.*`：`sendCancelClipboardTransfer()`；`src/lib/deskflow/ipc/CoreIpcServer.*` 处理 `clipboardCancel`；`src/lib/gui/core/CoreProcess.{h,cpp}`：信号 `clipboardFailed(peer,direction,reason)` 与 `cancelClipboardTransfer()`。
  - `src/lib/gui/widgets/ClipboardProgressDialog.{h,cpp}`：进度弹窗（`showFailure(direction,reason)` 红色不自动关、`Cancel` 按钮、`setCancelHandler`、`resetRow`；preparing 以 300 ms pending 防闪，20 s 安全超时 `m_prepareTimeout`、`cancelPreparing()`）。
  - `src/lib/gui/widgets/StatusBar.{h,cpp}`：`showClipboardFailed`（警告图标+文字，30 s 消失）。
  - `src/lib/gui/MainWindow.cpp`：接 `clipboardFailed` → 弹窗/状态栏，弹窗 Cancel → `cancelClipboardTransfer`。
- **单元测试**：`src/unittests/deskflow/FileClipboardTests.*`（含 `cancelReasonTokens`、`receiverTracksStall`）、`FileClipTests.*`、`ClipboardChunksTests.*`、`ClipboardTests.*`、`src/unittests/client/ServerProxyTests.*`、`src/unittests/platform/OSXClipboardTests.*`、`MSWindowsClipboardTests`（Windows CI；CMake 已补 link `io`）。

## 3. 需求演进 / 已解决的关键问题（按时间）

1. **preparing 卡片永久挂起**（commit `1d88ed971`）：离开 primary 再进入时剪贴板重打包但数据未变化 → 不发进度结束消息。修复：新增 IPC `clipboardPreparingCancelled`（Server `onClipboardChanged` 的 getClipboard=false/over-limit/unchanged 分支、Client `sendClipboard` 的 empty/over-limit/unchanged 分支、`MSWindowsComputer::onClipboardRead` 的 owned/seq-changed 分支发送）；GUI 收到后 `cancelPreparing()`；`showPreparing` 改 pending 300 ms + 20 s 超时。**遗留**：每次离开 primary 仍会重打包文件（未改，成本 ~100–150 ms），需要时可优化。
2. **"复制 ≠ 粘贴"**（commit `67fb8931a`）：早先 Client 复制即 `sendClipboard()` / 离开即发送；现改为只登记 `m_ownClipboard`，发送统一走 `leave()` 循环（后被 M3 懒模式取代为粘贴时传）。
3. **A4：鼠标刚移到 Windows 就自动传输**：Windows 上 `SetClipboardData(CF_HDROP,NULL)` 注册延迟呈现后 ~15 ms，系统剪贴板历史（`cbdhsvc`）/ Snipaste 等就会 `GetClipboardData(CF_HDROP)` → `WM_RENDERFORMAT`。实测确认：**拒绝渲染时延迟格式仍可用**（`IsClipboardFormatAvailable` 为 true，下次读取仍会再发 `WM_RENDERFORMAT`）。因此可以安全拒绝非粘贴读取。→ 引入粘贴手势门控。
4. **门控第一版（commit `8cfffcfed`）实测失败**（2026-12-16 14:05 用户反馈：**Mac 复制后到 Windows 粘贴无反应 + 鼠标严重卡顿**）：
   - 原因：`WH_KEYBOARD_LL` + `WH_MOUSE_LL` 低级钩子装在 core **主事件线程**（Deskflow 的既有 LL 钩子是在带 `GetMessage` 消息循环的 desk 线程上使用的，见 `MSWindowsDesks.cpp:660+` / `MSWindowsHook::install()` 里的 `g_hookThread`）；主事件线程不泵钩子消息 → 每次鼠标移动都要等钩子超时 → 鼠标卡顿；同时钩子回调不触发、`s_lastPasteGestureTick` 恒 0，`onRenderFormat` 全部被拒（Windows 日志每条 `WM_RENDERFORMAT` 都是 `render request without a paste, keeping the offer`；Mac 端 14:08:47 发了 1 个 23.7 MB 的 offer 但从未收到 `CFET`）。
   - **现方案（commit `71a540d51`，已部署）**：彻底删除 LL 钩子。
     - `setFilePromise` 启动 5 ms 轮询线程 `watchPasteInput()`（`std::thread`）：`GetAsyncKeyState` 采样修饰键（Ctrl/Shift/Alt）+ `V`/`Insert` 同时按住，或任一鼠标键出现"按下沿"（右键菜单 Paste 的点击）→ `s_lastPasteGestureTick = GetTickCount64()`；安装时清零。窗口 `kPasteGestureWindowMs = 800`。
     - 中继注入路径 `MSWindowsDesks::fakeKeyEvent`（`(flags & KEYEVENTF_KEYUP)==0 && (VK=='V'||VK_INSERT)` 且修饰键在）与 `fakeMouseButton`（`press`）直接 `MSWindowsComputer::noteFilePasteGesture()`，避免注入太快轮询漏采。
     - `onRenderFormat(CF_HDROP)`：`pasteGesturePending()` 为假（最近 800 ms 无手势，且当前未按住 修饰键+V/Insert）→ 直接 return，不打日志外动作；为真才走 `m_filePromiseFetch(-1)` 拉取 → SetClipboardData。`m_filePromiseRendering` 重入保护。
     - 轮询线程在渲染完成、`clearFilePromise`、`onClipboardChange` 失去所有权、`WM_DESTROYCLIPBOARD`、`setClipboard`、析构时停止并 join。
     - 文档 `0c86937bd` 更新了 `docs/dev/clipboard_lazy_transfer.md` §10.3 与 §11 风险 4。
   - **A3（Windows→Mac 在 Mac ⌘V 没进度条/完成提示）**：实测传输本已成功（`received 1 file(s), 12560552 bytes`），根因是当时手工重启了 core（新 PID）但 GUI 还是旧的，IPC 断开导致没有任何界面提示。重启 GUI（新进程）并确认 `core ipc server got new connection` 后解决。**教训/契约：手动重启 core 必须同时重启 GUI，否则无界面提示。**
5. **取消/失败/超时（M4，`831a2c567` 等）**：`kInactivityTimeoutSeconds=30`；Sender 定时器超时发 `FCNL Timeout`；Source 异常发 `SourceFailed`；Receiver `stalledFor(30)`；Server 1 s 看门狗；Client `fetchFilePathsFor` 30 s 无进展发 `FCNL Timeout`；失败 → IPC `clipboardFailed` → 弹窗红 + 状态栏 + 可取消。
6. **M3 懒模式一致性与 Windows 后台读文件路径修复**（`04521d305`/`3b9d6cc2d`）：非文件剪贴板恢复 eager；`MSWindowsClipboardTests` 补 link `io`（`d25d3394f`）；`MSWindowsComputer` 后台读剪贴板路径修死锁/卡顿，支撑纯文件/混合复制。
7. **Win↔Mac 文件互相踩 clipboard 轮询（2026-12-16 17:04）**：上一版用「粘贴板是否有 Text」判断本机复制，会把 Win→Mac 的 **Deskflow 提示字符串** 当成 Mac 本机复制，提前清掉远程 offer；又用同一套忽略计数挡住 Mac 真复制 → Mac→Win 失效。**现用阶段机** `LazyClipboardPhase`（日志 `phase=` / `AwaitingRemotePaste`）：Win→Mac **不写**粘贴板，只记 `changeCount` + ⌘V；Mac 本机复制看 `changeCount` 变化；⌘V 兑现后走 `IgnoringOwnPasteboardWrite`。见 `clipboard_lazy_transfer.md` §10.4。
8. **Win→Mac 文件 ⌘V 无反应 / core 崩溃（2026-12-16 下午，已验收）**：为「跨屏不传输、仅粘贴时传+弹窗」在 Mac 接收端试过 `NSPasteboardItemDataProvider`、`NSFilePromiseProvider`、republish，均失败或更糟（详见 `clipboard_lazy_transfer.md` **§10.4、§13.5**）。**根因**：macOS 在跨屏写 `public.file-url` promise 时，剪贴板助手 ~20 ms 误读会使 AppKit **不再为真 ⌘V 回调**；`NSFilePromiseProvider` 不适用于通用剪贴板；republish 触发本机误 grab。**终版**：跨屏只在内存保留 offer + 文本提示；**⌘V** 在 `OSXComputer` event tap 中先 `CFET` 再 `writeObjects(NSURL)`。Mac→Win 文件、双向文本/截图不受影响。

## 4. 当前部署状态（2026-12-16 14:31）

- **Mac**：`/Applications/Deskflow-TIS.app`，core server PID **42914**（日志 `/tmp/core-m4.log`，监听 24800，已连 `192.168.0.51:14094`），GUI PID **69576**（日志 `/tmp/gui-m4.log`）。Mac 二进制上次重编译是在 Windows-only 改动之前（功能等价于 `edda7af78`/`8cfffcfed` 的 Mac 侧，之后的 `71a540d51` 与 `0c86937bd` 只动 Windows 代码与文档）。
- **Windows**：CI run `49733612449`（head `71a540d51`，artifact `16969498680`）→ `deploy-final.ps1` → `DEPLOY_OK`：core `125007568121ab3e2ba44d31fd3bbc76d46d1d6a7a5741d6161ff925036212ba`（PID 19904）、GUI `9f0c571695b9b7d09da7871894345f4152e869a14a6dede3b7c343fca9eb2f76`（PID 22128），14:30:56 已重连 `192.168.0.53:24800`。日志 `C:\Users\nhg\core-interactive.log`。
- **待用户实测**：A4（Mac 复制→鼠标移到 Windows，不按键应无弹窗且鼠标不卡）→ A5（Windows Ctrl+V 应出文件 + 进度弹窗→完成关闭）→ A3（Windows 复制→Mac ⌘V 弹进度+完成）；及 A1/A2/A6 回归。

## 5. 构建 / 测试 / 部署手册

### 5.1 Mac 本地构建

```bash
cd "/Volumes/NhgWork/01-work/99-我的资料/MyProgram/001-Deskflow/deskflow-src"
ninja -C build-clipboard deskflow deskflow-core
ninja -C build-clipboard codesign-dev     # 必须！未签名的 core 会被 macOS 防火墙静默丢包
codesign -dvvv build-clipboard/bin/Deskflow.app/Contents/MacOS/deskflow-core 2>&1 | grep Authority
# 确认 Authority=Deskflow Local Dev
ditto build-clipboard/bin/Deskflow.app /Applications/Deskflow-TIS.app   # 覆盖前按需备份
```

- 单元测试（在 `build-clipboard` 对应目录下直接运行）：
  `./build-clipboard/src/unittests/deskflow/FileClipboardTests`、`ClipboardTests`、`FileClipTests`、`ClipboardChunksTests`、`./build-clipboard/src/unittests/client/ServerProxyTests`、`./build-clipboard/src/unittests/platform/OSXClipboardTests`。
- 重启运行：**`bash tools/ai/mac-start.sh`**（见上文 Cursor 推荐）。手工等价：同目录脚本里的 `python3` + `start_new_session=True` 启动 `…/Deskflow`。禁止 `nohup` / `pkill -f Deskflow`。
  - 确认 GUI 连上 core：`grep "core ipc server got new connection" /tmp/gui-m4.log /tmp/core-m4.log` 等；确认 `lsof -nP -iTCP:24800` 有 Mac 与 192.168.0.51 的 ESTABLISHED。
- 注意：工作区里的 6 个 `translations/deskflow_*.ts` 常被 lupdate 改动（非本任务），**不要提交**。

### 5.2 Windows 构建与部署（自动化脚本，推荐）

仓库 `tools/ai/` 已包含全部脚本（换机器只要有仓库即可用，不再依赖 `/tmp/dl_artifact.sh` 或 WorkBuddy 工作区）：

- `tools/ai/win-deploy.sh`：**一键部署**。流程：检查分支/工作区 → `git push ninghonggang feature/clipboard-images` → `gh workflow run "Build Windows (clipboard images)"` → 找到本次 HEAD 的 run 并用 `gh run watch --exit-status` 等待（失败会打印 `--log-failed` 后退出）→ 取 artifact id/size → `download-artifact.sh` 分片下载并 `unzip -t` 校验 → `sshpass scp` 上传 zip 与 `tools/ai/windows/deploy-final.ps1` → 远程执行 → 读 `deploy-final.out` 并断言 `DEPLOY_OK`/`CONNECTED`/无 `ERROR:`。
- `tools/ai/download-artifact.sh`：通用 15 路分段 Range 下载（`gh auth token` 鉴权，自动校验大小和 zip 完整性）。
- `tools/ai/windows/deploy-final.ps1`：Windows 侧部署脚本（停计划任务与进程 → 归档日志 → 替换 `C:\Program Files\Deskflow\{deskflow-core.exe,deskflow.exe}` → 重启 → 打印哈希/PID/连接）。
- `tools/ai/logs.sh`：查 Windows/Mac 日志（见 §0）。

需要手工操作时的等价手工命令（仅在脚本不可用/调试时使用）：

1. push 到 `ninghonggang/deskflow` 的 `feature/clipboard-images`（`ninja` 触发 lupdate 会改 `translations/*.ts`，**不要提交**）。
2. `gh workflow run "Build Windows (clipboard images)" --repo ninghonggang/deskflow --ref feature/clipboard-images`
3. `gh run list --repo ninghonggang/deskflow --workflow "Build Windows (clipboard images)" --branch feature/clipboard-images --limit 3`；`gh api repos/ninghonggang/deskflow/actions/runs/<run_id>/artifacts --jq '.artifacts[] | "\(.id) \(.name) \(.size_in_bytes)"'`
4. `bash tools/ai/download-artifact.sh ninghonggang/deskflow <artifact_id> <size_in_bytes> /tmp/win.zip`
5. `sshpass -p 'nhg211981' scp -o StrictHostKeyChecking=no /tmp/win.zip nhg@192.168.0.51:C:/Users/nhg/deskflow-final.zip`
   `sshpass -p 'nhg211981' scp -o StrictHostKeyChecking=no tools/ai/windows/deploy-final.ps1 nhg@192.168.0.51:C:/Users/nhg/deploy-final.ps1`
   `sshpass -p 'nhg211981' ssh -o StrictHostKeyChecking=no nhg@192.168.0.51 'powershell -NoProfile -ExecutionPolicy Bypass -File C:\Users\nhg\deploy-final.ps1'`
   然后 `bash tools/ai/logs.sh --deploy-out` 查结果（必须出现 `DEPLOY_OK` 和 `CONNECTED ... remote=192.168.0.53:24800`）。
6. 排查：`bash tools/ai/logs.sh -n 100` / `--errors` / `--grep '<正则>'` / `--mac`。

### 5.3 排查命令速查

- 首选：`bash tools/ai/logs.sh`（Windows tail）、`bash tools/ai/logs.sh --errors`、`bash tools/ai/logs.sh --grep '...'`、`bash tools/ai/logs.sh --mac`（Mac core+GUI，当前路径 `/tmp/core-m4.log`、`/tmp/gui-m4.log`）。
- Mac 侧关键日志（Win→Mac）：`file offer: … offered`、`installing lazy promise`、`registered … remote file(s) in memory`、⌘V 时 `⌘V with a pending remote file offer`、`primary pasted, fetching`、`fulfilled paste with … file URL(s)`；勿再期望跨屏时的 `provideDataForType`（已废弃）。过期请求 `asked for stale offer`。
- Windows 侧关键日志：`file promise: registered delayed CF_HDROP`、`WM_RENDERFORMAT format=15`、`render request without a paste, keeping the offer`（被门控拒）、`paste requested ... fetching`、`rendered N file(s), SetClipboardData=...`（放行成功）、`cancelled by peer ... reason=`（`Superseded=1` 表示被新剪贴板覆盖）。

## 6. 接手要点 / 下一步

1. **回归**：A4/A5/A3 中 Win→Mac 文件已于 2026-12-16 验收（§3.7）；若回退，先查 Mac 是否又往粘贴板写了 `public.file-url` provider（§13.5）。Win→Mac 若仍无反应，查 `adopting owner` + `installing lazy promise` + ⌘V 日志链（§13.1 竞态、§10.4 兑现路径）。若 Windows 粘贴仍失败：
   - 看 `core-interactive.log` 是否有 `WM_RENDERFORMAT ... render request without a paste`（说明手势未被识别——检查是否装了旧二进制 `8cfffcfed`，旧版会打 `paste input hooks` 且鼠标卡）；
   - 若无任何 `WM_RENDERFORMAT`，看目标应用是否根本没请求 CF_HDROP（用 `IsClipboardFormatAvailable`/简单程序验证）；
   - 若出现 `rendered N file(s)` 而 Mac 没收到 `CFET`，查网络/协议版本协商（`minor>=9`）与 `ServerProxy1_9::fetchFilePathsFor` 日志。
2. **仍未做的可选项**：
   - 懒模式/粘贴等待期间 core 主线程同步阻塞（`m_filePromiseFetch(-1)` 内 `fetchFilePathsFor` 轮询）大文件时可能让整机输入/弹窗响应变慢；设计文档 §11.3 已记录固有代价，若要彻底解耦需异步渲染＋占位文件等较大改造（当前未做）。
   - Windows 门控仍有 800 ms 误触发窗口：后台工具若恰在用户按 V/点击后 800 ms 内读剪贴板会被当成粘贴（概率低，见 §11.4）。可考虑更精确的来源/进程判断。
   - Linux 端未实现（当前仅 Mac server + Windows client 验证）。
   - `docs/dev/clipboard_lazy_transfer.md` §10 状态行里若有"进行中"残留措辞可顺手核对；§10.3 已更新为新方案。
   - 可以回归 `MSWindowsClipboardTests`（Windows CI 里跑）与其余单测。
3. **不要做的事**：不要提交 `translations/*.ts`；不要单独只重启 core 而不重启 GUI；不要用 `ln -sfn` 等方式绕过签名步骤；Windows 端不要再用低级输入钩子（见 §4）。
4. **已知日志小问题（2026-12-16 14:47:15，未修，优先级低）**：Mac 14:41:45 offered 一个 326 字节文件（`seq=89`）；到 14:47:15 Windows 对这个已被 Mac 视为过期的 offer 发起粘贴 → Mac 记录 `"DESKTOP-0J9OKKC" asked for stale offer id=0 seq=89` 并回 `FCNL Superseded`（reason=1）→ Windows `file clipboard: cancelled by peer ... reason=1`、`WARNING: file promise: no staged files available when the paste asked for them`、`rendered 0 file(s)`（粘贴得到空结果，无崩溃）。场景是旧剪贴板内容在很久之后才被粘贴、或 Windows 剪贴板仍是旧的延迟 promise。若要修：Windows `onRenderFormat` 在 `m_filePromiseFetch(-1)` 返回空时不要静默渲染空列表（可保留 offer / 提示失败），或 Server 对过期 offer 的请求主动重发新 offer / 明确失败；需补验收用例。

## 7. 历史提交索引（本分支）

- `566779bca` 设计稿；`d33636276` M1 协议与状态机；`e4c288c86` M2 非文件恢复 eager；`04521d305` M3 跨平台接线；`d25d3394f` Windows 测试 link `io`；`3b9d6cc2d` 懒模式一致性与后台读路径修复。
- `831a2c567` M4 失败/取消/超时；`d8431d569` 单测；`683a2c2dd` 文档。
- `1d88ed971` preparing 取消；`b06685d51` 仅文件传输显示进度卡片；`67fb8931a` 客户端离开时发送（历史，后由懒模式取代）。
- `8cfffcfed` 第一版 Windows 粘贴手势门控（LL 钩子，**已废弃**，由 `71a540d51` 取代）；`edda7af78` 文档；`71a540d51` 无钩子手势方案（当前）；`0c86937bd` 文档更新。
