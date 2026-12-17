# 桌面端测试 / Desktop Tests

本目录是桌面端的 Qt Test 套件（C++20，CMake + Ninja + Qt 6.12.1），随顶层 `CMakeLists.txt` 一起构建，由 `ctest` 运行。测试范围见 [`../../docs/build-and-package.md`](../../docs/build-and-package.md) §3.2。

## 内容

- 纯逻辑：IPC 分帧编解码（与 Collector 侧用同一批样本对拍，见 [`../Fixtures/README.md`](../Fixtures/README.md)）、格式化、分页模型、职业统计、表单校验。
- 控制器：`AppController` 及其拆出的各控制器，使用 `MockBackend` 或真实 IPC 后端。
- 界面：从源码目录加载 QML 组件、对话框与页面，离屏渲染后按对象名核对文案与状态。
- 进程：`CollectorProcess` 的重启退避、租约复用与停止路径。`MentorRecorderIpcIntegration` 会拉起真实的 Collector 子进程（临时数据库）；`MentorRecorderLifecycle` 以替身可执行文件驱动子进程监护，不需要 Collector。

## 目录

每个套件 `<名称>Tests.cpp` 放在它所测试的桌面端职责目录中，CTest 名称和构建产物位置与目录无关：

| 目录 | 内容 |
|---|---|
| `transport/` | IPC 请求样本、真实 Collector 集成、管道客户端（`IpcClient`：属主核对、重连、静默检查）、子进程监护、`MockBackend`、单实例 |
| `workflows/` | 控制器与业务流程：自动记录、完成后协调、恢复、表单校验、历史列表模型 |
| `shell/` | 主窗口、对话框（含副本提醒与导随宏）、历史页与详情面板、动效、QML 运行时与告警计数 |
| `statistics/` | 统计浮窗（含浮窗的提醒与宏模块）、成就进度、副本构成 |
| `calibration/` | 校准、共享校准、捕获诊断页、候选核对与证据提交 |
| `import/` | 记录导入、截图识别、离线 OCR、职业图标 |
| `reflection/` | 导随心得、心得库与分享图 |
| `components/` | 通用 QML 控件：图标、日期与时间输入、文本框、下拉框、开关 |
| `settings/` | 设置隔离、界面语言、游戏名称、Collector 文本、语音 |
| `update-install/` | 检查更新、下载安装、安装包持有、本次更新 |
| `support/` | 多个套件共用的头文件、`expect_exit.cmake`、`expect_qt_conf.cmake`（核对正式构建内嵌 `qt.conf`、开发构建不含）与 QML 运行时注册 |

每个目录编成一个测试程序，通常命名为 `MentorRecorderDesktop<目录>Tests`，例如 `transport/` 对应 `MentorRecorderDesktopTransportTests`；
例外是 `workflows/` 对应 `MentorRecorderDesktopWorkflowTests`、`update-install/` 对应 `MentorRecorderDesktopUpdateInstallTests`。
程序按第一个参数运行其中一个套件，一个进程只运行一个套件，各套件仍保留自己的应用对象、环境设置与退出码；
`--list` 列出程序包含的套件，未知或缺少套件名时以退出码 2 结束。
`workflows/RunCompletionCoordinatorTests.cpp` 刻意不链接桌面端库，`settings/AppSettingsIsolationTests.cpp` 编译自己的
`AppSettings.cpp` 副本，两者各自保留独立的测试程序。

新增套件时，把文件放进对应目录，把原来的 `int main(...)` 写成 `MR_DESKTOP_TEST_SUITE(<名称>)`
（`support/DesktopTestRunner.h`），再在 `CMakeLists.txt` 中把套件名加入该目录测试程序的 `SUITES`，
并用 `mr_desktop_suite_test` 登记 CTest 项。
几个套件共用的辅助代码放进 `support/` 的头文件，写在匿名命名空间里。带 `Q_OBJECT` 的测试替身是例外：
AUTOMOC 不处理只被包含的头文件，所以它单独放进以类名命名的 `support/<类名>.h`、写在命名空间 `mrtest` 里，
并加入该测试程序的 `MOC_HEADERS`（`mr_desktop_test_executable`），元对象由此在整个测试程序中只编译一次
（例如 `support/ShareThemeState.h`）。
对桌面端程序本身截图的冒烟用例用 `mr_desktop_qml_test` 登记，它们由此统一获得 30 秒超时与 QML 告警检查；
检查命令行拒绝参数的用例用 `mr_desktop_expect_exit` 登记。
其余测试都在 offscreen 平台上运行；需要真实窗口（前台、焦点、托盘、截屏排除）的测试函数在那里会跳过，
须另用 `mr_desktop_native_test(<程序> <套件> <函数>...)` 登记：每个函数一个 CTest 项
`MentorRecorder<套件>Native_<函数>`，在 Qt 的 `windows` 平台上逐个（`RUN_SERIAL`）运行，并照常写 QtTest 日志。
新登记的项还要加入 `scripts/test.ps1` 的 `$NoSkipCTests`：那里跳过任何一个函数都判为失败。
录制警告和恢复窗口的两个前台用例用 `mr_desktop_native_test(<程序> <套件> FOREGROUND <函数>)` 登记，
并通过 `$ForegroundCTests` 纳入上述清单。开发机仅派发给独立的 Windows 测试机，缺专机时两项未完成且返回非零。
[专机预置、共享目录和补跑命令](../../docs/build-and-package.md#两项前台测试的专机配置)适用于 CTest、验证和打包。
其他原生用例仍在当前电脑运行，可能激活本地窗口。

## 运行

```powershell
pwsh -File scripts/test.ps1              # 完整构建后运行全部 .NET 与 Qt 测试
ctest --test-dir build --output-on-failure   # 仅运行本目录的套件
ctest --test-dir build -R MentorRecorderSpeech   # 按 CTest 名称运行单个套件
build\tests\Desktop.Tests\MentorRecorderDesktopSettingsTests.exe Speech -v2   # 直接运行，可附加 QtTest 选项
```

运行 `ctest` 前须把 Qt 与 MinGW 的 `bin` 目录加入 `PATH`。CTest 为每个测试设置一个不存在的 `MR_COLLECTOR_PATH` 和构建目录内的 `MR_DATA_DIR`；正式口味（`-DMR_DEV_BUILD=OFF`）的构建另把
`QT_PLUGIN_PATH` 与 `QML_IMPORT_PATH` 指向 Qt SDK 的 `plugins`、`qml`，因为其可执行文件内嵌的 `qt.conf` 把 Qt 前缀固定在构建目录中，
那里没有插件与 QML 模块（[`../../docs/build-and-package.md`](../../docs/build-and-package.md) §3.7）。请从普通（未提升权限的）终端运行：
以管理员身份运行的 Collector 只接受本账户默认的数据文件夹，会以退出码 3 拒绝构建目录内的 `MR_DATA_DIR`，`MentorRecorderIpcIntegration`
因此失败；`scripts/test.ps1` 在提升权限的终端中运行时先打印警告（[`../../docs/privacy-boundary.md`](../../docs/privacy-boundary.md) §4.4）。多数套件还在套件入口（`MR_DESKTOP_TEST_SUITE` 的函数体）开头、构造任何对象之前调用 `support/TestCollectorGuard.h` 的守卫 `mrtest::disableCollectorLaunch()`，单独运行时同样生效。测试只使用隔离的数据目录与管道名，不会触碰用户自己的 Collector、数据库或服务租约。
每个 CTest 项另有自己的 `MR_TEST_SETTINGS_SCOPE`：测试模式下 `desktop.ini` 位于 QStandardPaths 测试根目录中以它命名的子目录
（`src/Desktop/cpp/AppSettings.cpp`），同时运行的测试不再读到彼此的设置（此前并行时 `QmlSpeech_*` 会互相改写所选语音）。
每项的 `MR_DATA_DIR` 也按测试名隔离。`scripts/test.ps1` 最多并发 4 项，设置 `MR_TEST_SERIAL=1` 可强制逐项运行。
仅离屏截图组和 `MR_ISOLATED_SUITES` 中的套件可并行。新套件默认独占，加入并行清单前须核对输出路径、进程、时序与全局状态。
依赖前台、真实 IPC、重启退避或精确时序的测试保持 `RUN_SERIAL`。

## 约定

- 新增行为须补充测试；界面文案改动须同步更新按文案断言的用例。
- 复合断言应拆成单独的 `QVERIFY`，空指针检查在解引用前显式返回（`QFAIL`），以便静态分析器能跟踪。
