# 抓包诊断 / Capture Diagnostics

> **状态词只有一个规范来源，本文档不复述取值。**
> `LIVE_CAPTURE_STATUS` 即 `src/Collector/Capture/CaptureDiagnostics.cs` 中的
> `CaptureDiagnosticsSnapshot.LiveCaptureStatus`。查询本机构建的状态词，
> 应执行 `MentorRecorder.Collector.exe --capture-doctor --json` 并读取其
> `live_capture_status` 字段，或查看诊断页顶部的同一取值。`scripts/verify.ps1` 与
> `scripts/package.ps1` 断言的同样是该字段，而非任何文档中的字面量。
> 仓库级 `PROTOCOL_PROFILE_STATUS` 记录在
> [`../protocol-profiles/README.md`](../protocol-profiles/README.md) 的顶部标记中，
> 由 `package.ps1` 读入 `BUILD-METADATA.json`。
>
> 状态词描述的是该链路在真实流量上已被验证到的程度。它**不**改变 fail-closed
> 规则：仅与本机区服、版本精确匹配的 `VERIFIED` 档案会被用于自动记录，
> 其余一律不解析、不写入记录。真机验证流程参见
> [live-validation-guide.md](live-validation-guide.md)。

本文件说明采集服务如何自检抓包链路、对外暴露哪些指标，以及常见故障的排查方法，
供需要定位抓包问题的用户与维护者查阅。相关的 IPC 消息为 `GetCaptureStatus`、
`ListCaptureAdapters`、`RescanCapturePaths`、`GetProtocolProfileStatus`、`StartCapture`、`StopCapture`、`SelectGameProcess`，
以及 `SubscribeLiveEvents` 中的 `CaptureStatusChanged` / `DiagnosticsMessage`。

## 0. 缺少 Npcap 与游戏进程时的行为

在既未安装 Npcap、也未运行游戏的机器上，下表所列的返回值是预期的 fail-closed 表现，
而非功能尚未接通。错误地报告成功会使用户误以为正在自动记录，这是本软件最严重的错误表现。

| 消息 | 该环境下的返回 |
|---|---|
| `GetCaptureStatus` | `state = STOPPED`、`npcap_installed = false`、`ffxiv_running = false`、`profile_status = NONE`、`last_error_code = "UNAVAILABLE"`、`monitor_type = "WinPCap"`、`injected_hook_enabled = false`、`queue_capacity = 4096` |
| `ListCaptureAdapters` | `npcap_installed = false`、`install_hint` 为 §2 的安装指引、`adapters` 为**本机真实网卡列表**（IP 已按 /24 打码）；除此前手动选过、仍已启用且有 IPv4 地址的网卡（`capture.adapter_id`，§4 第 1 条）外，**不推荐任何网卡** |
| `GetProtocolProfileStatus` | `status = NONE`，`message` 说明 fail-closed 规则与手工补录途径 |
| `RescanCapturePaths` | 与 `GetCaptureStatus` 相同；没有正在运行的抓包可检查，只清除自动跟随的重试间隔与所选网卡未列出时的快速重试计数，并结束已用尽（`FAILED`）的路径恢复（该环境下仍无法启动） |
| `StartCapture` | `ERR_NPCAP_MISSING`（`details.capture = "UNAVAILABLE"`、`details.npcap = "NOT_INSTALLED"`） |
| `StopCapture` | `ERR_CAPTURE_NOT_RUNNING` |
| `GetStatus` | 除 `capture` 外，另有 `game`、`npcap`、`oodle_mode`、`reads_game_executable`，以及可选的 `update`（更新检查的结果，见 [privacy-boundary.md](privacy-boundary.md) §8.4；该环境下取不到版本号，`update_available = false`） |

> **与 Phase 1 的差别**：即使 Npcap 未安装，`ListCaptureAdapters` 也会列出网卡。
> 枚举网卡不依赖驱动，将本机网卡与安装指引一并呈现比返回空列表更有价值。
> 但此时除用户此前手动选过的网卡外**不推荐任何网卡**。缺少游戏连接即无从判断，任意推荐只会造成抓包看似运行、
> 实则未捕获任何流量的假象。

`monitor_type` 与 `injected_hook_enabled` 是硬边界常量，可在运行时随时核对。

## 1. 启动前的检查（按顺序，任一失败即停止）

| # | 检查 | 失败时 |
|---|---|---|
| 1 | Npcap 是否可用（安装 + WinPcap 兼容模式 + 权限） | `ERR_NPCAP_MISSING`（`details.npcap` 给出具体原因，见 §2） |
| 2 | FFXIV 进程是否在运行，且已锁定要记录的客户端 | `ERR_FFXIV_NOT_RUNNING`（`retryable = true`）。有客户端在运行但正等待选择（`game_selection_required = true`，见 §3）时同样返回该码，并提示先在「记录对象」中选择游戏窗口 |
| 3 | 能否枚举到至少一个网卡 | `ERR_NPCAP_MISSING`（`details.adapters = 0`） |
| 4 | 能否确定要用哪张网卡 | `ERR_BAD_REQUEST`，`field = "adapter_id"`（**不推测**，要求手动选择） |
| 5 | 协议档案是否 `VERIFIED` | `ERR_PROFILE_UNSUPPORTED` |

> 相对 Phase 1 文档，检查顺序有一处调整：**进程检测排在网卡枚举之前**。
> 判断哪张网卡承载游戏流量需要按系统 TCP 表过滤，
> 而过滤的前提是已知游戏进程的 PID，否则第 3、4 步无法进行。

自动跟随（每秒一次）因第 5 步被拒后，只要仍是同一个客户端、档案仍不可用，之后的每次轮询只重新判断档案，
不再重复第 1、3、4 步的 Npcap 检测与网卡枚举；档案变为可用（例如校准已启用、共享校准已绑定）后的下一次轮询照常完整检查并启动。
手动开始仍按上表顺序完整检查。日志 `adapter_preference_stale` 只在所记住的网卡不再承载游戏这一情形出现或变化时写一次。

### 1.0 第 5 步的例外之一：本机校准

自 0.3.0 起，当没有档案匹配当前版本、但随包目录中存在同区服且带 `calibration` 段的
`VERIFIED` 模板时，第 5 步不再拒绝启动，而是让抓包以计数模式启动并进入本机校准。
目录歧义（`AMBIGUOUS`）、档案加载失败、区服未知，以及
`capture.auto_calibration_enabled = false` 时，仍然返回 `ERR_PROFILE_UNSUPPORTED`。

校准期间 `CaptureStatus.profile_status` 保持 `UNSUPPORTED_BUILD`，`calibration.state`
取 `OBSERVING` / `READY` / `BLOCKED`，`warnings` 中给出需要校准的提示（`capture.warning.recalibrating`）。
用户确认后，采集服务写出本机档案、重新读取目录，并在当前会话内绑定解析器；
`calibration_bound_at_utc` 记录该时刻，解析计数从零开始。绑定时，卡片等待确认期间本会话见到的、
该档案所声明的报文，以及与通关结算、副本开始宣布或剩余时间完全相符的报文（只在国服与国际服档案下比较，繁中服不比较）
（[protocol-profile-format.md](protocol-profile-format.md) §12、§13；紧跟在另一条已保留的开始宣布或剩余时间之后的剩余时间不保留），
按原顺序先交给新的解析器（[state-machine.md](state-machine.md) §0），
因此绑定后的解析计数包含这些补交的报文；其间的队列溢出、游戏连接全部中断与连接方向被放弃
按发生的位置夹在这些报文之间，一并交给新的状态机。
存在模板但抓包尚未运行时，`calibration.state` 为 `WAITING`。

补丁后的 exe 没有精确匹配的 Oodle 签名档案时，`oodle_signature_source = pattern-fallback`
表示同区服最新 `VERIFIED` 档案的模式在新 exe 上重扫成功
（protocol-profiles/oodle-signatures/README.md）。该字段仍为 `builtin` 则表示模式匹配同样失败，
国服客户端此时通常无法解出任何报文，`messages_decoded` 将持续为 0。
`pattern-fallback` 时 `oodle_profile_status` 为 `CANDIDATE`：模式来源档案只在它自己的 exe 上验证过，在当前 exe 上没有。
随包目录中另有与当前 exe 精确对应的 `CANDIDATE` 档案时（日志 `oodle_signature_source` 的 `rvas_checked_against`），
重扫得到的每个调用位置还必须与该档案的 `resolved_rvas` 一致，不一致的调用不交给 Machina，本次改用 `builtin`。
取证会话里，`oodle_profile_id` 以 `discovered.` 开头的 `pattern-fallback` 表示这组签名是本机查找得出的候选（见同一 README 的「本机查找」），不是随包档案。
本机查找在同区服模式来源档案被拒（日志 `oodle_signature_donor_rejected`）时同样进行。取证会话里为 `builtin` 时，
多半是本机查找没有找全（日志有 `oodle_signature_discovery` 与 `reason = incomplete` 的最后手段内容），或数据目录中留有该 exe 的
`oodle-discovered-<SHA-256>.marker`。使用模式来源档案或本机查找结果（两者都不是为这个 exe 记录的签名）之前写下该标记，
其中记有 exe 摘要、写入时间、Collector 版本与连续遗留的轮数，不含路径、用户或报文。标记在这一轮读到 256 个 IPC 分段时、或采集源正常停止时删除
（桌面端正常退出与父进程看护经停止事件在 10 秒内走到这一步，采集服务关闭时先请采证轮次停止）。第一个 IPC 分段不算数：Machina 对未压缩的数据包
不调用 Oodle，而在标题画面大厅连接会先送来少量 IPC 分段（国服 `2026.08.05` 取证中为 10 个）；区域连接经 Oodle 解压的报文流则在其第一个 IPC 分段之后两秒内即超过 256 个
（审查 2026-12-16，M25）。标记仍在，说明上一轮既没有解出区域连接的报文流，
也没有正常结束，可能是这组签名使采集服务崩溃，也可能只是在标题画面被强制结束。第一次遗留时下一轮照常再试一次；
同一版本连续第二次遗留后，24 小时内对这个 exe 两者都不再使用，日志 `oodle_signature_source` 为 `builtin`、`fallback_reason` 为
「a signature set not recorded for this executable did not end its last round cleanly; not searched again」，诊断页的提示中出现
`capture.oodle.temporary_signature_paused`；24 小时后或更新到另一个版本后再试一次。日志 `oodle_signature_marker_left` 记录遗留轮数与是否暂停。
只有取证会话会以 `reason = crashed` 写出最后手段内容，正式记录不写。

采集服务以管理员身份运行（拆分令牌的提权一半；关闭 UAC 或内置 Administrator 账户不算）时，游戏可执行文件必须与随包某份签名档案
（`CANDIDATE` 或 `VERIFIED`）登记的 SHA-256 与大小完全一致才会载入，
自备 Oodle 库不载入（[privacy-boundary.md](privacy-boundary.md) §4.3）。不满足时监听不开始，`last_error_code` 为 `ERR_INTERNAL`，
`last_error_text` 引用 `capture.oodle.elevated_executable_unrecognised`（自备库为 `capture.oodle.elevated_library_refused`，受保护文件夹不可信为 `capture.oodle.elevated_folder_unsafe`；
游戏程序正被写入、或同时开始的另一次监听正占用受保护副本而此刻读不到时为 `capture.oodle.elevated_executable_unreadable`，稍后重试即可），
日志 `capture/oodle_elevated_refused` 记录拒绝原因（`unreadable:<异常类型>`、`copy_busy:<异常类型>` 等）与 exe 摘要前缀；
采证会话的失败类别为 `ElevatedExecutableUnrecognised`、`ElevatedExecutableUnreadable` 或 `ElevatedFolderUnsafe`。

### 1.1 第 5 步的例外之二：`capture.allow_without_profile`

第 5 步是 fail-closed 规则的核心，默认行为与
[../contracts/error-codes.md](../contracts/error-codes.md) 一致：**没有可用档案即不启动抓包**。

该规则带来一处循环依赖。编写第一份档案必须先在真机上启动抓包链路并观察流量，
而在档案存在之前抓包不允许启动。

为解除该依赖，本软件提供默认关闭的设置项 `capture.allow_without_profile`：

- **默认 `false`**：行为与契约完全一致，返回 `ERR_PROFILE_UNSUPPORTED`。
- 置为 `true` 后进入**仅诊断模式**：抓包启动，报文仅被计数，
**不解析任何字段、不写入任何记录**。此时实时采集链路退回 `CountingSink`，
  该实现只按 opcode 计数，不读取任何字段。`GetStatus.warnings` 会持续给出
  `capture.warning.profile_unverified`（「游戏数据正在读取中，但还没有确认当前游戏版本是否支持。暂时不能自动记录……」）。

该开关**只放宽观察权限，不放宽记录权限**。
它用于 [live-validation-guide.md](live-validation-guide.md) 的第 3 层验证。

### 1.2 第 5 步的例外之三：候选档案验证

`capture.candidate_validation_enabled`（默认 `false`）开启时，第 5 步同样不拒绝启动：抓包以计数模式运行，
正式解析器与状态机保持 fail-closed、不写记录，候选观测器按候选档案把观测写入候选账本
（[privacy-boundary.md](privacy-boundary.md) §5.1）。新区服采证的「第二轮」即依赖这一点
（[live-validation-guide.md](live-validation-guide.md) §7）。

## 2. Npcap 检测

**采集服务对 Npcap 只做检测，绝不下载、绝不内置、绝不静默安装。** 安装程序在本机没有 Npcap 时会下载
Npcap 的官方安装程序并启动其向导，由用户自行完成安装（[privacy-boundary.md](privacy-boundary.md) §8.5）；
运行中的软件不涉及这一下载。

检测输入：

1. 文件 `%SystemRoot%\System32\Npcap\wpcap.dll` 与 `%SystemRoot%\System32\Npcap\Packet.dll`
2. 注册表 `HKLM\SOFTWARE\Npcap` 与 `HKLM\SOFTWARE\WOW6432Node\Npcap`
3. 注册表值 `WinPcapCompatible`（缺失时回退到检查 `%SystemRoot%\System32\wpcap.dll` 是否存在）
4. 注册表值 `AdminOnly`
5. 当前进程是否具有管理员权限
6. 版本号：`Packet.dll` 的 `FileVersionInfo`（即 Npcap 自身的版本），回退到注册表 `Version`，
   再回退到 `wpcap.dll` 的 `FileVersionInfo`（此时写作 `libpcap x.y.z`，因为该文件的版本是其中 libpcap 的版本）。
   诊断页只在版本号以数字开头时加前缀「v」（`Formatters::npcapVersionLabel`），后一种情形原样显示为 `libpcap x.y.z`

检测结果（`GetStatus.npcap.status`）：

| status | 含义 | 处理 |
|---|---|---|
| `READY` | 已安装、兼容模式已装、权限足够 | 可以抓包 |
| `NOT_INSTALLED` | 注册表与两个 DLL 都不存在 | 显示安装指引 |
| `LOAD_FAILED` | 有安装记录但 DLL 不在 | 安装不完整或被部分卸载，建议重装 |
| `NOT_WINPCAP_COMPATIBLE` | 已安装但没有 WinPcap 兼容模式 | 重新安装并勾选兼容模式 |
| `NPCAP_ADMIN_ONLY` | `AdminOnly = 1` 且当前进程未提权 | 以管理员身份运行，或重装时取消该限制 |

未安装时，`ERR_NPCAP_MISSING` 的提示与 `install_hint` 给出的指引内容为（`NpcapDetector.NotInstalledGuidance`）：

> 未检测到 Npcap。本软件需要 Npcap 才能被动读取本机网卡流量，
> 请从 Npcap 官方站点自行下载安装（安装时请勾选 “WinPcap API-compatible Mode”），
> 安装完成后重新启动本软件。本软件运行时不会替您下载或安装任何驱动；
> 只有安装程序在安装时发现缺少 Npcap，才会下载 Npcap 官方安装程序，由您在它自己的向导中完成安装。

捕获诊断页的降级模式面板在未安装时不显示这段指引，改用面板自身的说明与安装步骤（[ui-design.md](ui-design.md) §4.4）。

**安装选项要求**：必须勾选 WinPcap 兼容模式。"Support raw 802.11 traffic" 不需要勾选，
本软件只处理以太网与回环上的普通 IP 流量。

## 3. 游戏进程检测

采集服务按进程名查找 `ffxiv_dx11` 与 `ffxiv`，来源是内核进程表的一次快照
（`NtQuerySystemInformation(SystemProcessInformation)`），不打开任何进程句柄。快照列出本机所有 Windows 会话中的进程，
采集服务只认与它自己处于同一会话的进程：其他账户启动的客户端，以及同一用户另一个会话中的客户端（例如远程桌面会话与
本地控制台会话各开一个），都不列出、不跟随、不记录。快照中找不到采集服务自身的条目时，无法判断哪个会话属于自己，
按进程列表读取失败处理（见下文）。对列出的客户端取得以下信息：

- **PID** 与**启动时间**：启动时间取自同一快照中该进程的创建时间，因此由管理员身份的启动器拉起的客户端同样可以读到。
- **安装路径**：只从内核进程表读取
  （`NtQuerySystemInformation(SystemProcessIdInformation)`，不打开游戏进程句柄），
  因此由启动器以管理员身份拉起的客户端同样可以读到。本软件不设第二条途径：
  凡是需要打开游戏进程句柄、读取其模块表才能得到路径的做法，都与本节末尾的边界承诺
  相抵触，已由静态边界检查的规则挡在代码之外。内核不返回结果时，安装路径即留空，
  不提权、不重试、不推测。
- **区服判定**：先计算客户端主程序文件的 SHA-256 与大小，查询随包 Oodle 签名档案
  （`protocol-profiles/oodle-signatures/`）。匹配到唯一的区服时，使用档案区服。Steam 的国际服目录启动已收录的国服客户端时，仍识别为国服。
  指纹无法唯一匹配时，再检查安装路径中的关键字。`SdoA` / `Shanda` 等判为 CN，`Square Enix` /
  `FINAL FANTASY XIV - A Realm Reborn` / `FINAL FANTASY XIV Online` 判为 GLOBAL，`USERJOY GAMES` /
  `FINAL FANTASY XIV TC` 判为 TC。繁中服目录标记来自玩家公开报告，尚未经本项目实机核对。
  路径没有区服关键字或标记了多个区服时，可用手动选择补足区服，否则为 UNKNOWN。
  路径只标记一个区服而手选了另一区服时，结果为 UNKNOWN，捕获诊断显示 `capture.game.region_override_mismatch`，
  验证以 `WAITING_REGION` 等待并使用 `capture.validation.waiting_region_mismatch`。
  只有实际使用手动选择时，才把第一份按该选择识别的安装记录在 `capture.region_override_install` 中。
  该设置保存路径的 SHA-256 指纹，区服判定无需读取这项绑定。
- **客户端版本**：读取 exe 同目录下启动器的 **`ffxivgame.ver` 文本文件**。
  只接受长度不超过 64、且仅含 `0-9 A-Z a-z . _ -` 的短串，否则视为读取失败。
  游戏未运行时改从记住的安装目录读取同一个文件，见本节末。

**边界**：上述信息来自内核进程表、本地客户端文件及随包签名档案。本软件
**从不**打开游戏进程句柄，**从不**读取游戏进程内存，**从不**附加到游戏进程。
关于是否读取游戏可执行文件，参见 [privacy-boundary.md](privacy-boundary.md) §4。

**多开**：单个客户端自动锁定；尚未选择时发现多个客户端，自动记录暂停，等待明确选择。
多开的客户端全部关闭后，这一等待随之解除，之后单独启动的客户端会自动锁定。
总览和捕获诊断页的「记录对象」卡片提供两种入口：点击「点选游戏窗口」后，在 15 秒内
点击或切换到目标 FF14 窗口；或者从列表选择按启动时间区分的游戏，再点击「记录此窗口」。
该卡片只在有对象可选时出现：采集服务要求选择、正在点选，或同时列出多个客户端（已锁定其中之一时
仍然显示，以便更换记录对象）。只有一个客户端且已锁定时没有可选的对象，卡片不显示。
点选期间桌面端每 150 毫秒读取一次前台窗口所属的进程编号（`GetForegroundWindow` / `GetWindowThreadProcessId`，
不打开任何进程句柄）。选择动作之外不跟随前台窗口，不安装输入钩子，不读取窗口标题或角色名。

锁定身份同时校验 PID 与启动时间；目标退出或 PID 被复用时，先结束旧采集。
单开时，同一路径中新启动的唯一客户端可自动接续，不必再次点击「记录此窗口」。
原本已打开的其他客户端不会被接管；出现多个候选、路径不符或身份无法确认时保持暂停，
需要明确选择。主动切换也先停止旧数据源、排空旧队列并结束会话，进行中的导随按中断处理。
主动切换时，所有可能拒绝的检查（令牌是否过期、采集验证是否占用等）都在停止旧采集之前完成；
旧采集停止并释放之后，选择必定提交（旧采集未能及时释放时返回 `ERR_INTERNAL`，提示稍后再选）。
所选客户端恰在切换期间退出时，`SelectGameProcess` 返回
`ERR_FFXIV_NOT_RUNNING`，提示所选游戏已退出并等待重新选择，不会悄悄接回原来的客户端。
尚未锁定的客户端启动时间不可读时不会被锁定（`game_selection_reason = IDENTITY_UNAVAILABLE`），也不能手动选择；
已锁定客户端的启动时间暂时读不到时，同一 PID 仍视为该客户端，不当作退出。
进程列表读取失败时保持锁定，不结束采集，状态沿用上一次的结果；同一客户端（PID 与启动时间相同）
在一次漏读之后重新出现时直接重新锁定。读取持续失败时，诊断日志首次失败记一条
`capture/process_listing_failed`，之后每分钟至多一条，恢复时记一条 `capture/process_listing_recovered`，
均只含次数。选择只保存在本次采集服务内存中。

切换客户端时清除旧客户端的职业记忆；同一进程重试采集仍保留职业，累计的协议校准证据不受影响。
采集验证提示「重启游戏，验证将自动继续」时，可接续同一安装目录中新启动的唯一客户端，
原本已打开的其他客户端不会被接管。出现多个新候选或无法确认身份时不会猜测；请先停止验证，
再明确选择窗口。验证的重启接续只发生在尚未开始录制、正在等待重启的验证会话中。

`CaptureStatus.game_processes` 提供进程编号、启动时间与临时 `selection_token`；
`SelectGameProcess` 使用编号和令牌选择客户端。过期令牌明确拒绝。
`game_selection_required` 只在 `game_processes` 非空时为 `true`；没有客户端运行时为 `false`，
`game_selection_reason` 仍保留原因（`MULTIPLE` / `EXITED` / `IDENTITY_UNAVAILABLE`），供诊断查看。
`ffxiv_running` / `ffxiv_process_id` 表示已锁定客户端是否仍在运行及其编号；等待选择时为
`false` / `null`，候选客户端仍显示在列表中。区服、版本与协议档案均取自锁定的客户端。
`StartCapture.process_id` 只接受已锁定客户端的编号，其他编号返回 `ERR_BAD_REQUEST`（`field = "process_id"`）。
正在进行采集验证时须先停止验证，才能切换目标；验证也使用同一个锁定客户端。

**路径读取失败**：区服与版本保持 `UNKNOWN` / `null`，档案因此无法匹配，
随即 fail-closed，不产生任何自动记录。这是预期行为。

**游戏未运行时的客户端版本**：采集服务把上次看到的游戏程序路径记在数据库同目录的
`game-install.json`（[privacy-boundary.md](privacy-boundary.md) §9）。没有找到任何游戏进程时，
它按同样的规则读取该目录下的 `ffxivgame.ver`，并用 EXE 指纹或路径规则判断区服，因此软件启动后即可得知客户端版本与区服，
档案匹配与共享校准获取（§8.2）不必等到玩家登录游戏。这种情况下 `ffxiv_running` 仍为 `false`，
`ffxiv_process_id` 与 `install_path_readable` 仍为空：已知的是**安装**，不是一个可供监听的客户端，
启动抓包依旧以 `ERR_FFXIV_NOT_RUNNING` 拒绝。记住的路径只在采集服务内部使用，不进入 IPC 应答、
日志、诊断报告或数据库。安装目录被移动、游戏被卸载或所在磁盘未接入时，版本重新变为未知并继续 fail-closed；
该文件不会因此被删除。客户端更新后，`ffxivgame.ver` 在启动器打补丁之前仍是旧版本号，游戏启动后按
真实版本重新匹配，与现有的版本变化处理方式一致。

## 4. 适配器选择

`ListCaptureAdapters` 对每个网卡返回 `adapter_id`（网卡标识，视为不透明字符串）、
`description`、`friendly_name`、`ipv4_addresses`、`is_loopback`、`is_up`、`recommended`。

推荐规则（`recommended = true`），按优先级：

1. 用户此前手动选过的网卡（记在 `application_settings` 的 `capture.adapter_id`）；它不承载游戏流量、
   而另一张网卡承载时改为推荐后者，并把记住的网卡标为 `preference_stale`；
2. 其 IPv4 地址出现在**游戏进程当前 TCP 连接**的本地地址中，且 `is_up`；规范 Npcap 回环接口可承载本机转接；
3. 游戏正在运行、但系统 TCP 表中它还没有任何能承载游戏流量的连接（标题画面；网页连接等不是游戏自己的连接不算，§5.5）时：Windows 路由表为一次普通的互联网连接
   选用的那张网卡；路由表无法回答时，取第一张带默认网关的已启用网卡。两种情况都要求网卡 `is_up`、非回环
   且有 IPv4 地址。两者都没有结果时，取已启用的规范 Npcap 回环接口（`NPF_Loopback`），以便本机转接的连接
   仍能观察到握手。

以上规则均不适用时**不推荐任何网卡**，要求用户手动选择；系统 TCP 表读取失败时同样如此，不会当作
"尚未联网"去推测网卡。这同样是 fail-closed 行为，不作任何推测。用户显式指定的 `adapter_id` 会被记住，
下次自动沿用。

推荐与网络诊断有界读取 IP Helper 的 `GetExtendedTcpTable`（IPv4/IPv6 OWNER_PID），
每族最多 1 MiB、16384 行、3 次读取尝试。它与 `netstat -ano` 是同一份系统信息，与游戏进程内存无关。
第 3 条的路由表查询使用 IP Helper 的 `GetBestInterface`，以文档保留地址 `203.0.113.1`（RFC 5737）为目标，
只读取系统路由表，不发送任何数据，也不涉及任何进程。

自动采集将推荐接口、承载游戏连接的接口、规范回环接口及其他启用的 IPv4 接口组成有界计划，
最多 8 个设备、每设备最多 16 个 IPv4 地址；手动指定接口时只保留该接口。
普通接口按身份和全部保留地址确认唯一 Npcap 设备，过滤器为 `ip and tcp and (host <地址> or …)`；
规范 `NPF_Loopback` 不依赖普通地址元数据，只允许回环链路类型，过滤器为 `ip and tcp`。
所有读取器先于 Oodle 初始化打开，共用一个有界重组缓冲区；重复副本不重复占用待处理预算。
本机到本机的方向由游戏 PID 与完整四元组唯一确认，不能确认、两端归属歧义或缺少握手时不解码。
IPv6 只做路径诊断，暂不读取负载；专有代理前导或不可见的原始游戏流量不因此获得支持。

`CaptureStatus.network_path` 与导出报告的同名可选对象共用一份白名单：仅包含查询状态、路径类型、
有界连接/接口计数与能力布尔值，不含地址、端口、网卡名/标识或原始异常。查询失败、截断、未测量时
计数保持 `null`；旧 Collector 没有该对象时界面不作已测判断。连接计数（`ipv4_connections`、`ipv6_connections`、
`loopback_connections`、`local_connections` 与各接口计数）包括游戏进程的全部连接，网页连接也在其中；只有
`game_traffic_connections` 按 §5.5 的规则只计游戏自己的连接（两族合计，上限 32768；IPv4 表读不全时为 `null`，
IPv6 表读不出时只计 IPv4）。旧 Collector 不发送该字段。`query_ipv4` / `query_ipv6` /
`query_adapters` 分别表示测量是否完整；`query_ipv4_detail` / `query_ipv6_detail` 是封闭词表的说明
（失败、截断时是放弃的检查，如 `native_size:5`；成功时是解析跳过的行数，如
`skipped_rows:3;unknown_state:42`；无话可说时为 `null`），不含地址与异常文本，同一原因只写一次本机日志
（`tcp_table_unreadable` / `tcp_table_readable`，只按读不出的那一族计原因，游戏退出后重新计）。
解析只因结构损坏判整族失败：状态 100（已绑定、未连接）视同 LISTEN；其他未知状态的行和游戏自己缺少
端口或地址的行只跳过并计数。跳过只能发生在证据旁边，不能代替证据：游戏自己的行全都读不出
（`own_rows_unreadable`）或整张表没有一行可读（`rows_untrusted`）时仍判读取失败，不作猜测。
IPv6 表读不出时按 IPv4 表选择网卡；IPv4 表读不出仍不猜测。`local_connections` 在 IPv6 本地地址
事实不足时也保持未知。
`capture_open_failures`、`candidate_limit_reached` 和 `loopback_capture_available` 表示当前监听覆盖，
并不证明已经收到游戏报文。普通状态读取复用一秒内的系统测量；启动/停止持生命周期锁时的快照保持未测。
自动跟随游戏会监听网络地址/可用性变化，合并连续通知，并每 15 秒复查路径以补偿遗漏通知。
路径未变化时保留现有监听；路径变化、已确认消失的接口重新上线，或恢复期间有候选接口打开失败时才重建，重建至少间隔 30 秒。
已解出 IPC 的会话另受两条保护，满足任一条即不重建：会话正在读取的每一张承载游戏连接的接口在新计划中与当前会话完全相同
（身份、回环角色与地址均不变），与游戏无关的接口出现、消失或反复变化都不影响；读取器已关闭的承载接口不算在内，
只有承载游戏连接的接口全部关闭了读取器时，才视为游戏流量已无人读取、不受这条保护（例如本机回环读不了而游戏另有一条回环连接时，
只要承载游戏的物理网卡仍在读取，会话就保留）；或正有一条记录在进行中
（已匹配、已进本，或有一条暂存的导随排本申请）。第一条保护另有一个例外：读取器已关闭的接口若在本会话较早的一次检查之后
才开始承载游戏连接，而此后至少一个存活宽限期（60 秒）内没有解出任何 IPC，且判定时的那次检查中仍有已关闭的接口承载游戏，
也视为游戏流量已无人读取，不受这条保护，按同样的间隔与次数限制重建（例如重新登录前打开了加速器，游戏流量转到读不了的网卡，
而游戏另有连接留在原网卡上）。“开始承载”以本会话第一次可读检查以来出现过的全部承载接口为准，而不是只与上一次检查比较；
连接表读不出的检查不计入，既不更新这份记录，也不作判定。因此会话第一次可读检查时就已承载游戏的已关闭接口，
即使其上的游戏连接时有时无，在整个会话中都不适用这一例外。开始观察之后，某次检查中该接口暂时没有游戏连接并不结束观察，
只有解出 IPC 才结束（其间解出 IPC 即不重建）。找不到承载游戏的接口时，先区分系统连接表读不出与游戏确实没有连接
（`GameHoldsConnections`，只在这种情况下多读一次连接表）：连接表读不出时，当前计划中的每一张接口都在新计划中原样保留
（身份、回环角色与地址均不变）即视为完整，新增接口不触发重建，正在使用的接口地址变化仍会触发；游戏确实没有连接
（标题画面）时不受这条保护。仍须重建时，旧会话按错误停止结束（`end_reason = ERROR`，
[state-machine.md](state-machine.md) §3.3 第 3 条）：已匹配未进本的记录待复核，已进本的记录按丢失观测收尾，新会话立即启动。
计划中所选接口（推荐或手动指定的那一张）之外的接口属于可选接口：从未承载过游戏连接的可选接口读取出错或持续丢包时，
只关闭该接口并记入路径状态，其余接口继续监听。所选接口，以及本次会话中承载过游戏连接的可选接口，读取出错或持续丢包时
按监视器故障处理：会话按错误停止结束（已匹配的记录待复核，已进本的记录按中断收尾），经过故障退避后重新启动，
计划中的每一张接口重新打开，已用尽的恢复轮次随之重置。
自动采集启动时，所选接口打不开分两种情况。所选接口不在 Npcap 当前的设备列表中（例如加速器或 VPN 的网卡刚出现、Npcap 尚未列出）时，
整次启动被拒绝（`ERR_BAD_REQUEST`，`field = adapter_id`，`capture.start.adapter_list_changed`），不改开其他接口；
自动跟随在下一个周期（约 1 秒）重新选择并重试，连续 3 次快速重试之后改为每 30 秒一次，Npcap 列出该接口后的第一个周期即可打开它。
所选接口已被列出、只是打开失败时，自动计划改用其余候选接口中第一张打开成功的那一张继续监听，该接口在本次会话中取代所选接口的地位
（上一段「所选接口」的规则对它适用），`network_path.capture_open_failures` 记入这次失败；手动指定接口时从不改用其他接口。
这样的会话在每个跟随周期（约 1 秒）都检查一次路径，而不是每 15 秒：游戏一旦在未被读取的所选接口上建立连接，
即在当次检查中重建会话并重新尝试打开该接口（仍受上述 30 秒间隔与 3 次尝试的限制）；标题画面期间不重建。
判断哪张接口承载游戏时，路径恢复只看游戏自己的连接（§5.5）：网页连接等不是游戏自己的连接不使一张接口成为承载接口。
所有候选接口都已列出却没有一张能打开（例如 Npcap 没有绑定这些网卡）时，启动以 `capture.start.adapter_candidates_unavailable` 拒绝。
每轮最多 3 次恢复尝试，间隔为 15/30/60 秒，总时限 120 秒；相同路径的重复通知不会刷新预算。
新有效路径允许开始新一轮恢复，手动选择的范围不被扩大。成功枚举确认原路径全部消失或停用时也进入恢复；查询失败保持未知，不据此判定断网。
**已解出游戏报文的会话遇到新网卡时就地加入，不重建**（2026-12-03）。自动会话本次已解出过 IPC、仍在读取游戏
（至少一张承载游戏连接的接口在当前计划中且读取器打开，或连接表读不出），而新计划只是在原计划上增加了网卡
（原计划中每一张接口的身份、回环角色与地址都不变，新增的都不是回环接口，合计不超过 8 张）时，新网卡直接加入正在运行的读取器：
它的地址先并入重组器的本机地址，再打开它的读取器，原有接口不关闭也不重开，正在解码的连接保留各自的重组与 Oodle 状态。
因此登录后再开启加速器或梯子，原网卡上的区域连接继续解码；新网卡通常在游戏经它建立连接之前就已加入，之后经它建立的连接从握手起即可读取。
新网卡打开时游戏已经经它建立的连接错过了握手，计入 `preexisting_connections`（只计成功打开的新网卡，打不开的新网卡计入 `capture_open_failures`；游戏进程启动不足 20 秒时不计，§5.5），因此只要这样的连接还在使用，
「软件开始读取时游戏已经登录……」的警告就会出现并提示重新登录。
游戏在这次检查之前已经离开了会话读取的每一张网卡时不就地加入（标题画面除外：游戏此时没有自己的连接，不检查承载接口，见下段）：旧会话已无可保留，就地加入只会得到一个什么也读不到、又没有任何提示的会话，
因此按上文规则重建，新会话的中途接入判定提示重新登录。已关闭读取器的承载接口正在按上文规则处理、确认原路径消失或恢复时同样不就地加入。
Npcap 尚未列出的新网卡不计入计划，按上文规则处理（游戏连接仍在读取的网卡上时保留会话），下一次检查再尝试加入；
已列出却打不开的新网卡按启动时的规则计为已关闭的接口（`capture_open_failures` 加一）。
**标题画面不进入路径恢复**（2026-12-06）。游戏没有任何游戏自己的连接（标题画面，§5.5：首次登录之前，
或退出登录回到标题画面之后，不论会话此前是否解出过 IPC）、没有正在进行的记录，且没有正在进行的恢复时，
路径变化不开始恢复轮次（`path_recovery` 保持 `NONE`）：单纯新增的网卡同样就地加入；
其他变化（地址改变、接口重新上线等）按上述 30 秒替换间隔静默重建一次，不消耗恢复次数，等待间隔期间的变化在下一次检查时
重新处理；此前已用尽的恢复（`FAILED`）在这次重建时结束。标题画面本就读不到 IPC，在此开始的恢复只能在登录后结束，
期间却会显示「自动记录暂不可用」并在约两分钟后报告失败。已在进行中的恢复轮次仍按上文规则继续。
除此之外，从未解出 IPC 的会话（游戏已有自己的连接时）、手动指定的网卡、新增回环接口以及其他不是单纯新增的变化，仍按上文规则重建。
「重新检测网卡」（`RescanCapturePaths`）使路径尽快重新检查（与网络变化通知相同），变化后的路径按上文规则处理。
运行中的自动会话恢复已用尽（`FAILED`）且仍有打不开的计划接口时，恢复以新的次数预算重新开始，因此那张接口会再次尝试，仍受 30 秒替换间隔限制；
没有打不开的接口时不重新开始恢复，否则只会把「请重新登录」换成两分钟的「正在自动寻找」，什么也不重试。
抓包空闲、正在等待自动跟随的重试间隔（例如 Npcap 一直没有列出所选接口）时，下一次轮询即尝试启动；启动失败造成的故障退避不受影响。
不结束任何会话，不扩大手动选择的范围。
游戏的 IPv4 连接都在正在读取的网卡上（`other_interface_connections` 与 `unmapped_ipv4_connections` 为 0）而只缺连接开头（`MIDSTREAM`）时，
页面不显示这个按钮，因为只有重新登录才能读到已建立的连接；即使另有一张打不开、但没有游戏连接的网卡，也是如此。
`CaptureStatus.path_recovery` 与报告根对象的同名字段共用仅含 `state`、`attempts`、`retry_after_ms`
的白名单，分别表示 `NONE` / `RECOVERING` / `FAILED`、0..3 次尝试和有界剩余等待时间。
恢复期间保留原始健康/静默事实，但先显示自动进度；只有失败后才提示必要的重新连接或诊断操作。
收到新的可解码 IPC 才撤销恢复状态；打开接口成功不代表恢复，旧 Collector 缺字段时沿用旧版提示。

**捕获诊断页如何使用这些信息**（界面细节见 [ui-design.md](ui-design.md) §4.4）：

- 推荐网卡（`recommended`）与 `preference_stale` 只由 `ListCaptureAdapters` 给出，`GetStatus` 的定时读取不带它们。
  监听运行中且 `network_path.capture_open_failures` 大于 0 时，`network_path.kind`、正在读取的 `adapter_id` 或打开失败次数
  一有变化，页面即重新读取状态与网卡列表；「正在监听另一张网卡」只按为当前这组事实读到的列表判断，新列表答复之前不判定，
  列表读取失败时同样不判定，直到下一次读取成功（§10）。
- 记住的网卡被标为 `preference_stale`、推荐网卡已知，且玩家可以处理（维护者，或 `path_recovery.state` 为 `FAILED`、
  旧 Collector 没有该字段）时，页面显示「记住的网卡上已经没有游戏流量了」与「使用推荐网卡」，并代替「网卡选择」：
  这时即使应当提供网卡选择，它也不出现，首张卡片与连接状态的网卡一列都不再提到它。
  启动以 `capture.start.adapter_candidates_unavailable` 被拒时不显示这条提示，因为推荐的网卡刚刚打开失败。

**隐私**：

- 对外显示的 IPv4 一律按 **/24 打码**（`192.168.1.34` → `192.168.1.x`）。
  未打码的地址仅在进程内部供 Machina 使用，**从不**出现在 IPC 应答、日志或诊断报告中。
- `capture_sessions` 只持久化 `adapter_id`，**不持久化 IP 或 MAC**。
- 脱敏诊断报告中不出现 `adapter_id` 本身，因为网卡 GUID 跨重启稳定，等同于机器标识。
  报告只给出一个 SHA-256 截断指纹，用于判断两份报告是否来自同一张网卡。

## 5. 运行时指标

### 5.1 `CaptureStatus`（IPC 契约字段）

| 字段 | 含义 | 健康值 |
|---|---|---|
| `state` | `STOPPED` / `STARTING` / `RUNNING` / `DEGRADED` / `FAILED` | `RUNNING` |
| `capture_session_id` | 本次抓包会话的 UUID | 运行时非空 |
| `npcap_installed` / `npcap_version` | Npcap 检测结果 | `true` + 版本号 |
| `ffxiv_running` / `ffxiv_process_id` | 已锁定的游戏客户端；等待选择时为 `false` / `null`（候选见 `game_processes`，§3） | `true` + PID |
| `game_build` / `region` | 从 `ffxivgame.ver` 与安装路径得到；游戏未运行时取自记住的安装目录（§3），因此可以在 `ffxiv_running` 为 `false` 时非空 | 非空 |
| `profile_status` | 与本次检测到的区服、版本精确匹配的协议档案状态 | `VERIFIED`，其余取值一律 fail-closed |
| `adapter_id` | 本次使用的网卡 | 非空 |
| `preference_stale`（`$defs/CaptureAdapter`） | 记住的网卡不再承载游戏流量而另一张网卡承载时为 `true`，此时推荐后者 | `false` |
| `started_at_utc` | 本次抓包开始时间 | 非空 |
| `packets_observed` | 本会话**成功重组并分帧**后交给上层的报文数 | 持续增长 |
| `raw_packets_observed` | 网卡上真正读到的 IPv4/TCP 报文数（重组之前）。两端都在本机的报文（本机两个程序之间经回环路径的流量）在游戏自己持有这类连接之前不计入本项与 `ingress.*`，此后连同此前见到的一并计入 | 持续增长 |
| `preexisting_connections` | 抓包开始时游戏在计划内网卡上已存在的 TCP 连接数，不含网页连接等不是游戏自己的连接（§5.5），先按 IPv4 计：IPv4 有连接即给出该数（即使游戏另有 IPv6 连接）；连接表读取失败、IPv4 连接表读不全，或 IPv4 上没有连接而 IPv6 有连接或读不全时为 `null`。游戏进程启动不足 20 秒时按规则记为 0，不论连接表中有什么（§5.5），此时的 0 不是测得的 | `0` |
| `silent_reason` | 抓包运行但无任何记录产生时的原因（见 §5.5） | `NONE` |
| `ingress.*` | 重组阶段各类丢弃计数（见 §5.5） | 全部保持 0 |
| `packets_dropped` | 因有界队列已满，或 Npcap 报告丢包而丢弃的报文数 | 保持 0 |
| `queue_depth` / `queue_capacity` | 解析队列的当前深度与容量 | `depth / capacity < 0.5` |
| `monitor_type` | 恒为 `WinPCap` | `WinPCap` |
| `injected_hook_enabled` | 恒为 `false` | `false` |
| `last_error_code` | 最近一次错误码，抓包链路完全不可用时为 `UNAVAILABLE` | `null` |
| `last_error_text` / `last_error_ref` | 错误码背后那句写给玩家的话（与报告的 `last_error_detail` 同样脱敏）及其目录引用（契约 2026-11-04）；错误码为 `null`、或 `UNAVAILABLE` 而没有具体拒绝时为 `null`，旧版本不发送 | `null` |
| `connection_count` | 本会话观察到的不同游戏连接数 | ≥ 1 |
| `messages_decoded` | 分帧读取成功的报文数，含控制分段 | 持续增长 |
| `ipc_decoded` | 其中属于游戏 IPC 的分段数（分段类型 3），不含控制分段；判断「读到了游戏数据」以它为准，桌面端据此宣布自动记录已恢复 | 登录后持续增长 |
| `decode_errors` | 分帧读取失败的报文数 | 保持 0 或增长极慢 |
| `parse_ok_count` / `parse_fail_count` | 解析成功 / 声明消息被拒绝的报文数 | 成功率接近 1 |
| `ignored_count` | 档案未声明的 opcode（与记录无关的普通报文），只计数 | 持续增长 |
| `duplicate_count` | 被判定为重复的报文数 | 较小 |
| `message_rate_per_second` | 平滑后的报文速率 | 与游戏活跃度相关 |
| `uptime_ms` | 本次抓包已运行时长，未抓包时为进程运行时长 | 单调增长 |
| `last_valid_event_at_utc` | 解析器最近一次产出语义事件的时间 | 近期 |
| `last_valid_event_kind` | 同一条事件的语义类型（`CONTENT_FINDER_POP` / `ZONE_INITIALIZATION` / `ZONE_TERRITORY` / `DUTY_RESULT` / `PLAYER_JOB` / `ZONE_LEFT` / `INSTANCE_LEFT` / `MATCH_CANCELLED` / `MATCH_ANNOUNCED` / `DUTY_COMMENCED` / `DUTY_TIME_REMAINING`），与时间戳同时设置，界面显示为"21:38:04 副本结算" | 与上一行同时出现 |
| `recent_parser_errors` | 最近的解析拒绝（≤ 20 条，见 §5.3） | 空数组 |

> **`packets_observed` 与 `raw_packets_observed` 的含义不同。**
> 前者只统计通过了流重组、握手校验与分帧的报文。中途接入（本软件在游戏登录之后才开始监听）
> 会使每一个报文都在重组阶段被丢弃，于是前者恒为 0，`decode_errors` 同样恒为 0，
> 界面上呈现出完全健康的假象。后者是网卡层的原始计数，因此可以区分"网卡上没有流量"
> 与"流量全部被丢弃"两种情况。2026-09-08 整晚无记录的故障即属后者
> （contracts/CHANGELOG.md 第 19 条）。

上述计数字段在契约中**全部是可选的**（`ipc_decoded` 为 2026-11-18 新增），属于 2026-09-04 的附加性变更
（contracts/CHANGELOG.md 第 14 条）。这些数值一直在采集，此前仅出现在导出的脱敏报告中。

> **客户端必须区分 `0` 与字段缺失。** 字段存在且为 `0` 表示已测量且结果为零；
> 字段缺失表示该端未测量，例如采集服务未连接，或对端为更早的版本。
> 后者在界面上一律渲染为 `—`，**绝不**替对端补一个并未收到的 `0`。

自 0.3.0 起，`CaptureStatus` 另带三个校准字段（contracts/CHANGELOG.md 2026-09-10 条）：

| 字段 | 含义 |
|---|---|
| `profile_origin` | `SHIPPED` / `LOCAL_CALIBRATION` / `SHARED_CALIBRATION` / null：生效档案分别来自随包目录、本机校准，或其他用户分享并已在本机核实的校准 |
| `calibration_bound_at_utc` | 本会话内热绑定本机档案的时刻，未发生过热绑定时为 null |
| `calibration` | `state`（`IDLE` / `WAITING` / `OBSERVING` / `READY` / `BLOCKED` / `DONE`）、`game_build`、`template_profile_id`、`local_profile_id`、`bound_at_utc`、`blockers[]`（面向用户的完整语句）、`progress`（排本 / 弹窗 / 换区簇数 / 进本 / 出本）、`events[]`（待核对的时间线，仅含中文标签、轮盘编号、区域编号与副本名，不含 opcode）、`shared`（共享校准，见 §9.6） |

### 5.2 诊断快照（`CaptureDiagnosticsSnapshot`，诊断页与脱敏报告的数据源）

在 §5.1 所列字段之外，诊断快照还包含：

| 字段 | 含义 |
|---|---|
| `npcap.status` / `version` / `winpcap_compatible` / `admin_only` / `process_elevated` | §2 的完整检测结果 |
| `game.instance_count` / `install_path_readable` | 多开数量；安装路径是否可读 |
| `connection_count` | 本会话观察到的不同游戏连接数（按连接键去重，上限 64） |
| `messages_decoded` | 分帧读取成功的报文数 |
| `decode_errors` | 分帧读取失败的报文数（短包、截断、乱码；**只计数，绝不抛异常**） |
| `parse_ok` / `parse_fail` / `ignored` / `duplicates` | 来自 `IParserStats`。无可用档案时由 `CountingSink` 暴露为 0，存在 `VERIFIED` 档案时来自实时解析器。`ignored` 表示档案未声明的 opcode，不计为失败（contracts/CHANGELOG.md 第 18 条） |
| `duty_clear_signals` / `duty_clear_completions` | 本次抓包会话中识别出的国服或国际服通关结算次数（[protocol-profile-format.md](protocol-profile-format.md) §12；同一次观察的重复只计一次），以及其中使副本内的导随记录收尾为通关的次数。结算到达时没有导随记录处于副本中（例如非导随的副本）只计前者，因此前者大于后者属于正常。与 `parse_ok` 不同，两者按抓包会话计，只在会话开始时归零：会话内的重新绑定（包括「核对并启用」之后的绑定）、换用共享档案与撤下档案都不清零；会话结束后保留该会话的总数，直到下一次会话开始。尚未开始过会话、或会话中从未绑定比较通关结算的档案时为 0。只见于脱敏报告（§9）与诊断日志（§8），不在 `CaptureStatus` 中 |
| `dropped` | 有界队列溢出丢弃数 |
| `queue_depth` / `queue_capacity` | 同上 |
| `profile.status` / `profile_id` | 来自针对当前游戏区服与版本的档案选择，无精确匹配时 fail-closed |
| `last_valid_event_at_utc` / `last_valid_event_kind` | 解析器最近一次产出语义事件的时间与该事件的语义类型（报告里在 `run` 下） |
| `run.state` | 当前进行中记录的状态 |
| `message_rate_per_second` | 报文速率的指数移动平均（EMA，平滑系数 0.3，最小采样间隔 250 ms） |
| `uptime_ms` | 本次抓包已运行时长，取自单调时钟，不以两个墙钟时间相减得出 |
| `oodle_mode` / `reads_game_executable` | 见 [privacy-boundary.md](privacy-boundary.md) §4.1 |

`DEGRADED` 的定义为：抓包仍在进行（`state = RUNNING`），但 `packets_dropped > 0`
（有界队列溢出**或** Npcap 报告的驱动、网卡丢包），或队列深度超过容量的 80%。
桌面端把 `DEGRADED` 视同运行中：自动记录状态、校准说明与捕获诊断页都按正在监听显示。

§5.2 中除 `npcap.*` / `game.*` / `oodle_*` / `duty_clear_*`、`run.state` 与 `profile_id` 之外的每一项都同时出现在
§5.1 的 `CaptureStatus` 中，诊断页与脱敏报告读取的是**同一份快照**。唯一需要注意的差别是丢弃计数：报告的 `dropped`
只计解析队列溢出，`CaptureStatus.packets_dropped` 另含 Npcap 报告的丢包（`ingress.adapter_dropped`），两者可以不同。

### 5.3 解析错误列表 `recent_parser_errors`

解析器（`ProfileMessageParser`）在内存中以环形缓冲保留最近 **100** 条拒绝记录。
`CaptureStatus` 只输出其中**最后 20 条**（`CaptureDiagnosticsSnapshot.MaxRecentParserErrors`），
按时间升序排列。每条记录包含以下字段：

| 字段 | 含义 |
|---|---|
| `at_utc` | 该次拒绝发生的时间。它是区分档案长期错误与游戏刚刚更新的唯一依据 |
| `code` | `E_LEN_MISMATCH` / `E_OFFSET_OOB` / `E_FIELD_CONSTRAINT` / `E_PROFILE_UNSUPPORTED` / `E_INTERNAL`；`E_UNKNOWN_OPCODE` 仅见于回放工具与历史数据（[protocol-profile-format.md](protocol-profile-format.md) §9） |
| `opcode` | 定宽十六进制字符串，如 `0x01A3` |
| `direction` | `S2C` / `C2S` / `NONE` |
| `message` | 解析器生成的简短说明，例如 `CONTENT_FINDER_POP.roulette_id: value is outside the declared constraints` |

**`message` 中不会出现任何报文字节。** 自 contracts/CHANGELOG.md 第 18 条起，未声明的
opcode 只计入 `ignored_count`，不再出现在该表中。客户端版本变化由 `game_build` 门禁以
fail-closed 方式发现，不依赖对未知 opcode 的计数；对未知 opcode 计数已足以察觉游戏更新，
无需抄录报文内容（docs/privacy-boundary.md §5）。
该约束由 `tests/Collector.UnitTests/Capture/CaptureDiagnosticsTests.cs` 以正则逐条断言，
而非依赖编码时的人工注意。

### 5.4 连接键

每条实时采集的 `DecodedMessage` 携带一个 `ConnectionKey`，取
`SHA-256(会话 id | TCP 流编号)` 的前 16 个十六进制字符。同一条流的两个方向共用连接键；
地址和端口相同的新握手会获得新键。连接键不含网络地址，不跨会话关联。

### 5.5 抓包运行但无记录产生：`silent_reason` 与 `ingress.*`

抓包状态为 `RUNNING`、档案已匹配、解析失败计数为 0 且没有有效事件，是本软件最具误导性的
一种显示，因为它与健康状态的表现完全一致。造成该状态的原因有三类，对应的处理方式各不相同。
因此本软件不作推断，而是直接报出判定结果。

`silent_reason` 取值（`$defs/CaptureStatus.silent_reason`，UPPER_SNAKE 令牌）：

| 值 | 判定依据 | `hint` 给出的处理建议 |
|---|---|---|
| `NONE` | 健康，或证据尚不足以判定。启动后 60 秒内不作判定，证据确凿时除外；游戏自本次抓包开始以来在任何接口上都还没有连接（标题画面、开场动画；网页连接等不是游戏自己的连接不算，见下文）时同样不作判定，此时既不给出提示，也不开始路径恢复 | 无 |
| `MIDSTREAM` | 开始抓包时游戏已有连接且始终未解出 IPC；或网卡上读到了足够多的报文（≥ 20 条），而**每一条**都因未观察到握手而被丢弃在重组阶段，且系统连接表列出了游戏的连接（或开始时已有连接） | `preexisting_connections` 为 0、而当前检测到游戏连接（`game_connections_now > 0`）时为 `capture.hint.midstream_connected_later`：保持记录器开启，回到标题画面重新登录；其余情况（开始监听时已有连接，或起始数量未知）为 `capture.hint.midstream`：方便时登出到标题画面再重新登录，无需关闭游戏。两者都在仍读不到时建议导出诊断报告。开始监听时已有连接另由警告 `capture.warning.preexisting` 说明 |
| `NO_PACKETS_ON_ADAPTER` | 运行超过 60 秒，游戏已在某个接口上持有连接，而 `raw_packets_observed` 仍为 0 | 当前监听路径没有收到游戏流量，请在「捕获诊断」点「重新检测网卡」；仍无法恢复时导出诊断报告 |
| `NO_STREAM_OWNERSHIP` | 存在原始报文，但没有任何连接被系统确认属于游戏 | 点「重新检测网卡」；使用加速器或代理时，可尝试切换连接模式后重新启动游戏。不据此推断权限不足 |

自动路径恢复进行期间（`path_recovery.state = RECOVERING`，§4），`hint` 统一为「正在自动寻找可读取的游戏网络路径」一句
（`capture.hint.path_recovering`），`silent_reason` 本身照常报告。

`midstream_suspected` 的含义保持不变，等价于 `silent_reason == "MIDSTREAM"`。

`ingress` 对象是上述判定的原始依据，也是重组阶段每一条丢弃路径的计数。这些路径此前
**既无计数也不写日志**，故障因此无法被发现。

| 字段 | 含义 |
|---|---|
| `dropped_no_stream` | 报文所属连接没有被跟踪的流，这是中途接入的典型形态；或该方向此前已被放弃。也包括首部无法信任（分片、截断、偏移非法）的报文，无法安全解码的新握手（携带数据的 SYN）本身及其之后的报文，同一方向 FIN 之后的报文，以及游戏连接上被忽略的 RST：真实 TCP 栈只接受序号恰为期望值的 RST（RFC 5961），序号落后、相差半个序号空间，或超前且在空洞容忍时间内始终没有轮到的 RST 不结束连接，也不放弃该方向 |
| `dropped_no_syn` | 该方向从未观察到自己的 SYN，无法安全重放 |
| `expired_streams` | 等待系统确认连接归属超时（30 秒）而释放的流，包括游戏进程中不是游戏自己的连接（网页连接等，见下文） |
| `unconfirmed_tuples` | 从未被系统 TCP 表确认属于游戏的连接数（按连接去重）；游戏进程中不是游戏自己的连接（网页连接等，见下文）也计入这里 |
| `stream_resets` | 被放弃的流与方向数：`damaged_game_directions` 计入的每一个方向；尚未认领的流因一个无法安全解码的报文（携带数据的 SYN、序号距离存在歧义或早于本方向 SYN 的报文段、使本方向数据累计超过 4 GiB 的报文段，或 SYN 冲突）而整条释放；以及被同一四元组的新握手取代的流 |
| `adapter_dropped` | Npcap 报告的驱动或网卡丢包数，只计本次会话中承载过游戏连接的路径，其他路径上的丢包不计入。少量丢包仅降级为 `DEGRADED`；所选接口或承载过游戏连接的接口持续丢包或读取出错才判定为故障，从未承载过游戏连接的接口上发生时只关闭该接口（§4） |
| `handshakes` | 因观察到 TCP 握手而建立的流数，不区分程序。长时间为 0 表示该网卡上没有握手报文 |
| `game_connections` | 开始抓包以来系统归属于游戏的连接数，已去重，不含网页连接等不是游戏自己的连接 |
| `game_connections_now` | 最近一次读数时系统归属于游戏的连接数，不含网页连接等不是游戏自己的连接 |
| `damaged_game_directions` | 已在解码的游戏连接中被放弃的方向数（空洞在容忍时间内无法补齐、无法安全解码的报文、该方向的解码器抛出异常，或该方向没有自己的握手；解码器的异常另写入本机日志 `capture/decoder_failed`，不再使整个抓包进入故障），本次会话的累计值。该方向此后不再交出任何报文。每个被放弃的方向另带所属连接的连接键，排在该连接已交出的报文之后单独交给协议管线：该方向本次会话交出过当前档案能解析的报文（或尚无任何方向交出过）时，进行中的记录按丢失观测收尾；同一连接的另一方向交出过这类报文时不算（[state-machine.md](state-machine.md) §3.3、§3.7、§7.5）。累计值本身与 `adapter_dropped` 一样不结束任何记录，只用于校准的健康判断与诊断：该值不为 0 的会话不再计作共享校准的反驳证据与公开证据；本机校准照常使用 |

**不是游戏自己的连接不算游戏连接。** 以下连接属于游戏进程，却从不承载游戏报文：

- 网页连接：游戏进程内的组件（插件框架、内嵌网页等）连到其他主机 80 / 443 端口的连接，在标题画面就已存在
  （2026-12-06 实测：登录前游戏进程只有 23 条 443 与 3 条 80 的连接，进入游戏后才另有两条 55025 与一条 3999）。
  连到本机（127.0.0.0/8、::1）的连接仍然算，加速器的本地代理可能使用任何端口；
- 游戏进程内的服务端接受的连接：插件在游戏进程里提供的服务（悬浮窗的 WebSocket、遥控接口等）接受本机或局域网其他设备的连接，
  这类连接的本地端口是游戏进程正在监听的端口；游戏进程连到自己的服务端的本机连接同样不算；
- 没有建立连接的套接字（只绑定或正在监听）。

判断游戏是否已有连接时一律不计这些连接：`preexisting_connections`、`game_connections`、`game_connections_now`、
`network_path.game_traffic_connections`、上表的标题画面规则、路径恢复对承载接口的判断，以及 `--capture-trace` 与界面采证的
「游戏已有连接」判断都只看其余连接。这些连接也不会被解码：游戏若经其他主机的 80 / 443 端口中转连到服务器，这样的会话读不到任何数据
（目前未见这种用法，国服与国际服的游戏服务器使用其他端口）。
游戏进程的监听端口取自系统 TCP 表，解码时每秒读取一次，游戏进程出现新连接时立即再读一次，因此刚启动的服务端接受的第一个连接也不会被算作游戏连接；
这次读取失败时，新出现的连接暂不认领，下一次读取再判断，连续约 20 次（约 1 秒）读不出之后改用上一次读到的监听端口。
§4 的网卡推荐仍看游戏进程的全部连接，只有其中「标题画面」的判断不计这些连接；除 `game_traffic_connections` 外，`network_path` 的连接计数同样包括这些连接。

**刚启动的游戏。** 游戏进程启动不足 20 秒时，它还不可能进入游戏世界：启动与第一次连接游戏服务器之间隔着开场、
标题画面与一次点击，承载游戏数据的区域连接要到选完角色之后才建立。因此开始监听时游戏进程启动不足 20 秒，
`preexisting_connections` 记为 0（日常监听、新加入的网卡与界面采证都按此处理），无论它持有哪些连接、经由哪个代理；
启动时间取自内核进程表，读不到时不适用。本机日志 `capture/monitor_started` 另记 `connections_at_start`（计入之前的连接数）与
`game_launched_just_now`；界面采证的 trace 文件头同样带 `game_launched_just_now`，据此可以区分按规则记的 0 与连接表中确实没有连接。

**仍会计为游戏连接的网页流量。** 上述端口规则看不出经本机或局域网代理转发的网页流量（例如系统代理模式的 Clash、v2rayN，
`127.0.0.1:7890`）：这类连接与加速器的本地代理无从区分，仍算作游戏连接。因此使用系统代理时，下列情形仍可能显示
「自动记录暂不可用」：记录器在游戏启动 20 秒以后才开始监听（开始时即计入 `preexisting_connections`）；或在标题画面停留超过
60 秒，期间经代理新建的网页连接被认作游戏连接，随后判为 `NO_STREAM_OWNERSHIP` 或 `MIDSTREAM`。`--capture-trace` 不使用
上述 20 秒规则。

`game_connections` 是累计发现的连接数，聊天等后台连接也会计入，不能据此判断玩家是否重新登录过。诊断提示使用开始监听相应路径时的
`preexisting_connections` 和当前的 `game_connections_now`，按上表 `MIDSTREAM` 一行选择 `capture.hint.midstream` 或
`capture.hint.midstream_connected_later`。开始监听时已有游戏连接（`preexisting_connections` 大于 0）由警告
`capture.warning.preexisting`（「记录器开始监听相应网络路径时，游戏已有连接，这些连接上的数据可能漏记……」）说明，
提示不再重复这一句；路径恢复进行期间不显示该警告。解出 IPC 后，只要仍有已列出的游戏连接无法解码，该警告继续保留，
提示部分连接存在漏记风险。

上述计数（含 `handshakes`、`game_connections` 与 `game_connections_now`）每 30 秒以 `ingress_stats` 事件写入本机诊断日志，
同一行还有 `packets_observed`、`messages_decoded`、`ipc_decoded`、`decode_errors`、`preexisting_connections`、`silent_reason`
与 `uptime_ms`，因此一次无记录的会话在事后仅凭日志便可大致定位，也能看出 `MIDSTREAM` 选了哪一句提示。
该事件另带解析队列丢弃的报文数 `queue_dropped`：它与 `damaged_game_directions` 一样，
不为 0 时该会话不再计作共享校准的反驳证据与公开证据（`SharedCandidateVerifier`、`CalibrationEvidenceCollector`）；
本机校准仍照常使用该会话的报文，只把健康读数记入诊断，日志据此可以解释校准为何没有进展。日志中不含任何地址、路径或报文内容。

**两个超时时长含义不同，不可混用。** 等待连接归属确认的时长为 30 秒。默认 Oodle 模式需要
复制并扫描 `ffxiv_dx11.exe`，在磁盘缓存未预热时可能超过 5 秒；以 5 秒淘汰该连接，就会使其无法完成归属确认。
按等待时长释放只在解码循环开始之后发生；系统 TCP 表在某一次处理中列为游戏所有、即将由该次处理认领的连接，
不会先因等待达到 30 秒而被释放，因为第一次处理在 Oodle 初始化完成之后才开始，初始化本身可能超过这一时长。
空洞容忍时长为 5 秒，且**只丢弃该方向的滞留报文**，解码器与另一方向继续工作。
此前的实现会连同解码器一并删除整条流，一次丢包便会使一条正常连接的全部计数永久停止增长，且不报错。

**首包缓冲预算耗尽不再中止抓包。** pcap 过滤器按本机地址过滤而非按进程过滤，本机所有程序的
TCP 流量共用同一份预算；归属确认又需等待 30 秒，一次普通下载便会将预算填满。预算耗尽时
释放的是**最旧且尚未被认领的连接**，整条释放而非截断，并计入 `ingress.expired_streams`。
仅当每一条被跟踪的流都已进入解码、无可释放时才 fail-closed。
"绝不将残缺的前缀送入解码器"这一约束保持不变。

**无法安全解码的单个报文同样不再中止抓包，只影响其所属连接。** 首部无法信任的报文（分片、截断、偏移非法）
连四元组都不可信，不归入任何流，只计入 `dropped_no_stream`；它所属的流若因此留下空洞，按上文的空洞规则处理。
携带数据的 SYN、序号距离存在歧义或与已见 SYN 冲突的报文，以及在下述计数中越过零点的报文段，在接收时只作用于它所在的那条流：
尚未认领的流整条释放，已在解码的流只放弃该报文所在的方向，另一方向与其他连接照常解码。期望序号在报文排队期间可能前移，
因此报文交给解码器之前还会按当时的期望序号复查一次序号距离；复查只发生在已在解码的流上，不通过时同样只放弃该方向，
并与接收时一样带上所属连接报给协议管线（`damaged_game_directions`）。此前它们会让整个抓包停止，
而 pcap 过滤器放行的是本机所有程序的 TCP 流量，任何一次大流量下载都可能触发。
每个方向的序号从该方向自己的 SYN 起算（该 SYN 记为 0），交给解码器的报文也改写为这一计数，因此线路上的 32 位序号回绕
不影响解码，持续整个登录期间的游戏连接在回绕之后照常交出报文。在这一计数中越过零点的报文段，即使本方向数据累计超过
4 GiB 的报文段与早于本方向 SYN 的报文段，仍按上述规则只对其所在的流拒收。

## 6. 有界队列与背压

- 容量默认 4096 条，可通过 `application_settings` 的 `capture.queue_capacity` 调整
  （范围 512–65536，超出范围时自动调整至最近的边界值）。
- 队列满时的策略为**丢弃最旧的报文**，并累加 `packets_dropped`。
- **绝不**阻塞向队列交付报文的解码线程，**绝不**允许队列无界增长。
  解码线程一旦阻塞，读取线程随之等待重组缓冲区的锁，进而造成驱动层丢包，其诊断难度高于本软件自身丢包
  （线程模型见 [architecture.md](architecture.md) §4）。
- 恒等式为 `offered == delivered + dropped`。单元测试以 10 万条报文配合一个阻塞的 sink
  验证该恒等式，并同时验证队列占用不超过容量。
  `tests/Collector.IntegrationTests/Capture/SoakTests.cs` 在完整抓包链路上再次验证同一恒等式：
  使用真实的 `CaptureController`、有界队列、档案解析器、状态机与 SQLite，
  以不低于 5000 msg/s 持续推送混合流量，包括合法记录、未知 opcode、畸形长度、重复报文
  与 2 万条突发，最后断言 `messages_decoded == parse_ok + parse_fail + ignored + dropped`
  严格相等。实测数值见 [release-checklist.md](release-checklist.md) 第 4 节。
- 解析线程为**单线程**，按观察顺序调用 `IDecodedMessageSink.Accept`。
  队列自身会捕获接收端（sink）的异常并计入 `SinkErrorCount`，工作线程不会因此崩溃。生产环境下的
  `CaptureController` 会将该会话置为 `FAILED`，避免界面仍显示运行中而后续记录持续丢失。
- 发生丢弃时，丢失本身即作为事件序列空洞交给状态机：进行中的已进本记录判定为 `INTERRUPTED`，
  尚未进本的匹配按「进本前取消」收尾并标记待复核（见 [state-machine.md](state-machine.md) §3.3、§3.7）。

## 7. 监视器故障

Machina 在自身线程内将失败写入 `Trace`，而不向调用方抛出异常。因此
`MachinaCaptureSource` 在抓包期间挂载一个 `TraceListener`，其行为如下：

- Machina 的每一行 trace 都会被脱敏并**分类**为 `fatal` / `decode_error` / `diagnostic`，
  但落盘的**只有该分类**，形式为 `capture/monitor_trace {kind}`。上游 trace 字符串可能含有
  报文十六进制、地址与路径，因此文本本身不跨越日志边界。
- 写盘同时采样。每一类在每个抓包源生命周期内最多写 **8** 行，此后按至多 **30 秒**一次
  汇总为 `capture/monitor_trace_summary {fatal, decode_error, diagnostic, interval_ms}`，
  并在停止时补写一次。缺少该采样层时，一次丢包会导致该方向后续每个压缩 bundle 各写一行，
  40–70 分钟便会将当天日志滚动覆盖。**采样仅减少磁盘写入**，
  下述计数与故障通知不会有任何遗漏。
- 命中致命标记（`Cannot load`、`Unable to retrieve network data`、`PcapException`、
  `Error opening`、`Cannot find one or more signatures`）时，抓包进入 `FAULTED`
  （契约中 `state = FAILED`），会话以 `end_reason = ERROR` 关闭，
  并通过 `ICaptureLifecycleListener` 通知状态机：已进本的记录按 `INTERRUPTED` 收尾，尚未进本的匹配按「进本前取消」
  收尾并标记待复核（[state-machine.md](state-machine.md) §3.3）。

缺少这一层时，启动后即失效的监视器只会表现为报文数持续为 0，与选错网卡的表象相同。

## 8. 诊断日志

- 位置：`%LOCALAPPDATA%\MentorRecorder\logs\collector-YYYYMMDD.log`
- 格式：结构化日志，每行一条 JSON，字段为 `ts` / `level` / `component` / `event`
  以及有限的元数据。
- **绝不写入**：原始字节、十六进制转储、聊天内容、角色名、IP、MAC、SID、
  其他用户的路径、其他玩家信息。允许写入：opcode 编号、方向、长度、解析出的 id 型字段、
  档案 id、计数与耗时。唯一的有意例外是取证会话的 Oodle 本机查找：`oodle_signature_discovery` 以 8 位一组写出游戏主程序的
  SHA-256；作为最后手段时，`oodle_signature_sections` 写出 PE 节表，`oodle_signature_context` 写出调用点附近每段不超过
  384 字节的机器码（按字节以空格分隔）。这些内容来自磁盘上的游戏文件，不是报文，范围见
  [privacy-boundary.md](privacy-boundary.md) §5 与 `protocol-profiles/oodle-signatures/README.md`。
- 兜底机制：`RotatingFileLogger.Sanitize` 在写盘前逐条替换下列六类内容。
  Machina 的 trace 行同样经过该步骤后才落盘。它是防止意外写入的安全网，不是保证：
  调用方可以有意改变写法绕过它，上述 Oodle 事件即为此而以 8 位一组或按字节分隔写出，除此之外不得这样做。

  | 类别 | 匹配 | 替换为 |
  |---|---|---|
  | 游戏安装路径 | 以 `game\ffxiv_dx11.exe` 结尾的路径（包括不在用户目录中的），最先执行 | `[game-dir]` |
  | 任意用户的 profile 路径 | `[A-Za-z]:\Users\<name>` | `%USERPROFILE%` |
  | Windows SID | `S-1-<n>-<n>…` | `[sid]` |
  | IPv6 字面量 | 完整八段式与各种 `::` 压缩式 | `[ip6]` |
  | IPv4 字面量 | 点分四段 | `[ip]` |
  | 十六进制串 | 连续 **16 位及以上** | `[hex]` |

- 十六进制串的门槛取 16 位而非 8 位，目的是**保留短哈希 id**。适配器指纹为 SHA-256 的
  前 12 位（`SanitizedDiagnosticsReport.AdapterFingerprintLength`），UUID 的分段更短。
  这两类值不泄漏任何信息，却是日志中区分两张网卡、两个会话的唯一依据。
  脱敏只应移除敏感信息，不应同时删除定位问题所需的信息。
- 替换顺序固定，匹配范围宽的规则先执行，且**宁可多删**。损失少量上下文是可接受的代价，
  遗留一个地址则是事故。
- 六类规则全部由 `tests/Collector.UnitTests/Diagnostics/DiagnosticsLogHygieneTests.cs` 强制，
  **不存在 Skip 用例**。其中一个用例专门反向断言 12 位指纹与 UUID 不会被误删。
- 滚动策略：**按大小**滚动，单文件上限 2 MiB，最多保留 5 个文件，总量上限约 10 MiB，
  另按保留天数清理（设置项 `diagnostics.log_retention_days`，1–90 天，默认 7 天）。当前文件无法滚动时（例如被其他程序打开且不允许删除），该行仍追加到文件末尾，
  失败的滚动每分钟最多重试一次；文件达到 4 MiB（上限的两倍）后不再写入新行，丢弃的行计入「未能写入」的提示，
  当天的文件中留一条 `log_lines_dropped` 说明；过期文件暂时删不掉时，在之后的某一天再删除，触发清理的那一行照常写入。
- 日志写入失败（磁盘已满、权限不足）**绝不**导致进程崩溃。诊断信息可以放弃，用户数据不可以。
- 采集服务无法启动的原因同样写入日志。数据库无法打开（文件损坏、不是数据库，或被其他程序占用）时记一条
  `startup/open_failed`，含错误码与原因说明。本机通信管道已被占用时记一条 `startup/already_running`，
  其 `holder` 字段区分三种占用者：正常应答的本软件实例（`ANSWERED`）、占用管道却不应答的实例（`SILENT`），
  以及属于另一个 Windows 账户或以管理员身份运行的占用者（`OTHER_ACCOUNT`，此时采集服务以退出码 3 停止启动，
  见 [architecture.md](architecture.md) §2.4）。
- 进程列表持续读取失败时的 `capture/process_listing_failed` / `capture/process_listing_recovered` 见 §3。
- 国服与国际服的通关结算（[protocol-profile-format.md](protocol-profile-format.md) §12；繁中服不比较）每被当前生效的解析器识别一次，
  记一条 `protocol/duty_clear_signal`（Info）：`run_id`（结算到达时进行中的记录，没有时为 null）、
  `state_before`（结算遇到的状态：`IDLE` / `MENTOR_MATCHED` / `ENTERED_DUTY`，已收尾的记录按 `IDLE` 计）、
  `completed`（这次结算是否使该记录收尾为通关），以及本次抓包会话至此的累计数 `signals` 与 `completions`
  （与 §5.2 相同）。由结算收尾的记录，在同一个解析器随后交给状态机的第一次换区（即离开副本）时再记一条
  `protocol/duty_clear_exit`（Info）：`run_id` 与 `clear_to_exit_ms`（从结算到离开副本的毫秒数），只记一次。
  结算与换区之间若有丢失，这一条不记：解析队列溢出、承载档案报文的连接方向被放弃、游戏连接全部断开、
  抓包停止，或解析器被替换（重新绑定、换用或撤下档案）。两条都不含负载、哈希、opcode 或副本编号。
  抓包会话结束时的 `capture/session_closed` 另带 `duty_clear_signals` 与 `duty_clear_completions`，
  即整个会话的总数。
- 国服与国际服副本的开始宣布与剩余时间（[protocol-profile-format.md](protocol-profile-format.md) §13）在副本内遇到导随记录、
  并决定了这一场是中途加入还是开局进入时，记一条 `protocol/duty_start_signal`（Info）：`kind`（`commenced` / `time_remaining`）、
  `run_id`、`seconds`（时限或剩余秒数）、`decided = true` 与 `joined_in_progress`（判定结果）。已判定之后再收到开始宣布时
  同样记一条（`decided = false`，`joined_in_progress` 为已有判定）——这是与「中途加入的玩家收不到开始宣布」相反的形状，
  真机核对要看的正是它（[state-machine.md](state-machine.md) §3.14）。副本外的报文与已判定后的剩余时间不记。
  不含负载、哈希、opcode 或副本编号。
- 角色识别（[state-machine.md](state-machine.md) §3.1）记在组件 `character_identity` 下，元数据只有 `count` 与 `error`
  （异常类型名），不含角色编号、摘要或密钥指纹：`key_unusable`（密钥文件当前用户无法解密，`count` 为连续失败的会话数）、
  `key_replaced` / `key_replace_failed`（连续 3 次之后替换密钥文件成功或失败）、`key_unavailable`（密钥文件暂时读不到）、
  `key_load_failed`（读取密钥或删除其他密钥下的角色时出错，本次会话不区分角色）、`identities_removed`（删除了其他密钥下的角色，
  `count` 为行数）、`observation_failed`（处理登录报文或核对角色时出错，抓包照常进行）、`identity_limit_reached`（区服已记下 64 个角色，
  新角色未记下）、`character_unknown_at_match`（匹配报文所在的连接在本会话中没有登录报文，或记录不来自某条连接，这一场记为未分配）、
  `login_not_recognised`（本会话一条登录报文也没有认出时的第一次匹配，每个会话只记一次；这一场归入当前档案，但区服有两个或更多档案、且本机最近一次认出的角色不属于当前档案时记为未分配，
  见 [state-machine.md](state-machine.md) §3.1）、
  `connection_limit_reached`（本会话跟踪的 TCP 四元组达到 256 个，遇到第 257 个四元组时拒绝判定，每个会话只记一次，`count` 为该上限）。
  带 `error` 的行，以及 `key_unusable`、`key_replace_failed`、`key_unavailable`、`login_not_recognised`、`character_unknown_at_match`
  与 `connection_limit_reached` 为 Warn，其余为 Info。
  相关设置 `capture.character_identification_enabled`（是否区分角色，默认开启）与 `capture.character_identity_key_failures`
  （连续无法解密的会话数）见 [data-model.md](data-model.md) §6。

## 9. 脱敏诊断报告

诊断页的「导出诊断报告」生成一份脱敏的 JSON，供用户附在 issue 中提交。桌面端先请用户选择保存位置，
默认是「文档」文件夹中的 `mentor_diagnostics_<yyyy-MM-dd_HHmmss>.json`（§9.1）。
该报告采用**白名单**机制而非过滤机制，只复制下列字段，因此后续向快照中新增字段不会造成意外泄漏。

包含：`report_version`（当前为 2，见下）、`generated_at_utc`、`app_version` / `collector_version`
（两个二进制同一个版本戳）、`ipc_protocol_version`、`live_capture_status`
（本次构建的 `CaptureDiagnosticsSnapshot.LiveCaptureStatus`）、`public_distribution_ready`、
`boundary`（`monitor_type` / `injected_hook_enabled` / 监听端口数（恒为 0） /
`outbound` / `reads_game_process_memory` / `reads_game_executable` / `oodle_mode`）、
`npcap`（状态、是否安装、版本、兼容模式、AdminOnly、是否提权）、
`game`（是否运行、`process_id`、区服、`game_build`、实例数、客户端已运行的时长 `uptime_ms`、安装路径是否可读）、
`adapter`（是否已选、指纹、地址数量）、
`network_path` 与 `path_recovery`（与 `CaptureStatus` 同名对象共用 §4 所述的白名单）、
`capture`（`state`、契约状态 `contract_state`、`degraded`、时长、连接数、速率、`last_error_code`、`last_error_detail`、
`silent_reason`、`preexisting_connections`）、
`counters`（全部计数器，包括 §5.2 的 `duty_clear_signals` 与 `duty_clear_completions`）、`profile`（`origin`，取值为随包、本机校准或共享校准；
`status`、`profile_id`、`region`、`game_build`）、
`calibration`（状态、客户端版本、模板档案 id、本机档案 id、绑定时刻、阻塞原因、进度、`evidence`、`shared`（§9.6）等；
**不含**时间线，因为时间线记录了用户完成过的副本与轮盘）、`run`（`state`、`last_valid_event_at_utc`、`last_valid_event_kind`）、
`recent_parser_errors`（与 §5.3 为同一批行，由同一个渲染函数产出，
因此提交的报告与诊断页的截图不会出现差异）、
`last_validation_failure`（最近一次失败的界面采证中首个失败的 `category`、`stage` 与 `at_utc`，没有失败过时为 `null`；
只含这三个枚举与时间，不含任何报文、路径或地址；此后的采证成功不会清除它，下一次失败才会替换）。

手动导出的报告另含 `desktop_hang`。它查询本机 Windows「应用程序」日志最近七天内
本程序最新的 1002 挂起事件或 1001 `AppHangB1` 报告。同一次挂起的两条记录按报告 ID 关联。
`status` 取 `found`、`not_found` 或 `unavailable`。找到记录时附带 `recorded_at_utc`、`event_id`，
以及可用的 `desktop_version`（版本数值数组）、`image_timestamp` 和 `hang_signature`。
`not_found` 表示查询范围内无匹配记录。导出内容排除 Windows 报告 ID、原始事件、应用路径及转储。

桌面端发起的导出另含 `desktop`，记录桌面端在导出这一刻的界面状态，供排查整机卡顿、画面冻结一类问题
（例如与录屏软件、加速器同时运行时）。内容由桌面端随请求提供（§9.1），采集服务逐项校验后重新写出：

- `graphics_api`：主窗口的图形接口，取 `DIRECT3D11`（Windows 默认）、`DIRECT3D12`、`OPENGL`、`VULKAN`、
  `SOFTWARE`（软件渲染，不经过显卡）、`OTHER` 或 `UNKNOWN`；
- `gpu_vendor`：主窗口所用显卡的厂商，按 PCI 厂商编号取 `NVIDIA`、`AMD`、`INTEL`、`MICROSOFT`
  （WARP 软件适配器）或 `OTHER`；图形接口不提供编号时（OpenGL、软件渲染）为 `UNKNOWN`；
- `animations`：界面动画是否开启，取导出时 Windows「显示动画」的设置，关闭时为 `false`。运行中改动这项设置会即时反映；
- `floating_window`：统计浮窗的 `visible`（是否打开。打开时它是置顶于游戏之上的窗口，记录副本期间有循环动画）、
  `form`（`FULL` 完整窗口或 `MINI` 单行小条）与 `locked`（是否已锁定为鼠标穿透）。

`desktop` 只含上列枚举与开关，不含显卡名称、驱动版本或其他自由文本。它只反映导出时的状态：统计浮窗是否打开不跨启动保留
（`form` 保存在设置中），重启电脑或本软件之后导出的报告不能说明重启之前是否打开过它。旧版桌面端与其他客户端的请求不带此项，报告也就没有 `desktop`。

`--capture-doctor --json` 在该白名单之外另加两项，因为它运行于**尚无数据库、尚无 IPC**
的场合：`adapter_count`，以及 §9.3 的 `oodle_temp_copies`。

报告**不包含**下列内容，该约束由 `tests/Collector.UnitTests/Export/ExportDiagnosticsReportTests.cs`
以正则逐条断言：任何 IPv4 / IPv6 字面量，包括已打码的地址；任何文件系统路径，以及
`%USERPROFILE%` 等环境变量占位符；任何 Windows SID；`adapter_id` 本身；任何十六进制报文
转储；任何 `warnings` 自由文本。报告中唯一的自由文本是 `capture.last_error_detail`：最近一次错误写给玩家的说明，
出错时可能带有异常说明，因此写出前经过与日志相同的 `RotatingFileLogger.Sanitize`（§8）。

### 9.1 导出方式

导出由 IPC 消息 **`ExportDiagnosticsReport`** 完成：

```
→ { "target_path": "C:/Users/<me>/Desktop/diag.json",   // 可省略
    "desktop": { "graphics_api": "DIRECT3D11", "gpu_vendor": "NVIDIA", "animations": true,
                 "floating_window": { "visible": true, "form": "FULL", "locked": false } } }   // 可省略
← { "target_path": ..., "byte_count": ..., "completed_at_utc": ... }
```

- `desktop`（`$defs/DiagnosticsDesktopState`）给出时，四项及 `floating_window` 的三项都必须提供，取值只能是 §9 所列枚举与布尔值；
  多出的字段、未知取值或缺项均以 `ERR_BAD_REQUEST` 拒绝，不会把桌面端给出的任意文本写进报告。
  桌面端在用户选定保存位置之后读取当时的状态，因此报告描述的是写出那一刻。
  早于此项的采集服务会以 `ERR_BAD_REQUEST` 拒绝整个请求；桌面端这时去掉 `desktop` 再请求一次，报告照常写出，只是没有这一节。

- 桌面端总是给出 `target_path`：保存对话框选定的路径（默认「文档」中的 `mentor_diagnostics_<yyyy-MM-dd_HHmmss>.json`），
  或 `--export-target` 指定目录下的同名文件；用户取消对话框时不发出请求。
- 省略 `target_path` 时写入 `<数据库目录>/diagnostics/diag_<yyyyMMdd_HHmm>.json`；
  指向一个已存在的目录时，以同样生成的文件名写入该目录。
- 目标可以是个人文件夹之外的任意可写本地目录，包括其他盘符。
  该消息与 `ExportCsv` / `ExportJson` / `BackupDatabase` / `ExportCandidateEvidence` 共用
  `ExportPaths`，拒绝 UNC、网络映射盘、设备路径及备用数据流；目录链接或文件链接的最终目标
  也必须位于本机。
- **只有本软件自行生成的文件名** `diag_<yyyyMMdd_HHmm>.json` 会被就地替换。报告本身即一次
  新的观测，同一分钟内导出两次会落到同一个文件名上。其余目标文件已存在时返回
  `ERR_EXPORT_FAILED`，除非请求中显式带有 `overwrite: true`。文件对话框中的一次误操作
  不应破坏用户的文档。桌面端只对在系统保存对话框中选定的路径发送 `overwrite: true`：该对话框在目标已存在时
  会先询问是否替换；由 `--export-target` 指定目录得到的路径不带该字段，已存在的文件仍被拒绝。

命令行 `--capture-doctor --json` 仍然保留，用于**尚无数据库、尚无 IPC** 的场合。
例如 docs/live-validation-guide.md 要求测试者在任何抓包之前先执行一次。
桌面端不再使用该子进程通路。
`--capture-doctor` 与 `--capture-trace` 都不加载协议档案，因此自检（包括 `--capture-trace` 拒绝启动时打印的同一份自检）
报告的协议档案状态是 `NONE`；文本输出在「协议档案」一节注明这并不表示本软件没有可用的档案，
本软件实际使用的档案及其状态见「捕获诊断」页。

### 9.2 抓包取证 trace（`--capture-trace`）的内容范围

`--capture-trace <out.jsonl>` 是第二种脱敏产物，用途与诊断报告不同。诊断报告说明本机当前
处于什么状态，trace 则记录一段时间内出现过哪些 opcode。它属于
[privacy-boundary.md](privacy-boundary.md) §5 所定义的诊断模式产物：由用户显式开启、
容量有界、并按保留策略清理。

**保留策略**（`CaptureValidationController.SweepTraces`，在启动时与每次会话结束后各执行一次）：
界面发起的验证将每次会话写入 `<数据库目录>\traces\<时间戳>-<GUID>\`，只保留**最近 10 次**
会话，且不保留超过 **7 天**的会话。清理只删除该服务自身按上述命名规则写入的完整会话目录，
用户自行放入的内容一律不动。命令行 `--capture-trace <out.jsonl>` 写入的是用户指定的文件，
不受该策略约束，也不会覆盖已有输出。

**时长上限**：界面发起的验证最长运行 **2 小时**
（`CaptureValidationServices.MaxSessionDuration`，从开始验证起计，含等待游戏或重启的时间），到时自动停止。
验证占用抓包期间不会自动记录，捕获诊断页的提示会写明这一点。验证结束时其抓包源若未能释放，采集服务从 5 秒起
按倍增的间隔（最长 5 分钟）自动重试释放；在此期间同样不会自动记录，状态中的提示为「上一次采集验证未能完全结束，
正在自动重试收尾，期间不会自动记录。如长时间未恢复，请重新启动本软件。」命令行
`--duration-seconds <n>` 最大取 86400；**省略该参数或取 0 表示不限时长**，
此时只有行数上限（`--max-lines`，默认 20 万、最多 25 万；开启 `--duty-phase-probe` 时默认与上限均为 10 万）、Ctrl+C 与游戏退出可以结束它。

trace 同样采用**白名单**机制，每条消息只写入下列字段。

| 字段 | 含义 |
|---|---|
| `seq` | 本次取证内的序号 |
| `t_ms` | 相对取证开始的**单调**毫秒；消息与标记行共用同一时钟（在采集源创建之前启动），两者可以直接比较 |
| `at_utc` | UTC 时间戳，取自**本机时钟**。该行为自 0.2.4 起生效，更早版本的取证在此处记录的是服务器 epoch |
| `epoch` | 该报文所属压缩包的**服务器 epoch**（毫秒）。`at_utc` 改用本机时钟之后，两代取证依靠该字段对齐 |
| `conn` | 连接标识：连接键（§5.4）的前 8 位，只用于在同一份取证内区分连接，不含任何地址，跨会话不可关联 |
| `dir` | `S2C` / `C2S` |
| `seg` | 段类型 |
| `op` | opcode，写作 `0xNNNN` |
| `len` | **负载长度**（字节数） |
| `h12` | 负载 SHA-256 的**前 12 位**十六进制 |
| `duty_phase` | 仅在开启 `--duty-phase-probe` 且该消息是探针认出的交战线索时出现：`kind`（线索种类），以及该种类所需的少数字段——NPC 的顺序别名（`source_npc` / `target_npc`，技能效果为 `targets[]` 中的 `index`、`npc` 与 `damage_candidate`）、`effect_sequence`，或副本开始与通关的副本控制编号 `director`；不含任何角色编号原值，也不含玩家 |

`h12` 仅用于在同一份取证内比对重复负载。它不是加密手段，也不构成匿名化保证，
不能作为公开分享整份 trace 的依据。

文件首行为文件头，包含 `trace_version` / `synthetic` / `started_at_utc` / `npcap_version` /
`game_build` / `region` / `adapter_fingerprint` / `collector_version` / `oodle_mode` /
`midstream` / `preexisting_connections` / `live_capture_status`，其中最后一项与 `--capture-doctor` 报告的是同一取值；
`preexisting_connections` 是开始时游戏已有的连接数（不计 §5.5 所列不是游戏自己的连接，读不出时为 `null`），`midstream` 表示它是否大于 0。
界面采证写出的文件头另有 `game_launched_just_now`：为 `true` 时 `preexisting_connections` 是按 §5.5 的 20 秒规则记的 0。
开启身份探针时另有 `identity_probe: true`，开启 `--duty-phase-probe` 时另有 `duty_phase_probe`（探针格式版本）。
末行为 summary，包含消息数、解码错误、丢弃数、时长、是否因行数上限被截断、
Top 40 opcode，以及按连接标识汇总的每条连接的消息数、首末时间与不同 opcode 数（最多区分 64 条连接，
其余只计数）；开启探针时另有 `identity`（见下文）或 `duty_phase_probe`（线索行数、是否截断、别名数、未能记下的别名引用数与按种类的计数）。两者之间可能夹有用户输入的标记行（`marker` / `t_ms` / `at_utc`）。

**身份探针（默认关闭）。** 最初用于在实现角色独立进度之前，核实哪个字段能够区分本人的不同角色。按角色统计与国服的自动识别已随
1.9.0 提供，识别依据是登录报文中的标识（[state-machine.md](state-machine.md) §3.1），而探针的结论判断的仍是连接的段头编号，
该编号对同一角色并不长期稳定：结论只说明这一轮读到的连接标识是否不同，不代表正式识别所用的登录标识。
有两个入口：命令行取证加 `--identity-probe`；界面上「捕获诊断 › 工具 › 角色识别采证」按步骤进行的一轮
（`StartCaptureValidation.identity_probe`，[ui-design.md](ui-design.md) §4.4）。
开启后文件头多出 `identity_probe: true`，消息行之间夹有身份行，summary 多出 `identity` 一节。不开启时，
文件与没有这项功能时逐字节相同。身份行有三类：

| `identity` | 何时写入 | 字段 |
|---|---|---|
| `header_target` / `header_source` | 某条连接上第一次出现一个指向本机客户端的段头编号时（下行取目标方，上行取来源方；为 0 的不写） | `seq` / `t_ms` / `conn` / `id` |
| `payload_prefix` | 某条连接上每个下行 opcode 的前 2 次出现（每个检查点之后重新计数），且段头的来源方与目标方是同一个非 0 编号（即关于本人角色、发给本机客户端的报文）、负载不少于 8 字节、前 8 字节不全为 0 | `seq` / `t_ms` / `conn` / `op` / `len` / `p8` / `self_at` |
| `checkpoint` | 写入一个步骤标记（`character_a` / `character_b` / `character_a_again` / `after_teleport` / `after_duty`）之后 | `marker` / `t_ms` / `samples` / `named` / `top`（最多 3 个 `{id, count}`） |

`id` 与 `p8` 都是以**本机密钥**计算的 HMAC-SHA256 的前 12 位十六进制：`id` 对应段头中的 32 位编号，
`p8` 对应负载的前 8 字节（登录类报文在此处携带角色标识）。`self_at` 是段头目标编号在负载前 512 字节内
按 4 字节对齐首次出现的偏移，没有则为空；它是位置，不是取值。summary 的 `identity` 包含密钥指纹 `key_id`
（8 位，只用于判断两份取证是否出自同一把密钥）、身份行数、是否截断，以及按连接与类别汇总的每个 `id` 的出现次数与首末时间
（每条连接每类最多 16 个，最多 64 条连接；超出部分的出现次数计入 `untracked_sightings`）。身份行另有 2 万行的上限，
不受消息行上限影响。

**检查点与结论。** 步骤标记表示玩家刚做完的一步：用第一个角色进入游戏、换成第二个角色、换回第一个角色，
以及可选的传送之后、进出副本之后。写入步骤标记时，探针在记住的最近 256 条下行报文里，取确认前 15 秒内最新的 40 条
（`samples` 为实际条数，各条连接合计），`top` 列出其中出现最多的段头目标编号摘要。同时满足三条才认定它是「此刻的本人」
（`named` 为真）：不少于 20 条；某个编号占到八成；该编号最近一次出现距确认不超过 5 秒。登录步骤另有一条：
「换成第二个角色」「换回第一个角色」只计入上一个登录步骤确认之后才出现的连接（每次登录都会新建游戏连接），
因此刚离开的角色已有连接上的流量不会被读成新角色；它在那次确认之后新开的连接（例如登出前又换了一次区）仍会计入，
只能靠上面三条排除。标题与选角色阶段的连接流量很少，凑不够条数。记录首次出现时间的连接最多 256 条，超出的连接按最早出现处理：
登录步骤不计入，其余步骤照常计入。检查点判断的是步骤标记写入之前已写入的报文，点击与写入之间排队的片刻（通常为毫秒级）到达的报文也会计入。
确认得太早时读不到任何人（`named` 为假），而不是读成别人；同一步骤可以重复确认，以最后一次为准。
可选步骤只在「换回第一个角色」之后确认的才参与判定。summary 的 `identity`
因此另有三项：`checkpoints`（每个步骤最后一次确认的 `marker` / `t_ms` / `samples` / `id`，未能认定时 `id` 为空）、
`result`（`INCOMPLETE` / `DISTINGUISHED` / `SAME_IDENTITY` / `UNSTABLE`，含义见 contracts/CHANGELOG.md 2026-11-14）
与 `login_candidates`：在相邻检查点之间，探针记下每个 opcode 最后一次的 `p8`，并列出第一个角色两次相同、
第二个角色不同的 opcode 及其长度（最多 16 个），即携带长期角色标识的登录报文的候选。这三项只含摘要、opcode 与长度。
界面采证的状态只返回 `identity_result` 与各步骤是否读到（`identity_steps`），不返回摘要。
页面上的三种结论（「可以区分」「不能区分」「连接标识不稳定」）与第 ④ 步的保存摘要都写明比较的是「连接标识」，
不代表软件自动识别角色的结果。

`payload_prefix` 只取关于本人角色的报文，其他玩家的生成、聊天、调查等报文因段头来源方不是本人而不在其列。
但关于本人的报文开头仍可能是别人的标识（例如小队列表），因此 `p8` 不保证对应本人，
它可能是其他玩家标识的带密钥摘要：这是开启探针时对上文「不含其他玩家信息」的唯一例外，也是探针默认关闭、
取证文件不公开分享的原因之一。

密钥为 32 个随机字节，首次使用时生成于数据目录下的 `identity-probe.key`（默认 `%LOCALAPPDATA%\MentorRecorder`，
设置了 `MR_DATA_DIR` 或使用开发构建时随之改变，`key_id` 也就不同），不写入取证文件、日志或诊断导出。
文件内容以 Windows DPAPI 按当前用户加密，因此随数据目录一并拷贝给他人时，对方得不到可用的密钥。32 位编号若不加密钥直接取摘要，可以被穷举还原；加上只存在于本机的密钥之后，
取证文件只能说明「本机的两次观测是否为同一个值」，离开本机即无法还原，也无法与其他机器的取证相互比对。
记录归属所用的角色识别使用另一把密钥（数据库所在文件夹的 `character-identity.key`）与不同的摘要域，取证文件中的摘要因此也无法与数据库中的摘要相互比对
（[privacy-boundary.md](privacy-boundary.md) §5）。
密钥文件存在但不是当前用户可用的密钥时拒绝开始，不自动重建，否则此前的取证将在没有任何提示的情况下失去可比性；
暂时读不到（被占用等）时同样拒绝，并提示稍后重试。界面采证遇到这两种情况时，这一轮以失败结束、不生成取证文件，
页面显示对应的说明（`capture.validation.failed_identity_key_invalid` / `…_unreadable`）。
其他失败按首个失败的类别（诊断报告的 `last_validation_failure.category`）选择说明：Npcap 打不开或读不了网卡为
`capture.validation.failed_npcap`，游戏版本的数据尚未适配为 `…failed_game_data_format`，读不到游戏主程序为
`…failed_game_executable`，读不到连接信息为 `…failed_network_data`；无法归类时仍为 `capture.validation.failed`。本机日志的 `validation_failed` 一行带 `category`、`stage` 与 `error_type`；
读写密钥或取证文件、清理资源失败时另带经过脱敏的 `error_message`，监视器报告的故障不带。
这些说明都以「没有读到数据」为前提，只用于开始记录之前的失败（`stage` 为 `Waiting` 或 `Starting`）；
已经在记录的一轮中途失败时仍显示 `capture.validation.failed`，已写出的文件照常保留。
探针不读取角色名，不写入编号或标识的原值（由 `tests/Collector.UnitTests/Capture/CaptureIdentityProbeTests.cs`
对产出的字节反向断言）。`--trace-report` 不把身份行计为无法解析的行，并在概览之后打印 summary 中的汇总表。

真机 trace 还有一项前置条件：必须从**新建立的游戏 TCP 连接**开始。
若采集服务发现游戏在计划监听的网卡上已存在活动的游戏连接（不计 §5.5 所列网页连接与游戏进程内服务端接受的连接），
将拒绝启动 `--capture-trace`，而不是写出一份几乎全为 `decode_errors` 的中途接入文件。对 Oodle 流而言，
这类文件不属于低质量证据，而属于不可信证据。被拒绝通常说明游戏已经登录：拒绝说明请测试者先登出到标题画面（不用关闭游戏）
再重新运行；停在标题画面仍被拒绝（例如本机代理软件接管了游戏的网页连接，§5.5）时，可在标题画面加 `--allow-midstream` 重新运行。
游戏未运行时的拒绝说明请测试者启动游戏并停在标题画面，不要登录。命令行取证不使用 §5.5 的 20 秒规则。
所选适配器没有可绑定的 IPv4 地址时同样拒绝启动，不会退回到全进程连接计数，
也不会交由 Machina 自行选择网卡。命令行取证不读取设置中的区服：客户端安装路径不含区服标记时拒绝启动，
提示用 `--region CN|TC|GLOBAL` 指明区服；该参数不会改标一个路径已表明为其他区服的客户端
（[live-validation-guide.md](live-validation-guide.md) §3.5.2）。
抓包过滤器只按本机地址过滤、不按远端地址过滤，以免在过滤条件更新之前遗漏有状态解码所需的连接初始
数据。其他程序的报文不会被解码：只有系统 TCP 表确认属于游戏的连接才进入解码器，其余报文丢弃，且不会落盘。

**不包含**（由 `tests/Collector.UnitTests/Capture/CaptureTraceTests.cs` 对产出的字节直接反向断言）：

- 任何负载字节，无论以十六进制、Base64 还是其他形式书写；
- 除 `h12` 之外**任何长于 12 位的十六进制串**。断言方式是先抹除 `h12` 字段，
  再断言全文不含 13 位以上的十六进制串；
- 任何 IPv4 / IPv6 字面量。连接只以 `conn` 标识，即已哈希连接键的前 8 位，不写入完整的连接键；
- 角色名、聊天内容、队友或任何其他玩家的信息；
- 段头中的编号与角色标识的原值：只有显式开启身份探针时，才写入它们经本机密钥计算的 12 位摘要；
- 网卡 GUID，只写入其 12 位指纹。

标记同样不是自由文本。界面验证只接受十个固定词：一场任务的五个事件 `queued`、`pop`、`entered`、`victory`、`left`，
以及角色识别采证的五个步骤 `character_a`、`character_b`、`character_a_again`、`after_teleport`、`after_duty`
（步骤词说的是做完了哪一步，不是角色）；命令行取证另接受九个阶段词 `trash1`、`boss1`、`boss1_clear` 及编号 2、3 的对应词，
只用于标记阶段开始或 BOSS 被击败的时刻。大小写不敏感，落盘时统一为小写，其他输入一律忽略。因此地址、路径、
报文片段与角色名无法经标记入口进入 trace。

有界性是**强制约束**而非约定。消息行默认上限 20 万行（`--max-lines`，最多可设为 25 万，即 `--trace-report` 能读取的行数；
开启 `--duty-phase-probe` 时默认与上限均为 10 万行，更大的 `--max-lines` 被拒绝），标记行上限 1 万行；达到上限后只计数、不再写入，并在 summary 中标记 `truncated`。
时长由 `--duration-seconds`、游戏进程退出或 Ctrl+C 三者之一封顶。
输出路径已存在时命令拒绝覆盖，以免破坏既有证据。
结束时写出配套的 `<out>.sha256` 校验文件，未附哈希的证据不予采信
（[protocol-profile-format.md](protocol-profile-format.md) §5）。

该模式**不打开数据库、不建立命名管道、不加载协议档案、不解析任何字段**，
因此既不可能写出记录，也不可能受未验证的 opcode 影响判定。唯一的例外是显式开启的 `--duty-phase-probe`：
它只对国服客户端 `2026.11.03.0000.0000` 读取固定的几种交战报文，把 NPC 段头编号映射为本次取证、连接内的顺序别名，
另写至多 1.5 万行线索、至多 8192 个别名，不写玩家编号、NPC 编号原值、名字、位置、技能编号、伤害数值或负载字节
（[privacy-boundary.md](privacy-boundary.md) §5，[live-validation-guide.md](live-validation-guide.md) §3.5）。
离线分析使用 `--trace-report`，其用法与候选表的解读方式见
[live-validation-guide.md](live-validation-guide.md) §3.5。

### 9.3 游戏程序临时副本的核对（`--capture-doctor`）

为解压流量，本软件会将游戏可执行文件复制到临时目录，并在自身进程内加载该副本
（[privacy-boundary.md](privacy-boundary.md) §4）。`--capture-doctor` 如实报告这些副本的
当前数量：

```
游戏程序临时副本（本软件登记过的文件）
  尚未删除:            0
  占用字节:            0
  登记但已不存在:      0
```

`--json` 输出同样的三项，位于 `oodle_temp_copies` 对象中：
`registered_present` / `registered_bytes` / `registered_missing`。

该自检读取的是**清单文件** `<数据库目录>\oodle-temp.json`，而不是枚举 `%TEMP%`。
清单中只有本软件自行创建过的路径，其所有权是确定的；而枚举临时目录的自检会读取与本软件
无关的文件。`尚未删除` 大于 0 时，输出附带说明"这些副本会在下次启动采集服务时自动删除"。
回收发生在 `CollectorHost.Open`，只删除清单中仍然存在、且确实位于 Machina 专属临时子目录
下的条目。正常监听、界面上的「开始验证」与 `--capture-trace` 产生的副本都登记在这份清单中；
该目录里未经登记的文件一律不删除，也不按文件名清理（[privacy-boundary.md](privacy-boundary.md) §4.2）。

### 9.4 校准受阻时 `calibration.evidence` 的解读

处于校准中的报告最常见的疑问是：用户已完成一次副本，为何四行进度均显示未观察到。
下列字段用于区分各种"未观察到"的成因，应按表中顺序解读。

| 字段 | 受阻时说明什么 |
|---|---|
| `pairs` | 格式为 `0x申请->0x回执=次数`。存在一条即表示申请与回执均已识别。仅有一条时草稿尚不能锁定弹窗，系统会要求再排一次不同的随机任务。同一条回执下出现两个不同的申请 opcode 未必构成歧义：该版本一次申请返回两条回执，用户按下按钮时客户端还会发出其他 24 字节报文，其中一条若恰好以相同的小数字开头，即会与多出的那条回执配对。以次数占多数者为准，次数接近时才判定为歧义 |
| `pops` | 格式为 `0x回执=总数/回执窗口内的条数`。两者相等表示该 opcode 上只出现过紧随申请的回执，**匹配成功的那一条从未到达**，或未被捕获 |
| `finder_lengths` | 已完成配对的 opcode 此后又出现过多少条、长度各为多少。它是区分"报文长度发生变化"与"报文不再出现"的唯一依据 |
| `finder_states` | 同一 opcode 上状态字段出现过的取值。国服旧版中回执为 0 与 7，匹配成功为 3 |
| `pop_refusals` | 形状匹配但被模板的哪一个字段拒绝。某个 opcode 上大量 `roulette_id` 被拒，通常表示它只是长度恰好相同的普通报文 |
| `roulette_echoes` | 格式为 `0x报文:长度=命中/该报文总数`。**不限长度**，统计在模板的随机任务编号位置带有用户实际申请过的编号、且已越过回执窗口的报文。当上述各项均表明弹窗报文不再出现时，线索在此。该项仅为线索，不参与任何判定 |
| `match_echoes` | 格式为 `0x报文:长度=进本前出现过几次/总共进本几次+独立出现几次@距加载开始多少秒`。上一行按数值筛选，本行按时间筛选。判据有三项：**每次进本前都出现**；**时间距离**为距加载开始数十秒，宣布匹配的报文需等待用户决定与读条，伴随报文则紧贴 0 秒；**独立性**即 `+N`，表示报文出现过但其后没有进本。匹配报文在接受与拒绝两种情形下都会发出，伴随报文在没有加载时则不存在。拒绝一次匹配便可区分两者 |
| `markers` | 格式为 `0x报文:长度@第几个字节=命中/该形状被扫过几条x跟过几个不同的随机任务`。上述两行只检查模板声明的那一个字节位置，本行**不预设位置**，将每条服务器报文的每个字节与用户当前正在排的随机任务比对一次。判据只有一条：该位置每次都带有**当时所排的编号**，且跟随过**至少两个不同的随机任务**（`x2` 及以上）。普通报文无法跟随一个持续变化的数值。`x1` 不能说明任何问题，列出它只是为了让受阻的报告能指出差距所在 |
| `marker_overflow` | 上述表格溢出过多少次。溢出只削弱该项扫描的效果，不影响任何判定 |
| `carried` | 本轮观察从上一次运行继承的报文条数。该值为 0 而磁盘上本应存在证据时，说明证据未被读入，属于软件缺陷，而非用户未进行游戏 |
| `carried_source` | 本轮从什么证据开始，说明 `carried` 的来由：`OK` 为完整读入；`OLD_QUEUE_RULE` 为读入了 1.5.0 及更早版本保存的证据，但其中按旧的排本识别规则积累的部分已丢弃（§9.4.1）；`NO_FILE` 为没有证据文件；`OLD_LAYOUT` / `OTHER_BUILD` / `OTHER_TEMPLATE` 为文件属于其他格式、其他客户端版本或其他模板，未读入；`UNREADABLE` 为文件无法读取或已损坏 |
| `watched_seconds` / `quiet_seconds` | 观测器实际监听的时长，以及距其最后一次收到报文的时长。**应优先查看这两项**。`watched_seconds` 远小于用户实际在线时长，或 `quiet_seconds` 达到数十乃至上百秒时，说明缺少的是报文而非游戏行为，继续游戏无法补足 |
| `clusters_at` / `pairs_at` | 最近 16 次换区与最近 16 次排本配对发生在导出时刻之前多少秒，按时间先后排列、最新的在最后。该值为相对时间，不含任何绝对时间。若用户完成了两次副本而只有一个 `clusters_at`，便可直接判断缺失的是哪一段 |
| `duty_zones` | 有多少次换区识别出了副本表中的区域。该值为 0 而 `clusters` 不为 0 时，说明本版本同时调整了区域报文，继续游戏无助于校准 |
| `zone_candidates` / `territory_candidates` | 模板所声明的两个长度上剩余的候选数量 |
| `zone_shapes` | 换区报文所在长度上每个形状的表现，格式为 `0x报文:长度=恰好出现一次的簇数/总簇数+簇外出现次数`。真正的换区标记表现为前一项数值大、后一项数值小。`zone_candidates` 为 0 时，本行是唯一能说明原因的字段 |
| `job_shapes` | 职业报文形状（模板声明的方向与长度）上每个 opcode 的表现，格式为 `0x报文=佐证的换区簇数/总簇数!与之矛盾的簇数 v读到的职业编号`（最多列 4 个取值）。判据要求进本簇与出本簇都佐证、至少半数簇佐证、没有任何簇矛盾，且满足条件的 opcode **恰好一个**。`progress.job_seen` 为 false 时，本行说明原因：没有一行满足条件、两行并列，或唯一的一行被某个簇否决（取值越界，或同一簇内取值不一致）。取值为 ClassJob 编号，与记录中保存的职业编号相同。回执同时是职业报文的模板（国际服，[protocol-profile-format.md](protocol-profile-format.md) §11.3.1）不按换区簇判断职业，本行改为每个回执 opcode 一行：`0x报文=reply 读出职业的回执数/配对数!越界次数 v读到的职业编号` |
| `timed_candidates` | 按**出现时机**判断的候选，每个未出局的形状一行，格式为 `0x报文:长度=排本期间出现次数+进本之前出现次数/总次数!离群次数 e先于几次进本/进本总数 lead最小提前量秒`。国服 2026.09.15 客户端的匹配通知在任何字节位置都不带轮盘编号，`markers` 与 `match_echoes` 都指不出它，只能看它何时出现：真正的匹配通知只在排本期间出现（离群为 0），先于每一次自己排本后的进本，提前量是玩家确认与读条的那几秒到十几秒；伴随加载的报文提前量接近 0。判据要求至少 2 次进本、至少 2 个不同轮盘，并列时取最小提前量最大者（见 [protocol-profile-format.md](protocol-profile-format.md) §11.5） |
| `timing_overflow` | 上述表格溢出过多少次。与 `marker_overflow` 不同，该值不为 0 时**不会给出任何按时机认定的候选**：判据的说法是「每次进本之前它都出现过」，而没能入表的形状既不能佐证也不能否定这句话 |
| `pop_tallies` | 只在回执与匹配通知是两条报文的模板（国际服，[protocol-profile-format.md](protocol-profile-format.md) §11.3.1）下非空，其他模板为空数组：排本有效期间每个弹窗形状 opcode 的 `0x报文=带所排编号的次数/出现次数`，按前者从多到少列出最多 8 行。真正的匹配通知通常两者相等；带其他取值达到 2 次、且不少于带所排编号次数的 opcode 不会被认作匹配通知，匹配时限内随后有已知副本加载的单次其他取值不计入（规则见 [protocol-profile-format.md](protocol-profile-format.md) §11.3.1）。回执 opcode 也在其中，通常为 `0/n` |
| `zone_outside` | 换区报文所在长度上，**既出现在换区簇内、又在簇外出现过**的形状数量。`zone_candidates` 为 0 时应先查看本项。该值不为 0 表示形状仍然存在，只是本次抓包遗漏了报文：某次换区未被识别为簇，簇内的标记即被记为在簇外出现；簇外出现超过 2 次、且簇外次数乘以 3 超过它恰好出现一次的簇数（含已舍弃的簇）时，该形状失去候选资格（[protocol-profile-format.md](protocol-profile-format.md) §11.3）。此时应重新登录游戏并点击「清空校准进度」，无需等待新版本软件。两项同时为 0 才表示长度确实发生了变化 |
| `outside_keys` / `overflow` | 前者为在换区簇之外出现过的形状数；后者非零表示有界表曾经溢出，证据已不完整，只能点击「清空校准进度」重新观察。换区簇（最多 64 个）与排本配对（最多 256 条）达到上限时舍弃最早的条目，不计入该值；同一抓包会话内跟踪的连接（最多 64 条）达到上限时，结束最久没有报文的那条（与会话结束时的处理相同，正在排本或换区中的连接最后才结束），也不计入该值；每条连接等待判定是否换区的报文（3 秒内最多 4096 条）在报文洪流中装满时，最早的一条提前计为簇外，只计入 `diagnostics_overflow`，不计入该值（2026-12-03：长时间会话与人多的场景曾因此挡住校准）。`overflow_sources` 按表列出该值的来源（`source=次数`）：`opcodes`、`session_opcodes`（单个抓包会话内按方向与 opcode 计数的表，或其中「高频报文」名单装满，频率门槛因此不再可信）、`job_violations`、`outside_shapes`、`cluster_members`、`cluster_territories`、`cluster_territory_readings`、`cluster_jobs`、`cluster_job_violations`、`pending_requests`、`pops`；证据文件同名字段保存这份明细（2026-12-04 起）。`pop_overflow` 按 opcode 列出被丢弃的弹窗样本。挡住校准的只是 `deciding_overflow`：总数减去只供报告的表（`opcodes`、`job_violations`），在回执即弹窗的模板（国服）上还要减去「没有任何排本配对把它当作回执的 opcode」的弹窗样本，因为草稿从不读取这些样本（它们是形状碰巧像弹窗的普通报文）；一旦某个配对以该 opcode 为回执，这部分重新计入。弹窗另成一条报文的模板（国际服）读取所有 opcode 的样本，全部计入。共享校准的核对仍按总数判断，照旧严格。此前写下的证据文件只有总数，读入时按文件里的表判断来源：每张表都未达上限、没有换区簇溢出或被舍弃、也没有装满的弹窗样本桶时，只可能来自连接表或报文缓冲，改记为 `diagnostics_overflow`。弹窗样本桶只在写出该文件的旧版本可能因它溢出时才算装满：回执即弹窗的模板（国服）上，满桶须全部是回执窗口之外的样本，且该桶装满之前没有同一 opcode、同一选择器取值的回执窗口内样本；弹窗另成一条报文的模板（国际服）上没有这样的桶，整张弹窗样本表装满也不使来源不明。只有一个 opcode 有这样的桶时，按最坏情况记为该 opcode 的弹窗样本，再按上面的规则判断；其余情况照旧挡住，记在 `unknown` 下；舍弃的换区簇仍留下按形状累计的计数（证据文件中的 `retired_once`）：长度等于换区标记或区域报文的服务器报文，各有多少个舍弃的簇恰好含它一次，簇外次数的比较把这些簇一并计入 |

`progress` 中的 `duty_entry_seen` 与 `duty_exit_seen` 判断的是本次换区能否佐证匹配弹窗，
而非用户是否进入过副本。后者由 `duty_zone_seen` 表示，卡片上的「进本」一行即按该字段显示。

### 9.4.1 校准证据的持久化

校准累积的证据写入 `%LOCALAPPDATA%\MentorRecorder\calibration\<区服>.<客户端版本>.json`。
关闭软件、升级版本或重启计算机都不会导致证据丢失，下次启动后继续累积。

- 文件按**区服与客户端版本**命名，并附带当时所用**模板档案的哈希**。游戏版本或模板发生变化时，
  旧文件被直接忽略，并在下一次保存时被替换，不会因此挡住新证据的保存。
- 文件还记有积累时所用的排本识别规则。1.5.0 及更早版本保存的文件没有这一标记：其中的换区簇、报文计数、
  职业取值与排本配对照常读入，但依附于排本的部分（弹窗记录、轮盘编号回显、任意位置扫描与按出现时机的统计，
  连同各自的溢出计数）全部丢弃，从下一次排本起重新积累；诊断中 `carried_source` 此时为 `OLD_QUEUE_RULE`。
  原因是旧规则把形状与排本申请相同的每一条客户端报文（包括持续发送的移动报文）都当作排本，这些表据此积累的
  内容不可信；现在只有得到服务器回执的申请才算排本。
- 文件内容与诊断报告中已输出的内容一致：opcode、报文长度、字节偏移、id 类数值（轮盘、区域、
  职业），以及脱敏后的连接标签与时间。**不含任何负载字节**（docs/privacy-boundary.md §5.2）。
- 用户在核对时间线时判为「错」的条目，以及本机流量已否定的匹配报文（被否定的 opcode、报文形状、状态字段取值与对应时间），
  另记在文件的 `rejections` 对象中，只在存在时写入，因此这些判定在重启后继续有效。其中由流量否定的匹配报文 opcode
  另列在 `rejections.disproved` 中（只在非空时写入），重启后点击「清空校准进度」也不会让它们重新成为候选，
  即使点击时还没有开始新的抓包会话、载入的证据尚未被采用。
- 文件顶层的 `frequent` 列出曾在单个抓包会话中出现超过 2000 次的报文形状（[protocol-profile-format.md](protocol-profile-format.md) §11.3）。
  该名单跨会话、跨重启保留，同一版本后续会话中这些形状不再参与配对；1.8.x 写出的文件没有该名单，按「尚无」读入。
- 回执与匹配通知是两条报文的模板（国际服，[protocol-profile-format.md](protocol-profile-format.md) §11.3.1）另有两项，只在存在时写入，
  因此国服的证据文件与此前完全相同：顶层的 `pop_tally`（每个弹窗形状 opcode 在排本有效期间的出现次数与带所排编号的次数），
  以及排本配对中的 `job` / `job_violation`（回执同时是职业报文时，回执读出的职业编号与是否越界）。
  更早版本写出的文件没有这两项，按「尚无」读入。
- 点击「清空校准进度」时一并删除该文件，否则下次启动会重新载入已被放弃的证据。文件删不掉时（例如正被安全软件占用），
  该操作以 `ERR_CALIBRATION_NOT_READY`（`calibration.discard.evidence_busy`，可重试）失败，内存中的观察也不丢弃；
  同一请求中撤下的本机档案保持撤下。若观察证据已清空，但个别副本阶段校准文件无法删除，其余文件会继续清理，桌面收到可重试的 `calibration.discard.stage_files`。共享校准的记录文件 `state.json` 无法改写时，
其余进度照常清空，玩家「改为本机校准」的选择与矛盾记录保持不变，桌面收到可重试的 `calibration.discard.shared_records`（§9.6）。再次清空即可重试。观察、玩家自己判为「错」的条目、草稿与
  `frequent` 名单随之清除。本机流量否定过匹配报文、而此时没有抓包会话在观察时，删除之后立即重新写出一份只含这些 opcode 的文件
  （`rejections.pops` 与 `rejections.disproved` 中列出它们，没有观察、配对、换区簇，`frequent` 为空），使它们在其间没有新会话的
  重启之后仍然有效；有会话在观察时，新的观察已持有它们，按通常方式保存。
- 校准完成并写出本机档案后同样删除该文件。仅「按排本申请推断」生成的临时档案予以保留，
  因为仍需继续查找真正的匹配报文。
- 文件无法读取、版本不匹配或内容损坏时，一律按无证据处理，不会因此导致启动失败；这样的文件同样在下一次保存时
  被直接替换。
- 只有当前能够读入的同一格式、同一版本、同一模板的文件，才会阻止报文数更少的观察覆盖它（避免用一分钟的观察
  换掉一个晚上的积累）；停止抓包时的最终保存也不会被稍早开始的定时保存覆盖。

### 9.5 认不出匹配报文时：按排本申请推断

上述全部扫描都可能落空。某一版本完全可能将匹配成功发送为一条不带随机任务编号的报文，
此时无论进行多少次游戏都无法识别。在这种情况下本软件不放弃判定，而是
**以用户自身发出的排本申请替代匹配报文**，再由随后一小时内进入的、副本表可识别的副本
确认该次确实匹配成功。

该路径属于推断而非观察，因此在每一处都标明其推断性质：

- 档案中 `CONTENT_FINDER_POP` 的方向为 `CLIENT_TO_SERVER`，因为服务器宣布匹配的报文不可能
  由客户端发出。`match_window_seconds` 取 3600 而非模板的 120，它度量的是排队时长而非确认
  倒计时。
- 状态机对该类档案附加一条规则：只有**副本表可识别的区域**才计为进本，普通传送不计，
  否则排队期间的一次城内传送会被误判为进本。
- 卡片首行提示"已经可以正常记录导随了，软件还在后台找更准的判定依据"。校准**不会停止**，
  找到真正的匹配报文后会再次请用户核对并替换该档案。找到可补充的内容时，卡片改为说明这次核对能补上什么
  （真正的匹配报文、职业或匹配弹窗），并说明核对之前记录照常进行。
  找到的结果若会丢掉在用档案已能识别的区域或职业（在用档案声明了 `ZONE_TERRITORY` 或 `PLAYER_JOB`，而新的草稿没有），
  则不请用户核对，校准继续观察（`CalibrationCoordinator.KeepsOptionalInForce`）。

已知且唯一的代价是：用户申请随机任务后取消，并在随后一小时内手动进入了一个副本，
该次会被记入已取消的那个随机任务名下。协议本身不提供区分这两种情况的依据。

### 9.6 共享校准：`calibration.shared` 与 `boundary.outbound` 的解读

共享校准是本软件默认会主动发起的网络请求之一
（[privacy-boundary.md](privacy-boundary.md) §8.2）。另三类是默认关闭的在线语音、默认开启的更新检查，以及共享库联网默认关闭的副本社区，
均见本节后半部分。
报告中与共享校准相关的只有下列两部分，二者均为白名单，不含地址、主机名、IP、校准码正文、
opcode 与负载字节。

**`boundary.outbound`** 自报告版本 2 起取代恒为 0 的 `outbound_connections`。引入共享校准之后，
该恒定的 0 已不再准确。

| 字段 | 含义 |
|---|---|
| `shared_calibration_enabled` | 设置「获取共享校准」是否开启。读不到设置时（例如 `--capture-doctor`）取默认值 `true` |
| `kill_switch` | 进程环境变量 `MR_DISABLE_SHARED_FETCH` 是否关闭了整个获取流程。除空值、`0`、`false` 之外的取值均视为关闭 |
| `last_fetch_utc` | 本进程**实际发出**请求的最近一次时间，从未发出时为 null。开关关闭、已有可用档案（[privacy-boundary.md](privacy-boundary.md) §8.2 所列仍读取索引的两种情形除外），或用户已选择不使用共享校准时都不会发出任何请求，该字段保持 null |
| `last_fetch_status` | 该次请求的总体结果：`OK` / `CANCELLED` / `INDEX_UNAVAILABLE` / `NONE_FOR_BUILD` / `CODES_UNAVAILABLE` |

`boundary.outbound.online_speech` 自 2026-09-16 起提供，属于只增不删的变更，报告版本仍为 2。
它说明第二类出站请求，即由用户自行开启的在线语音
（[privacy-boundary.md](privacy-boundary.md) §8.3）：

| 字段 | 含义 |
|---|---|
| `provider` | `none` / `azure` / `openai_compatible`。取 `none` 时不发出任何请求 |
| `kill_switch` | 进程环境变量 `MR_DISABLE_ONLINE_SPEECH` 是否关闭了整个在线语音功能 |
| `last_request_utc` | 本进程**实际发出**语音请求的最近一次时间。缓存命中、未配置，以及被总开关拦截的情形均不计入 |
| `last_outcome` | 该次请求的结果：`OK` 或一个 `ERR_SPEECH_*` 错误码 |

该对象不含区域、地址、主机名、模型、音色与播报文字，也不含密钥。密钥仅保存在
`speech-key.bin` 中，并以 DPAPI 加密。

`boundary.outbound.update_check` 自 2026-09-17 起提供，同样属于只增不删的变更，报告版本仍为 2。
它说明第三类出站请求，即默认开启、只读取发布页版本号的更新检查
（[privacy-boundary.md](privacy-boundary.md) §8.4）：

| 字段 | 含义 |
|---|---|
| `enabled` | 采集设置 `update_check_enabled` 是否开启。读不到设置时取默认值 `true` |
| `kill_switch` | 进程环境变量 `MR_DISABLE_UPDATE_CHECK` 是否关闭了整个更新检查。除空值、`0`、`false` 之外的取值均视为关闭 |
| `last_checked_utc` | 本进程**实际发出**请求的最近一次时间，从未发出时为 null。检查只在桌面端连接并轮询时顺带发起：每个进程启动后检查一次（上次检查距今不足 1 小时则不检查），之后每 24 小时最多一次，另加 0–2 小时随机抖动（[privacy-boundary.md](privacy-boundary.md) §8.4） |
| `last_outcome` | 该次检查的结果：成功，或一个表示失败原因的短令牌。失败一律静默，界面上不出现任何提示 |
| `latest_version` | 上次检查取到的版本号，未取到时为 null |

该对象不含主机名，也不含地址：检查读取的是固定地址（GitHub 发布页，以及其不可用时的 GitCode 镜像，见 [privacy-boundary.md](privacy-boundary.md) §8.4），没有可变部分可供记录。

`boundary.outbound.duty_community` 由 2026-11-26 审查的修复加入，同样属于只增不删的变更，报告版本仍为 2。
它说明第四类出站请求，即「提醒与宏」的副本社区（[privacy-boundary.md](privacy-boundary.md) §8.7）：

| 字段 | 含义 |
|---|---|
| `enabled` | 设置「允许共享库联网」是否开启（默认关闭）。该开关管共享库下载与应用内点赞；维护者核验同样要求开启 |
| `kill_switch` | 进程环境变量 `MR_DISABLE_DUTY_COMMUNITY` 是否关闭了全部副本社区请求（生效时本进程不发出任何副本社区请求）。除空值、`0`、`false` 之外的取值均视为关闭 |
| `last_request_utc` | 本进程最近**实际发出**的一次副本社区请求（共享库下载与点赞数读取、投稿进度查询，以及配置了 GitHub 应用的构建中的 GitHub 登录、投稿、点赞状态读取与点赞，`--maintainer-tools` 下的维护者核验）的发出时间，从未发出时为 null；几次请求先后完成时，取发出时间最晚的一次。距上次检查不足 30 秒、或上次成功后不足 2 分钟而直接使用本机缓存的情形不计入；取消登录、退出 GitHub、离线时的拒绝与未到轮询间隔的登录轮询没有发出请求，同样不计入 |
| `last_outcome` | 该次请求的结果令牌。共享库下载为 `ready`、`empty`、`not_deployed`、`invalid_index`、`stale_mirror` 或 `temporarily_unavailable`；GitHub 请求为该次 `DutyCommunity` 应答的 `status`（例如 `temporarily_unavailable`、`invalid_issue`、`submit_unconfirmed`、`submit_not_sent`）；请求被取消或意外失败时为 `cancelled` 或 `failed`。`last_request_utc` 为 null 时同为 null |

该对象不含主机名、Issue 编号、条目文字或 GitHub 账号信息。

监听端口仍恒为 0。除共享校准、用户开启的在线语音、更新检查与副本社区之外，不存在任何出站连接。

**`calibration.shared`** 与 `CaptureStatus.calibration.shared` 为同一个对象，由同一个函数产出。

| 字段 | 受阻时说明什么 |
|---|---|
| `phase` | 总体阶段。`UNAVAILABLE` 表示上次获取时所有源均不可达或未取到校准码，本机校准照常进行；`VERIFYING` 表示已有校准码正等待本机流量核实；`AWAITING_CONSENT` 表示按排本推断的校准码已通过，等待用户确认一次；`VERIFIED` 表示共享档案正在使用；`REJECTED` 表示全部校准码均不匹配、已被撤销、在用档案被撤下，或用户选择了不使用共享校准，此时应先查看 `user_rejected` |
| `last_fetch_status` / `last_index_attempts` | 该版本最近一次获取的总体结果，以及每个实际尝试过的源索引请求的结果码，源依次为 `GITHUB_RAW`、`GITCODE`、`CDN_PRIMARY`、`CDN_FALLBACK`，前一个源读到索引即不再尝试后面的源。所有尝试过的源全部为 `DNS_OR_CONNECT` 或 `TIMEOUT` 表示用户网络无法到达，此时应引导用户使用「手动导入校准码」 |
| `candidates[]` | 每份校准码一行，包含 `sha12`（校准码标识的前 12 位，可与公开仓库中的文件名对照）、`source`（`DOWNLOADED` 为下载，`MANUAL` 为手动导入）、`match_source`、`status`、`verdict`。正在使用的共享档案排在第一位 |
| `candidates[].criteria[]` | 每条声明报文对应一项判定，包含 `message`（语义名，非 opcode）、`verdict`（`PASS` / `WAIT` / `CONTRADICTED`）、`reason`（中文原因）、`contradicting_sessions`（已有多少个**健康**抓包会话与之矛盾，达到两个才判定为拒绝），以及 `gate`：`REQUIRED` 为绑定前必须通过，`AUDIT` 为绑定后在记录中继续核对（矛盾时仍会撤下），`OPTIONAL` 为从不阻挡绑定（职业）。长期为 `WAIT` 且原因为未观察到登录时的换区，通常说明本软件在游戏登录之后才开始抓包（§5.5），而非校准码存在问题 |
| `candidates[].staging_overflowed` | 暂存事件超过上限，该校准码在本会话内无法绑定，需在下一个抓包会话重试 |
| `candidates[].provenance` | 1.1.0 起。`PUBLISHED` 表示本机最近一次读到的索引列出了这份码（下载来的，或导入后在索引里找到的）；`IMPORTED` 表示导入后任何索引都不认识。来源只说明码从哪里来，核实门槛另由各判据的 `gate` 给出：只有本机当前没有可用档案、公开仓库没有将它隔离、至少有一名提交者、没有提交人数更多的候选、且 `preferred` 为 true 时，`PUBLISHED` 的码才是登录时换区判据通过即绑定（`CONTENT_FINDER_POP` 等判据为 `AUDIT`）（2026-10-15 起；索引的冲突标记只影响下载与核实顺序，隔离见 [privacy-boundary.md](privacy-boundary.md) §8.2）；其余 `PUBLISHED` 的码与全部 `IMPORTED` 的码须排本与进本判据也通过才绑定（这些判据为 `REQUIRED`）。这样的码长期停在 `VERIFYING`，通常是还没排过本，不是码有问题 |
| `candidates[].disputed` / `preferred` / `shape_prior` | 2026-10-15 起。`disputed` 列出这份码与本机当前其他候选取值不同的报文（`ZONE_INITIALIZATION`、`ZONE_TERRITORY`、`PLAYER_JOB` 跨匹配方式比对，`CONTENT_FINDER_POP` 只在同一匹配方式内比对；空数组表示没有分歧）；`preferred` 为 true 表示在每个有分歧的报文上，它的取值按提交人数都是最多的，或人数相同时只有它 `shape_prior` 为 true；`shape_prior` 是本机先验：与这台机器在上一版本核实过的档案（本机校准写出的，或已证明的共享档案）识别匹配的方式相同且报文形状一致为 true，方式相同但形状不同为 false，没有可比档案为 null；索引里同名的仓库字段只影响下载与核实顺序，不在此报告。`preferred` 为 false 的已发布码按 `IMPORTED` 的门槛核实（各判据 `gate` 为 `REQUIRED`），这是补丁日多份校准码互相不一致时第一把没有播报的原因，不是码有问题 |
| `candidates[].audit_pending` / `audit_pending` | 1.1.0 起。正在使用（或可绑定）的共享档案仍有绑定后的判据待核对。为 true 时校准继续执行后台核对，记录照常生成；两个健康会话均发现矛盾时，会撤下档案并把它自绑定起生成的记录标记待复核 |
| `profile_id` / `bound_at_utc` | 正在使用的共享档案，以及它在抓包会话内开始记录的时刻 |
| `last_refusal` | 上一次绑定或撤下失败的原因令牌：`NOT_SELECTED`（写出后目录未选中它）、`STAGING_NOT_FOR_THIS_SESSION`、`WRITE_FAILED`、`BUILD_*`、`STALE`（写出期间状态发生变化，例如候选被丢弃、共享开关被关闭或服务停止；这次写出的档案随即删除，不会在下次启动时被采用）、`RECHECK_REQUIRED`（写出期间这份码被隔离或核实门槛发生变化，按新门槛重新核实未通过，写出的档案已丢弃）、`CONTRADICTED`、`REVOKED`、`QUARANTINED`（公开仓库隔离了在用的码，而它尚未完整记录过一次并通过全部判据：档案暂停使用，这份码回到核实中，已有记录不标记待复核）、`REJECTED`、`USER_REJECTED`、`USER_REJECTION_NOT_SAVED`（玩家选择了「改为本机校准」，但这一选择没能写入 `state.json`）、`INTERNAL`。撤销或隔离后同一区服、同一版本随即重新开始校准时，该令牌与被拒校准码的记录一并保留，直到点击「清空校准进度」或下一次绑定成功。令牌之外的细节（异常类型、路径）只保留在本机，不写入报告 |
| `rejected_candidates` | 因矛盾或撤销而被拒绝的校准码数量。矛盾记录跨重启保留，点击「清空校准进度」时清空 |
| `user_rejected` | 用户已在「其他方式」中选择「改为本机校准」。在点击「清空校准进度」之前，该区服与版本不再获取、导入或绑定任何共享校准，本机校准不受影响。该标志与矛盾记录分开存储，不计入 `rejected_candidates`。选择没能保存时（`last_refusal` 为 `USER_REJECTION_NOT_SAVED`），它只在采集服务本次运行期间有效，卡片提供「重试保存」；「清空校准进度」无法改写 `state.json` 时，该标志保持不变，操作以可重试的 `calibration.discard.shared_records` 报告失败 |
| `recheck` | 1.4.0 起，缺省为 null。表示已有可用档案时仍读取索引的那次检查：`last_utc` 为读取时刻，`status` 与 `last_fetch_status` 采用同一套取值，`reason` 说明为何允许读取——`SHARED_IN_USE`（在用的是其他玩家分享的校准，仓库可能已撤回它）或 `QUEUE_INFERRED_IN_USE`（在用的档案按排本推断匹配，能识别服务器报文的校准码比它更准）。使用随包档案或能识别服务器报文的本机档案时不读索引，该字段保持 null；非排本共享档案已完整记录过一次且判据全部通过时，校准结束后续核对，同样不再读取 |

## 10. 常见故障排查表

| 现象 | 可能原因 | 处理 |
|---|---|---|
| `ERR_NPCAP_MISSING`，`npcap.status = NOT_INSTALLED` | 未安装 Npcap | 按 §2 安装 |
| `ERR_NPCAP_MISSING`，`npcap.status = NOT_WINPCAP_COMPATIBLE` | 安装时未勾选兼容模式 | 重新安装并勾选 |
| `ERR_NPCAP_MISSING`，`npcap.status = NPCAP_ADMIN_ONLY` | Npcap 限制为管理员专用 | 以管理员身份运行本软件 |
| `ERR_NPCAP_MISSING`，`npcap.status = LOAD_FAILED` | 安装不完整 | 重装 Npcap |
| `ERR_BAD_REQUEST`，`field = adapter_id` | 无法确定游戏流量所在网卡；或所选网卡不在 Npcap 的设备列表中（例如 PPPoE 拨号连接，或 Npcap 未绑定的网卡；自动采集同样如此，不改开其他网卡），此时自动跟随按每秒一次的轮询重试，同一网卡连续 3 次仍不在列表中之后改为每 30 秒重试一次；其间游戏流量所在的推荐网卡换成另一张时，下一次轮询即改用新网卡重试。自动采集只在所选网卡已被列出、却打不开时改用其他网卡（§4） | 在诊断页手动选择一张网卡 |
| 捕获诊断页显示「正在监听另一张网卡」 | 自动采集的所选网卡已被列出但打不开，正在监听另一张网卡（页面依据：采集运行中、`network_path.capture_open_failures > 0`、正在读取的网卡不是推荐网卡、没有测得游戏连接就在正在读取的网卡上，且网卡列表是在当前路径下重新读到的，§4）；其间可能记录不到导随。游戏在该网卡上建立连接时，会话在约 1 秒内重建并重试 | 一般稍等即可；持续如此时在「网卡选择」中指定游戏使用的网卡 |
| `capture.start.adapter_candidates_unavailable` | 所有候选网卡都已列出，却没有一张能打开（多为 Npcap 未绑定这些网卡）。可用网卡不超过 8 张时它们都已试过，捕获诊断页不再提供网卡选择，改为提示 Npcap 未能打开任何网卡；超过 8 张时只试了其中一部分，页面仍提供网卡选择 | 点击「重新检测网卡」；仍然如此时以 WinPcap 兼容模式重新安装 Npcap 并重新启动本软件 |
| 适配器列表为空 | 系统的网卡清单读取失败（列表来自 Windows 的网卡清单，与 Npcap 无关，§0） | 查看本机诊断日志，确认 Windows 网络服务正常后点击「重新检测网卡」；仍为空时重新启动本软件 |
| `packets_observed` 持续为 0 | 适配器选择有误，或游戏流量经由另一张网卡（例如 VPN 虚拟网卡） | 在适配器列表中改选，并确认游戏连接所在的网卡 |
| `profile.status = NONE`，`game.install_path_readable = false`，`region = UNKNOWN` | 无法读取游戏安装路径。0.2.1 及更早版本在客户端由管理员身份的启动器拉起时必然出现 | 升级至 0.2.2 及以上；仍无法读取时，请确认游戏仍在运行、且游戏所在磁盘已分配盘符。提权运行对此没有帮助：路径取自内核进程表，本就不需要额外权限 |
| `packets_observed` 增长但无记录产生 | 协议档案未达到 `VERIFIED`，触发 fail-closed | 查看诊断页的 `profile_status`，此时只能手工补录 |
| `packets_dropped` 持续增长 | CPU 占用过高，或队列容量过小 | 提高 `capture.queue_capacity`，并关闭其他抓包工具 |
| `state = FAILED` 且 `last_error_code` 非空 | 监视器致命错误（见 §7），或适配器被拔出、禁用 | 查看日志中的 `monitor_trace`，随后重新调用 `StartCapture` |
| 开始监听时返回 `ERR_INTERNAL`（`details.monitor = START_FAILED`） | 与 Npcap 无关的启动失败：网卡的数据链路类型不受支持、读取线程未能启动、Oodle 初始化失败等 | 查看本机诊断日志；不需要重装 Npcap。游戏仍在运行时，自动跟随依次等待 30、60、120、240 秒后重试，此后每 5 分钟重试一次；游戏退出后间隔复位，手动开始监听不受此等待限制 |
| 记录全部为 `INTERRUPTED` | 采集服务频繁重启，或抓包被反复中断 | 查看日志中 `startup/database_ready` 的 `recovered_runs` 与 `closed_sessions`；被恢复的记录在数据库的 `run_events` 中带 `PROCESS_RESTART` 事件 |
| 通关后仍停在待确认：国服或国际服导随通关了，记录却以 `UNKNOWN` 收尾并标记待复核 | 副本内没有收到通关结算，或结算到达时这一场没有处于副本中的记录 | 在开始下一次监听之前导出脱敏诊断报告（两个计数只在下一次监听开始时归零），查看 `counters`：`duty_clear_signals = 0` 表示这一类副本没有发来结算，或游戏更新改变了它的形状（[protocol-profile-format.md](protocol-profile-format.md) §12.3）；`duty_clear_signals` 大于 `duty_clear_completions` 表示结算来了，但到达时没有导随记录处于副本中，例如这一场的进本没有被记录，或该次结算来自非导随的副本。日志中这一场附近的 `protocol/duty_clear_signal` 的 `state_before` 与 `run_id` 可确认是哪一种（§8）。两种情况都可按 [live-validation-guide.md](live-validation-guide.md) §4.1 取证后提交 |
| 游戏在运行但 `ffxiv_running = false` | 正在等待选择记录对象（`game_selection_required = true`，候选见 `game_processes`，§3）；或游戏以 `ffxiv_dx11` / `ffxiv` 之外的进程名运行；或游戏运行在另一个 Windows 会话中（另一个账户，或同一用户的另一个会话，§3） | 在总览或捕获诊断页的「记录对象」卡片中选择游戏窗口。`StartCapture.process_id` 只接受已锁定的客户端，不能用来指定其他进程；进程名不同的客户端不受支持；其他 Windows 会话中的客户端不会被记录，须在运行游戏的同一会话中使用本软件 |

## 11. 用户可自行做的边界核对

核对项目参见 [privacy-boundary.md](privacy-boundary.md) §9。以 `--maintainer-tools` 启动时，捕获诊断页的维护者区域展示
其中的关键项 `monitor_type`、`injected_hook_enabled`、`oodle_mode` 与 `reads_game_executable`；设置页"关于"常驻显示是否读取游戏程序文件。
监听端口数（恒为 0）只见于脱敏报告的 `boundary.listening_ports`。出站连接不再标注为恒为 0。本软件默认会发出的请求是获取共享校准与更新检查，
脱敏报告的 `boundary.outbound` 如实给出二者的开关状态（设置项与 `MR_DISABLE_SHARED_FETCH` /
`MR_DISABLE_UPDATE_CHECK`），以及本进程最近一次实际发出请求的时间与结果（§9.6）。用户自行启用在线语音后，另有
`boundary.outbound.online_speech` 记录的语音合成请求（[privacy-boundary.md](privacy-boundary.md) §8.3）；
用户打开「允许共享库联网」后，另有 `boundary.outbound.duty_community` 记录的共享库请求（§9.6）。用户点击查询「投稿进度」时
发往 GitHub 的请求同属副本社区一类，同样记入该对象的 `last_request_utc`（[privacy-boundary.md](privacy-boundary.md) §8.7）。
除这四类之外没有任何出站连接。

## 12. 无游戏环境下的自检

在没有 FFXIV、没有 Npcap 的开发机或 CI 环境中，以下项目仍然可以验证：

- `bootstrap.ps1` 正确报告 Npcap **未安装**；
- `ListCaptureAdapters` 返回 `npcap_installed = false`、安装指引与真实网卡列表
  （IP 已打码且无一被推荐），而不是崩溃；
- `StartCapture` 返回 `ERR_NPCAP_MISSING`；
- `MentorRecorder.Collector.exe --serve --db <临时路径>` 能够建库、迁移、完整性校验、
  崩溃恢复并开启命名管道；
- 注入 `FakeCaptureSource` 后，完整抓包链路在没有驱动、没有游戏的条件下可以跑通，
  依次覆盖启动、解析、状态机、存储与 IPC、丢包统计、故障、停止，直至写出
  `capture_sessions` 行；
- `--replay` 与 `--replay-decoded` 能够分别以离线语义事件与解码报文驱动整个状态机。

上述项目全部由 `tests/Collector.UnitTests/Capture/` 与
`tests/Collector.IntegrationTests/Capture/` 下的测试自动覆盖，
不依赖游戏、Npcap 与网络。

真机验证流程参见 [live-validation-guide.md](live-validation-guide.md)。
本机构建的 `LIVE_CAPTURE_STATUS` 通过 `--capture-doctor --json` 读取，本文档不予复制。
