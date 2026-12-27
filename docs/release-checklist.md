# V1 发布验收清单 / V1 Release Checklist

当前安全与质量门禁及推送/合入/发布检查方式见
[安全与质量门禁](security-quality-gates.md)。下列历史验收表中的计数和 PASS 只对应表中版本，
不能替代当前输入的验证报告。

> 本文件是 V1 的**验收依据**，不是愿望清单。每一项都写明验证方法、本次验收的实际结果与证据位置。
> 未实际执行过的条目必须标注 `UNVERIFIED`，不得标注 `PASS`。
>
> 一次完整验收由下列命令组成：
>
> ```powershell
> pwsh -NoProfile -File scripts/verify.ps1                  # 边界 + 构建 + 全部测试 + 监听/载荷/许可证核对
> pwsh -NoProfile -File scripts/package.ps1 -Force -Verify  # 打包并从解包目录真的运行两个可执行文件
> python tools/static-boundary-check/check.py               # 静态硬边界
> python tools/static-boundary-check/selftest.py            # 检查器的反向自测
> ```
>
> 分支模型、测试包（`X.Y.Z-beta.N`）与正式发布各自的操作步骤见第 9 节。

## 0. 本次验收记录 / This run

| 项 | 值 |
|---|---|
| 验收日期 | 2026-09-04 |
| 配置 | Release / win-x64 |
| Collector 版本 | 见 `Directory.Build.props` 的 `<Version>`（ipc v1，schema 见 `--version --json`）；`package.ps1` 会核对两个可执行文件、`BUILD-METADATA.json` 与 `CHANGELOG.md` 顶部版本号是否一致 |
| Qt | 6.12.1 mingw_64（**示例**路径 `D:/APPS/Qt/6.12.1/mingw_64`，可用 `MR_QT_PREFIX` 覆盖，见 [build-and-package.md](build-and-package.md)） |
| 验收机器 | Windows 11，**无 Npcap、无 FFXIV 客户端** |
| .NET 用例 | **待重测**。上次完整验收的结果为 477 总数 / 474 通过 / 0 失败 / 3 跳过。Phase 5 加固后 `DiagnosticsLogHygieneTests` 不再含跳过项，并新增了看门狗与补发缓冲用例 |
| Qt/C++ 用例 | 11 总数 / 11 通过 / 0 失败 |
| `LIVE_CAPTURE_STATUS` | 本表不抄录该值：应读取产物 `BUILD-METADATA.json` 中的 `live_capture_status`，或运行 `--capture-doctor --json`，判据见 §7。2026-09-07 的实测值为 `VERIFIED_POP_TO_EXIT`，即弹窗与换区已验证；2026-10-05 起通关结算按内容识别，仅在一种副本上实测，该值不变 |
| `PUBLIC_DISTRIBUTION_READY` | 本表不抄录该值：由 `package.ps1` 按 §7 的前提计算，写入 `BUILD-METADATA.json`；不满足时，`public_distribution_blockers` 逐条说明原因 |
| 安装器 | `artifacts/MentorRecorder-<version>-setup.exe`（Inno Setup；self-contained；Npcap 官网下载） |
| 产物 | `artifacts/MentorRecorder-<version>-win-x64.zip`（本次实测 63,734,750 字节） |
| 产物 SHA256 | `46a4b5e863069958e460a7c060b92a4bfddbef0f02ab7503a880006edc0188d2` |
| `verify.ps1` | 退出码 0 |
| `package.ps1 -Force -Verify` | 退出码 0 |
| 静态边界检查 | 0 违规 / 278 个文件 |
| 边界检查器自测 | 53 个反向用例全部通过 |
| 运行结束后遗留进程 | 无；该结果不再依赖人工清理，见第 1 节第 28 项 |

**已无跳过用例。** 原先跳过的三个 `DiagnosticsLogHygieneTests` 用例（IPv4、SID、十六进制串）
随 `RotatingFileLogger.Sanitize` 在 Phase 5 加固中一并落实，详见第 6 节。

## 1. 验收表 / Acceptance table

图例：**PASS** 表示本次实际执行并通过；**PARTIAL** 表示部分成立，差异记录在备注中；
**UNVERIFIED** 表示本机不具备验证条件，须在真机上补充验证。

| # | 验收项 | 怎么验证 | 本次结果 | 证据 |
|---|---|---|---|---|
| 1 | Windows x64 能构建出两个可执行文件 | `pwsh -File scripts/build.ps1`（dotnet + CMake/Ninja/Qt） | **PASS** | `src/Collector/bin/x64/Release/net8.0-windows/win-x64/MentorRecorder.Collector.exe`、`build/src/Desktop/MentorRecorder.Desktop.exe` |
| 2 | 两个可执行文件都能启动 | `package.ps1 -Verify`：解包后运行 `--version`、`--capture-doctor --json`、`--screenshot` | **PASS** | 见第 2 节「打包验证」输出 |
| 3 | 没有 Npcap 时优雅降级（不崩溃、给指引） | `CaptureControllerTests.RefusesToStart_WithoutNpcap`、`ReportsUnavailable_WhenNpcapIsMissing`；`--capture-doctor` 退出码 1 并打印安装指引 | **PASS** | `artifacts/test-results/run-<UTC 时间>-<随机编号>/MentorRecorder.Collector.UnitTests.trx`；`LifecycleProcessTests.TheVersionAndDoctorModesRunWithoutOpeningAnythingAtAll` |
| 4 | 合成样本重放能产出 COMPLETED / LEFT_OR_ABANDONED / CANCELLED_BEFORE_ENTRY / INTERRUPTED / UNKNOWN | `ProtocolDecodedReplayTests`（14 个 decoded 测试样本 × 2）、`ReplayIntegrationTests`（10 个语义测试样本）、`StateMachineTests.EnteredDuty_FinalOutcomesRemainDistinct` | **PASS** | 两个 TRX；`tests/Fixtures/` |
| 5 | 同一份测试样本重放两次不重复计数 | `ProtocolDecodedReplayTests.ReplayingTheSameFixtureTwiceWritesNothingTheSecondTime`（14 组参数） | **PASS** | 集成 TRX；第二次 `RunsCreated = 0`、`EventsAppended = 0` |
| 6 | 成就基线可设置并影响进度 | `AchievementBaselineTests.UpdateAchievementBaseline_StoresGoalBaselineAndAudit`、`StatisticsAfterMutationTests.BaselineChange_RecomputesProgressAndRemaining`、`PipeServerTests.UpdateAchievementBaseline_IsServedAndIdempotent` | **PASS** | 两个 TRX |
| 7 | 仪表盘数字与固定数据集一致 | `StatisticsTests.Dashboard_*`（6 项）、`ReplayTests.Replay_ProducesTransitionsFinalRunDatabaseWritesAndStatistics` | **PASS** | 单元 TRX；期望值在测试中独立计算，不取自实现 |
| 8 | 按副本分组的次数统计 | `PipeServerTests.Statistics_AreServedForEveryTable`（`GetDungeonStats`）、`StatisticsTests.GroupedStats_KeepUnknownJobAndUseDutyFallback` | **PASS** | 两个 TRX |
| 9 | 各项比率（完成率 / 中途退出率 / 断线率）互不混淆 | `StatisticsTests.Dashboard_KeepsCompletionLeaveAndDisconnectSeparate`、`StatisticsAfterMutationTests.DisconnectedAndInterrupted_AreNeverFoldedIntoTheLeaveRate` | **PASS** | 单元 TRX |
| 10 | 未知职业单独分组，不丢弃 | `StatisticsTests.GroupedStats_KeepUnknownJobAndUseDutyFallback`、`ReferenceCatalogTests.DefaultJobCatalog_MapsKnownAndUnknownJobs` | **PASS** | 单元 TRX |
| 11 | 平均时长只统计有真实时长的记录 | `StatisticsAfterMutationTests.CancelledBeforeEntry_IsNeverAnAttemptAndItsShareIsNull`、`ReplayIntegrationTests.CancelledFixture_HasNoEntryTimeAndNoDuration`、`CompletedFixture_MeasuresDurationFromTheMonotonicReadings` | **PASS** | 两个 TRX |
| 12 | 手工订正产生可追溯的 revision 链 | `MutationTests`（33 项，含 `CorrectRun_KeepsTheOriginalValuesReachableThroughRevisionOne`、`RunRevisions_RefuseUpdateAndDelete`） | **PASS** | 单元 TRX |
| 13 | 软删除后从统计中排除，恢复后重新计入 | `StatisticsAfterMutationTests.SoftDeletedRun_LeavesEveryStatistic`、`RestoredRun_ReturnsToEveryStatistic`、`MutationTests.SoftDeleteThenRestore_KeepsTheWholeRevisionChain` | **PASS** | 单元 TRX |
| 14 | CSV / JSON 导出 | `ExportTests`（18 项，含 RFC 4180 转义、BOM、列顺序、公式注入防护、路径越界拒绝；备份与保留在 `BackupServiceTests`，10 项） | **PASS** | 单元 TRX |
| 15 | 图表能渲染 | ctest `MentorRecorderQmlLoad` / `QmlDetailPanel` / `QmlEditDialog` / `QmlBaselineDialog`（offscreen 截图） | **PASS** | `build/tests/Desktop.Tests/qml-*.png`；图表实现在 `src/Desktop/qml/charts/` |
| 16 | 高 DPI | `main.cpp` 设置 `HighDpiScaleFactorRoundingPolicy::PassThrough`；截图用例在 1280×800 下渲染通过 | **PARTIAL** | `src/Desktop/cpp/main.cpp` 中对 `QGuiApplication::setHighDpiScaleFactorRoundingPolicy` 的调用。**尚未**在缩放大于 100% 的真实显示器上人工核对；offscreen 截图恒为 1.0 倍。逐项步骤见第 8 节「高 DPI 人工核对」，该节待人工执行 |
| 17 | 命名管道 ACL 只授权当前用户 | `LifecyclePipeSecurityTests`（10 项）：从真实管道句柄读 DACL，断言只有一条 Allow 规则且身份是当前用户 SID；并断言 Everyone / Authenticated Users / NETWORK / ANONYMOUS / Users / INTERACTIVE 都不在其中；其余各项核对以管理员身份运行时的完整性标签、接受循环开始之前已就绪的管道实例的权限与释放，以及管道名只含用户 SID 的摘要 | **PASS** | 集成 TRX |
| 18 | 进程不监听任何端口 | `LifecycleProcessTests.AServingCollectorOwnsNoTcpEndpointAtAll`（真进程 + `netstat -ano`）；`verify.ps1` 第 6 步（`Get-NetTCPConnection -OwningProcess` + `netstat -ano`） | **PASS** | 集成 TRX；`verify.ps1` 输出「该进程没有任何 TCP 端点」 |
| 19 | 不出现任何被禁 API | `python tools/static-boundary-check/check.py`（`rules.json` 中的全部规则，扫描范围见第 3 节）＋ `selftest.py`（反向用例） | **PASS** | 见第 3 节；规则数、文件数与用例数以当次输出为准 |
| 20 | 协议档案不可用时 fail-closed（不解析、不记录） | `CaptureControllerTests.RefusesToStart_WhenTheProfileIsNotVerified`、`ProtocolDecodedReplayTests.ABuildMismatchWritesNoRunAndLeavesTheStateMachineUntouched`、`SoakBoundsTests.AFailClosedParserRefusesIndefinitelyWithoutGrowing` | **PASS** | 两个 TRX |
| 21 | 可追溯性：记录携带协议档案与事件摘要 | 档案侧：`CaptureIpcTests.VerifiedProfileFlowsFromCaptureThroughParserIntoLiveIpcAndStorage` 断言 `protocol_profile_id` / `game_build` / `capture_session_id`。事件侧：`run_events` 表有完整轨迹，`CrashRecoveryTests` 的跨进程用例直接读它 | **PASS** | 事件轨迹现已可读取：`GetRunEvents` 是契约中的一条只读消息，对应第 5 节缺口 G1，该缺口已关闭 |
| 22 | `BUILD-METADATA.json` 的状态字段与产物本身一致，不是手写的字面量 | `package.ps1` 从产物自己的 `--capture-doctor --json` 与 `--list-profiles --json` 读出 `live_capture_status` / `packaged_verified_profile_status`，并用 `*_source` 字段写明各自的来源（前者是二进制里的编译期常量，后者是对包内档案的真实检查）；`-Verify` 解包后再次查询并断言一致，`public_distribution_ready = true` 时另查是否记录了 `source_commit`、git 能否读出工作区状态、工作区是否干净、包内是否真有 VERIFIED 档案；`unpack_verified` 记录本次是否带 `-Verify`，未带时 `public_distribution_ready` 为 `false`，解包验证失败时记为 `true` 的压缩包、校验文件与元数据一并删除；源码状态在打包开始与写入元数据时各读一次，两次不一致即打包失败 | **PASS** | 打包产物中的 `BUILD-METADATA.json`；判据见 §7 |
| 23 | 崩溃后重启：已进入副本的未完结记录变 INTERRUPTED + 待复核（从未进本的记为 CANCELLED_BEFORE_ENTRY + 待复核），重启第二次不再变化 | `CrashRecoveryTests.ARunLeftUnfinishedByADeadProcessComesBackAsInterruptedAndPendingReview`（真进程 → 真进程） | **PASS** | 集成 TRX |
| 24 | 单实例：第二个 `--serve` 非零退出，第一个继续服务 | `LifecycleProcessTests.ASecondServeIsRefusedAndTheFirstKeepsServing` | **PASS** | 集成 TRX |
| 25 | 长时间运行不泄漏、计数自洽 | `SoakTests.AMixedStreamSustainedForTheWholeDurationLeavesEveryInvariantIntact`（默认 15 s，`MR_SOAK_MINUTES` 可延长） | **PASS** | 见第 4 节实测数字 |
| 26 | 诊断日志不写入敏感数据、按大小滚动 | `DiagnosticsLogHygieneTests`（29 项，**0 跳过**）：游戏程序路径 / profile 路径 / IPv4 / IPv6 / SID / 长十六进制串六类全部兜底脱敏，另有一项反向断言 12 位短哈希 id 不被误删 | **PASS** | 见第 6 节 |
| 27 | 发布包不含禁止内容、含齐全许可证材料 | `package.ps1` 的 `Assert-NoForbiddenPayload` + `Assert-RequiredContent`，打包目录与**解包目录**各查一次；另由 `Assert-DesktopExecutable` 在暂存前与解包后核对桌面端内嵌的应用程序清单，并拒绝以开发用 Collector 查找（`MR_DEV_COLLECTOR_DISCOVERY`）编译的程序与开发构建（`MR_DEV_BUILD`：带有开发口味标记，或缺少正式口味标记） | **PASS** | 见第 2 节 |
| 28 | 桌面端被强杀后不留孤儿 Collector | 桌面端固定以 `--serve --parent-pid <自身 pid>` 拉起子进程；`ParentProcessWatchdog` 用 `Process.GetProcessById` + `WaitForExitAsync`（**进程存在性检查，非 `OpenProcess`**）等父进程结束，随后走与 Ctrl+C 完全相同的停止路径，10 秒硬退出兜底。`LifecycleProcessTests` 的两项孤儿用例（真进程：杀掉替身父进程后断言 Collector 15 s 内退出、退出码 0、`integrity_check = ok`、无残留未关闭的抓包会话）、`WatchdogTests`（11 项，含父进程身份核对与夏令时回拨；`--parent-pid` / `--parent-start-time` 的解析在 `CommandLineOptionsTests`）、Qt `LifecycleTests::theCollectorIsAlwaysToldOurProcessIdSoItCannotBeOrphaned` | **PASS** | 集成 TRX；ctest |
| 29 | 已发布的 CHANGELOG 段落在打 tag 之后不被改写 | `package.ps1` 的 `Assert-ReleasedChangelogSectionsUnchanged`：对每个 `vX.Y.Z` 或 `vX.Y.Z-beta.N` tag，把工作区 `CHANGELOG.md` 里的同名段落与 `git show <tag>:CHANGELOG.md` 的同名段落比较，标题行（含日期）与正文逐字一致；段落被删除或标题被改名同样算作改动，任一不符即打包失败。tag 中没有同名段落的旧流程先行版无可保护，跳过。`scripts/released-versions.txt` 中没有 tag 的版本同样受保护：清单建立时已列出的版本按 `scripts/released-changelog-sections.txt` 中冻结的段落指纹（2026-12-03 的文字，SHA-256；`none` 表示当时没有自己的段落）核对，该文件不得增改删任何一行，缺失或格式错误即打包失败；此后追加的版本与记录的打包提交比较，记为 `+dirty`、`unknown` 或提交不在本仓库时，与最早写入该段落标题的提交比较（[build-and-package.md](build-and-package.md) §2）。新的变更只能写进 `[Unreleased]` 或下一个版本 | **PASS** | 打包脚本；缘由见内部工作文档 `reviews/2026-09-08/fix-status.md` 第 H-9 条，该文档不随仓库分发 |
| 30 | 软件内下载并安装更新：下载、核对、Windows 的管理员批准提示、本软件退出、安装程序完成更新 | 自动化（不联网）：`UpdateChecksumTests`、`UpdateDownloadServiceTests`、`UpdateDownloadFailureTests`、`UpdateDownloadDiskTests` 与集成测试 `UpdateDownloadIpcTests` 都使用替身传输层；ctest `MentorRecorderUpdateDownload`、`MentorRecorderUpdateInstall`、`MentorRecorderInstallerHold` 与 `MentorRecorderQmlUpdateDownload_*`，模拟后端从不启动安装程序。真机：在装有旧版本的机器上，待新版本的安装程序及其 `.sha256` 按第 2 节发布后，点「下载安装包」，确认下载进度持续更新、「取消」后数据目录 `updates\` 中不留 `.part`；再次下载至「立即安装」，确认安装程序被持有期间 Windows 仍弹出管理员批准提示、安装程序的向导仍能出现；批准提示显示期间，`updates\` 中的安装程序不能被删除或改名；选「否」时本软件继续运行并说明原因，此后该文件可以删除；选「是」时本软件退出、采集服务正常停止、安装程序的向导完成更新；新版本下次启动后 `updates\` 中不再留有已用过的安装程序 | **UNVERIFIED** | 自动化部分见 TRX 与 ctest；真机部分待执行 |

**真机验收须补充的条目**：第 16 项（高 DPI 实机缩放）、第 30 项（软件内下载并安装更新），以及全部与真实抓包相关的行为。
验收机器既没有 Npcap，也没有安装游戏客户端，相关流程见
[live-validation-guide.md](live-validation-guide.md)。

## 2. 打包验证 / Package verification

```powershell
pwsh -NoProfile -File scripts/package.ps1 -Force -Verify
```

`-Verify` 将 zip 解压到一个**临时目录**，再**从解包目录**运行两个可执行文件。
只存在于工作区的依赖，例如 `PATH` 上的 Qt 与构建树中遗留的文件，会在这一步暴露，
而不会遗留到用户机器上才暴露。

该步骤依次断言：

1. 解包目录同样通过 `Assert-NoForbiddenPayload` 与 `Assert-RequiredContent` 等内容断言，
   解包出的桌面端可执行文件再通过一次 `Assert-DesktopExecutable`（内嵌应用程序清单为 `asInvoker`、
   声明长路径与 Windows 10/11，不是以 `MR_DEV_COLLECTOR_DISCOVERY` 编译的程序，且带有正式构建而非开发构建的口味标记）；
2. `MentorRecorder.Collector.exe --version` 退出码为 0，输出为版本横幅；
3. `MentorRecorder.Collector.exe --capture-doctor --json` 退出码为 0 或 1（验收机器无 Npcap、无游戏客户端时，1 是**正确结果**），
   且其报出的 `live_capture_status` 为 `VERIFIED_POP_TO_EXIT` 并与 `BUILD-METADATA.json` 中的记录一致，
   `boundary.monitor_type = WinPCap`，`boundary.injected_hook_enabled = false`；
4. `MentorRecorder.Desktop.exe --screenshot`（`QT_QPA_PLATFORM=offscreen`）退出码为 0，
   并产出一张大于 4 KiB 的 PNG。该步骤同时证明 Qt 运行时、QML 模块与 offscreen 平台插件均已齐备；
   截图期间出现 QML / JavaScript 运行时警告时退出码为 10，本步随之失败；
5. `MentorRecorder.Desktop.exe --speech-selftest <静音 WAV>` 退出码为 0，证明多媒体运行时齐备；
   退出码 6 表示该机器没有音频输出设备，与产物无关，同样接受；
6. 上述命令执行完毕后再检查一次禁止内容，确认运行过程本身没有向产物写入数据库或日志。

本次实测输出：

```
== 必需内容核对 / Required content assertions
  必需文件齐全（11 项）。

== 解包验证 / Unpack and run
  解包目录: C:\Users\...\Temp\mr-pkg-verify-<guid>\MentorRecorder-<version>-win-x64
  必需文件齐全（11 项）。
  [ok] collector-version (exit 0)
       MentorRecorder.Collector <version> (ipc v1)
  [ok] collector-doctor (exit 1)
       live_capture_status=<产物自己报的值> monitor_type=WinPCap injected_hook=False
  [ok] desktop-screenshot (exit 0)
  [ok] 截图 104788 字节
  解包验证通过：运行时依赖完整。
```

`collector-doctor` 的退出码 1 是**正确结果**：验收机器没有 Npcap，也没有游戏客户端，
`--capture-doctor` 按约定以退出码 1 表示当前机器无法启动抓包，而非表示该命令自身失败。

### 发布包必须包含 / must contain

`MentorRecorder.Collector.exe`、`MentorRecorder.Desktop.exe`、`Qt6Multimedia.dll`、
`multimedia/windowsmediaplugin.dll`、`LICENSE`、
`THIRD_PARTY_NOTICES.md`、`README.md`、`README.zh-TW.md`、`README.en.md`、`README.ja.md`、`CHANGELOG.md`、
`SOURCE_CODE.md`、`BUILD-METADATA.json`、`SHA256SUMS.txt`、`docs/`（含 `privacy-boundary.md`、`third-party-licenses.md`、本文件）。主程序目录不含 `ocr/`。

### 发布页必须附带 / release assets

正式版与先行版都附带 `MentorRecorder-<版本>-ocr-win-x64.zip` 及同名 `.sha256`，名称与元数据的 `ocr_component` 一致。
检查组件根目录为 `ocr/`，包含 `OCR-DEPENDENCIES.json` 和许可证。校验全部文件并进行本机识别。
在无组件的隔离环境确认基础包能启动，导入截图后再按提示验证下载、镜像及离线 ZIP 导入。

公开正式版从 `MentorRecorder-<版本>-win-x64-updates\` 同时上传 `UPDATE-METADATA.json` 与 `BUILD-METADATA.json`。
核对前者含实际版本及完整策略。全区发布时两份文件应完全相同，定向发布时后者只含最近全区版的 `version`。
**勿将包内的 `BUILD-METADATA.json` 直接上传到正式版发布页**，否则跳过过渡版本的旧客户端会把定向更新当作全区更新。
上传后分别核对 `releases/latest/download/` 下两个入口的实际响应和 SHA-256（[privacy-boundary.md](privacy-boundary.md) §8.4）。

安装程序必须以 `MentorRecorder-<版本>-setup.exe` 为名，上传到标签为 `v<版本>` 的发布页：
「下载安装包」由采集服务下载，「在浏览器中下载」由浏览器下载，两者使用的地址都是
`releases/download/v<版本>/MentorRecorder-<版本>-setup.exe`
（[privacy-boundary.md](privacy-boundary.md) §8.4、§8.6）。名称或标签不符时，两者都只会得到"未找到"。

安装程序的校验和必须以 `MentorRecorder-<版本>-setup.exe.sha256` 为名上传到同一标签下（`package.ps1` 生成的原文件，
64 位十六进制、两个空格与文件名）。软件内下载先读取它，缺失或内容不是校验值时不下载安装程序，
只提示用户重试或改用浏览器下载；不会保留一个没有经过核对的安装程序。

### 发布包必须不包含 / must not contain

| 类别 | 模式 | 理由 |
|---|---|---|
| 注入载荷 | `deucalion*` | [privacy-boundary.md](privacy-boundary.md) §3 |
| 专有 Oodle 库 | `oo2net*.dll` | §4，不分发 RAD 的专有组件 |
| pcap 运行时 | `wpcap.dll` / `Packet.dll` / `*npcap*` | §2 第 14 条，不内置不分发 Npcap |
| 游戏文件 | `ffxiv.exe` / `ffxiv_dx11.exe`（按完整文件名匹配，其他以 `ffxiv` 开头的文件名不在此列） | §7 |
| 原始抓包 | `*.pcap` / `*.pcapng` | §5 |
| 用户数据 | `*.db` / `*.db-wal` / `*.db-shm` / `*.sqlite` / `*.sqlite3`（按扩展名匹配） | 属于他人的游玩记录 |
| 诊断日志 | `*.log` | 属于他人机器的诊断数据 |
| 测试产物 | `*.trx` | 出现即说明测试输出漏入 staging 目录 |
| 调试符号 | `*.pdb` | 可移植 PDB 按路径段存储源码路径，会把维护者本机的绝对路径（含用户名与仓库名）随包发出去。Release 构建改为 `DebugType=embedded` + `PathMap`，符号内嵌在程序集里、路径重写成 `/_/`，崩溃堆栈仍带文件名与行号 |
| 合成协议档案 | `protocol-profiles/synthetic/**` | 编造的 opcode 绝不能出现在实机档案选择器里 |

另有一条不按文件名、而按**内容**判定的检查 `Assert-NoLocalPathLeak`：以 UTF-8 与 UTF-16LE
两种编码扫描产物中是否出现仓库根路径，命中即判定失败。`.md`、`.txt`、`.json` 三类文件跳过该检查，
因为文档中出现源码树路径属于正常情形。该检查在打包阶段与 `-Verify` 解包之后各执行一次。

## 3. 硬边界 / Hard boundary

```
python tools/static-boundary-check/check.py
<N> allow marker(s) honoured:
  <文件>:<行号>: [<规则编号>] <理由> (lifted 1 hit: '<命中原文>')
OK: no boundary violation. <N> file(s) scanned under src, tests, tools, scripts,
    installer, .github, CMakeLists.txt, Directory.Build.props, Directory.Build.targets,
    MentorRecorder.sln.

python tools/static-boundary-check/selftest.py
OK: <N> self-test case(s) passed; the checker rejects what it must.
```

文件数、标记数与自测用例数随仓库变化，以当次输出为准。

`check.py` 只有在**完整**扫描之后才报告通过：候选文件无法读取、扫描范围内的条目缺失、
遇到目录链接、一次没有扫描到任何文件，或例外标记登记不符时，都以退出码 `2` 失败，而不是报告通过。
扫描范围包括随发布分发、以管理员身份运行的安装脚本（`installer/`）与 CI 工作流（`.github/`）；
扫描的扩展名集合固定在 `rules.json` 中，由自测核对。

例外标记写作 `BOUNDARY-ALLOW(<规则编号>): <理由>`，只豁免所在这一行上那一条规则的一处命中，
且必须在 `rules.json` 的 `allow_markers` 中按“文件 + 规则编号 + 命中原文”登记后才生效；
该行上同一规则出现第二处命中，或命中换成其他写法时，标记不生效，检查以退出码 `2` 失败。
每次运行都在输出末尾列出全部生效的标记、理由与被豁免的命中原文，供评审逐一核查。
细则见 [`tools/static-boundary-check/README.md`](../tools/static-boundary-check/README.md)。

`selftest.py` 是**反向**测试。仅凭 `check.py` 通过，无法证明检查器有效：一个永不匹配的
检查器同样会通过。自测将每一条被禁止的标识符植入临时仓库树，要求检查器报告失败、
命中正确的规则，并覆盖全部应当扫描的位置（`src/`、`src/Desktop/qml/`、`tests/`、`tools/`、
`scripts/`、`installer/`、`.github/`、CMake、MSBuild）与全部应当扫描的扩展名；同时确认例外标记
只豁免所写的一条规则在一行上的一处命中，且只在登记后生效，扫描不完整时以退出码 `2` 失败。
自测还逐一删除每条规则模式中的每个分支，要求至少有一个反例因此不再被报告，
从而保证每一种写法都有反例覆盖。

该自测已发现过一处真实缺陷：`NET-003` 原为 `\bWebSocket\w*\b`，前导的 `\b` 使
`ClientWebSocket`（.NET 实际的出站 WebSocket 类型）整体漏检。当前规则为 `WebSocket\w*`。

规范点名的 15 个标识符逐个配有反向用例：`ReadProcessMemory`、`WriteProcessMemory`、
`VirtualAllocEx`、`CreateRemoteThread`、`SetWindowsHookEx`、`pcap_sendpacket`、
`pcap_inject`、`NetworkMonitorType.RawSocket`、`UseDeucalion = true`、`HttpListener`、
`TcpListener`、`QTcpServer`、`QHttpServer`、`QNetworkAccessManager`、`WebSocket`。

## 4. 长稳测试实测 / Soak results

`SoakTests`（`Category=Soak`）默认运行 15 s，上限 90 s；设置 `MR_SOAK_MINUTES=60` 可运行一小时。
本次实测数据如下：

| 指标 | 实测值 | 阈值 |
|---|---|---|
| 推送速率 | 10,000 msg/s | ≥ 5,000 msg/s |
| 推送总量 | 157,428 条 / 15.7 s | — |
| 20k 突发次数 | 6 | ≥ 1 |
| 完整导随记录 | 7 条，全部 COMPLETED | 与驱动的周期数相等 |
| 队列恒等式 | 143,119 = 34,850 + 108,269（decoded = accepted + dropped） | 必须严格相等 |
| 帧解码错误 | 14,309（畸形长度，未进入队列） | 单独计数，不混入丢弃 |
| 解析成功 / 失败 / 重复 | 6,970 / 27,880 / 3,452 | 重复必须 > 0 |
| 工作集增长 | 33.5 MiB | < 50 MiB |
| 数据库增长 | 4.25 MB | 只随真实记录增长 |
| `parser_errors` 行数 | 1,000（封顶） | ≤ 1,000 |
| 解析错误环 | 100（封顶，`SoakBoundsTests` 单独验证） | ≤ 100 |
| `GetDashboardStats` 耗时 | 8.5 ms | < 200 ms |
| 最终状态 | 状态机 Completed → Idle，会话行已关闭 | 必须是终态 |

## 5. 已知缺口 / Known gaps

| # | 缺口 | 影响 | 建议 |
|---|---|---|---|
| ~~G1~~ | ~~v1 契约没有 `GetRunEvents`，事件轨迹只在数据库里~~ | **已关闭**：`GetRunEvents` 是一条正式的只读消息（`$defs/MessageType`，见 [architecture.md](architecture.md) §3.1） | 补记见 [`../contracts/CHANGELOG.md`](../contracts/CHANGELOG.md) |
| ~~G2~~ | ~~崩溃恢复事件到不了进程外订阅者~~ | **已关闭**（Phase 5） | `LiveEventBus` 保留最近 64 条事件并在每个新订阅建立时先补发；`Publish` 不再因无订阅者提前返回。`CrashRecoveryTests.ARecoveredRunReachesAClientThatSubscribesAfterStartup` 已改为进程外断言 |
| ~~G3~~ | ~~`RotatingFileLogger.Sanitize` 只脱敏用户 profile 路径~~ | **已关闭**（Phase 5） | 现覆盖 profile 路径 / SID / IPv6 / IPv4 / ≥16 位十六进制串；见第 6 节 |
| ~~G4~~ | ~~Collector 的中文错误信息在**重定向**时按系统代码页编码~~ | **已关闭**（Phase 5） | `Program.Main` 开头统一设 `Console.OutputEncoding = UTF8Encoding(false)`（无 BOM，同时覆盖 stderr），无控制台时回退到直接重建 `Out`/`Error`。集成测试随之改为按 UTF-8 读取，不再直接依赖 `System.Text.Encoding.CodePages`（该包仍经 PacketDotNet 传递引入，见 third-party-licenses.md §2.1） |
| G5 | 高 DPI 只在 offscreen 1.0 倍下验证过 | 真实缩放下的布局未知 | 按第 8 节在 125 / 150 / 175 % 三档下人工核对六个页面与四个对话框，**待人工执行** |
| G6 | Qt 桌面端用例对机器负载敏感 | 紧接长稳测试执行时会出现假失败 | `test.ps1` 已在 .NET 与 ctest 之间加入 `-SettleSeconds`（默认 5 s），并等待 MentorRecorder 进程退出 |
| ~~G7~~ | ~~桌面端以 `--backend ipc` 启动时会把 Collector 作为子进程拉起，**桌面端退出后该子进程仍然存活**~~ | **已关闭**（Phase 5）。原先的影响是留下一个持有单实例租约的孤儿进程，使进程级测试与监听核对全部无法进行 | 子进程现在固定收到 `--parent-pid <桌面端 pid>` 并自行监视该进程，桌面端消失（含被强制结束）后即走与 Ctrl+C 相同的停止流程；验收前手动 `Stop-Process` 清理孤儿进程不再是前置条件。见第 1 节第 28 项 |
| G8 | 长稳测试的阈值（5000 msg/s、50 MiB、200 ms）是绝对值 | 在负载很高或降频的机器上可能假失败 | 这是长稳测试固有的取舍。本次实测留有余量（10,000 msg/s、33.5 MiB、8.5 ms）；在明显更慢的机器上，应先核对实测数字再判断是否为真实回归。**同一敏感性同样影响状态机断言**：`dotnet test MentorRecorder.sln` 并行运行单元与集成两个程序集，负载较高时 `RunStateBeforeStop` 偶尔读到 `Idle` 而非 `Completed`，出现比例约 1/2；单独运行 `--filter FullyQualifiedName~SoakTests` 或只运行集成程序集时稳定通过，各 3/3。Phase 5 加固期间的 A/B 对比表明该抖动与补发缓冲无关：临时恢复 `LiveEventBus.Publish` 的“无订阅者即返回”行为后，抖动仍然出现，4 次中 2 次 |

## 6. 诊断日志脱敏 / Log hygiene

[privacy-boundary.md](privacy-boundary.md) §5 与 [capture-diagnostics.md](capture-diagnostics.md) §8
规定诊断日志**绝不写入**以下内容：原始字节、十六进制转储、IP、MAC、SID、其他用户的路径。

**六类数据现已全部由代码兜底脱敏**，不再依赖调用方自行回避：

| 类别 | 匹配 | 替换为 |
|---|---|---|
| 游戏主程序路径（盘符或 UNC 路径，以 `game\ffxiv_dx11.exe` 结尾） | 完整路径 | `[game-dir]` |
| 任意用户的 profile 路径 | `[A-Za-z]:\Users\<name>` | `%USERPROFILE%` |
| Windows SID | `S-1-<n>-<n>…` | `[sid]` |
| IPv6 字面量 | 完整八段式与各种 `::` 压缩式 | `[ip6]` |
| IPv4 字面量 | 点分四段 | `[ip]` |
| 十六进制串 | 连续 **16 位及以上** | `[hex]` |

六类替换按表中顺序执行，匹配范围宽的先执行；脱敏有疑义时选择**宁可多删**：
损失部分上下文是可接受的代价，而留下一个地址是事故。

十六进制串的门槛取 16 位而非 8 位，是一项**刻意的取舍**。本构建将 SHA-256 的短前缀
用作非身份化 id：适配器指纹为 12 位（`SanitizedDiagnosticsReport.AdapterFingerprintLength`），
UUID 的分段更短。将这些短串一并删除不会额外隐藏任何秘密，却会使日志无法区分两张网卡、
两个会话，从而失去日志本身的用途。

原先标记为 **Skip** 的三个用例（IPv4、SID、十六进制串，
现为 `AForbiddenValueIsNeverWrittenInClear` 的三行数据）
**未经修改**即已通过。此外新增两项：
`AnIPv6AddressIsNeverWrittenInClearInEitherForm` 覆盖完整式与 `::` 压缩式，
两种形态各包含单独出现与嵌在句子中两种写法；
`TheShortHashPrefixesUsedAsIdentifiersSurviveTheRedaction` 反向断言 12 位指纹与
UUID 原样保留。`DiagnosticsLogHygieneTests` 现共 29 项，**0 跳过**。

其余约束仍然成立：异常只记录类型与消息，不记录堆栈；每行是一个带固定信封的 JSON 对象；
诊断所需的计数字段照常放行；日志按大小滚动，最多 5 个文件，每个 2 MiB；
写日志失败绝不导致进程崩溃。

## 7. 分发闸门 / Distribution gate

**本节不记录状态字段的取值。** `PUBLIC_DISTRIBUTION_READY` 与 `LIVE_CAPTURE_STATUS`
曾以字面量形式抄写在本节，导致同一仓库中出现过三份互相矛盾的说法，
并出现过 `source_worktree_dirty: true` 而 `public_distribution_ready: true` 的产物。
现在两者只写在产物自身的 `BUILD-METADATA.json` 中，且各带一个 `*_source` 字段说明其**来源**。
这些字段并非全部为实测值，一律称作“实测”会使本节重新变成无法判断真伪的自述（评审 2 M-A）。
取值按下列方式读取：

```powershell
Get-Content <解包目录>\BUILD-METADATA.json | ConvertFrom-Json |
  Select-Object live_capture_status, packaged_verified_profile_status,
                source_protocol_profile_status, unpack_verified, public_distribution_ready,
                public_distribution_blockers, source_commit, source_worktree_dirty
```

`scripts/package.ps1` 按下表计算这几个字段：

| 字段 | 来源 |
|---|---|
| `live_capture_status` | **编译期常量**。在暂存目录中运行该产物自身的 `--capture-doctor --json`（`MR_DATA_DIR` 指向临时目录，探测不会向产物写入数据库或日志），读回编译进 `CaptureDiagnostics` 的声明。该字段证明元数据与这份二进制同源，**不**表示对这份产物做过实时抓包测量；`live_capture_status_source` 如实写明这一点 |
| `packaged_verified_profile_status` | 该产物自身的 `--list-profiles --json`，取 `status == VERIFIED && usable` 的 `profile_id`，格式为 `VERIFIED (id1, id2)`；一份都没有时取 `NONE`。这一条是对**包内档案文件**的真实检查，记录在 `packaged_verified_profile_status_source` |
| `source_protocol_profile_status` | [`../protocol-profiles/README.md`](../protocol-profiles/README.md) 顶部的 `PROTOCOL_PROFILE_STATUS = <状态>` 标记 |
| `unpack_verified` | 本次是否带 `-Verify` 运行。解包运行在写出元数据之后进行，失败时整次打包失败，`unpack_verified_source` 如实写明这一点；失败时此前写出、记为 `true` 的压缩包、它的 `.sha256` 与暂存目录中的 `BUILD-METADATA.json` 随之删除 |
| `public_distribution_ready` | **计算值**，下列前提全部满足才为 `true`；`public_distribution_ready_source` 列出参与计算的五类输入：编译期常量、包内档案、git 工作区状态、`-SkipVerify` 与 `-Verify`。另有两类输入不在该字符串中：预验证 `verify.ps1` 返回的结果是否完整（第 8 条），以及版本号是否为先行版（由 `prerelease` 字段给出） |
| `public_distribution_blockers` | 未满足的前提，逐条列出；全部满足时为空数组 |

`public_distribution_ready` 的前提如下，任何一条不成立即不得公开分发：

1. 产物自身的 `--capture-doctor` 报告 `public_distribution_ready = true`（**编译期常量**）；
2. `live_capture_status == VERIFIED_POP_TO_EXIT`（**编译期常量**）；
3. 包内**至少有一份** `VERIFIED` 且可用的协议档案。否则按 fail-closed 规则，
   安装后的版本不会自动产生任何记录，只能手工补录；
4. git 能够给出源码提交号（`source_commit`）并读出工作区状态，且源码工作区**干净**
   （`source_worktree_dirty = false`）。该条落实的是
   GPL-3.0-or-later 的分发义务：本项目链接 GPLv3 的 Machina.FFXIV 与 Qt Graphs
   （见 [third-party-licenses.md](third-party-licenses.md)），任何对外分发都必须同时提供
   **与该二进制完全对应的**完整源码。工作区处于 dirty 状态时，产物按定义不满足对应源码的要求。
   找不到 git、目录不是仓库、git 因所有权不符（dubious ownership）拒绝该仓库或命令失败时，
   `git status` 什么也不输出，这种情况**不**被当作工作区干净：`source_commit` 与
   `source_worktree_dirty` 记为 `null`，阻断原因中写明 git 未能回答。
   产物随包附带 `SOURCE_CODE.md` 与 `BUILD-METADATA.json` 中的 `source_commit`；
5. 未使用 `-SkipVerify` 跳过验证关卡；
6. 版本号不带先行版后缀。`X.Y.Z-beta.N` 的测试包按定义不作为正式发布分发（第 9.2 节），
   打包本身照常成功；
7. 带 `-Verify` 打包（`unpack_verified = true`），即产物解包后实际运行过两个可执行文件。
   未带 `-Verify` 时阻断原因写明「未按 -Verify 解包并运行产物（unpack_verified=false）」；
8. 预验证 `verify.ps1` 全部通过并返回完整结果（`verification_complete`）。任何关卡被跳过（含 `tools/` 下有任何一项
   Python 自测被跳过，以及构建目录中未部署离线 OCR），或没有返回结果时，阻断原因写明「预验证只完成部分验证或未返回完整结果（verification_complete=false）」；
   已使用 `-SkipVerify` 时只按第 5 条记录（见 [build-and-package.md](build-and-package.md) §4.4）。

> 第 1、2 条是二进制中的声明，只要源码未改动即恒为真，因此并**不**构成这道闸门的实际约束力；
> 真正可能与事实不符、也真正起到阻断作用的是第 3 至 8 条。
> 阻断原因 `public_distribution_blockers` 与控制台输出对前两条均标注「编译期常量」。

源码状态在运行 `verify.ps1` 与 `build.ps1` 之前读取一次，写入 `BUILD-METADATA.json` 时再读一次。
提交号、是否有未提交改动或 git 能否回答，任一项不同即打包失败（「源码在打包过程中发生了变化…」），
不写出可能与源码不对应的元数据。

`package.ps1 -Verify` 会**再次核对**这份声明：解包之后再次查询产物本身，
`live_capture_status` 与 `packaged_verified_profile_status` 必须与元数据中的记录一致。
前者的比对证明元数据与解包出来的可执行文件出自同一次构建，即两处记录的同一个常量一致，
**不**证明抓包经过实测。若元数据声称 `public_distribution_ready = true`，
而下列任一情况成立，**打包直接失败**：元数据记录的工作区为 dirty、元数据没有记录 `source_commit`、
此时 git 无法读出工作区状态、打包之后工作区又出现了未提交改动、包内没有 VERIFIED 档案，
或 `live_capture_status` 不符。与事实不符的产物无法通过这道闸门。

## 8. 高 DPI 人工核对 / High-DPI manual pass

> **状态：待人工执行（UNVERIFIED）。** 本节无法在自动化验收中完成：offscreen 截图
> 恒为 1.0 倍缩放，在 `QT_QPA_PLATFORM=offscreen` 下，Windows 的 DPI 缩放不参与渲染。
> 因此，第 1 节第 16 项与第 5 节 G5 目前仅有策略代码正确这一半证据。
> 判定 PASS 之前，必须在**真实显示器**上按下列条目逐项核对，并将结果回填至第 16 项与 G5。

代码侧已经成立、无须重测的部分：`src/Desktop/cpp/main.cpp` 在创建应用对象之前设置
`Qt::HighDpiScaleFactorRoundingPolicy::PassThrough`；其前的界面缩放分支仅在用户设置了非 100 的
界面缩放，且 `QT_SCALE_FACTOR` 未被外部指定时才写入该变量。
待确认的是**布局在放大后是否仍能正常显示和操作**。

### 8.1 怎么跑

对 **125% / 150% / 175%** 三档各执行一遍。两条路径都需覆盖，二者依赖的机制不同：

| 路径 | 怎么设置 | 覆盖的是 |
|---|---|---|
| 系统 DPI | Windows 设置 → 系统 → 显示 → 缩放，改完**注销再登录** | `PassThrough` 与 Qt 的 devicePixelRatio |
| 应用内界面缩放 | 设置页的界面缩放，改完**重启桌面端** | `QT_SCALE_FACTOR` 那条分支 |

每一档均从 **1100×720**（当前布局的目标下限）开始核对，再切换到最大化状态核对一遍。
两条路径不得同时修改，否则出现问题时无法判定由哪一种机制引起。

### 8.2 逐页核对（六页）

| 页面 | 必须确认 |
|---|---|
| 仪表盘 `DashboardPage` | 指标卡片不换行成孤行、数字不被截断、图表坐标轴标签不重叠 |
| 副本 `DungeonsPage` | 表格列宽不被过度压缩、表头与内容仍对齐、横向滚动条该出现时出现 |
| 职业 `JobsPage` | 分组标签与“未知职业”分桶均完整可见 |
| 历史 `HistoryPage` | 分页控件不被挤出视口、行高一致、详情面板能完整展开 |
| 抓包 `CapturePage` | 五个标记按钮全部可见且可点（不被裁掉第五个）、状态文案不省略、SHA-256 与路径那一栏仍是等宽且不溢出 |
| 设置 `SettingsPage` | 界面缩放控件自身在放大后仍可操作，否则用户将被锁定在无法改回的缩放档位上 |

### 8.3 逐对话框核对（四个）

`BaselineDialog`、`DisclosureDialog`、`EditRunDialog`、`ReflectionDialog`：

- 对话框整体不超出屏幕，标题栏与按钮行均位于可视区内；
- 确认与取消按钮始终可达，不被内容挤出视口，该条在放大后最容易失效；
- 内容超长时由对话框内部滚动，而不是将按钮推出视口；
- 键盘 Tab 键可依次访问所有控件，焦点环清晰可见。

### 8.4 判定

- 全部无异常：第 1 节第 16 项改为 **PASS**，第 5 节 G5 关闭，并在本节记录实测机器、
  分辨率与三档缩放的截图路径。
- 出现布局异常：记录页面或对话框、缩放档位与具体现象，修改 `src/Desktop/qml/Theme.qml`
  与对应页面后重新执行本节。**在此之前，第 16 项必须保持 PARTIAL，不得标注 PASS。**

## 9. 分支模型与版本号 / Branches and versions

本节规定测试包与正式发布如何区分，以及各自的操作步骤。它的由来是 1.2.2、1.2.3、1.2.4 与
1.3.0：这四个发布号都被本机测试包占用，从未单独发布，最终只能在 1.3.1 的段落中补记一句
说明。

### 9.1 两条长期分支

| 分支 | 内容 | 规则 |
|---|---|---|
| `main` | 只包含已发布的提交 | 每个发布提交都带一个 `vX.Y.Z` tag；不在其上直接开发 |
| `dev` | 集成分支 | 功能分支与工作树（worktree）合入此处；测试包从此处切出 |

功能分支与工作区一律以 `dev` 为基线，并合回 `dev`；Pull Request 的目标分支是 `dev`
（见 [CONTRIBUTING.md](../CONTRIBUTING.md)）。CI 对 `main` 与 `dev` 的推送、以及以二者为
目标的 Pull Request 执行同一道 `scripts/verify.ps1` 关卡。

### 9.2 测试包用先行版号

交给使用者试用的构建一律是 `X.Y.Z-beta.N`，其中 `X.Y.Z` 是它将要成为的那个发布号，
`N` 从 1 开始，只有公开发布后才递增。这样的构建：

- 可以作为 GitHub 的**预发布**（pre-release）发布，tag 形如 `vX.Y.Z-beta.N`，打在 `dev` 上；
- **绝不**标记为 latest。新旧更新入口都从 `releases/latest/download/` 读取，GitHub 的 latest 会跳过预发布；
- `BUILD-METADATA.json` 中 `version` 为完整版本号、`prerelease` 为 `true`，
  `public_distribution_ready` 恒为 `false`（第 7 节）。

正式版本号只能在完整验证的发布提交上打包（`Get-UnsuffixedVersionRefusal`）。发布提交的标题须为
`chore(release): X.Y.Z`，且写入或改动 `CHANGELOG.md` 中该版本的 `## [X.Y.Z]` 段落。
同标题的空提交不算。历史同名提交只供追溯。`-AllowUnsuffixedVersion` 只用于有意的例外，绝不用于测试包。

**已发布的版本号绝不复用，先行版也一样。** 已安装旧包的机器比较版本号时认为两份同号的包相同，永远不会被引到重打的那一份上
（1.10.0-beta.2、1.9.1-beta.3、1.9.1-beta.4 与 1.9.1 都曾以同一版本号重打）。撤回的 `beta.N` 之后用 `beta.N+1`，不在原号上重新打包、
重新发布或移动 tag。打包脚本在版本预检中核对：tag `v<完整版本号>` 已存在且不指向 HEAD，或 git 无法回答时拒绝；没有这个 tag、
或 tag 正指向 HEAD（同一提交重新打包）时照常进行。本机 tag 可能缺失或已被删除（1.10.1 之前的先行版 tag 已有意删除），
因此已用版本号的记录是 `scripts/released-versions.txt`：其中的版本只能在 HEAD 正是记录的提交且工作区干净时重新打包，
记为 `+dirty` 或 `unknown` 的版本一律拒绝；只改动了这份清单不算工作区不干净，但 HEAD 中已提交的每一行都必须原样留在工作区，删去或改动任何一行时版本预检拒绝
（`Get-LedgerRemovalRefusal`）。公开登记时同时把该行记入本克隆 git 目录中的
`mentor-recorder-released-versions.txt`（不在工作区中，checkout、stash、reset 都不改动它），版本预检以同一规则核对这份记录。2026-12-04 的历史改写换掉了全部提交号而不改动树，清单中 `1.10.1-beta.2` 及之前各行记录的仍是改写前的提交：
`scripts/rewritten-commits.txt` 逐行记录改写前的提交与现在持有同一棵树的提交（424 对，不得删改），记录的提交经它换算后等于 HEAD 时同样放行
（正式版 1.10.0 记录的 `a30feacc` 即标签 `v1.10.0` 的 `3d46bd12`；GitCode 镜像核对正式版的 `source_commit` 时同样使用这份对照表，
见 [build-and-package.md](build-and-package.md) §5.4）。`-AllowReusedVersion` 可以显式放行，只用于有意的例外
（[build-and-package.md](build-and-package.md) §2）。

更新检查的判定规则：`X.Y.Z-beta.N` 比 `X.Y.Z` 旧，比任何更低的发布号新；
`beta.10` 比 `beta.9` 新（按数字比较，不按文本）。因此运行 `1.4.0-beta.2` 的机器会被告知
`1.4.0` 可用，而不会被 `1.3.9` 打扰；运行正式版的机器在任何情况下都不会被引向先行版。

### 9.3 切一个测试包

发布提交统一使用 `chore(release): <完整版本号>`，tag 使用 `v<完整版本号>`；
GitHub Release 标题统一使用「导随记录器 <完整版本号>」，不随意拼接临时说明。
测试包必须是预发布，并保留正式版 latest。

发布提交（测试包与正式版都一样）**只包含**版本号的改动、`CHANGELOG.md` 中 `[Unreleased]` 条目的移动、
`scripts/release-update-policy.txt` 末尾为本版追加的更新策略行（格式见该文件开头），以及下文要求的「本次更新」展示文件；
代码、迁移、契约、测试与文档的改动一律先以各自的提交进入 `dev`，经验证后再切发布提交。
通过验证的打包只采用发布提交中已提交的策略文件，文件未提交或有未提交的改动时版本预检拒绝（[build-and-package.md](build-and-package.md) §2）。
tag **打在发布提交本身上**：打包与打 tag 之间不再有任何提交；打过 tag 之后需要重新打包时，HEAD 必须仍是这个提交，否则版本预检拒绝（第 9.2 节）。

```powershell
git switch dev                                    # 测试包只从 dev 切出
# Directory.Build.props: VersionPrefix = 1.4.0, VersionSuffix = beta.1
git commit -am "chore(release): 1.4.0-beta.1"
pwsh -NoProfile -File scripts/package.ps1 -Verify -OutputDir "artifacts/package-$(git rev-parse --short HEAD)"
# 验证通过后从此提交创建预发布草稿，公开后再登记版本。
```

通过验证的先行版只能在它自己的发布提交上打包（第 9.2 节，`Get-PrereleaseSourceRefusal`），没有放行开关。

**未公开发布就不递增。** 推送到 `dev`、本机打包、CI 失败、保存草稿和私发测试包均不占号。
CI 失败时先单独提交修复，在原版本段落补充实际变更，再用同号发布提交重新验证、打包。
保留旧提交与旧包，按提交号区分输出目录。私发包与公开版同号时无法自动升级，收到私发包的人须手动重装。

- 公开前确认同号版本从未公开，核对标签和两份清单。草稿指定发布提交，公开时创建标签，避免提前打标签阻碍重切。
- 创建发布时指定完整提交号作为 `--target`。公开后在发布提交上同步标签并保存 GitHub 的发布记录，按下方示例登记。
  脚本离线核对发布地址、公开状态、版本类型、目标提交和对应标签。核对新增行并单独提交 `scripts/released-versions.txt`。
- 已公开的版本号永久保留，撤回也不复用。不得移动标签，不得删改公开记录。

```powershell
$tag = 'v1.4.0-beta.1'
git fetch origin "refs/tags/${tag}:refs/tags/$tag"
gh release view $tag --json tagName,isDraft,isPrerelease,publishedAt,url,targetCommitish > artifacts/public-release.json
pwsh -NoProfile -File scripts/record-published-version.ps1 -ReleaseJson artifacts/public-release.json
```

同一发布提交把 `[Unreleased]` 下的条目移入新段落 `## [1.4.0-beta.1] - 日期`，放在一个空的 `## [Unreleased]` 之下：
`CHANGELOG.md` 最上方必须仍是 `## [Unreleased]`，打包脚本在运行验证与构建之前（「版本预检」，见
[build-and-package.md](build-and-package.md) §5）核对这一点；GitHub 预发布的说明取自这一段。打上 tag 之后，
该段落与正式版段落一样受第 1 节第 29 项保护，不得再改；之后的变更写进 `[Unreleased]`。
公开发布 `beta.1` 后，下一个测试包把 `VersionSuffix` 改为 `beta.2`，依此类推。正式发布时测试包的段落原样保留，正式版另起一段。

作为预发布分发时，GitHub 发布页附带安装程序、便携版 ZIP、OCR 组件 ZIP、对应的三个 `.sha256` 和包内的 `BUILD-METADATA.json`，共七个资产。
GitCode 镜像复制三个下载文件与对应的 `.sha256`（第 9.5 节）。

改动版本号（测试包与正式版都一样）的同一提交中，须同时整理「本次更新」的展示文件
`src/Desktop/resources/release-notes/presentation.json`：把其中的 `version` 改为新的完整版本号，并让每条注解按
`bodySha256` 恰好对应新版本 CHANGELOG 段落中的一条；不打算整理时清空其 `entries`。否则 ctest
`MentorRecorderReleaseNotes`（`bundledPresentationMatchesTheCurrentVersionEntryByEntry`）失败，`verify.ps1` 随之失败。

### 9.4 切一个正式发布

下面的 1.4.0 用于示意版本号。同步正式版标签并为本次版本追加策略。上一次正式发布已经提供 `UPDATE-METADATA.json` 时，
须在示例的打包命令中追加 `-PreviousUpdateMetadata <上一正式版的实际发布原件路径>`。即便该版已经撤回也要使用其留存的原件，
跳过未发布的版本、先行版和 1.10.1 旧基线。核对来源与安全目标的规则见 [build-and-package.md](build-and-package.md) §2。
安全补发必须使用更高版本号并声明 `ALL SECURITY`。不覆盖同名附件，不修改旧标签的策略。

```powershell
git switch dev
# Directory.Build.props: VersionSuffix 清空（VersionPrefix 保持 1.4.0）
# CHANGELOG.md: 把 [Unreleased] 改写为 [1.4.0] - 2026-09-20，其上不留空的 [Unreleased]
git commit -am "chore(release): 1.4.0"
pwsh -NoProfile -File scripts/verify.ps1          # 不带 -SkipGate / -TestFilter / -NoBuild 的完整运行
pwsh -NoProfile -File scripts/package.ps1 -Force -Verify
git switch main
git merge --ff-only dev                           # 快进合并
git tag v1.4.0
```

正式版不得带入任何测试包都没有带过的迁移或功能：新的数据库迁移、新的 IPC 消息或新的功能，须先随一个测试包交给测试者，
之后才能进入正式版（1.9.1 曾由标题为 `chore(release): 1.9.1` 的提交带入迁移 0017 与两种新消息，没有经过任何测试包）。发布提交本身遵循第 9.3 节的规定，只改版本号与变更记录。

`package.ps1` 必须带 `-Verify`：未带时 `public_distribution_ready` 为 `false`（第 7 节第 7 条），GitCode 镜像
也不会复制该正式版（见第 9.5 节）。打包须在发布提交本身上运行，不得带 `-SkipVerify`，否则版本预检拒绝（第 9.2 节）。打包期间工作区不得变动，包括其他会话的提交、切换分支或暂存改动；
源码状态在打包开始与写入元数据时不一致，打包即失败。

正式版的 `CHANGELOG.md` 最上方必须就是 `## [1.4.0]`：打包脚本取第一个 `## [..]` 标题与版本号比对，
上面多一个空的 `[Unreleased]` 会被拒绝。下一轮的第一条变更再把 `## [Unreleased]` 加回来即可。

合并方式固定为**快进**（`--ff-only`）：这样 `main` 上的每一个提交都与 CI 在 `dev` 上逐一
验证过的提交完全相同，不会引入任何从未被验证过的合并树。快进失败即说明 `main` 上有 `dev`
没有的提交，应当先查清，而不是改用合并提交掩盖。

采用双入口并独立分发 OCR 的正式版发布页需附带八个资产（见第 2 节「发布页必须附带」与打包输出）：

1. `MentorRecorder-<版本>-win-x64.zip`
2. `MentorRecorder-<版本>-win-x64.zip.sha256`
3. `MentorRecorder-<版本>-setup.exe`
4. `MentorRecorder-<版本>-setup.exe.sha256`（软件内下载核对安装程序用的就是它，缺失时不下载）
5. `UPDATE-METADATA.json`（供支持定向更新的客户端读取，保留已发布原件供下一版预检）
6. `BUILD-METADATA.json`（供旧客户端读取的全区入口）
7. `MentorRecorder-<版本>-ocr-win-x64.zip`
8. `MentorRecorder-<版本>-ocr-win-x64.zip.sha256`

正式发布不得勾选 pre-release；测试包必须勾选。

### 9.5 核对 GitCode 镜像

GitHub 发布页（正式版与测试包）发布之后，确认 GitCode 镜像已完整复制。流程、触发条件与故障处理见
[build-and-package.md](build-and-package.md) §5.4。

1. Actions 中由该发布触发的「Mirror release to GitCode」运行成功，日志中有
   `Verified complete GitCode mirror: v<版本>`。附件在发布之后才上传完毕时，该次运行以
   「Source release assets incomplete」失败，此时以该标签手动运行该工作流。
2. GitCode 发布页 `https://gitcode.com/Harendotes-Tang/MentorRouletteRecorder/releases/v<版本>` 的标题与说明
   与 GitHub 一致。正式版附带安装程序、其 `.sha256` 与两份更新清单（1.10.1 及以前只有旧清单），逐个下载核对 SHA-256。
   测试包附带安装程序、便携版 ZIP 及二者的 `.sha256`，并标为预发布。独立分发 OCR 的版本还应核对组件 ZIP 与同名 `.sha256`。
3. 此后编辑 GitHub 上的标题或说明时，由编辑触发的运行同样成功，GitCode 上的文字随之更新。
4. 撤回一个正式版（删除其 GitHub 发布）时，同时在 GitCode 上手动删除同一发布。否则此后每次补齐运行都以
   「deleted on GitHub but still published on GitCode」失败，采集服务的更新后备读取也仍会看到该版本。
