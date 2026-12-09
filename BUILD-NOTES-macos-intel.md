# macOS (Intel) 本地构建笔记

本文记录在 **Intel Mac（x86_64）+ macOS 15.7.9** 上从零构建本仓库、
并解决 macOS 辅助功能（TCC）授权问题的完整步骤与踩坑点。

面向的场景：需要在本地编译带补丁的 Deskflow，且**没有** Apple 开发者证书。

---

## 1. 为什么要打这个补丁

macOS 服务端启动时，`deskflow-core` 会从 **QThread** 调用 TIS/TSM
（Text Input Sources / Text Services Manager）API：

```
ServerApp::initServer
  → createComputer
    → OSXComputer::OSXComputer
      → AppUtilUnix::getKeyboardLayoutList()
        → TISCreateInputSourceList   ← 在这里 abort
```

崩溃特征（`~/Library/Logs/DiagnosticReports/deskflow-core-*.ips`）：

```
"asi" : {"HIToolbox":["ABORT -> Text Input Sources or Text Services Manager API
          is being called in two threads concurrently. ..."],
         "libsystem_c.dylib":["abort() called"]}
exception: EXC_CRASH (SIGABRT) / Abort trap: 6
```

**根因不是锁失效**：`g_tisMutex` 是 C++20 的 `inline std::mutex`，全局唯一、确实共享。
问题是**锁粒度太细** —— `AppUtilUnix::getKeyboardLayoutList()` 对每次 TIS 调用
各锁一次：

```cpp
{ lock_guard lock(g_tisMutex); kbds = TISCreateInputSourceList(...); }   // 锁 → 解
for (...) {
  { lock_guard lock(g_tisMutex); langs = TISGetInputSourceProperty(...); } // 再锁 → 再解
}
```

HIToolbox 的断言检查的是「**两个不同线程调用过 TIS**」，不要求时间上重叠，
所以即使完全串行也会 abort。

**修复**（本分支 `fix/macos-tis-main-queue`）：在 `src/lib/platform/OSXAutoTypes.h`
加入 `runOnMainQueue()`，用 `dispatch_sync_f(dispatch_get_main_queue(), ...)`
把所有 TIS/TSM 调用切到主队列执行。

上游有三次同类尝试，均被关闭未合并：
[#10185](https://github.com/deskflow/deskflow/pull/10185)、
[#9925](https://github.com/deskflow/deskflow/pull/9925)、
[#10321](https://github.com/deskflow/deskflow/pull/10321)。

**连带问题**：GUI 崩溃后**不会自动拉起 core**，一次 abort = 长时间全断。

---

## 2. 依赖获取（Intel Mac 的坑）

Homebrew 现在**没有 x86_64 macOS 的 bottle**（`qt`、`cmake`、`openssl@3` 全都没有），
只能从源码编译，Qt 尤其要数小时。替代来源：

> **本机实际路径**：项目根 = `/Volumes/NhgWork/01-work/99-我的资料/MyProgram/001-Deskflow`
> 下面命令里的 `$PROJ` / `$QTDIR` 请按此替换。

```bash
PROJ="/Volumes/NhgWork/01-work/99-我的资料/MyProgram/001-Deskflow"
QTDIR="$PROJ/Qt"
```

| 依赖 | 来源 | 说明 |
|---|---|---|
| Qt ≥ 6.7 | **aqtinstall** | `pip install aqtinstall`；`aqt install-qt mac desktop 6.12.1 clang_64 --archives qtbase qtdeclarative qtsvg qttools qttranslations --outputdir "$QTDIR"` |
| CMake | **PyPI wheel** | 下载 `cmake-4.5.1-py3-none-macosx_10_10_universal2.whl` 后 `unzip` 手动取二进制 |
| Ninja | pip | `pip install ninja` |
| OpenSSL ≥ 3.0 | 已有即可 | 需要**静态库**（Apple 平台 `set(OPENSSL_USE_STATIC_LIBS TRUE)`）；macOS 自带的是 LibreSSL，不满足 |

**Qt archive 的三个坑**：

1. `qtbase_*.qm`（构建翻译文件需要）在 **`qttranslations`** archive 里，不在 qtbase
2. `lupdate` 依赖 **QtQml.framework**，在 **`qtdeclarative`** archive 里，
   缺了会在翻译步骤 `Abort trap: 6`
3. `qtsvg` 用于 SVG 图标

> `aqt list-qt mac desktop --archives 6.12.1 clang_64` 可列出全部 archive。
> 版本对齐依据：上游 CI `.github/workflows/continuous-integration.yml` 用 `qt-version: 6.12`。

**Qt 务必装在永久位置**，**不要放 `/tmp`** —— `/tmp` 会被系统清理，app 重启后即失效。
本机装在 `$PROJ/Qt`（外置卷）。

---

## 3. 编译

```bash
cd "$PROJ/deskflow-src"
cmake -S . -B build-ninja -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH="$QTDIR/6.12.1/macos" \
  -DAPPLE_CODESIGN_DEV="Deskflow Local Dev" \
  -DBUILD_INSTALLER=OFF \
  -DSKIP_BUILD_TESTS=ON
ninja -C build-ninja -j8      # 8 线程约 3 分钟
```

> ⚠️ 改了 `CMAKE_PREFIX_PATH` 就必须**清空 build 目录重新 configure**，
> CMake 会缓存 `find_file` 的结果（`_QT_QM_FILE` / `DEPLOYQT` 等），不会自动跟着变。
> 本机 Qt 从 `~/Qt` 迁到 `$PROJ/Qt` 后就是这样踩的坑。

**必须指定 `-G Ninja`** —— 默认生成 Unix Makefiles，没有 `build.ninja`。

**必须手动跑 macdeployqt** —— `BUILD_INSTALLER=OFF` 会跳过 deploy 步骤，
bundle 里没有 `Contents/Frameworks`，而 rpath 是 `@loader_path/../Frameworks`，
直接启动会 dyld 报错：

```bash
~/Qt/6.12.1/macos/bin/macdeployqt build-ninja/bin/Deskflow.app -no-codesign
```

> macdeployqt **不认自签名身份**（`-codesign "xxx"` 报 `Missing code signing identity`，
> `-c` 参数不存在）→ 用 `-no-codesign`，之后自己统一签名。

---

## 4. 签名

没有 Apple 证书时用**自签名**：

```bash
openssl req -x509 -newkey rsa:2048 -nodes \
  -keyout dev.key -out dev.crt -days 3650 \
  -subj "/CN=Deskflow Local Dev" \
  -addext "keyUsage=digitalSignature" \
  -addext "extendedKeyUsage=codeSigning" \
  -addext "basicConstraints=critical,CA:FALSE"

security import dev.crt -k ~/Library/Keychains/login.keychain-db -T /usr/bin/codesign -A
security import dev.key -k ~/Library/Keychains/login.keychain-db -T /usr/bin/codesign -A
# ⚠️ 必须再加信任，否则 find-identity 仍是 0
security add-trusted-cert -r trustRoot -k ~/Library/Keychains/login.keychain-db dev.crt

security find-identity -v -p codesigning login.keychain-db   # 应显示 1 valid identity
```

> **PKCS12 导入会失败**（`MAC verification failed`）——macOS 读不了 OpenSSL 3 的
> PBES2/AES 格式。用 PEM 分开导入证书和私钥。

签名 bundle：

```bash
codesign --force --deep --options runtime \
  --entitlements src/apps/res/entitlements-dev.plist \
  --sign "Deskflow Local Dev" \
  build-ninja/bin/Deskflow.app
```

`entitlements-dev.plist` 里的 `com.apple.security.cs.disable-library-validation` 是必需的
（本地构建的 app 要加载外部 Qt 库）。

**为什么用自签名而不是 adhoc**：adhoc 签名的 TCC 锚定在 **CD hash**（随二进制内容变化），
每次重新编译都要重新授权一次。自签名证书的 DR 是
`identifier "..." and certificate leaf = H"..."`，**跨重建稳定**，只需授权一次。

---

## 5. ⚠️ macOS 辅助功能授权：真正的大坑

这是整个流程里最难的部分，两条独立的规则都会绊人。

### 5.1 TCC 按「responsible process」归因，不按可执行文件路径

macOS 把辅助功能权限归给**责任链顶端的那个 app**：

- app 用 `posix_spawn` / `NSTask` / `fork+exec` 拉起的子进程**留在责任链内**，
  子进程的 TCC 检查**用父 app 的授权来回答**
- 所以**只需要授权 `.app` 包本身**，core 由 GUI 拉起会自动继承
- 反过来，从终端 / `launchctl asuser` / 沙箱里**直接跑 `deskflow-core`**，
  responsible process 是终端 → **必然报 `assistive devices does not trust this process`**。
  ⚠️ **用这种方式测 AX 权限是结构性错误的**，不要据此判断签名有没有问题
- macOS 15 另有已知问题：对 CLI 二进制「面板添加但 TCC 数据库没写入，面板条目只是 UI 状态」
  → **手动加可执行文件条目没用**

**正确做法**：辅助功能 + 输入监控各加一次 **`Deskflow.app` 包本身**，
然后从 Finder / Launchpad **双击启动**（GUI 自己成为 responsible process）。

### 5.2 换全新路径 + 全新 bundle id，避开陈旧 csreq

TCC 存的是 **csreq（代码签名要求）**。新旧版本的 core 签名 identifier **完全相同**
（都是 `deskflow-core`，注意**不是** bundle id `org.deskflow.deskflow`），
所以同一路径的授权记录会沿用**官方 Developer ID 版**存下来的 csreq：

| 版本 | designated requirement |
|---|---|
| 官方 | `identifier "deskflow-core" and anchor apple generic and certificate leaf[subject.OU] = "5QCJCX8C37"` |
| 自签 | `identifier "deskflow-core" and certificate leaf = H"b8a5..."` |

**自签证书永远满足不了 `anchor apple generic`** → 即使界面里开关是蓝的，
`AXIsProcessTrusted()` 仍返回 false。

解法：**换全新路径 + 全新 bundle id**，让 TCC 无法复用旧记录：

```bash
APP="$PROJ/Deskflow-TIS.app"
cp -R build-ninja/bin/Deskflow.app "$APP"
/usr/libexec/PlistBuddy -c "Set :CFBundleIdentifier org.deskflow.deskflow.tis" \
  "$APP/Contents/Info.plist"
# 改 bundle id 后必须重签
codesign --force --deep --options runtime \
  --entitlements src/apps/res/entitlements-dev.plist \
  --sign "Deskflow Local Dev" "$APP"
```

验证 csreq 是否可满足：

```bash
codesign -d -r- "$APP/Contents/MacOS/deskflow-core" | tail -1
codesign --verify --strict -R='identifier "deskflow-core" and certificate leaf = H"<你的证书SHA1>"' \
  "$APP/Contents/MacOS/deskflow-core"   # 无输出 = 满足
```

> ⚠️ 改 bundle id 后**必须重签**，否则 bundle 的封印与 Info.plist 不一致，
> `codesign --verify` 会失败。
>
> ⚠️ **换了路径之后要重新在系统设置里授权**：辅助功能的授权是按
> **responsible process（bundle id）** 匹配的，bundle id 没变则授权保留；
> 但如果 macOS 弹出了「想要控制这台电脑吗」，说明它按新路径重新要了一次，
> 在「辅助功能」「输入监控」里重新添加 `$APP` 即可。

---

## 5.3 本机安装布局（2026-12-09 迁移后）

全部集中在 `001-Deskflow` 目录：

```
001-Deskflow/
├── Deskflow-TIS.app/          ← 补丁版程序本体（1.27.0.9999，自包含 Qt，直接双击启动）
├── backup/
│   └── Deskflow.official-1.27.0.app/   ← 官方 1.27.0，回退用
├── deskflow-src/              ← git 仓库（含本补丁 + 构建文档）
├── deskflow-tis-fix/          ← 原始补丁 diff + master 源码快照
├── Qt/                        ← Qt 6.12.1 clang_64（仅编译用）
└── aqtinstall.log             ← Qt 安装日志
```

**运行期配置仍在用户目录**（不要动）：

| 用途 | 路径 |
|---|---|
| 主配置 | `~/Library/Deskflow/Deskflow.conf` |
| 服务端拓扑 | `~/Library/Deskflow/deskflow-server.conf` |
| TLS 证书 | `~/Library/Deskflow/tls/deskflow.pem` |
| 受信客户端指纹 | `~/Library/Deskflow/tls/trusted-clients` |
| 日志 | `~/deskflow.log` |
| 自签名证书 | `~/Library/Deskflow/deskflow-dev.{key,crt}` |

> ⚠️ **外置卷不被 Spotlight 索引**（`mdutil -s /Volumes/NhgWork` →
> `Indexing and searching disabled`），所以 **Cmd+空格搜不到这个 app**，
> 只能从 Finder 里双击启动。LaunchServices 里的注册是有的，
> 用 `open -a Deskflow-TIS` 可以启动。

---

## 6. 排查用配置

`~/Library/Deskflow/Deskflow.conf`：

```ini
[log]
toFile=true
file=/Users/<user>/deskflow.log
level=Debug        # 排查期用 Debug；修完降回 Info，否则日志暴涨

[server]
enableHeartbeat=true    # 默认 false：对端失联感知不到，易静默掉线
heartbeat=5000

[core]
preventSleep=true       # 默认 false：合盖/睡眠直接断 TCP
```

⚠️ **Deskflow 退出时会写回配置**，运行中直接改文件会被覆盖。
正确顺序：**先退出 Deskflow → 再改配置 → 再启动**。

---

## 7. 已知残留问题

- `WARNING: can't get the active group, use the first group instead`
  出现在启动时。这是**输入法布局映射**的提示（拼音输入源不在可选布局表里），
  与上面的崩溃是**两码事**，补丁修的是 abort 崩溃。

## 参考

- 上游构建文档：[`docs/dev/build.md`](dev/build.md)
- macOS codesign 说明：[`cmake/MacCodesign.cmake`](../cmake/MacCodesign.cmake)
- 相关 issue：[#9731](https://github.com/deskflow/deskflow/issues/9731)、
  [#9924](https://github.com/deskflow/deskflow/issues/9924)
