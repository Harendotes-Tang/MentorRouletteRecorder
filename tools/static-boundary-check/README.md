# 静态硬边界检查 / Static Boundary Check

本工具在仓库源码中查找本项目**绝不允许出现**的标识符。本文面向需要新增规则或排查告警的
维护者，说明扫描范围、规则组织方式与自测要求。

扫描范围为 `src/`（含 `src/Desktop/qml/`）、`tests/`、`tools/`、`scripts/`、
`installer/`（随发布分发、以管理员身份运行的安装脚本）、`.github/`（在 CI 运行器中执行第三方代码的工作流），
以及仓库根目录的 `CMakeLists.txt`、`Directory.Build.props`、`Directory.Build.targets`、
`MentorRecorder.sln`，即 `rules.json` 的 `scan_files`。
命中任意一条规则即以非零退出码结束，并逐条打印 `文件:行号`。

`contracts/` 不在扫描范围内。IPC 契约以说明文字写明边界（"no TCP, no WebSocket"），属于文档而非代码。
`.md` 与 `.csv` 同理不列入 `include_extensions`。扫描根目录下的每个文件，扩展名要么在 `include_extensions` 中（被扫描；CMake `configure_file` 的模板 `.in` 会变成源码，因此同样扫描），要么在 `non_code_extensions` 中（已知不是代码：图片、字体、文档、数据、Qt Linguist 的 `.ts` 翻译文件、本地测试留下的 `.trx` 等），没有扩展名的文件则须在 `non_code_names` 中按文件名列出（`LICENSE`、`SHA256SUMS` 等）；三者都不是的文件（例如新加入的 `.c`、`.inl`、`.hxx`、`.pyw`）使检查以退出码 `2` 结束并指出该文件，而不是不读就放过。两个清单的条目格式不对、`non_code_extensions` 与 `include_extensions` 重叠、或 `non_code_names` 的名字带扩展名或路径时同样以退出码 `2` 结束；`selftest.py` 固定这两个清单。

扫描范围内的排除分三类，均在 `rules.json` 中声明，并由 `selftest.py` 固定：

- `exclude_dir_names`：在任意深度按目录名跳过，只限永远不会存放本项目源码的目录，即
  `.git`、`.vs`、`__pycache__`、`node_modules`。
- `exclude_output_dir_names`：构建输出目录 `bin`、`obj`，只在其所在目录含最外层 `.csproj` 时跳过；嵌套项目不会缩小父项目的默认编译范围，其 `bin/obj` 仍须扫描。
  .NET SDK 的默认编译范围只排除项目目录下的 `bin/` 与 `obj/`，更深处名为 `bin`、`obj` 的目录中的 `.cs`
  照常编译，因此照常扫描。同一个名字不得同时出现在 `exclude_dir_names` 中。
- `exclude_paths`：按仓库相对路径精确跳过的目录，以 `/` 结尾，目前只有检查器自身所在的
  `tools/static-boundary-check/`。条目必须按所写的大小写真实存在，必须位于某个扫描根目录之内，
  且不得等于或包含扫描根目录与 `scan_files`，否则检查器以退出码 `2` 结束。

因此 `src/` 下名为 `build`、`packages`、`artifacts`、`Testing`、`TestResults` 的目录、不在项目文件旁边的
`bin`、`obj`，以及所有以点开头的目录（含公开仓库镜像 `tools/shared-calibration/public-repo/.github/`）都照常扫描：
.NET SDK 会编译项目目录下的全部 `.cs`，按目录名跳过等于让这些文件绕过边界。

规则依据：[`../../docs/privacy-boundary.md`](../../docs/privacy-boundary.md)。

## 运行

```powershell
python tools/static-boundary-check/check.py            # 人类可读输出
python tools/static-boundary-check/check.py --json     # 机器可读输出
pwsh -File scripts/verify.ps1                          # 边界检查 + dotnet test
```

退出码：`0` 无违规；`1` 有违规；`2` 检查器自身无法运行（规则文件损坏等），或未能读完全部候选文件（见下文“扫描不完整即失败”）。

## 规则位置

全部模式定义在 `rules.json` 中，**不在** `check.py` 中。
因此检查器自身的源码不含任何字面命中。本目录同时被排除在扫描范围之外，
避免自我告警。

## 规则分类

下表按 `rules.json` 逐条列出（同一编号的多个条目写作 `编号/variant`）。精确的正则以 `rules.json` 为准；
`selftest.py` 会检查本表是否列出了每一个条目。

| 规则 | 分类 | 拦截什么 | 按路径放行 |
|---|---|---|---|
| `INJ-001` | `process-injection` | 读取其他进程的内存：`ReadProcessMemory`（含 `Toolhelp32ReadProcessMemory`）、`NtReadVirtualMemory` / `ZwReadVirtualMemory`（含 `NtWow64ReadVirtualMemory64`）、转储进程内存的 `MiniDumpWriteDump` | — |
| `INJ-002` | `process-injection` | `WriteProcessMemory` | — |
| `INJ-003` | `process-injection` | 在其他进程中分配内存或修改内存保护：`VirtualAllocEx`（含 `VirtualAllocExNuma`）、`VirtualAlloc2`、`VirtualProtectEx`、`NtAllocateVirtualMemory` / `ZwAllocateVirtualMemory`、`NtProtectVirtualMemory` / `ZwProtectVirtualMemory` | — |
| `INJ-004` | `process-injection` | `CreateRemoteThread` / `CreateRemoteThreadEx` | — |
| `INJ-005` | `process-injection` | `SetWindowsHookEx*`，以及整个 `SetWinEventHook`（它的 `WINEVENT_INCONTEXT` 标志会把本软件的 DLL 映射进目标进程，而该标志通常写在另一行的常量中） | — |
| `INJ-006` | `process-injection` | 底层注入原语：`NtWriteVirtualMemory` / `ZwWriteVirtualMemory`（含 `NtWow64WriteVirtualMemory64`）、`NtCreateThreadEx` / `ZwCreateThreadEx`、`RtlCreateUserThread`、`QueueUserAPC` / `QueueUserAPC2`、`NtQueueApcThread*` / `ZwQueueApcThread*` | — |
| `INJ-007` | `process-injection` | 打开其他进程或其线程的句柄，或为此取得调试特权：`OpenProcess`、`NtOpenProcess` / `ZwOpenProcess`、`OpenThread`、`NtOpenThread` / `ZwOpenThread`、按窗口取进程句柄的 `GetProcessHandleFromHwnd`、逐个打开进程的 `NtGetNextProcess` / `ZwGetNextProcess`、`DebugActiveProcess`、附加调试器的 PowerShell `Debug-Process`（不分大小写）、`Process.EnterDebugMode`，以及 WMI 的 `Win32_Process` / `CIM_Process`（不分大小写；其提供程序会打开所列的每个进程，读取映像路径与命令行） | 只放行两个打包预算测试，均为精确路径：`tools/package-verification/test_package_runtime_budget.py` 与 `tools/package-verification/test_static_analysis_budget.py`，各自只以 `SYNCHRONIZE` 权限等待本测试夹具启动的子进程 |
| `INJ-008` | `process-injection` | 读取其他进程的模块表：`Process.MainModule` / `Process.Modules`（内部以 `PROCESS_QUERY_INFORMATION` 与 `PROCESS_VM_READ` 打开句柄并读模块表），含点号两侧都有空白的写法（`game . Modules`；只在点号之后有空白的不算，那通常是注释中一句话的句号）与成员名前带 C# 逐字标识符 `@` 的写法（`game.@Modules`），以及 C# 属性模式中的写法（`{ MainModule.FileName: … }`、`{ @Modules: … }`，名字位于 `{` 或 `,` 之后或行首，后跟 `.` 或 `:`；这一写法只属于 C#，在脚本中也区分大小写，因此工作流 YAML 的 `modules:` 键不算）；PowerShell 管道中不带点号点名 `MainModule` / `Modules` 的写法，规则与 `INJ-009` 的管道写法相同（`Get-Process \| Select-Object MainModule`）；同一行上 `Get-Process` / `gps` / `ps` 在下一个 `\|`、`;` 或 `#` 之前带 `-Module`、`-FileVersionInfo` 或 `-IncludeUserName`（以 `-M`、`-Fi`、`-Inc` 开头的任意缩写及别名 `-FV`，不分大小写），前两者读取所列每个进程的模块表，后者打开每个进程读取其令牌；以及 Toolhelp 模块快照 `TH32CS_SNAPMODULE` / `TH32CS_SNAPMODULE32` / `TH32CS_SNAPALL` 与 `Module32First` / `Module32Next`（可带 `W`），和 Toolhelp 堆快照 `TH32CS_SNAPHEAPLIST` 与 `Heap32ListFirst` / `Heap32ListNext` / `Heap32First` / `Heap32Next`（遍历目标进程的堆） | — |
| `INJ-009` | `process-injection` | 会打开所属进程句柄的 `Process` 成员：`.StartTime` `.ExitTime` `.Handle`（方法调用 `.Handle(…)` 除外） `.SafeHandle` `.HasExited` `.ExitCode` `.EnableRaisingEvents` `.PriorityClass` `.PriorityBoostEnabled` `.ProcessorAffinity` `.TotalProcessorTime` `.UserProcessorTime` `.PrivilegedProcessorTime` `.MaxWorkingSet` `.MinWorkingSet` `.WaitForExit` `.WaitForExitAsync` `.WaitForInputIdle` `.Kill`，以及打开线程句柄的 `ProcessThread` 成员 `.PriorityLevel` `.IdealProcessor` `.ResetIdealProcessor`（点号两侧都有空白时同样拦截，只在点号之后有空白的不算；成员名前可带 C# 逐字标识符的 `@`），以及 `GetProcessById`；属性成员在 C# 属性模式与对象初始化器中同样拦截（`{ HasExited: false, StartTime: var s }`、`new Process { EnableRaisingEvents = true }`，名字位于 `{` 或 `,` 之后或行首，后跟 `:`、`.` 或 `=`）；PowerShell 管道中不带点号点名这些成员的写法同样拦截：同一行上先有进程来源（`Get-Process` / `gps` / `ps`，或 `[Process]::GetProcesses*`），其后某个 `\|` 之后的 `Select-Object`（含 `-Property`、`-ExpandProperty`）、`ForEach-Object`、`Sort-Object`、`Where-Object`、`Group-Object`、`Measure-Object`、`Format-Table`、`Format-List` 或其别名（`select` `foreach` `%` `sort` `where` `?` `group` `measure` `ft` `fl`）的参数中出现成员名（只写属性 `IdealProcessor` 除外；`Get-Process \| Select-Object StartTime`、`gps \| % Kill`），不分大小写，`#` 之后的注释不计；没有进程来源的同名属性（`$runs \| Sort-Object StartTime`）不构成命中 | 只放行驱动本软件**自身**进程的文件，均为精确路径：父进程看门狗 `src/Collector/Diagnostics/ParentProcessWatchdog.cs`（等待桌面端退出并读取其启动时间）；启动、等待、结束采集服务或替身父进程的测试与脚本。完整名单见 `rules.json`。只有一处命中且命中的并非 `Process` 成员的文件不整文件放行，改用登记在案的行内标记（见下文“例外标记”） |
| `DEU-001` | `injected-hook` | 启用 Deucalion 注入式钩子（`UseDeucalion = true` 等） | — |
| `DEU-002` | `injected-hook` | Deucalion 的 API（`DeucalionClient` / `DeucalionInjector` 等） | — |
| `DEU-003` | `injected-hook` | 注入载荷文件名 `deucalion-*.dll` | — |
| `DEU-004` | `injected-hook` | 注入载荷的加载入口 `InjectLibrary` / `ValidateLibraryChecksum` | — |
| `CAP-001` | `packet-send` | 发包：`pcap_sendpacket`、`pcap_sendqueue_*`、`Packet.dll` 的 `PacketSendPacket(s)`，以及 SharpPcap 的 `SendPacket` / `SendQueue`（抓包必须严格只读） | — |
| `CAP-002` | `packet-send` | `pcap_inject` | — |
| `CAP-003` | `capture-mode` | `NetworkMonitorType.RawSocket`（只允许 Npcap 路径，无 raw-socket 回退） | — |
| `CAP-004` | `capture-mode` | raw socket 抓包实现 `RawCaptureSocket` | — |
| `CAP-005` | `packet-persistence` | 把原始报文写成抓包文件：`pcap_dump*`、`pcap_breakloop`，以及 SharpPcap 的 `CaptureFileWriterDevice` | — |
| `CAP-006` | `capture-mode` | 直接加载 `wpcap` / `Packet` / `npcap` 原生库：同一行上 `DllImport` / `LibraryImport`（含具名参数与原始字符串）、`NativeLibrary.Load` / `TryLoad`、`LoadLibrary*`、`QLibrary` 后的第一个字符串字面量含库名；值为 `wpcap` / `Packet` 库名（可带路径与 `.dll`）的 `const string`；以及以这样的库名字面量开头、后跟 `,` 或 `)` 的续行（`DllImport(` 换行后才写库名的写法） | — |
| `NET-001` | `network-listener` | `HttpListener` | — |
| `NET-002` | `network-listener` | `TcpListener` | — |
| `NET-003` | `network-listener` | `WebSocket*`（含 `ClientWebSocket`、`QWebSocketServer`） | — |
| `NET-004` | `network-listener` | 内嵌 Web 服务器：含 `Kestrel` 的标识符（如 `UseKestrel`、`ConfigureKestrel`）、`Microsoft.AspNetCore`、Web 项目 SDK `Microsoft.NET.Sdk.Web`、最小托管入口 `WebApplication` | — |
| `NET-005` | `network-listener` | 桌面端监听：`QTcpServer` / `QHttpServer` / `QWebSocketServer` / `QLocalServer` / `QSslServer` / `QSctpServer`；IPC 只能是命名管道 | — |
| `NET-006` | `outbound-network` | HTTP 客户端：`HttpClient` / `WebClient` / `QNetworkAccessManager` / `QRestAccessManager` / `HttpMessageInvoker` / `SocketsHttpHandler` / `HttpClientHandler` / `HttpWebRequest` / `FtpWebRequest` / `WebRequest.Create`（含 PowerShell 的 `[WebRequest]::Create`），WinHTTP（`WinHttp*`），WinINet（`InternetOpen*` / `InternetConnect*` / `HttpOpenRequest*` / `HttpSendRequest*`），以及 `URLDownloadToFile*` / `URLOpen*Stream*` | 四个出站客户端：共享校准获取客户端 `src/Collector/Protocol/Sharing/SharedCalibrationClient.cs`（隐私边界 §8.2）、在线语音客户端 `src/Collector/Speech/OnlineSpeechClient.cs`（§8.3）、更新检查客户端 `src/Collector/Update/UpdateCheckClient.cs`（§8.4；用户要求下载新版本安装程序时的请求也由它发出，§8.6）、副本社区客户端 `src/Collector/Community/CommunityHttp.cs`（§8.7；读取共享库，以及用户提交时的设备登录与创建 Issue） |
| `NET-007/shared-calibration-hosts` | `outbound-network` | 主机名片段 `jsdelivr`（不分大小写） | 共享校准获取客户端、`tools/shared-calibration/` 目录（开发期数据生成器从未用到这个 CDN，2026-12-06 起不再放行） |
| `NET-007/github-content-hosts` | `outbound-network` | 主机名片段 `githubusercontent`（不分大小写） | 共享校准获取客户端、更新检查客户端、副本社区客户端 `CommunityHttp.cs`、`tools/shared-calibration/` 目录、`tools/duty-data-generator/generate.py`、`tools/release-mirror/sync_release.py`（§8.2、§8.4、§8.6、§8.7） |
| `NET-007/speech-host` | `outbound-network` | 主机名片段 `tts.speech.microsoft.com`（不分大小写） | 在线语音客户端（§8.3） |
| `NET-007/gitcode-api-host` | `outbound-network` | 固定 GitCode API 主机（不分大小写），以及以字符串 `"api."` 用 `+` 拼接或以 `{` 插值出的主机名（`"api." + MirrorHost`、`$"api.{host}"`、`f"api.{host}"`），标签前可带协议前缀（`"https://api." + host`）；只认引号内以该标签结尾、紧接 `+` 或 `{` 的写法，把标签本身拆开（`"api" + "." + host`）或经变量传入的主机名不在识别范围内 | 共享校准客户端、更新检查客户端（它以 `"api." + MirrorHost` 拼出该主机）、副本社区客户端 `CommunityHttp.cs`、`tools/release-mirror/sync_release.py` |
| `NET-007/gitcode-asset-hosts` | `outbound-network` | GitCode 发布附件 CDN 与上传主机（不分大小写），以及以 `"file-cdn."` / `"file-upload."` 拼接或插值出的主机名（可带协议前缀，如 `"https://file-cdn." + host`） | 更新检查客户端（以 `"file-cdn." + MirrorHost` 拼出附件 CDN）、它的镜像测试 `tests/Collector.UnitTests/Update/UpdateMirrorTests.cs`（以 `"https://file-cdn." + mirrorHost` 构造重定向目标）、`tools/release-mirror/sync_release.py`；客户端仅下载，上传仅由 CI 发布工具执行 |
| `NET-007/gitcode-upload-host` | `outbound-network` | 专用上传主机 `file.gitcode.com`（不分大小写），以及以 `"file."` 拼接或插值出的主机名（`"file." + MirrorHost`、`"https://file." + host`） | 仅 `tools/release-mirror/sync_release.py`；更新客户端、校准客户端与同目录其他脚本均不放行，拼出的主机名同样拦截 |
| `NET-007/github-api-hosts` | `outbound-network` | GitHub API 主机 `api.github.com`、网页登录页 `github.com/login`，以及由主机常量拼出的设备登录与令牌端点 `/login/device`、`/login/oauth`（均不分大小写） | 副本社区客户端 `src/Collector/Community/CommunityHttp.cs` 与 `src/Collector/Community/CommunityGithub.cs`（§8.7：设备登录、读取登录用户、创建公共 Issue，携带用户的令牌）；只在用户的浏览器中打开设备登录页的 `src/Desktop/cpp/DutyCommunityController.cpp`；开发期的 `tools/duty-data-generator/generate.py`、发布 CI 的 `tools/release-mirror/sync_release.py`、读取 `gh api` 输出的安全质量门禁 `tools/security-quality/check.py` 及其测试 `test_check.py`，以及 `tools/shared-calibration/` 目录。其他出站客户端不放行 |
| `NET-008` | `network-socket` | 直接使用网络：套接字 `TcpClient` / `UdpClient` / `Socket` / `QTcpSocket` / `QUdpSocket` / `QSslSocket` / `QSctpSocket` / `QAbstractSocket`、QUIC（`QuicConnection` / `QuicListener` / `QuicStream`）、Winsock（`WSAStartup` / `WSASocket*` / `WSAConnect*`、以 `AF_` / `PF_` 为首个参数的 `socket(…)`）；域名解析 `Dns.*`（含 PowerShell 的 `[Dns]::…`）、`QHostInfo::lookupHost` / `fromName`、`QDnsLookup`、`getaddrinfo` / `gethostbyname` / `GetAddrInfo*`；`Ping`（`new Ping()`、`SendPingAsync`）与 `SmtpClient`，以及 PowerShell 中做同样事情的 `Test-NetConnection`、`Test-Connection`、`Resolve-DnsName`、`Send-MailMessage`（在脚本中不分大小写，在 C# 等文件中只认这一写法）；既不得外连也不得监听 | — |
| `NET-009/downloads` | `outbound-network` | 脚本、安装程序、QML 与桌面端自行联网：`Invoke-WebRequest` / `Invoke-RestMethod` / `Start-BitsTransfer`（不分大小写），Inno Setup 的 `DownloadTemporaryFile*(…)` / `CreateDownloadPage(…)`（不分大小写，与 Pascal 一致），`XMLHttpRequest` 与 COM 的 `MSXML2.(Server)XMLHTTP` / `Microsoft.XMLHTTP`，`source: "https://…"` / `source: 'https://…'` 形式的远程资源，以及 C++ 把远程地址交给 QML 引擎的 `load(…)` / `loadUrl(…)` / `setSource(…)`（`engine.load(QUrl("https://…"))`、`component.loadUrl(QUrl("https://…"))`，可带 `QStringLiteral`）；从 PowerShell 库下载的 `Install-Module` / `Save-Module`、`Install-Package` / `Save-Package`、`Install-PSResource` / `Save-PSResource`；构建系统自身的下载：CMake 的 `file(DOWNLOAD …)` / `file(UPLOAD …)`、`FetchContent_Declare` / `FetchContent_Populate`、`ExternalProject_Add`，MSBuild 的 `<DownloadFile>` 任务（均不分大小写） | 不按路径放行。缺少 Npcap 时，安装程序 `installer/MentorRecorder.iss` 从 npcap.com 下载固定版本、校验 SHA-256 的官方安装程序并启动（Npcap 的免费许可证不允许随包分发，见仓库根目录的 `README.md` 与 `THIRD_PARTY_NOTICES.md`）；创建下载页的那一行带有登记在案的行内标记，同一文件中的其他下载照常拦截。Inno Setup 的两项按调用匹配，因此自带翻译文件 `installer/ChineseSimplified.isl` 在小节标题中提到的函数名不构成命中 |
| `NET-009/qml-remote` | `outbound-network` | 仅 `.qml` / `.js` / `.mjs`：给 `source` 赋远程地址（`image.source = "https://…"`），`import "https://…"` 远程模块，`url` 属性取远程地址（`property url x: "https://…"`），以及 `Qt.resolvedUrl("https://…")` / `Qt.include("https://…")` / `Qt.createComponent("https://…")` | — |
| `NET-009/shell-commands` | `outbound-network` | 仅脚本与工作流（`.ps1` `.psm1` `.bat` `.cmd` `.sh` `.yml` `.yaml`）：位于命令位置的下载命令 `curl` / `wget` / `iwr` / `irm` / `bitsadmin`（可带 `.exe`，可带路径）与 `certutil … -urlcache`，不分大小写。命令位置指行首，或 `;` `\|` `&` `(` `{` `=` `@` `!`、反引号与 YAML 的 `run:` 之后，也包括 shell 关键字 `if` `then` `do` `else` `elif` `while` `until` 与 `sudo` 之后、`cmd /c` 与 `Start-Process`（可带 `-FilePath`）之后，以及调用运算符 `&` 之后加引号的写法（`& "curl.exe" $url`）；交给进程启动接口作为所启动程序的下载命令同样算作命令，不分大小写：`-Executable` / `-FilePath`（可带 `:`）之后、赋给 `.FileName` 时，以及作为 `ProcessStartInfo(` / `[ProcessStartInfo]::new(` 的第一个参数，带不带引号、带不带路径均可；`#` 之后的注释与其他引号内的文字不计，命令名后紧跟字母、数字、`_`、`.` 或 `-` 时也不计，因此散文、注释、恰好含这些词的标识符与 `curl-config` 这样的其他工具不构成命中 | 不按路径放行。CI 工作流 `.github/workflows/ci.yml` 以 `curl.exe` 下载固定版本 cppcheck 与 Qt Creator 工具包、随后核对文件大小与 SHA-256 的那一行带有登记在案的行内标记；该下载只在 CI 中发生，同一文件中的其他下载照常拦截 |
| `NET-009/launchers` | `outbound-network` | 仅编译型代码、Python、安装程序与 MSBuild 文件（`.cs` `.cpp` `.cc` `.cxx` `.h` `.hpp` `.py` `.iss` `.csproj` `.props` `.targets`）：交给进程启动接口作为所启动程序的字符串字面量是下载命令 `curl` / `wget` / `bitsadmin`（可带路径与 `.exe`，字面量可以只写程序名，也可以是以它开头的整条命令行）或其后同一行带 `-urlcache` 的 `certutil`；程序字面量是 `cmd` / `powershell` / `pwsh`（可带路径与 `.exe`，含 Inno Setup 的 `{cmd}`），且同一行随后以 `/c`、`-c` 或 `-Command` 交给它下载命令（`curl`、`wget`、`iwr`、`irm`、`bitsadmin`、`Invoke-WebRequest`、`Invoke-RestMethod`、`Start-BitsTransfer` 或带 `-urlcache` 的 `certutil`）时同样拦截。启动接口指 `ProcessStartInfo(`、`Process.Start(`、Qt 的 `start(` / `startDetached(` / `setProgram(`、本项目的 `runTool(`、`CreateProcess*(`、`system(` / `_wsystem(`（含 Python 的 `os.system(`）、`popen(` / `_popen(`（含 `os.popen(`）、Python 的 `subprocess.run(` / `call(` / `check_call(` / `check_output(` / `Popen(`、`asyncio.create_subprocess_exec(` / `create_subprocess_shell(` 与 `os.spawn*(` / `os.exec*(`、赋给 `FileName`，以及 Inno Setup 的 `Exec(` / `ExecAsOriginalUser(`、`ShellExec(`（第二个参数）与 `[Run]` 段的 `Filename:`；只看接口之后、`)` 之前的第一个字符串字面量（可在 `QStringLiteral(`、`ExpandConstant(`、`Path.Combine(…,` 之内，或 Python 参数列表的 `[` 之后）。另拦截 MSBuild `<Exec Command="…">` 中任意位置的 `curl` / `wget` / `iwr` / `irm` / `bitsadmin` 与带 `-urlcache` 的 `certutil`（不分大小写，名字后紧跟字母、数字、`.`、`-` 或 `_` 时不计） | — |
| `NET-009/xml-loads` | `outbound-network` | 以 XML 读取接口从远程地址加载（这些接口会自行下载所给的地址），不分大小写：`.Load(` 或 `]::Load(` 的第一个参数是 `http(s)://` 字面量（`XmlDocument` / `XDocument` / `XElement` 的 `Load`，PowerShell 的 `$doc.Load('https://…')` 与 `[XDocument]::Load(…)`，Pascal 中 MSXML 的 `load`；可带 C# 具名参数、`@` / `$` 前缀），`XmlReader.Create("https://…")`（含 `[XmlReader]::Create`），以及 `XmlTextReader` / `XPathDocument` 之后同一行的第一个字符串字面量是远程地址（`new XmlTextReader("https://…")`、`New-Object System.Xml.XmlTextReader 'https://…'`）。本地文件路径与存放在变量中的地址不构成命中；PowerShell 用 `[xml]` 转换下载结果时，其中的 `WebClient`、`Invoke-WebRequest`、`iwr` / `irm` 已由 `NET-006` 与 `NET-009` 拦截 | — |
| `NET-010` | `outbound-network` | 仅 `.py`：Python 脚本自行联网或监听。拦截以 `import` / `from` 语句（位于行首，或 `;` 与复合语句的 `:` 之后，如 `import json; import socket`、`try: import requests`；`#` 注释与引号内的文字不计）、`from urllib\|http\|xmlrpc import request\|client\|server`、`__import__("…")` 或 `importlib.import_module("…")` 导入网络模块 `urllib.request`、`urllib3`、`http.client`、`http.server`、`socketserver`、`requests`、`httpx`、`aiohttp`、`socket`、`ftplib`、`smtplib`、`poplib`、`imaplib`、`nntplib`、`telnetlib`、`xmlrpc.client`、`xmlrpc.server`、`websockets`；从 `asyncio` 按名导入 `open_connection` / `start_server`；逐行检查看不到下一行，因此 `from urllib\|http\|xmlrpc\|asyncio import (` 的名单以未闭合的括号续到下一行、以及任何以反斜杠续行的 `import` / `from` 语句同样拦截，这类导入须写在一行内；以及在 `#` 注释与字符串之外调用 `urlopen(` / `urlretrieve(` / `asyncio.open_connection(` / `asyncio.start_server(`、任意对象的 `.create_connection(` / `.create_server(`（事件循环、`ssl` 等）与 `get_server_certificate(`。只认导入语句与调用，因此测试中以字符串点名（`mock.patch("urllib.request.urlopen")`）或以假函数代替下载的写法不构成命中 | 只放行开发期下载任务数据表与游戏内名称的 `tools/duty-data-generator/generate.py`（来源为 XIVAPI 与 thewakingsands 的数据挖掘 CSV，即 `ffxiv-datamining-cn` 与 `ffxiv-datamining-tc` 两个仓库，并经 GitHub 的提交 API 把这些 CSV 固定到某次提交；加 `--status-icons` 时另下载状态效果名称，即 XIVAPI 的 `Status` 表与两个仓库的 `Status.csv`，以及 XIVAPI `api/asset` 端点上的状态效果图标），以及只在发布 CI 运行的 `tools/release-mirror/sync_release.py`；后者校验原始附件并同步到 GitCode，凭据只来自 Actions secret。`tools/shared-calibration/` 的 Python 只读取保存下来的 `gh` 输出文件，访问 GitHub 的 `gh` 调用位于同目录的 shell 脚本与工作流中，因此不需要放行 |
| `AUT-001` | `game-automation` | 模拟输入与窗口消息：`SendInput` / `keybd_event` / `mouse_event` / `SendKeys`，`PostMessage*` / `PostThreadMessage*` / `SendMessage*` / `SendNotifyMessage*`、向主窗口投递关闭消息的 `Process.CloseMainWindow`，以及经 `SendMessageTimeout` 向主窗口发送 `WM_NULL` 的 `Process.Responding`（点号之后与 C# 属性模式、对象初始化器中的写法，规则与 `INJ-009` 相同） | — |

**大小写。** PowerShell、批处理、工作流脚本与 Inno Setup 的 Pascal 解析类型名、成员名与 COM 名时不分大小写，
因此 `INJ-007`、`INJ-008`、`INJ-009`、`DEU-001` 至 `DEU-004`、`CAP-001`、`CAP-003`、`CAP-004`、`CAP-005`、`NET-001`、
`NET-002`、`NET-003`、`NET-006`、`NET-008` 与 `AUT-001`
带有 `ignore_case_extensions`：在 `.bat` `.cmd` `.isl` `.iss` `.ps1` `.psm1` `.yaml` `.yml` 中改用不分大小写的模式副本匹配，
`new-object net.webclient`、`[net.dns]::gethostaddresses`、`(Get-Process …).mainmodule`、`$monitor.UseDeucalion = $True`、
`$device.sendpacket(…)`、Pascal 的 `CreateOleObject('winhttp.winhttprequest.5.1')` 都会命中。`CAP-003` 另认 PowerShell 的
`[NetworkMonitorType]::RawSocket` 写法。C#、C++ 与 Python 区分大小写，其中的模式按所写的大小写匹配，
因此 Python 的 `Popen.kill()` 不构成命中。`ignore_case_extensions` 的条目与 `only_extensions` 一样必须是
`include_extensions` 中带前导点的小写后缀；规则另有 `only_extensions` 时还必须包含于其中。

## QML 文字格式（`TXT-001`）

`rules.json` 的 `qml_plain_text` 声明一项按 QML 结构而非按行进行的检查，编号 `TXT-001`，分类 `imported-text`，范围为 `path_prefix` 所指的 `src/Desktop/qml/`（含 MotionKit 副本 `qml/motion/`），实现见 `qml_text.py`。`Text` 与 `Label` 默认以 `Text.AutoText` 显示文字，看起来像标记的字符串会被当作富文本，玩家输入、导入或下载的文字中的 `<img>`、`<a>` 因此会被画成图片或链接；有意按富文本显示时，其中每一段外来文字都必须先转义，审阅者要在代码旁看到这一点。规则：

- 只读 `.qml` 文件。先删去注释、清空字符串内容（保留偏移与行号），因此字符串或注释中的括号与 `text:` 不算代码。
- 检查的文字类型为类型名最后一段为 `Text`、`Label`、`TextEdit` 或 `TextArea` 的元素（含 `T.Label` 这样的限定名），以及根元素是这类元素的组件：扫描范围内的组件文件按文件名计（例如 `FieldLabel.qml` 即 `FieldLabel`），根元素是另一个这样的组件时同样计入；同一文件中的内联组件 `component Name: Text { … }` 也计入，并遮蔽同名的组件文件。组件按其根元素的显示方式显示使用者给的文字。
- 另检查以默认 AutoText 显示字符串、自身没有 `textFormat` 的控件：`CheckBox`、`RadioButton`、`Switch`、`ToolTip` 元素，以及以 `IconLabel` 显示文字的 `Button`、`RoundButton`、`ToolButton`、`TabButton`、`ItemDelegate`、`CheckDelegate`、`RadioDelegate`、`SwitchDelegate`、`SwipeDelegate`、`MenuItem`、`MenuBarItem`（`text`；`IconLabel` 内的 `Text` 同样是 AutoText，已在 Qt 6.12.1 的 Basic 风格中核对），`Dialog` 与 `GroupBox`（`title`），以及根元素是这类控件的组件（同样按文件名与内联组件计）。应用使用 Basic 风格，这些控件以风格自带的 `contentItem`、`header` 或 `label`（不写 `textFormat` 的 `Text`）显示字符串；控件本身或它所用的组件写了这一项时，字符串由替换后的项显示，替换项按文字类型检查，控件本身不再报告，否则控件按 AutoText 处理，非常量的 `text:` / `title:` 在其所在行报告。只读控件自身的 `text:` / `title:`，不读经别名、`PropertyChanges` 或 `Binding` 的设置；附加属性 `ToolTip.text` 不在此检查（桌面端测试禁止使用附加的 `ToolTip`）。`ComboBox` 不在其列：它的 `displayText` 由 `TextField` 以纯文本显示；但默认委托（`ItemDelegate`）以 AutoText 显示 `model` 中的字符串，这一写法不经过 `text:`，本检查读不到，自定义的 `ItemDelegate` 委托则按上述控件检查。
- 只算该元素自身的 `text:` 与 `textFormat:`，不算子元素、`states` 条目或其中脚本块里的写法，也不算附加属性 `ToolTip.text`。跨行的取值按括号与行首、行尾的运算符接续，冒号之后没有内容时取下一行。
- 显示方式：没写 `textFormat` 时，`Text` 与 `Label` 为 AutoText，`TextEdit` 与 `TextArea` 为纯文本（Qt 6 的默认值）。写了时，恰为 `<类型>.PlainText` 是纯文本，恰为 `<类型>.AutoText` 是 AutoText，其余一律算富文本：`RichText`、`StyledText`、`MarkdownText`，以及可能得出它们的任何表达式（三元表达式、属性、数字）。
- 文字类型元素的文字另经以下写法设置时同样检查（`<id>` 为同一文件中的 `id:`）：`property alias <名称>: <id>.text`（在别名所在行报告，因为别名的每个使用者都在设置它）、`PropertyChanges { target: <id>; text: … }` 与 `PropertyChanges { <id>.text: … }`、`Binding { target: <id>; property: "text"; value: … }` 与 `Binding { <id>.text: … }`，以及元素内的 `Binding on text { value: … }`。脚本块中的赋值（`label.text = name`）不读取。经 `PropertyChanges`、`Binding` 或 `Binding on textFormat` 设置的 `textFormat` 不是纯文本时，在其所在行报告。
- `text:` 的取值只由字符串字面量、以及以字符串字面量为参数的 `qsTr` / `qsTranslate` 经 `+` 连接而成时，视为常量；其他任何取值（`qsTr("%1").arg(name)`、属性、模型角色、三元表达式、脚本块、模板字符串）都是绑定。
- 报告（退出码 `1`）：AutoText 显示的非常量绑定（含上一条所说控件的 `text:` / `title:`），在其 `text:` 或 `title:` 行报告（外来、下载或玩家输入的文字写 `textFormat: Text.PlainText`）；富文本显示的每一处文字设置（常量也算），在其 `text:` 行报告；写了富文本格式、而文字不经上述任何写法设置（由脚本赋值，或由用户输入）的元素，在其 `textFormat:` 行报告。纯文本不报告。
- 确属有意的富文本，在被报告的那一行（`text:` 行、`value:` 行、别名所在行，或上一条所说的 `textFormat:` 行）本身写注释 `// markup: <原因>` 豁免，原因不得为空，应说明其中的外来文字如何转义。写在 `textFormat:` 行的注释不豁免 `text:` 行。

`qml_plain_text` 必须包含 `id`、`category`、`message`、`path_prefix` 四个非空字符串，可另加 `markup_exempt_prefixes`，此外不得有其他键；`id` 不得与行规则重复，`path_prefix` 必须位于扫描范围内且不在排除项中，否则以退出码 `2` 结束；`path_prefix` 不存在，或本次运行在其中一个 `.qml` 文件都没有读到时，同样以退出码 `2` 结束。

`markup_exempt_prefixes` 列出 `path_prefix` 之内的目录及原因（`{"path_prefix": "…/", "reason": "…"}`），其下的富文本不要求 `// markup:` 注释，AutoText 的非常量绑定照常报告。目前没有配置任何豁免目录：MotionKit 副本 `src/Desktop/qml/motion/` 中唯一的富文本 `MotionSearchReveal.qml` 已在套件中带有 `// markup:` 注释（`marked()` 先转义每段文字再加 `<b>` 高亮），按上述规则照常检查；该选项留给日后不能就地加注释的副本目录。配置的目录不存在，或本次运行没有因它少报任何一处时，以退出码 `2` 结束；条目格式不对（不是数组、缺原因、原因为空、多出键、目录不在 `path_prefix` 之内或等于它）同样以退出码 `2` 结束。自测见 `test_qml_text.py` 与 `selftest.py`。

## QML `arg()` 连写（`TXT-002`）

`rules.json` 的 `qml_arg_chain` 声明第二项按结构进行的检查，编号 `TXT-002`，分类 `imported-text`，范围为 `path_prefix` 所指的 `src/Desktop/qml/`，读取其中的 `.qml` 与 `.js` 文件，实现见 `qml_text.py` 的 `chained_arg_lines`。连写的 `.arg(a).arg(b)` 每一次调用都会在前一次代入的文字里再找 `%1`、`%2`，副本名、备注、玩家或宏的文字里带 `%1` 时句子就会错乱；Qt 6.12 起 QML 的 `arg()` 接受多个参数，`.arg(a, b)` 只代入一次。规则：

- 先删去注释、清空字符串内容（与 `TXT-001` 相同），字符串或注释里的 `.arg(` 不算调用；两次调用之间的空白、换行与注释不打断连写。
- 报告（退出码 `1`）：每一处连写在其第一个 `.arg` 所在行报告一次；参数中嵌套的连写同样报告。
- 不读取：模板字符串 `${…}` 中的代码（按字符串内容清空），以及含括号的正则表达式字面量。

`qml_arg_chain` 必须包含 `id`、`category`、`message`、`path_prefix` 四个非空字符串，可另加 `exclude_prefixes`，此外不得有其他键；`id` 不得与行规则或 `TXT-001` 重复，`path_prefix` 的要求与 `TXT-001` 相同，否则以退出码 `2` 结束。`exclude_prefixes` 列出 `path_prefix` 之内不读取的目录及原因（`{"path_prefix": "…/", "reason": "…"}`）。目前只排除 MotionKit 副本 `src/Desktop/qml/motion/`：套件还要在 Qt 6.12 之前的版本上运行，那里没有多参数的 `arg()`。`path_prefix` 不存在或其中没有 `.qml` / `.js` 文件、排除的目录不存在时，以退出码 `2` 结束。

## 例外标记

一行可以用 `BOUNDARY-ALLOW(<规则编号>): <理由>` 豁免**一条**规则，例如：

```csharp
/// <see cref="System.Diagnostics.Process.MainModule"/> (BOUNDARY-ALLOW(INJ-008): named here only to say
```

- 标记只豁免所写规则在所在这一行上的**一处**命中；同一行上其他规则的命中照常报告。
  写 `NET-007` 这样的编号时，该编号下全部 `variant` 的命中一并计算。
- 理由必须写在同一行的冒号之后，且至少包含一个文字字符。不带规则编号的旧写法 `BOUNDARY-ALLOW`、
  没有理由、或理由只有标点（如 `*/`、`-->`）时，标记**不生效**，该行的命中照常报告。
  理由不能以另一个标记开头：`BOUNDARY-ALLOW(A):BOUNDARY-ALLOW(B): 理由` 中 A 没有理由、不生效，B 照常生效。
- 标记所写的规则编号不在 `rules.json` 中时，检查器以退出码 `2` 结束。这通常意味着规则改名或笔误。
- 每个标记都必须在 `rules.json` 的 `allow_markers` 中按“文件 + 规则编号 + 所豁免命中的原文 `match`”登记，
  一个标记一条，例如 `{"file": "src/Collector/Storage/SqliteDatabase.cs", "rule": "INJ-009", "match": ".Handle"}`。
  `match` 是该规则的模式在这一行上匹配到的原文。只有当这一行上该规则恰有一处命中、且原文与登记的一致时，
  标记才豁免它；同一行上再出现第二处命中，或命中换成了别的写法，标记不生效，命中照常报告，且检查器以退出码 `2` 结束。
  从行首起匹配的模式（如 `NET-009/shell-commands`）每行至多匹配到一处，因此检查器还会把被豁免的命中替换为空白
  （其中的引号与 `#` 保留，行内其余部分的引号关系不变），再以该规则的全部模式重新匹配这一行，仍能匹配到的同样算作第二处命中。
  未登记的标记同样不生效，且以退出码 `2` 结束；登记了却没有找到、找到的数量与登记的不一致、
  或所在行没有可豁免的命中，也以退出码 `2` 结束。因此新增标记必须同时修改 `rules.json`，评审在配置中即可看到豁免的是什么。
- 成员规则命中的原文只是 `.MainModule`、`.StartTime` 这样的成员名，单凭它无法区分文档注释与同一文件中真正的成员访问。
  为文档注释写的登记因此另带 `"in_comment": true`：这样的标记只在命中位于该行注释之内时生效（C 系语言与 Inno Setup 的
  Pascal 中在 `//` 之后或 `/* … */` 之内，其他文件中在 `#` 之后，任何文件中在 `<!--` 之后；引号之内的这些符号不算，
  同一行上已闭合的块注释整体跳过，其中的 `//` 不开启行注释，`*/` 之后的代码仍算代码），把标记挪到代码行上即不生效，
  且以退出码 `2` 结束。目前 `ProcessImagePath.cs` 与 `CommandLineOptions.cs` 的两处标记如此登记；`SqliteDatabase.cs` 等
  豁免的是代码中的 `.Handle` 或 `.ExitCode`，无法这样限定，仍靠评审。
- 每次运行都会列出全部生效的标记及其数量：文本输出在末尾列出，JSON 输出给出 `allow_marker_count`
  与 `allow_markers`。每条记录文件、行号、规则编号、理由、被豁免命中的原文 `match`，以及被豁免的命中数 `lifted`（总是 1）。

该标记**仅供实施边界本身的代码**使用，或用于某一行上唯一一处、实际并非被禁行为的命中
（例如文档注释以 `Process.StartTime` 说明取值格式，或测试读取结果记录的 `ExitCode` 属性），
以及安装程序创建 Npcap 下载页的那一行和 CI 工作流下载固定版本 cppcheck 与 Qt Creator 工具包的那一行，以免为一行而放行整个文件。目前登记的标记见 `rules.json` 的 `allow_markers`。

**该标记不得用于绕过检查。** 新增的标记会出现在每次运行的输出中，评审会逐一核查。

## 扫描不完整即失败

以下情况检查器以退出码 `2` 结束，而不是报告通过：

- 候选文件无法读取属性（stat）或无法读取内容，或扫描范围内的目录无法列出；
- `scan_dirs`、`scan_files` 或 `exclude_paths` 中的条目不存在（按所写的大小写逐级核对），
  或无法读取属性；属性用 `os.stat` 读取，在 Python 3.11 至 3.14 上都能发现失败
  （3.14 的 `Path.is_dir()` 会把任何错误当作“不存在”）；
- 扫描根目录内遇到指向目录的符号链接或目录联接（junction）：既不跟随，也不静默跳过，而是报告；
- 候选文件大于 `max_file_bytes`（当前为 4 MiB）；
- 候选文件含 NUL 字节，即 UTF-16 编码或二进制文件，按 UTF-8 读取只会得到噪声；
- 一次运行没有扫描到任何文件；
- 按路径放行的条目已经失效：`allow_paths` 条目不是本次扫描读到的文件（文件已删除、大小写不符、已变成目录或不在扫描范围内），或 `allow_path_prefixes` 条目不是按所写大小写存在的目录。失效的放行不再豁免任何内容，却会让以后出现在该路径上的文件继承豁免，因此必须删除或改正；
- `TXT-001` 的 `path_prefix` 不存在，或其中没有读到任何 `.qml` 文件（见上文「QML 文字格式」）；
- `TXT-002` 的 `path_prefix` 不存在或其中没有读到任何 `.qml` / `.js` 文件，或 `exclude_prefixes` 中的目录不存在（见上文「QML `arg()` 连写」）；
- 例外标记未登记、登记的标记缺失或数量不符、标记所在行没有可豁免的命中，或所在行的命中不止一处、
  原文与登记的 `match` 不一致（见上文）；
- 规则文件不可用：`include_extensions` 或某条规则的 `only_extensions` / `ignore_case_extensions` 中有不带前导点、含大写字母或
  不是字符串的条目（后两者的条目还必须出现在 `include_extensions` 中，`ignore_case_extensions` 的条目在规则另有
  `only_extensions` 时还必须出现在其中），标记登记的 `in_comment` 不是布尔值，
  `max_file_bytes` 不是正整数，排除项或标记登记的写法不合要求（标记登记缺少 `match`、`match` 为空或含换行，
  同一目录名同时出现在 `exclude_dir_names` 与 `exclude_output_dir_names` 中），或仍使用已废止的 `exclude_dirs`。

这些问题都会逐条打印，JSON 输出另有 `error_count` 与 `errors`。

## 按路径放行

规则可声明自身不适用的文件。每一处放行都必须在
[`docs/privacy-boundary.md`](../../docs/privacy-boundary.md) 中写明理由，`NET-006` 与 `NET-007` 见 §8.2、§8.3、§8.4、§8.6、§8.7，
`NET-010` 见 §8 中开发期联网一段，`INJ-007` 与 `INJ-009` 见 §2.1；`INJ-007`、`INJ-009` 与 `NET-010` 的放行理由另见 `rules.json` 的 `$comment` 与规则消息。
`NET-009` 不按路径放行，安装程序的 Npcap 下载与 CI 工作流的分析工具下载用的是行内标记：

| 字段 | 匹配方式 | 例子 |
|---|---|---|
| `allow_paths` | 仓库相对路径、正斜杠、**精确匹配**一个文件；不按文件名、不按目录名 | `src/Collector/Protocol/Sharing/SharedCalibrationClient.cs` |
| `allow_path_prefixes` | 仓库相对的目录前缀，**必须以 `/` 结尾**，所以 `tools/shared-calibration/` 不会放行 `tools/shared-calibration-old/` | `tools/shared-calibration/` |

- 放行仅对该条规则生效。放行文件中若出现其他被禁标识符，仍会报错。
- 同一规则编号可写多个条目，但每个条目必须带有自己的 `variant`（小写短词），编号与 `variant` 的组合不得重复。
  违规仍按编号报告，JSON 输出中另有 `rule_key`，形如 `NET-007/speech-host`。每个条目拥有各自的模式与放行名单：
  共享校准客户端可写 CDN 主机名，不可写语音主机名；在线语音客户端相反。
  同一编号下只要有一个条目带 `variant`，其余条目也必须带，否则退出码为 `2`。
- 出现反斜杠、以 `/` 开头、含 `.` 或 `..` 段、文件条目以 `/` 结尾、目录条目未以 `/` 结尾时，
  检查器以退出码 `2` 拒绝整个规则文件，而非扩大放行范围。
- 自测覆盖以下反例：位于其他目录的同名文件、放行文件的兄弟文件、名称相近的目录。

## 自测（反向测试）

仅凭 `check.py` 通过，无法证明检查器有效，因为一个永不匹配的检查器同样会通过。
`selftest.py` 验证相反方向：它将每一个被禁标识符植入临时仓库树，
断言 `check.py` **失败**、命中正确的规则、覆盖**全部**应扫描的位置
（`src/`、`src/Desktop/qml/`、`tests/`、`tools/`、`scripts/`、`installer/`、`.github/`、CMake、MSBuild，
以及扫描根目录深处名为 `build`、`packages` 等的目录和以点开头的目录）
与**全部**应扫描的扩展名（`SCANNED_EXTENSIONS` 与 `include_extensions` 必须完全一致），
且排除项恰为固定的集合（`EXCLUDED_DIR_NAMES`、`EXCLUDED_OUTPUT_DIR_NAMES` 与 `EXCLUDED_PATHS`），
每条规则自身的 `only_extensions`、`ignore_case_extensions`、`allow_paths` 与 `allow_path_prefixes` 恰为 `RULE_SCOPES` 所固定的
（把某条规则收窄到 `.cs` 也会失败，而不只是删掉一个扫描的扩展名），带 `ignore_case_extensions` 的每条规则都有只有不分大小写的副本才能拦截的反例，
不在 `.csproj` 旁边的 `bin`、`obj` 照常扫描。
它还确认：`MORE_SAMPLES` 中的每一种写法都被拦截；形似而合法的写法不被误报（`LOOK_ALIKES`）；
按路径放行只对所列文件、所列规则生效；`BOUNDARY-ALLOW(<规则编号>): <理由>` 只豁免一条规则在一行上的一处命中，
且只在按原文登记后生效；扫描不完整时以退出码 `2` 失败，其中“没有扫描到任何文件”由一棵扫描根目录齐全、
只是没有可扫描文件的树单独验证；本文的规则表列出了 `rules.json` 的每一个条目。

“每种写法都有反例”由变异检查机械保证：自测在内存中逐一删除每条规则模式中的每个分支
（顶层的 `a|b|c`，以及任一分组内的分支，如 `(?:Nt|Zw)`），用删减后的规则扫描该规则的全部反例，
要求至少有一个反例因此不再被报告。某个分支没有任何反例依赖它时，自测失败并列出该分支。

```powershell
python tools/static-boundary-check/selftest.py       # 退出码 0 表示检查器确实会拦
python tools/static-boundary-check/selftest.py -v    # 逐条打印
```

`rules.json` 中每新增一条规则或一个 `variant` 条目（键写作 `编号/variant`），都必须在 `selftest.py` 的 `SAMPLES` 中配一个反例，
并在本文的规则表中列出，否则自测失败；为已有规则新增的每一种写法，都必须在 `MORE_SAMPLES` 中配一个只有它能拦截的反例，
否则变异检查失败。
该自测曾发现一处真实漏洞：`NET-003` 原本写作 `\bWebSocket\w*\b`，
前导的 `\b` 使 `ClientWebSocket`（.NET 实际的出站类型）完全漏过。

## 已知局限

本检查器逐行匹配正则表达式，不解析语言语法，因此无法覆盖所有写法。以下写法**不会**被发现，
只能由代码评审兜底：

- **跨行拆开的标识符或调用**：`process` 换行后再写 `.Kill()`、`Invoke-WebRequest` 用续行符拆开、
  `curl` 写在 here-string 或多行命令的中间、PowerShell 管道在 `|` 处换行（`Get-Process |` 的下一行才写
  `Select-Object StartTime`），或进程对象先存入变量、在另一行交给管道。`CAP-006` 只额外覆盖了库名写在 `DllImport(` 下一行的写法。
- **拼接或计算出的名字**：`"Read" + "ProcessMemory"`、`EntryPoint = Prefix + "Memory"`、`"wp" + "cap.dll"`、
  由变量给出的命令（`& $tool $url`、`Start-Process $tool`；编译型代码与安装程序中同样如此：`psi.FileName = tool`、
  Pascal 先把 `'{sys}\curl.exe'` 存入变量再 `Exec(Program, …)`，`NET-009/launchers` 只看启动接口之后的第一个字面量）、先存进变量再交给 QML 引擎的远程地址，
  以及经反射或 `GetProcAddress` 动态查找、名字不以整词出现在一行之内的调用。
- **标识符转义与别名**：C# 的 Unicode 转义标识符（`SendInput`）、在另一文件中以非 `const` 字段保存、
  随后传给 `NativeLibrary.Load` 的库名、为被禁类型另起的 `using` 别名。
- **未列出的 API**：规则只认识表中列出的名字。`NET-010` 只认表中所列网络模块的导入与所列函数的调用：
  Python 交给子进程的下载命令只在程序名是字面量时由 `NET-009/launchers` 发现（`subprocess.run(["curl", url])`），
  程序名来自变量、`sh -c` / `bash -c` 之后的下载命令，以及跨行写的 `__import__(` / `import_module(` 不会被发现；
  借道已放行模块的下载（导入 `generate` 后调用 `generate.http_get(url)`），以及表中未列出的模块都不会被发现。
  `NET-009/xml-loads` 只认 `Load`、`XmlReader.Create`、`XmlTextReader` 与 `XPathDocument`，`DataSet.ReadXml` 等其他接受地址的
  读取接口不在其内，地址来自变量时也不会被发现。`INJ-008` 只认以 `-M`、`-Fi` 开头的参数缩写与别名 `-FV`，
  单个字母的 `-F`（`-FileVersionInfo` 的最短缩写）不会被发现。`NET-009/launchers` 不认 C++ 的 `ShellExecute*`
  与 `QDesktopServices::openUrl`、跨行书写的 MSBuild `<Exec>`，也不认 CMake 的 `execute_process(COMMAND curl …)` /
  `add_custom_command(COMMAND curl …)`（CMake 只认 `file(DOWNLOAD|UPLOAD)`、`FetchContent` 与 `ExternalProject_Add`）；
  交给 `cmd /c` 或 `powershell -Command` 的下载命令只在与程序名写在同一行、且以字面量出现时才被发现，命令先存入变量
  （`Process.Start("cmd.exe", command)`）或拆到下一行的写法不会被发现。
- **不点名成员的读取**：`INJ-009` 只在成员名写在同一行上时生效。PowerShell 整体输出或序列化进程对象时会读取其全部属性
  （`Get-Process` 的默认表格输出读取 `CPU`，即 `TotalProcessorTime`；`Select-Object *`、`Format-List *`、`ConvertTo-Json`、
  `Export-Csv`），PowerShell 为进程对象附加的 `CPU`、`Path`、`Company`、`FileVersion` 等属性内部同样打开句柄，
  `Stop-Process`、`Wait-Process` 也打开进程句柄；这些写法都不会被发现。`AUT-001` 只认点号之后与属性模式中的 `Responding`，
  `Get-Process | Where-Object Responding` 这样的管道写法不会被发现。
- **只看名字、不看类型**：`INJ-008`、`INJ-009` 与 `AUT-001` 在属性模式与对象初始化器中按成员名匹配，
  本软件自己的类型若有名为 `StartTime`、`Handle`、`ExitCode` 等的成员，写进 `{ … }` 也会命中，需要改写或登记行内标记。
  `INJ-008` 与 `INJ-009` 的 PowerShell 管道写法以同一行上的进程来源（`Get-Process` 等）代替类型判断：一行中先取进程、
  后把其他对象交给管道时同样会命中。
- **注释与字符串**：规则同样作用于注释和字符串，所以散文提到被禁名字也会命中（需要登记的行内标记）；
  反过来，`NET-009/shell-commands` 只把 `#` 之后与引号之内的文字当作非命令，PowerShell 的 `<# … #>`
  块注释与 here-string 中位于行首的 `curl` 仍会被当作命令，`@{ curl = 1 }` 这样的哈希表键也会误报。
  `INJ-008` 与 `INJ-009` 的 PowerShell 管道写法同样不计 `#` 之后的文字，但引号之内照常计入（交给 `powershell -Command` 的字符串会被执行），
  `#` 写在进程来源之前的字符串中时则会漏检；`NET-010` 不计 `#` 之后与引号之内的文字，导入语句在行首、`;` 或 `:` 之后匹配，
  因此多行文档字符串中恰好以 `import requests` 开头（或在 `:` 之后写 `import requests`）的一行仍会命中。为不把注释中句末的句号当作成员访问，
  `INJ-008`、`INJ-009` 与 `AUT-001` 不认只在点号之后有空白的写法（`game. Kill()`），这样写的代码不会被发现。
