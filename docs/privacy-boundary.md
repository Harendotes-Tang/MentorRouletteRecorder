# 隐私与硬边界 / Privacy and Hard Boundary

> 本文件定义本项目**绝不做**的事。其中的条目是硬约束，而非建议。
> `scripts/verify.ps1` 调用 `tools/static-boundary-check/check.py` 强制检查这些约束，
> 检查失败即视为构建失败。新增允许的行为或扩大允许范围前，必须先更新本文件并说明理由。

## 1. 定位

**本软件被动观察本机的网络流量，并将观察结果写入本机的一个 SQLite 文件。**

出站网络请求只有五类例外，均由采集服务发起：

- **共享校准获取**：游戏更新后本机没有可用档案时（以及 §8.2 所列在用档案仍读取索引的两种情形），
  从固定公开仓库及其镜像只读下载其他玩家分享的校准，每次先尝试 GitHub（§8.2）。
- **在线语音合成**（**默认关闭**）：用户开启后，播报时将本次要播报的文字发送给用户选定的语音服务，并取回音频（§8.3）。
- **更新检查与用户主动下载**：启动时及持续运行期间定期检查更新（频率见 §8.4），先读取本项目 GitHub 发布元数据，失败时读取 GitCode 的有界发行版清单与元数据，与本软件自身的版本比较；
  发现新版本时仅在界面上提示一句（§8.4）。只有用户点击「下载安装包」后，采集服务才从本项目发布页下载该版本的
  安装程序及其公布的 SHA-256，两者一致才保留文件；只有用户再点击「立即安装」后，桌面端才启动该安装程序并随即退出（§8.6）。
  不自动下载，不自动安装。另有截图识别组件，仅在用户选择下载时获取同一项目的固定附件（§8.9）。
- **副本社区（提醒与宏）**（共享库下载**默认关闭**）：用户打开「允许共享库联网」后，只在打开「共享库」或手动刷新时
  从固定公开仓库及其镜像只读下载公开条目，同一次刷新另读取同一来源的点赞数文件 `likes.json`；用户点击查询「投稿进度」时，只把所填的 Issue 编号发往 GitHub 查询该 Issue 的状态（§8.7）。
  以 `--maintainer-tools` 启动且提供了核验凭据时，维护者点击核验更新会请求固定公开仓库的 GitHub Actions API（§8.7「维护者核验」）。
  软件内直接投稿（GitHub 登录后由采集服务提交 Issue）只存在于配置了 GitHub 应用的构建中，目前发布的版本均未配置；
  投稿因此在用户自己的浏览器中进行，由用户粘贴并提交（§8.7）。
- **导随池**（默认关闭）在首次同意后，从同一公开数据仓库只读下载所选区服的副本名单。权限独立于提醒与宏，详见 §8.8。

除该条播报文字外，本软件不向任何地方上传数据。唯一的例外只存在于配置了 GitHub 应用的构建中（目前没有）：
用户主动投稿时，采集服务以用户的 GitHub 账号提交用户确认过的条目（§8.7）。

安装程序另有一次下载：仅在安装过程中、且本机没有 Npcap 时，从 Npcap 官方站点下载其官方安装程序（§8.5）。
安装完成后运行的软件不再涉及这一下载。

## 2. 禁止清单（Hard NO）

| # | 禁止事项 | 静态检查规则 |
|---|---|---|
| 1 | 不做 ACT / Dalamud 插件，不以插件形态挂载到任何第三方宿主 | 人工评审 |
| 2 | 不进行进程注入 | `INJ-*` |
| 3 | 不读写其他进程的内存、不在其中分配内存或修改内存保护、不创建远程线程或投递 APC、不安装窗口钩子或事件钩子：`ReadProcessMemory` / `WriteProcessMemory` / `VirtualAllocEx` / `VirtualProtectEx` / `CreateRemoteThread` / `QueueUserAPC` / `SetWindowsHookEx` / `SetWinEventHook`（其 `WINEVENT_INCONTEXT` 方式会把调用方的 DLL 映射进目标进程，因此整个函数一律禁止），以及对应的 `Nt*` / `Zw*` 原语、`RtlCreateUserThread` 与转储进程内存的 `MiniDumpWriteDump` | `INJ-001`…`INJ-006` |
| 3b | 不打开游戏进程或其线程的句柄：不调用 `OpenProcess`（含 `NtOpenProcess` / `ZwOpenProcess`）/ `OpenThread`（含 `NtOpenThread` / `ZwOpenThread`）/ 按窗口取进程句柄的 `GetProcessHandleFromHwnd` / 逐个打开进程的 `NtGetNextProcess`（含 `ZwGetNextProcess`）/ `DebugActiveProcess`（含 PowerShell 的 `Debug-Process`）/ `Process.EnterDebugMode`，不使用内部会打开目标进程句柄的 `Process` 成员（`MainModule` / `Modules`、`StartTime`、`HasExited`、`WaitForExit`、`Kill`、`Handle`、`Process.GetProcessById` 等；属性模式与对象初始化器中的写法同样拒绝，PowerShell 管道中不带点号点名这些成员的写法（`Get-Process \| Select-Object StartTime`、`ForEach-Object Kill` 等）也在其列），也不使用会打开线程句柄的 `ProcessThread` 成员（`PriorityLevel`、`IdealProcessor`、`ResetIdealProcessor`）、读取其他进程模块表或堆列表的 Toolhelp 快照（`TH32CS_SNAPMODULE` / `TH32CS_SNAPALL` / `TH32CS_SNAPHEAPLIST`、`Module32First` / `Module32Next`、`Heap32ListFirst` / `Heap32ListNext` / `Heap32First` / `Heap32Next`）与 `Get-Process` 的 `-Module` / `-FileVersionInfo` / `-IncludeUserName` 参数，以及其提供程序会打开所列每个进程的 WMI 类 `Win32_Process` / `CIM_Process`。涉及进程、窗口与网络的操作系统查询只允许下列几类，均不打开任何进程的句柄：内核进程表（`NtQuerySystemInformation` 的 `SystemProcessInformation` 快照读取进程编号、映像名、创建时间与所属 Windows 会话编号，只认与采集服务处于同一会话的游戏进程；`SystemProcessIdInformation` 读取单个进程的镜像路径）、系统 TCP 表（`GetExtendedTcpTable`）、系统路由表（`GetBestInterface`，与任何进程无关）、本机网卡列表（`NetworkInterface.GetAllNetworkInterfaces`，读取网卡名称、状态与地址，与任何进程无关）、网卡地址与可用性的变化通知（.NET 的 `NetworkChange.NetworkAddressChanged` / `NetworkAvailabilityChanged`，只等待系统的变化通知、不收发数据，用于在网卡变化后重新寻找网络路径），以及桌面端在「点选游戏窗口」期间读取前台窗口所属的进程编号（`GetForegroundWindow` / `GetWindowThreadProcessId`）。本软件对自身进程的操作见 §2.1 | `INJ-007` `INJ-008` `INJ-009` |
| 4 | 不发送任何数据包（`pcap_sendpacket` / `pcap_inject`、libpcap 的发送队列、Packet.dll 的 `PacketSendPacket`、SharpPcap 的 `SendPacket` / `SendQueue`），抓包严格只读 | `CAP-001` `CAP-002` |
| 4b | 只用 Npcap/WinPCap 抓包实现，不用 raw socket 实现；不直接加载 pcap 原生库（`DllImport` / `LibraryImport` / `NativeLibrary.Load` / `LoadLibrary` / `QLibrary`），抓包只经由 SharpPcap 的 Npcap 设备 | `CAP-003` `CAP-004` `CAP-006` |
| 4c | 不把原始报文写成抓包文件（`pcap_dump*`、SharpPcap 的 `CaptureFileWriterDevice`） | `CAP-005` |
| 5 | 不做游戏自动化、不模拟输入（`SendInput` / `SendKeys` / `keybd_event` / `mouse_event`）、不向窗口投递或发送消息（`PostMessage` / `SendMessage` 系列、`Process.CloseMainWindow`，以及经 `SendMessageTimeout` 向主窗口发送 `WM_NULL` 的 `Process.Responding`）、不代替玩家操作 | `AUT-001` |
| 6 | 不做任何反检测、反封禁、隐藏自身、混淆特征的处理 | 人工评审 |
| 7 | 无遥测、无使用统计、无崩溃上报；不在用户点击之前下载或安装更新：安装程序只在用户点击「下载安装包」后由采集服务下载、经核对发布时公布的 SHA-256 后保留，只在用户再点击「立即安装」后由桌面端经系统外壳启动，随后本软件退出；采集服务从不执行所下载的文件，替换本软件文件的是用户启动的安装程序，而不是运行中的本软件（§8.6）。运行时允许的出站请求包括 §8.2 的只读共享校准获取、§8.3 的可选在线语音合成、§8.4 与 §8.6 的更新检查及主动下载，§8.7 的副本社区内容刷新、授权与主动投稿，以及 §8.8 的导随池下载。请求只经由专用 HTTP 客户端发出，不直接使用套接字或域名解析接口；脚本与 QML 不自行下载或请求网络资源（CI 工作流中登记在案的一行除外，见 §2.1），任何代码不以 XML 读取接口从远程地址加载，Python 工具不自行联网或监听（开发期的数据表生成器与 CI 专用 Release 镜像工具除外，见 §2.1）。唯一的另一处联网在安装程序中：本机没有 Npcap 时下载其官方安装程序（§8.5） | `NET-006` `NET-007` `NET-008` `NET-009` `NET-010` |
| 8 | 无本软件自己的服务器、无本软件自己的账号体系、无用户数据同步或上传。共享校准存放于固定公开 GitHub 仓库及其 GitCode 镜像（§8.2），本软件只读获取；发布由玩家在浏览器中提交 Issue、由仓库的 Action 完成，本软件不发送数据。副本社区（§8.7）的共享库同样只读获取；投稿由玩家在浏览器中提交 Issue，查询投稿进度时只发送 Issue 编号。使用玩家 GitHub 账号的软件内直接投稿只存在于配置了 GitHub 应用的构建中，目前发布的版本均未配置。在线语音合成（§8.3）发往用户选定的语音服务（Azure 语音，或用户填写地址的 OpenAI 兼容接口），发送内容仅为本次要播报的文字，密钥由用户自行提供 | `NET-006` `NET-007` `NET-008` `NET-009` |
| 9 | 不监听任何 HTTP / TCP / WebSocket / gRPC 端口，也不直接使用 TCP / UDP / QUIC 套接字；进程间通信**只用命名管道** | `NET-001`…`NET-005` `NET-008` `NET-010` |
| 10 | 不长期存储原始报文负载 | 见 §5 |
| 11 | 不从 AGPL 项目复制代码 | 见 §7 |
| 12 | 不在没有证据的情况下猜测 opcode / 结构偏移 | 见 [protocol-profile-format.md](protocol-profile-format.md) |
| 13 | 客户端版本未知时 **fail-closed**：不解析、不记录 | 见 §6 |
| 14 | 不内置、不分发 Npcap；运行中的软件从不下载 Npcap。安装程序仅在安装过程中、且本机没有 Npcap 时，下载固定版本、校验 SHA-256 的 Npcap 官方安装程序并启动它，由用户在 Npcap 自己的向导中完成安装，不静默安装（§8.5） | 见 §7；`NET-009`（安装程序的例外见 §2.1） |

### 2.1 静态检查的放行范围

规则的匹配范围、允许的例外及已登记的标记以 `tools/static-boundary-check/rules.json` 为准。本节说明与上表有关的例外。
规则检查具体写法，不判断代码意图：命中只说明某一行使用了被禁止的名称。允许的例外必须按仓库相对路径精确指定，或在该行登记标记。

- **`INJ-009` 只放行驱动本软件自身进程的代码。** 采集服务的父进程看门狗
  （`src/Collector/Diagnostics/ParentProcessWatchdog.cs`）用 `Process.GetProcessById`、`StartTime` 与 `WaitForExitAsync`
  打开**桌面端进程**，等待其退出并核对其启动时间，使桌面端被强行结束后采集服务随之停止。此外只放行启动、等待与结束
  采集服务或替身父进程的集成测试（含其测试夹具）与单元测试，以及运行子进程（`dotnet`、采集服务、静态分析工具）的脚本
  `scripts/package.ps1`、`scripts/static-analysis.ps1`、`scripts/verify.ps1` 与一个打包测试。
  `scripts/ocr-runtime.ps1` 仅管理由验证脚本刚启动的固定本地 `ocr/local-ai-ocr.exe`：
  等待退出、读取退出码和超时结束这个自有进程，不查找或打开游戏进程，也不联网。
  这一例外仅按该脚本的精确路径放行 `INJ-009`，其他进程/网络规则仍适用。随软件发布的抓包代码
  一律不放行。以行内标记逐行放行的 `INJ-009` 命中都与进程句柄无关：SQLite 连接自身的句柄（`SqliteConnection.Handle`，
  位于 `src/Collector/Storage/SqliteDatabase.cs` 与单元测试 `tests/Collector.UnitTests/Storage/DatabaseIntegrityCheckTests.cs`）、
  注释中为说明取值格式而点名的 `Process.StartTime`（`src/Collector/CommandLineOptions.cs`）、测试夹具结果记录的
  `ExitCode`（`tests/Collector.IntegrationTests/Replay/CrashRecoveryTests.cs`），以及打包验证与 CI 中由脚本自行启动的子进程
  的结果记录字段 `ExitCode`（`scripts/package-process-job.cs` 一行，`.github/workflows/ci.yml` 三行）。标记的规则见下文。
- **`INJ-007` 按精确路径放行两个打包预算测试。** `tools/package-verification/test_package_runtime_budget.py` 与
  `tools/package-verification/test_static_analysis_budget.py` 各自以 `OpenProcess` 只取 `SYNCHRONIZE` 权限，等待本测试夹具
  刚启动并报告了进程编号的子进程退出，不查找或打开游戏进程。放行只按这两个文件的精确路径生效，同目录或其他位置的文件
  照常检查，这两个文件中的其他规则同样照常检查。
- **本地 OCR 的联网阻断检查。** `scripts/local-ai-ocr-worker.py` 的精确行内标记仅允许
  审计钩子列出被拒绝的网络事件名称；事件发生时在实际连接或解析之前抛出错误。
  `tools/LocalAiOcr/test_worker.py` 的两个精确标记仅用于导入测试模块和断言同一钩子
  已阻断解析操作。它们不按文件放行网络规则，不授权 OCR 发出请求。
- **本软件对自身进程的其他操作。** 下列操作针对的是本软件自己的进程或内核对象，不涉及游戏进程，也不在上表禁止之列：
  桌面端读取自身进程的创建时间（`GetProcessTimes(GetCurrentProcess())`）并作为 `--parent-start-time` 传给采集服务；
  桌面端读取自身令牌的用户 SID（`OpenProcessToken(GetCurrentProcess())`），据此算出管道名，并在连上管道后用
  `GetSecurityInfo` 读取管道的所有者，只接受当前用户（或其令牌的默认所有者）的管道；采集服务用 `WaitNamedPipe`
  询问管道是否存在；采集服务读取自身令牌的强制完整性级别（`GetTokenInformation(TokenIntegrityLevel)`），以管理员身份
  运行时用 `SetSecurityInfo` 为自己的管道加上 High 强制完整性标签，并用 `GetSecurityInfo` 读回核对（§8）；两个进程用命名事件与命名互斥体（`Local\<管道名>.stop`、桌面端的单实例互斥体与唤起事件等）
  协调停止与单实例；采集服务无应答时，桌面端用系统自带的 `tasklist.exe` / `taskkill.exe` 核对并结束 `serve.pid` 所记的
  采集服务进程；两者的路径取自 Windows 报告的系统目录（`GetSystemDirectoryW`），不经由 `%SystemRoot%` 环境变量或 `PATH` 查找。
- **`NET-009` 只放行两处登记在案的行。** 安装程序在缺少 Npcap 时以 Inno Setup 的下载页下载
  Npcap 官方安装程序（§8.5）。`installer/MentorRecorder.iss` 不按路径整体放行，只有创建该下载页的一行带有登记在案的
  行内标记（登记的命中原文为 `CreateDownloadPage(`），该文件中其他任何下载写法照常报错。CI 工作流
  `.github/workflows/ci.yml` 为运行验证脚本，以 `curl.exe` 从 github.com 上 cppcheck 项目的发布页下载固定版本（2.21.0）的
  官方安装包，从 download.qt.io 下载 Qt Creator 21.0.0 压缩包以提取 clang-tidy 和 Clazy。
  共用的下载行带有登记在案的行内标记，两份文件均核对大小与 SHA-256，不一致即失败。下载只在 CI 中发生，
  所得工具不进入软件或安装包。除这两处外，脚本、工作流、QML 与桌面端不得自行下载或请求网络资源：QML 不得把远程地址
  用作 `source`、`import` 或 `url` 属性，也不得以 `Qt.resolvedUrl` / `Qt.include` / `Qt.createComponent` 加载远程地址；
  桌面端也不得以 `load` / `loadUrl` / `setSource` 把远程地址交给 QML 引擎。脚本与工作流中，下载命令写在进程启动参数中时
  （`-Executable` / `-FilePath`、`.FileName =` 或 `ProcessStartInfo(` 之后的 `curl` 等）同样被识别；C#、C++、Python、安装程序与
  MSBuild 文件中，把 `curl` / `wget` / `bitsadmin`（或带 `-urlcache` 的 `certutil`）作为程序名字面量交给进程启动接口
  （`ProcessStartInfo(`、`Process.Start(`、`QProcess` 的 `start` / `startDetached` / `setProgram`、`runTool`、`CreateProcess`、
  `system`、`popen`、Python 的 `subprocess.run` / `Popen` 等与 `os.spawn*` / `os.exec*`、`FileName =`，以及 Inno Setup 的 `Exec` / `ShellExec` 与 `[Run]` 段的 `Filename:`），或写在 MSBuild 的
  `<Exec Command="…">` 中，由 `NET-009` 的 `launchers` 条目识别。CMake 的 `file(DOWNLOAD|UPLOAD …)`、`FetchContent`、
  `ExternalProject_Add`，MSBuild 的 `<DownloadFile>`，以及 PowerShell 从网络安装模块或包的 `Install-` / `Save-Module`
  （`-Package`、`-PSResource`）同样被识别；PowerShell 的网络 cmdlet（`Test-NetConnection`、`Test-Connection`、
  `Resolve-DnsName`、`Send-MailMessage`）由 `NET-008` 禁止。PowerShell 与 Inno Setup 不区分大小写，因此 `INJ-007`…`INJ-009`、
  `NET-001`…`NET-003`、`NET-006`、`NET-008`、`AUT-001`、`DEU-001`…`DEU-004` 与 `CAP-001`、`CAP-003`、`CAP-004`、`CAP-005`
  在 `.bat` `.cmd` `.isl` `.iss` `.ps1` `.psm1` `.yaml` `.yml` 文件中不区分大小写；`CAP-003` 另识别 PowerShell 的枚举写法
  `[NetworkMonitorType]::RawSocket`。程序名为 `cmd`、`powershell` 或 `pwsh`（可带路径与 `.exe`，含 Inno Setup 的 `{cmd}`），
  同一行随后有 `/c`、`-c` 或 `-Command` 与下载命令（`curl`、`wget`、`iwr`、`irm`、`bitsadmin`、`Invoke-WebRequest`、
  `Invoke-RestMethod`、`Start-BitsTransfer` 或带 `-urlcache` 的 `certutil`）时，同样由 `launchers` 条目识别。程序名或交给 shell 的命令来自变量或写在另一行、C++ 的 `ShellExecute*`、
  跨行书写的 `<Exec>` 以及 CMake 的 `execute_process(COMMAND curl …)` 不在识别范围内，见
  `tools/static-boundary-check/README.md` 的「已知局限」。
  任何代码也不得把远程地址交给 XML 读取接口（`XDocument.Load`、`XmlReader.Create` 等）。CI 与开发脚本中的 `pip` / `npx`
  安装不在任何静态规则的识别范围内，它们安装的内容见 §8。
- **`NET-010` 按精确路径放行两个维护工具。** Python 代码不得引入或调用联网模块，也不得自行监听：`http.server`、
  `socketserver`、`xmlrpc.server`、`asyncio.start_server`、事件循环或 `ssl` 的 `create_connection` / `create_server`
  与 `ssl.get_server_certificate` 同样在列；导入语句写在 `;` 或复合语句的 `:` 之后、从 `asyncio` 按名导入连接函数，
  以及名单续到下一行（未闭合的括号或反斜杠）、逐行检查读不到的导入同样拦截。例外是开发期下载公开副本数据表的 `tools/duty-data-generator/generate.py`
  （从 XIVAPI 与 thewakingsands 的 `ffxiv-datamining-cn` / `ffxiv-datamining-tc` CSV 导出下载副本表、游戏名称与状态效果的名称和图标（`--status-icons`，图标取自 XIVAPI 的 `api/asset`），并经 GitHub 的
  提交 API 把这些 CSV 固定到某一提交；只由维护者在开发期运行，不随软件运行），以及 CI 发布同步入口 `tools/release-mirror/sync_release.py`。后者只在维护者的发布工作流中运行，不随软件运行：
  它复制本项目原始 Release 附件并匿名回读校验；GitHub 上已发布版本的标题或说明修改后，它先核对标签、发布类型与全部附件，
  再以带令牌的 `PATCH` 更新 GitCode 上已有发布的标题与说明；定时补同步时，它还匿名读取 GitCode 的发行版清单，
  逐个向 GitHub 查询其中的正式版本标签，已在 GitHub 删除、仍在 GitCode 发布的版本使该次运行失败并留待维护者手动删除。
  该工具从不删除发布或附件。其 GitCode 发布令牌来自 GitHub Actions secret `GITCODE_MIRROR_TOKEN`，不进入客户端、
  安装包或用户配置。客户端只使用匿名读取接口。`tools/shared-calibration/` 的 Python 不引入联网模块：发布脚本只读取
  保存下来的 `gh` 输出，证据工作流在公开仓库的 Action 中以子进程调用 `gh` 与 `git`，因此不需要放行。

- **行内标记。** 一行可以用 `BOUNDARY-ALLOW(<规则编号>): <理由>` 解除**该行**上**该条**规则的**一处**命中，
  其他规则照常检查。每个标记都按「文件 + 规则编号 + 命中原文」逐个登记在 `rules.json` 的 `allow_markers` 中，
  只有该行上该规则恰好只有一处命中、且其原文与登记一致时才生效；同一行出现该规则的第二处命中，或命中换成了
  其他写法，都会被报出并使检查失败。未登记的标记、没有解除任何命中的标记、登记了却找不到的标记，以及写了未声明
  规则编号的标记，同样使检查失败。每个生效的标记连同它解除的命中原文列在检查输出中。除上文本地 OCR 的联网阻断检查与 §8.4 末段的测试替身外，
  标记只用于四种情形：说明边界的代码在注释中点名一个被禁止的成员（例如解释为何不用它）；某行的唯一命中并非被禁止的
  对象（同名而无关的成员，例如结果记录中的 `ExitCode`）；安装程序中创建 Npcap 下载页的那一行；以及 CI 工作流中下载
  固定版本 cppcheck 与 Qt Creator 工具包的那一行。测试对其自身启动的子进程的等待不以标记放行，而按精确路径放行（见上文 `INJ-007` 一条）。
- **检查不完整即失败。** 文件无法读取或超出大小上限、目录无法列出、扫描根缺失、扫描到零个文件，都使检查以失败告终，
  而不是报告通过。

## 3. 注入式抓包（禁止）

Machina.FFXIV 较新的版本支持 **Deucalion**，即一个被注入到游戏进程中的 DLL 钩子。
该方式能够获得解密后的数据，代价是**向游戏进程注入代码**。

**本项目永不启用它。**

具体约束：

1. 本项目不使用 Machina 的 `FFXIVNetworkMonitor`，因此不存在可以开启 Deucalion 的监视器。
   报文由 `src/Collector/Capture/NpcapPacketReader.cs` 读取：经 SharpPcap 每设备只打开一个 Npcap 句柄
   （不开启混杂模式），以非阻塞方式逐包读取。自动模式最多观察 8 个接口，每接口最多 16 个 IPv4 地址；
   手动指定接口时只观察该接口。普通接口按身份和本机地址过滤，规范回环设备 `NPF_Loopback` 使用 `ip and tcp`。
   所有接口共用原有应用缓冲区、归属判断和解码器，不因接口增加而放大原始报文预算。
   系统连接诊断直接有界读取 IPv4/IPv6 OWNER_PID TCP 表；Machina.FFXIV 承担 IPv4 连接归属查询、获取 Oodle 解压函数、在已确认归属的连接上
   做 TCP 重组与报文包解码（`MachinaCaptureSource.cs`、`FirstPacketMonitor.cs`）。静态规则 `DEU-001` 禁止把 `UseDeucalion` 设为开启，
   `DEU-002` 与 `DEU-004` 禁止调用 Deucalion 的接口及其注入载荷的加载入口。
2. 只经由 Npcap 抓包，不存在 raw socket 实现，也不提供 raw socket 回退。Npcap 不可用时直接返回
   `ERR_NPCAP_MISSING`。静态规则 `CAP-003` 禁止出现 `NetworkMonitorType.RawSocket`，`CAP-004` 禁止 raw socket
   抓包实现，`CAP-006` 禁止绕过 SharpPcap 直接加载 pcap 原生库。诊断中的 `monitor_type` 恒为 `WinPCap`，
   表示经 Npcap 的 WinPcap 兼容接口抓包。
3. Machina.FFXIV 的 NuGet 包在 `lib/netstandard2.0/` 中附带了原生注入载荷
   `deucalion-<version>.dll`。仓库根目录的 `Directory.Build.targets` 定义了
   `StripInjectionPayloadFromOutput` 目标，将其从**所有**构建输出中移除，
   避免发布目录中出现注入 DLL。静态规则 `DEU-003` 禁止再次引用它。
4. `CaptureStatus.injected_hook_enabled` 在 IPC 契约中固定为常量 `false`，
   并显示在界面的诊断页，供用户自行验证这条边界。

## 4. Oodle 与"加载游戏本体"的边界

FFXIV 的流量使用 Oodle 压缩。Machina.FFXIV 通过 `OodleImplementation` 选择获取
Oodle 解压函数的方式，可选项包括：

| 取值 | 做法 |
|---|---|
| `LibraryTcp` / `LibraryUdp` | 加载独立的 `oo2net_9_win64.dll` |
| `FfxivTcp`（Machina 的默认值） | **将游戏可执行文件从磁盘复制到临时目录，再用 `LoadLibraryW` 把该副本加载进本软件自身的进程**，随后在这份镜像中做特征扫描（sigscan）定位 Oodle 函数 |
| `KoreanFfxivUdp` | 同上，使用韩服的特征 |

**边界含义（必须向用户说明）：**

- 该过程**不是**进程注入。本软件不打开游戏进程，不写入其内存，不创建远程线程。
  被加载的是**磁盘上游戏二进制的一份副本**，加载目标是**本软件自身的进程**。
- 但它**确实**意味着本软件会**读取并加载游戏的可执行文件**。该事实必须
  在界面与 README 中明示，不得隐藏于实现细节之中。
- 从版权角度看，本项目不分发游戏二进制，也不把它复制到本机临时副本以外的地方。副本是运行时在本机产生的
  临时文件，由本软件负责清理：正常退出时删除，未能删除的登记在清单中，于下次启动时删除（§4.2）。
  唯一的例外是取证会话的最后手段（§5）：本机查找 Oodle 调用点失败或所得结果不可用时，本机诊断日志会含有游戏主程序中
  调用点附近的几小段机器码，每段不超过 384 字节，每条签名至多 5 段（通常合计约 10 KB）。这份日志只在本机写入，是否回传给维护者由测试者决定；
  本项目不公开这些片段，据此写出的签名档案只含调用点模式与 RVA。
- 判断客户端属于哪个区服时，采集服务还会读取正在运行的客户端在磁盘上的主程序文件（游戏未运行时为 `game-install.json` 记住的安装目录中的主程序文件，§9），计算其 SHA-256 与大小
  （同一文件版本复用缓存），与随软件提供的 Oodle 签名档案所登记的各区服主程序比较。唯一匹配的区服优先于路径和手动设置。
  比较只读取磁盘上的文件，不打开游戏进程；摘要只在内存中使用，不写入日志、
  诊断报告或数据库。

### 4.1 决策项 `DEC-OODLE-01`：已定稿（DECIDED）

> **结论**：默认 **选项 B（`FfxivTcp`）**；当用户自备 `oo2net_9_win64.dll` 时
> 自动改用 **选项 A（`LibraryTcp`）**。选项 C 不采用。

曾评估的三个选项：

- **选项 A**：`LibraryTcp` 配合用户自备的 `oo2net_9_win64.dll`。
  优点：完全不接触游戏二进制。缺点：该 DLL 属于 RAD Game Tools 的专有组件，
  **本项目不分发它**，需由用户自行提供，可用性差。
- **选项 B**：`FfxivTcp`，即将游戏可执行文件复制到临时目录，把**副本**加载到**本软件自身的进程**做 sigscan。
  优点：开箱即用。缺点：必须向用户明示本软件会读取游戏可执行文件；
  临时副本必须保证删除。
- **选项 C**：不解压 Oodle 内容，只依赖未压缩或可判别的信号。
  优点：边界最清晰。缺点：无法获得判定所需的字段，功能大幅受限。

**取舍理由**：

1. 选项 C 将使本软件无法完成其唯一的功能目标。FFXIV 的 IPC 流量经 Oodle 压缩，
   不解压即无法获得 `content_id` / `roulette_id` 这类判定必需的字段。
   因此，虽然该方案的行为边界最清晰，却无法满足记录功能的要求。
2. 选项 A 的边界更清晰，因此**在用户提供该 DLL 时优先采用**。
   路径记录在 `application_settings` 的 `capture.oodle_library_path`，
   该项非空时切换到 `LibraryTcp`。本项目**不分发**该 DLL，也不提示其下载来源。
   采集服务以管理员身份运行时不载入该 DLL（§4.3）。
3. 选项 B 作为默认值，因为绝大多数用户不会自备 RAD 的专有 DLL。

**实际行为对照**：

| | |
|---|---|
| 读取游戏**可执行文件**（磁盘上的字节） | **是** |
| 把该文件的**一份副本**复制到临时目录 | **是** |
| 用 `LoadLibraryW` 把**副本**加载进**本软件自身的进程** | **是** |
| 打开游戏进程的句柄 | 否 |
| 读写游戏进程的内存 | 否 |
| 在游戏进程中创建远程线程 / 注入 | 否 |
| 复制或分发游戏二进制的任何部分 | 否（副本为本机运行时产物，使用后由本软件删除，见 §4.2）；例外：取证会话的最后手段在本机日志中写入调用点附近每段不超过 384 字节的机器码，由测试者决定是否回传（§5） |

**必须遵守的三条约束**（实现均已落实）：

- **(a) 明示**：`GetStatus` 返回 `oodle_mode` 与 `reads_game_executable`。
  桌面端在设置页"关于"常驻显示该信息（「读取游戏程序文件」一项），该页「查看软件说明」打开的说明窗口
  「这个软件做什么、不做什么」同样写明，捕获诊断页的维护者工具中也列出这两个值，脱敏诊断报告中同样包含。
  README 与 [third-party-licenses.md](third-party-licenses.md) §2.3 亦写明这一点。
- **(b) 不分发**：既不分发 `oo2net_9_win64.dll`，也不分发游戏的任何文件。
- **(c) 使用后删除**：见 §4.2。删除过程**有清单、可核对**，而非仅为一项承诺。

### 4.2 临时副本的清理

Machina 在释放库时会尝试删除自己产生的临时副本，其诊断信息中即包含
"FreeLibrary could not delete temp file" 一条。该尝试**可能失败**：
加载器仍持有映像时删除操作会失败，用户的临时目录中因而残留一整份游戏二进制。

因此 `src/Collector/Capture/OodleTempCopyCleaner.cs` 只登记本次抓包创建的 native
实例实际持有的临时副本路径，且路径必须位于 Machina 专属临时子目录。它不扫描 TEMP，
不按文件名删除该目录中的文件，也不凭文件大小、时间或内容相似来猜测所有权：未经登记的副本
不属于本软件，同一目录中可能有其他基于 Machina 的程序刚复制、尚未加载的副本。初始化失败时也尝试
从该实例登记路径；依赖内部结构不兼容或无法确认所有权时保留文件。

释放本次实例后，仅重试删除已登记路径，并记录删除数量。删除失败的路径继续保留，
供后续清理重试；不会扩大删除范围或处理其他实例的文件。

登记依赖 Machina 在复制之前先记下副本路径、并在初始化线程上写出诊断信息的行为，本软件在这些时刻读取路径。
进程恰好在副本复制完成之后、本软件读到其路径之前被结束时，该副本未及登记，本软件不会删除它；
它位于 `%TEMP%\Machina.FFXIV\` 下，可由用户手动删除。

**跨进程的清单。** 登记过的路径同时写入数据库目录下的清单文件
`<数据库目录>\oodle-temp.json`（`--db` 未指定时为 `%LOCALAPPDATA%\MentorRecorder\`）。
正常监听、界面上的「开始验证」与命令行取证 `--capture-trace` 使用同一份清单。每次开始监听都有各自的登记，
登记时把自己的路径并入清单，删除后只从清单中移去已删除的路径，不改写其他条目；清单为空时删除该文件。
下次 `CollectorHost.Open` 时，
清单中**仍然存在**且**确实位于 Machina 专属临时子目录直下**的条目会被删除，并记录一条
`startup/oodle_temp_copy_reclaimed {count}`。该通路存在的原因是进程可能没有机会
执行 finally 块，例如被任务管理器结束、断电，或被未按正常停止流程操作的调用方终止。
清单代表**确定的所有权**，因此不违反"不扫描 TEMP"这一条。
采集服务以管理员身份运行（拆分令牌的提权一半，见 §4.3 末条）时不做这一步，开始监听时也不把副本路径写入清单、不删除清单，清单原样保留：
清单与 TEMP 都由用户自己写入和指定，`Machina.FFXIV` 可以被普通权限程序换成指向只有管理员可写的文件夹的链接，以管理员权限按清单删除就等于让任何普通程序挑选删除对象
（G-1）；清单所在的数据目录同样可以被换成这样的链接，以管理员权限写入或删除清单，就会覆写或删除那个文件夹里同名的文件。
提权运行时 Machina 的副本本来就落在 §4.3 的受保护文件夹中，停止监听时照常删除，残留的由该文件夹在下次使用时自行清理；普通权限运行留下的副本由下一次普通权限运行回收。
跳过时本机日志记一条 `startup/oodle_temp_reclaim_skipped_elevated`，说明这些副本为什么还在。

**可核对。** `--capture-doctor`（以及 `--json` 的 `oodle_temp_copies`）报告清单中
剩余的副本数量、占用字节数与已不存在的条目数。该命令读取清单，不枚举临时目录；以管理员身份运行时只读取数据目录中
只有一个名称、不是链接的清单（§4.4），否则按没有清单报告。
格式见 [capture-diagnostics.md](capture-diagnostics.md) §9.3。

**退出路径。** 进程退出时 `CollectorHost.Dispose` 先停止抓包再关闭数据库，正常退出
路径上该步骤总会执行。桌面端关闭时不直接结束 Collector：它先置位 Collector 的停止事件
`Local\<管道名>.stop` 并最多等待 10 秒，使采集服务走与 Ctrl+C 完全相同的停止路径，
超时后才兜底结束进程。因此关闭桌面端这一最常见的退出路径同样会清理副本、关闭会话行并写入停止日志。

### 4.3 以管理员身份运行时只载入已收录的游戏程序

游戏进程只按进程名选出，而两种 Oodle 取值都会把一个文件载入本软件自身的进程：`FfxivTcp` 载入游戏可执行文件的副本，
`LibraryTcp` 载入 `capture.oodle_library_path` 指向的库，这项设置保存在当前用户可写的数据目录里。采集服务以管理员身份运行时
（Npcap 设为「仅限管理员」时界面会建议这样做），若照常载入，同一用户的任何普通权限程序只要取名为游戏进程，或改写这项设置，
就能让自己的代码在高完整性的采集服务里运行，正是管道加 High 完整性标签（§2.1、§8）所要防的情形。因此（`ElevatedOodleGate.cs`）：

- **只接受随包档案登记过的游戏程序。** 每次开始监听、开始验证或命令行取证，在载入任何东西之前，经一个只允许读取、
  不允许改写或删除的文件句柄重新计算游戏可执行文件的 SHA-256 与大小（不复用按修改时间与长度缓存的摘要），只有与安装目录
  `protocol-profiles/oodle-signatures/` 中某份签名档案登记的值完全一致时才继续。安装目录只有管理员可写；数据目录里的本机校准、
  共享档案都不算数。档案状态为 `CANDIDATE` 或 `VERIFIED` 均可：这里要回答的是「这是不是游戏自己的程序」，两种档案登记的都是
  真实客户端的摘要；状态说明的是档案中的签名是否经真实流量验证，这一风险仍由签名运行时的 RVA 核对与崩溃标记（§5）承担
  （审查 2026-12-16，H2：此前只认 `VERIFIED`，而当前国服客户端只有 `CANDIDATE` 档案，提权运行的国服玩家因此无法开始监听）。
- **交给 Machina 的是受保护的副本，不是游戏目录里的原文件。** 核验通过后，从同一个句柄读出的字节被复制到安装目录下的
  `oodle-elevated\`，在那里再算一次摘要，同样用只读、不允许改写或删除的句柄占住，交给 Machina 的是这个副本的路径。
  该文件夹由采集服务创建，所有者为 Administrators，访问控制表不继承上级、只授予 SYSTEM、Administrators 与 TrustedInstaller；
  已有的文件夹只在它仍然如此、且不是链接（junction 等重分析点）时才使用，否则拒绝而不修复（修复之前已打开它的写入者仍可写入）。
  使用期间占住该文件夹本身（不允许删除共享），它和它的各级上级都无法被改名或替换，之后的每一步都使用经这个句柄解析出的、
  不含任何链接的路径。因此替换游戏目录里的原文件、或把路径上的某一级换成链接，都不影响载入的内容。
- **Machina 自己的副本也落在受保护的文件夹里。** Machina 会把交给它的文件再复制到 `Path.GetTempPath()` 下的
  `Machina.FFXIV\` 后用 `LoadLibraryW` 载入（`OodleNative_Ffxiv.Initialize`）。在 Machina 初始化期间（安装特征表与启动监视器），
  采集服务把本进程的 `TMP`/`TEMP` 指向 `oodle-elevated\temp\` 并核对 `Path.GetTempPath()` 确已指向那里，结束后立即恢复；
  这份副本因此同样只有管理员可写，复制与载入之间无法被普通权限程序改写。副本按 §4.2 登记并在停止后删除；进程意外结束时
  残留的副本在下次以管理员身份开始监听时由采集服务从这个专用文件夹中删除（这个文件夹只属于本软件，不是用户的 TEMP）。
- **不载入自备的 Oodle 库。** `LibraryTcp` 直接拒绝。
- **不满足就不开始。** 本次监听不开始，不载入任何文件；状态中的最近错误为对应句子：
  `capture.oodle.elevated_executable_unrecognised`（游戏程序未收录）、`capture.oodle.elevated_executable_unreadable`
  （游戏程序或其受保护副本此刻无法读取：例如更新程序正以写入方式打开游戏程序，或同时开始的另一次以管理员身份运行的监听
  正占用同一份副本）、`capture.oodle.elevated_library_refused`（自备库）、`capture.oodle.elevated_folder_unsafe`
  （受保护文件夹不可信或复制失败）；错误详情 `oodle` 为 `ELEVATED_EXECUTABLE_UNRECOGNISED`、`ELEVATED_EXECUTABLE_UNREADABLE`、
  `ELEVATED_OODLE_LIBRARY_REFUSED` 或 `ELEVATED_PROTECTED_FOLDER_UNSAFE`，本机日志记 `capture/oodle_elevated_refused`；
  采证会话的失败类别为 `ElevatedExecutableUnrecognised`、`ElevatedExecutableUnreadable` 或 `ElevatedFolderUnsafe`。
  无法读取时稍后重试即可；其余情况玩家可以以普通权限运行（Npcap 安装时限制为仅管理员可用的，需重新安装 Npcap 并取消该限制选项），
  或更新到收录了该游戏版本的新版（审查 2026-12-16：此前暂时读不到的游戏程序被说成未收录，两次同时开始时被说成文件夹不可信）。
- **普通权限运行时行为不变。** 不读取、不复制、不改 `TMP`。「提权」指本进程持有拆分令牌中提权的一半
  （`TokenElevationTypeFull`，`WindowsNpcapEnvironment.SplitTokenElevated`）：管理员确认过 UAC 提示，而同一用户的其他程序仍以
  中完整性运行，正是 G-1 要守的边界。关闭 UAC 或使用内置 Administrator 账户时，该用户的所有程序持有同一个完整令牌，没有更低的
  普通程序需要防范，本节的限制不适用（审查 2026-12-16，M24）；Npcap「仅限管理员」的判断仍按是否属于管理员组。读不到本进程令牌时
  按未提权处理，实际上本进程总能读取自己的令牌。同一判断也决定 §4.2 的清单回收在提权时不做（审查 2026-12-16，H1、CR S1），
  以及数据目录的固定与其中每一次文件操作的方式（§4.4）：本机校准档案的清理（§9）与语音缓存的淘汰（§8.3）在提权时照常进行，
  只是同样经 §4.4 的辅助类，不经过链接。

适用范围：上述保证依赖安装程序把安装目录设为只有管理员与 SYSTEM 可写。开发构建从当前用户可写的构建目录运行：使用期间的
保护（占住文件夹、访问控制表、解析后的路径）同样成立，但两次运行之间该用户可以删除 `oodle-elevated\` 并换成别的东西，
这时会被拒绝，以管理员身份运行的开发构建因此可能无法开始监听，也不在安装程序的保证之内。
安装程序升级或重装时把 `oodle-elevated\` 与代码目录一并清除、卸载时删除（[build-and-package.md](build-and-package.md) §5.3），
采集服务下次以管理员身份开始监听时重新创建。

### 4.4 以管理员身份运行时的数据目录

数据目录在哪里、里面有什么，都由当前用户决定：环境变量 `MR_DATA_DIR`（`HKCU\Environment`）、当前用户的 LocalAppData
外壳文件夹（同在 HKCU），以及目录中的每一个文件夹和文件，同一用户的任何普通权限程序都能改动。它可以把一个空文件夹换成
junction（目录联接），借指向 `\RPC Control` 的 junction 与对象管理器符号链接充当「文件符号链接」，开启开发人员模式时直接创建
文件符号链接，或给别处的文件建一个硬链接。以管理员身份运行的采集服务（拆分令牌的提权一半，§4.3 末条）若照常按路径写入、
改名、删除或读取，就等于让这些普通程序借它的权限改动只有管理员才能改动的文件，正是 G-1 要守的边界。因此
（`src/Collector/Storage/ElevatedDataRoot.cs`、`DataRootFile.cs`）：

- **只用本账户默认的数据目录。** 打开任何文件之前，采集服务经本进程的令牌读取当前用户的配置文件目录
  （`GetUserProfileDirectoryW`，取自只有管理员可写的 HKLM `ProfileList`；不读环境变量、`SHGetKnownFolderPath` 或 HKCU）。
  `ProfileList` 中的 `ProfileImagePath` 是可展开的字符串，令牌给出的答案可能按本进程的环境变量（由用户设置）展开其中的
  `%SystemDrive%`，因此采集服务另行按原样读取这一项，只展开 `%SystemDrive%` 与 `%SystemRoot%`（都取自系统自己的 Windows 文件夹
  `GetSystemWindowsDirectoryW`），含其他变量或多余的 `%` 即不接受，并要求两者指向同一个文件夹（审查 2026-12-17，L5）。
  只接受其下的 `AppData\Local\MentorRecorder`，以及开发构建的桌面端经 `MR_DATA_DIR` 交给它的 `AppData\Local\MentorRecorder-dev`。
  照常解析出的数据目录（`MR_DATA_DIR`，否则 LocalAppData 下的 `MentorRecorder`）必须恰好是其中一个，显式的 `--db` 必须直接位于
  其中，显式的 `--log-dir` 必须是它的 `logs\`（比较完整路径，不区分大小写），否则拒绝启动。把 `MR_DATA_DIR` 设到别处、或把
  LocalAppData 移到别处的用户，只能以普通权限运行。除 `--version`、`--pipe-name-only`、`--validate-profile` 与 `--trace-report`
  （只读命令行指定的文件或什么也不读）外，每种运行方式都经过这道检查。开发用的 `--replay` 与 `--replay-decoded` 未给出 `--db`
  时把数据库放在 `%TEMP%\MentorRecorder\` 下，以管理员身份运行时因此拒绝（同一句 `startup.elevated_data_dir_elsewhere`），
  须以 `--db` 指定数据目录中的数据库（审查 2026-12-17，L1）。
- **这个文件夹本身可信，并在整个运行期间占住。** 不存在时创建；它和它的各级上级都不得是链接（重分析点），所有者须为当前用户、
  Administrators 或 SYSTEM。随后以不允许删除共享的方式一直占住到进程退出：期间它不能被改名或替换，里面总有文件，也就不能被换成
  junction。此后的数据目录以这个句柄解析出的路径为准（`DatabasePaths.RootDirectory`），之后再改 LocalAppData 也不会让它移动。
- **目录中的文件操作不经过链接。** 打开、创建、追加、读取、截断、删除、改名与创建文件夹都经同一个辅助类（`DataRootFile`）进行：
  先占住并核对条目所在的文件夹（解析后恰是它自己的路径，所以途中没有链接，期间也换不成链接），再以
  `FILE_FLAG_OPEN_REPARSE_POINT` 打开条目本身；它是链接、有第二个名称（硬链接）或解析后不在数据目录内时拒绝。核对之后才截断、
  写入；删除与改名也经这个句柄进行，改名只给出新的文件名：同一文件夹内相对于条目自己的文件夹，移到另一个文件夹时相对于被占住的
  目标文件夹的句柄，都不再按盘符解析路径（审查 2026-12-17，L2）；文件夹逐级创建，每一级都在已核对的上级中。替换（`File.Replace`
  的对应操作，共享校准本地重置 `state.json` 时用）先经句柄给被替换的文件加上备份名这第二个名称，再以一次经句柄、覆盖同名的改名
  （文件系统支持时采用 POSIX 语义）让新文件取得原名，被替换的文件只留下备份名：原名任何时刻都在，改名失败时撤销备份名。
  一个写法上不在数据目录内、实际却通向它的路径（带 `\\?\` 或 `\??\` 前缀、用 8.3 短文件名，或经别处指向数据目录的链接或替换盘符）
  按拒绝处理，不交给会跟随链接的 `System.IO`：判断时逐级打开路径及其每一级上级，只要有一级解析后落在数据目录内即拒绝
  （审查 2026-12-17，L3）。
  被拒绝的操作照常失败：日志行计为丢失，备份与导出报告失败，崩溃标记、校准观察与角色识别密钥视为读不出，共享校准的
  `state.json` 按 §8.2 的「无法打开」处理，写不进的按写入失败记录，清理跳过被拒绝的条目；采集服务继续运行，启动阶段遇到则拒绝启动。
  普通权限运行时，以及用户经 IPC 指定的、不在数据目录内的导出与备份路径，这些调用就是原来的 `System.IO` 调用。
  采集服务在数据目录中的读写都经它进行（§9 表中的每一项；桌面端自己写的除外，见下文），逐项是：
  - 诊断日志（追加、轮转改名、按保留天数清理）、`serve.pid`、日志文件夹的写入探测；
  - 数据库文件的占用与 SQLite 打开之前的检查（见下一条）；自动备份与升级前快照（暂存文件、提交改名、保留 14 份的清理、遗留暂存
    文件的清理）；导出与诊断报告的暂存、提交与默认文件夹 `exports\`、`diagnostics\`，候选证据及其校验文件的写入与读取也在内；
  - Oodle 签名的崩溃标记 `oodle-discovered-<SHA-256>.marker`（§5）；`--capture-doctor` 读取的 `oodle-temp.json`（提权时只读这一次，
    不写也不删，§4.2）；`game-install.json`；
  - `character-identity.key`、`identity-probe.key`、`speech-key.bin` 及其暂存文件、`community-github.bin`：读取、暂存、改名与删除；
    读到链接时不等待重试，按「此刻无法读取」处理，角色识别的密钥也不会因此被替换；
  - `traces\`：取证会话的创建、写入与取消时的删除，摘要校验文件 `.sha256` 的写入与读取，模板观察导出对已封存会话的读取，以及
    保留 10 个 / 7 天的清理（逐个会话删除；会话文件夹或其中的条目是链接时这一个会话不删，本机日志记一次
    `capture/trace_retention_refused`；`traces\` 本身是链接时整次清理记为 `capture/trace_retention_failed`）；命令行 `--capture-trace` 的输出位于数据目录中时同样如此；
  - `tts-cache\` 的写入、读取、打时间戳与淘汰（§8.3）；
  - `calibration\`、`duty-stage-calibration\`、`reference\`、`calibration-rehearsal.json`（只读）、`protocol-profiles\` 与
    `protocol-profiles-shared\`（写出、改名退役与恢复、`.displaced` 的复制、放回与删除、启动时的保留清理，以及档案目录的读取：
    以管理员身份运行时不进入是链接的子文件夹，数据目录中的档案引用的 `fixtures` 也必须位于数据目录内，否则记为
    `E_PROFILE_FIXTURE_PATH`）、`shared-calibrations\`（校准码、`state.json`、`.unreadable-<UTC 时间>` 的留证副本与本地重置时的
    替换，以及 `public-evidence\receipts.json`）。
  - `updates\`（§8.6）：文件夹本身用同一个辅助类的方法占住并核对，不是链接时才使用；其中的下载暂存 `.part`、安装包的改名、
    摘要读取与删除都经这个辅助类进行。仅占住文件夹并不够：`.part` 按名称删除之后、新建之前，开启了开发人员模式的普通程序可以在
    这个名称下放一个悬空的文件符号链接，普通的新建会跟随它在别处创建文件（审查 2026-12-17，M1）；现在新建时打开的就是条目本身，
    链接与第二个名称都被拒绝，下载按磁盘失败结束。
- **SQLite。** SQLite 自己按名称打开数据库及其 `-wal`、`-shm`、`-journal`。以管理员身份启动时，在创建或打开数据库之前，这四个
  名称都必须不存在，或是数据目录内只有一个名称、不是链接的普通文件，否则拒绝启动。核对之后、SQLite 打开之前，采集服务先经
  辅助类创建（或打开上次留下的）`-wal` 与 `-shm`，并以允许读写、不允许删除的共享方式一直占住到数据库关闭（审查 2026-12-17，M2）：
  这两个名称从此不能被删除或改名，也就换不成链接。SQLite 照常使用它们（实测：WAL 写入、`wal_checkpoint(TRUNCATE)`、旁边的只读
  连接、`VACUUM INTO` 与重新打开均正常；空的 `-wal` 在 SQLite 看来等同于不存在）。最后一个连接关闭时 SQLite 按名称删除这两个
  文件，被占住时删除失败并按 Windows 版的重试规则等待（实测关闭耗时约 2.9 秒、文件留下；不占住时约 1 毫秒），因此在最后一次关闭
  之前放开：此时 SQLite 自己仍以不允许删除的方式打开着它们，之后按名称删除只删掉这个名称本身（数据目录一直被占住，删除链接也
  不会删除它指向的文件），因此不需要 `SQLITE_FCNTL_PERSIST_WAL`；本项目使用的 SQLitePCLRaw 3.0.5 也没有提供它所需的
  `sqlite3_file_control`。`-journal` 无法这样占住：SQLite 每个事务创建并删除它，WAL 模式下只在新数据库切换到 WAL 时出现。
  备份的 `VACUUM INTO` 同样由 SQLite 按名称写入暂存文件：以管理员身份运行时，采集服务在 SQLite 写入期间一直占住这个暂存文件
  （不允许删除共享），它无法被换成链接。
- **拒绝的说明。** 采集服务以退出码 3 结束，标准错误最后一行为 `failed: <说明>`，前一行的 `MR-TEXT` 给出目录键
  （[collector-texts.md](../contracts/collector-texts.md) §2.2）：`startup.elevated_data_dir_elsewhere`（指定的位置不是默认的数据目录）
  或 `startup.elevated_data_dir_unsafe`（数据目录或其中的文件是链接、硬链接，或属于其他账户）。桌面端以界面语言显示这句话，
  并按无法启动处理。检查日志文件夹之后才遇到的拒绝（例如数据库旁的文件是链接）另记入本机日志 `startup/open_failed`。

仍然存在的风险：

- SQLite 按名称打开 `-journal`：检查之后、SQLite 创建它之前，开启了开发人员模式的普通程序可以在这个尚不存在的名称下放一个
  文件符号链接（数据目录被占住且不空，已无法换成 junction，只剩这一种）；WAL 模式下这个窗口只在新数据库第一次切换到 WAL 时出现。
  备份核对与升级前快照核对时 SQLite 以只读方式按名称打开暂存文件，情形相同，但只读。
- 只取属性的查询仍按路径进行：是否存在（`File.Exists`、`Directory.Exists`、`Path.Exists`）、读取前的大小上限（`game-install.json`、
  `calibration-rehearsal.json`、`speech-key.bin`、`updates\` 中安装包的长度）、日志轮转前的长度、档案保留排序用的修改时间，以及备份与
  导出完成后报告的字节数。它们最多经链接得知别处文件是否存在、多大、何时修改，并据此选择分支；随后的读取、写入、改名与删除都经
  辅助类重新核对，经链接时拒绝，所以不会读到别处文件的内容，也不会改动它。最后一个文件名本身是符号链接时，这些查询得到的是
  链接自己的属性。列表（`DataRootFile.GetFiles`/`GetDirectories`、`updates\` 的清理、档案目录）在文件夹被占住并核对之后进行，
  得到的是条目自己的名称与属性。共享校准的留证指纹改为取自已核对的句柄（修改时间与长度）。
- 两次操作之间不占住条目本身：每次读写都重新核对，但同一个名称可以在两次操作之间被删掉后换成别的普通文件（只能换成数据目录内、
  只有一个名称的普通文件，否则下一次操作拒绝）。
- 普通程序在数据目录中某个名称下放了链接或硬链接时，对这个名称的每一种操作（删除也在内）都被拒绝，直到它被移除：例如同一版本的
  更新下载会一直以磁盘失败结束，清理也跳过它。这只是同一用户本来就能对本软件造成的拒绝服务，不涉及别处的文件。
- 共享校准本地重置（§8.2）替换 `state.json` 时，进程恰好在加上备份名之后、改名之前被结束，`state.json` 与
  `.unreadable-<UTC 时间>` 是同一个文件的两个名称：以管理员身份运行时 `state.json` 因有第二个名称而按「无法打开」处理（§8.2，
  保守的一侧），直到删除那个备份；普通权限运行照常读取。此前的做法在这一刻会让 `state.json` 暂缺，读作「从未作出过任何决定」。
- 写法上通向数据目录、但经本机共享（例如 `\\localhost\C$\...`）的 UNC 路径不能解析回本地路径，不按数据目录处理；这类路径只会
  来自命令行或带 High 完整性标签的通信管道。
- 以管理员身份运行的桌面端自己写的文件（`desktop.ini`、`recovery\`、安装目录中的 `note-images\`）不在此列。
- 用户经 IPC 指定的导出与备份路径不在此列：通信管道带 High 完整性标签（§8），普通程序无法替用户指定。
- LocalAppData 被重定向、或设置了其他 `MR_DATA_DIR` 的用户不能以管理员身份运行本软件；在以管理员身份打开的终端里运行
  会启动采集服务进程的集成测试与桌面端测试，以及在测试进程内调用 `Program.Main` 的单元测试，也同样被拒绝（退出码 3）。
  `scripts/test.ps1`（`scripts/verify.ps1` 经由它运行测试）检测到提升权限的终端时先打印警告
  （[tests/Collector.IntegrationTests/README.md](../tests/Collector.IntegrationTests/README.md)、
  [tests/Desktop.Tests/README.md](../tests/Desktop.Tests/README.md)）。

## 5. 原始报文的处理

- 普通接口的抓包过滤器只按有界本机地址集合过滤（`ip and tcp and (host <地址> or …)`）；
  规范回环接口只过滤 IPv4/TCP。不按远端地址过滤，
  以免在新连接建立与过滤条件更新之间漏掉 Oodle TCP 初始化数据（诊断日志记为 `remote_ip_filter = false`）。
  Npcap 因而会把同一本地网卡上其他程序的 TCP 报文短暂送入进程内的有界缓冲区；只有系统 TCP 表确认属于
  游戏进程、且不是网页连接或游戏进程内服务端所接受连接的那些连接才会被解码（[capture-diagnostics.md](capture-diagnostics.md) §5.5），其余报文在缓冲区中丢弃。无关包不进入业务解析、trace、日志或数据库，也不会落盘。
- 抓包回调复制出**判定所需的最小字段**后立即释放缓冲区。
- 有界队列中的元素在解析后立即归还，不做任何持久化。
- 解析器除按档案认领报文外，还在绑定国服或国际服档案时把服务器下发的报文与三种固定内容比较（繁中服没有观测，不比较）：通关结算
  （[protocol-profile-format.md](protocol-profile-format.md) §12），以及同一种报文承载的副本开始宣布与剩余时间（同文件 §13）。
  比较只在内存中进行，不保留任何字节。命中通关结算时产生一个胜利事件；命中开始宣布或剩余时间时产生一个只携带
  时限秒数或剩余秒数的事件，用于判断这一场是中途加入还是开局进入（[state-machine.md](state-machine.md) §3.14）。
  这些事件的键与其他事件的键构成相同（[state-machine.md](state-machine.md) §7.3），负载只以 SHA-256 摘要出现。
  这不是新的读取：比较的对象是采集服务本就解码的游戏连接报文。诊断日志对通关结算只记下结算出现过、
  对应哪条记录、是否由它记为通关、距离离开副本多久以及累计次数；对开始宣布与剩余时间只记下种类、对应哪条记录、
  所带的秒数、是否由它作出判定以及判定结果（`protocol/duty_start_signal`）。两者都不含负载、哈希、opcode 或副本编号
  （[capture-diagnostics.md](capture-diagnostics.md) §8）。
- 副本阶段跟踪（只用于悬浮窗「提醒与宏」显示当前阶段，不影响任何记录、统计或状态判定）：仅在绑定国服档案、
  客户端版本不早于 `2026.11.03.0000.0000`、且本次记录已进入水滩村或幻龙残骸密约之塔时，采集服务在本次记录的游戏连接上
  另读取以下报文（[protocol-profile-format.md](protocol-profile-format.md) §15）：该副本的副本指挥报文（阶段与目标的进展）；
  幻龙残骸密约之塔另读取系统日志报文中的场地编号与倒计时、封闭、解除三种消息，NPC 的死亡通知，以及技能效果报文中的
  施放者与目标的段头编号和效果类型（是否为伤害）。这些段头编号可能属于其他玩家或 NPC，只在内存中用于判断哪个 BOSS 被击败，
  至多保留 512 条、随该次记录的跟踪器一并丢弃；不读取角色名、技能编号与伤害数值，不写入数据库、日志、取证文件或诊断报告。
  对外只发布「阶段已变化」的事件（不带负载）与 `GetCurrentRun` 应答中的阶段名 `duty_phase`（如 `boss2`、`unknown`）。
  更新的国服版本在一次完整、由已验证通关结束的记录中按报文形状重新学习各类报文对应的 opcode，学到的映射写入数据目录的
  `duty-stage-calibration\`（§9）；该映射只有 opcode 之间的对应关系，不含报文正文。以上内容均不离开本机。
- `run_events.detail_json` 只允许：opcode 编号、方向、报文长度、时间戳、
  被解析出的 id 型字段（`content_id` / `territory_id` / `roulette_id` / `job_id`）与档案 id、
  副本开始宣布与剩余时间携带的秒数（`time_limit_seconds` / `remaining_seconds`），
  以及事件序列空洞已知丢失的观测条数（`dropped_count`）。
- **禁止**写入：原始字节、十六进制转储、聊天内容、角色名、队友信息、
  IP 地址、MAC 地址、任何其他玩家的可识别信息。
- 角色档案（`character_profiles`，[data-model.md](data-model.md) §4）不构成例外：档案的显示名称由用户自己填写，
  软件不从报文读取角色名，也不把名称与任何游戏内标识对照；`profile_id` 是本地自增编号。
- 心得分享图上可选显示的「游戏 ID」同样由用户自己填写（`用户名@服务器名`），生成分享图时以明文保存在桌面端设置
  `desktop.ini` 的 `share/game_identity` 中，供下次预填（§9）。这是本软件在磁盘上保存的唯一角色名；它只用于分享图，
  不经过采集服务，不进入数据库、日志、诊断报告或导出。
- 角色识别（schema 15，[data-model.md](data-model.md) §4.3，[state-machine.md](state-machine.md) §3.1）同样不读取角色名。
  采集服务从角色登录时服务器下发的登录报文中只取出负载前 8 字节，即角色永久标识所在的位置。该标识对同一角色在任何地方、任何时候都相同，
  比段头编号更敏感，因此读出后立即以本机密钥计算带密钥摘要（HMAC-SHA256 的前 32 位十六进制），复制出的字节随即清除，原值不保存、不写入日志、取证文件或任何导出。
  采集服务只在内存中、在本次抓包会话内记住每条游戏连接上登录的是哪个摘要，用于把该连接上匹配的导随对应到这个角色。
  角色识别关闭时，登录报文仍会被认出（以免重新开启时误认），但不计算摘要。
  数据库 `character_identities` 表只保存摘要与密钥指纹 `key_id`（8 位十六进制）。密钥为 32 个随机字节，保存在数据库所在文件夹的
  `character-identity.key` 中，以 Windows DPAPI 按当前用户加密。标识若不加密钥直接取摘要，可以与其他来源的同一标识比对而被认出；
  加上只存在于本机的密钥之后，数据库的副本（包括备份）只能说明见过几个角色，不能说明是哪些角色。该密钥与角色识别采证的 `identity-probe.key` 相互独立，
  摘要计算使用不同的域字节，因此取证文件中的摘要无法与数据库中的摘要相互比对。
  密钥文件存在但当前用户无法解密（例如数据目录被拷贝到其他账户或其他机器）时，不立即替换：连续 3 次抓包会话都无法使用之后，
  该文件才被替换为新密钥，在其他密钥下记下的角色随之删除，其记录保留原有的档案归属。在此之前，以及密钥文件只是暂时读不到时，
  文件不作改动，该次会话不区分角色，新记录归入当前档案。连续失败的次数以设置 `capture.character_identity_key_failures` 计数，
  其中只有一个整数。
  摘要与密钥指纹不离开采集服务：不经 IPC 传给桌面端，也不进入日志、取证文件、诊断导出、共享校准与记录导出（CSV、JSON）；
  桌面端只收到本地编号 `identity_id`、区服、登记状态、两个时间与记录条数。该功能可在设置中关闭
  （`capture.character_identification_enabled`）；关闭后不再区分角色，已记下的行保留。
- 角色识别在诊断日志中写入组件为 `character_identity` 的行，事件为 `key_unusable`、`key_replaced`、`key_replace_failed`、
  `key_unavailable`、`key_load_failed`、`identities_removed`、`observation_failed`、`identity_limit_reached`、
  `character_unknown_at_match`、`login_not_recognised` 与 `connection_limit_reached`。每行只含事件名、
  可选的计数（连续失败的会话数、删除的行数或相应的上限）与可选的异常类型名，不含标识、编号、摘要或密钥指纹
  （`CharacterIdentityNote`）。
- 诊断日志同样受此约束，除下述 Oodle 例外外不依赖调用方自觉。`RotatingFileLogger.Sanitize`
  在落盘前先把以 `game\ffxiv_dx11.exe` 结尾的游戏安装路径（包括不在用户目录中的）替换为 `[game-dir]`，
  再把任意用户的 profile 路径、Windows SID、IPv4 与 IPv6 字面量、
  以及连续 16 位及以上的十六进制串分别替换为 `%USERPROFILE%` / `[sid]` /
  `[ip]` / `[ip6]` / `[hex]`。阈值取 16 是为了保留用作 id 的短哈希前缀。
  适配器指纹为 12 位，UUID 分段更短；这些前缀不泄漏信息，却是区分两张网卡、
  两个会话的唯一依据。该行为由 `DiagnosticsLogHygieneTests` 验证，所有用例均执行，没有跳过项。
- 例外（2026-11-20，仅取证会话）：游戏版本没有可用的 Oodle 签名档案时，取证会话在本机游戏主程序文件中查找调用点
  （`protocol-profiles/oodle-signatures/README.md`「本机查找」）。每次查找，不论是否找全，日志都写一条
  `oodle_signature_discovery`：该文件的 SHA-256（8 位一组，有意避开上述 16 位替换）与大小、采用的模式及其来源、
  被放宽的字节；安装后的 `oodle_signature_scan` 另记各调用点的 RVA。只有作为最后手段时，日志才另外写入
  `oodle_signature_sections`（PE 节表）与 `oodle_signature_context`（调用点附近的几小段机器码，按字节以空格分隔写出），
  共三种情形：本机查找没能确定全部调用点（`incomplete`）；用查找结果的这一轮没有解出任何 IPC 分段且出现了解码失败
  （`decode_failed`）；上一轮用查找结果时没有正常结束（`crashed`，见下条标记文件）。每段从命中处之前 N 字节起，到其后
  4 字节调用操作数之后 M 字节止，代码限定每段不超过 384 字节：已确定的调用点 N = 96、M = 288，未确定的签名
  N = M = 32，且只取全文件中最接近的至多 5 处（与已知模式相差不超过 3 个字面字节）。这些字节与位置来自磁盘上的
  游戏文件，不是报文，不含进程内存地址、网络地址、角色、账号或任何玩家数据；其中的 RVA 与文件偏移是游戏文件内的位置。
  查找成功且解码正常时不写入机器码。范围与用途见 `protocol-profiles/oodle-signatures/README.md`「最后手段」。
- 不是为该游戏文件记录的签名（本机查找到的调用点，或模式来源档案的模式）交给 Machina 之前，采集服务在数据目录写入标记文件
  `oodle-discovered-<SHA-256>.marker`，其中只有该游戏文件的 SHA-256、写入时间、采集服务版本与连续遗留的轮数，不含路径、
  用户或报文数据。采集源正常停止时删除；桌面端正常退出与父进程看护都经停止事件在 10 秒内走到这一步，采集服务关闭时也先请
  采证轮次停止。这一轮读到 256 个 IPC 分段时也删除：这时区域连接经 Oodle 解压的报文流已经在用这组签名解码。第一个 IPC 分段
  不算数：Machina 对未压缩的数据包不调用 Oodle，而在标题画面，大厅连接会先送来少量 IPC 分段（审查 2026-12-16，M25）。
  进程被强制结束、崩溃、停止超过 10 秒、关闭手动启动的控制台窗口或 Windows 注销关机等未正常结束的情形会留下标记。
  第一次遗留时下一轮照常再试一次；同一版本连续第二次遗留后，24 小时内或换用另一个版本之前对同一文件两者都不再使用，改用
  Machina 内置表，取证会话并按 `crashed` 写出上述最后手段内容。删除该文件即恢复。
- 日志按大小滚动：单文件上限 **2 MiB**，最多保留 **5** 个文件，另按保留天数清理（设置项，1–90 天，默认 **7 天**）；当前文件无法滚动时
  最多增长到 **4 MiB**，之后的日志行不再写入（[capture-diagnostics.md](capture-diagnostics.md) §8）。
- 用户显式开启验证时，会额外生成 opcode 级取证文件。取证文件有**两条**通路，产物格式相同：
  命令行 `--capture-trace <out.jsonl>` 写入用户指定的路径；界面上的"开始验证"写入
  `<数据库目录>\traces\<时间戳>-<GUID>\`。两条通路均不含负载字节、地址或解析字段。
  每条消息只有序号、时间（相对毫秒、本机 UTC 时间与报文所属压缩包的服务器 epoch）、连接标识、
  方向、段类型、opcode、负载长度和负载 SHA-256 的 12 位前缀。连接标识是已哈希连接键的前 8 位，
  只用于在同一份取证内区分连接，不含地址，跨会话不可关联；summary 另按该标识汇总每条连接的消息数。
  验证界面接受 `queued` / `pop` / `entered` / `victory` / `left` 五个事件词，以及角色识别采证的五个步骤词。命令行取证另接受 `trash1`、`boss1`、`boss1_clear` 及编号 2 和 3 的对应标记，仅用于标记阶段开始或 BOSS 被击败的时刻。
- 取证文件的边界由**具体数值**限定：
  - 行数：消息行默认上限 20 万（`--max-lines`，最多可设为 25 万，即 `--trace-report` 能读取的行数；
    开启 `--duty-phase-probe` 时默认与上限均为 10 万），标记行上限 1 万；达到上限后只计数、不再写入，并在 summary 中标记 `truncated`。
  - 时长：界面通路每次会话最长 **2 小时**（从开始验证起计，含等待游戏或重启的时间），到时自动停止；
    命令行 `--duration-seconds <n>` 最大
    86400，**省略该参数或取 0 表示不限时长**，只由行数上限、游戏退出或 Ctrl+C 封顶。
  - 保留：界面通路的会话目录只保留**最近 10 个**，且不超过 **7 天**；启动时与每次会话
    结束后各清理一次，只删除本服务自身按 `<时间戳>-<GUID>` 命名写下的整个会话目录。
    命令行通路写入用户指定的文件，本软件不清理该文件，也不覆盖已有输出。
- 命令行取证可用 `--identity-probe` 显式开启身份探针，用于核实哪个字段能区分本人的不同角色。它额外写入
  段头中指向本机客户端的编号、以及部分下行报文负载前 8 字节的**带密钥摘要**（HMAC-SHA256 前 12 位），
  不写入原值，不读取角色名；摘要只取关于本人角色的报文，但其开头仍可能是其他玩家的标识（如小队列表）。
  密钥以 DPAPI 按当前用户加密后保存在本机数据目录的 `identity-probe.key`，不进入取证文件、日志或诊断导出；
  界面上只有玩家在「捕获诊断 › 工具 › 角色识别采证」中明确开始的一轮会开启它，维护者的"开始验证"与新区服采证都不开启；
  这一轮的状态只返回结论（能否区分）与各步骤是否读到数据，不返回任何标识或摘要。字段与上限见 [capture-diagnostics.md](capture-diagnostics.md) 的身份探针一段。
- 命令行显式开启 `--duty-phase-probe` 时，取证文件另含国服指定版本的 NPC 交战线索。Collector 将有限列表内的 NPC 段头编号、读条和技能目标编号映射为本次取证、连接内的顺序别名。只写候选事件、别名、公开副本控制编号、技能事件序号、目标槽位及伤害类型是否匹配。玩家编号、NPC 编号原值、名字、位置、技能编号、伤害数值及负载字节均不进入探针输出。原值映射只在内存中。有界汇总记录截断和遗漏的别名引用。探针仅由 CLI 使用，战斗中不读取标准输入。参见 [实机验证指南](live-validation-guide.md)。
- 摘要前缀只用于本地关联，不构成加密或匿名化保证；整份 trace 不作为公开 issue 附件，新区服采证时只由测试者私下交给维护者（§8.2「新区服采证的私下回传」）。
  完整格式见 [capture-diagnostics.md](capture-diagnostics.md) §9.2。
- 除下述经任务书明确批准的研究模式外，发布构建不保存原始负载；既有 trace、
  正式记录和诊断导出继续执行上述限制。

### 5.1 研究模式：被动候选验证的显式例外

目的仅为维护者离线核对候选报文的字段偏移，事实源为
passive-validation-batch.md（内部工作文档，不随仓库分发） §1、§2、§4.3 和 §5。
候选档案保持 CANDIDATE，`mentor_roulette_id` 保持空，观测不产生正式记录、统计、成就或语音。

- `capture.candidate_validation_enabled` 默认 false，`capture.research_payload_opcodes`
  默认空数组。只有前者显式开启、后者非空，且消息命中白名单时才能保存负载。
  单独开启候选验证只保存长度和摘要；清空白名单或关闭验证立即停止后续负载保存。
- 白名单仅接受候选档案中已声明、长度上界不超过 512 字节、未混淆的 opcode。
  未知或无长度上界条目拒绝加入，实际负载超过 512 字节时整段不保存，不截取前缀。
  此上限由用户于 2026-09-08 确认，并通过追加迁移同步数据库约束；默认关闭与明确白名单仍是前提。参考
  obfuscation-research.md（内部工作文档，不随仓库分发） §2.1 的混淆类型
  以及档案显式混淆集合，不推测或引入新的混淆 opcode 数字表。
- 原始字节只写入独立 `candidate_observations.payload_hex` 可空列。研究关闭时新观测的
  该列恒 NULL；ZONE_LOAD 推断锚点不带负载。禁止复制到 `run_events`、日志、trace、
  诊断报告或实时事件，普通分页查询也不返回原始负载。
- 排队期间的报文采样（`QUEUE_WINDOW_SAMPLE`）在排队登记到下一次进本之间记录**每一种**报文的
  方向、opcode、长度、首次时间、首个报文摘要和出现次数，用于定位尚未命名的弹窗报文。
  该采样不经过白名单，也不保存负载（`payload_hex` 恒 NULL）；每个窗口最多 512 种、15 分钟。
- 负载随观测账本保留，最多 20000 条观测 / 30 天，超出按最旧观测删除并清理关联核对历史。
  关闭研究不改写既有证据；查询、写入和导出执行保留期清理。
- 专用“导出证据”保留 `payload_hex`，因为该字段正是离线推导的输入。文件头
  `contains_raw_payload` 必须反映文件内实际存在的负载；存在时为 true，
  `research_payload_opcodes` 列出该快照内实际保存过负载的 opcode（即使当前开关已关闭）。
  不含负载时为 false 且数组为空。每行仍保留长度、摘要、会话内连接短标识和核对历史，
  不附加地址、角色或队友标识。证据文件及配套的 SHA256 校验文件只能写入现有 ExportPaths 规则允许的本地目录。
- 负载不是匿名化数据，关闭开关不会使既有文件成为脱敏文件；专用证据及含该表的数据库备份
  可能仍含原始内容。用户在本地核对后自行交给维护者；程序不自动上传、访问网络或公开发布。

#### 5.1.1 玩家入口：新区服采证页的「第二轮」（2026-11-21 负责人批准）

§5.1 的研究模式原本只在维护者工具（`--maintainer-tools`）中可用。负责人于 2026-11-20/21 批准一项明确例外：
为确定尚未支持区服的字段位置，新区服采证页提供面向玩家的「第二轮」（`qml/evidence/EvidenceCandidateRound.qml`），
它使用同一条候选验证通道，因而**会保存报文内容**，有别于只记元数据的新区服采证（§8.2）。范围与约束如下：

- **何时出现。** 只有采集服务报告：当前（或记住的已安装）客户端所在区服与版本**恰好**有一份随软件发布的 CANDIDATE 档案
  （`CaptureStatus.candidate_hypotheses` 非空且 `game_build` 已知），并且该版本没有可正式记录的档案
  （`profile_status = UNSUPPORTED_BUILD`）时，入口才出现；另外在这一轮开启期间保持显示。随软件发布的候选档案有两份：
  `protocol-profiles/cn/cn.2026.08.05.candidate.json`（国服 2026.08.05）与 `protocol-profiles/global/global.2026.11.03.candidate.json`
  （国际服 2026.11.03），两个版本都已有可正式记录的档案，因此目前没有满足条件的区服与版本，玩家看不到它；这一轮留给今后只有候选档案的版本。
- **记录什么内容。** 只有该候选档案 `hypotheses` 中声明、长度上界不超过 512 字节、未混淆的报文
  （国际服档案 19 项中的 14 项）保存完整负载，规则与上限同 §5.1；超过 512 字节的区域加载成员只记元数据。
  排队窗口与副本窗口的采样（`QUEUE_WINDOW_SAMPLE` / `DUTY_WINDOW_SAMPLE`）仍不经过白名单、不保存负载。
  候选是推测：个别报文可能并非预想的那一种，可能含与本人角色有关的信息（例如角色或对象的编号）。
- **事先告知与同意。** 开始前页面完整显示上述说明，并写明软件会在本机保留这些内容最多 30 天（含期间生成的数据库备份），
  以及软件读到的值和玩家改过的答案会写进导出文件；玩家必须勾选「我已了解并同意这一轮记录这些报文的内容」，「开始」才可用。
  「开始」在一条 `UpdateCaptureSettings` 中开启 `candidate_validation_enabled` 并把该档案全部可保存的假设写入
  `research_payload_opcodes`，同时绑定本轮唯一标识和协议档案。「结束并导出」在关闭前写入已缓冲的窗口元数据，
  关闭验证并清空白名单，随后只导出具有本轮标识和档案的观测及其复核记录。升级前没有轮次标识的数据留在维护者账本中。
- **断线或重启后继续导出。** 点击「结束并导出」后，桌面端在本机设置中暂存本轮标识和提交的核对答案，以便重新连接后继续同一轮。导出成功、玩家放弃重试，或确认已换到另一玩家轮次时，桌面端会清除这份草稿。
  导出成功后，桌面端在本机设置（`candidate_round/exported`）中记下本轮标识与两个导出文件的路径，使重启后这一轮仍显示为已导出，
  直到开始另一玩家轮次。
- **只在本机。** 证据写入本机数据目录的 `exports\candidate-evidence-*.json` 及同名 `.sha256`（§5.1 的专用导出，
  文件头 `contains_raw_payload` 表明本次文件中是否确实包含报文内容）。程序不上传、不联网发送、不自动联系维护者；是否以及如何私下交给维护者由玩家决定，
  不要发到公开 issue 或聊天。
- **如何删除。** 发出后可直接删除上述两个文件。软件自己的候选账本（`candidate_observations`）随 §5.1 的保留规则
  最多保存 20,000 条 / 30 天，过期自动清理；数据库备份若在此期间生成，也含这些内容，删除该备份即可。
- **向玩家显示软件读到的值（2026-11-21 负责人批准）。** 候选档案可以为个别报文声明未证实的猜测位置
  （`guesses`，[`protocol-profile-format.md`](protocol-profile-format.md) §3.5.1）。这一轮开启期间，采集服务从候选账本中
  **只取出这些位置的一两个字节**（由数据库截取，完整负载不离开账本），换算成随机任务、职业与副本的名称，
  经 `CaptureStatus.candidate_round_guesses` 交给卡片显示：步骤 1 排的任务、换职业前后的职业、步骤 4 进的副本。
  玩家可以逐项改成实际情况。导出时，软件读到的值与玩家改过的项一并写入证据文件的 `round_report`
  （`guessed` / `answered`；`answered` 只含玩家改过的项，没改过的猜测不当作玩家的回答），玩家不必另行说明。猜测只取本轮标识与协议档案相符的观测，不进入正式记录、统计、日志或诊断报告。
- **不改变什么。** 候选档案保持 CANDIDATE，不产生正式记录、统计、成就或语音，不作为本机校准模板；
  对没有开启这一轮的玩家，行为与此前相同。新区服采证与这一轮互斥，不能同时进行。

### 5.2 本机校准：不保留正文的观察

游戏更新后没有匹配档案时，本软件进入本机校准。该阶段
**只观察、不记录**。观测器持有上一版档案的报文结构，在每条报文到达时按该结构取出
轮盘编号、区域编号、职业编号等 id 类字段的值，只记录这些值以及报文的方向、opcode、长度
和时间。原始正文不保留任何字节，也不写入数据库。

0.3.4 起另在内存中保留**模板声明为选择器的字段取值**（当前国服模板为副本查找器状态编号）。
只有满足模板方向、长度、轮盘编号和普通值字段约束的报文才保留为候选；普通值字段不参与重新学习。
候选进入推断前，还必须对应同一 opcode 的已配对请求，并有按时序跟随的已知副本进入证据。
这些值均为模板指定的整数，不采集文本、坐标或角色信息。诊断的状态值计数仅覆盖已配对的
opcode，按 opcode 与字段名分组，**不与轮盘编号、连接标签或事件时间线一起导出**。

诊断计数表有固定上限，截断仅影响报告。用于判定的候选表同样有上限，但只要丢失的证据可能影响
时序或唯一性，就阻止生成可启用草稿。只有已知回执状态的冗余样本可以安全压缩。换区簇（最多 64 个）与
排本申请—回执配对（最多 256 条）只保留最近的部分，较早的依次舍弃，这不计为溢出。舍弃的换区簇只留下一项按报文形状
累计的计数：长度等于模板换区标记或区域报文的服务器报文，各有多少个舍弃的簇恰好含它一次（opcode、长度与次数，
不含时间与连接标签），与簇外出现次数一样覆盖证据存续的全部时间。

回执与匹配通知是两条报文的模板（国际服，[protocol-profile-format.md](protocol-profile-format.md) §11.3.1）另记两项，同样不含正文：
排本有效期间每个弹窗形状 opcode 出现的次数与其中带所排编号的次数（只有 opcode 与两个计数）；以及回执同时是职业报文时，
每条已配对回执按模板读出的职业编号与是否越界（与记录中保存的职业编号是同一种值）。模板的选择器字段只在报文到达时用来判断
该报文是否携带职业，取值不保留。另在内存中为每个连接保留最近一个匹配窗口内不一致的弹窗形状报文（opcode 与到达时间），
用来在随后进入已知副本时撤回别人那一场的匹配；不写入证据文件，进本或窗口过后即清除。

校准产物是一份普通的协议档案（§9 的
`protocol-profiles\`），用户核对时间线后才写出。校准期间的抓包与 §6 的 fail-closed 一致：
不启用正式解析与状态机，不写正式记录；观测器仅提取上述模板字段用于校准。

### 5.3 记录导入与截图的本机识别

「历史 → 导入记录」只读取用户自己选择或粘贴的内容，不读取游戏报文：

- **读取什么。** 表格（CSV、XLS、XLSX）、JSON 与数据库文件由采集服务按用户所选的本机路径只读解析；剪贴板中的表格文字
  （不超过 1 MiB）同样交给采集服务解析。截图每批最多 20 张，每张不超过 20 MiB 与 5000 万像素，由桌面端在本机识别，
  识别出的行交给采集服务预览；只有用户确认导入的行写入数据库。
- **本机识别进程。** 截图识别由安装目录或当前用户组件缓存中经过校验的 `ocr\local-ai-ocr.exe` 完成。它是桌面端启动的子进程（无窗口，一次处理一张图），
  不继承用户的环境变量，只得到一份允许清单（`OfflineOcrEngine::workerEnvironment`）：原样传入 `SystemRoot`、`SystemDrive`、
  `windir`、`TEMP` 与 `TMP`，`PATH` 设为系统目录（`GetSystemDirectoryW`，不用用户的 `PATH`），`OMP_NUM_THREADS`、
  `OPENBLAS_NUM_THREADS` 与 `MKL_NUM_THREADS` 设为 2；用户环境中的其他变量（`PYTHON*`、代理设置、各类密钥与库路径等）
  都不会传给它（审查 2026-12-16；此前继承全部环境变量，只去掉三个 `PYTHON*`）。它的当前目录同样是系统目录，
  不是用户可写的临时工作目录；它只按绝对路径读写。它只读取随软件发布、逐一核对过 SHA-256 的
  识别模型；加载模型之前它在自身进程内安装审计钩子，拒绝任何连接、绑定与域名解析。单张图片 90 秒内没有结果即结束该进程。
- **临时副本。** 识别与粘贴会在系统临时目录 `%TEMP%` 下产生图片副本：
  - `mentor-record-ocr-<随机>\`：正在识别的那张图片重新编码后的 `input.png` 与识别结果 `recognized.tsv`，该张识别结束、
    取消或失败时即删除；
  - `mentor-import-clipboard-<随机>\`：粘贴到导入窗口的截图（`<随机编号>.png`），在这一批导入期间保留，
    清空导入窗口或这一批已没有待导入的行时删除；
  - `MentorRecorder-clipboard-<随机>\`：粘贴到备注中的图片（`clipboard.png`），复制到 `note-images\`（§9）之后立即删除。

  这些文件夹由桌面端的对象持有，对象释放时删除。桌面端被强制结束或崩溃时，正在使用的文件夹会留在 `%TEMP%` 中，
  其中的截图可能显示角色名与服务器；本软件之后不会查找或清理它们，用户可直接删除。
- **不记录的内容。** 识别出的文字与识别进程的输出不写入日志或诊断报告；截图本身不进入数据库，也不上传。

## 6. Fail-closed

| 情形 | 行为 |
|---|---|
| 未安装 Npcap | `ERR_NPCAP_MISSING` + 安装指引；运行中的软件不下载、不内置（安装程序的下载见 §8.5） |
| 游戏未运行 | `ERR_FFXIV_NOT_RUNNING` |
| 客户端版本未知 / 无匹配档案 | `ProfileStatus = UNSUPPORTED_BUILD`，`ERR_PROFILE_UNSUPPORTED`，**不解析、不记录** |
| 档案存在但未经证据验证 | `ProfileStatus = UNVERIFIED`，同样不用于自动记录 |
| 字段解析失败 | 该字段留 `NULL`，降低 `detection_confidence`，**不猜测** |
| 事件序列出现空洞（解析队列溢出；或一条游戏连接的某一方向被放弃，且该方向本次会话交出过当前档案能解析的报文，尚无任何方向交出过时任一方向均算，见 [state-machine.md](state-machine.md) §7.5） | 进行中的记录按丢失观测收尾：已进本的判为 `INTERRUPTED`，尚未进本的记为「进本前取消」并标记待复核；**不补全** |

默认行为始终是**不记录**，而不是先记录、事后修正。

## 7. 代码来源与许可证

- 本项目采用 **GPL-3.0-or-later**（因为链接了 GPLv3 的 Machina.FFXIV 与 Qt Graphs）。
  详见 [third-party-licenses.md](third-party-licenses.md)。
- **不得**从 AGPL-3.0 项目复制任何代码或资源。若参考了某个项目的思路，
  必须在 `THIRD_PARTY_NOTICES.md` 中记录来源与参考方式，且只参考**公开文档已说明的**行为，
  不逐行移植。
- **不得**复制、内置或分发游戏的任何资源、二进制或数据表。
  `data/duties/`、`data/jobs/`、`data/i18n/` 中只存放本项目自行整理的、公开可得的 id ↔ 名称映射，
  并注明来源。`data/i18n/` 的繁體中文、English、日本語名称只用于界面显示，
  记录与统计仍以简体中文名称保存（[data/i18n/README.md](../data/i18n/README.md)）。
- **不得**分发 Npcap 或 `oo2net_9_win64.dll` 等第三方专有二进制。

## 8. 网络行为总览

| 方向 | 是否存在 | 说明 |
|---|---|---|
| 入站监听端口 | **否** | 无任何 socket 监听 |
| 出站连接 | **仅五类**，均只由采集服务发起 | 见下五行。无遥测、无云同步、无本软件自己的账号体系 |
| 　· 共享校准获取 | 默认开启，可关闭 | 只读 `GET` 固定公开仓库及其镜像中的索引与校准码，GitHub 优先，条件与限制见 §8.2 |
| 　· 在线语音合成 | **默认关闭** | 用户在设置中选择在线语音并填写密钥后，播报时将该条文字 `POST` 给用户选定的语音服务，取回 WAV 音频，条件与限制见 §8.3 |
| 　· 更新检查与用户主动下载 | 检查默认开启，可关闭；下载只在用户点击时 | 启动时及持续运行期间定期检查（详见 §8.4），只读 `GET` 固定仓库的发布元数据与必要的镜像发行版清单，GitHub 优先，条件与限制见 §8.4；用户点击「下载安装包」后，只读 `GET` 该版本的校验值与安装程序，核对一致才保留，采集服务从不执行它，条件与限制见 §8.6。不自动下载，不自动安装 |
| 　· 副本社区（提醒与宏） | 共享库下载**默认关闭**；查询与投稿只在用户点击时 | 设置开关管共享库下载与应用内点赞：打开后，玩家打开共享库或手动刷新时只读 `GET` 公开内容与点赞数文件；配置了 GitHub 应用的构建中，点赞状态的读取与点赞、取消点赞也要求该开关开启；维护者核验（仅 `--maintainer-tools` 且提供核验凭据时）同样要求开启。「投稿进度」的查询不受该开关限制，只在用户点击时发送所填的 Issue 编号。GitHub 登录与软件内直接投稿只存在于配置了 GitHub 应用的构建中（目前没有），目前的投稿在用户的浏览器中进行。环境变量 `MR_DISABLE_DUTY_COMMUNITY=1` 阻止以上全部请求（任何非空且不为 `0` / `false` 的值同样生效）。见 §8.7 |
| 　· 导随池 | 首次同意才开启，可随时关闭 | 按服只读下载，见 §8.8 |
| 安装程序下载 Npcap | 仅在安装过程中、且本机没有 Npcap 时 | 由安装程序（而非运行中的软件）从 `npcap.com` 下载固定版本的 Npcap 官方安装程序，校验 SHA-256 后启动，见 §8.5 |
| 本机 IPC | 是 | 仅命名管道 `MentorRecorder.<UserSidHash>.v1`（开发构建为 `MentorRecorder.<UserSidHash>.dev.v1`），ACL 限当前用户；采集服务以管理员身份运行时，管道另带 High 强制完整性标签（不可向上写、不可向上读），同一用户未提权的进程也无法打开；桌面端连上后核对管道的所有者，不属于当前用户即断开 |
| 抓包 | 是（只读） | Npcap，仅读取，从不发送 |

开发与发布期间另有联网行为，均不随软件运行：NuGet 包还原；`tools/duty-data-generator` 从 XIVAPI、thewakingsands 的 `ffxiv-datamining-cn` / `ffxiv-datamining-tc` CSV 导出与 GitHub 的提交 API 下载公开数据表与状态效果图标、`tools/release-mirror/sync_release.py` 在 CI 同步 Release（两个 Python 精确路径例外见 §2.1）；CI 工作流 `.github/workflows/ci.yml` 经固定到提交号的 Actions 安装 .NET、Python、Node.js 与 Qt，以 `pip install -r tools/requirements-ci.txt` 安装固定版本的 Python 测试依赖，以 `npx` 安装固定版本的 markdownlint-cli，并从 github.com 和 download.qt.io 下载固定版本的 cppcheck 与 Qt Creator 工具包、核对大小与 SHA-256（§2.1）。发布提交还从 GitHub 下载固定哈希的 Inno Setup 6 安装器与包含离线 OCR 的既有测试包，按需读取上一正式版的更新清单。维护者构建本地 OCR 组件时，`scripts/build-local-ai-ocr-worker.ps1` 在指定 `-InstallBuildDependencies` 时以 pip（`--require-hashes --only-binary=:all:`）安装 `tools/LocalAiOcr/requirements-build-hashes.txt` 中固定版本与 SHA-256 的构建依赖 wheel；以及开发者查阅文档。其中 pip 与 npx 的安装不在任何静态规则的识别范围内。

仓库引用同步另由 CI 中的 `tools/release-mirror/sync_refs.py` 调用 Git 完成：只向固定的两个 GitCode 仓库推送 GitHub 的 heads/tags，使用精确 lease、原子推送并回读验证，同步本身不删除目标独有引用。凭据仅在 Git 子进程环境中按目标 URL 限定，不写入仓库或软件。校准仓库通过源模板映射部署同一个脚本，在推送时、每 30 分钟，以及校准发布、证据与报告三个工作流每次运行结束后（不论成败）运行，覆盖 GITHUB_TOKEN 提交不触发 push 工作流的情况。
GitCode 上的分支只由 `tools/release-mirror/cleanup_refs.py` 删除：它只处理维护者在 `tools/release-mirror/cleanup-plan.json` 中逐条批准的分支（精确分支名与预期提交号；`main`、`dev` 与正式版标签不得列入，已在 GitHub 撤下的测试版标签可按同样的方式逐条批准），且只在该分支已不在 GitHub 上、GitCode 上的提交号与批准的一致、批准时登记的锚点提交已并入 GitHub 的 `main` 时删除。删除使用精确 lease 的原子推送，随后匿名回读核对；删除后分支在 GitHub 上重新出现时，工具把它恢复到 GitCode 并使该次运行失败。该工具使用同一个 `GITCODE_MIRROR_TOKEN`，由 `.github/workflows/cleanup-mirror-branches.yml` 每 6 小时运行一次，另在批准清单或工具的变更推送到 `main` 时、以及 GitHub 上删除分支时运行。
发布版本在运行时只发起 §8.2、§8.3、§8.4 / §8.6 / §8.9、§8.7 与 §8.8 五类请求，均由采集服务发出；安装时另有 §8.5 的一次下载。
桌面端不发起任何网络请求：打开网页一律交由系统浏览器处理，在线语音的音频由采集服务取回并写成本机文件后，
再由桌面端播放。桌面端为截图识别启动的 `ocr\local-ai-ocr.exe` 同样不联网（§5.3）。

### 8.1 本机备份：复制整个数据库，仅写入本机

桌面端的"每日自动备份"**默认开启**，可在设置中关闭。它每天执行一次：启动后连上 Collector 时，
或程序持续运行跨过零点后的检查中（每小时检查一次日期）；导随进行中则顺延到这一场结束 5 分钟之后，其间再次匹配则继续顺延。备份写入
`<数据库目录>\backups\`（默认 `%LOCALAPPDATA%\MentorRecorder\backups\`），
保留最近 **14** 份，超出部分按时间删除；同时清理该目录中遗留超过 1 小时的
`.mentor-export-*.tmp` 暂存文件。清理范围**仅限该由本软件管理的目录**。用户在
`BackupDatabase` 中自行指定的目标目录不受影响。

备份是数据库的完整副本，因此**可能包含**研究模式保存过的原始负载（§5.1）。
备份文件不是脱敏产物，不应作为可对外分享的诊断材料。

### 8.2 共享校准获取：只读下载（默认开启）

**用途与范围。** 游戏每次更新都可能重排 opcode。本机校准（§5.2）能够重新学习这些 opcode，
但每个玩家在每个补丁后都需重复一次，至少完成一次随机任务，并排过两个不同的随机任务。
同一区服、同一客户端版本的 opcode 编译在客户端内，对所有玩家一致，因此一名玩家的校准结果可供其他玩家复用。
用户于 2026-09-15 选定"从 GitHub 自动获取、默认开启"的方案，未采用纯离线校准码（不会自动生效）、
自建服务器（需要运维，国内可达性差，需要防刷）与默认关闭（多数玩家不会发现该开关）三种备选。
设计与评审见 plans/shared-calibration.md（内部工作文档，不随仓库分发）。此前，本文件规定发布版在运行时不发起任何网络请求。
这次调整新增了共享校准的只读下载；允许的请求、触发条件与限制如下。

**只读取固定仓库及其镜像。** 只读 `GET` 公开仓库 [`Harendotes-Tang/MentorRecorder-Calibrations`](https://github.com/Harendotes-Tang/MentorRecorder-Calibrations)
（2026-09-16 建立）及其 [GitCode 同名镜像](https://gitcode.com/Harendotes-Tang/MentorRecorder-Calibrations)中的 `index.json` 与校准码文件（`.mrc`）。
2026-10-13 增加 GitCode 后备读取；每次新的获取均先从 GitHub Raw 读取索引，失败时依次尝试 GitCode Raw API、原有两个 CDN：
`raw.githubusercontent.com` → `api.gitcode.com` → `cdn.jsdelivr.net` → `fastly.jsdelivr.net`。
GitCode 只允许 `/api/v5/repos/Harendotes-Tang/MentorRecorder-Calibrations/raw/index.json?ref=main`，
以及同一 `raw/` 前缀下的合法校准码路径加唯一的 `?ref=<40位完整提交号>`；不接受其他仓库、任意路径或额外查询参数。
第一份可读索引具有权威性：没有适用校准或条目已撤回时，不向其他镜像寻找旧候选。校准码先从提供索引的源读取，
该码读取或校验失败才尝试剩余来源；取消或禁用获取时停止，不因它们触发回退。
除本类请求、§8.3 的在线语音合成、§8.4、§8.6 的更新检查及按请求下载与 §8.7 的副本社区请求外，其余运行时出站行为仍然禁止：遥测、使用统计、崩溃上报、本软件自己的账号体系。§8.7 的 GitHub 登录只用于用户主动的投稿，且只存在于配置了 GitHub 应用的构建中。
0.7.11 发布时该仓库尚未建立，该版本的请求只会得到“未找到”。

**仓库内容。** 仓库中包含玩家提交的校准码、索引 `index.json`，以及提交台账 `submissions.json`；
另有证据台账与新区服候选草案，见下文"公开仓库的证据与隔离"。
台账按区服与客户端版本记录每次提交的 GitHub 账号数字编号、校准码校验值、提交时间与 Issue 编号，以及该账号此前被替换掉的校准码的校验值，
仅用于执行按账号的规则：每个账号每个版本同时只保留一份有效校准码；每个账号对同一版本的提交次数、每天可提交的版本数均有上限；
某个账号提交的校准码被维护者撤回后，该账号在该区服与版本下的提交暂停，经维护者复核后才恢复。**本软件从不下载该文件**，
`index.json` 中也不含任何账号信息。发布由玩家在浏览器中提交 Issue、由该仓库的 GitHub Action 校验后完成，
处理 Issue 的 Action 只使用 GitHub 默认的 `GITHUB_TOKEN`；把仓库同步到 GitCode 镜像的工作流另用仓库 secret
`GITCODE_MIRROR_TOKEN`，它只检出 `main`，不读取 Issue 内容。仓库中的脚本与模板按 GPL-3.0-or-later 授权；
玩家提交的数据（索引、提交台账与校准码），以及由证据摘要与新区服候选线索生成的证据台账 `evidence-ledger.json` 与
`candidates/` 下的候选草案，均按 CC0-1.0 公开，各提交表单中写明"提交即同意"。

**触发条件。** 下列条件同时满足时才会自动获取：区服与客户端版本已知；本机校准处于可启用状态；
采集设置 `shared_calibration_enabled` 为开启（默认开启）；并且当前版本**没有可用档案**，
或者在用的档案属于下面两种情形之一（1.4.0 起，见"已有档案时仍读取索引的两种情形"）。
游戏不必正在运行：客户端版本既可来自正在运行的客户端，也可来自本机记住的游戏安装目录（§9 的
`game-install.json`），因此软件启动后、玩家登录游戏之前即可获取。
同一区服、同一客户端版本、同一模板在 6 小时内最多自动获取一次。

**已有档案时仍读取索引的两种情形（1.4.0 起）。** 1.4.0 之前的规则是"已存在可用档案时不发出任何请求"。
实际运行中出现了两种这条规则挡住的情况：仓库撤回了一份错码，而已经在用它的机器永远读不到撤回；
仓库发布了更准确的校准码，但使用按排本推断档案的机器始终无法获取。因此，读取索引的条件调整为：在用档案属于下列任一情形时，
仍按上述同一节流读取一次索引——

- **在用的是其他玩家分享的校准**（来源为共享校准）：索引可能已把它撤回，或提供了更准的码；
- **在用的档案按排本推断匹配**（无论来源是本机校准、共享校准还是随包档案）：认服务器报文的码比它更准。

随包档案在用、或本机校准出来的、认服务器报文的档案在用时，仍然一次都不发出请求；
共享档案完整记录过一次并且判据全部通过、校准随之结束后，也不再读取。
这两种情形下索引中的码若要启用，就会替换本机已可用的档案，因此须排本与进本报文也核实通过（见下文"客户端行为限制"）。

读取的**请求与没有档案时逐字节相同**：同一个 `GET`，没有查询串、没有正文、没有任何标识信息，
与本节下文"请求不携带标识信息"完全一致。这次读取**不上传任何内容**，索引里没有、请求里也没有任何本机信息，
对端只能看到与平时相同的一次下载。读取的时间与结果记录在脱敏诊断报告的 `calibration.shared.recheck` 中。

**界面呈现与关闭方式。**

- 设置页"通用"中的开关「游戏更新后获取其他玩家的共享校准」对应上述 `shared_calibration_enabled`。其描述写明该项默认开启、自动校准开启时会联网查找其他玩家分享的校准，且请求不含账号或设备身份信息、不上传游戏数据。
  关闭后将取消进行中的获取并丢弃已下载的候选；已核实生效的共享档案不受影响。设置页"关于"中「查看软件说明」打开的说明窗口同样写明该项联网行为与关闭方式。
- 捕获诊断页的校准卡片说明共享校准所处的阶段：正在获取、等待核实、已使用、核实不符已改为本机校准、未取到、无人分享该版本、已按玩家选择改为本机校准。
  卡片不显示校准码、校准码编号、十六进制或拒绝原因记号。
- 「立即检查」只在本机仍处于校准状态时出现，用于使采集服务立即获取一次。该操作同样受上述条件、开关与总开关限制，
  只是不受 6 小时节流限制；不满足上述触发条件时（例如随包档案在用）不发出任何请求。
- 「手动导入校准码」供玩家粘贴他人提供的校准码。导入过程不联网，也不受开关影响；导入的校准码同样须先在本机流量中核实。
  导入时只比对本机此前下载到的索引与保存的撤回名单，不发出请求：索引列出的码按下载的码对待；本机读到过的任一份
  索引撤回过的码拒绝导入，即使之后读到的索引（例如镜像仍在提供的旧索引）不再列出这次撤回；
  任何索引都不认识的码须排本与进本全部核实通过后才生成档案，在此之前不产生记录（1.1.0 起）。
  本机的共享校准记录（§9 的 `state.json`）暂时无法读取时，导入同样不进行，可稍后重试。
- 本机共享校准状态损坏时，启动仍不获取共享校准。文件可读、当前没有在用的共享档案或尚未完成的处理时，用户可以确认备份并重置当前区服和游戏版本的状态。
  该操作不联网。采集服务核对用户看到的版本和本次损坏状态，在同一目录保留完整原件的同时原子替换 `state.json`。文件暂时打不开、已恢复、确认失效、备份或写回失败时保留原文件。
  重置不删除已下载的校准码或本机校准档案。原状态的本机选择和矛盾记录无法恢复，重置后该游戏版本只用本机校准。点击「清空校准进度」后才允许按原设置重新获取，在读到有效索引前仍不使用缓存码或手动导入的码。
- 「其他方式」中的「改为本机校准」先弹出确认，随后撤下正在使用或正在核实的共享校准。在点击「清空校准进度」之前，该版本不再获取、导入或绑定共享校准。
  这一选择保存在 `state.json`（§9）中；该文件正被其他程序占用而无法保存时，选择只在采集服务本次运行期间有效，
  卡片提供「重试保存」，诊断中 `last_refusal` 为 `USER_REJECTION_NOT_SAVED`。反过来，「清空校准进度」无法改写该文件时，
  这一选择与矛盾记录保持不变，该操作以可重试的错误告知玩家稍后再试（`calibration.discard.shared_records`），其余校准进度照常清空。
- 按排本推断匹配的共享校准核实通过后，卡片先说明该记录方式的代价，即记录中的匹配时间为申请排本的时间；玩家点击一次「同意，开始记录」后才会启用。

0.7.11 仅实现采集服务一侧，不含上述界面。该版本只能通过下文的**总开关**关闭下载，需要用户同意的共享校准不会启用。
0.7.12 起界面齐全，包含设置开关、立即检查、分享、导入与同意提示；存放共享校准的公开仓库亦已建立。

**请求不携带标识信息。** 请求没有 Cookie、安装 id、账号或令牌；除固定的
`User-Agent: MentorRecorder`（不带版本号）外不附加任何请求头。GitCode 请求只带上述固定 `ref` 查询参数，
其他来源不带查询串。URL 中只有固定仓库路径、公开分支或提交号、区服与客户端版本号。
与任何网络连接一样，对端服务（GitHub、GitCode、jsDelivr 及其 CDN）可以看到请求的来源 IP 地址与发生时间。

**附带流量。** 以下流量由操作系统发起。本软件不额外增加这些请求，但它们确实会发生：

- DNS 解析本次实际尝试的上述来源主机名；
- 遵循系统代理设置时，Windows 可能执行代理自动发现（WPAD / PAC 脚本）；
- 校验 TLS 证书时，Windows 可能访问证书机构，获取证书链与吊销信息（CRL / OCSP）。

**客户端行为限制。**

- 不跟随重定向，任何 3xx 均按失败处理，只接受 2xx。
- 不存储 Cookie，不发送 Windows 凭据。
- 响应最终地址必须与请求的固定地址完全相同，主机必须在上述四个主机的白名单内。
- 每个源的每次请求（索引或一份校准码）连接与读取合计 10 秒超时。
- 边读取边统计字节：索引超过 64 KB、单个校准码超过 4 KB 立即断开；校准码解压后另行限制为 16 KB。
- 索引按严格格式逐条校验，格式不符的条目丢弃；校准码解码后的规范载荷哈希必须等于索引登记的 `code_sha256`，且区服、客户端版本和匹配来源必须一致，条目标明模板（`template_sha12`）时模板也须一致，否则丢弃。
- 下载的校准码**不是档案**。它只写入 §9 的 `shared-calibrations\`，须先在本机流量中按结构核实，
  才会生成档案并用于记录。下载时候选按索引给出的提交人数从多到少排列，人数相同时没有冲突标记（`conflicting`）的在前，
  再依次按结构先验（`shape_prior` 为 true 的在前）、首次发布时间与校验值排列，每个版本最多取 8 份；条目标明的模板与本机当前模板
  不同的码先略过，不占这 8 份（没有标明模板的旧条目照常参与）。通过核实的候选中，
  认得出服务器匹配报文的码优先于按排本推断的码，其次是在分歧中占多数的码与提交人数更多的码。
- 本软件逐个报文比较正在核实的各份校准码：换区、区域与职业报文不论匹配方式都比较，匹配报文只在匹配方式相同的码之间
  比较，码中没有声明的报文不参与比较。一个取值的票数是带有该取值的各份码的提交人数之和。一份码在每个有分歧的报文上
  都是票数严格最多的取值，或者——仅限匹配报文——与其他取值票数相同、而只有它与这台机器在上一版本核实过的档案形状一致时，
  才算在分歧中占多数；没有分歧的码同样算作占多数。打破平票只用本机自己的先验，索引中的 `shape_prior` 与冲突标记只影响
  下载与核实的顺序，不参与这一判断。
- 核实的门槛取决于这份码与本机的情况。公开仓库列出的码，只有同时满足下列条件时，才在登录时换区报文按结构核实
  通过后即生成档案并开始记录，排本与进本报文在记录中继续核实：本机当前没有可用档案；仓库没有将它隔离（见下一条）；
  至少有一名提交者；没有提交人数比它更多的候选；在分歧中占多数。其余的码，即会替换本机已可用档案的、被隔离的、
  另有提交人数更多的候选的、在分歧中不占多数的，以及未在仓库发布的导入码，须排本与进本报文也核实通过才生成档案，
  在此之前不产生记录。每份候选实际采用的门槛见脱敏诊断报告中各判据的 `gate`（[capture-diagnostics.md](capture-diagnostics.md) §9.6）。
- 公开仓库可以在索引条目上写入可逆的隔离提示（`quarantined`，以及表示隔离轮次的 `quarantine_epoch`），条件见下文
  "公开仓库的证据与隔离"。隔离不是撤回：本软件仍下载并核实这份码，只是它须按导入码的门槛完整核实才能生成档案。
  按登录时换区报文生成、尚未完整记录过一次随机任务并通过全部判据的共享档案，读到隔离提示后暂停使用
  （诊断中 `last_refusal` 为 `QUARANTINED`），这份码回到核实中，它此前生成的记录不标记待复核；已完整记录过一次且判据
  全部通过的共享档案不因隔离撤下。读到隔离提示时若一场导随正在进行（已匹配或已进本），暂停推迟到这一场结束之后，
  与撤回在这种情况下的处理相同；届时重新判断：档案此时（包括刚结束的这一场）已完整记录过一次随机任务且判据全部通过的，
  继续使用，否则照上文暂停。推迟期间再读到的索引取代这次推迟：仍隔离这份码时重新推迟，不再隔离时不再暂停。档案写出期间这份码被隔离或门槛发生变化时，须按新门槛重新核实，未通过即丢弃写出的档案
  （`RECHECK_REQUIRED`）。
- 无论门槛如何，两个抓包完整的会话都对不上时撤下档案，它生成的记录标记待复核。每份共享档案开始记录的时间随档案
  保存在本机（§9 的 `state.json`），撤下时只标记这份校准自己生成的记录，重启之后同样如此。系统时钟回拨后，这份校准
  在记录期间结束的记录若早于保存的开始时间，开始时间随之提前并重新保存，这些记录因此同样会被标记。
- 读到的撤回只增不减：本机保存每个版本读到过的全部撤回（最多 512 个），之后读到的索引不再列出某次撤回时，名单不变。
  读到索引之后获取被取消或被关闭时，该索引的撤回与隔离提示同样保存。
  采集服务启动时先载入这份名单，采用磁盘上已有的共享校准码或档案之前先与之核对；已撤回的不再使用，在用的立即撤下，
  它生成的记录标记待复核。

**不上传数据。** 在共享校准一侧，本软件不向任何地方发送数据。校准卡片上的「分享给其他玩家」只在本机校准完成、
且当前正在使用本机校准档案时出现。点击后由系统浏览器打开 github.com 上预填的 Issue 页面，并将校准码复制到剪贴板。
页面内容对玩家可见，是否提交由玩家在浏览器中自行决定。
校准码过长、无法放入地址时只复制，不打开浏览器；桌面端只将 `https://github.com/` 下的地址交给浏览器。
2026-10-15 起多一种出现条件：正在使用的共享校准已完整记录过一次随机任务、
排本与进本的核对也都通过之后，同一位置出现「这份校准好用，告诉其他玩家」。机制完全相同：预填的是这台机器下载或导入的那份校准码，
表单里的「这份校准码的来源」一栏由地址参数预先填为"其他玩家分享，已在我的软件里核实通过并正常记录"（本机校准的分享同样预填对应的一句），提交后仓库把它计为又一个提交账号，让其他玩家的软件更优先核实它。
软件仍然不发送任何数据，核实结果从不自动回传。

捕获诊断页「工具」中的「共享校准证据」，以及「帮助适配其他区服」采证页第 ⑤ 步可选的「候选摘要」，以同样的方式交由玩家提交证据摘要。
采证页的主要回传方式不经过公开仓库，见本节下文「新区服采证的私下回传」。
点击「预览」（采证完成后为「预览候选摘要」）时，桌面端经命名管道向采集服务请求摘要（`GetCalibrationEvidence` /
`GetTemplateObservation`）；采集服务只读取本机已保存的内容，不发出任何网络请求。预览窗口显示将要公开的完整 JSON，
其格式固定为 `calibration-evidence-v1`（`contracts/calibration-evidence-v1.schema.json`）。两类摘要都只含区服、客户端版本、
软件版本、随机生成的摘要编号与会话别名以及各会话的健康计数；共享校准证据另含模板编号与校验值、校准码编号、隔离轮次，
以及每个健康且完整的抓包会话对换区、区域、职业与匹配四项各自的核实结论；新区服候选摘要另含操作标记、方向、段类型、
opcode、长度与窗口内外的计数。两者都不含报文正文、负载哈希、连接标签、角色、地址、设备标识或精确的游戏时间线。
只有玩家点击「复制摘要并打开提交页」后，桌面端才把完整 JSON 复制到剪贴板，并由系统浏览器打开
`https://github.com/Harendotes-Tang/MentorRecorder-Calibrations/issues/new` 上对应的 Issue 表单；摘要较短时同时预填在表单中，
较长时由玩家粘贴。是否提交由玩家在浏览器中决定；预览与取消不复制、不打开浏览器，也不上传任何内容。

**公开仓库的证据与隔离。** 证据摘要与新区服候选线索都以公开 Issue 的形式提交：摘要正文、提交者的 GitHub 账号与
提交时间对所有人可见，编辑或删除 Issue 不能保证清除历史与镜像中的副本。仓库的 Action 校验摘要格式，并把受理结果
记入仓库中的证据台账 `evidence-ledger.json`（摘要编号、随机会话别名、提交账号的数字编号、Issue 编号，以及各账号对每份码
每项报文的最新结论）；台账另记下工作流答复过的每个 Issue 的编号（包括未受理的）与首次答复时的台账序号，以及 `answered_floor`
（编号不超过它的 Issue 一律视为已答复），这部分不含账号编号。本软件不下载该文件。受理规则如下：

- 只计入注册满 30 天的账号。同一份码的同一项报文，每个账号只保留最新的一个结论，且该结论须有至少两个健康且完整的
  抓包会话一致给出。
- 同一项报文有至少 3 个账号判为矛盾、且判为矛盾的账号严格多于判为通过的账号时，Action 为这份码写入隔离提示并递增隔离
  轮次；隔离之后新收到的、属于当前轮次的通过结论达到 3 个且多于矛盾结论时，隔离自动解除。隔离不撤回校准码，也不暂停
  任何账号。维护者复核后可以用 `publish.py evidence lift` 手动解除隔离，触发隔离的旧矛盾结论随之作废，只有新收到的
  证据能再次触发；台账容量不足时，维护者可以用 `publish.py evidence compact` 删除以后不会再被计入的记录。
- 两个账号的 Issue 带有相同的摘要编号或会话别名时，归先被受理的 Issue：之后处理的 Issue 中重复的摘要编号被拒绝，
  重复的会话不被计入。唯一的例外是创建更早（编号更小）、且工作流此前从未答复过的 Issue：它首次被处理时收回这些编号与别名，
  先被受理的那份的受理记录与全部结论作废。已得到过答复的 Issue 事后被编辑、贴入他人已受理的摘要时，按复制处理。
  本软件为同一次抓包会话中的每个候选各生成一个随机会话别名。1.7.3 在同一会话中为各个候选使用同一个别名；
  这样的会话出现在多份候选的摘要中时，只计入最先受理它的候选，其他候选的摘要照常受理。
- 已计入结论的证据 Issue 与已归档候选草案的 Issue 在回复后自动关闭；仍在等待或未受理的 Issue 保持打开。新区服候选线索
  按元数据去重归档为仓库中的候选草案，始终为 CANDIDATE / BLOCKED，不会成为可用档案。

**新区服采证的私下回传。** 「帮助适配其他区服」采证页第 ⑤ 步请测试者把本轮的文件打包成一个 ZIP，私下交给维护者；
两份测试指南（[traditional-chinese-server-testing.md](traditional-chinese-server-testing.md)、
[global-server-testing.md](global-server-testing.md)）给出的方式是以电子邮件寄到 **mentorrecorder@gmail.com**，附件过大时改附 Google 云端硬盘链接。
本软件从不发送这些文件：页面只提供「打开所在目录」「导出诊断报告」「打开日志目录」等本机操作与「复制回传说明」，
是否回传、通过何种渠道回传，由测试者自行决定。页面列出的回传内容为：

- 本轮的取证文件 `trace.jsonl` 与校验文件 `trace.jsonl.sha256`（格式见 §5；不含负载字节与地址，但含每条消息的本机 UTC 时间
  与报文所属压缩包的服务器 epoch，可据此还原本轮的游戏时间线）；
- 诊断报告 JSON（[capture-diagnostics.md](capture-diagnostics.md) §9）；
- 测试者自己截取的状态截图；
- `collector-*.log` 诊断日志（已按 §5 脱敏，例外见该节 Oodle 一条）：这一轮用了软件在本机查找到的 Oodle 调用点，
  或退回了 Machina 内置表时，页面把它列为必须回传并说明原因；其他情况下视需要附上；
- 视需要附上的游戏目录中的 `ffxivgame.ver`；
- 测试者复制的「回传说明」文字：软件与游戏版本、Windows 版本（产品名与内核版本）、测试起止时间与时区、区服与所选网卡的名称、
  加速器或 VPN 的类别与测试者填写的名称、随机类型、测试者填写的副本与职业、事件标记、这一轮的情况、四项计数、附件清单，
  失败时另有失败原因。

页面同时提示不要附数据库、游戏程序或 DLL、账号密码与原始抓包，完整 trace 不要贴到公开 Issue。

**只有采集服务联网。** 桌面端继续禁止 `QNetworkAccessManager`（`NET-006`），打开网页一律交由系统浏览器处理。

**总开关。** 环境变量 `MR_DISABLE_SHARED_FETCH=1` 使获取完全不发生：不解析主机名，不建立连接。
任何非空且不为 `0` / `false` 的值同样生效。`scripts/verify.ps1`、`scripts/test.ps1`、`scripts/package.ps1`
均设置该变量，因此验证、测试、打包期间不会联网。

**静态检查约束。** `NET-006` 仍在全仓范围内禁止 HTTP 客户端（`HttpClient` / `WebClient` / `QNetworkAccessManager`，
以及 `HttpMessageInvoker`、`SocketsHttpHandler`、`WebRequest`、WinHTTP、WinINet、`URLDownloadToFile` 等），只放行四个文件，
且按仓库相对路径精确匹配，不按文件名或目录名匹配：本节的 `src/Collector/Protocol/Sharing/SharedCalibrationClient.cs`、
§8.3 的 `src/Collector/Speech/OnlineSpeechClient.cs`、§8.4 的 `src/Collector/Update/UpdateCheckClient.cs`，
与 §8.7 和 §8.8 共用的 `src/Collector/Community/CommunityHttp.cs`。
`NET-007` 管控主机名片段，每个片段有各自的放行名单。`jsdelivr` 只能出现在共享校准获取客户端与公开仓库脚本的镜像目录
`tools/shared-calibration/`；
`githubusercontent` 另有 `github-content-hosts` 变体，除上述两处外，还可以出现在 §8.4 的更新检查客户端、§8.7 的副本社区客户端、开发期下载公开数据表的
`tools/duty-data-generator/generate.py` 与 CI 专用 `tools/release-mirror/sync_release.py` 中；
GitCode API 主机仅放行共享校准客户端、更新客户端、副本社区客户端与该发布工具，GitCode 附件主机仅放行更新客户端与该发布工具。
GitCode 的三条规则同样识别拼接或插值得到的主机名：引号内以 `api.`、`file-cdn.`、`file-upload.` 或 `file.` 结尾（前面可带
`https://` 等协议前缀），随后紧接 `+` 或插值的 `{`（如 `"api." + MirrorHost`、`"https://file-cdn." + host`、`$"file.{…}"`）。
因此更新客户端拼出的 API 与附件主机落在其放行范围内，以这些写法拼出的上传主机仍然报错；把标签本身拆开（`"api" + "." + host`）
或经变量传入的主机名不在识别范围内。更新客户端的镜像测试 `tests/Collector.UnitTests/Update/UpdateMirrorTests.cs` 以
`"https://file-cdn." + mirrorHost` 构造重定向目标，附件主机规则单独放行这一个测试文件。
GitHub API 与设备登录端点（`api.github.com`、`github.com/login`）由 `github-api-hosts` 变体限定：在运行的软件中只能出现在
§8.7 的副本社区客户端（`CommunityHttp.cs`、`CommunityGithub.cs`）与只为用户在浏览器中打开登录页的桌面端副本社区控制器中，
另放行开发期数据生成器、该发布工具、安全质量门禁与公开仓库脚本目录。
专用上传主机 `file.gitcode.com` 由独立的 `gitcode-upload-host` 规则仅放行 `tools/release-mirror/sync_release.py`，
不放行更新客户端、校准客户端或同目录其他脚本。其余位置报错；
`tts.speech.microsoft.com` 只能出现在在线语音客户端（§8.3）。各处放行互不通用：共享校准客户端中出现语音主机名，
或语音客户端中出现共享校准的源，同样报错。`NET-008` 禁止直接使用套接字、域名解析、Ping 与 SmtpClient，
没有任何放行，四个客户端同样只经由 HTTP 客户端联网；`NET-009` 禁止脚本、工作流、QML 与桌面端自行下载或请求
网络资源，也禁止桌面端把远程地址交给 QML 引擎、任何代码以 XML 读取接口从远程地址加载，只以两个登记在案的行内标记
放行安装程序中创建 Npcap 下载页的那一行（§8.5）与 CI 工作流下载固定版本 cppcheck 与 Qt Creator 工具包的那一行（§2.1）；
`NET-010` 禁止 Python 代码引入或调用联网模块、自行监听，只按精确路径放行开发期数据生成器与 CI Release 同步入口（§2.1）。

### 8.3 在线语音合成：仅发送播报文字（默认关闭）

**用途与范围。** 播报原本只使用 Windows 自带的语音引擎。部分系统没有安装中文语音，已有语音的合成效果也可能较为生硬，
玩家在副本中难以听清「匹配成功」「副本结算」等提示。2026-09-16 确定采用「本机语音 + 可选在线语音」方案，
同时支持微软 Azure 语音与 OpenAI 兼容接口。设计方案见 plans/ui-redesign-2026-09.md §1 决策 6、§6（内部工作文档，不随仓库分发）。
此前只允许共享校准的出站请求；此次新增了用户主动启用后的在线语音请求。发送内容、启用条件与限制如下。

**默认关闭。** 只有同时满足下列条件时才会发出请求：用户在设置「播报」中将语音引擎选为在线语音；已选择服务并填写地址；
已填写自身的密钥；当前确有一条文字需要播报，或用户点击了「测试」。服务一栏为"不使用"（`provider = none`）时不发出任何请求。
首次切换到在线语音时，桌面端先弹出确认框，说明发送内容、发送目标与关闭方式。

**发送内容仅为该条播报文字。** 请求正文是本次要播报的文字，即模板渲染后的一句话，可能含副本名与进度数字，
另附用户选定的音色与语速；请求头中携带用户自身的密钥。请求不包含账号、角色名、队友、游戏报文、记录编号、安装编号，
也不包含任何可识别本机的信息。与任何网络连接一样，语音服务可以看到请求的来源 IP 地址与发生时间，
并按其自身的隐私政策处理收到的文字。服务由用户选择，密钥由用户自行申请；本软件不代替用户做出该决定。

**发送目标由用户选择。**

- 微软 Azure 语音：`POST https://<区域>.tts.speech.microsoft.com/cognitiveservices/v1`。区域由用户填写，
  必须是 2–32 个小写字母或数字（`^[a-z0-9]{2,32}$`），因此地址只能位于微软的该域名下。
  请求头只有密钥（`Ocp-Apim-Subscription-Key`）、`Content-Type: application/ssml+xml`、
  输出格式（`X-Microsoft-OutputFormat: riff-24khz-16bit-mono-pcm`）与固定的 `User-Agent: MentorRecorder`（不带版本号）。
  正文为 SSML，文字与音色名按 XML 转义。
- OpenAI 兼容接口：`POST <用户填写的地址>/audio/speech`，`Authorization: Bearer <密钥>`，JSON 正文为
  `{model, input, voice, response_format: "wav", speed}`。地址必须是 `https://`，仅本机回环地址
  `127.0.0.1`、`::1`、`localhost` 可以使用 `http://`，供用户在本机运行的服务使用；地址不得带用户名、密码、查询串或片段。
- 桌面端设置页的说明为"播报文字会发送到 <主机>"，主机名由采集服务给出（`GetSpeechSettings.target_host`）。

**密钥只保留在本机。**

- 采集服务使用 Windows DPAPI（当前用户）加密后保存为数据目录下的 `speech-key.bin`。更换 Windows 账户或更换机器均无法解密。
  更新密钥时，同目录可能有 `speech-key.bin.0.pending` 和 `speech-key.bin.1.pending` 两个 DPAPI 暂存文件。
  数据库将随机修订号与语音设置一并提交，采集服务据此选择生效的密钥。进程重启后可以直接读取已提交的暂存密钥，设置提交失败则继续使用此前生效的密钥。
  恢复旧数据库后，如果找不到与其设置匹配的密钥，需要重新填写。
- 密钥与其发送目标主机绑定。更换服务、修改区域或修改地址而未重新填写密钥，或主动清除密钥时，采集服务在设置提交后立即停用旧密钥，并尝试删除对应的密文文件。
  系统阻止删除时，例如文件正在被占用，密文可能暂留，当前设置下旧密钥仍处于停用状态。为某一服务填写的密钥不会被发送给另一服务。
- 密钥只写不读。桌面端提交后，采集服务的任何应答都不携带密钥，只返回 `has_key`。密钥不写入日志、脱敏诊断报告与数据库。
- 日志只记录错误码与主机名，不记录请求正文、响应正文或请求头。
- 落盘的只有 DPAPI 密文。运行期间，密钥会以普通字符串短暂驻留在采集服务的内存中，即经命名管道接收时与每次发送请求时。
  .NET 无法可靠地清零字符串，因此能够读取该进程内存的一方（调试器、崩溃转储）有可能看到密钥。加密前的字节缓冲会立即清零。

**合成音频缓存在本机。** 返回的语音音频写入数据目录下的 `tts-cache\<sha256>.wav`。缓存键是由服务及其地址或区域、所用模型、音色、语速与文字共同计算出的哈希值，不包含密钥。更换服务地址或模型后，不会复用旧配置的音频。
同一文字再次播报时直接使用缓存，不再发出请求。该目录上限 20 MB，超出部分按最近使用时间淘汰。桌面端只播放 `tts-cache\` 中的文件。
采集服务以管理员身份运行（§4.3 末条）时，缓存的写入、读取、打时间戳与淘汰都经 §4.4 的辅助类进行：普通的 `tts-cache\` 照常淘汰；
它或其中的文件是链接（或有第二个名称）时不经它写入、读取或删除，以免普通权限程序借管理员权限改动别处的文件（审查 2026-12-16，H1）。
淘汰因此跳过某个文件或整个文件夹时，本机日志记一次 `speech/speech_cache_trim_refused`（每个采集服务进程一次，审查 2026-12-16，CR S3）。
「测试」不读取缓存，每次均发出一次真实请求。

**客户端行为限制。**

- 不跟随重定向，任何 3xx 均按失败处理，只接受 2xx；401 与 403 报密钥无效，429 报额度用尽。
- 不存储 Cookie，不发送 Windows 凭据，不做自动解压。
- 每次请求的连接、响应头与正文合计 8 秒超时。
- 边读取边统计字节，响应超过 5 MB 立即断开；`Content-Type` 必须是 `audio/*` 或 `application/octet-stream`；
  内容必须能解析为 RIFF/WAVE 16 位 PCM，否则丢弃且不写入缓存。
- 同一时刻只发出一个请求，排队最多 3 条；超出部分直接报失败，桌面端改用本机语音播报。
- 任何失败都只转换为一个错误码（`ERR_SPEECH_*`，见 contracts/error-codes.md），响应正文不回显给桌面端。
  桌面端改用本机语音播报同一文字，并只提示一次。

**附带流量。** 与 §8.2 相同：DNS 解析语音服务的主机名；遵循系统代理设置时可能有代理自动发现（WPAD / PAC）；
校验 TLS 证书时 Windows 可能访问证书机构（CRL / OCSP）。

**只有采集服务联网。** 请求由采集服务发出，桌面端仍然禁止 `QNetworkAccessManager`（`NET-006`）。
桌面端只通过命名管道请求 `SynthesizeSpeech`，取得本机文件路径后用 `QSoundEffect` 播放。

**关闭方式。** 在设置「播报」中将语音引擎改回本机语音，或将服务改为"不使用"，之后不再发出任何请求。密钥可在同一处清除。

**总开关。** 环境变量 `MR_DISABLE_ONLINE_SPEECH=1` 使在线语音整体不可用。每次合成之前都会读取该变量，
已设置时直接返回 `ERR_SPEECH_DISABLED`，不解析主机名，不建立连接，也不读取缓存。任何非空且不为 `0` / `false` 的值同样生效。
`scripts/verify.ps1`、`scripts/test.ps1`、`scripts/package.ps1` 均设置该变量，因此验证、测试、打包期间不会联网。

**静态检查约束。** 见 §8.2 末段：`NET-006` 精确放行 `src/Collector/Speech/OnlineSpeechClient.cs`，
`NET-007` 限定 `tts.speech.microsoft.com` 只能出现在该文件中。OpenAI 兼容接口的地址由用户填写，仓库中没有对应的主机名可供检查；
守住该接口的是"只有该文件能发出请求"这一约束，以及上文对地址格式的校验。

### 8.4 更新检查：只读取发布元数据（默认开启）

**用途与范围。** 本软件依赖游戏协议，旧版本在游戏更新后可能停止记录，需要通过新版本提供修复。
此前用户只能自行查看发布页；更新检查让软件读取发布页上的版本号，与自身版本比较，并在发现新版本时提示用户。
**检查本身不下载安装包，不执行返回的任何内容。**安装程序只在用户点击
「下载安装包」后另行下载（§8.6）；无论检查还是下载，采集服务都不执行取回的内容，运行中的本软件也从不替换自身的任何文件。
这项功能于 2026-09-17 纳入允许的联网范围，新增了自动更新检查。请求内容、触发条件与限制如下。

**GitHub 优先，失败时读取完整镜像发行版。** 每次检查先以 `GET` 读取
`https://github.com/Harendotes-Tang/MentorRouletteRecorder/releases/latest/download/UPDATE-METADATA.json`，
解析实际版本 `version` 和必需的 `update_policy`，在本机选出适用版本。仅当该附件返回 HTTP 404 时才尝试同目录的
`BUILD-METADATA.json`，以支持尚未提供新入口的历史版本。定向发布时，旧入口只列出最近的全区版本。
GitHub 返回有效版本后结束本次读取，即使没有可用更新也不再访问镜像。超时、连接、HTTP 或内容校验失败时，
尝试固定镜像仓库 `Harendotes-Tang/MentorRouletteRecorder`。
镜像清单地址固定为 `https://api.gitcode.com/api/v5/repos/Harendotes-Tang/MentorRouletteRecorder/releases?page=1&per_page=20`。
只考虑三段正式版本号、非草稿且非预发布的发行版，要求更新清单、同版本安装程序及其 `.sha256` 都是名称唯一的附件。
每个标签优先选择 `UPDATE-METADATA.json`，缺少该附件时才选 `BUILD-METADATA.json`。新清单校验失败时跳过该标签。
清单最多 20 个发行版、每版最多 100 项资产、正文最多 256 KiB；不采用清单给出的任意下载 URL。
客户端按版本由新到旧尝试合格候选的元数据，使用本地构造的固定附件 API 路径
`/api/v5/repos/Harendotes-Tang/MentorRouletteRecorder/releases/v<版本>/attach_files/<选定清单文件名>/download`，
只有元数据版本与标签一致才接受。镜像返回的旧版本不能覆盖本机已经接受的较新版本；镜像尚未同步属于正常情况，
这次检查仍记为成功（`OK`），保留已知的较新版本。接受过带 `update_policy` 的版本之后，同一版本或更新版本的元数据必须仍带策略，
且 `all`、`CN`、`TC`、`GLOBAL`、`security` 都不能低于已接受的值。客户端兼容历史上同版调高目标的清单。
今后的安全补发必须升版并声明 `ALL SECURITY`，不得替换同名附件。任一目标降低或策略消失则拒绝，记为 `MALFORMED`，保留已接受的策略。降低目标可能把不适合某个区服的版本推给它，
本机无法区分维护者的有意调整与过时或被篡改的副本，因此只接受只增不减的策略。
例外是 GitCode 镜像对同一版本仍给出调高之前的策略：这是镜像尚未同步，记为成功（`OK`）并保留已接受的策略；
同样的应答来自 GitHub 时仍记为 `MALFORMED`。
以上只约束同一来源内的先后。镜像只是 GitHub 发布的副本：已接受的版本得自 GitCode 时，GitHub 的成功应答始终权威，
即使版本更低、目标降低或没有策略也替换缓存，以免镜像误发后撤回或被篡改的虚高版本永久锁住提示（2026-12-16 评审 M1）。
原始响应只在内存中解析。仅缓存通过校验的版本、来源与公开策略，以及检查时间和结果。检查不下载校验文件或安装程序，也不使用发行说明正文。

**按区服选版。** 自动与手动检查使用同一份元数据。采集服务只在本机核对所有已建角色所在区服，
包括已命名、有身份绑定、有记录或有正基数的档案，跳过空白占位档案。未命中时采用全区版本，命中多个区服时取其中最高的适用版本。
读取本机档案失败时不让状态查询失败：沿用上一次读到的区服，本次运行从未读到时采用全区版本，并在本地日志记一次
`update/update_region_read_failed`（只含异常类型与经脱敏的说明）。
界面语言、当前角色和统计筛选均不影响结果。检查请求不包含角色、区服或匹配结果。用户打开发布页或下载时，地址包含所选版本号。

**触发条件。** 检查只在采集服务应答 `GetStatus` 时顺带发起，因此**只有桌面端处于连接并轮询状态时才会发生**：
没有桌面端连接的采集服务（例如 `--capture-doctor` 或命令行重放）永远不发出该请求。
每个进程启动后第一次应答 `GetStatus` 时检查一次（1.1.1 起；上次检查距今不足 1 小时则不检查，以免反复重启变成反复请求），
之后同一进程内每 24 小时最多一次，并附加 0–2 小时的随机抖动，以免同一时刻集中请求。
上次检查的时间持久化保存；包含后备尝试的整次失败同样计入，不在该次操作结束后立即重试。
检查结果无法写入本机数据库时，在本地日志记 `update/update_state_write_failed`（只含异常类型与经脱敏的说明），
状态仍按已保存的内容报告；这次尝试只在本进程内计入节流，重启后按已保存的时间判断。
另有一种用户主动触发：设置页与「关于」页的「检查更新」按钮（IPC `CheckUpdateNow`，1.1.1 起）立即检查一次，不受每日节流限制；
仍受下述开关与总开关约束，关闭时不发出任何请求。
采集设置 `update_check_enabled` 关闭时不发出任何请求。

**界面呈现与关闭方式。**

- 发现更高的版本时，总览页出现横幅「有新版本 x.y.z」，其上有主按钮「下载安装包」、「忽略此版本」与「查看更新说明」三项。
  「下载安装包」请采集服务下载该版本的安装程序；下载开始后该按钮依次变为「取消」「立即安装」，失败时为「重试」，
  旁边另有「在浏览器中下载」（§8.6）。「在浏览器中下载」，以及所连接的采集服务不支持软件内下载时出现在主按钮位置的
  「下载新版本」，把该版本安装程序在本项目发布页上的地址（下文的 `installer_url`）交给系统浏览器，由浏览器下载，
  安装程序由用户自行运行；采集服务没有给出可用的安装程序地址时，改为打开下述发布页，并以一句提示说明已改为打开发布页。
  「查看更新说明」打开本机适用版本的发布页。GitHub 使用
  `https://github.com/Harendotes-Tang/MentorRouletteRecorder/releases/tag/v<版本>`，旧元数据沿用 `releases/latest`。GitCode 使用
  `https://gitcode.com/Harendotes-Tang/MentorRouletteRecorder/releases/v<版本>`。
  桌面端先核对 HTTPS、固定 owner/repository 与允许路径；GitCode 链接必须是该正式版本的发布页或
  `releases/download/v<版本>/MentorRecorder-<版本>-setup.exe`，不能带查询串、片段或其他仓库地址。
  GitHub 安装程序链接同样限定本项目的发布下载路径。核对通过才交给浏览器；设置页“通用”与“关于”中的同名按钮行为相同。

  「忽略此版本」只影响本机的提示，不改变检查本身；它只对被忽略的那一个版本有效，出现更高的版本时横幅会再次出现。
  当本机版本尚未包含最近的全区安全修复时，界面强烈建议更新，提供「24 小时后提醒」。本机按安全修复版本保存 24 小时的延迟，
  重启或后续普通更新不重置此时间。新的安全修复会再次提醒。用户仍可关闭检查，自主决定是否下载与安装。
  下载开始之后该按钮隐藏，已经开始的下载不会因忽略而从总览页消失。
- 设置页"通用"的「更新」中，开关「检查新版本并提示」对应上述 `update_check_enabled`，默认开启。
  关闭后不再发出任何请求，横幅随之消失；正在进行的下载随即停止，已下载的安装程序随之删除，「下载安装包」也不再下载任何内容（§8.6）。该面板另以小字显示最近一次检查的时间与取到的版本号，
  并提供「检查更新」按钮（1.1.1 起）：点击后立即检查一次，结果以一句提示说明；有新版本时该按钮随下载的状态变为「下载安装包」「取消」「立即安装」或「重试」，旁边另有「查看更新说明」。开关关闭时「检查更新」不可用。
- 设置页"关于"在有新版本时，于版本号一行附带「有新版本 x.y.z」，并同样提供「查看更新说明」与随下载状态变化的同一个按钮；没有新版本时该位置是「检查更新」（1.1.1 起）。
- 设置页"关于"中「查看软件说明」打开的说明窗口「这个软件做什么、不做什么」列出五类联网，其中「联网三」写明检查新版本
  （默认开启，可关闭），以及只有在用户点击「下载安装包」之后才下载、再点击「立即安装」才启动安装程序；
  它写明检查与下载都先访问本项目在 GitHub 的发布页、读取失败时改用 GitCode 上的同名镜像，并说明 GitHub、GitCode 及其下载服务
  能看到用户的 IP 地址。
  该窗口是普通的说明窗口，不需勾选或确认，首次启动时也不弹出；此前记录确认状态与说明版本号的做法已经取消。

**请求不携带标识信息。** 请求没有正文、Cookie、安装 id、账号或客户端令牌，也不发送 Windows 凭据；
除固定的 `User-Agent: MentorRecorder`（不带版本号）外不附加任何请求头。GitCode 清单仅带固定分页查询，
元数据附件地址含公开版本号；重定向目标可带平台签发的签名查询串。它们不包含当前运行版本、设置或本机标识。
对端服务可以看到来源 IP、发生时间及所请求的公开版本；安装程序和校验值只在用户点击「下载安装包」后请求（§8.6）。

**附带流量（重定向目标的 CDN 主机）。** `releases/latest/download/` 是一个重定向地址，
文件本身位于 `*.githubusercontent.com` 之下，具体主机名由 GitHub 决定，并会随时间变化。
因此本软件显式跟随该重定向，最多 3 跳，且每一跳都必须是 `github.com` 或 `*.githubusercontent.com` 上
默认端口的 `https` 地址。主机白名单按**后缀**匹配，正是因为 GitHub 会在不同的 `*.githubusercontent.com`
主机之间迁移发布资产，固定某一个主机名会使检查在下一次迁移后失效。§8.6 的下载不沿用这条规则，使用范围更小的名单。
GitCode 清单只接受原固定地址；元数据附件允许固定项目的 API 下载地址、`gitcode.com` 同版本同文件的下载路径，
以及 `file-cdn.gitcode.com/11065764/releases/<发布目录>/<选定清单文件名>`。项目数字 ID 固定为 `11065764`，
不放行其他项目或任意 `*.gitcode.com` 子域；同样逐跳校验，最多 3 跳，拒绝用户信息、片段、非 HTTPS 或非默认端口。
此外，以下流量与 §8.2 相同，由操作系统发起：DNS 解析上述主机名；遵循系统代理设置时，
Windows 可能执行代理自动发现（WPAD / PAC 脚本）；校验 TLS 证书时，Windows 可能访问证书机构（CRL / OCSP）。

**客户端行为限制。**

- 只接受 2xx，以及跳向上述白名单的重定向；超过 3 跳、跳向白名单之外的主机、跳向非 `https` 或非默认端口的地址，均按失败处理。
- 不存储 Cookie，不发送 Windows 凭据。
- 整次检查的连接、重定向与读取总预算仍为 15 秒；GitHub 最多占用前半预算，GitCode 使用剩余预算。
- 元数据正文超过 16 KiB 立即断开；镜像清单另受上述 256 KiB 与条目数限制。
- 两种清单都要求有效的 `version`。新清单必须包含完整的 `update_policy`，兼容清单缺少策略时按全区普通版读取。非法 JSON、缺失或非法版本、非法策略和镜像标签版本不符均拒绝。镜像清单的重复字段、重复资产等歧义同样拒绝。
- GitHub 失败可在同次操作中回退；用户取消或禁用时停止所有后续请求，不触发镜像尝试。
- 所有来源均失败时保留此前成功检查所得的版本，不凭网络失败撤销已有更新提示；自动检查不弹出失败提示。
- **检查不下载安装包，也不执行下载内容。**检查本身不取回安装包，不写入可执行文件；安装程序只在用户要求时下载（§8.6）。
  运行中的本软件从不替换自身的任何文件。

**不上传数据。** 该类请求均为匿名只读 `GET`，没有请求正文；不发送本软件的版本号、设置、记录或任何本机信息。
请求由采集服务发出，桌面端继续禁止 `QNetworkAccessManager`（`NET-006`），发布页与浏览器下载时安装程序的地址一律交由系统浏览器打开。
检查结果经命名管道传给桌面端，即 `GetStatus` 应答中的可选对象 `update`（`enabled`、`update_available`、
`latest_version`、`security_version`、`release_url`、`installer_url`、`last_checked_at_utc`、`last_outcome`，以及 §8.6 的下载状态 `download`）；
「检查更新」对应的 `CheckUpdateNow` 与 §8.6 的两条消息在应答中给出同一个对象。
其中 `release_url` 为上文按已接受来源构造的公开发布页；`installer_url` 为该来源固定项目下
`releases/download/v<版本>/MentorRecorder-<版本>-setup.exe`，与 `latest_version` 同时出现、同时缺席。
兼容旧客户端的 `update.latest_version` 只保存全区版本，`update.latest_source` 保存它的来源。新客户端在 `update.release_policy` 独立保存发布版本、各目标和来源。旧客户端读到更高全区版时沿用该版本和来源，保留已知安全下限。重启后据此
构造这两个地址，因此从 GitCode 得知的版本在重启后仍给出 GitCode 的地址；它只记录版本号的出处，不影响下一次检查
先请求哪个来源。
`latest_version` 为本机适用的三段纯数字版本。`security_version` 为仍需提醒的安全修复版本，无需提醒时为空。`release_url` 与 `GetCalibrationShareCode.issue_url` 一样只交给浏览器打开，
采集服务从不请求这两个页面。`installer_url` 供浏览器下载使用；软件内下载每次重新从 GitHub 开始，失败才请求
GitCode 同版本固定附件 API（§8.6），不会因上一轮使用过镜像而优先请求镜像。

脱敏诊断报告中对应 `boundary.outbound.update_check`（`enabled`、`kill_switch`、`last_checked_utc`、
`last_outcome`、`latest_version`），其中不含主机名，也不含地址。

**总开关。** 环境变量 `MR_DISABLE_UPDATE_CHECK=1` 使检查完全不发生：不解析主机名，不建立连接；§8.6 的下载同样不发生。
任何非空且不为 `0` / `false` 的值同样生效，与 `MR_DISABLE_SHARED_FETCH` 一致。
`scripts/verify.ps1`、`scripts/test.ps1`、`scripts/package.ps1` 均设置该变量，因此验证、测试、打包期间不会联网。

**静态检查约束。** `NET-006` 的第三个例外是本节的 `src/Collector/Update/UpdateCheckClient.cs`，
同样按仓库相对路径精确匹配，不按文件名或目录名匹配。`NET-007` 为此增加 `github-content-hosts` 变体：
`githubusercontent` 与 GitCode API、附件主机的精确放行范围见 §8.2；新增 GitCode 主机并未新增运行时 HTTP 出口。
`jsdelivr` 仍只限于共享校准一侧，更新检查客户端中出现它同样报错。§8.6 的下载同样只经由该文件发出。

用户文本的回归测试 `tests/Desktop.Tests/shell/RunDetailPanelTests.cpp` 另有五处精确登记的 `NET-006` 行标记，用于创建资源请求拦截替身。该替身只计数并返回本地失败，绝不调用真实传输层；富文本对照证明拦截有效，正式正文控件必须保持零资源请求。这些标记不放行任何生产联网入口。

### 8.5 安装程序下载 Npcap：仅在安装过程中、仅在缺少 Npcap 时

**为何由安装程序下载。** 本软件依赖 Npcap 读取网卡流量，而 Npcap 免费版的许可证不允许随本软件分发
（`THIRD_PARTY_NOTICES.md`）。为免去用户自行查找下载页的步骤，安装程序在本机没有 Npcap 时代为下载其官方安装程序。
这是发布产物中唯一不经由采集服务的联网行为，也是发布产物中 `NET-009` 唯一允许的例外（§2.1；另一处登记的例外
是 CI 下载 cppcheck 与 Qt Creator 工具包，不进入发布产物）。

**何时发生。** 只在运行安装程序的过程中。安装程序检查本机是否已有 Npcap（`%SystemRoot%\System32\Npcap\wpcap.dll`，
或注册表 `HKLM\SOFTWARE\Npcap` / `HKLM\SOFTWARE\WOW6432Node\Npcap`）；已有时不显示相关页面，也不发出任何请求。
没有时，向导先用一页说明原因，在「准备安装」页点击下一步后才开始下载。

**下载什么。** 只有一个文件：`https://npcap.com/dist/npcap-<版本>.exe`，版本号固定写在安装脚本
`installer/MentorRecorder.iss` 中。下载完成后由 Inno Setup 核对其 SHA-256 与脚本中登记的值一致，不一致即作废。
下载的是未经修改的官方安装程序，存放在安装程序自己的临时目录中，安装程序退出时随该目录一并删除。

**不静默安装。** 下载完成后启动该安装程序并显示其向导，由用户在 Npcap 自己的向导中选择选项、接受其许可条款并完成安装
（Npcap 免费版不提供静默安装）。下载失败时说明原因，本软件的安装照常继续；Npcap 仍未安装时，安装程序提示可随时到
`https://npcap.com` 自行安装，在此之前软件无法抓包。

**请求内容。** 请求由 Inno Setup 的下载组件发出，只是对上述固定地址的一次下载，不携带任何记录、设置或本机标识。
与任何网络连接一样，对端可以看到请求的来源 IP 地址与发生时间。

**运行中的软件不下载。** 安装完成后，采集服务与桌面端都不会下载或安装 Npcap：缺少 Npcap 时采集服务返回
`ERR_NPCAP_MISSING` 并给出安装指引（§6），桌面端可按用户的点击由系统浏览器打开 Npcap 官方站点。

### 8.6 下载新版本的安装程序：仅在用户点击后

**用途与范围。** §8.4 的检查只提示有新版本。此前，用户需要在浏览器中打开发布页、找到安装程序，下载后自行运行。
2026-10-04 确定在软件内提供下载入口，新增了由用户点击触发的安装程序下载请求，替代此前「本软件不下载安装包」的规定。
具体条件与限制如下：**不点击就不下载，也不安装**；安装始终经过安装程序自己的向导，不静默安装。

**触发条件。** 只有用户的点击会发起下载：总览横幅、设置页"通用"与"关于"中的「下载安装包」，下载失败后的「重试」，
以及维护者工具中的「重新下载最新正式版」。每次点击由桌面端发出一条 `StartUpdateDownload`，采集服务立即应答，
请求携带用户确认的 `expected_version`，旧客户端可省略。采集服务重新核对适用版本，版本变化时需用户重新确认。迟到的请求不会启动下载，也不会删除当前仍适用的安装包。
已不适用的下载和镜像切换请求会被撤回：进行中的下载停止，已就绪的安装程序不再提供。状态查询只改变状态，不删除文件，
不再提供的安装程序在下一次下载开始时或下次启动时清除。开始下载时若先撤回了仍在进行的旧下载，
最多等待 2 秒让它收尾，再开始新的下载；仍未收尾时与其他仍在收尾的情况一样，报告当前状态、不开始下载。下载在后台进行。下列情况下采集服务以 `FAILED` 应答，不发出任何请求：采集设置 `update_check_enabled` 关闭，
或设置了总开关 `MR_DISABLE_UPDATE_CHECK`（`DISABLED`）；尚未得知比本软件更新的版本（`NO_UPDATE`）。
「重新下载最新正式版」（`reinstall: true`）不要求该版本比本软件新，只要求已经得知。同一时刻只进行一次下载，
下载进行中再次请求只报告这一次的进度。上一次下载（包括已取消、仍在收尾的那一次）完全结束之前不开始新的下载，
两次开始之间至少相隔 5 秒；在此期间再次请求，采集服务原样报告当前状态，不发出任何请求，桌面端以一句提示
「没有开始下载，请稍候几秒再试。」说明，不当作下载失败。已就绪的安装程序在 5 秒内刚核对过时，再次请求直接报告就绪。要下载的版本就是 §8.4 读到的 `latest_version`，即发布页上最新的正式版，
只能是三段纯数字的版本号；先行版（测试包）不会被下载。

**每个来源先读校验值，再下载整包。** 每次新的下载均从 GitHub 开始，按固定仓库路径与目标版本构造两个只读 `GET`：

1. `https://github.com/Harendotes-Tang/MentorRouletteRecorder/releases/download/v<版本>/MentorRecorder-<版本>-setup.exe.sha256`；
   校验值由 `scripts/package.ps1` 生成，只接受开头恰好 64 个十六进制字符、其后为结尾或空白的内容。
2. `https://github.com/Harendotes-Tang/MentorRouletteRecorder/releases/download/v<版本>/MentorRecorder-<版本>-setup.exe`，边接收边写入磁盘。

该来源的校验值读不到时不请求其安装程序。GitHub 读取失败、限流、超时、截断、流中断或远端内容校验失败时，
可在同一次下载中回退 GitCode；先删除失败来源的 `.part`，再读取镜像同版本校验值并从零下载完整安装程序，绝不拼接两源字节。
GitCode 起始地址为固定的 `/api/v5/repos/Harendotes-Tang/MentorRouletteRecorder/releases/v<版本>/attach_files/<文件名>/download`，
文件名只能是上述同版本安装程序或 `.sha256`。已从 GitHub 取得的 SHA-256 保持为预期值；镜像公布不同 SHA-256 时拒绝安装，
不向镜像请求安装程序，向用户报告的是 GitHub 一侧的失败原因，本机日志另以 `error_type = MIRROR_CHECKSUM_DIFFERS` 记下两处校验值不一致。
用户取消、禁用、总体超时、本机文件读写失败或最终保留文件被改写时，不改用镜像重试。

已知安装包大小时，GitHub 连续 15 秒平均低于 256 KiB/s 会触发一次后台镜像探测。探测共用 5 秒预算，
读取同版本的校验值和最多 256 KiB 的安装包内容。校验值一致且估计从头下载仍可更早完成时，软件会询问是否切换。
探测和等待选择期间 GitHub 继续下载。用户选中 GitCode 后，镜像连接可用且预计仍更快时才丢弃 GitHub 的部分文件。
回答过询问的下载结束时（`READY` 或 `FAILED`），下载状态带 `mirror_outcome`，取值与本机日志 `mirror_offer` 相同
（`switched`、`declined`、`not_switched_faster_primary`、`not_switched_mirror_unavailable`、`not_switched_primary_ended`）；
没有回答过询问时不带该字段。选择了切换而最终没有切换时（GitHub 已比镜像快、镜像暂时无法使用，或切换生效前 GitHub
的下载已经结束），桌面端在下载状态下方以一句话说明；切换成功、选择继续用 GitHub 或没有询问时不显示。该字段只描述本次下载，
不含地址，也不发往任何地方。

每个附件请求显式跟随重定向、最多 3 跳。每一跳都必须是默认端口、不带用户信息及片段的 HTTPS 地址；按来源限定：

- GitHub：本项目该版本的 `/Harendotes-Tang/MentorRouletteRecorder/releases/download/v<版本>/`，路径不含转义字符；
  或 `release-assets.githubusercontent.com`、`objects.githubusercontent.com` 两个发布资产主机。
- GitCode：固定项目同版本同文件的 API 下载入口、`gitcode.com` 下载路径，或
  `file-cdn.gitcode.com/11065764/releases/<发布目录>/<同一文件名>`。项目 ID 固定为 `11065764`；不允许其他项目或其他附件。

其他地址在发送请求前拒绝。GitHub 下载主机名单比 §8.4 元数据检查更窄；GitCode 不使用泛子域白名单。
所有请求均不存储 Cookie、不发送 Windows 凭据、不做自动解压。合法 CDN 重定向可携带平台签发的签名查询串，日志与应答不记录地址。

**限制。**

- 校验值：边读取边统计字节，超过 1 KiB 立即断开；连接、重定向与读取合计 15 秒，与 §8.4 的检查相同。
- 安装程序：声明的长度超过 300 MiB 时不读取，接收的字节超过 300 MiB 时立即放弃（`TOO_LARGE`）；
  30 秒没有收到任何数据（包括等待该请求的应答）即放弃（`TIMEOUT`）；整个下载（含校验值与镜像重试）共用最长 30 分钟预算，切换来源不重置预算。
  连接在声明的长度之前结束时，文件不完整，按失败处理。
- 任何失败都以一句中文说明告知用户发生了什么、可以怎么做（重试，或「在浏览器中下载」），不显示内部名称或地址。

**发送的内容。** 两个来源的起始附件地址均不带查询串（合法 CDN 重定向可带平台签名查询串），也没有请求正文、Cookie、安装 id、账号或客户端令牌；
除固定的 `User-Agent: MentorRecorder`（不带版本号）外不附加任何请求头。地址中只有固定的仓库路径与公开的版本号，
不含任何能认出用户或本机的信息。与任何网络连接一样，本次实际访问的 GitHub、GitCode 及其 CDN 可以看到请求的来源 IP 地址与发生时间，
并可由地址得知被下载的是哪一个版本。附带流量（DNS 解析、代理自动发现、证书吊销检查）与 §8.4 相同。

**写入的内容。** 只写入数据目录（数据库所在的文件夹，默认 `%LOCALAPPDATA%\MentorRecorder\`，或 `MR_DATA_DIR` 指向的目录）
下的 `updates\`：

- 下载中写入 `updates\MentorRecorder-<版本>-setup.exe.part`。该文件以独占方式新建：同名的旧条目先作为目录项删除，
  放在那里的链接因此不会被沿用；以管理员身份运行时新建、改名、读取与删除都打开条目本身，链接与硬链接一律拒绝（§4.4）。
  写入的同时计算 SHA-256；写完后刷新到磁盘，与公布的校验值比较，一致才改名为 `updates\MentorRecorder-<版本>-setup.exe`。
  改名之后再以不允许他人写入的方式打开这个文件，重新计算一次 SHA-256，仍与公布的值一致才报告就绪（`READY`）；
  不一致（`CHECKSUM_MISMATCH`）或无法这样读取（`DISK_FAILED`）时删除该文件。
  任何一步不一致、任何失败与用户点击「取消」都删除 `.part`，不保留任何不完整或未经核对的文件。
- 文件名只由版本号拼成，不取自服务器返回的任何内容。`updates` 不存在时创建；它是文件或链接（联接点、符号链接等重解析点）时
  拒绝写入（`DISK_FAILED`），不经由它写入或删除任何内容。任何请求都在确认该文件夹可用之后才发出。
  采集服务在其中工作期间（一次下载的全程，以及每一次清理、删除与计算校验值）以不允许删除的方式打开该文件夹本身，
  不经由链接；在此期间它与它的上级文件夹都不能被改名、删除或替换为链接。
- 清理只按本软件自己的文件名进行，只处理直接位于 `updates\` 中的普通文件，不跟随链接，不触及其他任何内容：
  每次开始下载时删除其中本软件留下的 `.part` 与各版本的安装程序；采集服务每次启动时删除 `.part`，以及除仍比本软件新的
  最新版本之外的全部安装程序（更新检查关闭时全部删除），因此安装完成后的下一次启动会删去已用过的安装程序。
  正被占用而删不掉的文件留待下次。关闭「检查新版本并提示」时，已就绪的安装程序立即删除（见下文"关闭方式"）；
  已就绪之后再次点击却被拒绝（更新检查已关闭，或已没有更新的版本）时，该安装程序同样删除。
- 采集服务停止时取消进行中的下载，最多等待 5 秒，使它删去 `.part` 之后再退出。

**两次核对。**

- 采集服务：如上所述，写入的内容与改名后保留的文件都要与公布的 SHA-256 一致，才以 `READY` 报告文件路径与校验值。
  再次请求一个已就绪的版本时，采集服务重新计算一次（`VERIFYING`），文件仍一致才再次报告 `READY`，否则重新下载；
  上一次核对不到 5 秒时直接报告 `READY`。
- 桌面端：用户点击「立即安装」时，桌面端在启动任何程序之前先按报告的路径核对：它是绝对路径，所在文件夹恰为数据目录下的
  `updates`，文件名恰为所报告版本的 `MentorRecorder-<版本>-setup.exe`；它是普通文件，文件本身与所在文件夹都不是链接
  （符号链接、联接点、快捷方式或其他重解析点）。随后桌面端以读取方式打开该文件，只允许其他程序读取它，路径末端若是链接
  则打开链接本身而不跟随；有程序正以写入方式打开它时无法这样打开，这次安装随即放弃。从打开起，直到安装程序已经启动、
  本软件退出，或这次安装被放弃，桌面端始终持有这个文件：期间任何程序都不能写入、改名或删除它，也不能改名它的上级文件夹，
  因此被启动的正是核对过校验值的那个文件。普通文件与位置两项核对在打开的文件上再做一次：它必须是磁盘上的普通文件，
  系统为它解析出的完整路径（沿途的链接全部展开）必须与报告的路径一致（只忽略字母大小写）。SHA-256 通过同一次打开读取、
  当场计算，必须等于采集服务报告的值。任何一项不符都不启动，桌面端随即释放该文件，以一句说明告知用户，
  同时提供「在浏览器中下载」。数据目录经由链接（联接点、符号链接）、SUBST 映射的盘符或映射的网络驱动器到达时，
  解析出的路径与报告的路径不同，「立即安装」因此不启动安装程序，并说明无法确认它位于本软件的数据目录中；浏览器下载仍然可用。

**由谁启动、何时启动。** 采集服务从不执行它下载的文件。只有用户点击「立即安装」、上述核对全部通过，并且此时没有正在进行的导随
（已匹配或已进入副本；尚未读到当前导随状态时同样不安装）时，桌面端才经系统外壳打开该文件，与在资源管理器中双击它相同。
是否在导随中，在计算校验值之后、启动之前再确认一次。启动时文件仍由桌面端持有，持有只禁止写入、改名与删除，不妨碍读取与启动。
安装程序要求管理员权限，Windows 因此弹出管理员批准提示。启动成功后，桌面端经正常的退出路径关闭（先请求采集服务正常停止，
见 §4.2"退出路径"），退出时才释放该文件，由安装程序的向导完成更新：替换本软件文件的是用户启动的安装程序，
而不是运行中的本软件。启动没有成功时（例如用户在批准提示中选择了「否」），桌面端立即释放该文件，本软件继续运行并说明原因。

**校验值能防什么、不能防什么。** 校验值与安装程序发布在同一个发布页上。读到 GitHub 的校验值时，它是唯一的预期值，
镜像只能提供与之一致的安装程序；GitHub 的校验值读不到时（无法连接、限流、超时、内容不合格或超出大小上限等，见上文），
GitCode 镜像发行版公布的校验值就成为核对安装程序的唯一依据。校验值能发现传输中或磁盘上的损坏、不完整的下载，
以及文件被混淆或替换为另一个文件；它**不能**防范能够向本项目 GitHub 发布页上传附件的一方，也不能在 GitHub 的校验值
读不到时防范能够向 GitCode 镜像发行版（项目 `11065764`，由 CI 以 `GITCODE_MIRROR_TOKEN` 写入）上传附件的一方，
这一方可以同时替换安装程序与校验值。安装程序没有代码签名。这是已知的限制：软件内下载的可信程度与用户在浏览器中
从 GitHub 发布页或其 GitCode 镜像下载相同，并不更高。
此外，系统外壳按用户自己的设置决定由哪个程序处理 `.exe` 文件，以同一用户身份运行的其他程序可能事先改动这一设置；
与未签名的安装程序和同源的校验值一样，这超出了本软件能够核对的范围。

**关闭方式。** 关闭设置页"通用"中的「检查新版本并提示」，或设置环境变量 `MR_DISABLE_UPDATE_CHECK=1`
（任何非空且不为 `0` / `false` 的值同样生效）后，检查与下载都不再发生：`StartUpdateDownload` 以 `DISABLED` 应答，
不解析主机名，不建立连接。关闭「检查新版本并提示」的那一刻，正在进行的下载随即停止，已写入的部分删除，已就绪的安装程序
也随之删除，下载状态改为失败，并以一句说明告知用户下载已停止、安装程序不再提供；此前运行中留下的安装程序在采集服务下次启动时删除。
用户仍可在浏览器中自行从发布页下载安装程序；界面仍显示此前查到的新版本时，可点「在浏览器中下载」。
`scripts/verify.ps1`、`scripts/test.ps1`、`scripts/package.ps1` 均设置该变量，下载相关的测试使用不联网的替身传输层。

**本机记录。** 采集服务的诊断日志（组件 `update`）对每次下载只写两行：开始时记版本号，结束时记结果、字节数与耗时，不含地址。
下载状态经命名管道以 `UpdateStatus.download` 报告（`state`、`version`、`received_bytes`、`total_bytes`，
询问是否改用镜像期间另有 `mirror_offer_id`，回答过询问的下载结束时另有 `mirror_outcome`，就绪时另有 `file_path` 与 `sha256`，
失败时另有 `failure`、`message` 与 `message_ref`），消息为 `StartUpdateDownload`、`CancelUpdateDownload` 与回答镜像询问的
`ResolveUpdateMirrorOffer`（`contracts/ipc-v1.schema.json`）。脱敏诊断报告不包含下载的任何内容。

**运行时更新网络代码仍只在一个文件中。** 所有来源的检查与附件请求都经由 §8.4 的 `src/Collector/Update/UpdateCheckClient.cs` 发出，
该文件仍是更新一侧唯一 HTTP 出口（`NET-006`）；GitCode 主机的 `NET-007` 精确例外见 §8.2，没有放行整个目录；
下载的状态、写盘与核对都在 `src/Collector/Update/` 的其他文件中，只经由该文件联网。桌面端继续禁止 `QNetworkAccessManager`（`NET-006`）
与自行下载（`NET-009`）：它只发出 `StartUpdateDownload` / `CancelUpdateDownload` / `ResolveUpdateMirrorOffer`，下载进行中约每秒重读一次 `GetStatus` 以显示进度，
并在安装前持有并读取本机文件计算校验值。

### 8.7 副本社区内容

共享库的联网开关默认为关闭，行为独立于共享校准。开关打开后，在玩家切换到「共享库」、点击刷新或维护者核验工作流成功后，Collector 才向固定的 GitHub Raw 或 GitCode API 路径读取索引和固定提交的快照：先请求 GitHub，GitHub 读取失败、没有该文件或 3 秒内没有读完时再请求 GitCode 镜像，采用先读到内容的一方并取消另一个请求；距上次检查不到 30 秒、或上次成功后不到 2 分钟时直接使用本机缓存，不发出请求。这类请求无授权令牌，不发送本地内容、副本、过滤条件或角色数据。公共缓存保存在本机数据库。本节的全部请求（含下文的点赞、投稿进度查询与 GitHub 登录）与共享校准（§8.2）使用同一套连接设置：不跟随重定向、不存储 Cookie、不发送 Windows 凭据，并且只发往本节所列固定主机的 HTTPS 地址。

**点赞数。** 同一次刷新另读取 `main` 上的 `community/v1/likes.json`（发布工作流写入的每条公开条目的 👍 数，以及收集它们的 Issue 评论编号），主机、路径规则与超时和上述快照相同；文件缺失、格式不对或读取失败都不影响共享库本身。未配置 GitHub App 时，可从详情打开该条目的公开点赞评论（地址只含 Issue 编号与评论编号）。配置 GitHub App 并由玩家授权后，打开共享库条目详情时读取该账号对当前条目的点赞状态。主动点击点赞或取消时，Collector 使用同一个玩家令牌，先到 `api.github.com` 校验公开 Issue 评论，再通过 GraphQL 读写该评论的 👍。应答只提取当前账号是否已点赞和公开总数。这些请求发送公开评论编号或节点 ID，不发送本地条目、筛选条件和游戏数据。

**开关管什么。** 「允许共享库联网」管理共享库下载以及应用内点赞查询和写入。下面的「投稿进度」查询与投稿都只在用户点击时发生，不受该开关限制。
环境变量 `MR_DISABLE_DUTY_COMMUNITY=1` 阻止本节的全部请求（共享库下载、应用内点赞、投稿进度查询、GitHub 登录与投稿）。
与其他三个总开关相同，任何非空且不为 `0` / `false`（不区分大小写，忽略首尾空白）的值同样生效；
`scripts/verify.ps1`、`scripts/test.ps1` 与 `scripts/package.ps1` 的探测运行均设置该变量。

**投稿进度查询。** 用户在投稿面板中填写 Issue 编号并点击查询时，Collector 以不带令牌的只读 `GET` 向 api.github.com 查询
公开仓库中该 Issue 的状态，只发送 Issue 编号。

**投稿。** 目前发布的版本只提供浏览器投稿：桌面端把用户确认过的文本复制到剪贴板，并交由系统浏览器打开公开仓库的
新建 Issue 页面（地址只带固定的模板名与标题）；登录 GitHub、粘贴与提交都由用户在自己的浏览器中完成，本软件不发送这些内容。
软件内直接投稿（「原生投稿」）需要 GitHub 应用的 Client ID，Collector 只从启动时的环境变量 `MENTORRECORDER_COMMUNITY_CLIENT_ID`
读取它；目前发布的构建均不设置该变量，因此没有 GitHub 登录，也不保存令牌。在设置了该变量的构建中，用户可以为投稿或点赞启动设备授权。投稿时 Collector 使用 github.com 的设备授权端点和 api.github.com 上的用户与公共 Issue 端点，GitHub 将玩家确认的正文、
条目元数据、许可和 GitHub 作者身份公开。授权令牌以 Windows 当前用户 DPAPI 加密，存为数据库所在文件夹中的
`community-github.bin`，不进入 SQLite、备份、诊断导出或 IPC；点击「退出 GitHub」即删除该文件，手动删除的效果相同。
公开仓库的社区台账 `community/v1/submissions.json` 由发布工作流维护，其中另记有每个 GitHub 账号（以数字编号表示）
每天（UTC 日期）发布内容的次数，以及维护者删除的条目 ID（[duty-community.md](duty-community.md)「投稿」第 5 条）；
这些记录是公开的，只增不减，本软件不读取也不写入它们。

**维护者核验。** 桌面端仅在 `--maintainer-tools` 启动时把 `MENTORRECORDER_COMMUNITY_ACTIONS_TOKEN` 交给它启动的 Collector，凭据仅随子进程环境传递。核验凭据与原生投稿的设备授权独立，仅用于固定公开仓库的 GitHub Actions API。点击更新时发送公开条目 ID、公开修订号和目标状态。跟踪该运行时只发送运行编号。共享库联网开关必须开启才可提交，成功后的快照刷新也遵守该开关。凭据不进入设置、文件、数据库、IPC 或诊断输出。全局停用变量也阻止这些请求。

**本机留存。** 共享库缓存、本机条目与已安装的公开条目保存在数据库中；为识别桌面端对同一请求的重试，
数据库表 `community_receipts` 另保存最近 500 次请求的应答，更早的随即删除。

**诊断报告。** 脱敏诊断报告的 `boundary.outbound.duty_community` 只给出开关是否打开、`MR_DISABLE_DUTY_COMMUNITY` 是否生效，
以及本进程最近发出的一次副本社区请求（共享库下载、应用内点赞、投稿进度查询、GitHub 登录或投稿）的时间与结果，不含主机、Issue 编号或条目文字（[capture-diagnostics.md](capture-diagnostics.md) §9）。

Desktop 使用系统浏览器打开核对过的攻略链接或目录，只限两个固定站点：`https://ff14.org/duty/` 与
`https://ffxiv.consolegameswiki.com/wiki/` 之下的页面，联机动作由用户触发。提醒正文按纯文本渲染，宏预览和复制只使用剪贴板，
不向游戏进程或窗口发送输入。

### 8.8 导随池

游戏更新可能增删指导者任务。为使客户端无需重新安装就能获得经维护者审核的名单，采集服务复用 §8.7 的公开文件下载器。
首次打开「副本统计」中的「导随池」先询问是否允许联网。未作选择或拒绝时只读本地表。允许后首次使用、检测到游戏版本变化、定期复查及手动刷新时按区服检查。
用户可以在同一处撤回授权，正在运行的请求取消，已保存的公开表仍可离线查询。设置 `MR_DISABLE_MENTOR_POOL=1` 后重启可阻止全部导随池下载，非空且非 `0`、`false` 亦生效。此权限与共享校准、提醒与宏、软件更新各自独立。

仅允许 HTTPS GET，文件名只取 `cn.json`、`tc.json` 或 `global.json`。首先访问
`https://raw.githubusercontent.com/Harendotes-Tang/MentorRecorder-Calibrations/main/mentor-pool/v1/<文件名>`，
3 秒未返回或结果不可用时尝试 `https://api.gitcode.com/api/v5/repos/Harendotes-Tang/MentorRecorder-Calibrations/raw/mentor-pool/v1/<文件名>?ref=main`。
镜像可能滞后，主站在请求时限内返回的有效名单优先。每次请求最多 12 秒、256 KiB，不跟随重定向。来源可见 IP 和所查区服。请求不含账号、授权令牌、本机版本、角色、导随记录或查询文字。
游戏原表仅由维护者在开发时下载。客户端校验区服、版本和名单后才替换本地缓存。该表仅供查询，不参与记录判定。

### 8.9 用户主动获取截图识别组件

为减小基础安装包，首次导入截图时如缺少可用组件，界面会提示用途和下载量。只有用户点击下载时，桌面端才启动短时采集服务进程
`MentorRecorder.Collector.exe --ocr-component`，只读请求本项目当前版本的 `MentorRecorder-<版本>-ocr-win-x64.zip`。
用户可在失败后选择 GitCode 镜像。沿用 §8.6 的受限 HTTPS 传输与主机限制，下载上限为 160 MiB。
下载服务能看到用户 IP，收不到截图、文件名、识别内容、账号或记录。环境变量 `MR_DISABLE_UPDATE_CHECK=1` 禁止该下载。
用户也可直接选择本机组件 ZIP，此操作、本机检查以及识别过程均不联网，不依赖更新提醒开关。

组件进程只通过标准流报告进度和结果并接收取消信号，不启动数据库或监听端口。仅本机导入时传入所选组件 ZIP 路径。
在线和离线包都必须与程序内置清单逐文件匹配，包含可执行文件、模型和许可文件。验证完成后才启用。
下次按需检查安装目录遗留的兼容组件或数据目录下的 `ocr-runtime` 缓存。识别进程继续受 §5.3 限制。

## 9. 用户可自行验证的方式

用户可通过以下方式核对上述声明：

1. 用 `netstat -ano` 检查本软件的进程没有任何 LISTENING 端口。桌面端进程在任何时候都不应有出站连接。
   采集服务只在五种情况下短暂建立出站连接：其一是在 §8.2 所列条件下连接这些源的 443 端口，对端地址属于 GitHub、GitCode 与 jsDelivr 的上述固定来源；
   其二是用户开启在线语音之后，播报或点击「测试」时连向用户选定的语音服务（§8.3；Azure 为 `<区域>.tts.speech.microsoft.com` 的 443 端口，
   OpenAI 兼容接口为用户填写的地址）；其三是更新：桌面端处于连接状态时，在启动时及持续运行期间定期检查（§8.4），
   以及用户点击「下载安装包」之后对安装程序及其校验值的下载（§8.6），每次先连向 `github.com` 的 443 端口，
   并跟随合法重定向：GitHub 检查为 `*.githubusercontent.com`，下载只能是两个指定发布资产主机；失败时，
   以及下载安装程序期间 GitHub 明显过慢而探测镜像速度时，可连向
   `api.gitcode.com` 及固定项目下载重定向的 `gitcode.com`、`file-cdn.gitcode.com`（§8.4、§8.6）；改从镜像下载须经用户在询问中同意。下载持续到安装程序接收完毕，
   或失败、被取消、「检查新版本并提示」被关闭为止；点击下载截图识别组件时也会访问用户选定的发布源（§8.9）。其四是副本社区（§8.7）：打开「允许共享库联网」后打开「共享库」或刷新时，
   连向 `raw.githubusercontent.com` 或 `api.gitcode.com` 的 443 端口（公开条目与点赞数文件 `likes.json` 走同样的来源），以及用户点击查询「投稿进度」时连向 `api.github.com` 的 443 端口
   （配置了 GitHub 应用的构建中，登录、投稿与点赞另连向 `github.com` 与 `api.github.com`；目前发布的版本没有这种构建；
   以 `--maintainer-tools` 启动并提供核验凭据的维护者点击核验更新或跟踪其运行时，也连向 `api.github.com` 的 443 端口）。
   其五是允许导随池联网后访问 §8.8 的两个固定来源。关闭导随池联网后，
   在设置中关闭「游戏更新后获取其他玩家的共享校准」「检查新版本并提示」与「允许共享库联网」、将播报的语音引擎保持为本机语音，
   且不点击下载截图识别组件或查询投稿进度，或设置 `MR_DISABLE_SHARED_FETCH=1`、`MR_DISABLE_ONLINE_SPEECH=1`、`MR_DISABLE_UPDATE_CHECK=1`、
   `MR_DISABLE_DUTY_COMMUNITY=1` 与 `MR_DISABLE_MENTOR_POOL=1` 并重启软件之后，两个进程都不应出现任何出站连接。
   导入截图时另有第三个进程 `ocr\local-ai-ocr.exe`（桌面端的子进程，§5.3），它在任何时候都不应有监听端口或出站连接。
   「分享给其他玩家」「查看更新说明」、副本社区的攻略链接与投稿页、「意见反馈」打开的网页（本项目 GitHub 的新建 Issue 选择页），
   以及「在浏览器中下载」（或「下载新版本」）交给浏览器的下载都属于系统浏览器进程，不计入其中；「意见反馈」的另一个按钮
   只把一封仅含主题、不带附件的邮件草稿交给系统的邮件程序，同样不属于本软件的进程；安装时下载 Npcap 的是安装程序（§8.5），「立即安装」启动的也是安装程序，同样不属于本软件的进程。
2. 用 Process Explorer 检查本软件没有打开游戏进程的句柄：选中 `MentorRecorder.Collector.exe`，打开下方的句柄视图
   （View → Lower Pane View → Handles），类型为 Process 的条目中不应出现 `ffxiv_dx11.exe` 或 `ffxiv.exe`；
   对 `MentorRecorder.Desktop.exe` 做同样的检查。采集服务的句柄中可能有一条指向 `MentorRecorder.Desktop.exe`，
   那是父进程看门狗（§2.1），不是游戏。游戏客户端由启动器以管理员身份拉起时，这一检查同样适用：
   读取进程编号、启动时间与路径用的是内核进程表（§2 第 3b 条），不需要也不会打开游戏进程。
3. 检查安装目录中**没有** `deucalion-*.dll`。安装目录中唯一由本软件在运行时写入的内容是
   `note-images\`（或 `MR_NOTE_IMAGE_DIR` 指向的目录）：用户在备注里附上的图片，按记录编号分文件夹，
   由桌面端复制自用户自己选择的文件；不经过采集服务，不进入数据库、日志、诊断报告、导出与备份，
   可整体删除（对应记录的图片随之消失，记录本身不受影响）。
4. 检查 `%LOCALAPPDATA%\MentorRecorder\`（或 `MR_DATA_DIR` 指向的目录）中**没有**
   `.pcap` / `.pcapng` 文件。开发构建（未经 `scripts/package.ps1` 打包的构建，标题栏版本号后带 `dev`）
   改用 `%LOCALAPPDATA%\MentorRecorder-dev\`，内容相同（[build-and-package.md](build-and-package.md) §3.7）。
   以管理员身份运行时只能是本账户配置文件目录下的这两个文件夹之一，`MR_DATA_DIR` 指向别处时拒绝启动，目录中的文件操作也不经过
   链接（§4.4）。该目录下只会出现下列内容，每一项均可删除：

   | 名称 | 出现时机 | 内容 | 删除后的影响 |
   |---|---|---|---|
   | `mentor_recorder.db`（含 `-wal` / `-shm`） | 首次运行 | 用户的记录本身 | 记录全部丢失 |
   | `logs\` | 首次运行 | 结构化诊断日志，无报文正文；2 MiB × 5，按设置的保留天数清理（1–90 天，默认 7 天） | 仅损失排查材料 |
   | `backups\` | 每日自动备份（默认开启）、显式 `BackupDatabase`，以及每次升级数据库结构之前 | 数据库的完整副本：每日备份保留 14 份；升级前快照 `pre_schema_<旧版本>_upgrade_<时间>_<编号>.db` 不参加滚动清理，升级失败时本次快照随即删除（[data-model.md](data-model.md) §8） | 损失本地回滚点；删除升级前快照后，旧版程序无法再打开升级前的数据 |
   | `exports\` | 仅在导出候选取证且未指定路径时 | 候选证据 JSON + `.sha256` | 无影响 |
   | `diagnostics\` | 仅在 `ExportDiagnosticsReport` 请求未指定路径时；桌面端的「导出诊断报告」总是指定路径，不写入此处 | `diag_<时间>.json`，白名单字段（内容见下文「诊断报告」） | 无影响 |
   | `traces\` | 仅在维护者工具中开始过"验证"、进行过新区服采证或「角色识别采证」之后 | opcode 级取证会话；保留最近 10 个 / 7 天。角色识别采证的会话另含以本机密钥计算的身份摘要（§5） | 无影响 |
   | `oodle-temp.json` | 仅在产生过游戏程序临时副本时 | 待回收的副本路径清单（§4.2） | 相应副本需由用户自行删除 |
   | `game-install.json` | 仅在本软件运行期间检测到过游戏进程之后 | 上次看到的游戏程序路径，只用于在游戏未运行时读取同目录的 `ffxivgame.ver` 以得知客户端版本，并计算该主程序文件的 SHA-256 与大小以判断其所属区服（与游戏运行时的判断相同，§4）；只记录本地盘符上的路径，位于网络共享、映射的网络驱动器或设备路径上的游戏不记录，也不会据此读取（否则读取版本号本身就是一次未列明的出站连接）；该路径不进入 IPC 应答、日志、诊断报告、导出文件与数据库。用户在设置中手动指定区服时，数据库设置 `capture.region_override_install` 只保存第一个按这次选择处理的客户端（EXE 指纹和路径都不能明确表明区服的客户端）路径的 SHA-256 指纹（路径转为大写后计算，无法还原为路径）；这项指纹仍会写入，但判定区服时不再读取，手动指定的区服对每一个这类客户端都生效 | 在下次启动游戏之前客户端版本重新变为未知，档案匹配与共享校准获取相应推迟 |
   | `character-identity.key` | 仅在开启角色识别（默认开启）的国服或国际服抓包会话开始之后；位于数据库所在的文件夹 | 角色识别的密钥：32 个随机字节，以 DPAPI 按当前用户加密（§5）。不进入数据库、日志、诊断报告、导出与备份 | 下次抓包会话生成新密钥，已记下的角色随之删除，之后按初次见到的角色重新处理；记录原有的档案归属不变 |
   | `identity-probe.key` | 仅在命令行取证用过 `--identity-probe`，或玩家在「捕获诊断 › 工具 › 角色识别采证」中开始过一轮之后；位于数据库所在的文件夹（未指定 `--db` 时为数据目录） | 身份探针的密钥：32 个随机字节，以 DPAPI 按当前用户加密，与 `character-identity.key` 相互独立（§5）。不进入取证文件、日志、诊断报告、导出与备份 | 下次探针生成新密钥；此前取证文件中的摘要无法再与之后的取证比对 |
   | `serve.pid` | 采集服务**开始服务之后**（位于 `logs\` 或 `--log-dir` 指定的目录下）；迁移与崩溃恢复期间尚无该文件，停止时在释放服务占用之后才删除，且只在文件仍记着本进程时删除 | 占用通信管道的进程号；干净退出时自动删除。用 `--pipe` 指定其他管道名时，文件名为 `serve.<管道名>.pid`（管道名中字母、数字与 `.` `_` `-` 以外的字符替换为 `_`）；开发构建的桌面端总以 `--pipe` 启动采集服务，因此开发构建写的是这种文件名 | 无影响 |
   | `ocr-runtime\` | 用户下载或离线导入截图识别组件后 | 已校验的程序、模型与许可证 | 下次使用时可重新获取 |
   | `icons\` | 仅在用户自行放入时 | 用户自备的图标 | 回退到内置图标 |
   | `calibration-rehearsal.json` | 仅在维护者自行放入时；本软件只读取、从不创建 | 维护者演练本机校准用的开关：只含区服与一个客户端版本（[protocol-profile-format.md](protocol-profile-format.md) §11.8） | 演练结束，该版本恢复使用随包档案 |
   | `desktop.ini` | 首次运行桌面端时；始终位于 `%LOCALAPPDATA%\MentorRecorder\`（开发构建为 `MentorRecorder-dev\`），不随 `MR_DATA_DIR` 移动 | 桌面端的界面、播报与数据设置，以及首次启动是否已完成、上次自动备份的日期与被忽略的新版本号；心得分享图上可选显示的「游戏 ID」（`share/game_identity`，用户自己填写的 `用户名@服务器名`，明文，只用于分享图；这是磁盘上唯一保存的角色名，§5）；新区服采证第二轮暂存的草稿（`candidate_round/finish_draft`：本轮标识与提交的核对答案）与导出记录（`candidate_round/exported`：本轮标识与两个导出文件的路径，§5.1.1）；早先版本写下的说明确认记录可能仍留在其中，不再使用 | 设置恢复默认，首次启动的基数引导再出现一次 |
   | `recovery\` | 有需要用户确认结局或填写心得的记录之后，以及用户在任一记录（含导入的记录）的心得编辑器中输入了尚未保存的文字之后（由桌面端写入）；与 `desktop.ini` 一样始终位于 `%LOCALAPPDATA%\MentorRecorder\`（开发构建为 `MentorRecorder-dev\`），不随 `MR_DATA_DIR` 移动 | 每个数据库一份 `<sha256>.json`（文件名为该数据库完整路径的 SHA-256），以及保存期间存在的锁文件 `<sha256>.json.lock`：浮窗「待处理」中尚未处理完的记录（采集服务发来的完整记录内容）、它们是等待确认结局还是填写心得，以及用户已输入、尚未保存的心得草稿（含心情与补选的职业，主窗口内编辑器的草稿同样保存）；处理完的条目随即移出，记录已不存在时带草稿的条目保留到用户点「移除提醒」 | 「待处理」中的提醒与未保存的草稿丢失；数据库中的记录不受影响 |
   | `calibration\` | 仅在本机校准观察过流量之后 | 每个区服与客户端版本一份 `<区服>.<客户端版本>.json`：本机校准积累的观察，只有 opcode、报文长度、字节偏移、id 类数值（轮盘、区域、职业）以及脱敏后的连接标签与时间，不含报文正文（§5.2）；另有用户在核对时间线时判为「错」的条目与本机流量已否定的匹配报文（被否定的 opcode、报文形状、状态字段取值与对应时间），只在存在时写入，使这些判定在重启后继续有效；以及单次抓包会话中出现超过 2000 次的报文（方向与 opcode），使其在之后的会话中继续不参与配对；「清空校准进度」时删除（文件正被其他程序占用而删不掉时，该操作报告失败、不丢弃已积累的观察，可稍后再试），本机流量否定过匹配报文而当时没有抓包会话时随即重新写出一份只含这些 opcode 的文件（不含观察）；写出本机档案、校准结束后删除 | 本机校准从头积累观察（被本机流量否定的匹配报文 opcode 一并遗忘） |
   | `duty-stage-calibration\` | 仅在比 `2026.11.03.0000.0000` 更新的国服客户端上，一场水滩村或幻龙残骸密约之塔的记录完整进行并由已验证的通关结束之后；位于数据库所在的文件夹 | 每个副本与客户端版本一份 `<区域编号>-<客户端版本的 SHA-256>.json`：区服（固定为 CN）、客户端版本、区域编号，以及副本阶段跟踪所用各类报文的 opcode 对应关系（§5），不含报文正文、段头编号、时间或角色信息。「清空校准进度」时删除该目录下的全部文件；读取或写入失败记入本地日志（组件 `calibration`，事件 `duty_stage_calibration_load_failed` / `_save_failed` / `_forget_failed`，只含事件名、异常类型与经脱敏的异常说明） | 悬浮窗「提醒与宏」在该版本下暂时不能自动跟随阶段，直到下一次完整通关重新学到 |
   | `reference\` | 仅在用户于校准时间线上更正过随机任务名称之后 | `roulette-names.json`：用户更正的随机任务编号与名称，只用于显示 | 回退到随软件提供的名称 |
   | `protocol-profiles\` | 仅在用户确认过一次本机校准之后 | 本机校准写出的协议档案（每区服最新 3 份，每次启动时清理；以管理员身份运行时经 §4.4 的辅助类清理，是链接的区服文件夹这次不清理，并在本机日志记 `startup/local_profiles_prune_refused`，其余区服照常清理；不含任何报文正文，只有 opcode、长度、偏移与证据说明） | 下次游戏时重新校准一次 |
   | `shared-calibrations\` | 仅在获取过共享校准之后（§8.2；默认开启，可关闭） | 按 `<区服>\<客户端版本>\` 分目录：下载的校准码 `<sha前12位>.mrc`，以及 `state.json`，其中含上次获取的时间、每个源的结果码、索引给出的排序信息、读到过的撤回名单（只增不减，每个版本最多 512 个）与隔离提示、拒绝记录（校准码编号与在本机流量中判出矛盾的抓包会话编号）、用户选择「改为本机校准」的时间、已结束看护的共享档案的文档校验值，以及在用共享档案的文档校验值、对应校准码编号与开始记录的时间；不含报文正文、地址或账号。该文件存在却无法打开（例如被其他程序独占）或无法理解（内容损坏、不是 UTF-8、超过 1 MiB、`schema_version` 不是本版本的，例如降级之后）时，按拒绝处理：不获取、不导入、不绑定新的共享校准，已在使用的不因此撤下。只有用户主动确认本地重置（§8.2），或此前允许的获取实际读到索引后，才将能打开却无法理解的文件原样保留为 `state.json.unreadable-<UTC 时间>` 留证。前者重置为仅本机并等待有效索引，后者保留原文件中仍能逐条读出的本机记录（撤回名单、拒绝记录、「改为本机校准」的选择——时间读不出时按当时已选择处理——、已结束看护的档案与在用档案的绑定），再按该索引（含撤回名单）重建。客户端版本只差大小写或分隔符的两个版本共用一个目录，`state.json` 记明所属区服与版本，另一版本读到时按无法打开处理，不读取也不覆盖。只有写回成功后才在本机日志记 `shared_state_rebuilt`；空文件或只含空白的文件按不存在处理 | 下次需要时重新获取；拒绝记录、撤回名单与「改为本机校准」的选择一并清空，此后以下次读到的索引为准 |
   | `shared-calibrations\public-evidence\receipts.json` | 仅在有抓包会话健康且完整地结束（停止监听或游戏退出）之后，且该会话期间有共享校准候选正在核实，或有本机校准档案或共享档案在用（§8.2） | 「共享校准证据」所预览摘要的本机留存，`calibration-evidence-v1` 格式，最多 32 份、每份最多 8 个会话：每份对应一个区服、客户端版本、模板与校准码，含随机生成的摘要编号与会话别名、会话健康计数，以及换区、区域、职业与匹配四项各自的核实结论；不含抓包会话编号、连接标签、报文或时间线。重启之后预览的仍是同一份摘要，因此重复提交可被公开仓库识别 | 此前会话的摘要随之丢失，此后的预览只包含删除之后结束的会话 |
   | `protocol-profiles-shared\` | 仅在一份共享校准通过本机核实之后 | 由共享校准码重建的协议档案（id `<区服>.<版本>.shared`；不含报文正文，证据说明写明来源校准码与本机核实次数）；新的共享档案替换旧档案时，旧档案暂存为同名的 `.json.displaced`，新档案被采用后删除，新档案被放弃时放回原处，启动时的保留清理也删除其档案已不存在的此类副本 | 下次游戏时重新获取并核实 |
   | `oodle-discovered-<SHA-256>.marker` | 仅在用了不是为该游戏主程序记录的 Oodle 签名（模式来源档案，或新区服采证与 `--capture-trace` 中本机查找到的调用点）之后；位于数据库所在的文件夹 | 该游戏主程序的 SHA-256、写入时间、采集服务版本与连续遗留轮数，不含路径、用户或报文数据；采集源正常停止或这一轮已解出区域连接的报文流时删除，未正常结束时保留，同一版本连续两次遗留后 24 小时内对同一文件不再使用这类签名（§5） | 下一轮对该文件照常使用模式来源档案或重新查找调用点 |
   | `tts-cache\` | 仅在使用过在线语音之后（§8.3；默认关闭） | 在线语音取回的音频 `<sha256>.wav`，每个文件对应一条播报的声音，可能含副本名与进度数字；上限 20 MB，按最近使用淘汰 | 下次播报同一文字时重新请求一次 |
   | `speech-key.bin`、`speech-key.bin.0.pending`、`speech-key.bin.1.pending` | 用户填写在线语音密钥时先写暂存文件，设置提交后通常改名为主文件 | 用 Windows DPAPI（当前用户）加密的密钥及其发送目标。进程重启后仍可读取匹配已提交设置的暂存密钥，已停用密钥的密文可能因文件被占用而暂留 | 删除当前设置选中的密钥文件后，在线语音变为"未配置"，需重新填写密钥 |
   | `community-github.bin` | 仅在配置了 GitHub 应用的构建中、用户为投稿或点赞登录 GitHub 之后（§8.7；目前发布的版本没有这种构建）；位于数据库所在的文件夹 | 用 Windows DPAPI（当前用户）加密的 GitHub 授权令牌；不进入数据库、IPC、日志、诊断报告与备份；点击「退出 GitHub」时删除 | 相当于退出 GitHub，下次投稿或点赞时需重新登录 |
   | `updates\` | 仅在用户点击过「下载安装包」之后（§8.6） | 下载中的 `MentorRecorder-<版本>-setup.exe.part` 与核对通过的 `MentorRecorder-<版本>-setup.exe`；每次开始下载时删除本软件此前留下的 `.part` 与安装程序，采集服务每次启动时删除 `.part` 与已不再提供的版本的安装程序 | 已下载的安装程序随之删除，需要时重新下载 |

   **诊断报告。** 桌面端的「导出诊断报告」先请用户选择保存位置，默认是「文档」文件夹中的
   `mentor_diagnostics_<日期>_<时间>.json`，报告写入所选位置，不写入上表的 `diagnostics\`。报告只含白名单字段
   （[capture-diagnostics.md](capture-diagnostics.md) §9）；其中唯一的自由文本是 `capture.last_error_detail`，即最近一次错误的说明，
   写出前按 §5 的日志规则脱敏。导出时采集服务查询本机 Windows「应用程序」事件日志最近 7 天中
   桌面端 `MentorRecorder.Desktop.exe` 的无响应事件（Application Hang 1002 与 Windows Error Reporting 1001），只把最近一次的
   事件编号、时间、桌面端版本号、映像时间戳与无响应签名写入报告的 `desktop_hang`，不含路径、报告编号或其他程序的信息；
   只在导出报告时查询。桌面端发起的导出还写入 `desktop`：导出时主窗口的图形接口、显卡厂商、界面动画是否开启，以及统计浮窗
   是否打开、形态与是否锁定，只取约定的枚举与开关，不含显卡名称或其他自由文本。

   **信任边界的变化。** 该目录对用户可写，而其中的 VERIFIED 档案会驱动记录。因此，
   随包目录中存在同版本、可用的档案时，本机校准档案自动让位，唯一的例外是随包档案只能按排本推断匹配、
   而本机档案认得出服务器的匹配报文（[protocol-profile-format.md](protocol-profile-format.md) §11.2 的目录合并规则）；
   界面常驻"本机校准"标签；诊断报告与 `capture_sessions`
   记录其 id（`profile_origin = LOCAL_CALIBRATION`），事后可以找出由它产生的每一条记录。

   共享档案同样会驱动记录，因此门槛更高。下载的校准码先在本机流量中按结构核实，通过后才写出档案（门槛见 §8.2）；
   同一版本另有可用档案时，先看谁认得出服务器的匹配报文，再按随包、本机、共享的顺序选取。
   共享档案有独立的目录，界面标签为「共享校准」，记录中为 `profile_origin = SHARED_CALIBRATION`。
   `shared-calibrations\` 中的校准码本身不是档案，档案目录不读取它。

   **注册表。** 除上述目录与安装目录中的 `note-images\` 外，运行中的本软件只写一处注册表值：
   `HKEY_CURRENT_USER\Software\Microsoft\Windows\CurrentVersion\Run` 下的 `MentorRecorder`，
   内容为 `"<安装目录>\MentorRecorder.Desktop.exe" autostart`，用于登录 Windows 后在托盘中启动桌面端。
   它只在用户于「设置 → 通用」打开「开机启动」时写入，关闭时删除；开关打开期间，正式版每次启动在命令行通过校验、
   且确认自己是唯一运行的实例之后读取该值，与自身的命令行不同（例如早先版本写下的形式、或指向另一份副本）时改写为自身。
   开发构建与测试运行从不读取、写入或删除该值。卸载程序只删除指向被卸载目录中 `MentorRecorder.Desktop.exe` 的该值，
   且只在运行卸载程序的账户中删除；手动删除程序目录不会删除它。本软件不安装服务，也不创建计划任务。
   删除该值的影响：登录后不再自动启动；若「开机启动」仍为打开，正式版下次启动时重新写入。
   安装程序另写两处 `HKEY_LOCAL_MACHINE` 下的值：安装结束时在 `HKEY_LOCAL_MACHINE\SOFTWARE\MentorRecorder` 的 `UserLocalAppData`
   记下安装时用户的本地数据目录（即该用户的 `%LOCALAPPDATA%` 路径，因此含 Windows 用户名），供以管理员身份运行的卸载程序
   找到要询问是否删除的数据目录，卸载时随该键一并删除；Inno Setup 另写入自己的卸载登记
   `HKEY_LOCAL_MACHINE\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\{AppId}_is1`，由卸载程序移除。

5. 以 `MentorRecorder.Desktop.exe --maintainer-tools` 启动后，在「捕获诊断」的维护者区域查看 `monitor_type = WinPCap` 与 `injected_hook_enabled = false`
   （普通启动不显示这两项）。
6. 阅读源码。本项目采用 GPLv3，源码必须随发布一并提供。

## 10. 已知风险与免责

- 本软件读取本机网卡上的流量。用户需自行确认在其所处环境中这样做是被允许的。
- 游戏服务条款可能对第三方工具有所限制。本软件不修改游戏、不注入、不自动化，
  但**本项目无法代替用户承诺其账号安全**。用户自行承担使用风险。
- 游戏版本更新会改变协议，自动记录因此可能随时失效。失效时本软件执行 fail-closed
  并提示手工补录，而不是产生错误数据。
