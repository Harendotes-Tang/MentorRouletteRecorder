# 架构设计 / Architecture

> 本文档描述 **FF14 导随记录器（FF14 Mentor Roulette Recorder）** 的整体架构，
> 面向参与开发、评审与集成的读者。
> 术语与标识符使用英文，说明使用简体中文。

## 1. 目标与范围

本软件在 Windows 10/11 x64 上**被动**观察本机网络流量，自动记录"随机任务：指导者任务"
（mentor roulette）的历史，包括匹配时间、进入的副本、职业、结果与耗时。
记录保存在本地 SQLite 数据库中，由 Qt 6 QML 仪表盘呈现。
本软件还提供手工补录与更正（append-only 修订）、CSV/JSON 导出、数据库备份，
以及可选的本地 TTS 播报。默认语言为简体中文。**记录及统计数据保存在本机。**

本软件明确**不做**的事情见 [privacy-boundary.md](privacy-boundary.md)。该文档定义硬边界，
由 `tools/static-boundary-check/` 在每次 `scripts/verify.ps1` 中强制检查。

模块依赖方向由独立的 `tools/architecture-boundary-check/` 检查，并纳入同一验证流程。
该工具检查四类规则：领域层对外部实现的引用（含项目文件中 `<Using>` 注入的全局引用，并跟随 `<Import>` 引入的项目文件）；
在 `src/Collector/Domain` 之外声明领域命名空间的类型；`Storage` 对 `Ipc.Wire` 的引用；以及桌面端工作流对界面总控
（`AppController`）、进程监督器（`CollectorProcess`）、TTS（`TtsService`）与 `qml/pages/` 下各页面类型（含任何 `.qml` 包含）的依赖。
最后一项的检查起点是历史与统计控制器、`ImportPreviewClient`、`ScreenshotImportStaging`，以及 `src/Desktop/cpp/workflows/`
下的每个源文件，之后新增的工作流无须另行登记。
发现越界依赖时，该工具报告带行号的错误并阻止验证通过。缺少必需源码或无法可靠检查时，该工具同样判定为失败。

## 2. 双进程结构

```
┌──────────────────────────────────────┐        ┌───────────────────────────────────────────┐
│  MentorRecorder.Desktop.exe          │        │  MentorRecorder.Collector.exe             │
│  C++20 / Qt 6 Quick / QML / CMake    │        │  C# / .NET 8 (net8.0-windows)             │
│                                      │        │                                           │
│  · 仪表盘 / 历史 / 统计 / 设置        │        │  · Machina.FFXIV + Npcap 被动抓包          │
│  · 手工补录与更正对话框               │  Named │  · 协议档案加载与 fail-closed 校验          │
│  · 图表（Qt Graphs）                  │◄─Pipe─►│  · 状态机与判定                            │
│  · 本地 TTS（Qt TextToSpeech）        │ client │  · SQLite 唯一写入者                       │
│  · 启动并监控 Collector 子进程        │ server │  · 导出 / 备份 / 审计                      │
│                                      │        │  · 命名管道服务端                          │
│  ✗ 从不直接访问 SQLite                │        │                                           │
└──────────────────────────────────────┘        └───────────────────────────────────────────┘
                                                                    │
                                                                    ▼
                                                        %LOCALAPPDATA%\MentorRecorder\
                                                              mentor_recorder.db
```

### 2.1 为什么拆成两个进程

| 理由 | 说明 |
|---|---|
| 权限隔离 | 抓包需要 Npcap 驱动访问，UI 不需要。抓包逻辑被限制在一个尽可能小的进程内。 |
| 单一写入者 | SQLite 只有 Collector 打开写句柄，彻底避免多个写入者之间的锁竞争与部分写入状态。 |
| 语言分工 | Machina.FFXIV 是 .NET 库，Qt 6 Quick 属于 C++ 生态。两侧各自采用最合适的技术。 |
| 许可证边界清晰 | 两个进程都受 GPLv3 约束（见 [third-party-licenses.md](third-party-licenses.md)），但各自的依赖独立，便于审计。 |
| 崩溃隔离 | 抓包或解析异常不会影响 UI；UI 崩溃时 Collector 按正常的停止路径收尾（§2.2），已写入的记录不受影响，正在进行的一次记录按生命周期规则结束（已进本的记为 `INTERRUPTED`）。 |

### 2.2 进程生命周期

- Desktop 启动时以子进程方式启动 Collector，可执行文件取自同一目录（或其 `collector\` 子目录）下的固定文件名，
  不接受路径参数注入；环境变量 `MR_COLLECTOR_PATH` 与源码树查找只在以 `MR_DEV_COLLECTOR_DISCOVERY`
  编译的开发构建中生效。命令行为 `--serve --parent-pid <Desktop 的 pid>`，
  可另带 `--parent-start-time <UTC ticks|ISO-8601>`；开发构建另带 `--pipe <开发管道名>`，
  并在子进程环境中设置 `MR_DATA_DIR`（§2.3）。
- 生产 IPC 入口由 `main.cpp` 创建 `CollectorProcess` 并显式传给 `AppController`，
  控制器先于借用的监督器析构。未提供监督器的后端不能启动、停止或接管本地 Collector；
  后端名称本身不赋予进程管理权限。
- Desktop 每个用户只运行一个实例。它以命名互斥体 `Local\<管道名>.desktop.instance` 判断是否已有实例；
  再次启动时置位命名事件 `Local\<管道名>.desktop.show`，使已有窗口回到前台，然后退出。截图与模拟数据运行不受此限。
- 协议版本逐帧核对，不另做握手：每个信封都带 `protocol_version = 1`，Collector 对其他取值答
  `ERR_PROTOCOL_VERSION`；Desktop 收到 `protocol_version` 不为 1 的应答或事件时断开连接、令全部未完成的请求失败，
  提示「界面和后台服务的版本不匹配，请重新安装软件后重试。」，随后按退避重连。`GetVersion` 只用于 Collector
  启动时探测已有实例（§2.4）。
- Desktop 不发送专门的心跳请求。自动记录面板在游戏运行时每 2 秒、未运行时每 10 秒读取一次 `GetStatus`；
  实时事件订阅另有 `heartbeat` 事件（§3.2）。Collector 进程退出时，`CollectorProcess` 按退避
  （0.8 秒起逐次加倍，最长 30 秒）重新启动它，并提示「后台服务已退出，已自动重启（第 N 次）」；
  启动参数不被接受、或数据库与数据目录无法打开而拒绝启动时不立即重启，界面显示 Collector 给出的原因，
  后一种情形每 5 分钟静默重试一次。界面上没有手动重启按钮。
- 管道保持连接却不再写出任何帧的 Collector：Desktop 自连上管道起即启动静默检查（`IpcClient`），
  先按默认间隔计算（3 × 5 秒 = 15 秒），`SubscribeLiveEvents` 的成功应答到达后改为 3 × 应答中的 `heartbeat_interval_ms`；
  连接上超过这一时限没有收到任何帧时断开该连接，令未完成的请求以「与后台服务的连接已中断…」失败，
  状态显示「后台服务长时间没有回应，正在重新连接。」，并按退避重连。事件、心跳与应答都算作收到的帧，`ERR_DB_BUSY` 之类的拒绝也算；
  Collector 的心跳与请求处理并行，长时间的请求不会让心跳停止。`SubscribeLiveEvents` 在请求时限（一般为 8 秒）内没有应答时，
  同样断开该连接；订阅被 Collector 以错误应答拒绝时不断开（每次连接都被拒绝时会反复重连），这样的连接收不到心跳，
  仍由默认的 15 秒时限断开。判定超时之前先读入套接字中已到达而事件循环尚未处理的数据，已到达的帧与应答照常处理，
  不算超时；两次检查之间相隔超过 3 秒（电脑睡眠、界面线程长时间阻塞）时，本进程自身也未在运行，
  这段静默不说明 Collector 的状态，计时重新开始，再给 Collector 一个完整的时限。这一检查只重建连接，不重启或结束该 Collector。
- Collector 以退出码 4（已有实例）结束、而此时没有连接时，`CollectorProcess` 记为"沿用已有实例"，不安排退避重启；
  它另读取 `serve.pid`，一旦该文件不再记着其他占用者，就静默启动自己的 Collector
  （不提示、不计入重启次数，也不占用接管次数）。观察窗口为 30 秒，自这一轮的第一次退出码 4 起算；
  由观察启动的子进程再次以退出码 4 结束（占用者仍持有租约却没有 `serve.pid`，例如正在迁移数据库，或是较早的版本）时
  不延长窗口，下一次启动前的读取间隔加倍，依次为 1、2、4、8、16 秒，因此窗口内至多约 5 次；两次连接之间另有 10 次的上限。
  建立连接时次数与窗口一并复位；建立连接、停止或重新启动监督器时结束这一观察。
  接管次数用尽之后，租约读作空闲且没有自己的子进程在运行时，Desktop 仍按重连的节奏静默启动自己的 Collector，
  但不再列出或结束任何进程。自己的 Collector 进入运行状态而管道尚未连上时，Desktop 将重连退避重置为最短间隔（500 ms）
  后重连（`IBackend::reconnectSoon`），不必等待此前已增长到 15 秒的退避。
- Desktop 正常退出时先置位 Collector 的停止事件 `Local\<管道名>.stop`，最多等待 10 秒；
  未退出再结束子进程（先 `terminate()`，0.5 秒后 `kill()`）。托盘菜单的「退出」、关闭窗口（未开启最小化到托盘时），
  以及「立即安装」成功启动安装程序之后，都经由同一个 `TrayController::quitApplication()` 走这条路径。
- Desktop **被强制结束**时（任务管理器、`Stop-Process -Force`、会话结束），
  上述停止请求不会发出，因此 Collector 同时监视 Desktop 的存活状态。
  `--parent-pid` 启用 `Diagnostics/ParentProcessWatchdog.cs`，
  由 `Process.GetProcessById` 与 `WaitForExitAsync` 等待父进程结束。
  这会打开一个指向**桌面端进程**的句柄，用于等待其退出并读取其启动时间；它不指向游戏进程，
  看门狗也不读取桌面端的内存、模块或命令行。看门狗本身不调用 `OpenProcess`，也不使用任何 P/Invoke。
  静态规则 `INJ-009` 禁止这类会打开进程句柄的 `Process` 成员，只按精确路径放行这个文件，
  见 [privacy-boundary.md](privacy-boundary.md) §2.1。
- Windows 的进程号一经释放即被重新分配，因此仅凭 pid 有可能指向一个无关进程。
  `--parent-start-time` 将 pid 与该进程的启动时刻绑定后核对（容差 1 秒）。
  实际启动时刻与参数不一致时，看门狗判定为**无法确认父进程**并停止后续动作，
  而**不是**判定父进程已退出。这两种判定导向相反的动作，其中只有一种是安全的：
  误将无关进程的状态当作父进程状态并据此停止，会终止用户正在进行的记录；
  不执行任何动作，至多留下一个用户随时可以关闭的 Collector。
  看门狗通过上述句柄读取启动时刻（`Process.StartTime`）；Desktop 一侧用 `GetProcessTimes(GetCurrentProcess())`
  读取自身的创建时间并传入。不带该参数时的行为与此前一致。
  父进程结束后，看门狗触发与 Ctrl+C **完全相同**的停止路径
  （停抓包 → 按既有生命周期规则收尾正在进行的记录：已进本的为 `INTERRUPTED`，尚未进本的为 `CANCELLED_BEFORE_ENTRY` → 停管道 → 释放 host），
  并以 10 秒硬退出为上限，防止某一步骤阻塞。
- 由此保证**不产生孤儿 Collector**。孤儿进程的实际危害不在于多出一个进程，
  而在于它占用按用户划分的 serve 租约，使下一次启动的 Desktop 复用一个
  用户既看不到、也无法停止的实例。
- Collector **不会**在没有 Desktop 的情况下自行长期后台驻留（无自启动、无服务注册）。

### 2.3 Collector 的文件存放位置

| 参数 / 变量 | 作用 |
|---|---|
| `--db <path>` | 数据库文件。省略时用受管位置。 |
| `--log-dir <path>` | 轮转诊断日志的目录。省略时按下面的规则推导。 |
| `MR_DATA_DIR` | 环境变量，统一指定数据根目录（包含数据库、日志、备份和默认导出目录）。 |

以管理员身份（拆分令牌的提权一半）运行时，这三项都受限：数据根目录必须是本账户配置文件目录下的
`AppData\Local\MentorRecorder`（开发构建为 `MentorRecorder-dev`），`--db` 必须直接位于其中，`--log-dir` 必须是它的 `logs\`，
否则以退出码 3 拒绝启动；该目录在整个运行期间被占住，其中的文件操作不经过链接（[privacy-boundary.md](privacy-boundary.md) §4.4）。

日志目录的优先级：**显式 `--log-dir` > 显式 `--db` 旁边的 `logs\` > 受管位置**
（`MR_DATA_DIR`，否则 `%LOCALAPPDATA%\MentorRecorder\logs`）。

第二条规则用于解决以下问题：此前无论 `--db` 指向何处，日志目录一律从 `%LOCALAPPDATA%` 解析，
因此每一次 `dotnet test` 与每一次 `scripts/verify.ps1` 都会向用户的日志目录写入并轮转，
并**按保留期删除**其中的旧文件，覆盖用户用于排查问题的记录。
将 Collector 指向临时数据库，表明本次运行不属于用户的日常使用；
其诊断日志应当与该数据库相邻存放，其保留期清理也不应触及用户的日志目录
（评审发现 C1）。

**开发构建的默认位置。** 桌面端以 CMake 选项 `MR_DEV_BUILD`（默认 `ON`）区分开发构建与正式构建，
只有 `scripts/package.ps1` 以 `OFF` 配置（经 `scripts/build.ps1 -Distribution`），且在正式口味自己的构建目录
（默认 `build-distribution\`）中配置，不改动开发用的 `build\`：`build.ps1`、`test.ps1`、`verify.ps1` 带 `-Distribution`
时同样默认使用该目录，`MR_BUILD_DIR` 解析为 `build\` 时拒绝运行。开发构建在 `MR_DATA_DIR`
未设置时把数据根目录定为 `%LOCALAPPDATA%\MentorRecorder-dev`，拉起 Collector 子进程时将该目录写入子进程的
`MR_DATA_DIR`，并以 `--pipe` 让子进程服务独立的管道名 `MentorRecorder.<哈希>.dev.v1`（租约、停止事件与
桌面端的单实例键随之独立）；桌面端自己的 `desktop.ini` 也放在该目录。Collector 本身没有口味之分，
手工启动时须自行设置 `MR_DATA_DIR` 与 `--pipe`。因此在 IDE 或 `build\` 目录中运行开发构建，不会打开、
更不会迁移正式安装版的数据库（[build-and-package.md](build-and-package.md) §3.7）。登录启动项
`HKCU\Software\Microsoft\Windows\CurrentVersion\Run\MentorRecorder` 只属于正式构建：开发构建从不读取、写入或删除它，
「开机启动」开关显示为不可用并说明原因。

### 2.4 Collector 的退出码

| 码 | 含义 | 调用方的处理方式 |
|---|---|---|
| 0 | 正常结束，或按请求停止 | — |
| 1 | `--validate-profile` 判定档案不合格 | 展示校验结果 |
| 2 | 命令行无法解析，或档案检查无法执行 | 修正调用方式 |
| 3 | 无法履行职责：数据库完整性、数据库无法打开或被其他程序锁定、路径不可写、I/O 失败；通信管道被另一个 Windows 账户（或以管理员身份运行的进程）占用 | 提示故障，参见本机日志；标准错误输出给出中文原因，桌面端直接显示 |
| 4 | 本机已有 Collector 在服务同一条管道（`ERR_ALREADY_RUNNING`） | 连接正在运行的那一个实例 |
| 5 | 看门狗的优雅停止超时，进程被强制结束 | 视为异常终止并记录 |
| 6 | 管道**存在且仍可接受连接**，但占用者连续 6 次、每次 500 ms（合计 ≥ 3 秒）都不应答 `GetVersion` 探活 | 请求其停止并等待其退出；仍不退出时结束该进程（进程号见日志目录下的 `serve.pid`）后重试 |

退出码 4 与 3 分开，是因为"本机已有实例在运行"是一个带有明确后续动作的**正常结果**，
而不是故障。调用方不应为此弹出错误对话框，也不应依靠匹配错误文本来区分两者。
退出码 6 与 4 分开，是因为两者的后续动作**相反**：4 要求连接该实例，6 要求结束该实例。

退出码 5 必须非零。该路径下数据库由运行时关闭，而非由本软件关闭；
若报告为 0，启动器、脚本乃至操作系统的作业统计都会认为那是一次正常退出。

**判定为 6 的情形只有一种。** 任一单实例检查未通过时，先向对象管理器查询该管道的当前状态：

| 管道状态 | 含义 | 探活 | 退出码 |
|---|---|---|---|
| 不存在 | 占用者已取得租约但尚未建立管道（正在启动），或已拆除管道但尚未释放租约（正在停止） | 不探活 | **4** |
| 实例已被占满 | 8 个实例全部在服务其他客户端，占用者处于存活状态 | 不探活 | **4** |
| 存在且可连 | 仅此一种情形可能是僵死实例 | 连接后发送 `GetVersion`，最多 6 次、每次 500 ms | 应答 → **4**；始终不应答 → **6**；连接被拒（管道属于另一个账户或以管理员身份运行的进程）→ **3**，不再重试 |

三秒的等待时限按"大型数据库执行 `integrity_check`、迁移与崩溃恢复"所需的时间估算。
早先的实现只探活一次、只等待 1 秒，于是一个正在升级数据库的健康实例被判为僵死，
桌面端据此对其执行 `taskkill /F`，反而制造出优雅停止本应消除的孤儿进程（评审 R-3）。

取得租约并探测到管道不存在后，Collector 以 `FirstPipeInstance` 创建第一个管道实例。若管道名在探测之后被其他进程抢先创建，创建即失败，按与单实例检查未通过相同的路径判定（`AlreadyRunningOrHung`），不会把自己的实例并入他人的管道（审查 2026-12-14 第 54 项）。

成功取得租约的进程会将自身进程号写入日志目录下的 `serve.pid`，并在退出时删除该文件。
**写入与删除的时机都是约定的一部分**：只有在数据库迁移、崩溃恢复与管道服务全部就绪之后才写入；
停止时则在租约释放**之后**才删除，并且只在文件仍记着本进程号时删除（租约一经释放，下一个 Collector 可能已写入自己的进程号）。
文件存在说明该进程曾在就绪后登记过，关库期间即使服务已经停止，登记仍可能保留。文件不存在时，租约可能空闲，也可能正由尚未就绪的进程持有。
正在执行迁移的 Collector 没有 `serve.pid`，
桌面端的接管流程因而不会指向它（评审 2 H-B）。进程崩溃留下的文件指向一个已不存在的进程，
下一次成功取得租约时被覆盖；租约本身始终是判断的依据。
用 `--pipe` 指定了其他管道名时，写入的文件名为 `serve.<管道名>.pid`，
其中既非字母数字、也不属于 `.-_` 的字符替换为 `_`；默认的每用户管道仍使用 `serve.pid`。
开发用的第二个实例因此不会覆盖并删除用户实例的进程号（评审 R-10）。桌面端按同一规则推算自己子进程的文件名：
开发构建以 `--pipe` 启动子进程，因此只查找 `serve.<开发管道名>.pid`，从不读取正式实例的 `serve.pid`，
即使两种口味共用同一个 `MR_DATA_DIR`，也不会把正式版的 Collector 当作自己的租约持有者结束。

该进程同时创建一个手动重置事件 `Local\<管道名>.stop`。本机任意进程置位该事件的效果
等同于 Ctrl+C，走完全相同的停止路径。没有控制台的桌面端因此可以让 Collector 正常退出，
而不必结束其进程。

**桌面端的接管流程因此也是渐进的**，退出码 6 本身不再结束任何进程：

1. `serve.pid` 已不存在，或其指向本进程、本进程的子进程：直接启动自己的实例，不提示；
2. `serve.pid` 写入不足 15 秒：该实例刚取得租约（`serve.pid` 在迁移完成、管道就绪之后才写入），不做任何处理，
   不结束它，仅提示「采集服务刚刚启动，请稍候。」；
3. 置位其停止事件并等待 3 秒，期间每 250 ms 检查 `serve.pid` 是否消失、管道是否恢复，
   任一条件成立即结束等待；
4. 只有在等待期满、**并且**桌面端一侧的"连续四次连接失败"计数也已计满时，才依次执行
   `tasklist` → `taskkill`（不带 `/F`）→ 等待 2 秒 → `tasklist` → `taskkill /F`。
   两个程序都取自 Windows 系统目录（`GetSystemDirectoryW`），不经由 `PATH` 或 `%SystemRoot%` 查找。
   成功与否一律依据命令的**退出码**判断（0 才是成功），不依据本地化的输出文本。

Collector 先用 `WaitNamedPipe(name, NMPWAIT_NOWAIT)` 探测已有管道。`File.Exists` 会真的连接服务端，传入 `0` 则会按默认超时等待。
即使探测时管道不存在，同一用户的控制台和 RDP 登录仍可能同时准备开库。为此，Collector 在打开数据库和执行崩溃恢复前，
先按转为大写的管道名独占 `Global\<大写管道名>.serve` 事件，再取得原来的 `Local\<管道名>.serve` 事件以兼容同一登录会话的旧版本。
任一租约未取得就停止启动，避免把另一实例正在录制的场次当成崩溃遗留记录。关闭时若解析线程仍在收尾，租约和 PID 文件会保留到关库完成。
若进程被强制终止，Windows 回收事件句柄，下一个实例在就绪后覆盖旧 PID 文件。

## 3. 进程间通信（IPC）

- 传输：Windows 命名管道，名称 `MentorRecorder.<UserSidHash>.v1`（开发构建为 `MentorRecorder.<UserSidHash>.dev.v1`，§2.3）。
  `<UserSidHash>` 是当前用户 SID 的稳定哈希（截断的十六进制），用于同机多用户隔离。
- ACL：仅当前用户（`PipeSecurity`：当前用户 SID 完全控制；不授予 `Everyone`、
  `Authenticated Users`、`NETWORK`）。
  **服务端**使用显式 `PipeSecurity`，**不**附加 `PipeOptions.CurrentUserOnly`：
  .NET 明确拒绝二者同时出现（`NamedPipeServerStreamAcl.Create` 会抛 `ArgumentException`）。
  显式 ACL 是二者中更强的一项，并且可以从进程外审计。
  Collector 以管理员身份运行（提权令牌，完整性级别为 High 或以上）时，管道另带 High 强制完整性标签
  （`NO_WRITE_UP | NO_READ_UP`，`PipeIntegrityLabel`）：同一用户未提权的普通进程同样无法打开它，否则这些进程
  可以借提权的 Collector 以管理员权限读写本机文件。`PipeSecurity` 会丢弃标签项，因此第一个管道实例先以拒绝当前用户
  的 ACL 创建，再用 `SetSecurityInfo` 一次写入 DACL 与标签，期间任何客户端都无法连上。Windows 让同名管道的后续实例
  沿用第一个实例的安全描述符，因此后续实例不再设置安全信息，只在用 `GetSecurityInfo` 确认管道带有该标签后才提供服务。
  未提权时管道与此前完全相同，不带标签。
  ACL 无法完成的检查由客户端负责：校验刚连上的服务端确实属于同一个用户。管道名可以预先推算，
  同机的其他账户有可能抢先以该名字建立管道。桌面端（`IpcClient`）连上后用 `GetSecurityInfo` 读取管道句柄的
  所有者 SID，只接受当前用户或其令牌的默认所有者（以管理员身份运行时为 Administrators 组），否则立即断开，
  不发送任何请求（包括在线语音的密钥）。采集服务自带的 `PipeClient`（启动时探活所用）保留
  `PipeOptions.CurrentUserOnly`，由 .NET 完成同样的核对。
- 管道名：`"MentorRecorder." + SHA-256(UTF-8(当前用户 SID 字符串)) 前 16 字节的小写十六进制 + ".v1"`。
  两端各自实现（C# `src/Collector/Ipc/PipeNaming.cs`，C++ `src/Desktop/cpp/transport/PipeName.cpp`），
  必须逐字节一致；`--pipe-name-only` 可打印本机的名字用于核对。
- 分帧：`4 字节小端无符号长度` + `该长度的 UTF-8 JSON`。单帧上限 **4 MiB**
  （`FrameCodec.MaxFrameBytes` == `src/Desktop/cpp/transport/IpcFraming.h` 的 `kMaxFrameBytes`
  == 契约描述文字里的 4194304，三者已对齐）。
- 信封：`request_id`（UUID）、`protocol_version`（= 1）、`message_type`、`payload`。
- 契约：[../contracts/ipc-v1.schema.json](../contracts/ipc-v1.schema.json)（JSON Schema draft 2020-12）
  与 [../contracts/error-codes.md](../contracts/error-codes.md)；
  变更记录见 [../contracts/CHANGELOG.md](../contracts/CHANGELOG.md)。
  契约与实现的一致性由 `tests/Collector.IntegrationTests/Contracts/Contract*.cs`
  （校验 Collector 发出的每一条应答与事件，并按契约校验 `tests/Fixtures/ipc-requests/` 中每条消息的请求样本，
  包括 `variants/` 下同一消息的其他请求形态，如分页预览的续页请求）和 `tests/Desktop.Tests/transport/IpcRequestTests.cpp`
  （以每一种业务消息的类型化接口构造请求，与这些样本逐字段比对 `message_type`、`protocol_version` 与 `payload`；
  `GetCalibrationEvidence` 与 `GetTemplateObservation` 和 Desktop 一样经由通用入口构造）保证，任何一方发生漂移都会导致测试失败。
  Desktop 中少数调用处自行拼装载荷：统计分页（`StatsModels`）与证据预览的字段与样本相同；带 `switch_from_unsupported` 的
  `StartCaptureValidation`（玩家从不受支持的抓包切换到采集验证时发出）由 `CaptureValidationController::startValidation` 拼装，
  类型化接口不带这一字段，也没有对应的样本，这一请求形态不在比对之内。
- **不存在任何 HTTP / TCP / WebSocket / gRPC 监听端口。** 由静态检查强制。

### 3.1 消息一览（业务消息 + `Event` + `Error`）

规范来源是契约的 `$defs/MessageType` 枚举，本表是该枚举的分组视图。
消息数量不在任何文档中声明：`tests/Collector.IntegrationTests/TestSupport/ContractSchema.cs`
的 `BusinessMessageTypes` 从枚举中读出全部业务消息名称（枚举减去 `Event` 与 `Error`），
覆盖断言据此逐条核对。

| 分组 | 消息 |
|---|---|
| 版本、状态与更新 | `GetVersion` `GetStatus` `GetCaptureStatus` `GetProtocolProfileStatus` `CheckUpdateNow` `StartUpdateDownload` `CancelUpdateDownload` `ResolveUpdateMirrorOffer` |
| 显示时区 | `SetDisplayTimeZone` |
| 抓包控制 | `ListCaptureAdapters` `RescanCapturePaths` `StartCapture` `StopCapture` `GetCaptureSettings` `UpdateCaptureSettings` `SelectGameProcess` |
| 抓包验证 | `StartCaptureValidation` `GetCaptureValidationStatus` `AddCaptureValidationMarker` `StopCaptureValidation` |
| 实时 | `GetCurrentRun` `SubscribeLiveEvents` |
| 查询 | `QueryRuns` `QueryRunCalendarDays` `GetRunRevisions` `GetRunEvents` |
| 历史勾选 | `QueryHistorySelection` `StageHistorySelection` |
| 统计 | `GetDashboardStats` `GetDungeonStats` `GetJobStats` `GetResultStats` |
| 变更 | `CreateManualRun` `CorrectRun` `SoftDeleteRun` `RestoreRun` `UndoRevision` `BatchMutateRuns` `PreviewRunRegionMigration` `UpdateAchievementBaseline` |
| 角色档案与识别 | `CreateCharacterProfile` `UpdateCharacterProfile` `DeleteCharacterProfile` `ResolveCharacterIdentity` |
| 回收站与笔记图片清理 | `GetHistoryRetentionSettings` `UpdateHistoryRetentionSettings` `GetPendingImageCleanup` `AcknowledgeImageCleanup` |
| 历史导入 | `PreviewRunImport` `CommitRunImport` |
| 心得 | `SetRunReflection` `GetReflectionSummary` |
| 候选取证 | `QueryCandidateObservations` `ReviewCandidateObservation` `ExportCandidateEvidence` |
| 本机校准 | `ConfirmCalibration` `DiscardCalibration` `GetCalibrationShareCode` |
| 共享校准 | `CheckSharedCalibration` `ImportCalibrationCode` `AcceptSharedQueueInference` `RejectSharedCalibration` |
| 公开证据预览 | `GetCalibrationEvidence` `GetTemplateObservation` |
| 语音播报 | `GetSpeechSettings` `UpdateSpeechSettings` `SynthesizeSpeech` |
| 提醒与宏（副本攻略与社区内容） | `DutyCommunity` |
| 导出与备份 | `ExportCsv` `ExportJson` `BackupDatabase` `ExportDiagnosticsReport` `CheckDatabaseIntegrity` |

`UndoRevision` 撤销一条记录**最新**的那条修订：追加一条新修订，将 `old_value` 逐字段写回；
被撤销的修订仍保留在修订链上。`revision = 1` 是创建记录本身，
撤销它返回 `ERR_UNDO_NOT_ALLOWED`（[manual-correction.md](manual-correction.md) §1）。

变更类消息的约定：
- 单条记录的变更（`CreateManualRun` `CorrectRun` `SoftDeleteRun` `RestoreRun` `UndoRevision`）返回
  `revision` 与 `audit_event_id`（`$defs/MutationResult`）；`UpdateAchievementBaseline` 返回保存后的设置与
  `audit_event_id`；`SetRunReflection` 返回保存后的心得；`BatchMutateRuns` 返回 `changed_count`、`run_ids` 与
  `idempotent_replay`；`CommitRunImport` 返回导入回执（`$defs/RunImportCommit`）；`CreateCharacterProfile`
  `UpdateCharacterProfile` `DeleteCharacterProfile` 返回 `$defs/CharacterProfileResult`，`ResolveCharacterIdentity`
  返回 `$defs/CharacterIdentityResult`，两者都带 `idempotent_replay`。
- 以上消息均按 `request_id` **幂等**：重放不重复应用，返回原结果；应答带 `idempotent_replay` 字段的置为
  `true`，`CommitRunImport` 置 `replayed = true`。同一 `request_id` 配上不同内容时答 `ERR_IDEMPOTENCY_CONFLICT`。
- 非法状态返回显式错误码，不静默成功。

### 3.2 应答与事件的实际传输格式

成功：`{protocol_version, request_id, message_type, ok: true, payload}`。
失败：`{protocol_version, request_id, message_type, ok: false, error: {code, message, field,
retryable, details?}, payload: <同 error>}`。
同时填写 `error` 与 `payload`，是为了兼容 Desktop 客户端
（`src/Desktop/cpp/transport/IpcClient.cpp`）已实现的两条分支：`ok` 分支读取 `error`，
`message_type == "Error"` 分支读取 `payload`。无法解析出 `message_type` 时，
`message_type` 填 `"Error"`。
契约的根节点是 `RequestEnvelope` 与 `ResponseEnvelope` 二者取一（`oneOf`）；`ResponseEnvelope` 又是
`BusinessResponseEnvelope`、`EventEnvelope`、`ErrorEnvelope` 三者取一，各自 `additionalProperties: false`：

- 请求与业务应答的 `message_type` 只能是业务消息（`BusinessMessageType`，即排除 `Event` 与 `Error`），
  请求的 `payload` 按消息类型约束（`RequestPayloadBinding`）。
- 业务应答 `ok: false` 时必须带 `error`，`payload` 必须是同一个 `ErrorPayload`；`ok: true` 时**不得**带 `error`，
  `payload` 按消息类型约束为 `$defs/ResponsePayloads` 中对应的结构（`SuccessPayloadBinding`）。
- `EventEnvelope` 的 `message_type` 固定为 `Event`、`ok` 固定为 `true`；`ErrorEnvelope` 的 `message_type` 固定为 `Error`、
  `ok` 固定为 `false`，`error` 与 `payload` 都必填且相同。

事件：`{protocol_version, request_id: <订阅请求的 id>, message_type: "Event", ok: true,
payload: <LiveEvent>}`。
`SubscribeLiveEvents` 之后连接保持打开，事件帧与普通请求应答在同一条连接上并行；
一个连接可以既订阅又继续发普通请求，多个客户端可以同时订阅。
每个订阅者拥有独立的有界缓冲，容量 256 条。缓冲满时丢弃最旧的一条，
`sequence` 随之出现缺口；桌面端将心跳也纳入序号跟踪，发现缺口后合并补查当前状态、历史及统计。
重连已有完整刷新，旧连接排队中的补查不会作用到新连接；重复事件仍按 `event_id` 去重。
响应缓慢的 UI 因此**永远不会**阻塞写库线程。

**补发缓冲（replay buffer）。** 事件总线另外保留最近 **64** 条已发布事件，
在每个新订阅建立时先按原顺序补发给它，然后才转入实时事件。
这样做的原因是：本进程最重要的几条事件在客户端能够连接之前就已发出。
`CollectorHost.Open` 中的崩溃恢复（把已进本的未完结记录置为 `INTERRUPTED`、从未进本的记为
`CANCELLED_BEFORE_ENTRY`，并都标记待复核）
运行在 `PipeServer` 构造之前。在此之前 `LiveEventBus.Publish` 在无订阅者时直接返回，
相应的 `run_updated` 与 `stats_invalidated` 不会送达任何客户端，
桌面端只能通过重新查询获知这些变化。
补发与发布共用同一把锁，因此"补发在前、实时在后"是原子的，既不会遗漏，也不会乱序。

补发的事件**不带任何标记**。`$defs/LiveEvent` 声明了 `additionalProperties: false`，
而 LiveEvent 本身就是事件信封的 `payload`，v1 契约里没有任何合法的位置可以放置
`replayed` 字段，修改契约不在本次范围内。标记也并非必需：`event_id` 在补发前后保持一致，
客户端可以据此识别自己已经见过的事件；`sequence` 跨越补发与实时之间的接缝仍然连续，
不会被误读成空洞。

记录被永久删除（`BatchMutateRuns` 的 `purge`，或回收站按保留天数自动清理）并提交之后，补发缓冲与各订阅者尚未读取的队列中
关于这些记录的事件一并移除，此后迟到的同类事件也不再发布；已经送达的事件无法收回。其余事件保留原来的 `sequence`，
订阅者因此可能看到序号缺口，按上文的约定合并补查。

本实现发出的事件（`kind` 字段）与契约 `event_type` 的对应关系：

| `kind` | `event_type` | 载荷 |
|---|---|---|
| `run_state_changed` | `StateChanged` | `state`；**存在进行中的记录时**另带 `run`（变化之后的那一份）；另带 `match_from_queue`（补交的 `MENTOR_MATCHED` 不带）；`MENTOR_MATCHED` 时另带 `match_offer`（[state-machine.md](state-machine.md) §3.3、§3.12） |
| `run_created` | `RunStarted` | `run` |
| `run_updated` | `RunUpdated` | `run` |
| `run_finished` | `RunFinished` | `run`、`state`（终态） |
| `stats_invalidated` | `DiagnosticsMessage` | `severity`、`message` |
| `collector_status` | `CaptureStatusChanged` | `capture`、`severity`、`message` |
| `heartbeat` | `Heartbeat` | 无 |
| `candidate_observed` | `CandidateObserved` | `name`、`group`、`t_ms`、`observation_id`、`capture_session_id` |
| `calibration_changed` | `CalibrationChanged` | `calibration_state`、`ready` |
| `run_phase_changed` | `DiagnosticsMessage` | 无；只提示当前副本阶段已变，客户端据此重读 `GetCurrentRun` 的 `duty_phase`（[state-machine.md](state-machine.md) §3.15） |

`kind` 已是契约字段（`$defs/LiveEvent.kind`，必填），其粒度比 `event_type` 更细。
`stats_invalidated` 与 `run_phase_changed` 在 `event_type` 枚举里没有独立取值，归入 `DiagnosticsMessage`，
由 `kind` 区分。`sequence` 同样为必填。

以下三点需要单独说明：

- `run_state_changed` 附带 `run`，是因为消费该事件的客户端需要播报"进入 {副本名}"，
  并按 `run_id` 去重。仅携带 `state` 时，客户端只能回退到自身缓存的那一份快照；
  国服弹窗发生的时刻尚未取得副本名，播报结果因此始终是"进入 未知副本"。
  `$defs/LiveEvent` 一直允许任何事件携带 `run`。
- `run_finished` 依据**存储行**的 `ended_at_utc` 判定，而不是依据状态机的当前状态。
  "收尾旧记录并在同一事件中开出新记录"在可观察的状态上无法区分，但它是两件事。
- `heartbeat` **不受** `SubscribeLiveEventsRequest.event_types` 过滤器影响，
  它只用于确认该订阅仍然存活。间隔由 `heartbeat_interval_ms`
  （1000–60000，默认 5000）决定，并在订阅应答里原样回显。

上表之外，契约中其余与实现不符的地方也已改为描述现状：
`$defs/Run` 增加 `pending_review` / `note`，`CreateManualRunRequest` 与
`CorrectRunRequest.changes` 增加 `note`，`BackupDatabaseRequest.target_path` 变为可选，
`Responses/BackupDatabase` 增加 `pruned_count`，错误码表增加
`ERR_IDEMPOTENCY_CONFLICT`。逐条见 [../contracts/CHANGELOG.md](../contracts/CHANGELOG.md)。

### 3.3 错误隔离

错误分为连接级和消息级，分别隔离处理。分帧错误（超长帧）不可恢复，答复一次后关闭该连接。
其余错误，包括非法 JSON、未知消息类型、业务拒绝与未预期的异常，都只产生一个错误信封，
连接继续服务。未预期的异常返回 `ERR_INTERNAL`，细节只写入本机日志，**不回传给客户端**。

另一种连接级情形是延迟应答超限。`SynthesizeSpeech`、`CheckDatabaseIntegrity`、`CheckUpdateNow`、
`PreviewRunImport`、`CommitRunImport`、`ExportCsv`、`ExportJson`、`BackupDatabase`、`ExportDiagnosticsReport`、
`ExportCandidateEvidence` 与 `DutyCommunity`（`MessageDispatcher.AsynchronousMessageTypes`）按延迟应答处理，
各自完成后再写回，以免排在其后的状态查询被阻塞。`DutyCommunity` 的本地动作（列出、保存、安装、应用来源更新、投稿前的检查等）
虽没有网络等待，也读写数据库，因此整个请求都交给线程池执行；`SynthesizeSpeech` 与 `CheckUpdateNow` 在读循环上只检查
请求内容（`CheckUpdateNow` 另按收到的顺序加入或发起那一次检查），读取语音设置、写入检查结果与读取状态都在离开读循环之后，
长时间持有写连接锁的工作不会借它们拖住同一连接上的状态轮询（2026-12-16 评审 M4）。
另有三种只在特定形态下延后（`MessageDispatcher.ShouldDefer`）：
`QueryHistorySelection` 只有建立选择集（冻结）的请求延后，翻页与 `release` 仍按收到的顺序在读循环上应答；
`BatchMutateRuns` 与 `PreviewRunRegionMigration` 只有指明暂存选择集（`selection_id`）时延后，直接列出 `runs` 的请求有
2000 条的上限，仍在读循环上应答。指明 `selection_id` 的批量变更在读循环上、按收到的顺序取下暂存的集合，
之后才交给后台执行，因此客户端随后发出的 `release` 不能撤回已受理的批量变更。

读循环上应答的只读请求（`MessageDispatcher.ReadOnlyMessageTypes`：状态轮询、历史与统计查询、设置的读取、
`GetCurrentRun` 与 `QueryHistorySelection`，完整列表见该集合）等待写连接锁最多 1 秒
（`SqliteDatabase.BoundGateWaits`，`ReadLoopGateWaitMs`），仍未取得时答可重试的 `ERR_DB_BUSY`（`database.busy`），
不改动任何内容，桌面端随后重新读取。暂存选择集的批量变更、区服迁移预览或导入提交可能持有写连接锁数秒，
这一上限使排在其后的统计、历史查询与状态轮询不会随之超时。其余请求（开始或停止抓包、切换游戏进程、确认校准、
导入校准码、角色档案、手动修改记录，以及其余延后请求交给后台之前的部分）照常等待写连接锁，不受这一上限约束：
这类请求可能已改动了一部分内容才读写数据库，中途拒绝会让其余部分无声地丢失。
`GetCurrentRun` 把已结束的记录收为空闲时不读写数据库（终止状态不持有记录），因此仍在上述只读请求之列。

后台执行的批量变更可能持续数秒，实时抓包写入优先：有一场记录正在进行时，指明 `selection_id` 的批量变更在开始前即答
可重试的 `ERR_DB_BUSY`（`history.batch.run_in_progress`）；执行中的批量变更（两种形态）、区服迁移及其预览、
永久删除与历史保留期清理在逐条处理之间检查，抓包线程上的写入等待写连接锁已达 200 ms（`SqliteDatabase.YieldToLiveCapture`）时
整个事务回滚，答 `ERR_DB_BUSY`（`history.batch.yielded_to_recording`），不改动任何记录、不写回执，可以相同 `request_id` 重试。
导入提交（`CommitRunImport`）同样在逐条写入之间以及扣减起始次数之前让步，应答的文案键为 `import.commit.yielded_to_recording`，
同样不保存任何内容。单条记录的更正（`CorrectRun`，包括随之改动自动记录区服的更正）是短小的工作单元，从不让步。计入"抓包线程上的写入"的不只是语义事件：`LiveProtocolPipeline.Accept` 处理每条报文期间的全部写库，
包括角色登录识别、解析错误、候选观察记录与共享校准的标记，都按实时写入登记等待（`SqliteDatabase.AnnounceLiveCaptureWaits`）。
由请求驱动、在持有管线锁期间写库的步骤同样登记为实时写入：状态机的每一步（`ApplyAndPublish`，不论由抓包线程施加，
还是由请求处理施加，例如确认校准或导入共享校准码之后重放校准卡片等待期间的报文、换用档案、结束已撤下档案的记录），
确认校准本身（会话行的更新与重放），开始抓包时载入角色识别密钥，以及停止抓包时结束进行中的记录并写出候选观察记录。
不止这些：任何线程持有管线锁期间等待写连接锁，都登记为实时写入（`SqliteDatabase.AnnounceWaitsUnder`），
例如保存采集设置、接受排队推断、拒绝或丢弃校准、导入校准码，以及共享校准后台任务的绑定与撤回。抓包线程排在管线锁上时
无人知道它在等待，持锁者若不登记，长时间的工作就不会让步（2026-12-16 评审 M5）。只等待片刻的读循环只读请求仍按 1 秒上限。
长时间的数据库工作因此也为它们让步；登记的等待从不受上述 1 秒上限约束，已推进状态机的一步不会中途被拒绝。
开始抓包时写入的采集会话行不在管线锁内、不登记，长时间的工作进行时开始抓包仍在这一行上等待它结束，
只有其后的角色识别密钥载入会让它让步。
备份、导出与完整性校验使用只读连接，不占用写连接锁（[data-model.md](data-model.md) 开头的连接参数）。

延后的应答按各自完成的先后写回，可能与请求的顺序不同，客户端只能按 `request_id` 对应。
同一连接上已受理而尚未应答（仍在处理，或已有结果尚未写出）的这类请求最多占 16 个名额（`PipeConnection.MaxDeferredResponses`）。
以下几类各自合占一个名额（`PipeConnection.GroupOf`）：

| 分组 | 成员 | 组内上限 | 超出组内上限时 |
|---|---|---|---|
| 更新检查 | 尚未应答的 `CheckUpdateNow`（等待同一次进行中的检查） | 16 | 关闭连接 |
| 整文件任务 | CSV/JSON 导出、数据库备份、诊断报告、候选证据导出（`MessageDispatcher.FileJobMessageTypes`，在同一个名额上逐个执行） | 16 | 关闭连接 |
| 提醒与宏 | `DutyCommunity` | 8（`MaxCommunityRequests`） | 答可重试的 `ERR_DB_BUSY`（`ipc.same_kind_busy`），连接保留 |
| 暂存批量变更 | 指明 `selection_id` 的 `BatchMutateRuns` | 2（`MaxStagedBatches`） | 同上 |
| 暂存区服迁移预览 | 指明 `selection_id` 的 `PreviewRunRegionMigration` | 1（`MaxStagedRegionPreviews`） | 同上；较早的预览即使已被客户端放弃，也在它结束之前拒绝新的预览，而不是让新预览在数据库上排队 |

其余延后请求各占一个名额。正常的客户端最多同时占用 12 个名额：四条语音（一条正在播报、三条排队，第五条当即被拒绝）、
一次完整性校验、一次导入、一次选择集冻结，以及更新检查、整文件任务、提醒与宏、暂存批量变更、暂存预览各一个名额；
其余的名额留给当即答复的拒绝（重复的完整性校验、导入或冻结），这些应答一经读取即释放名额。
名额用尽后再到达的延后请求（或更新检查、整文件任务超出组内上限时）Collector 不处理、不作应答，取消该连接并**立即关闭管道**，
尚未写出的应答随之丢弃，对端因此立刻看到连接断开并重连。这一上限是防止只发不读的对端让应答无限堆积的最后一道防线；
各项服务自身的准入限制（语音的有界队列、完整性校验与导入各自只允许一个在途任务，CSV/JSON 导出、数据库备份、
诊断报告与候选证据导出共用一个专用信号量、串行执行）不覆盖这种情形。此前已受理的请求不再写出应答，但仍执行到底
（`DutyCommunity` 的 `submit` 此时可能已在 GitHub 上建立 Issue），其中的变更要么整体提交、要么整体回滚，
可用原 `request_id` 重发以确认结果。桌面端在连接断开时令全部未完成的请求失败，然后重连；导出同样受这项连接准入上限约束。

CSV/JSON 导出以独立只读连接的同一读事务取得记录和附件。WAL 快照保持跨页结果一致，
不持有实时写入使用的数据库门闩；快照后的新增、删除和心得修订不混入该次导出。
编码与原子文件发布也在延迟任务中执行，普通状态请求仍由连接读循环受理。

## 4. Collector 内部线程模型

```
  [Npcap packet reader]                     逐帧轮询所选网卡，把原始帧交给重组缓冲
        │  raw frame（取重组锁）
        ▼
   ┌──────────────────────────┐
   │ FirstPacketBuffer        │               按四元组重组 TCP；有界：8 MiB / 4096 个报文 / 128 条流
   │ reassembly, lock _gate   │
   └──────────────────────────┘
        ▲  Pump（取重组锁：解码、Oodle 解压）
        │
  [Owned TCP decoder]                       每 50 ms 读一次系统 TCP 表并筛出游戏连接；
        │                                   游戏的监听端口每秒重读一次
        │  DecodedMessage，连接结束与方向放弃的标记
        ▼
   ┌──────────────────────────┐  bounded
   │ DecodedMessageQueue      │               默认 4096 条，满则丢最旧并计数
   │ cap = N, drop-old        │
   └──────────────────────────┘
        │
        ▼
  [mentor-recorder-parser]                  单线程消费、判定、写库、发事件
   ┌──────────────────────────┐
   │ parser / state machine   │
   │ SQLite / live events     │
   └──────────────────────────┘
        │
        ▼
   ┌──────────────┐
   │ IPC server   │  每连接一个读写任务
   │ (named pipe) │  广播 Event 给订阅者
   └──────────────┘
```

规则：

1. **抓包侧的两条线程不解析语义事件、不写数据库**。读取线程（`Npcap packet reader`）逐帧轮询 Npcap，
   在重组锁（`FirstPacketBuffer` 的 `_gate`）内把原始帧交给重组缓冲。重组缓冲有界（`FirstPacketLimits`：
   8 MiB、4096 个报文、128 条流），超出预算时释放尚未确认归属的流，从不等待；只有正在解码的游戏连接耗尽预算时，抓包才按故障结束。解码线程（`Owned TCP decoder`）
   每 50 ms 读一次系统 TCP 表，游戏的监听端口每秒另读一次，表中出现新的连接时立即重读（筛选规则见
   [state-machine.md](state-machine.md) §3.6 第 1 条）；它在同一把锁内解码并做 Oodle 解压，因此解压期间读取线程
   等待这把锁，到达的报文由 Npcap 的缓冲承接。解码线程还写连接结束等诊断日志，并短暂取采集控制器的锁；
   连接结束与方向放弃的报告在重组锁释放之后进行。
2. **有界队列（bounded queue）**：容量固定（默认 4096 条）。队列满时按
   *丢弃最旧* 策略丢包，并在 `CaptureStatus.packets_dropped` 中累计。被丢弃的位置不由解码线程上报，
   而由解析线程在下一条幸存消息之前、按观察顺序交给状态机（一次序号缺口）；之后再无幸存消息时，在停止时一并交出。
   **绝不无界增长**，绝不因为背压而阻塞解码线程。
3. **解析线程单线程**：同一个消费者线程完成协议解析、状态机推进、自动记录写入数据库与
   实时事件发布。抓包顺序因此不会在自动记录链路中被重排，也便于开展确定性重放测试
   （`tools/fixture-replay`）。
4. **自动抓包路径单写入者**：自动记录由上面的消费者线程顺序写入 SQLite。
   `journal_mode = WAL`，`synchronous = FULL`，`busy_timeout` 有限重试后返回 `ERR_DB_BUSY`。
5. **原始负载不落盘**：队列元素在解析后立即释放。诊断日志只记录长度、方向、时间戳、
   opcode 编号等元数据，绝不记录报文正文。详见 [privacy-boundary.md](privacy-boundary.md)。
6. **时间**：所有落库时间为 UTC ISO-8601（毫秒精度）；所有**时长**由单调时钟
   （`Stopwatch` / `QueryPerformanceCounter`）测得，绝不用两个墙钟时间相减，
   以免系统时间调整或夏令时导致负时长。

## 5. 判定流程（概览）

完整规则见 [state-machine.md](state-machine.md)，要点如下：

- 只有在协议档案状态为 `VERIFIED` 时才解析任何字段；否则 **fail-closed**。
- `CONTENT_FINDER_POP` 且 `roulette_id == mentor_roulette_id` 才进入 `MENTOR_MATCHED`。
- 进程重启时未完结的记录一律收尾并标记待复核：已进本的记为 `INTERRUPTED_PENDING_REVIEW`，
  从未进本的记为 `CANCELLED_BEFORE_ENTRY`；**永远不会自动判为 COMPLETED**。

## 6. Fail-closed 策略

本软件的默认行为是"不确定就不记录"。

| 情形 | 行为 |
|---|---|
| 未安装 Npcap | `ERR_NPCAP_MISSING`，显示安装指引；运行中的软件不下载、不内置（安装程序在缺少 Npcap 时的下载见 [privacy-boundary.md](privacy-boundary.md) §8.5） |
| 游戏未运行 | `ERR_FFXIV_NOT_RUNNING`，不启动抓包 |
| 客户端版本未知 / 无对应协议档案 | `ProfileStatus = UNSUPPORTED_BUILD`，`ERR_PROFILE_UNSUPPORTED`，**不解析任何报文，不写入任何记录**。例外是设置 `capture.allow_without_profile` 或 `capture.candidate_validation_enabled` 开启、或本机校准进行中：抓包以只计数的模式启动，状态机不启动，同样**不写入任何记录**（[capture-diagnostics.md](capture-diagnostics.md) §1.0、§1.1；[state-machine.md](state-machine.md) §0） |
| 档案存在但未经证据验证 | `ProfileStatus = UNVERIFIED`，同样不用于自动记录 |
| 关键字段缺失（如无法确定 `content_id`） | 记录 `detection_confidence` 降级，字段留 `NULL`，不猜测 |
| 队列溢出，或一条游戏连接的某一方向被放弃（该方向本次会话交出过当前档案能解析的报文；尚无任何方向交出过时任一方向均算，见 [state-machine.md](state-machine.md) §7.5），导致事件丢失 | 进行中的记录以低置信度收尾：已进本的为 `INTERRUPTED`，尚未进本的为 `CANCELLED_BEFORE_ENTRY` 并标记待复核；不补全。被放弃方向的会话累计数单独不结束任何记录；网卡丢包只按承载过游戏连接的路径计入，少量丢包只降级：自动路径计划中从未承载过游戏连接的可选网卡读取失败或持续丢包时只关闭这一条路径，抓包照常进行；所选网卡，以及本次会话中承载过游戏连接的可选网卡，读取失败或持续丢包（超过 64 个且超过已收报文的 5 %）时抓包按故障结束，进行中的记录按错误停止收尾（[state-machine.md](state-machine.md) §3.3），经故障退避后重新打开全部路径 |
| 数据库完整性校验失败，或数据库无法打开 | `ERR_DB_INTEGRITY`（被其他程序占用时为 `ERR_DB_BUSY`），采集服务拒绝启动（退出码 3，IPC 管道不会打开），错误信息给出数据库文件位置并提示先复制一份留底；原因同时写入本机日志（`startup/open_failed`） |

**绝不**在没有证据的情况下猜测 opcode 或结构偏移。协议档案的证据要求见
[protocol-profile-format.md](protocol-profile-format.md)。

## 7. 组件与目录

### 7.1 Collector 内部组件

| 组件 | 路径 | 职责 | 关键类型 |
|---|---|---|---|
| Capture | `src/Collector/Capture/` | Npcap 检测（**每次开始监听都重新枚举设备列表**）、适配器枚举、游戏进程定位（内核进程表，不打开进程句柄）、经 SharpPcap 的只读 Npcap 读取（**不使用 raw socket**）、Machina 封装（系统 TCP 表、Oodle、报文解码）、FFXIV 分帧、有界队列、抓包诊断、Oodle 临时副本清单与回收 | `NpcapDetector` `AdapterEnumerator` `GameProcessLocator` `ProcessTable` `ProcessImagePath` `NpcapPacketReader` `MachinaCaptureSource` `FfxivFraming` `DecodedMessageQueue` `CaptureController` `CaptureDiagnosticsSnapshot` `SanitizedDiagnosticsReport` `CaptureCli` `OodleTempCopyCleaner` |
| Protocol / Decoded | `src/Collector/Protocol/Decoded/` | 抓包与解析之间**唯一**的交接类型 | `DecodedMessage` `IDecodedMessageSink` |
| Protocol / Profiles | `src/Collector/Protocol/Profiles/` | 档案加载、Schema 校验、规范化哈希、目录扫描与 `AMBIGUOUS`、按 `region`+`game_build` 选档 | `ProfileLoader` `JsonSchemaValidator` `CanonicalJson` `ProfileValidationReport` `ProfileCatalog` `ProfileSelector` `ProtocolProfile` |
| Protocol / Parsing | `src/Collector/Protocol/Parsing/` | 字节 → 语义事件，记录判定所用的报文**零硬编码 opcode**；按内容识别的常量（国服与国际服的通关结算，以及副本开始宣布与剩余时间，见 [protocol-profile-format.md](protocol-profile-format.md) §12、§13）集中在 `DutyClearSignal` 与 `DutyStartSignal`；只供悬浮窗副本阶段使用的国服战斗报文常量集中在 `CnDutyCombatPackets`，副本指挥与场地消息的常量在 Protocol / Pipeline 的两个阶段跟踪器中（均不影响记录，见 [protocol-profile-format.md](protocol-profile-format.md) §15）；拒绝分类与有界错误环 | `ProfileMessageParser` `DutyClearSignal` `DutyStartSignal` `CnDutyCombatPackets` `ParserError` |
| Domain / Events | `src/Collector/Domain/Events/` | 实时解析与离线重放共用的语义事件、方向和去重键 | `SemanticEvent` 及其子类、`EventKey`、`PacketDirection` |
| Protocol / Pipeline | `src/Collector/Protocol/Pipeline/` | 连接抓包 → 解析 → 状态机 → 存储 → 实时事件各环节；语义事件到数据库行的**唯一**路径；角色登录识别；悬浮窗的副本阶段跟踪（不参与判定，[state-machine.md](state-machine.md) §3.15）及其按客户端版本学到的载体映射 | `LiveProtocolPipeline` `SemanticEventProcessor` `ICaptureLifecycleListener` `CharacterLoginRecognizer` `IDutyStage` `HolminsterDutyStage` `KeeperOfLakeDutyStage` `DutyStageCalibration` `DutyStageCalibrationStore` |
| Protocol / Calibration | `src/Collector/Protocol/Calibration/` | 本机自校准：观察模板与报文、形成草稿、写出本机协议档案（[protocol-profile-format.md](protocol-profile-format.md) §11） | `CalibrationCoordinator` `CalibrationObserver` `CalibrationDraft` `CalibrationEvidenceStore` `LocalProfileWriter` `PreparedLocalProfile` |
| Protocol / Sharing | `src/Collector/Protocol/Sharing/` | 共享校准：分享码、共享索引与校准的下载和核验、公开证据收集（[privacy-boundary.md](privacy-boundary.md) §8） | `ShareCode` `SharedCalibrationClient` `SharedCalibrationSession` `SharedCandidateVerifier` `CalibrationEvidenceCollector` |
| Domain | `src/Collector/Domain/` | 状态机与判定规则、领域模型、变更规则、统计模型、单调时钟；变更拒绝只携带类型化业务原因及上下文 | `MentorRunStateMachine` `StateCommand` 及其子类、`ProfileBinding` `BoundedDedupSet` `MentorRun` `RunEvent` `RunRevision` `RunMutationRules` `RunRuleViolationException` |
| Application / Mutations | `src/Collector/Application/Mutations/` | 调用领域规则，将业务拒绝转换成既有错误契约；保留校验优先级及服务中原有的事务边界 | `RunMutationValidation` |
| Contracts / Errors | `src/Collector/Contracts/Errors/` | 错误码和契约异常的唯一实现，由应用服务与适配器使用，IPC 负责序列化 | `ErrorCodes` `CollectorException` |
| Contracts / Texts | `src/Collector/Contracts/Texts/` | 由 `contracts/collector-texts.json` 生成的文案目录（[../contracts/collector-texts.md](../contracts/collector-texts.md)）；面向用户的句子以键与参数传递 | `CollectorTexts` `UserText` |
| Storage | `src/Collector/Storage/` | SQLite 访问、迁移、完整性校验、仓储、append-only 修订写入 | `SqliteDatabase` `MigrationRunner` `Run*Repository` `RunMutationService` |
| Reference | `src/Collector/Reference/` | 副本 / 职业名称映射的加载、版本选择与回退（内嵌资源） | `DutyCatalog` `JobCatalog` |
| Replay | `src/Collector/Replay/` | 两种离线重放：语义事件测试样本、解码报文测试样本 | `ReplayFixture` `FixtureReplayRunner` `DecodedFixture` `DecodedReplayRunner` |
| Recovery | `src/Collector/Recovery/` | 启动时扫描未完结记录：已进本的 → `INTERRUPTED_PENDING_REVIEW`，从未进本的 → `CANCELLED_BEFORE_ENTRY`（待复核）；并一次性改正早期版本写下的未进本却记为中断或结局未知的记录 | `CrashRecoveryService` |
| Ipc | `src/Collector/Ipc/` | 命名管道服务端、分帧、信封编解码、消息分发、幂等、实时事件总线 | `PipeServer` `PipeNaming` `FrameCodec` `MessageDispatcher` `LiveEventBus` |
| Capture / Validation | `src/Collector/Capture/` | 显式开启的被动验证会话：脱敏 opcode 级 trace、标记、保留策略（最近 10 次会话 / 7 天）、界面会话 2 小时上限 | `CaptureValidationController` `CaptureTraceRunner` `CaptureTraceSink` |
| Export | `src/Collector/Export/` | CSV / JSON 导出、数据库备份与保留 | `RunExporter` `BackupService` `ExportPaths` |
| Import | `src/Collector/Import/` | 历史导入：读取 CSV、JSON 备份与 XLS 等来源，规范化为候选记录、查重，预览与提交（导入来源表与查重规则见 [data-model.md](data-model.md)） | `RunImportService` `RunImportSourceParser` `RunImportCandidateNormalizer` `ImportedHistoryMaintenance` |
| Speech | `src/Collector/Speech/` | 在线语音播报：设置与密钥（DPAPI）保存、合成请求、音频缓存（[privacy-boundary.md](privacy-boundary.md) §8） | `OnlineSpeechService` `OnlineSpeechClient` `SpeechCache` `SpeechKeyStore` `SpeechSettingsStore` |
| Community | `src/Collector/Community/` | 「提醒与宏」（[duty-community.md](duty-community.md)）：本地条目的保存、关联校验、导入与导出（数据库表见 [data-model.md](data-model.md)「副本社区内容」）；共享库的读取（GitHub 公开仓库，读取慢或失败时改读 GitCode 镜像，只在允许共享库联网时进行；同一次刷新另读 `likes.json` 中的点赞数，只随第一页应答交给桌面端）；投稿时的 GitHub 设备登录与 Issue 提交（令牌以 DPAPI 加密保存在本机；只有采集服务启动时设置了 `MENTORRECORDER_COMMUNITY_CLIENT_ID` 才可用，发布版本不设置，玩家走浏览器投稿）。全部经由 `DutyCommunity` 一种消息；本地动作在读循环上同步完成，联网动作在等待网络期间离开读循环（§3.3）；对外请求的边界见 [privacy-boundary.md](privacy-boundary.md) §8 | `CommunityWorkspace` `CommunityLibrary` `CommunityGithub` `CommunityHttp` `CommunityContent` |
| Diagnostics | `src/Collector/Diagnostics/` | 结构化轮转日志（**无报文正文**）、速率估计、父进程看门狗（§2.2）；导出诊断报告时读取 Windows「应用程序」事件日志中最近 7 天桌面端的无响应事件（Application Hang 1002 与 Windows Error Reporting 1001，至多 32 条），以及桌面端报告的显示状态，写入报告的内容见 [privacy-boundary.md](privacy-boundary.md) §9 | `RotatingFileLogger` `ExponentialRateEstimator` `ParentProcessWatchdog` `DesktopHangReading` `WindowsDesktopHangLog` `DesktopReportState` |
| Update | `src/Collector/Update/` | 更新检查（每个进程启动后检查一次，距上次检查不足 1 小时则跳过，之后每 24 小时最多一次并附加 0–2 小时随机抖动；先读 GitHub 发布元数据，失败时回退 GitCode，[privacy-boundary.md](privacy-boundary.md) §8.4）；用户要求时下载新版本的安装程序，从不执行（§8.6）。网络请求只经由 `UpdateCheckClient.cs`：从 GitHub 下载时，两个请求按 `ReleaseAsset(version)` 判定每一跳，`github.com` 上只接受本项目该版本的发布目录，其余只接受 `AssetHosts` 中的两个发布资产主机，比检查所用的 `*.githubusercontent.com` 更窄；从 GitCode 镜像下载时按 `MirrorAsset(version, 文件名)` 判定，只接受该版本这一附件的 `api.gitcode.com` 地址、`gitcode.com` 上的下载地址，以及 `file-cdn.gitcode.com` 上本项目编号（`GitCodeProjectId`，11065764）下的同名文件，传输层另以 `IsMirrorTransportUri` 再核对一次镜像地址。`UpdateDownloadTransfer.cs` 先取公布的 SHA-256，再把安装程序写入数据目录下 `updates\` 的 `.part`，核对一致才改名，改名后对保留的文件再算一次 SHA-256，仍一致才报告 `READY`。`UpdateDownloadFiles.cs` 在使用 `updates` 期间以不共享删除的方式持有该文件夹的句柄（`CreateFileW`，不跟随重解析点），文件夹是重解析点时拒绝。`UpdateDownloadService.cs` 同一时刻只运行一个后台任务，上一个任务完全结束之前、以及距上一次开始不足 `UpdateDownloadLimits.StartInterval`（5 秒）时不开始新的下载；`CollectorHost.ApplyCaptureSettings` 在 `update_check_enabled` 关闭时调用 `Withdraw()`，停止进行中的下载并删除已就绪的安装程序。下载不经过抓包线程与数据库；`StartUpdateDownload` / `CancelUpdateDownload` 在读循环上立即应答，进度经 `GetStatus` 读取；采集服务停止时取消进行中的下载，最多等待 5 秒 | `UpdateCheckClient` `UpdateCheckService` `UpdateDownloadService` `UpdateDownloadTransfer` `UpdateDownloadFiles` `UpdateChecksum` |

### 7.2 自动记录的数据流

```
FirstPacketMonitor + Machina.FFXIV（读取线程与解码线程，见 §4）
   │  DecodedMessage
   ▼
DecodedMessageQueue（有界，默认 4096，满则丢最旧并计数；恰好一个消费者线程）
   ▼
LiveProtocolPipeline（会话守卫；会话内换用档案只在两场记录之间进行，见 state-machine.md §7.4）
   ▼
ProfileMessageParser（档案驱动）──► SemanticEvent
   ▼
SemanticEventProcessor
   ├─► MentorRunStateMachine（state-machine.md 的规则）
   └─► SQLite（mentor_runs / run_events / run_revisions / parser_errors）
   ▼
LiveEventBus（每订阅者 256 条有界缓冲）
   ▼
命名管道 ──► MentorRecorder.Desktop.exe
```

选不到可用档案时，`LiveProtocolPipeline` 转为**只计数的接收端**：
不创建状态机、不创建解析器、不写入任何记录。详见
[state-machine.md](state-machine.md) §7。

### 7.3 仓库目录

```
src/Collector/          C# Collector（见 7.1）
src/Desktop/            C++20 / Qt 6 Quick 桌面端（cpp/ + qml/ + resources/）
contracts/              IPC 契约（JSON Schema + 错误码 + CHANGELOG）
protocol-profiles/      协议档案（国服 cn.2026.08.05 与国际服 global.2026.11.03 为 VERIFIED，各附一份仅含假设的 *.candidate.json；两区服的其他版本与 tc 是 unsupported 占位；synthetic 仅供离线测试；oodle-signatures 为 Oodle 特征说明）
data/duties/            副本名称与分类映射（国服、国际服、繁中服各一份，含生成器产出与合成样例）
data/duty-guides/       「提醒与宏」的副本攻略链接对照表
data/jobs/              职业名称映射
data/roulettes/         随机任务编号与名称
data/i18n/              界面语言的游戏名称显示表（只用于显示）
migrations/             SQLite 迁移脚本
installer/              Inno Setup 安装程序脚本与语言文件
.github/                CI 与镜像同步工作流、依赖更新配置、Issue 模板
tests/Collector.UnitTests/         C# 单元测试（按 src/Collector 的模块分目录，共用替身在 TestSupport/）
tests/Collector.IntegrationTests/  真管道 / 真数据库的集成测试（同上分目录）
tests/Desktop.Tests/               Qt Test 的桌面端测试（按桌面端职责分目录，共用辅助在 support/）
tests/Fixtures/         语义事件固件 / decoded 解码报文固件 / ipc-requests 请求样本 / import 导入样本
tools/duty-data-generator/         副本数据生成器
tools/fixture-replay/              固件重放说明（重放本身是 Collector 的模式）
tools/protocol-profile-validator/  档案校验器（validate.py）
tools/static-boundary-check/       硬边界静态检查
tools/architecture-boundary-check/ 模块依赖方向检查及正反例自测
tools/security-quality/            依赖与安全质量门禁（security-quality.ps1 调用）
tools/package-verification/        打包、安装程序、OCR 组件与验证脚本的自测
tools/collector-texts/             采集服务文案目录的生成与核对
tools/import-templates/            内置导入模板生成脚本的离线自测
tools/lucide-icons/                内置 Lucide 图标的生成与来源核对
tools/candidate-evidence/          候选证据导出文件的离线字段推导
tools/oodle-signature-finder/      Oodle 特征查找（维护者工具）
tools/shared-calibration/          共享校准公开仓库的发布工具与工作流源文件
tools/release-mirror/              CI 中把 Release 与仓库引用同步到 GitCode 镜像的工具
tools/LocalAiOcr/                  离线 OCR 组件的构建脚本与自测
docs/                   本目录
scripts/                PowerShell 环境自检、构建、测试、验证、打包
```

> 公开仓库包含测试、工具、合成档案与全部脚本，克隆后可完整构建与验证。
> 不纳入仓库的内容见 `.gitignore`：构建输出、各类日志、设计原型（`DOC/`），以及只保留在维护者本机的
> 工作文档（`openspec/`、`docs/plans/`、`docs/reviews/`、`docs/diagrams/`）与本地代理配置（`.claude/`、`.superpowers/`）。
> 合成档案与测试材料同样不会进入发行包，`scripts/package.ps1` 对此设有断言。

### 7.4 Desktop 工作流归属

| 组件 | 状态及职责 | 协作边界 |
|---|---|---|
| `HistoryController` | 历史列表/筛选、选中与待复核记录、修订和事件加载、变更请求及一次修订冲突重试 | 通过 `IBackend` 查询和变更；拥有模型与快照，以自身作为异步回调上下文 |
| `StatisticsController` | 仪表盘、趋势窗口与桶、近 7/30 天计数、副本选项、副本/职业统计模型、成就基线请求 | 先采纳统计并发送通知，再通知总控更新相关状态，最后完成回调 |
| `AppController` | 保留 QML 属性/槽/信号投影，协调导航、导出筛选、心得、结果提示和 TTS | 不再保存历史/统计的第二份状态；TTS 上下文在记录结束回调之前更新；监督器由入口提供 |
| `RunCompletionCoordinator` | 拥有完成事件的刷新顺序、结果/心得提示队列、会话去重和上下文代次 | 通过窄回调请求刷新/恢复登记，通过信号请求提示与播报；不依赖 AppController、QML 或语音实现 |

两个工作流控制器借用后端及其回复对象，可以在没有 QML 引擎、AppController 或本地
Collector 的情况下单独测试。后端销毁时清除模型中的借用引用，回复回调依附控制器的
QObject 生命周期。生产部署仍为 Desktop 与 Collector 两个进程。

完成协调器位于 `cpp/workflows/`，由仅依赖 Qt Core 的 `MentorRecorderCompletion` 编译，
有不链接 DesktopLib 或 QML 的独立测试。`cpp/transport/` 收拢后端与命名管道客户端，
其中分帧、命名与构建口味（`BuildFlavour.h`）另由 `MentorRecorderIpcWire` 编译，只使用 Qt Core 和本机 Windows 身份 API。
业务后端适配器仍复用界面本地化实现，不能据目录归组声称整套传输层已完全独立。
浮窗与校准 QML 分别归入 `qml/overlay/`、`qml/calibration/`，原类型名和资源别名保持兼容。

批量历史变更由服务返回 `BatchRunMutationOutcome`。存储层的 `BatchMutationReceiptCodec`
负责兼容既有幂等回执，IPC 再渲染原有响应字段；重放不重复发布统计失效事件。

`scripts/build.ps1`、`scripts/test.ps1` 与 `scripts/verify.ps1` 共用可选环境变量 `MR_BUILD_DIR`，
开发口味的默认目录为 `build/`，相对路径相对仓库根目录解析。`scripts/verify.ps1` 因而可以在
同一个新目录中完成构建、Collector 部署及 CTest 验证；它调用只读取 `MR_BUILD_DIR` 的 `static-analysis.ps1` 时，
临时把该变量设为本次验证的构建目录，结束后恢复调用方的原值。带 `-Distribution` 时，这三个脚本在 `MR_BUILD_DIR`
未设置时使用 `build-distribution/`，它解析为 `build/` 时（不区分大小写、忽略末尾的斜杠）在启动时即拒绝。
`scripts/package.ps1` 同样默认在 `build-distribution/` 中构建正式口味，只在调用方显式设置 `MR_BUILD_DIR` 时改用该目录
（指向 `build/` 时拒绝），并在验证与构建期间把 `MR_BUILD_DIR` 设为自己的目录，结束后恢复调用方的原值
（[build-and-package.md](build-and-package.md) §3.7）。
架构门禁的反向自测由现有 Python 工具发现流程执行。

## 8. 阶段计划 / Phase plan

| Phase | 名称 | 交付内容 | 完成判据 | 状态 |
|---|---|---|---|---|
| **0** | 仓库与依赖基线 | 目录骨架、`Directory.Build.props`、解决方案、最小 Collector、xunit 冒烟测试、IPC 契约（Schema + 错误码）、全部文档、静态边界检查、PowerShell 脚本、许可证结论 | `dotnet build` / `dotnet test` / 边界检查 / Qt 工具链冒烟编译全部通过 | **已完成** |
| 1 | 存储与桌面壳 | SQLite schema + 迁移、`src/Desktop/CMakeLists.txt` 与 QML 壳、Collector 侧数据访问层、**手工补录与更正、统计、导出与备份、命名管道服务端与全部消息、离线测试样本重放、崩溃恢复** | 建库、迁移、往返读写有测试；Qt 应用可启动并显示空仪表盘；契约中每个 `message_type` 至少一条正例与一条错误例；测试样本重放可复现全部终态且重复执行不产生重复数据 | **已完成** |
| 2 | IPC 打通 | 命名管道服务端与 Qt 客户端、信封编解码、幂等表、全部只读消息 | 契约用例（每个 `message_type` 至少一条正例 + 一条错误例）通过 | **已完成** |
| 3 | 手工补录与统计 | `CreateManualRun` / `CorrectRun` / `SoftDeleteRun` / `RestoreRun` / `GetRunRevisions`、四类统计接口、导出与备份 | 统计定义中的基准用例通过；修订链 append-only 有测试 | **已完成** |
| 4 | 抓包与判定 | Npcap 检测、Machina 封装（**仅 WinPCap 模式**）、协议档案加载与校验、`--replay-decoded`、实时解析器、状态机、SQLite 与 IPC 的连接 | 离线测试样本回放与合成流量集成测试可复现状态迁移与入库；无真实 opcode 时保持 fail-closed | **已完成**（离线判据；真机部分见 Phase 5） |
| 5 | 打包与联调 | `package.ps1`、发布布局、TTS、真机验证 | 弹窗到离开的流程已在真机上验证。国服的通关结算按内容识别，只在一种副本的一局通关中实测；离开副本前没有收到它时以"未知 · 待复核"收尾 | **进行中** |

> 阶段编号沿用本表：**抓包与协议解析是 Phase 4**。
> Phase 4 的"完成"指离线判据（测试样本重放 + 合成流量集成测试）全部通过。
>
> **两个状态词只有一个规范来源，本文档不复述取值**：
> `LIVE_CAPTURE_STATUS` 是 `CaptureDiagnosticsSnapshot.LiveCaptureStatus`，
> 由 `MentorRecorder.Collector.exe --capture-doctor --json` 读取；
> `PROTOCOL_PROFILE_STATUS` 写在
> [`../protocol-profiles/README.md`](../protocol-profiles/README.md) 的顶部标记里，
> 由 `scripts/package.ps1` 从该处读入 `BUILD-METADATA.json`。
> 在正文中复述取值曾造成三份互相矛盾的文档，因此不再采用该做法。

## 9. 与本文档一起阅读

- [data-model.md](data-model.md) —— 数据库表结构与字段语义
- [state-machine.md](state-machine.md) —— 状态机与结果判定
- [statistics-definitions.md](statistics-definitions.md) —— 统计口径（固定不可改）
- [manual-correction.md](manual-correction.md) —— 手工补录与更正规则
- [privacy-boundary.md](privacy-boundary.md) —— 硬边界与合规
- [protocol-profile-format.md](protocol-profile-format.md) —— 协议档案格式与证据要求
- [capture-diagnostics.md](capture-diagnostics.md) —— 抓包诊断与故障排查
- [build-and-package.md](build-and-package.md) —— 工具链与构建
- [live-validation-guide.md](live-validation-guide.md) —— 真机验证流程
- [third-party-licenses.md](third-party-licenses.md) —— 第三方许可证与本项目许可证结论
