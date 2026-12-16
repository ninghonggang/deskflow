# 剪贴板文件「粘贴时才传输」设计（v2，调研修订稿）

状态：**已确认，M0–M5 全部落地（M0 原型、M1 协议+状态机、M2 文本/图片还原、M3 两端平台适配、M4 失败/取消/UI、M5 清理与文档），待在真机 Mac↔Windows 上验收 A1–A15 并回归**
范围：macOS（主端 Server）↔ Windows（从端 Client）的**文件**剪贴板。
前序提交：`de915b197`、`b06685d51`、`1d88ed971`、`67fb8931a`（`67fb8931a` 的“客户端 leave 即发送”将在本设计中撤销）。
本文取代 v1 草稿；v1 中被否定的点（统一全格式 lazy、阻塞等时的线程模型未定）已修正。

---

## 0. 本轮确认的四条决策

| # | 决策 |
|---|---|
| 1 | 线程/阻塞/传输通道的细节**以 GitHub 同类开源项目的成熟做法为准**，目标是稳定、少占资源；文件传输通道评估过 SSH/SCP 等独立通道后给出结论 |
| 2 | 描述符内容按调研结论定（见 §5） |
| 3 | **文本/图片保持改造前的原有同步方式**，不与文件走同一路径，不弹窗；文件单独走“粘贴才传输” |
| 4 | 失败提示：**状态栏 + 弹窗标红** |

---

## 1. 调研：GitHub 同类开源项目怎么做的

### 1.1 调研对象与结论摘要

| 项目 | 与本题相关的实现 | 可借鉴 / 不可照搬 |
|---|---|---|
| **RustDesk**（远程桌面，最直接参考） | 文件剪贴板走 **MS-RDPECLIP（cliprdr）状态机**：`FormatList` 宣告可用格式 → 对端拉取时 `FormatDataRequest` → 文件内容用 `FileContentsRequest(stream_id, offset, length)` / `FileContentsResponse` **按偏移分块、按需流式**；超时 30 s。macOS 端：`NSPasteboardItemDataProvider` 在系统索取 file URL 时**立即返回临时占位文件 URL**，用 `FSEvents` 观察占位文件落地后再触发文件清单/内容传输任务（`paste_task` 处理分段请求、临时文件、取消、进度）；Linux 用 FUSE 暴露虚拟文件；Windows 用系统剪贴板上下文 + OLE 数据对象 | **借鉴**：① 先 Offer 再按需拉取；② 文件按 offset/length 分块、不整包进内存；③ 传输任务独立管理进度/取消/超时；④ 平台“惰性供给”适配层思路。**不照搬**：FUSE（内核依赖、常驻资源高，违反“少占资源”）；FSEvents 的“占位文件+事后填充”局限在家目录、30 s 观察超时，稳定性存疑，仅作 macOS 兜底候选 |
| 调研仓库 `VaderChen/YourDesk` 的 `docs/CLIPBOARD-OPEN-SOURCE-RESEARCH.md` | 专门调查 macOS 远程文件剪贴板：记录了 RustDesk 上述实现、Maccy 的原生多 item 文件发布方式，以及“只发布远程 WebDAV URL 而不落地真实文件，Finder 会粘贴失败”的实测教训 | **关键教训**：Finder 粘贴要求剪贴板里的 file URL **是真实可读的本地文件**；不能拿网络路径糊弄。发布方式用每文件一个 `NSPasteboardItem` + `writeObjects`（Maccy 做法） |
| **KDE Connect / GSConnect** | 剪贴板插件**只同步文本**（不发文件/图片，官方讨论明确“clipboard protocol only supports text”）；文件走**独立的 Share File**，数据走另一个 payload 连接（`payloadTransferInfo` 给 IP/端口），与主信令分离 | **借鉴**：文本与文件本就可以是两条独立路径（正是决策 3）；大文件 payload 可与控制通道分离。**说明**：它的文件不是“粘贴触发”，而是用户显式发起，不适用我们的交互 |
| **LocalSend** | 局域网文件传输：HTTPS REST，先 `prepare-upload`（元数据：文件名/大小/校验值）拿到 session/token，再逐文件 `POST /upload` 流式上传；支持取消、多文件并行、校验 | **借鉴**：先元数据协商、后凭令牌拉/推数据；校验值随文件元数据带过去；**不照搬**其“显式发文件”的交互 |
| **Deskflow / Barrier / Input Leap**（现状） | 剪贴板“切换即同步”eager：server 离开时、client 复制时全量推送；社区反馈大文件/图片同步卡顿、偶发不同步（本次现场也复现：12 MB 复制即传、切屏即传） | 说明现有全量推送路径就是问题根源；现有 `ClipboardChunk` 分块流可保留作底层传输能力 |
| **Windows 官方 API + SO 实践** | 延迟呈现（Delayed Rendering）：`SetClipboardData(fmt, NULL)` 声明格式，真正读取时系统向 owner 发 `WM_RENDERFORMAT` / `WM_RENDERALLFORMATS`；OLE 虚拟文件 `IDataObject` 可声明 `FileGroupDescriptorW` + `FileContents`，由 `IStream::Read` 按需给数据（SO 107171938 的远程文件方案） | **借鉴**：Windows 目标端用延迟呈现实现“粘贴才取数据”，无需额外驱动/服务。若 Explorer 粘贴对 `CF_HDROP` 需要真实文件，则先落地到临时目录再返回（见 §6.2） |
| **Maccy** | 文件剪贴板：每文件一个 `NSPasteboardItem`，设置 `fileURL` 后 `writeObjects` 一次发布 | 借鉴发布结构；它不做远程传输 |

### 1.2 由调研得出的三条架构结论

1. **“粘贴才传输”必须借用操作系统自己的惰性供给回调**（macOS pasteboard provider / Windows delayed rendering），不能用轮询、钩子键盘 Ctrl+V、或拦截鼠标点击。Ctrl+V 只在键盘在 Mac 上时能看到，且菜单/右键/拖放/剪贴板管理器都会漏；OS 回调无论怎么触发粘贴都会到。
2. **文件数据不能整包进内存**：采用 RustDesk 式 **按文件 + offset/length 分块流式**，两端内存占用固定为单块大小；落盘到临时目录、校验后再交付剪贴板。
3. **传输通道复用 Deskflow 现有 TLS 连接，不引入 SSH/SCP**（详见 §4.3）。

---

## 2. 改造范围：只动文件，文本/图片不动

| 剪贴板内容 | 路径 | 触发时机 | 弹窗 |
|---|---|---|---|
| 含 `FileList`（复制的是文件/文件夹） | **新路径：文件惰性传输**（本文档） | 对端粘贴时的 OS 回调 | 有（发送/接收进度、完成 5 s 关闭、可隐藏、不抢焦点） |
| 纯文本、图片、HTML 等（无 `FileList`） | **恢复改造前原样**：eager 同步（client 复制即发；server 离开时发） | 复制 / 切屏 | **无**（任何情况都不弹） |

实现上把“内容分类”放在唯一入口：`ClipboardSender`/`ServerProxy`/`ClientProxy1_6`/`Server`/`Client` 用 `IClipboard::findFormatInPayload(..., FileList)` 判断，`Present` 走文件路径；否则执行原逻辑（回滚 `67fb8931a` 对非文件剪贴板的推迟发送）。`clipboardProgressDialog` 只由文件路径的 IPC 驱动（现有“仅文件弹窗”判定保留作双保险）。

> 混合内容（例如 Finder 复制文件时剪贴板同时带字符串/图标）：只要含 `FileList`，整条剪贴板归文件路径处理；它的文本伴生格式随 offer 描述符声明，但同样在粘贴时随文件一起取（不单独 eager 发，避免半份数据）。

---

## 3. 目标业务流程（两端统一，需求确认稿）

**四步抽象（Mac / Windows 语义完全一致）**

| 步 | 用户动作 | 网络 / 磁盘 | UI |
|---|---|---|---|
| ① 复制 | 在本机复制文件 | **零字节**；只在源机登记 owner/seq + 本地描述符 | 无弹窗 |
| ② 跨屏 | 鼠标切到对端 | 只发 **COFR**（描述符）；对端安装 **Clipboard Promise** 占位 | 无弹窗、无进度 |
| ③ 粘贴 | 在对端 ⌘V / Ctrl+V 等 | OS 回调 → **CFET** → **FCHK/FFIN** 真实传输 | **仅此刻**出现进度弹窗 |
| ④ 完成 | 应用粘出文件 | 交付本地真实路径 | Done → **5 s** 关闭 |

**核心原则**：传输由**目标机在粘贴时读取剪贴板**触发，不由复制或跨屏触发。弹窗只对应真实文件传输。

**Clipboard Promise**：用系统惰性供给（macOS `NSPasteboardItemDataProvider`、Windows `SetClipboardData(CF_HDROP,NULL)` + `WM_RENDERFORMAT`），Deskflow 不做 prefetch。

**粘贴这一步是同步交付**——发起粘贴的应用会等 Deskflow 把文件取完；进度弹窗在 GUI 进程，可取消；交付物为临时目录中的真实文件（见 §1.1）。

```
复制 ──► 登记(本机, 不传) ──► 移过去 ──► Offer(仅描述符) ──► 目标端置惰性承诺
                                                            │
                                          粘贴 ◄────────────┘
                                           │ OS 回调 Deskflow（provider / WM_RENDERFORMAT）
                                           ▼
                             CFET 拉取 ─► 源端分块读文件 ─► 目标端写临时文件+校验
                                           │
                                           ▼
                             发布真实本地剪贴板 → 返还 OS → 应用粘贴成功
                                           │
                                           ▼
                              两端弹窗：进度 → Done → 5 s 关闭（仅文件）
```

### 3.1 Mac（Server）复制文件 → Windows 粘贴

```mermaid
sequenceDiagram
    autonumber
    participant M as Mac (Server core + GUI)
    participant W as Windows (Client core + GUI)
    Note over M: ⌘C 文件：只读文件清单/大小（measure），seq=n，不读内容
    M->>W: 鼠标离开 → CCLP(n) + COFR(n, 文件名+大小+哈希)
    Note over W: 写入延迟呈现占位（SetClipboardData(fmt,NULL)），不弹窗
    Note over W: 用户 Ctrl+V
    W->>W: WM_RENDERFORMAT（粘贴应用阻塞等数据）
    W->>M: CFET(id, n)
    M->>W: FCHK 分块（offset/length 512 KiB），源端按块读盘
    Note over M,W: 仅文件：两端弹进度（发送/接收）；可隐藏、可取消
    W->>W: 写临时文件 + 校验 → 发布真实 CF_HDROP
    W-->>W: 返回 WM_RENDERFORMAT → SetClipboardData(真实路径) → 应用拿到文件
    M->>W: FCHK end → 两端 Done，5 s 后关闭
```

### 3.2 Windows（Client）复制文件 → Mac 粘贴

```mermaid
sequenceDiagram
    autonumber
    participant W as Windows (Client core + GUI)
    participant M as Mac (Server core + GUI)
    Note over W: Ctrl+C 文件：只登记 seq=n，不发送（非文件走原 eager 逻辑）
    W->>M: 鼠标离开 → CCLP(n) + COFR(n, 描述符)
    Note over M: NSPasteboardItemDataProvider 占位（public.file-url），不弹窗
    Note over M: 用户 ⌘V
    M->>M: Finder 读取剪贴板 → provider 回调
    M->>W: CFET(id, n)
    W->>W: 按块读文件（offset/length）
    W->>M: FCHK 分块
    Note over M,W: 仅文件：两端弹进度
    M->>M: 写临时文件 + 校验 → provider 返回真实 file URL
    M-->>M: Finder 拷走本地临时文件，粘贴成功
    M->>W: end → 两端 Done，5 s 后关闭
```

### 3.3 代码落点（与上表逐步对齐）

| 步 | Mac（Server / Primary） | Windows（Client） |
|---|---|---|
| ① 复制 | `handleClipboardGrabbed` → `onClipboardChanged`：**先** `getClipboardFilePaths` → `handlePrimaryFileOffer`（只写 `m_fileOffer`/`clipboardData`，不发 COFR） | `handleClipboardGrabbed`：有文件路径则**只** `m_ownClipboard=true`，**不** grab/COFR |
| ② 跨屏 | `syncClipboards()`（鼠标静止或 `syncClipboardsBeforeInput`）：向 `m_active` 发 COFR，或 `m_active==primary` 时 `installPrimaryFilePromise` | `leave()`：`onGrabClipboard` + `sendClipboard` → **COFR** |
| ③ 粘贴 | `provideDataForType`（门控 §10.4）→ `CFET` → `FCHK` | `onRenderFormat`（门控 §10.3）→ `CFET` → `FCHK` |
| 文本/图片 | 仍 eager：`onClipboardChanged` / `ClipboardSender` | 仍 eager：`sendClipboard` 非文件分支 |

**Server 须知**：Client 在 ② 发 grab+COFR 时，COFR 常比 `ClipboardGrabbed` 事件先到，须 `onFileClipboardOffer` **adopt** 发送方（§13.1）。Primary 读文件应用 `getClipboardFilePaths`，勿单靠 `marshall()`（懒模式会去掉 `FileList`）。

日志（Win→Mac，成功）：

1. ② `leave`：`file clip: offered …`
2. Mac：`installing lazy promise`（无 `primary pasted`）
3. ③ ⌘V：`primary pasted, fetching` → 进度弹窗

### 3.4 边界流程

| 场景 | 行为 |
|---|---|
| 只复制不粘贴 | 停在 Offer，零数据、零弹窗 |
| 对端移动/点击/输入但不粘贴 | 无 OS 回调，零传输 |
| 复制端本机粘贴 | 本机文件，零传输、零弹窗 |
| 粘贴前源文件被删/改小 | FCHK 读取失败或校验不符 → 目标端不发布；状态栏提示 + 弹窗标红；粘贴应用得到失败/空结果，绝不交付残缺文件 |
| 粘贴途中源端又复制新文件（seq 变） | 当前拉取作废（`CFCN`/seq 校验），旧任务失败标红；旧请求不会拿到新文件 |
| 粘贴途中对端断线 / 无进展 30 s | 任务失败：状态栏 + 弹窗标红；清理临时文件 |
| 超 128 MB | 在生成描述符阶段即拒绝（沿用 `clipboardOverLimit`、状态栏提示）；不发布 Offer，不弹窗 |
| 目标端取消 / 关弹窗 | 取消当前任务、清临时文件；目标端剪贴板占位撤销，粘贴应用得到失败 |
| 同一文件重复粘贴 | 第二次起本地临时文件已存在（按 seq+文件缓存），直接本地返回，不再传 |
| 剪贴板历史 / 剪贴板管理器读取 | **不触发拉取**：Windows `WM_RENDERFORMAT`、macOS `provideDataForType` 均要求粘贴手势（§10.3 / §10.4）；拒绝时占位仍有效，真实粘贴会再次回调 |
| 旧协议对端（<1.9） | 文件走原有 eager 同步（保持旧行为不崩），文本/图片也照旧；状态栏不承诺新语义 |
| 拷贝目录 | 描述符带相对路径（`dir/sub/file`），目标端按结构重建目录后再交付 |

---

## 4. 架构与稳定性/资源设计（对应决策 1）

### 4.1 组件划分（全部在既有 core 进程内，不新增常驻进程/内核组件/驱动）

| 组件 | 位置 | 职责 |
|---|---|---|
| `deskflow::fileclip`（`FileClipboard.{h,cpp}`） | `src/lib/deskflow/` | 协议编解码、`Source`/`Sender`、`Sink`/`Receiver`、64 KiB `FCHK`、`FFIN` 摘要、`FCNL`、30 s 无活动、`requestTransferCancel()` |
| Server 编排 | `src/lib/server/Server.cpp` | `FileOffer`、`onFileClipboardOffer/Fetch/…`、`syncClipboards`、`installPrimaryFilePromise`、`handlePrimaryFileOffer`、看门狗、IPC 失败 |
| Client 编排 | `Client.cpp` + `ServerProxy1_9.cpp` | 复制时 `COFR`、`fetchFilePathsFor` 粘贴阻塞拉取 |
| 临时落盘 | `fileclip::Sink` / `filedrag::FileWriter` | `.part` → 校验 → 改名；`Receiver::complete()` 返回路径列表 |
| 平台惰性占位 | `OSXComputer` / `MSWindowsComputer` | macOS `NSPasteboardItemDataProvider`；Windows 延迟 `CF_HDROP` + §10.3 粘贴门控 |
| 源端文件读取（改） | `OSXClipboard` / `MSWindowsClipboard` 的 `get(FileList)` 拆出 | 描述符阶段只取文件清单+大小+哈希（哈希按需延后到发送时算，或复用现有读取）；发送阶段按 `(fileIndex, offset, length)` 读指定区间，不整包 marshall |
| 进度弹窗（现有） | `ClipboardProgressDialog` / `MainWindow` / `CoreProcess` | 复用现有：仅文件、角落、不抢焦点、可隐藏、5 s 自动关；增加**失败态标红** + 状态栏提示 |
| 文本/图片旧路径 | `ClipboardSender` / `ServerProxy` / `ClientProxy1_6`（基本回滚） | 与文件路径完全独立，任何情况不弹窗 |

### 4.2 线程与阻塞模型（v1 未决问题的结论）

- **网络 I/O 在线程/事件驱动模型内异步完成**（Deskflow 现有事件队列 `IEventQueue` + 流式 socket），不新增轮询循环；进度节流沿用 100 ms（`CoreIpc`）。
- **只有“粘贴回调”这一处会等待**，且等的是被粘贴应用，不是 Deskflow：
  - Windows：`WM_RENDERFORMAT` 由系统发给剪贴板 owner（我们的 core）；core 在该消息处理里发起拉取并等待完成事件，**不占 GUI 进程**（`Deskflow` GUI 是独立进程，弹窗照常刷新、隐藏、再打开），等待可被 IPC 取消打断；完成后按微软文档要求直接 `SetClipboardData` 真实数据返回（不重新 OpenClipboard）。
  - macOS：provider 回调同样只让请求方（Finder/应用）等；拉取在 core 的 I/O 线程，provider 侧等完成事件；GUI 进程独立显示进度。**具体在哪个线程被调用、Finder 是否接受阻塞 provider，列为 M0 原型验证项**；若不稳定，启用 RustDesk 式兜底（provider 立即给占位文件 URL + 观察落地后填充，带 30 s 保护），兜底方案只在原型证明必要时采用。
- **超时与失败**：从 CFET 发出起 30 s 内必须到达首块，之后按无进展 30 s 判失败（RustDesk 的 30 s 等待超时常量可对照）；超时/取消都清理临时文件并收起占位。
- **GUI 进程独立性**是这套设计“既阻塞粘贴、界面又不卡死”的关键：现有进程拆分（core / GUI + IPC）已经满足。

### 4.3 传输通道选型：为什么不用 SSH/SCP

| 方案 | 结论 | 原因 |
|---|---|---|
| **既有 Deskflow TLS 连接 + 新分块协议**（选定） | ✅ 主方案 | 无新进程/端口/密钥/防火墙规则；已双向认证、已加密；RustDesk 也把 cliprdr 文件内容流放在现有会话通道上；链路已稳定跑通 12 MB 实测；进度/取消/超时完全可控 |
| SSH/SCP 拉伸通道 | ❌ 不作为首期 | Windows 默认无 SSH 服务端，要启用 OpenSSH Server、配置账号/密钥/防火墙，凭据管理与权限放大；每次粘贴起 `ssh/scp` 进程及其内存/句柄开销；macOS 端需开“远程登录”；两端文件路径映射、进度解析、取消都不可控。与“稳定、少占资源”相反 |
| 独立 payload 连接（KDE Connect 式） | 备选（不实现） | 需要额外端口监听、连接管理、超时重连；对本场景收益低。保留在 `FileTransferChannel` 接口之后，若以后大文件走独立通道可替换 |
| 专用 HTTPS 服务（LocalSend 式） | 不适用 | 那是“显式发文件”的交互，与粘贴触发无关 |

### 4.4 稳定与资源账

- 内存：文件块 **64 KiB**（`filedrag::kChunkSize` / `FileClipboard::kChunkSize`，与 `FCHK` 一致；文本 eager 仍用 `ClipboardSender` 64 KiB 分块）。源端读块、目标端写块后立即释放；不整包 marshall 进内存。
- 磁盘：仅临时目录内 ≤128 MB/任务；先写 `.part`，校验通过再原子改名；新任务/退出/24 h 清旧。
- CPU：无轮询、无 FUSE、无常驻线程；复制时只做 `stat` + 文件清单（毫秒级）；哈希在发送时边读边算。
- 网络：只在“对端粘贴”瞬间使用既有连接；带宽与现状一致，但**不再在复制/切屏时浪费**。

---

## 5. 协议设计（v1.9 草案，决策 2：描述符内容）

沿用 `CCLP`（所有权+seq）与既有 TCP/TLS 连接；新增：

| 消息 | 类型 | 字段 | 说明 |
|---|---|---|---|
| `COFR` | Data | `id(1)`, `seq(4)`, `descriptor` | 文件剪贴板 Offer。descriptor 是紧凑编码：`totalSize(8)`, `fileCount(4)`，每个文件 `relPath(len+utf8)`, `size(8)`, `sha256(32B)`（目录项 `size=-1`）。**只含元数据，不含内容**；含 `FileList` 的剪贴板才发 |
| `CFET` | Command | `id(1)`, `seq(4)` | 目标端粘贴时发起拉取；必须匹配当前 owner 与 seq，否则忽略并回失败 |
| `FCHK` | Data | `id(1)`, `seq(4)`, `fileIndex(4)`, `offset(8)`, `data` | 源端→目标端文件块（**64 KiB** 或余量） |
| `FFIN` | Data | `id(1)`, `seq(4)`, `fileIndex(4)`, `digest(32B)` | 单文件结束 + SHA-256（与 `Source`/`Sink` 校验一致） |
| `FCNL` | Command | `id(1)`, `seq(4)`, `reason(1)` | 取消/失败（`User/Superseded/SourceFailed/VerifyFailed/Timeout` 等），双向可发；接收方终止任务、清理、标红 |

- 进度：沿用 core→GUI 的 `clipboardSending`/`clipboardReceiving`/`clipboardProgress`/`clipboardSent`/`clipboardReceived`，新增 `clipboardFailed(peer, reason)` 驱动弹窗标红 + 状态栏提示；定时器 100 ms 节流不变。
- 协商：Hello/HelloBack 版本 1.9；两端都 ≥1.9 才启用文件新路径；否则文件走旧 eager，文本/图片始终旧路径。
- 选择理由（回应决策 2）：RustDesk 的 `FileGroupDescriptorW` 里也带文件名/大小；哈希值来自 LocalSend 的校验实践（LocalSend 元数据带校验值，接收端校验后才成功）；目录相对路径避免路径注入（拒绝 `..`、绝对路径、Windows 保留名，同 LocalSend/其 fork 的校验思路）。

---

## 6. 平台实现要点（参考成熟做法，M0 原型先验证）

### 6.1 macOS（目标端：粘贴时回调）
- 发布：每文件一个 `NSPasteboardItem`，`setDataProvider`（或 `declareTypes` 旧式 owner）作为惰性提供者（参考 Maccy 的 item 结构 + RustDesk 的 provider）。公开类型 `public.file-url`（Finder 粘贴所需）；图片/文本不在此路径。
- 回调触发后：等待 core 拉取完成（等待期间 GUI 进程弹进度）→ 校验通过 → provider 回调里返回本地临时文件的 file URL 数据（`NSURL.fileURLWithPath(...).absoluteString`）。
- 兜底预案（仅当 M0 证明阻塞 provider 在 Finder 上不稳定）：按 RustDesk 的 `PasteObserver` 思路，provider 立即返回已存在的占位文件 URL，由文件落地观察触发填充；需按 YourDesk 调研的教训验证家目录外目标、延迟粘贴、同名文件、取消（RustDesk 已知限制：仅家目录观察、30 s 超时），不达标就不采用。
- 源端：Offer 阶段只 `lstat` 文件清单+大小；`CFET` 后按 `(fileIndex, offset, len)` 读文件并算哈希。

### 6.2 Windows（目标端：延迟呈现）
- 目标端由 core 的剪贴板窗口持有剪贴板：`EmptyClipboard` → 对要声明的格式逐项 `SetClipboardData(fmt, NULL)`（`CF_HDROP` 等）声明延迟呈现（微软文档机制）；收到 `WM_RENDERFORMAT`（粘贴）→ 发起 `CFET` 拉取 → 等完成后 `SetClipboardData(CF_HDROP, 真实路径的 DROPFILES)`（注意：响应 `WM_RENDERFORMAT` 时不得再次 `OpenClipboard`，文档明确要求）。
- 占位期间返回给系统的必须永远是真实文件路径（先落盘到临时目录）；若拉取失败，返回空/失败，不返回假路径。
- 退出/替换剪贴板时处理 `WM_RENDERALLFORMATS` / `WM_DESTROYCLIPBOARD`：**不做网络等待**，避免关机卡死。
- 备选（若 Explorer 对延迟 `CF_HDROP` 有兼容问题）：SO 107171938 的 OLE 虚拟文件 `IDataObject`（`CFSTR_FILEDESCRIPTOR` + `CFSTR_FILECONTENTS`，`IStream::Read` 按需给块），与 RustDesk cliprdr 的流式模型一致；作为 M0 验证后的替换项，不首期实现。
- 源端：Offer 阶段 `DragQueryFile` 取清单；发送阶段按区间 `CreateFile/SetFilePointerEx/ReadFile`。

### 6.3 两端共同
- 现有 `IClipboard::marshall/unmarshall` 与 `FileList` 格式保留用于文本/图片旧路径；文件路径新增独立的元数据/分块读写函数，互不干扰。
- 现有文件路径的 `fileListTooLarge()` 检查前移：描述符生成时（只 measure，不读内容）就决定是否超过 128 MB，超限直接 `clipboardOverLimit`，不发 Offer。

---

## 7. 状态机

```mermaid
stateDiagram-v2
    [*] --> Local : 本机复制文件（owner=本机, seq=n, 仅元数据）
    Local --> Offered : 鼠标离开 → COFR
    Local --> Local : 本机再复制（seq=n+1，旧 Offer 作废）
    Offered --> Promise : 目标端写入惰性占位
    Offered --> Local : 源端又复制（seq 变）
    Promise --> Fetching : 目标端粘贴（OS 回调）→ CFET
    Promise --> Promise : 目标端本机复制（本地覆盖，远程 Offer 作废）
    Fetching --> Staged : 全部 FCHK 收齐 + 哈希校验通过
    Fetching --> Failed : 无进展 30s / 取消 FCNL / seq 过期 / 断线 / 读失败 / 校验失败
    Staged --> Pasting : 发布真实本地剪贴板 → 返还 OS
    Pasting --> Done : 应用完成粘贴；弹窗 Done，5s 关
    Failed --> [*] : 状态栏提示 + 弹窗标红 + 清临时文件/占位
    Done --> [*]
```

约束：`seq` 单调递增并与 owner 绑定；`CFET(id, seq)` 必须匹配当前 owner+seq；新复制事件立即覆盖并作废旧 Promise/Fetch；同一 `(seq, fileIndex)` 的已落地临时文件可复用于重复粘贴。

---

## 8. 失败与提示规范（决策 4）

| 失败原因 | 状态栏 | 弹窗 |
|---|---|---|
| 源文件消失/变小/读失败 | 提示“文件传输失败：源文件不可用”（带对端名） | 标红（标题不变，行变红 + ✕/错误图标），不自动 5 s 关（用户关或重试后） |
| 校验不符 | 提示“文件校验失败” | 标红，同上 |
| 无进展超时 / 断线 | 提示“文件传输超时/连接断开” | 标红 |
| 用户取消 | 状态栏“已取消” | 关闭（或标红后关，按现有 hide 语义） |
| 超 128 MB | 沿用 `clipboardOverLimit` 提示（不传输） | 不弹 |
| 旧版对端 | 无 | 无（走旧 eager，无弹窗） |

---

## 9. 验收用例

| # | 场景 | 期望 |
|---|---|---|
| A1 | Windows 复制文件，不动鼠标，本机粘贴 | 无弹窗、无网络传输日志；本机粘贴成功 |
| A2 | Windows 复制文件 → 鼠标移到 Mac（不粘贴） | 无 `FCHK`/进度弹窗；Mac 上为**惰性占位**（provider / 延迟 `CF_HDROP`），磁盘上尚无落地文件，Finder 此时 ⌘V 才会拉取 |
| A3 | 续 A2，Mac `⌘V` | 此刻两端出现进度（仅文件）；Mac 临时目录生成文件并校验一致；完成后 Done、5 s 关；Finder 粘出完整文件（大小+SHA-256 比对） |
| A4 | Mac 复制文件 → 移到 Windows（不粘贴） | 无传输、无弹窗 |
| A5 | 续 A4，Windows `Ctrl+V` | 同 A3，Explorer 粘出完整文件 |
| A6 | 文本/图片复制→切屏→粘贴（两方向） | 走旧同步，直接粘贴成功，任何情况不弹窗 |
| A7 | 复制文件后删源文件再粘贴 | 状态栏提示 + 弹窗标红；不粘出残缺/空文件 |
| A8 | 粘贴瞬间源端又复制新文件 | 旧任务失败标红；不出现混合内容；之后粘贴得到新文件 |
| A9 | 超 128 MB | 复制即状态栏提示；无弹窗；粘贴无文件 |
| A10 | 多文件+子目录 | 目录结构与内容一致；校验通过 |
| A11 | 同一文件连续粘贴两次 | 第一次传输、第二次本地命中；进度弹窗行为符合预期 |
| A12 | 粘贴途中取消/断线 | 状态栏+弹窗标红；临时文件与占位清理干净；重连后恢复 |
| A13 | 两端来回切屏多次不粘贴 | 零传输、零弹窗、无残留提示 |
| A14 | 旧版本对端 | 文件走旧 eager，功能不崩；文本/图片正常 |
| A15 | 资源占用（活动监视器 + 日志） | 复制/切屏期间 core 内存无 128 MB 级增长；粘贴传输峰值内存 ≈ 单块级别；无新增常驻进程 |

---

## 10. 里程碑（确认设计后开工）

- **M0 原型验证（先做，2–3 天量级）**：macOS 阻塞 provider 对 Finder 粘贴是否可靠（含线程、超时、取消）；Windows 延迟 `CF_HDROP` 在 Explorer 粘贴是否可靠。依据结果定案 provider 实现（阻塞 vs RustDesk 式占位兜底），不达标不动后面的开工。
- **M1 协议 + 状态机（core）**：`FileClipboardService`、`COFR/CFET/FCHK/FCNL`、`StagingStore`（分块写、哈希、清理）、`FileTransferChannel` 接口 + 现有连接实现；单测（seq 失效、取消、校验、目录、旧协议回退）。
- **M2 文本/图片路径还原**：回滚非文件剪贴板的 `67fb8931a` 改动，恢复原 eager 逻辑；确认其不触发任何弹窗。
- **M3 两端平台适配**：按 M0 结论实现 macOS / Windows 目标端 provider；源端分块读盘 + 哈希。
- **M4 联调与 UI**：IPC `clipboardFailed`、弹窗标红、状态栏提示、取消按钮路径；跑 A1–A15。
- **M5 清理**：删除临时分支代码（`Server::syncClipboards` 对文件的 eager 推送、`Client::leave` 文件发送），保留旧协议回退。

### 10.1 落地进度

| 里程碑 | 状态 | 说明 |
|---|---|---|
| M0 原型 | ✅ | macOS provider 回调 + Windows 延迟呈现均已验证（见 §12.1/§12.2） |
| M1 协议+状态机 | ✅ | `FileClipboard.h/.cpp` + `FileClipboardTests`（10 项） |
| M2 文本/图片还原 | ✅ | `e4c288c86`：非文件剪贴板恢复原 eager 同步，不弹窗 |
| M3 两端适配 | ✅ | `04521d305`/`d25d3394f`/`3b9d6cc2d`：1.9 全链路 + 平台惰性承诺；懒开关 `fileclip::setLazyFileClipboard`（Client 按 protocolMinor≥9 置位；Server `updateLazyFileClipboard` 仅当全部对端支持 1.9 才启用主端懒读） |
| M4 失败/取消/UI | ✅ | 见 §10.2 |
| M5 清理与文档 | ✅ | `67fb8931a` 的“客户端 leave 即发”已由 `e4c288c86` 回滚；当前无残留临时分支（旧协议回退保留）；本文件已同步 |

### 10.2 M4 落地细节（失败、超时、取消）

- **30 s 无进展超时**（`fileclip::kInactivityTimeoutSeconds`）：
  - `Sender`：每发一块重臂一次性定时器；超时 `finish(false, Timeout, 取消=true)` → 发 `FCNL Timeout`；`pump` 还会检查 `fileclip::transferCancelSerial()`。
  - `Receiver`：`stalledFor(30)` 基于 `m_lastActivity`（start/onChunk/onFinish 刷新）。
  - 主端 Server：1 s 周期看门狗 `checkPrimaryReceiveTimeout`（`m_receiveWatchdogTimer`，有接收或发送任务时运行）判接收卡死 → 发 `FCNL Timeout` + `clipboardFailed(owner, receiving, timeout)`；`installPrimaryFilePromise` 的粘贴等待也改为按 `state->lastActivity` 判无进展而非绝对 30 s，大文件持续传输不会误超时。
  - 客户端 `ServerProxy1_9::fetchFilePathsFor` 轮询同样按 `stalledFor(30)` 判。
- **IPC 失败通道**：core → GUI
  - `clipboardFailed = peer,direction,reason`，`direction ∈ {sending, receiving}`，`reason ∈ {source_unavailable, verify_failed, timeout, disconnected, superseded, cancelled, failed}`（`fileclip::cancelReasonToken` 统一映射 `CancelReason`）。
  - `CoreProcess::clipboardFailed` → `MainWindow` → `ClipboardProgressDialog::failTransfer`（行变红 + 错误图标 + 失败文案，**不自动 5 s 关**；`cancelled` 走 `cancelTransfer` 直接移除该行）与 `StatusBar::showClipboardFailed`（状态栏警告图标 + tooltip，30 s）。
- **取消路径**：弹窗在有活动任务时显示 `Cancel` 按钮 → `cancelRequested` → `CoreProcess::cancelClipboardTransfer()` → IPC `clipboardCancel` → `CoreIpcServer` 调 `fileclip::requestTransferCancel()`（原子计数）→ Server 看门狗 / 客户端粘贴轮询 / `Sender::pump` 检测到计数变化后以 `CancelReason::User` 中止并回 `FCNL User`，本机对应行按“已取消”收起并在状态栏提示。
- **其他失败源**：源端读失败（`Source` 抛错）→ `Sender` 发 `FCNL SourceFailed`；接收端分块/摘要校验失败 → 回 `FCNL VerifyFailed` + 本机 `verify_failed`；对端断线 → `cleanupFileClipboardForClient` 对进行中的接收/发送报 `disconnected`；新复制/新抓取取代旧任务 → `superseded`。
- **失败语义**：粘贴回调返回空路径集合，不发布半份文件；临时目录 `abort()` 清理。

### 10.3 Windows：仅真实粘贴才渲染延迟 `CF_HDROP`

- 实测（2026-12-16 A4）：客户端刚执行 `SetClipboardData(CF_HDROP, NULL)` 注册延迟呈现，15 ms 后就有后台程序（Snipaste / 系统剪贴板历史 cbdhsvc）调用 `GetClipboardData(CF_HDROP)`，触发 `WM_RENDERFORMAT`，导致鼠标还没过去按粘贴就开始整份传输。
- 语义实测：`WM_RENDERFORMAT` 处理中不调用 `SetClipboardData` 时，延迟格式**仍保持可用**（`IsClipboardFormatAvailable` 为真），下一次读取会再次收到 `WM_RENDERFORMAT`。因此可以安全拒绝后台读取。
- 实现（`MSWindowsComputer`）：
  - 第一版用 `WH_KEYBOARD_LL` + `WH_MOUSE_LL` 低级钩子记手势，**实测失败**：钩子装在 core 主事件线程上，线程不泵钩子消息导致每次鼠标移动都卡在钩子超时上（鼠标严重卡顿），同时钩子回调根本不触发、`s_lastPasteGestureTick` 恒为 0，所有 `WM_RENDERFORMAT` 都被拒（粘贴无反应）。已废弃低级钩子（commit `71a540d51`）。
  - 现方案：`setFilePromise` 启动一个 5 ms 轮询线程 `watchPasteInput()`，用 `GetAsyncKeyState` 采样（不拦截输入、零延迟开销）：修饰键（Ctrl/Shift/Alt）+ `V`/`Insert` 同时按下，或任一鼠标键按下沿（右键菜单 Paste 的点击）→ 记录 `s_lastPasteGestureTick`；安装时清零。另外在中继输入路径 `MSWindowsDesks::fakeKeyEvent`（`V`/`Insert` 按下且修饰键在）与 `fakeMouseButton`（按下）直接调用 `MSWindowsComputer::noteFilePasteGesture()`，避免注入按键过快时轮询漏采。
  - `onRenderFormat(CF_HDROP)`：若 `pasteGesturePending()` 为假（最近 800 ms 无手势，且当前未同时按住修饰键+`V`/`Insert`），直接返回、不 `SetClipboardData`，只记录一条 debug 日志（`render request without a paste, keeping the offer`）。
  - 真实粘贴（Explorer `Ctrl+V`、`Shift+Insert`、右键菜单 Paste）命中门控后走原有的拉取 → 等待 → `SetClipboardData(真实 DROPFILES)`。
  - 轮询线程在渲染完成、`clearFilePromise`、`onClipboardChange` 失去所有权、`WM_DESTROYCLIPBOARD`、`setClipboard`、析构时停止并 join。
  - 重入保护：`m_filePromiseRendering` 防止等待期间再次进入渲染。
- macOS 侧同样需要门控（§10.4）：注册 promise 后剪贴板管理器会立刻读 `public.file-url`，误触发 CFET/进度。

### 10.4 macOS（Win→Mac 接收端）：⌘V 时拉取，勿在跨屏时写 `public.file-url` promise

- **勿用** `NSFilePromiseProvider` + `NSPasteboard.general writeObjects`：该类面向**拖放**会话，其它 App **⌘V 不会**调 `writePromiseToURL`（Apple 文档/社区与实测一致）；曾用 `public.item` 作 `fileType` 还会在 `writeObjects` 时 **SIGSEGV**（GUI 显示「Deskflow 未在运行」）。
- **勿在**鼠标回到 Mac 时往粘贴板写 `NSPasteboardTypeFileURL` 的 `NSPasteboardItemDataProvider`：
  - 剪贴板助手/历史在 **~20–100 ms** 内就会读 `public.file-url`；
  - 回调里**不写数据**时，AppKit 常认为该类型已兑现，**真 ⌘V 不再回调**（日志只有 `announced ok=1`，无 `primary pasted, fetching`）；
  - 为补救而 **republish**（反复 `writeObjects`）会触发本机 `checkClipboards` → 误 `grab`、粘贴板 flavour 异常（`failed to list clipboard flavours`）。
- **现方案（2026-12-16 用户验收通过）**：`OSXComputer::setFilePromise` 跨屏时**仅内存登记 offer**，粘贴板只写一行 **NSString 提示**（非 file-url）；Quartz **event tap** 在目标 App 之前收到 **⌘V** → `dispatch_sync` 主线程 `fulfillPendingFileOfferForPaste()` → Server `fetch`/`CFET` → `writeObjects(NSURL)` → 再把按键交给应用。等待传输时主线程用 `QEventLoop::processEvents`（§12.1）。`m_ignoreClipboardChangeCount` + `s_filePromiseContext` 避免把提示/拉取结果当成用户新复制。
- **未覆盖**：菜单栏「粘贴」、部分非 ⌘V 手势（若需要可仿 Windows 记鼠标/修饰键手势后再拉取）。
- **阶段机（`OSXComputer::LazyClipboardPhase`，日志带 `phase=`）**：
  - `Normal`：常规轮询，本机复制 → `ClipboardGrabbed` → Mac→Win `primary offered`。
  - `AwaitingRemotePaste`：Win→Mac 已在内存登记 offer，**不改写**系统粘贴板（避免提示文本被当成用户 Text 复制）；`changeCount` 未变则轮询直接 return，**只认 ⌘V** 拉取；`changeCount` 变化则视为本机新复制，丢弃远程 offer。
  - `IgnoringOwnPasteboardWrite`：⌘V 兑现写入 `NSURL` 后短时忽略轮询，避免把刚写入的文件误报为本机 grab；此后 `changeCount` 再变则回到 `Normal`。

---

## 11. 遗留风险（设计已给对策）

1. Win→Mac 已改为 ⌘V 主动拉取（§10.4），不再依赖跨屏时的 pasteboard provider；菜单「粘贴」仍待补。Mac→Win 仍用延迟 `CF_HDROP` + 手势门控（§10.3）。
2. Windows 延迟 `CF_HDROP` 在部分第三方文件管理器（非 Explorer）兼容未知（M0 验证；兜底 OLE 虚拟文件）。
3. 粘贴同步等待期间，发起粘贴的应用会转圈直到传输完成（这是“粘贴才传”的固有代价；GUI 弹窗独立进程不卡，可取消；≤128 MB 局域网预期数秒内）。
4. 剪贴板管理器/历史工具读取剪贴板：实测 Windows 上 Snipaste 与系统剪贴板历史会在 `SetClipboardData(CF_HDROP, NULL)` 后 ~15 ms 立即 `GetClipboardData`，触发 `WM_RENDERFORMAT` 导致“未粘贴就传输”。已通过粘贴手势门控修复（见 §10.3）；第三方工具若在用户粘贴手势后 800 ms 内读剪贴板仍有极小概率误触发。

---

## 12. M0 实测结论（原型验证，已通过）

### 12.1 macOS（provider 回调 — 原型；Win→Mac 生产路径见 §10.4）
- 原型：`NSPasteboardItemDataProvider` 写 `public.file-url`；读取方 `[NSPasteboard readObjectsForClasses:@[NSURL]]` 被同步阻塞，直到回调返回数据。
- `public.file-url` 的原始数据就是 URL 的 UTF-8 字节；只声明该类型，NSURL 读取即成功。
- **回调运行在 owner 主线程**：直接在回调里等待会卡死 owner 的事件循环（core 的网络事件派发也在该线程）。原型验证**嵌套事件循环泵**可行：等待 2 s 期间主循环 timer 照常触发，读取方 2 s 后拿到 URL。
- 结论：core 侧 provider 内用嵌套 `QEventLoop`（防重入 + 30 s 超时 + 可取消）等待拉取完成，再返回真实本地临时文件 URL。
- 系统辅助功能未授权，无法脚本驱动 Finder 真粘贴；Finder 手工验收留 M4。

### 12.2 Windows（delayed rendering）
- 原型（`SetClipboardData(CF_HDROP, NULL)` 登记延迟呈现；隐藏窗口处理 `WM_RENDERFORMAT`）：
  - `GetClipboardData` 同步触发 owner 的 `WM_RENDERFORMAT`（主线程），返回真实 `CF_HDROP` 后读取方拿到 `C:\Users\...\a.txt`。
  - 在消息处理里 `Sleep` 会卡主线程消息循环；原型用消息泵（`PeekMessage/DispatchMessage`，Qt 下为嵌套事件/消息泵）等待 1.5 s 期间 timer 照常触发，随后 `SetClipboardData(real)` 成功。
  - 响应 `WM_RENDERFORMAT` 时不得再次 `OpenClipboard`；按 `wParam` 格式分别填充；`WM_RENDERALLFORMATS`（退出/关机）不做网络等待。
- 结论：Windows 目标端用延迟呈现 + 消息泵等待，语义与 macOS 一致。

### 12.3 M1 已落地（`FileClipboard.h/.cpp` + `FileClipboardTests`）
- 协议消息：`COFR%1i%4i%s`（描述符=manifest，仅路径/大小/类型）、`CFET%1i%4i`、`FCHK%1i%4i%4i%4i%4i%s`（entry、offset hi/lo、块数据）、`FFIN%1i%4i%4i%s`（文件结束+32B SHA-256）、`FCNL%1i%4i%1i`（取消原因）。
- `Source`：复用 `filedrag::Manifest/FileReader`，按 64 KiB 流式读并逐文件算 SHA-256，含偏移统计。
- `Sink`：复用 `filedrag::FileWriter` 落到临时目录（`.part`→校验后改名），校验顺序/大小/偏移/摘要；`complete()`、`stagedItems()`、`keep()`、`abort()`。
- 单测 8 项全过：描述符往返、Source 流式读+摘要、Sink 全流程落盘、偏移乱序拒绝、摘要不符拒绝、超大块/非法条目拒绝。

---

## 13. 协议顺序、所有权与回归修复（实现备忘）

### 13.1 `kMsgCClipboard`（grab）与 `COFR` 的竞态

Client 复制文件时**在同一 TCP 流上先发 grab、紧接着发 COFR**（`Client::handleClipboardGrabbed` → `onGrabClipboard` → `sendClipboard` → `onFileOffer`）。Server 侧：

- `recvGrabClipboard` 把 `ClipboardGrabbed` **入事件队列**（异步）；
- `recvFileOffer` 在 `parseMessage` 里**同步**调 `Server::onFileClipboardOffer`。

因此 COFR 常先于 grab 处理，此时 `m_clipboards[id].m_clipboardOwner` 仍指向 **Primary（Mac 屏名）**，旧逻辑会因 owner 不匹配直接丢弃 offer（Win→Mac 粘贴无反应）。

**修复**（`onFileClipboardOffer`）：

1. 仅当发送方**曾是 owner** 时用 `seq < m_clipboardSeqNum` 判过期（与 `handleClipboardGrabbed` 注释一致：换电脑后 seq 不可横向比较）。
2. 若发送方不是 owner 且当前 owner **仍是 Primary**，视为「COFR 先于 grab」：先 **adopt** 发送方为 owner，再安装 `m_fileOffer`。
3. 若当前 owner 已是另一台 Client（非 Primary），拒绝 offer，避免乱序包误采纳。

随后到达的 grab 为 **same-owner**（已在 COFR 中 adopt），`handleClipboardGrabbed` **不得**因 same-owner grab 清空 `m_fileOffer`（否则 offer 刚装上就被擦掉）。

### 13.2 `clipboardData` 与 `m_clipboard.marshall()` 分叉

`syncClipboards` 判断「eager 文本/图片是否取代 COFR」时，必须比对 **`clipboardData`（上次提交的字节）**，不能对内存里的 `Clipboard` 再 `marshall()`：Primary 上 `setClipboard` 后内存里可能仍是旧 PNG，而 `clipboardData` 已是 Win 发来的 COFR descriptor，误判会清掉 file offer。

### 13.3 GUI ↔ core IPC

进度/失败走 `CoreIpc`；**只重启 core 不重启 GUI** 时弹窗不会出现（传输仍可能成功）。运维应保证单实例 GUI+core（见 `tools/ai/mac-start.sh --restart`、`docs/dev/cursor_mac_ops.md`）。

### 13.4 代码索引（复核用）

| Concern | 位置 |
|---|---|
| 分类文件 vs eager | `Client::sendClipboard`、`Server::onClipboardChanged` + `clipboardMarshalledWithoutFiles` |
| 鼠标静止同步 | `syncClipboardsWhenMouseIdle`、`msUntilMouseIdle`、`syncClipboardsBeforeInput` |
| Mac Win→Mac 粘贴 | `installPrimaryFilePromise` → `OSXComputer::setFilePromise`（内存 offer）→ **⌘V** `fulfillPendingFileOfferForPaste` → `ServerFileFetchRequest` / `CFET` |
| Win 粘贴拉取 | `MSWindowsComputer::onRenderFormat` + `ServerProxy1_9::fetchFilePathsFor` |
| Win 后台读路径 | `MSWindowsComputer` 读路径线程（纯文件复制、不发 eager） |
| Mac 截图→Win eager | Primary grab 后 `onClipboardChanged`（`39589cdb2` 一类修复） |

### 13.5 Win→Mac 文件粘贴回归（2026-12-16，已修复）

**症状**：Mac 复制→Win、双向文本/截图正常；仅 **Windows 复制文件 → Mac ⌘V** 无反应（或 core 崩溃后 GUI「未在运行」）。日志常见：COFR/`installing lazy promise`/`announced ok=1` 之后长时间无 `primary pasted, fetching`。

**原因链（按尝试顺序，均与「弹窗只在真粘贴时出现」的改造相关，非上游 Deskflow 原版行为）**：

| 阶段 | 做法 | 结果 |
|------|------|------|
| A | 跨屏写 `NSPasteboardItemDataProvider` + 助手误读时不写数据 | 误读消耗 promise，⌘V 不再回调 |
| B | 加粘贴手势门控，误读不 `CFET` | 跨屏不误传，但粘贴仍无回调 |
| C | `NSFilePromiseProvider` 写系统剪贴板 | **⌘V 根本不回调**；`public.item` 还导致 core 崩溃 |
| D | 误读后 republish `writeObjects` | 与助手形成读→发循环；触发 `clipboard changed` 误 grab，状态更差 |
| E | **终版 §10.4** | 跨屏不写 file-url；⌘V 在 event tap 里先 `CFET` 再写真实 `NSURL` |

**验收日志关键字**：`registered … remote file(s) in memory` → `⌘V with a pending remote file offer` → `primary pasted, fetching` → `fulfilled paste with N file URL(s)`。

**与 Windows 对称性**：Win 用 **延迟 CF_HDROP + `WM_RENDERFORMAT` 手势门控**（可拒绝渲染且格式仍可用）；Mac 上 **无法**用同样手段拒绝 `public.file-url` 误读而不破坏真粘贴，故接收端改为 **不在跨屏时注册 file-url**，只在 **⌘V** 时主动兑现。
