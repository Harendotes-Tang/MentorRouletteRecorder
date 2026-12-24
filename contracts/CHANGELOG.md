# IPC 契约变更记录 / IPC contract changelog

## 2026-12-24 · 按区服查询与刷新导随池

- 新增 `MentorPool`。请求指定区服 `region`（CN、TC、GLOBAL）和操作 `action`。首次 `browse` 返回待确认的 `ask` 和本地名单。
  `enable` 与 `disable` 只更改导随池的联网授权，三个区服共用该选择。未开启时，`refresh` 不发起下载。
- 应答始终返回该区服的快照，包含授权、刷新状态、来源、游戏表版本、发布代次和按编号升序排列的副本编号与名称。
  刷新期间返回 `refreshing`，桌面端用 `browse` 查询结果。下载失败保留旧表，没有可用表时返回 `source=none`、空版本、代次 0 和空数组。
  本消息不改变副本目录、采集识别或历史统计。旧采集服务会以 `ERR_BAD_REQUEST` 拒绝本消息。

## 2026-12-17 · 以管理员身份运行时的数据目录（审查 2026-12-16）

- IPC 契约不变。文本目录（[collector-texts.md](collector-texts.md)）新增两句拒绝启动的说明，经标准错误的 `MR-TEXT` 行给出
  （§2.2），退出码 3、最后一行 `failed: <说明>`：`startup.elevated_data_dir_elsewhere`——以管理员身份运行时，数据目录
  （`MR_DATA_DIR` 或 LocalAppData）、`--db` 所在的文件夹或 `--log-dir` 不是本账户默认的数据目录（`{path}` 为所指定的位置）；
  `startup.elevated_data_dir_unsafe`——数据目录、其上级或其中的文件（日志文件夹、数据库及其 `-wal` / `-shm` / `-journal`）是链接、
  硬链接，或属于其他账户（`{path}` 为被拒绝的条目）。此前以管理员身份运行时照常使用这些位置
  （[docs/privacy-boundary.md](../docs/privacy-boundary.md) §4.4）。桌面端对拒绝启动的说明不设白名单：旧版桌面端不认识新键时
  显示最后一行的中文，新版桌面端以界面语言显示。普通权限运行时行为不变。

## 2026-12-16 · 入口丢弃计数的说明、提权运行时「暂时读不到游戏程序」、公开索引的模板编号（审查 2026-12-16）

- 契约形状不变，`ipc-v1.schema.json` 只改了两个字段的说明，变化的是取值：`CaptureStatus.ingress.dropped_no_stream`
  另计同一方向 FIN 之后的报文，以及游戏连接上按 TCP 协议栈会被忽略的 RST；`damaged_game_directions` 另计解码器抛出异常而放弃的
  方向（本机日志 `capture/decoder_failed`，不再让整个监听出错）。字段不变，旧桌面端无需改动。
- 文本目录（[collector-texts.md](collector-texts.md)）新增 `capture.oodle.elevated_executable_unreadable`：以管理员身份运行时，
  游戏程序正被其他程序以写入方式打开（例如更新程序），或同时开始的另一次监听正占用受保护副本，此刻读不到。随
  `ERR_INTERNAL` 写入 `CaptureStatus.last_error_text` / `last_error_ref`，错误详情 `oodle` 为 `ELEVATED_EXECUTABLE_UNREADABLE`；
  采证会话的 `message_ref` 同样使用它。此前前一种情形给出 `capture.oodle.elevated_executable_unrecognised`（让玩家更新），
  后一种给出 `capture.oodle.elevated_folder_unsafe`（文件夹不可信）（[docs/privacy-boundary.md](../docs/privacy-boundary.md) §4.3）。
  旧版桌面端不认识新键，按 `ERR_INTERNAL` 显示通用说明；新版桌面端显示这句话本身。
- 公开索引条目可选 `template_sha12`（校准码 `template_sha256` 的前 12 位小写十六进制）；新版客户端带上当前模板时，先略过标明其他模板的
  条目再取前 8 个，下载的校准码仍按完整模板核对，标明的模板与校准码不符时丢弃；没有该字段的条目照旧保留，旧客户端忽略该字段。
  IPC 契约不变（[docs/privacy-boundary.md](../docs/privacy-boundary.md) §8.2）。

## 2026-12-15 · 共享校准状态的本地备份与重置

- `SharedCalibrationStatus.state_recovery_token` 只在当前版本的状态损坏且可备份时出现。桌面端须经用户确认，原样回传令牌、`region`、`game_build` 和 `reset_unreadable: true` 给 `CheckSharedCalibration`。只在备份和原子替换均成功时返回 `RESET`。旧采集端拒绝非空请求，空请求仍是原来的检查操作。
- 令牌不包含文件路径、档案编号或文件摘要。受占用、状态已恢复、确认过期或无法写入时不重置。重置后保留当前版本只用本机校准的选择，详见 [隐私边界](../docs/privacy-boundary.md) §8.2。

## 2026-12-07 · 趋势时区不再拒绝、CSV 日期按显示时区、游戏流量连接数（审查 2026-12-06 修复）

- `StatsRequest.trend_time_zone` 改为字符串或 `null`：省略时仍为原有的 UTC 序列；`null` 表示采集服务当前的显示时区
  （`SetDisplayTimeZone`；跟随电脑时即 Windows 中设置的本机时区，与 `QueryRunCalendarDays` 的日历相同），桌面端无需为
  「跟随系统」发送任何时区标识；给出时区标识（IANA 标识，Windows 标识同样可以解析）时按该时区。采集服务无法解析的标识
  （含空白标识）**不再**以 `ERR_BAD_REQUEST` 拒绝整个 `GetDashboardStats`：趋势改按当前显示时区分桶，其余数字不受影响。
  不是字符串或超过 100 个字符仍以 `ERR_BAD_REQUEST` 拒绝。2026-12-06 一节的开发构建（`130fa10c`）曾拒绝无法解析的标识
  （`ipc.request.time_zone_unknown`），也拒绝 `null`。
- `TrendSeries` 新增可选的 `time_zone_unresolved`（只取 `true`）：仅在请求的时区无法解析、趋势改按显示时区分桶时出现。
  `TrendSeries.buckets[].start_day` 在请求带 `trend_time_zone`（含 `null`）时都会出现，只有不带该字段的 UTC 序列没有。
- 桌面端：跟随系统时发送 `null`，选定显示时区时发送该时区的标识。1.10.1-beta.3 及更早的采集服务不认识该字段，以
  `ERR_BAD_REQUEST`（`ipc.field.unknown`，`field = "trend_time_zone"`）拒绝；桌面端随即不带该字段重发，并在本次连接内不再发送
  （对 `ipc.request.time_zone_unknown` 同样处理）。
- CSV 导出的 `date` 列改为导出时显示时区中的日期（仍依次取 `entered_at`、`matched_at`、`ended_at`），此前为 UTC 日历日；
  各时间列仍是 UTC。导入不读取 `date`，新旧两种文件的查重结果相同（[docs/data-model.md](../docs/data-model.md) §9、
  [docs/manual-correction.md](../docs/manual-correction.md) §10.1）。`SetDisplayTimeZoneRequest` 的说明随之改写：
  该时区也决定 CSV 的 `date` 列，以及 `trend_time_zone` 为 `null` 或无法解析时的趋势分桶。
- `CaptureStatus.network_path` 新增可选的 `game_traffic_connections`（整数或 `null`，0–32768）：`ipv4_connections` 与
  `ipv6_connections` 中可能承载游戏自身流量的连接数，不计连到其他主机 80 / 443 端口的网页连接、游戏进程内服务端接受的连接及
  连到这些服务端的本机连接；标题画面时为 0，经本机或局域网代理的网页流量仍计入。`query_ipv4` 不是 `OK` 时为 `null`，
  旧版采集服务不发送。诊断报告的 `network_path` 同样带它，`report_version` 不变。`ipv4_connections` / `ipv6_connections`
  补上说明：计入游戏进程的全部连接，标题画面的网页连接也在内。
- 取值变化：游戏进程启动不足 20 秒时，`CaptureStatus.preexisting_connections`（实时采集与采集验证轮次均是）记为 0；
  登录前（尚未解出报文、没有游戏流量连接）的网络路径变化不再开始 `path_recovery`（保持 `NONE`），纯新增的网卡就地加入，
  其他变化按 30 秒间隔重建，已为 `FAILED` 的恢复随这次重建清除（[docs/capture-diagnostics.md](../docs/capture-diagnostics.md) §4、§5.5）。
  `ingress.game_connections` 的说明改为累计数：聊天等后台连接同样计入，大于 `preexisting_connections` 本身不表示客户端重新连接过。
  `preexisting_connections` 的说明补上这条规则：此时的 0 是按规则记的，不是读连接表得出的。采集验证轮次（界面采证）的 trace
  文件头新增 `game_launched_just_now`（布尔）：为 `true` 时文件头的 `preexisting_connections` 是按此规则记的 0；
  命令行 `--capture-trace` 不使用该规则，文件头没有此字段。回到标题画面后（此前已解出报文）的网络路径变化同样不再开始
  `path_recovery`。
- `MIDSTREAM` 的 `hint`：`preexisting_connections` 为 0 而 `ingress.game_connections_now` 大于 0 时为
  `capture.hint.midstream_connected_later`，其余情形为 `capture.hint.midstream`；开始监听时已有连接的说明
  `capture.warning.preexisting` 只出现在 `warnings` 中，不再同时作为 `hint`。
- 文本目录（[collector-texts.md](collector-texts.md)），包括 2026-12-06 三节漏记的 `130fa10c` 的改动：
  - 新增：`capture.hint.midstream_connected_later`（`130fa10c`）；`calibration.discard.shared_records`（随可重试的
    `ERR_CALIBRATION_NOT_READY` 返回，见 [error-codes.md](error-codes.md)）。
  - 删除：`capture.hint.midstream_reconnected`、`capture.warning.preexisting_reconnected`（`130fa10c`；2026-12-03 一节改写过这两句）。
  - 改名：`calibration.event.login` → `calibration.event.zone_load`。该标签在 `130fa10c` 中由「登录游戏」改为「检测到区域加载」，
    含义已变（一条连接上的首次区域加载，不证明玩家登录），按 §5 改用新键；`CalibrationEvent.kind` 仍为 `login`。
    旧版桌面端不认识新键，显示采集服务的中文原句。
  - 改写（含义不变，键与参数不变）：`calibration.blocker.no_login`、`calibration.blocker.finish_duty`、`capture.warning.recalibrating`
    （不再说「游戏更新了」）、`capture.warning.preexisting`（以上为 `130fa10c`）；`capture.start.game_not_running`（停在标题画面即可，
    不用先登录）；`capture.hint.no_packets`（写明点「重新检测网卡」）。
- 说明修正（形状不变）：`Run.profile_id` 写明也可由 `CorrectRun.changes.region_assignment` 改动（一条已结束的自动记录）；
  `GetCurrentRun.duty_phase` 写明受支持的两个副本、区服与客户端版本条件；`community-content-v1.schema.json` 的根、`Draft` 与
  `PublicItem` 新增说明：文字字段的 `maxLength` 按 UTF-16 码元计算（采集服务与发布工作流相同），基本多文种平面以外的字符
  （多数 emoji）计为 2，通用 JSON Schema 校验器按码点计数。`DungeonStatsRow` 写明每个区服各有一行「未知副本」
  （没有副本身份或区域不在副本表中的记录），副本表中查不到的 `content_id` 各自单独成行；`TextRef.args` 写明 `clock`
  在中文原句与桌面端都按显示时区呈现为 `HH:mm`。
- 请求样本：`ipc-requests/variants/` 新增 `GetDashboardStats.trend-zone.json`（`trend_time_zone: "Asia/Tokyo"`）、
  `GetDashboardStats.trend-display-zone.json`（`trend_time_zone: null`）与 `CorrectRun.region-assignment.json`。
- 补记（审查 2026-12-06 P-6、Q6-3；2026-12-05 一节漏记）：`CorrectRun.changes.region_assignment` 新增文本键
  `mutation.automatic_region.needs_finished`（采集仍在跟随该记录，或记录不是已结束、未删除、非历史导入的自动记录；
  `ERR_BAD_REQUEST`，`field = "region_assignment"`）、`mutation.automatic_region.duty_separate`（同一请求又改副本；
  `ERR_BAD_REQUEST`，`field = "region_assignment"`）与 `mutation.undo.automatic_region`（撤销这条区服修订；`ERR_UNDO_NOT_ALLOWED`，
  `field = "expected_revision"`）。其余拒绝沿用 `move_region` 的键：`history.region.different_target`、`profile.not_found`、
  `profile.region_mismatch`、`history.region.duplicate`、`history.region.baseline_changed`（`ERR_REVISION_CONFLICT`）、
  `history.region.invalid_overlap`、`baseline.total_too_large`，逐条见 [error-codes.md](error-codes.md)。这类更正置
  `manually_corrected`（原区服为 `UNKNOWN` 时除外），这条修订不算确认，`review_confirmed` 不因它为 `true`。

## 2026-12-06 · 不是游戏自己的连接不再算作游戏连接

- 契约形状不变，`ipc-v1.schema.json` 只改了三个字段的说明，变化的是取值。`CaptureStatus.preexisting_connections` 与
  `ingress.game_connections`、`ingress.game_connections_now` 不再计入游戏进程中不是游戏自己的连接：
  连到其他主机 80 / 443 端口的网页连接（连到本机 127.0.0.0/8、::1 的连接照常计入）、游戏进程内的服务端接受的连接
  （本地端口是游戏进程的监听端口，监听端口取自系统 TCP 表）、游戏进程连到自己服务端的本机连接以及没有建立连接的套接字。`silent_reason` 的标题画面规则（`NONE`）与 `MIDSTREAM` 判定，以及据此开始的
  `path_recovery`，同样不再因这类连接成立。网卡推荐（`recommended`）与 `network_path` 仍看游戏进程的全部连接；
  只有推荐中的标题画面规则改为不计这些连接：游戏只有这类连接（例如网页连接只经 IPv6）时按路由推荐网卡，不再不推荐任何网卡
  （[capture-diagnostics.md](../docs/capture-diagnostics.md) §4、§5.5）。

## 2026-12-06 · 诊断报告记录桌面端界面状态

- `ExportDiagnosticsReport` 新增可选的 `desktop`（`$defs/DiagnosticsDesktopState`）：主窗口的 `graphics_api`、显卡厂商 `gpu_vendor`、
  界面动画是否开启 `animations`，以及统计浮窗的 `floating_window`（`visible`、`form`、`locked`）。四项与三个子项都必须提供，
  取值只能是约定的枚举与布尔值，多出字段、未知取值或缺项以 `ERR_BAD_REQUEST` 拒绝。给出时报告新增同名的 `desktop` 一节，
  省略时报告与此前相同；`report_version` 仍为 2（[capture-diagnostics.md](../docs/capture-diagnostics.md) §9）。
- 桌面端导出诊断报告时总是携带这一项，内容是用户选定保存位置之后那一刻的状态。早于此项的采集服务以 `ERR_BAD_REQUEST`
  拒绝时，桌面端去掉 `desktop` 再请求一次。

## 2026-12-06 · 完成趋势按显示时区分桶

- `GetDashboardStats` 新增可选的 `trend_time_zone`。指定后按该时区的历史日期统计日、周、月，桶同时携带当地日期 `start_day` 和 UTC 起点 `start_utc`。省略时继续使用原有 UTC 序列。（`null` 的含义与无法解析时的处理见 2026-12-07 一节。）

## 2026-12-05 · 已结束自动记录的单条区服更正

- `CorrectRun.changes` 可带 `region_assignment`，同时指定目标 `region` 和 `profile_id`，并提供 `expected_baseline` 与 `baseline_overlap`。
  采集服务验证记录已结束、目标档案与区服一致，并在同一事务写入新归属、修订和已确认的起始次数扣减。原抓包会话继续保留当时识别的区服。
- 「捕获诊断」的「改回自动选择」使用现有 `UpdateCaptureSettings`，以 `adapter_id: null` 清除已保存的偏好。

## 2026-12-03 · 重新检测网络路径；网络路径按读取中的网卡判断

- 新增业务消息 `RescanCapturePaths`（请求负载为空，应答为 `$defs/CaptureStatus`），供「重新检测网卡」使用。
  采集服务尽快重新检查网络路径（与网络变化通知相同）。运行中的自动会话恢复已用尽（`path_recovery.state = FAILED`）且仍有打不开的
  计划网卡时，恢复以新的次数预算重新开始，那张网卡会再次尝试（仍受 30 秒替换间隔限制）；没有打不开的网卡时恢复状态不变。
  抓包空闲、正在等待自动跟随的重试间隔时，下一次轮询即尝试启动；故障退避不受影响。
  不结束任何正在运行的会话，不改变玩家手动选择的网卡。此前该按钮只发送 `ListCaptureAdapters`，不改变任何状态。
- `CaptureStatus.network_path`：`kind`、`selected_interface_connections` 与 `other_interface_connections` 中的「所选网卡」
  改为本次会话正在读取的全部网卡（计划中且读取器已打开），不再只指 `adapter_id` 一张。游戏连接位于任何一张正在读取的网卡上时
  计为 `SELECTED_INTERFACE`；`OTHER_INTERFACE` 只表示游戏连接所在的网卡没有被读取。字段形状不变。
- 已解出游戏报文、仍在读取游戏的自动会话在运行中出现新网卡（例如开启加速器或梯子）时，把新网卡加入当前读取，不再整体替换会话；
  `CaptureStatus.network_path` 的 `candidate_interfaces`、`capture_interfaces` 与 `capture_open_failures` 随之增长。
  新网卡打开时游戏已经经它建立的连接计入 `preexisting_connections`。游戏已离开会话读取的每一张网卡、从未解出游戏报文的会话、
  显式选择的网卡、回环路径以及其他非纯新增的路径变化，仍按原有规则替换（[capture-diagnostics.md](../docs/capture-diagnostics.md) §4）。
- 文本目录：`capture.hint.midstream_reconnected` 与 `capture.warning.preexisting_reconnected` 改写为先回到标题画面重新登录、
  重新登录几次仍不行再导出诊断报告，不再要求保留加速器设置或重启本软件；键名与参数不变。（两键已在 `130fa10c` 中删除，见 2026-12-07 一节。）

## 2026-12-02 · 审查修复：副本阶段、投稿逐条拒收、延后应答分组与读循环等待上限

- 契约形状不变（`ipc-v1.schema.json` 未改动），只有取值、错误情形与文本目录变化。
- `GetCurrentRun.duty_phase`：受支持的副本是国服 `2026.11.03.0000.0000` 及以后版本的水滩村（区域 837，内容 676）
  与幻龙残骸密约之塔（区域 1063，内容 32；2026-11-28 一节只写了水滩村）。对受支持的副本，在无法判定阶段时——
  尚未进入首个可信阶段、新版本仍在学习载体、解码出现空洞、学到的载体与流量冲突——发送 `"unknown"`，不再省略；
  仅在不处于 `ENTERED_DUTY`，或该副本、版本、区服没有阶段跟踪时省略。字段说明本已如此，实现此前在后三种情形下省略。
- `DutyCommunity` 的 `prepare_issue` 与 `submit` 新增状态 `items_refused`：生成投稿块或提交之前，采集服务逐条检查本次投稿的条目，
  共享库会拒收的条目不再使整批以 `invalid_title`、`macro_lines` 等状态失败，而是在 `items` 中逐条列出
  `{id, title, problem, message, message_ref}`，这一次什么都不发出。`problem` 取 `macro_lines`（宏超过 15 行）、
  `invalid_characters`（含新规则拒收的字符）、`not_original_author`（从另一账号发布的条目安装、改过内容却仍沿用原 ID，且请求带有 `author_id`、
  与来源记载的发布者不同；不带 `author_id` 时——浏览器途径，账号未知——该条照常写入投稿块，由发布工作流按 Issue 作者
  只拒收这一项），其余为条目校验失败的原状态码。`message` 为中文句子，`message_ref` 为对应的文本目录引用。
  应答结构本已允许 `items`，旧桌面端把该状态显示为通用的失败说明。
- 延后应答上限由 10 改为 16（`PipeConnection.MaxDeferredResponses`）。`DutyCommunity`、带 `selection_id` 的 `BatchMutateRuns`、
  带 `selection_id` 的 `PreviewRunRegionMigration` 在每个连接上各自合占一个名额，组内上限分别为 8、2、1；超出组内上限的一条
  当即答可重试的 `ERR_DB_BUSY`（`ipc.same_kind_busy`），连接保持。连接因名额用尽被切断时，管道随即关闭，已受理的请求仍执行到底
  （[docs/architecture.md](../docs/architecture.md) §3.3、[error-codes.md](error-codes.md)）。
- 在读循环上应答的只读请求（状态轮询、历史与统计查询、设置的读取、`GetCurrentRun`、`QueryHistorySelection`）等待数据库锁
  最多 1 秒，之后答可重试的 `ERR_DB_BUSY`（`database.busy`，既有文本键），不再让其后的请求与状态轮询一同等待；
  其余请求（开始或停止抓包、确认校准、角色档案、手动修改等）照常等待，不以此拒绝。
- 长时间的数据库工作为抓包线程上的全部写库让步，不只为语义事件：角色登录识别、解析错误、候选观察记录与共享校准标记同样计入；
  请求驱动、在管线锁内的写库（状态机的每一步，含确认校准或共享校准码之后的重放；确认校准本身；开始抓包时载入角色识别密钥；
  停止抓包时结束进行中的记录）同样计入。
  `CommitRunImport` 让步时的文本键由 `history.batch.yielded_to_recording` 改为 `import.commit.yielded_to_recording`（仍为可重试的
  `ERR_DB_BUSY`，没有保存任何内容）。
- `UndoRevision`：只为一条没有进入时间的记录加上待复核标记的系统修订现在可以撤销；会让这样的记录重新计为尝试的系统修订
  仍以 `ERR_UNDO_NOT_ALLOWED` 拒绝，文本键由 `mutation.undo.system_settlement` 改为新的 `mutation.undo.system_entry_repair`。
- 文本目录（[collector-texts.md](collector-texts.md)）新增：`capture.game.region_path_executable_mismatch`（未手动选择区服时，
  安装路径与程序文件表明的区服相反；此前同样发 `capture.game.region_override_mismatch`）、`ipc.same_kind_busy`、
  `mutation.undo.system_entry_repair`、`import.commit.yielded_to_recording`、`community.submission.not_original_author`
  （参数 `title`、`author`）、`community.submission.macro_too_long`、`community.submission.invalid_characters`、
  `community.submission.entry_invalid`（后三者参数 `title`）。改写（键与参数不变）：`calibration.provisional.recording`、
  `.searching`、`.searching_job`、`.searching_more`、`.recording_popup`、`.job_and_pop`、`.job_only`、`.job_only_popup`、`.pop_only`
  不再说「取消排队不会产生记录」，改为说明取消后一小时内又进入副本时可能多记一条。
- 补记（审查 2026-12-02 P-4、Q-1、E-1；此前漏记）：
  - 2026-11-26 的修复（`8e136ca`，随 1.10.0 发布）收紧了信封：根节点由四种信封的 `anyOf` 改为 `RequestEnvelope` 与
    `ResponseEnvelope` 二者取一（`oneOf`），事件与错误信封归入 `ResponseEnvelope`；请求与业务应答的 `message_type` 不得为
    `Event` 或 `Error`（`BusinessMessageType`）；业务应答 `ok: true` 时不得带 `error`，`payload` 按消息类型约束
    （`SuccessPayloadBinding`），`ok: false` 时 `payload` 必须是 `ErrorPayload`。2026-11-26 一节「契约形状不变」的说法因此不完整。
    采集服务与桌面端发出的信封本已符合，行为不变（[docs/architecture.md](../docs/architecture.md) §3.2）。
  - 1.10.1-beta.1 起新增文本键 `capture.start.adapter_candidates_unavailable`（自动模式下所有已列出的候选网卡都打不开）与
    `sharing.rejection.write_failed`；后者随可重试的 `ERR_CALIBRATION_NOT_READY` 返回：共享校准已在本次运行中停用，但选择没能保存，
    诊断报告的 `last_refusal` 为新记号 `USER_REJECTION_NOT_SAVED`。
  - 1.10.1-beta.2 起新增文本键 `capture.stop.source_busy`（采集源尚未释放时的停止拒绝）。

## 2026-11-30 · 共享库原生点赞

- `DutyCommunity` 增加 `like_state`（公开条目 `id`）和 `like_set`（公开条目 `id` 与目标 `liked`）。确认后返回 `like_ready`、本人是否 `liked`、公开总数 `count` 与 64 位 `comment`。授权复用玩家设备登录。

## 2026-11-30 · 共享库核验管理

- `DutyCommunity` 新增 `review_info`、`review_dispatch`、`review_run` 和 `review_refresh`。提交只接受公开 ID、当前正整数修订号及目标 `community` 或 `verified`，成功接单时返回 `review_queued` 和支持 64 位的 `workflow_run_id`。
- `review_run` 按运行编号查询，返回进行中、成功、失败或查询错误。运行成功后由 `review_refresh` 立即重读公开快照。凭据不经过 IPC。

## 2026-11-28 · 统计浮窗的副本阶段

- `GetCurrentRun` 增加可选 `duty_phase`。国服指定版本的水滩村试点使用 `unknown`、`trash1` 至 `trash3`、`boss1` 至 `boss3`。通关、退出或失去本次运行后省略字段。
- `run_phase_changed` 是重新读取当前运行的提示。它沿用 `DiagnosticsMessage` 事件类型，不携带报文、NPC、数据库记录或统计更新。

## 2026-11-27 · 「提醒与宏」共享库的点赞数

- `DutyCommunity` 的共享库应答（`browse`、`refresh`、`online`）在第一页（`offset` 为 0）新增 `likes`（只增不删）：已列出条目的
  ID → `{"count", "issue", "comment"}`，即该条目在 GitHub 上的 👍 数，以及收集它们的 Issue 编号与评论编号（评论编号可能超过
  2^31）。已撤回、不在缓存中或还没有点赞评论的条目不出现。点赞数只在内存中，软件重启后到下一次刷新前为空对象。旧桌面端忽略该字段。
- `community-content-v1.schema.json` 新增 `Likes`：公开仓库的 `community/v1/likes.json`
  （`{"schema_version": 1, "likes": {ID: {"count", "issue", "comment"}}}`），由发布工作流写入，不属于快照，也不进入 `index.json`
  的校验值。采集服务在每次成功刷新后从 `main` 读取它；文件缺失或格式不对时 `likes` 为空，读取失败时沿用上次读到的数字，
  都不影响 `status`。旧采集服务不读取该文件。

## 2026-11-26 · 「提醒与宏」作者撤回已发布的条目

- `DutyCommunity` 新增动作 `prepare_withdrawal`（只增不删）：`withdraw` 为 1 至 20 个不重复的稳定 ID，应答与 `prepare_issue`
  相同（`status = "prepared"` 与 `body`），`body` 是贴进同一个 GitHub Issue 表单的撤回块；ID 缺失、重复、格式不符或超过 20 个时
  `status = "invalid_withdrawal"`。没有对应的原生提交动作。
- `community-content-v1.schema.json` 新增 `Withdrawal`：`{"schema_version": 1, "withdraw": [ID…]}`。发布工作流只在 Issue 作者的
  GitHub 账号发布了其中每个 ID 时把它们标为 `withdrawn`，并加 `community-withdrawn` 标签。
- `issue_status` 新增取值 `withdrawn`（Issue 带 `community-withdrawn` 标签）。旧 Collector 对这样的 Issue 答 `processing`。

## 2026-11-26 · 「已确认」由采集服务判定；结果占比只算进本次数

- `$defs/Run` 新增可选布尔字段 `review_confirmed`（只增不删）：玩家回答过软件留待确认的问题时为 `true`。由修订链推出，
  不是数据表列、不需要迁移。撤销按结构识别：`actor = USER`、`change_kind = CORRECT` 且恰好把紧邻的上一条修订（无论由谁写入）
  全部改回的修订（不计撤销从不改回的 `manually_corrected`，以及被重置为 `null` 的 `profile_id`）；撤销本身永远不算确认。
  其余 `actor = USER`、`change_kind = CORRECT` 的修订，若把 `pending_review` 从 `true` 改为 `false`，或把空白的 `job_id`、
  `content_id`、`duty_name`、`joined_in_progress`（旧值为 `null`、空串、`未知` 或 `UNKNOWN`）或 `UNKNOWN` 的 `result` 补上，
  且没有推翻任何已记录内容（与 `manually_corrected` 同一规则），就是确认修订；以最近一次确认修订为准，它仍然生效时为 `true`。
  撤销这次确认后为 `false`；再撤销这次撤销后恢复为 `true`，因为被找回的确认重新生效，而不是撤销本身算数。撤销系统修订、
  撤销玩家把某个字段清空的修订，都不会使它为 `true`。`pending_review` 为 `true` 时恒为 `false`。改角色（`assign_profile`）、
  迁移区服（`move_region`）、删除、恢复与系统修订都不会使它为 `true`。带这个字段的是采集服务为显示而返回的 Run：
  `QueryRuns` 的条目、改动类应答（`CreateManualRun`、`CorrectRun`、`UndoRevision`、`SoftDeleteRun`、`RestoreRun`）中的 `run`、
  实时事件中的 `run`、`ReflectionEntry.run`、`SetRunReflection` 应答中的 `run`、`GetReflectionSummary.next_pending`，以及
  `GetCurrentRun.run`（进行中的记录恒为 `false`）；`PreviewRunImport` 的候选记录与导出文件不带；旧 Collector 不发送。
  桌面端只在值为 `true` 时显示「已确认」，不再用 `revision > 1` 推断。
- 恢复（`RestoreRun`、`BatchMutateRuns` 的 `restore`）把 `pending_review` 还原为删除前的值（取自最近一次删除修订的改动），
  恢复修订的 `changes` 因此可能含 `pending_review` 从 `false` 到 `true`。此前恢复保持删除时清掉的 `false`。
- 结果分布 `ResultStats.buckets[].share` 的含义写进契约：该结果的进本次数除以 `attempt_count`，`count` 仍是该结果的全部记录数；
  没有进本时间的 `UNKNOWN` 记录计入 `count` 但不计入进本次数，所以 `share` 不等于 `count / attempt_count`，各桶之和不超过 1。
  1.10.0-beta.3 及以前的 Collector 用 `count` 作分子。
- 角色档案与角色识别请求（`CreateCharacterProfile`、`UpdateCharacterProfile`、`DeleteCharacterProfile`、`ResolveCharacterIdentity`）
  的应答过期后也保留执行标记，晚到的重放按 `contracts/error-codes.md` 第 13 条以 `ERR_IDEMPOTENCY_CONFLICT`
  （`RESPONSE_EXPIRED`）拒绝，不再重新执行。契约形状不变。

## 2026-11-26 · 延后应答、勾选集错误、请求编号与「提醒与宏」的取值

- 契约形状不变（`community-content-v1.schema.json` 除外，见最后一条），只有应答时机、错误情形与取值变化。
- 延后应答（`MessageDispatcher.AsynchronousMessageTypes`，[docs/architecture.md](../docs/architecture.md) §3.3）新增
  `BackupDatabase`、`ExportDiagnosticsReport`、`ExportCandidateEvidence`，它们与 `ExportCsv` / `ExportJson` 共用一个串行名额；
  以及带 `selection_id` 的 `BatchMutateRuns` 与 `PreviewRunRegionMigration`（直接列出 `runs` 的形态仍在读循环上应答）。
  原已延后的还有 `DutyCommunity` 与建立选择集的 `QueryHistorySelection`。这些应答按完成先后写回，可能与请求顺序不同，
  并计入每个连接的延后应答上限（见本节「延后应答上限」一条）。带 `selection_id` 的批量变更在受理时即取下暂存的集合，之后的 `release` 不能撤回它。
- 历史勾选集的错误情形写进 [error-codes.md](error-codes.md)：`selection_id` 已过期、已释放或已被替换为 `ERR_NOT_FOUND`
  （`field = "selection_id"`，重新勾选即可）；另一次建立选择集仍在进行为 `ERR_DB_BUSY`；`StageHistorySelection` 的分块与选择集不符为
  `ERR_BAD_REQUEST`（`field = "runs"`）。这些情形自 2026-11-22 的历史勾选快照起即如此，此前只是没有记录。
- `CommitRunImport` 在导入名额被占用时先按 `request_id` 查找：已经完成的提交照常重放原结果，只有仍在执行的同一提交或新的提交才答
  `ERR_DB_BUSY`。
- 实时抓包写入优先于长时间的数据库工作，`ERR_DB_BUSY`（可重试）新增两种情形，见 [error-codes.md](error-codes.md)：
  `BatchMutateRuns`（两种形态，含 `purge`）与带 `selection_id` 的 `PreviewRunRegionMigration` 执行期间，实时写入等待数据库锁已达 200 ms 时让步，
  整个事务回滚、不写回执，文本键 `history.batch.yielded_to_recording`，可以相同 `request_id` 重试；带 `selection_id` 的 `BatchMutateRuns`
  到达时有一场记录正在进行，开始前即拒绝，文本键 `history.batch.run_in_progress`，已执行过的同一请求仍按回执重放。
  两个文本键新增于 [collector-texts.json](collector-texts.json)；不新增字段或消息。
- 请求编号：同一 `request_id` 的请求尚未得到应答时，客户端不得再用它发送另一条请求。桌面端（`IpcClient`）与采集服务自带的
  `PipeClient` 都在发送前拒绝这种重复（`df12f1e` 起）；连接失败后，桌面端把未应答的请求报告为传输失败（结果不确定），
  不再报告为拒绝。
- `DutyCommunity` 的 `list` 按最近编辑排序：正文有变化的保存、复制、安装、应用更新与导入使条目排到最前，只改收藏或排序不改变顺序；
  升级前已有、从未编辑的条目排在最后（schema 19，[docs/data-model.md](../docs/data-model.md)「副本社区内容」，`df12f1e` 起）。
- `DutyCommunity` 的 `install` 与应用更新只带上所选条目及其**直接**关联、仍可用的条目，关联不再继续展开；已撤回的关联条目被略过，
  安装下来的副本也去掉指向未带上条目的关联。`source_unavailable` 因此只表示所选条目本身已不存在或已撤回。
  幂等回执（`community_receipts`）只保留最新的 500 条，更早的请求编号不再重放。
- `DutyCommunity` 的各个动作以成功信封（`ok: true`）加 `payload.status` 字符串报告领域结果（如 `saved`、`invalid_links`、
  `source_unavailable`、`request_conflict`），不使用错误信封，因此不在 [error-codes.md](error-codes.md) 中列出。这一点自该消息加入起即如此
  （见「2026-11-18 · DutyCommunity（IPC v1 增量）」一节），此处补记。
- `community-content-v1.schema.json`：标题、BOSS、阶段、职业、标签、游戏版本与来源不得含零宽字符（U+200B–U+200D、U+2060、U+FEFF）、
  双向控制符（U+202A–U+202E、U+2066–U+2069）与行、段分隔符（U+2028、U+2029）；正文只排除后两类。Collector、桌面编辑器与发布工具按同一规则拒绝。
- 手动区服（文本目录，[collector-texts.md](collector-texts.md)）：安装路径只表明一个区服时以路径为准，手动选择只用于路径不表明或表明多个区服的客户端；
  选择与路径相反，或随包 Oodle 签名档案按程序文件的 SHA-256 与大小认出另一区服时，区服为 `UNKNOWN` 并发
  `capture.game.region_override_mismatch`（措辞随之改写），`capture.game.region_override_applied` 不再发出，该键已从目录中删除。
  `capture.validation.waiting_region_mismatch` 同步改写。导入新增警告 `import.warning.duty_unmatched`：副本名无法唯一对应目录时保留原名称并提示核对。
- 延后应答上限：每个连接的上限由 8 条改为 10 条（`PipeConnection.MaxDeferredResponses`）。
  尚未应答的整文件任务（`ExportCsv`、`ExportJson`、`BackupDatabase`、`ExportDiagnosticsReport`、`ExportCandidateEvidence`）
  与 `CheckUpdateNow` 一样合计只计一条，两组各自另以 10 条为限（[docs/architecture.md](../docs/architecture.md) §3.3）。
- `DutyCommunity` 的 `submit` 新增状态 `submit_not_sent`：在发出 Issue 请求之前（查询 GitHub 账号或刷新登录时）就已失败，
  什么都没有提交，可以重试；Issue 请求已经发出而结果无法确认时仍为 `submit_unconfirmed`。
- 上述字符规则只用于新保存或新发布的改动：读取公共库时，只因这条规则不合格的已发布条目被略去（不显示、不能安装，
  指向它的关联随之去掉），其他校验失败仍使整份快照作废；`save` 只在与已保存内容不同的字段中拒收这些字符；
  `import_file` 中已发布的 `upstream` 副本按此前的规则判断。脱敏诊断报告的 `boundary.outbound.duty_community.last_request_utc` /
  `last_outcome` 改为本进程最近发出的一次副本社区请求（公共库下载、投稿进度查询、GitHub 登录或投稿）。

## 2026-11-22 · 国际服本机校准

- 契约形状不变，只有取值变化。国际服档案 `global.2026.11.03` 带本机校准模板后，国际服客户端出现没有档案的新版本时与国服相同：
  `CaptureStatus.calibration` 依次报告 `WAITING` / `OBSERVING` / `READY` 等状态，`template_profile_id` 为 `global.2026.11.03`；
  `StartCapture` 不再因 `ERR_PROFILE_UNSUPPORTED` 拒绝这样的版本，校准期间只观察、不记录；`ConfirmCalibration` 写出
  `global.<版本>.local` 并在同一会话内启用，`profile_origin` 为 `LOCAL_CALIBRATION`。读不到客户端版本时仍为拒绝。
- 脱敏诊断报告（不属于 IPC 契约，同步记在这里）：`calibration.evidence` 新增 `pop_tallies[]`（`0x报文=带所排编号的次数/出现次数`，
  只在回执与匹配通知是两条报文的模板下非空），只含 opcode 与计数。报告版本不变（只增不删）。

## 2026-11-22 · 国际服 2026.11.03 自动记录与角色识别

- 契约形状不变，只有取值变化。`RegionalAchievement.identification` 对 `GLOBAL` 由 `MANUAL_REGION` 改为 `AUTOMATIC`（设置关闭时仍为 `MANUAL_OFF`），`TC` 不变；待说明的角色（`DashboardStats.identities`、`ResolveCharacterIdentity`）因此也可能属于国际服。
- 国际服客户端 `2026.11.03` 的协议档案状态为 `VERIFIED`（档案 `global.2026.11.03`）。国际服其他版本的 `message_ref.key` 由 `profile.unavailable.region_unsupported` 改为 `profile.unavailable.no_match`，与国服的新版本相同，桌面端不再称其「区服未适配」。
- 该版本的候选档案不再开放玩家「第二轮」：`UpdateCaptureSettings` 的开始请求以 `ERR_BAD_REQUEST`（`payload.candidate_round_profile_id`）拒绝，与任何已能正式记录的版本相同。

## 2026-11-22 · 自动记录拒绝原因

- `$defs/CaptureStatus` 新增可选的 `last_error_text` / `last_error_ref`：`last_error_code` 背后的那句话。`last_error_text` 是采集服务拒绝或故障时写给玩家的简体中文句子，与脱敏诊断报告的 `last_error_detail` 经同一脱敏处理；`last_error_code` 为 `null` 时、以及 `UNAVAILABLE` 而没有具体拒绝时为 `null`。`last_error_ref` 是同一句话的目录引用（`$defs/TextRef`，contracts/collector-texts.md §2.1），句子不出自目录、或脱敏改动了句子时为 `null`，引用因此从不与另一句话同行。旧 Collector 没有这两个字段，桌面端照旧按错误码措辞。背景：2026-11-03 的诊断报告中自动开始被 `capture.start.adapter_undetermined` 拒绝（`ERR_BAD_REQUEST`），桌面端只收到错误码，显示为「暂时无法识别的问题」，采集服务请玩家手动选择网卡的那句话到不了界面；桌面端同期在捕获诊断页提供网卡选择，写入 `CaptureSettings.adapter_id`（契约形状不变）。

## 2026-11-22 · 历史勾选快照与第二轮采证导出

- `QueryHistorySelection {filter, page:1}` 从一个只读快照返回 `selection_id`、`items` 和 `page_info`。
  后续请求携带该 UUID 和页码，每页最多 200 条，仅含 ID、修订、删除状态、来源、区服和采集会话标识。
  `{selection_id, release:true}` 释放快照或暂存的目标集。已失效的快照需要重新选择。
- `StageHistorySelection {selection_id,chunk_index,runs,last}` 暂存精确勾选，每块 1–200 条，
  序号从 0 起。标识为按小写 UUID 升序排列的 UTF-8 `uuid:revision\n` 各行的 SHA256。
  应答给出同一标识、下一块序号和 `sealed`。封存后，批量修改、区服迁移预览、CSV 和 JSON 导出
  均可携带该标识。原有的短数组形式仍可使用。按标识批量修改时，应答给出动作、修改数和重放状态。
- 玩家第二轮在 `UpdateCaptureSettings` 开始时一并提交 `candidate_round_id` 和
  `candidate_round_profile_id`。停止和 `ExportCandidateEvidence` 带原轮次 ID，
  新版设置应答返回轮次及档案标识，尚无轮次时显式返回 `null`，便于桌面端识别旧采集服务。
  玩家导出只读取属于本轮、同一档案的数据。维护者保留全账本导出。
- `CaptureStatus.candidate_round_guesses.candidate_round_id` 是读出这些猜测时绑定的玩家轮次。
  桌面端只使用与当前玩家轮次相同的猜测。未限定玩家轮次的维护采证不发送该字段。

## 2026-11-21 · 「第二轮」显示软件读到的任务、职业与副本

- `CaptureStatus.candidate_round_guesses`（可选，对象或 `null`）：候选验证开启、且候选档案声明了猜测位置
  （档案格式 §3.5.1）时，给出 `{ started_at_utc, first_roulette, job_before, job_after, duty }`；四项各为 `null` 或
  `{ id, name, content_id }`，`id` 是在猜测位置读到的编号，`name` 是参考表中的名称（查不到为 `null`），
  `content_id` 仅在区域对应某个副本时给出。只读取这一轮开启之后的观测；仅供显示，不是记录、统计或字段证据。
  旧采集服务不发送该字段，桌面端视同 `null`。
- `ExportCandidateEvidence` 请求新增可选的 `round_answers`：`{ first_roulette, job_before, job_after, duty }`，
  各为至多 100 个字符的字符串，表示卡片上该项最终的内容；空白视为未填。
- 证据文件（`MentorRecorder.CandidateEvidence`，`schema_version` 仍为 1）在有上述任一内容时新增 `round_report`：
  `guessed` 为导出时的 `candidate_round_guesses`（没有时为 `null`），`answered` 为请求中的 `round_answers`
  （没有时为 `null`）。不带这两者的导出与此前逐字节同构。应答不变。

## 2026-11-20 · 采集服务知道显示时区

- 新增 `SetDisplayTimeZone { time_zone }` → `{ time_zone, utc_offset_minutes }`。`time_zone` 为 IANA 时区标识（如 `Asia/Tokyo`），`null` 或空串表示跟随电脑时区；应答给出此后生效的时区（跟随电脑时为 `null`）及其当前与 UTC 的分钟差，供桌面端核对两端是否一致。电脑不认识的标识以 `ERR_BAD_REQUEST`（`field = "time_zone"`，`message_ref` 为新增的 `ipc.request.time_zone_unknown`）拒绝，生效的时区不变。
- 采集服务此后按这个时区切日：`QueryRunCalendarDays` 的有记录日期、只有日期的导入记录在 `history_date` 排序中的锚点（该日在这个时区的第一个时刻），以及采集服务语句里的时刻（文字目录参数类型 `clock`）。每个 UTC 时刻按该时区自己的规则换算，含夏令时；某日零点因夏令时不存在时，该日从第一个存在的时刻算起。此前这三处使用电脑时区。趋势分桶仍按 UTC，CSV / JSON 导出仍为 UTC，字段与取值均不变。
- 时区只保存在采集服务进程内，不写入数据库：采集服务重启后跟随电脑时区，桌面端在每次连上后及玩家改选时重新发送。旧采集服务不认识这条消息（`ERR_BAD_REQUEST`，`message_ref` 为 `ipc.unknown_message_type`），桌面端忽略这一拒绝，此时日历仍按电脑时区。

## 2026-11-20 · GitCode 切换询问的结果

- `UpdateDownload.mirror_outcome`（可选，字符串或 `null`）：一次下载以 `READY` 或 `FAILED` 结束时，说明这次下载中用户已回答的 GitCode 切换询问结果：`switched`（其余部分改由 GitCode 下载）、`declined`（用户选择继续从 GitHub 下载）、`not_switched_faster_primary`、`not_switched_mirror_unavailable`、`not_switched_primary_ended`（用户选择了 GitCode，但分别因 GitHub 已追上、GitCode 未能及时重新打开或不再一致、GitHub 在切换生效前已结束或下载已停止而没有切换）。没有回答过询问（包括询问未答而 GitHub 已下完）、GitHub 随后失败而下载自行转由 GitCode 进行（无论用户怎样回答过）、取消下载以及重新核对已就绪的安装包时不出现。取值与本机日志 `update_download_finished.mirror_offer` 相同。旧采集服务不发送该字段（审查 2026-11-20 F-2）。

## 2026-11-20 · 语音缓存写不进本机时的错误码

- `SynthesizeSpeech`：语音服务已返回可播放的音频、但本机无法把它写入 `tts-cache\` 时，改答 `ERR_INTERNAL`（`details.reason = CACHE_WRITE`，`message_ref` 为 `speech.failure.other`，`retryable = false`），不再答 `ERR_SPEECH_FORMAT`：那是本机磁盘的问题，不是服务返回的声音无法播放（审查 2026-11-20 F-1）。错误码与目录键都是既有的；客户端照常改用本机语音播报这一句。

## 2026-11-20 · 所选网卡不可用的等待说明

- **文字目录**新增 `capture.validation.waiting_adapter_chosen`：取证会话的 `reason` 仍为 `WAITING_ADAPTER`，但网卡由玩家明确选择且未连接或没有 IPv4 地址时，`message` / `message_ref` 改用这一句，说明等待的是所选网卡并提示改选；未指定网卡时仍是 `capture.validation.waiting_adapter`。字段与取值不变。
- `CaptureStatus.oodle_signature_source = pattern-fallback` 的含义放宽：除同区服 VERIFIED 档案的模式外，也可以是取证会话在本机用内置表与各区服已验证档案的模式查得的一组（`oodle_profile_id` 以 `discovered.` 开头，`oodle_profile_status = CANDIDATE`）。只在允许候选签名的取证会话中出现，正式记录不使用。取值不变。

## 2026-11-19 · 登记过期的拒绝说明

- **文字目录**新增 `identity.registration_moved`：`ResolveCharacterIdentity` 确认登记时，该角色已不是这个档案的登记对象（已在别处回答，或改问了另一个角色），以 `ERR_BAD_REQUEST` 拒绝并给出这句说明，此前误用 `profile.not_found` 的句子。错误码与字段不变。
- `ResolveCharacterIdentityRequest.display_name` 的 schema 上限由 `maxLength 24` 放宽为 200，与 `CreateCharacterProfile` / `UpdateCharacterProfile` 的 `display_name` 一致：线上可以发送更长、未去空白的值，采集服务去掉首尾空白后仍要求 1 至 24 个字，不合格答 `ERR_BAD_REQUEST`。此前漏记（审查 2026-11-20 P-4）。

## 2026-11-19 · 记录迁移区服

- `PreviewRunRegionMigration { runs, region, profile_id }` → `{ source_region, contributing_count, target_baseline, target_completed_count }`：只读预览。只接受手动补录与导入、未删除、同一来源区服的记录，目标档案须属于目标区服。
- `BatchMutateRuns` 新增 `move_region`，带 `region`、`profile_id`、`expected_baseline` 与 `baseline_overlap`：把记录改到目标区服与档案，并从目标档案的基数中扣除 `baseline_overlap`；`expected_baseline` 与预览时不同则以 `ERR_REVISION_CONFLICT` 拒绝。来源档案的基数不变。基数没有变化（`baseline_overlap` 为 0）时不写基数审计。区服修订不可撤销（`ERR_UNDO_NOT_ALLOWED`）。

## 2026-11-19 · 角色登记不扣住记录

- 区服只有一个档案时，首个认出的角色照常绑定到该档案（`state: BOUND`），升级档案的登记只作为起名的提示，以 `registration_profile_id` 给出。`UpdateCharacterProfile` 给该档案改名同样完成登记。字段不变。
- 本次抓包会话没有认出登录报文时，新记录仍取当前档案；但本机最近一次认出的角色不绑定在当前档案上、且该区服不止一个档案时，`Run.profile_id` 为 `null`。

## 2026-11-19 · 全部区服的成就条目

- `DashboardStats.achievements` 在未选区服时始终包含 `CN`、`TC` 与 `GLOBAL`（此前为 `CN` 与 `TC`），另加已有记录或档案的其他区服。没有档案的区服按默认目标与起始次数给出，`profile_id` 为 `null`。字段不变。

## 2026-11-19 · 采证失败的说明

- **文字目录**新增 `capture.validation.failed_npcap`、`capture.validation.failed_game_data_format`、`capture.validation.failed_game_executable` 与 `capture.validation.failed_network_data`。界面采证以 `FAILED` 结束且首个失败的类别可以确定时，`CaptureValidationStatus.message` / `message_ref` 给出对应的说明；开始记录之后才失败的一轮，以及其余失败，仍为 `capture.validation.failed`。消息与字段不变，旧桌面端按中文原句显示。

## 2026-11-18 · 自动记录恢复依据

- `CaptureStatus.ipc_decoded` 是当前采集会话已解码的游戏 IPC 分段数，排除控制分段。旧采集服务可省略该字段。

## 2026-11-18 · 升级角色登记

- schema 16 保存待确认的原档案。`DashboardStats.identities` 与角色变更应答在登记候选上返回 `registration_profile_id`。原先静默绑定的候选可带 `state: BOUND`。
- `ResolveCharacterIdentity` 的 `BIND` 可携带 `display_name`，一次确认原档案名和绑定。为误认的候选新建或选择其他档案、忽略它，或从设置解除旧绑定后，后续应答会反映同区下一个待确认角色。

## 2026-11-18 · 安装包下载的镜像选择

- `UpdateDownload.mirror_offer_id` 可在下载中出现，标记一次尚未决定的 GitCode 切换询问。
- `ResolveUpdateMirrorOffer { offer_id, use_gitcode }` → `{ update: UpdateStatus }`。立即答复，过期或已处理的询问不会影响当前下载。

## 2026-11-18 · DutyCommunity（IPC v1 增量）

- 新增 `DutyCommunity` 的动作类型和响应，覆盖 SQLite 本地条目管理、社区公开缓存、主动投稿与复制校验。
- `list` / `browse` 使用分页，与 `refresh` 相同的公共分页带有发布代号。成功的包级响应包含领域 `status`。授权令牌、设备密钥和刷新令牌不经 IPC。
- 社区内容数据形状见 [community-content-v1.schema.json](community-content-v1.schema.json)，项目运行时还校验叠加的内容字节、宏行数、链接闭包和稳定 ID。

## 2026-11-16 · 角色识别：按登录的角色自动归入档案

附加式变更，新增一个消息类型。schema 升到 15（`character_identities`，`mentor_runs.identity_id`）。`mentor_runs.identity_id` 只在采集服务内部使用，`$defs/Run` 不变。

- **区分角色的依据**（不是契约字段，影响下列字段的取值）：只在国服、且 `character_identification_enabled` 开启时生效。采集服务按形状认出每次登录时服务器下发的登录报文（不依赖 opcode），读出其负载前 8 字节（角色的永久标识）并立即以本机密钥取摘要；每条游戏连接只判定一次有无登录，登录按连接记在内存中，仅限本次抓包会话。登录时，已绑定的角色使其档案成为当前档案，未见过的角色立即记下（区服只有一个档案且尚未记下任何角色时静默绑定，否则记为待登记并发布 `stats_invalidated`）。匹配成功时，这一场归入在匹配报文所在连接上登录的角色绑定的档案，角色未绑定时为未分配；该连接在本会话中没有登录报文、或记录不来自某条连接时也为未分配；本会话一条登录报文也没有认出时归入当前档案（docs/state-machine.md §3.1）。
- **`$defs/CharacterIdentity`**：采集服务在游戏流量中区分出、尚未绑定档案的一个角色，含 `identity_id`（本地编号）、`region`、`state`（`PENDING` 待登记 / `IGNORED` 不统计）、`first_seen_at_utc`、`last_seen_at_utc` 与 `run_count`（为它记下、目前未分配的有效记录数，不含回收站）。不含任何游戏内标识、角色名或摘要（docs/privacy-boundary.md §5）。
- **`ResolveCharacterIdentity`**（请求 `$defs/ResolveCharacterIdentityRequest`：`identity_id`、`action` 取 `BIND` / `IGNORE` / `ASK_AGAIN`、`BIND` 时必填的 `profile_id`；应答 `$defs/CharacterIdentityResult`：`identity_id`、`profile_id`、`assigned_run_count`、操作后的 `profiles` 与 `identities`、`idempotent_replay`）。`BIND` 把角色绑定到同区服的档案，该角色名下未分配的记录（含回收站，因此 `assigned_run_count` 可能大于 `run_count`）归入该档案而不写修订。绑定本身不改变当前档案：采集服务在应答之前重新核对本次抓包会话最近一次登录的角色，它已绑定到某个档案时，该档案成为区服的当前档案，因此对正在游玩的角色的回答立即生效，对其他角色的回答不改变当前档案。`IGNORE` 不再为它统计、不再询问；`ASK_AGAIN` 把不统计的角色恢复为待登记。已绑定的角色答 `ERR_BAD_REQUEST`（`field = "identity_id"`），角色不存在答 `ERR_NOT_FOUND`。按 `request_id` 幂等，实际发生变化时发布 `stats_invalidated`。
- **`CreateCharacterProfileRequest.identity_id`**（可选）：在新建档案的同一事务中把这个尚未绑定的角色绑定到新档案，效果与 `BIND` 相同（包括应答之前对当前档案的核对）。**`UpdateCharacterProfileRequest.forget_identities`**（可选布尔，缺省 false）：把绑定到该档案的角色恢复为待登记，记录的归属不变。删除档案时，绑定到它的角色同样恢复为待登记。
- **`DashboardStats.identities`**：全部区服中尚未绑定的角色，不受筛选影响，按区服（CN、TC、其他区服）排列，同一区服内待登记在前，其次按记下的先后。**`CharacterProfile.identity_count`**：绑定到该档案的角色数。**`RegionalAchievement.identification`**（`AUTOMATIC` / `MANUAL_REGION` / `MANUAL_OFF`）：该区服新记录的归属方式；目前只有国服为 `AUTOMATIC`。
- **`CaptureSettings.character_identification_enabled`** 与 **`UpdateCaptureSettings.character_identification_enabled`**（布尔，缺省开启）：是否区分登录的角色。关闭后各区服的新记录归入当前档案，已绑定的角色保留。
- **`BatchMutateRunsRequest` 的 `assign_profile`**：消息与应答不变；被改动归属的记录同时失去内部的角色标记，之后对该角色的登记不再移动它（docs/data-model.md §1.7）。
- **文字目录**新增 `identity.not_found`、`identity.already_bound`、`identity.profile_required`、`identity.not_ignored` 与 `identity.request_reused`。
- 兼容性：旧采集服务不认识新消息与新字段，答 `ERR_BAD_REQUEST`，应答中也没有 `identities`、`identity_count` 与 `identification`；桌面端把缺少的 `identification` 当作手动切换。两端随同一安装包发布。数据库升到 schema 15 后不能再由旧版程序打开（`ERR_DB_INTEGRITY`），回到旧版须以升级前的快照替换数据库。

## 2026-11-16 · 角色档案：按角色分别保存目标、基数与进度

附加式变更，新增三个消息类型。schema 升到 14（`character_profiles`，`mentor_runs.profile_id`）。

- **`$defs/CharacterProfile`**：一个区服内的一个角色档案，含 `profile_id`（本地编号）、`region`、`display_name`（用户填写，软件自建的档案为空）、`is_current`、`goal_count`、`baseline_completed_count`，以及该档案的 `achievement_progress`、`remaining`、`completed_count`、`run_count`。
- **`CreateCharacterProfile` / `UpdateCharacterProfile` / `DeleteCharacterProfile`**：新建、改名或设为当前、删除。应答 `$defs/CharacterProfileResult` 带回操作后的全部档案。名称去掉首尾空白后须为 1 至 24 个字、单行、区服内不重复；每个区服至多 16 个档案；删除区服最后一个档案、当前档案或名下还有记录（含回收站）的档案答 `ERR_BAD_REQUEST`（`field = "profile_id"`），档案不存在答 `ERR_NOT_FOUND`。三者都按 `request_id` 幂等，实际发生变化时发布 `stats_invalidated`。
- **`Run.profile_id`**（整数或 `null`，每条记录都带）：记录所属档案；`null` 为未分配。自动记录在匹配成功时取所属区服的当前档案，此后不随当前档案改变。
- **`RunFilter.profile_id` 与 `profile_unassigned`**：只保留某个档案的记录，或只保留未分配的记录；两者同时出现答 `ERR_BAD_REQUEST`。
- **`DashboardStats.profiles`**：全部区服的全部档案，不受筛选影响。**`RegionalAchievement`** 增加 `profile_id`、`profile_count`、`unassigned_run_count`；每个区服一项的数值取该区服当前档案（区服只有一个档案时与此前相同）。标量成就字段在带 `filter.profile_id` 时投影该档案。
- **`UpdateAchievementBaselineRequest.profile_id`**（可选）：修改指定档案的目标与基数；省略时修改 `region` 的当前档案。应答增加 `profile_id`。
- **`BatchMutateRunsRequest.action`** 增加 `assign_profile`，与它配套的 **`profile_id`**（整数或 `null`）把选中的记录改到同区服的某个档案或改为未分配；每条被改动的记录追加一条只含 `profile_id` 差异的修订，不置 `manually_corrected`。已在目标档案名下的记录不改动，也不出现在 `run_ids` 中；一条都不需要改时答 `ERR_NO_CHANGES`。
- **`CreateManualRunRequest.profile_id`** 与 **`CommitRunImportRequest.profile_id`**（可选）：把补录或导入的记录记到指定档案名下（须与记录同区服；导入时只对该区服的记录生效），省略时记到所属区服的当前档案。带 `deduct_from_baseline` 的导入从记录所属档案的基数中扣除，`RegionalBaselineAdjustment` 增加 `profile_id`。
- **文字目录**新增 `profile.not_found`、`profile.name_required`、`profile.name_taken`、`profile.limit_reached`、`profile.delete_last`、`profile.delete_current`、`profile.delete_has_runs`、`profile.region_mismatch`、`profile.assign_unchanged`、`profile.request_reused` 与 `ipc.filter.profile_conflict`。
- 兼容性：旧采集服务不认识新消息与新字段，答 `ERR_BAD_REQUEST`；旧桌面端不发送新字段，按区服读取的目标、基数与进度即该区服当前档案的数值。两端随同一安装包发布。数据库升到 schema 14 后不能再由旧版程序打开（`ERR_DB_INTEGRITY`），回到旧版须以升级前的快照替换数据库。

## 2026-11-14 · 角色识别采证：`StartCaptureValidation.identity_probe` 与 `CaptureValidationStatus.identity_result`

附加式变更，不新增消息类型。

- **`StartCaptureValidationRequest.identity_probe`**（可选布尔，缺省为 false）：这一轮是「角色识别采证」。采证文件另含经本机密钥计算的角色标识摘要（docs/capture-diagnostics.md §9.2），并按下面的步骤标记给出结论。这样的会话不是模板观察：`GetTemplateObservation` 对它答 `NO_OBSERVATION`。
- **`AddCaptureValidationMarkerRequest.marker`** 的枚举在原有五个事件之后增加五个步骤：`character_a`、`character_b`、`character_a_again`、`after_teleport`、`after_duty`。它们说的是玩家刚做完的那一步，不是角色。这些词只在 `identity_probe` 的会话中接受；其他会话答 `ERR_BAD_REQUEST`（否则该轮采证无法再生成模板观察摘要）。同一步骤可以重复确认，以最后一次为准。
- **`CaptureValidationStatus.identity_probe`**（可选布尔）与 **`identity_result`**（可选，`INCOMPLETE` / `DISTINGUISHED` / `SAME_IDENTITY` / `UNSTABLE` 或 `null`）：本会话是否为角色识别采证，以及到目前为止的结论。`identity_probe` 为 false 时 `identity_result` 为 `null`。`INCOMPLETE` 表示前三步尚未全部确认，或某一步确认时报文太少；`DISTINGUISHED` 表示第一个角色两次读到的标识相同、第二个角色不同；`SAME_IDENTITY` 表示两个角色读到的标识相同；`UNSTABLE` 表示第一个角色前后（含传送、进出副本之后）读到的标识不一致。结论不含任何标识或其摘要。**`identity_steps`**（可选，数组或 `null`）按步骤顺序列出已确认的步骤及其 `named`：`false` 表示确认时报文太少或混杂、没有读到是谁，应当重新确认该步骤；同样不含标识。
- **文字目录**新增 `capture.validation.failed_identity_key_unreadable` 与 `capture.validation.failed_identity_key_invalid`：角色识别采证读不到或用不了本机密钥时，会话以 `FAILED` 结束（`error_code` 仍为 `ERR_INTERNAL`，没有取证文件），`message` / `message_ref` 用这两句说明原因，而不是通用的「验证失败」。
- 兼容性：旧采集服务不认识 `identity_probe` 与新的标记词，答 `ERR_BAD_REQUEST`，状态中也没有这两个字段；桌面端把缺少的字段当作普通采证。两端随同一安装包发布。

## 2026-11-05 · 历史导出按当前排序输出：`ExportRequest.sort`

附加式变更，不新增消息类型。（此前误记为 2026-11-03，审查 2026-11-20 G-3 更正日期。）

- **`ExportRequest.sort`**（可选，`$defs/RunSort`，即 `QueryRuns.sort` 的同一结构）：`ExportCsv` 与 `ExportJson` 按它排列写出的行，取值与拒绝情形与 `QueryRuns` 相同（未声明的 `field` 或 `asc` / `desc` 之外的 `direction` 答 `ERR_BAD_REQUEST`，`field` 分别为 `sort.field` 与 `sort.direction`）。省略时与此前一样按 `entered_at_utc` 降序写出，最新在前。筛选（`filter`）与文件内容不变。
- 桌面端把历史记录列表当前的排序（点击表头选定的列与升降序，默认「日期」列由新到旧）作为 `sort` 发送，因此在列表上切到「最早在前」后导出的文件第一行就是最早的记录；勾选记录只导出所选时同样按该排序。
- 兼容性：旧采集服务不认识 `sort`，答 `ERR_BAD_REQUEST`；两端随同一安装包发布。旧桌面端不发送该字段，导出顺序不变。
- 同期行为变化（契约形状不变；审查 2026-11-20 G-3 补记）：记录被永久删除（`BatchMutateRuns` 的 `purge`，或回收站按保留天数自动清理）并提交之后，`SubscribeLiveEvents` 的重放缓冲与各订阅者尚未读取的队列中关于这些记录的事件一并移除，此后迟到的同类事件也不再发布；已经送达的事件无法收回。其余事件的 `sequence` 保持原值，因此订阅者可能看到序号跳空，按既有约定把跳空视为需要重新查询。

## 2026-11-04 · 系统连接表读取原因

- `CaptureStatus.network_path`（`$defs/NetworkPath`）新增可选的 `query_ipv4_detail` / `query_ipv6_detail`：封闭词表的字符串，由 schema 的 `pattern` 逐字限定（与 Collector 的准入正则相同），不含地址、标识或异常文本。`query_ipv4` / `query_ipv6` 为 `FAILED` / `TRUNCATED` 时说明放弃的检查（`native_size:<code>`、`native_read:<code>`、`size_too_small`、`returned_length`、`header_short`、`row_count`、`family`、`no_pid`、`exception:<type>`、`provider_exception`、`frozen_row`、`table_too_large`、`table_growing`、`rows_too_many`、`rows_untrusted`（整张表没有一行可读）、`own_rows_unreadable`（游戏自己的行全都读不出））；为 `OK` 时说明解析时跳过的行数（`skipped_rows:<n>[;unknown_state:<value>]`，值为一个字节或 `other`）；无话可说时为 `null`，旧 Collector 没有该字段。诊断报告的同名对象同样带这两个字段。同期 Collector 行为变化（契约形状不变）：连接表中状态不在 1–12 的行、以及游戏自己缺少端口或地址的行改为跳过并计数，不再判整族失败，状态 100（已绑定未连接）视同 LISTEN；但游戏自己的行全都读不出或整张表没有一行可读时仍为 `FAILED`；IPv6 表读不出时按 IPv4 表选择网卡，IPv4 表读不出仍不猜测（2026-11-03 诊断报告：两族均 `FAILED`，自动开始被 `capture.start.adapter_undetermined` 拒绝）。

## 2026-11-03 · 审查修复

- 共享校准、更新、宿主（审查 2026-11-03 X3）：七条共享校准导入与拒绝文案（`sharing.code.newer_version`，`sharing.import.changed` / `not_calibrating` / `other_template` / `rejected` / `user_rejected` / `check_pending`）把按钮名改为界面上的「手动导入校准码」，公开仓库 `sharecode.py` 的回复同步（E-4）。读取安装程序校验值时应答中途断开，下载结果由 `TRANSPORT_FAILED` 改报 `CHECKSUM_UNAVAILABLE`；`update.download.transport_failed` 改写为在剩余路径（安装程序下载中断、后台意外错误）上都成立的说法（F-2）。`startup.log_dir_unwritable` 新增 `{path}` 参数（日志文件夹），不再提命令行选项（G-4）。以管理员身份运行的采集服务给管道加 High 强制完整性标签（不可向上写、不可向上读），未提权的进程连不上它；未提权运行时管道不变（G-1）。共享校准状态：副本进行中读到的隔离与撤回一样等到这一场结束才停用（结束时已通过完整检查的不再停用，E-1）；撤回或停用之后同一区服与版本重新进入校准时，`shared.last_refusal` 与被拒校准码的 `REJECTED` 条目保留（E-3）。
- 存储、导入、参考数据（审查 2026-11-03 X4）：schema 升到 13。迁移 0013 把没有采集会话、且在数据库升到 schema 12 之前创建的 `UNKNOWN` 记录（1.8.0 及更早的手动补录与无区服列的导入）改为 `CN`，与 schema 12 归入国服的基数（含按「已包含」导入时的扣减）重新对应；之后新建的记录不受影响，`CreateManualRun.region` 省略仍为 `UNKNOWN`（H1-1）。升级前副本写不成时，拒绝启动改用新键 `startup.pre_upgrade_copy_failed`（点名数据库文件，`ERR_DB_INTEGRITY`；此前是导出、备份的文案与 `ERR_EXPORT_FAILED`）；迁移随后失败并回滚时删除本次副本（H1-2、H1-3）。0012 的外键与白名单两处拒绝改用点名文件的 `startup.migration_failed`（H1-4）。统计：没有进本时间的记录只要结果不是 `UNKNOWN` / `CANCELLED_BEFORE_ENTRY` 就计入 `attempt_count`，不再限于导入与手动记录，`completion_rate` 不超过 1（D1-2）。参考数据：`UNKNOWN` 区服按 CN → GLOBAL → TC 的固定顺序查副本，按名称推断时领地与分类取自名称所在的那一行（H2-3）；缺少人数的繁中服行借用其他区服一致的人数，`UNKNOWN` 与 `TC` 的标准团队任务重新显示为「团队任务」，`团队任务` 筛选与副本统计同步（H2-2）；繁中服的 944 阿修羅殲滅戰与国服一样按名优先，职业表新增繁中服客户端的职业名（只用于导入识别，H2-6）。导入：表头 `区服` / `區服` 映射到 `region`，取值接受 国服 / 繁中服 / 国际服（含繁体写法）与原有 token，模板新增该列（H2-5）；同一行曾以另一区服导入（导入时在预览中为它选定或默认填入了区服；或 1.8.0 不带区服导入、经 0013 成为国服记录）时，再次导入——包括桌面端填入默认区服后的再次校验——以 `possible_duplicate` 列出、不预选；按时间查找相近记录时，只有区服仍为 `UNKNOWN` 的行（命令行或 JSON 调用方，或桌面端导入中保留「未知区服」的候选）查所有区服；桌面端填入默认区服的行与写明区服的行一样，只在本区服与 `UNKNOWN` 中按时间查找，但指纹仍在其他每个区服下比对；两个具名区服之间不按时间互判（H2-4）。
- 自学习、协议档案、记录修正（审查 2026-11-03 X2）：`ProtocolProfileStatus.message`（`CaptureStatus.profile`）不再带协议档案目录的英文理由，改为按原因各用一句目录文案（`profile.unavailable.build_unknown` / `region_unknown` / `ambiguous` / `no_match` / `region_unsupported` / `not_usable` / `failed`），均不带参数；繁中服与国际服说明「目前还不支持这个区服的自动记录」。原 `capture.profile.unavailable` 不再发送（D2-1）。`ConfirmCalibration` 写出失败不再在 `message` 中带系统的英文说明与文件路径：原 `calibration.write_failed`（`{error}`）删除，改为 `calibration.write_failed.busy` / `disk` / `refused` 三句，错误码仍为 `ERR_EXPORT_FAILED`；`calibration.written_not_selected` 去掉 `{reason}` 参数，英文理由只留在 `details.reason`（C-7）。按排队推断、已能识别匹配弹窗、只缺职业的档案，补全职业的核对提示改用新增的 `calibration.provisional.job_only_popup`（C-5）。`CalibrationStatus.events` 只列出匹配弹窗与进入副本那几天（本地日期）的 `finder_request` 行，外加每条弹窗或进本之前最近的一次排队（即使在前一天）；其他日期的排队不再列出，此前它们都要求逐条核对（C-6）。`CreateManualRun`、`CorrectRun` 与导入在没有进本时间时也拒绝匹配时间晚于结束时间的记录：`ERR_TIME_ORDER`，`field = matched_at_utc`，新增文案 `mutation.matched_after_ended`（D1-3）。`RunFilter` 的总述补上 `reflection_text` 与 `text`、`name_text`、`name_exact` 取或（文档修正，行为不变，D1-4）。
- 抓包生命周期、路径恢复与采证（审查 2026-11-03 X1）：`CaptureValidationStatus.reason` 枚举补上 Collector 一直会发送的 `WAITING_REGION`（安装路径看不出区服，A2-5）。采证在系统连接表答不出数量时（计划路径上没有 IPv4 连接，而游戏持有 IPv6 连接或 TCP 表过大被截断；计划路径上已有 IPv4 连接时照常要求重启游戏，RV1-6）不再以 `WAITING_CONNECTION_CHECK` 等到 2 小时上限，而是开始录制并把证据头的 `preexisting_connections` 记为 `null`，只有查询失败才继续等待（A2-3）；`CaptureStatus.preexisting_connections` 同样先数 IPv4，有 IPv4 连接时即使游戏同时持有 IPv6 连接也报出数量，只在表读不出、IPv4 表被截断、或 IPv4 为零而 IPv6 有连接或被截断时为 `null`（RV1-6、RV7-6）。`region_override`（`UpdateCaptureSettings` 与 `CaptureSettings`）语义收窄：选定的区服绑定到设定时正在运行、或此后首次看到的那个游戏安装（数据库只存可执行文件路径的 SHA-256 指纹，键 `capture.region_override_install`，不进 IPC），只用于安装路径看不出区服（或同时含多个区服标记）的客户端和它所绑定的安装；安装路径明确标出另一区服的其他客户端不再被改标，区服保持 `UNKNOWN`、不自动记录，警告为改写后的 `capture.game.region_override_mismatch`。1.8.0 保存的选择没有绑定，只对看不出区服的路径生效，重新选择一次即绑定（A2-1）。所绑定安装的路径表明另一区服时照选择处理，并给出新增警告 `capture.game.region_override_applied`；采证因选择与路径矛盾而以 `WAITING_REGION` 等待时，说明改用新增的 `capture.validation.waiting_region_mismatch`（RV1-5）。`CaptureStatus.raw_packets_observed` 与 `ingress` 的各项丢弃、`handshakes`、`unconfirmed_tuples` 计数不再含两个本机程序之间（回环）的流量，直到游戏自己持有这样的连接，此后连同此前的一并计入（A3-2）；`ingress.adapter_dropped`（与 `packets_dropped` 中的网卡部分）只计本次会话承载过游戏连接的路径；所选网卡以外、且未承载过游戏连接的路径读取失败或持续丢包只关闭该路径（计入 `network_path.capture_interfaces` / `capture_open_failures`），不再结束抓包；承载过游戏连接的路径与所选网卡一样结束抓包，随后按故障退避重新打开全部路径（A1-2、RV1-1）。路径恢复不再替换正在解出游戏报文的会话：承载游戏的网卡计划不变时（连接表读不出时：运行中的各路径都未变化时，RV1-4）、或有记录处于匹配/副本中或排本申请暂存时都保留；仍须替换时会话按错误停止收尾（匹配中的记录待复核），不再按用户停止（A1-1）。游戏尚未在任何网卡上建立连接时（标题画面），一分钟后的 `silent_reason` 保持 `NONE`，不发提示也不开始路径恢复（A1-5）。解出游戏报文之后不再发出 `capture.warning.preexisting_reconnected`；`capture.warning.preexisting` 在开始时已有的连接仍在使用（当前列出的游戏连接多于本次从握手起解码的连接）时保留（A1-4、RV1-2）。
- 补记（审查 2026-11-03 P-8、G-5、H2-5；此前漏记，行为不变）：1.8.0 起 `CaptureStatus` 带可选的 `network_path`（`$defs/NetworkPath`：不含地址的 TCP 路径计数，以及 `query_ipv4` / `query_ipv6` / `query_adapters` 三项查询状态；计数缺失或为 `null` 表示未测得、失败或不完整，从不表示 0）与 `path_recovery`（`$defs/PathRecovery`：自动寻找网络路径的状态 `NONE` / `RECOVERING` / `FAILED`、已尝试次数与下次重试前的等待），两者同样写入诊断报告。同期删除目录键 `capture.validation.waiting_adapter_ambiguous`，新增 `capture.hint.path_recovering`（路径恢复期间的 `hint`）。`ExportCsv` 与 `ExportJson` 自 1.8.0 起属于延迟应答类消息，计入每个连接 8 条的上限，并在整个采集服务内逐个执行，跨连接也不并行（`contracts/error-codes.md`）。`PreviewRunImport` 的行没有区服（来源没有 `region` 列，或单元格留空）时，采集服务按 `UNKNOWN` 预览；桌面端在第一次读取之后为这些行只填入 `region`：截图来源一律为 `CN`，其他来源为总览所选的区服（`CN`、`TC` 或 `GLOBAL`；总览为全部区服或 `UNKNOWN` 时为 `CN`），来源给出的副本事实保持不变。桌面端只对用户在系统保存对话框中确认的路径在 `ExportCsv`、`ExportJson`、`ExportDiagnosticsReport` 中发送 `overwrite: true`（该字段早已在契约中声明）。

## 2026-11-02 · 按心得正文搜索：`RunFilter.reflection_text`

附加式变更，不新增消息类型。

- **`RunFilter.reflection_text`**（可选字符串或 `null`，最多 200 个字符）：在该记录的导随心得正文（`run_reflections.text`）中按子串匹配（与 `text` 相同的 `LIKE` 规则，`%`、`_`、`\` 按字面匹配），与 `text`、`name_text`、`name_exact` 取或，再与其他筛选取交集。没有心得的记录不匹配该字段；`null` 或空白不加条件。历史列表、分页总数、统计、日历和筛选导出使用同一条件。
- 桌面端「全部心得」页的搜索框把输入同时放进 `text` 与 `reflection_text`，因此副本名、职业名、记录备注与心得正文中包含搜索文字的记录都会列出；历史记录页不发送该字段。
- 兼容性：旧采集服务不认识 `reflection_text`，答 `ERR_BAD_REQUEST`；两端随同一安装包发布。

## 2026-10-24 · 繁中服身份、区服筛选与独立成就

- `RunFilter.name_exact` 上限扩为 4096 项，以容纳多区目录的原名搜索；每项最多 200 字符，既有 4 MiB 消息上限不变。

- `Region` 新增 `TC`，服务区服与 `zh-TW` 界面语言独立；`CaptureSettings.region_override` 接受 `TC`。协议档案与公开采证摘要使用同一 token。新增区服不代表已有经验证协议，繁中服正式自动记录仍受 VERIFIED 模板门禁保护。
- `RunFilter.region` 为可选区服或 `null`，省略或 `null` 查看全部。历史、趋势、统计与导出应用相同条件；`DungeonStatsRow.region` 标识独立分组，不跨区合并相同编号。
- `DashboardStats.achievements` 为独立区域进度数组，每项含 `region / goal_count / baseline_completed_count / achievement_progress / remaining / completed_count`。进度只计算该区服的全生命周期有效通关，不受日期、职业或副本筛选影响。选定区服返回该项；全部视图至少含 CN、TC，其他已有记录或设置的区服也会出现。旧标量成就字段投影所选区服，全部视图投影 CN，供旧桌面端兼容；新桌面端分别展示各区进度。
- `UpdateAchievementBaseline` 请求可选 `region`，省略仍操作 CN；应答返回所属 `region`。schema 12 迁移只将原有设置归入 CN，TC 基数从 0 开始，不复制旧基数。基数审计、幂等重发与导入扣减均按所属区服处理。
- `CreateManualRun.region` 可选，省略继续为 UNKNOWN。`CommitRunImport.baseline_adjustments` 按区服返回本次基数扣减和扣减后的值；原有扣减总数保留，旧 `baseline_completed_count` 标量继续投影 CN。
- 原生 CSV 保持前 17 列位置，在末尾追加 `region / game_build`，旧 14、16、17 列导入继续兼容；JSON 保留已有区服和版本字段。跨区相同时间与副本编号不会互判重复。

## 2026-10-23 · 历史与心得按界面语言的名称搜索：`RunFilter.name_text` 与 `name_exact`

附加式变更，不新增消息类型。

- **`RunFilter.name_text`**（可选字符串或 `null`，最多 200 个字符；1.7.3-beta.1 起提供，此前未记入本文件）：只在 `duty_name` 与 `job_name` 中按原字符做子串匹配，与 `text` 取或，再与其他筛选取交集。`null` 或空白不加条件。
- **`RunFilter.name_exact`**（可选字符串数组，最多 1000 项，每项 1–200 个字符）：`duty_name` 或 `job_name` 与其中一项完全相同（不去空格，区分大小写）的记录匹配，与 `text`、`name_text` 取或。省略或空数组不加条件；含空字符串的项答 `ERR_BAD_REQUEST`。历史列表、分页总数、统计、日历和筛选导出使用同一条件。
- 桌面端在繁體中文、English、日本語界面下搜索时，把界面语言名称包含搜索文字的副本与职业的国服名称放进 `name_exact`，不再发送 `name_text`。国服名称会互相包含（「骑士」在「暗黑骑士」「龙骑士」里，「万魔殿 边境之狱4」在其零式里），按子串匹配会找到界面上名称并不包含搜索文字的记录。`text` 照旧原样发送，备注中的原文仍能找到。简体中文界面不发送这两个字段。
- 兼容性：旧采集服务不认识 `name_exact`，答 `ERR_BAD_REQUEST`；两端随同一安装包发布。`name_text` 继续接受，含义不变。

## 2026-10-21 · 手动记录与更正不再要求进本、结束时间

不改变任何结构。`CreateManualRun` 与 `CorrectRun` 不再因 `entered_at_utc` 或 `ended_at_utc` 为空而以 `ERR_BAD_REQUEST` 拒绝：此前除 `CANCELLED_BEFORE_ENTRY` 外的结果都必须有 `entered_at_utc`、`COMPLETED` 必须有 `ended_at_utc`（历史导入豁免），现在两者对任何结果、任何来源都可以为空；缺少任一端点时 `duration_ms` 为 `null`，不计入平均耗时。时间顺序检查（`ERR_TIME_ORDER` / `ERR_NEGATIVE_DURATION`）与「结果未知、没有结束时间且不待复核的自动记录」的拒绝不变（[docs/manual-correction.md](../docs/manual-correction.md) §7）。目录键 `mutation.entry_required` 与 `mutation.end_required` 随之删除，不再被任何应答引用。统计口径随之调整：`source = MANUAL` 的记录与历史导入一样，没有进本时间而结果不是 `UNKNOWN` / `CANCELLED_BEFORE_ENTRY` 时仍计入 `attempt_count`（[docs/statistics-definitions.md](../docs/statistics-definitions.md) §2）。

## 2026-10-21 · `elapsed_ms` 的口径、更新地址的来源、导随进行中拒绝更换校准与其他澄清

不新增消息类型；除 `CheckSharedCalibration` 应答新增两个可选字段外，不改变任何结构；以下为口径修正、新的拒绝情形与此前未写明的约定。

- **`GetCurrentRun.elapsed_ms`** 改为副本内用时：从这一场进入副本（`ENTERED_DUTY`）起按单调时钟计时；进本由事后补交的报文得出时（确认校准或共享绑定交还此前保留的报文），从进本那条报文的时刻算起。没有进行中的记录、或记录尚未进入副本（`MENTOR_MATCHED`）时为 `null`。此前它从匹配弹窗、匹配宣布或绑定时刻起算，进本前也有数值；桌面端据此显示的进本后用时（总览「已进行」、统计浮窗的副本用时）因此不再包含匹配到进本之间的等待，进本之前总览显示「—」，浮窗另按 `matched_at_utc` 显示匹配后已过的时间。契约中该字段的描述已写明这一定义。
- **延迟应答上限。**`SynthesizeSpeech`、`CheckDatabaseIntegrity`、`CheckUpdateNow`、`PreviewRunImport` 与 `CommitRunImport` 在完成后另行写回应答。同一连接上已受理而尚未应答的这类请求达到 8 条时（尚未应答的 `CheckUpdateNow` 无论几条只计一条，它们加入同一次进行中的检查，自身另以 8 条为限），再到达的一条不被处理，采集服务直接关闭连接，不发送错误信封，尚未写出的应答一并丢弃（[docs/architecture.md](../docs/architecture.md) §3.3、[error-codes.md](error-codes.md)）。这是分帧错误之外唯一不作应答即关闭连接的情形；客户端应把连接断开视为全部未完成请求的失败，变更类请求以原 `request_id` 重发，以得到确定结果。
- **`UpdateStatus.release_url` / `installer_url` 跟随版本号的来源。**`latest_version` 由 GitCode 镜像得知时，两个地址分别是镜像上该版本的发布页与同名附件；提供版本号的来源随版本号一同保存（设置 `update.latest_source`），重启后照常给出镜像地址。此前来源只在内存中，重启后一律给出 GitHub 地址；2026-09-17 一节「`release_url` 固定为公开发布页」的说法自镜像回退起已不成立。
- **`CheckUpdateNow.outcome = DISABLED`** 另包括检查进行中关闭「检查新版本并提示」的情形：该次检查不再发出任何请求（包括镜像），也不记录检查时间与结果。同一连接上重复的 `CheckUpdateNow` 加入同一次进行中的检查。
- **`ImportCalibrationCode.reason`** 新增 `NOT_APPLICABLE` 原因 `STATE_UNREADABLE`：本机的共享校准记录暂时无法读取（文件被占用，或读取时出错），因而不知道玩家是否拒绝过，或不知道这份码是否已被本机流量否定，稍后重试可能成功；说明为 `sharing.import.state_unreadable`（「暂时读不到本机保存的共享校准记录（可能被其他程序占用），请稍后再导入。」）。`REVOKED` 的含义改为本机读到过的任一份索引撤回过这份码：保存的撤回名单只增不减（每个版本最多 512 个），之后读到的索引不再列出撤回时名单不变。
- **`CheckSharedCalibration` 应答新增可选的 `message` 与 `message_ref`。**本机的共享校准记录暂时无法读取、因而不知道玩家是否已对当前游戏版本选择只用本机校准时，「立即检查」与此前一样不发出任何请求，`outcome` 仍为 `NOT_NEEDED`，另带说明 `sharing.check.state_unreadable`（「暂时读不到本机保存的共享校准记录（可能被其他程序占用），请稍后再查找。」）。桌面端收到这两个字段时应显示该说明，而不是 `NOT_NEEDED` 的固定说明；此前这种情形显示「已有可用校准，或你已选择当前游戏版本只用本机校准」，与实情不符。其余情形不带这两个字段；旧桌面端忽略它们，照旧显示原说明。
- **`CorrectRun.changes`** 中的 `result`、`contributes_to_goal` 与 `pending_review` 不再接受 JSON `null`，以 `ERR_BAD_REQUEST` 拒绝（`field` 分别为 `payload.changes.result`、`payload.changes.contributes_to_goal` 与 `changes.pending_review`）。此前 `"result": null` 被当作确认原结果，记录随之退出待复核；桌面端从不发送这样的请求。
- **导随进行中拒绝更换校准。**状态机处于 `MENTOR_MATCHED` 或 `ENTERED_DUTY`，或按排本推断匹配的档案保留着一条仍在匹配窗口内的排本申请（玩家已在排队、还没有记录）时，`DiscardCalibration` 带 `retire_local_profile` 或 `restore_local_profile`、以及共享档案生效时的 `RejectSharedCalibration`，以 `ERR_CALIBRATION_NOT_READY` 拒绝（目录键 `calibration.change_during_run`；只在排队时为 `calibration.change_while_queued`），这一场结束、或那条排本申请失效之后可再次请求；此前它们会把进行中的记录按停止捕获收尾，或丢掉已在排队的申请，使接下来的这一把不被记录。不带这两个字段的 `DiscardCalibration` 不受此限（[error-codes.md](error-codes.md)、[docs/protocol-profile-format.md](../docs/protocol-profile-format.md) §11.6）。
- **导入：表格中只有日期的开始时间。**`PreviewRunImport` 的表格来源（XLS、XLSX、CSV、PASTE）中，`entered_at_utc` 只有日期（`yyyy-MM-dd`、`yyyy/M/d` 或 `yyyy.M.d`）时不作为进本时间，而以 `yyyy-MM-dd` 写入 `import_metadata.source_recorded_at`，`entered_at_utc` 为 `null`。同一行已有与之同一天的原站时间（包括带时刻的）时保留原值；日期不同，或原站时间只以 UTC 给出时，该行以 `import.row.start_date_source_conflict` 判为无效（[docs/data-model.md](../docs/data-model.md) §9）。
- **导入：本地时间原样保留在候选中。**`rows[].candidate` 中不带时区或偏移的 `matched_at_utc`、`entered_at_utc`、`ended_at_utc`、`created_at_utc` 保持来源原文，不再改写为以 `Z` 结尾的规范文本；`rows[].run` 照常给出按 `time_zone` 换算的 UTC。以新的 `time_zone` 重新校验时，这些时间按新时区重新换算。
- **导入：行的默认身份与「可能重复」。**没有 `run_id` 与 `source_key` 的行，默认 `source_key` 改为该行自身取值的哈希加上它在相同行中的序号，不再取整份文件的哈希加行号；旧键仍一并与已保存的来源指纹核对，来源指纹的组成不变；职业只能靠中文别名识别的行另按早先版本的职业解析结果再算一份指纹核对。`possible_duplicate` 另包括：与本地记录副本相同、原站日期相同、双方至少一方没有具体时刻（双方都有职业时职业也相同）的行，以及同一批次中带有具体时刻（进本时间或原站时间）、且与前面某一行副本、进本时间、原站时间与心得都相同的行（`matching_run_id` 指向前面那一行；只有日期的行不按此判定）。规则见 [docs/data-model.md](../docs/data-model.md) §9。
- **导入：来源文件路径的拒绝。**`PreviewRunImport` 的 `file_path` 指向网络共享、设备路径，或无法确认是否位于本机磁盘时，以 `ERR_BAD_REQUEST`（`field = "file_path"`，`import.preview.path_not_local` / `import.preview.path_uncheckable`）拒绝；此前沿用导出的错误码与说明。
- **`BackupDatabase` 核对副本。**备份副本在发布前另行打开并做完整性校验；未通过时以 `ERR_EXPORT_FAILED`（`export.backup_integrity_failed`）拒绝，且不清理既有备份。应答中的 `integrity_check_passed` 因此只要有应答即为 `true`。
- **`GetDungeonStats`**：`territory_id` 在本地副本表中查不到的记录并入 `content_id` 与名称都未知的那一行「未知副本」，不再各自成行（[docs/statistics-definitions.md](../docs/statistics-definitions.md) §10）。
- **文字目录**（[collector-texts.json](collector-texts.json)）新增 `calibration.change_during_run`、`calibration.change_while_queued`、`sharing.import.state_unreadable`、`sharing.check.state_unreadable`（出现在 `CheckSharedCalibration.message_ref`）、`import.preview.path_not_local`、`import.preview.path_uncheckable`、`capture.warning.validation_releasing`（出现在 `CollectorStatus.warnings`）与 `calibration.provisional.searching_job`、`calibration.provisional.searching_more`、`calibration.provisional.blocked_more`、`calibration.provisional.recording_popup`（出现在 `CalibrationStatus.blockers`；最后一个是按排本推断匹配、已认得匹配弹窗的档案正在记录而后台校准无法继续时，卡片的第一句）；`capture.game.region_ambiguous`、`capture.game.region_unmarked`、`capture.game.path_denied`、`capture.game.path_unknown` 去掉句末的「（fail-closed）」，`capture.oodle.profile_load_failed` 改写为面向玩家的说明；`import.row.start_date_source_conflict` 改写为说明哪一项对不上。旧桌面端照常显示中文原句。

## 2026-10-20 · 本人历史导入可分页核对整批记录

- `PreviewRunImport` 首次来源请求可带整数 `page_size`（1–100），应答新增可选 `page_info = { page, page_size, total }`。服务端先分类冻结全批，再按完整行切页；`page` 从 1 开始，实际 `page_size` 可降低以满足原 3 MiB 预览预算，随后固定。`total`、`summary`、来源和 `preview_id` 在各页保持全批快照，不因翻页重新读取文件或数据库，跨页重复照常识别。
- 续页请求只含 `preview_id` 与 `page`，禁止混入来源、编辑或 `page_size` 字段；空批次仅有第 1 页。过期、越界、混合请求以关联的 `ERR_BAD_REQUEST` 拒绝。冻结缓存保留 30 分钟、最多 8 个会话，并按冻结 JSON 的 UTF-8 字节数限制总计 64 MiB；先回收最旧会话，单批超预算明确拒绝，取消的预览不进入缓存。全批候选（`rows[].candidate` 的 JSON）超过 3 MiB 时，分页预览在冻结之前即以 `ERR_BAD_REQUEST`（`import.preview.too_large`，`field = "rows"`）拒绝：其后的每次编辑或时区更改都要把全批候选放进一条请求重新校验，超过这一预算的批次将无法提交。
- 未带 `page_size` 的旧请求仍返回完整预览并保留原容量拒绝；4 MiB 帧上限不变。分页不改变 `CommitRunImport`：全部选中行仍在同一事务内重查去重与冲突、扣除已包含的成就基数并保存幂等回执，失败整批回滚。

## 2026-10-20 · 中途加入进行中的副本：`Run.joined_in_progress` 与三处统计计数

附加式变更，不新增消息类型。采集服务按内容识别国服副本导演报文中的两种内容：开始宣布与剩余时间（[docs/protocol-profile-format.md](../docs/protocol-profile-format.md) §13），据此在进本后记下这一场是否中途加入进行中的副本（[docs/state-machine.md](../docs/state-machine.md) §3.14）。

- **`$defs/Run.joined_in_progress`**（布尔或 `null`，每条记录都带）：`true` 中途加入了进行中的副本；`false` 副本在玩家在场时才开始；`null` 软件没有看到（schema 11 之前写入的记录、没有填写的手工记录、不比较这两种报文的档案、两种报文到达之前就离开的副本）。
- **`CorrectRunRequest.changes.joined_in_progress`** 与 **`CreateManualRunRequest.joined_in_progress`**（布尔或 `null`，可选）：人工填写或更正进入方式。填入原本为 `null` 的值不算更正（不置 `manually_corrected`，[docs/manual-correction.md](../docs/manual-correction.md) §7），改掉软件记下的值算更正；撤销照常恢复旧值。
- **`DashboardStats.joined_in_progress_count`**（整数）与 **`joined_in_progress_rate`**（0–1 或 `null`）、**`DungeonStatsRow.joined_in_progress_count`**、**`JobStatsRow.joined_in_progress_count`**：口径见 [docs/statistics-definitions.md](../docs/statistics-definitions.md) §12.2。占比的分母是软件看到过进入方式的尝试（`joined_in_progress` 非空），没有这样的尝试时为 `null`。既有的次数、通关率、离开率、平均时长与成就进度不变。
- **`RunFilter.joined_in_progress`**（布尔，可选）：`true` 只列中途加入的记录，`false` 只列开局进入的记录；软件没有看到进入方式的记录两种取值都不命中。
- **`CaptureStatus.last_valid_event_kind`** 新增两个取值 `DUTY_COMMENCED` 与 `DUTY_TIME_REMAINING`（副本开始宣布、副本剩余时间，[docs/protocol-profile-format.md](../docs/protocol-profile-format.md) §13）；`GetRunEvents` 的 `event_type` 同样可能出现这两个值。旧桌面端按「不认识的取值视为某个事件」处理。
- 兼容性：旧采集服务不发送这些字段，对请求中的新字段答 `ERR_BAD_REQUEST`；旧桌面端忽略新字段。CSV 导出在末尾追加一列 `joined_in_progress`（`1` / `0` / 空）；此前 16 列的导出文件导入时仍按本软件的导出处理；备份与 JSON 导入接受同名字段。诊断日志新增 `protocol/duty_start_signal`（[docs/capture-diagnostics.md](../docs/capture-diagnostics.md) §8）。

## 2026-10-15 · 采集服务的提示按桌面端的界面语言显示

附加式变更，不新增消息类型，原有字段的取值逐字不变，只有两处例外：`StartCaptureValidation` 在验证进行中被拒绝时，`message` 去掉了句末多余的空格；文字参数超过 4000 个字符时（例如回显的超长字段名）截断并以「…」结尾，中文与引用一致。设计见 [collector-texts.md](collector-texts.md)。

- 新增 **`$defs/TextRef`** `{ key, args? }` 与 **`$defs/TextRefList`**（与中文列表等长同序，无目录键的项为 `null`）。`key` 是 [collector-texts.json](collector-texts.json) 中的键；`args` 按名称给出占位符的取值，种类为整数、原样文字、副本 / 职业 / 随机任务的国服名称、`UtcTimestamp`（显示为本机 `HH:mm`）或嵌套的 `TextRef`。
- 采集服务在原有的中文字段旁写出配套字段：`ErrorPayload.message_ref`、`CaptureStatus.hint_ref`、`CollectorStatus.warning_refs`、`CollectorStatus.npcap.install_hint_ref`、`ListCaptureAdapters.install_hint_ref`、`ProtocolProfileStatus.message_ref`、`CaptureValidationStatus.message_ref`、`CalibrationStatus.blocker_refs`、`CalibrationEvent.label_ref`、`UpdateDownload.message_ref`、`ImportCalibrationCode.message_ref`、`RunImportPreview.rows[].error_refs` / `warning_refs`、`SpeechVoiceOption.label_ref`（collector-texts.md §2.1）。全部为可选字段；脱敏诊断报告不含配套字段。
- 拒绝启动时，标准错误在最后一行 `ERR_XXX: <中文说明>` 之前另写一行 `MR-TEXT <TextRef JSON>`（collector-texts.md §2.2）。
- 兼容性：旧版桌面端忽略配套字段与 `MR-TEXT` 行，照旧显示中文；新版桌面端遇到旧版采集服务（没有配套字段）、不认识的键或读不出的参数时同样显示中文。简体中文界面显示的正是采集服务的中文原句。

## 2026-10-15 · 公开证据预览与新区服候选采证

- 新增只读 `GetCalibrationEvidence { code_sha256?: string | null }` 与 `GetTemplateObservation {}`，统一返回 `{ available, kind, evidence_json, issue_url, evidence_in_url, reason }`。不可用时 JSON 与地址为 `null`，原因是固定 token；读取不上传、不写剪贴板、不打开浏览器。旧服务拒绝新消息时，桌面端说明需更新服务。
- `evidence_json` 是 [calibration-evidence-v1.schema.json](calibration-evidence-v1.schema.json) 的严格白名单 JSON，最多 48 KiB UTF-8。真实完整健康会话与随机别名独立留存；无模板观察只给元数据候选，不发布原始报文、报文哈希、角色、地址、设备标识或游戏时间线。
- `issue_url` 固定为共享仓库的证据或模板观察表单，只含 `template` 与可选完整 `evidence` 参数；超过 7500 字符省略预填，仍提供完整 JSON 供玩家显式复制。提交后摘要随公开 Issue 保留。
- 公开索引可选 `quarantined` 与非负 `quarantine_epoch`，客户端将隔离候选改为完整本机核实，仍可下载观察；恢复保留 epoch。不使用永久撤回列表，也不因此撤下本机已证明的档案。
- `StartCaptureValidation` 新增可选布尔 `switch_from_unsupported`，仅由玩家明确点击“切换为采证”发送。在采集生命周期锁内完成停止无正式档案的监听和启动采证，避免自动跟随在两次请求之间重占租约；已有 VERIFIED 档案时拒绝，不停止正在记录的会话。
- `SharedCalibrationCandidate` 新增可选 `code_sha256`（完整哈希或 `null`），供多候选证据选择；旧服务只给 `sha12` 时不补造完整身份。

## 2026-10-15 · 共享校准的字段级共识与「这份校准好用，告诉其他玩家」

附加式变更，不新增消息类型。设计见 plans/shared-calibration.md §20。

- **`SharedCalibrationCandidate.disputed`**（可选字符串数组）、**`preferred`**（可选布尔）、**`shape_prior`**（可选，布尔或 `null`）。采集服务把同一 (区服, 版本, 模板) 下正在核实的候选逐字段比对：换区、区域、职业跨匹配方式比对，匹配报文（匹配方式与 `pop`）只在同一匹配方式内比对，未声明的字段不投票也不构成分歧。`disputed` 列出与其他候选取值不同的报文名（`ZONE_INITIALIZATION`、`ZONE_TERRITORY`、`PLAYER_JOB`、`CONTENT_FINDER_POP`，按此顺序，没有分歧时为空数组）；`preferred` 表示在每个有分歧的字段上，本候选的取值得到的提交账号数严格多于其他取值，或匹配报文票数相同而只有本候选 `shape_prior == true`，没有分歧时为 `true`；`shape_prior` 为这台机器自己算出的结构先验，不是公开索引里的同名字段：与这台机器上一版本核实过的档案的匹配报文形状一致时为 `true`（只看同一区服、同一模板、日期严格更早的最近一个版本；本机校准的档案，以及完整记录过一次且审计全部通过的共享档案；同一天的版本不比较），匹配方式相同而形状不同时为 `false`，没有可比的档案、按排本推断或从磁盘采用的档案为 `null`。索引里的 `shape_prior` 任何账号都可以借一个虚构的更早版本写进去，因此只用于下载与候选排序，不参与门槛。在用档案的这三项取自绑定时的候选；从磁盘采用的为空数组、`true`、`null`。同一对象也写入脱敏诊断报告。旧采集服务不发送，桌面端应把缺省的 `preferred` 视为 `true`。
- **登录即启用的条件改变（取值规则，字段不变）。**已发布的校准码只有在 `preferred == true` 时才按 `PUBLISHED` 门槛核实（同时仍须本机没有可用档案、`submitters > 0`、没有提交人数更多的候选），此时 `criteria[].gate` 中匹配与进本两项为 `AUDIT`；否则两项为 `REQUIRED`。索引的 `conflicting` 标记不再单独让匹配与进本两项变为 `REQUIRED`，只影响候选顺序。通过核实的候选按 读服务器报文优先 → `preferred` → 提交人数 → 本机的 `shape_prior == true` → 索引的 `shape_prior == true` → 下载顺序 绑定。
- **`GetCalibrationShareCode` 应答新增可选 `basis`**：`CALIBRATED`（本机校准的档案，与此前相同）或 `VERIFIED`（其他玩家分享、在本机完整记录过一次随机任务且审计判据全部通过的共享档案；码文本取自本机下载保存的校准码）。`issue_url` 在标题之后预填表单的 `basis` 文本框（GitHub 不能预填下拉框），取值逐字等于公开仓库 `issue.py` 接受的两段文字之一，其他非空文字会被 Action 以 `BASIS_INVALID` 拒绝；校准码仍放在最后，地址超长时只去掉校准码。旧采集服务不发送该字段，桌面端应视为 `CALIBRATED`。
- **重启后仍列出已核实的共享档案（取值规则，字段不变）。**此前在上一次运行中已完整核实（`PROVEN`）、且读服务器匹配报文的共享档案，重启后校准不再布防，`SharedCalibrationStatus.candidates` 为空。现在它作为第一个候选列出：`status = PROVEN`、`audit_pending = false`、`disputed` 为空、`preferred = true`；`provenance` 在本机保存着它的校准码时为 `PUBLISHED`，否则为 `IMPORTED`（例如粘贴导入、从未下载的码）；`shape_prior` 与 `source` 为 `null`。这些全部来自本机已有的文件，不发出任何网络请求。本机记录显示它的校准码已被撤回时，同样在重启后撤下并把它生成的记录标为待复核，此前这一检查只在校准布防时进行。
- **在用档案的 `provenance` 含义（取值规则，字段不变）。**状态为 `IN_USE` 或 `PROVEN` 的在用档案，`provenance = PUBLISHED` 表示本机保存着这份已发布的校准码（`GetCalibrationShareCode` 能交回的正是它），否则为 `IMPORTED`，与它按哪一套门槛被核对无关。索引只把它列为下载失败的条目时也是 `IMPORTED`。桌面端据此决定是否显示「这份校准好用，告诉其他玩家」。
- **`ERR_SHARE_CODE_UNAVAILABLE` 的 `details.reason`**：新增 `SHARED_NOT_PROVEN`（在用的共享档案尚未完整记录过一次随机任务或仍有审计判据在等待）；`SHARED` 的含义改为「在用的共享档案已核实通过，但本机没有保存对应的校准码」（例如玩家粘贴导入、从未下载的码），不再表示「共享来的不再转手」。

## 2026-10-11 · 日历可选日期查询

- 新增只读 `QueryRunCalendarDays { month: "YYYY-MM", filter?: RunFilter }`，应答为 `{ month, days: ["YYYY-MM-DD"] }`。日期升序去重，覆盖完整匹配集合，不受分页截断。
- 查询忽略 `from_utc`、`to_utc`、`history_from_day`、`history_to_day`，保留其他筛选（含删除筛选）；已知历史时刻按本机时区投影，原站仅日期保留原日，未知时间不生成日期。
- 月份与字段严格校验；旧服务明确拒绝新消息，桌面端不得将失败当作无记录。

## 2026-10-11 · 已删除记录独立筛选

- `RunFilter.deleted_only` 为可选布尔，默认 false。为 true 时，历史列表、分页总数和筛选导出只匹配软删除记录，优先于 `include_deleted`；其他筛选继续取交集。
- `include_deleted` 单独使用仍包含正常与已删除记录。统计忽略两种删除筛选，始终排除删除记录。旧服务不支持新字段时继续明确报错。

## 2026-10-10 · 历史多选、回收站保留期与导入时间豁免

- 新增 `BatchMutateRuns { action, runs: [{ run_id, expected_revision }], reason }`，支持 `soft_delete`、`restore` 与仅限已软删除目标的 `purge`；整批校验与提交，冲突不部分执行。结果带 `changed_count`、`run_ids` 与 `action`。
- 新增 `GetHistoryRetentionSettings {}` / `UpdateHistoryRetentionSettings { retention_days }`。默认 30 天，0 表示永不自动清理，允许 1–36500 天；应答报告实际保存值。`Run.deleted_at_utc` 为可空的最近软删除时间。
- 新增 `GetPendingImageCleanup {}` / `AcknowledgeImageCleanup { run_ids }`。获取应答带 `run_ids`，按最近尝试顺序轮转，每页最多 2000 条；成功清理对应本地附件后再确认。
- `RunFilter.run_id` 支持最多 2000 个精确记录编号；选择导出不重用其他页面筛选，目标缺失时拒绝写出文件。`date_field` 与排序可采用 `history_date`；`history_from_day` / `history_to_day` 仅随对应 UTC 边界使用，保持仅有原站日历日的筛选语义。
- 已确认且结果已知的本人导随历史 IMPORT 不因未知游戏时间待复核或被排除统计；`import_metadata.incomplete` 仅表示事实待补充。总览待复核计数排除历史导入，实际时间/耗时仍保持未知。成就基数扣除使用同一统计资格，兼容旧请求与已有回执。
- 永久删除清除对应正文和旧回执，保留无正文墓碑防止重放。旧采集服务不识别新消息或筛选字段时明确拒绝，新桌面端不将拒绝报告成成功。

## 2026-10-09 · `CommitRunImport` 可以从成就基数中扣除本批已包含的通关（一个可选请求字段、两个可选应答字段）

附加式变更，不新增消息类型。

- **`CommitRunImportRequest.deduct_from_baseline`**（可选布尔）。为 `true` 时，采集服务在同一事务内统计本次新写入的记录中会计入成就进度的通关（确认为导随、`result = COMPLETED`、`contributes_to_goal = true`、非待补充，与 `GetDashboardStats.achievement_progress` 同一口径），从 `baseline_completed_count` 中扣除同样多的次数，扣除后基数不低于 0，并以该请求的 `request_id` 追加一条基数修改记录。重复与冲突的行没有写入，不参与扣除。缺省或 `false` 时基数不变。该选项参与提交的幂等判定：同一 `preview_id` 或 `request_id` 以不同的取值重发时，返回 `ERR_IDEMPOTENCY_CONFLICT`，与改变 `row_numbers` 相同。
- **`RunImportCommit.baseline_deducted_count`** 与 **`baseline_completed_count`**（可选整数）：本次扣除的次数（未要求扣除时为 0）与提交后保存的基数。此前写下的回执没有这两个字段，重放时照原样返回。
- 导入写入了记录时照常发布 `stats_invalidated`（`records_imported`），基数的改变随同一次重新读取到达桌面端。旧采集服务对未知字段答 `ERR_BAD_REQUEST`，旧桌面端不发送该字段。

## 2026-10-05 · 国服的通关结算按内容识别；`Run.pending_review` 的说明改写（数据结构不变）

没有新增或改动任何消息、字段与取值，`$defs/MessageType` 仍为 **52** 个业务消息 + `Event` + `Error`。

- **国服的记录现在可以由采集服务自行记为 `COMPLETED`。**副本内收到通关结算时（按报文内容识别，docs/protocol-profile-format.md §12），`run_finished` 的 `state` 为 `COMPLETED`，`Run.result = COMPLETED`、`pending_review = false`；这些取值此前已在契约中，只是国服档案从未产生。离开副本前没有收到结算时与此前相同：`UNKNOWN_FINAL_STATE`、`result = UNKNOWN`、`pending_review = true`。
- **`Run.pending_review` 的说明改写。**此前只写「崩溃恢复关闭的记录」；实际上副本以未知结果结束、匹配后始终未见进入，以及生成记录的校准被撤下时也会置位，其中最后一种不改动结果，因此待复核的记录可以已经是 `COMPLETED`。桌面端不得把「待复核」等同于「结果未知」。
- 通关结算的计数（`duty_clear_signals`、`duty_clear_completions`）只出现在诊断日志与脱敏诊断报告中，不进入 `CaptureStatus`。

## 2026-10-04 · 软件内下载更新：`StartUpdateDownload` / `CancelUpdateDownload`（两条新消息）

附加式变更：两条新消息、`UpdateStatus` 的一个新对象。`$defs/MessageType` 现共 **52** 个业务消息 + `Event` + `Error`。此前的约定「更新只提示，不下载」改为「只在用户要求时下载，采集服务从不执行所下载的文件」（docs/privacy-boundary.md §8.6）。

- **新消息 `StartUpdateDownload { reinstall? }`** → `{ update: UpdateStatus }`。用户要求下载 `latest_version` 的安装程序。立即应答，下载在后台进行：`update.download.state` 为 `DOWNLOADING`（已开始或正在进行）、`VERIFYING`（本机已有该版本的安装程序，正在重新校验；仍一致则转为 `READY`，否则重新下载）或 `FAILED`（`NO_UPDATE`：没有获知更新的版本；`DISABLED`：更新检查已关闭或被环境变量停用，此时不发出任何请求）。`reinstall = true` 时不要求 `latest_version` 比本程序新，只要已获知即可，供维护者重新取得已发布的安装程序。该版本的安装程序刚刚校验过时直接答 `READY`；被取消的下载尚未收尾，或距上一次开始不足数秒时，不开始新的下载，原样报告当前状态。
- **新消息 `CancelUpdateDownload {}`** → `{ update: UpdateStatus }`。停止正在进行的下载并删除已写入的内容，之后 `state` 为 `IDLE`；其他状态下不做任何事。
- **`UpdateStatus.download`**（`$defs/UpdateDownload`）：`state`（`IDLE` / `DOWNLOADING` / `VERIFYING` / `READY` / `FAILED`）、`version`、`received_bytes`、`total_bytes`、`file_path` 与 `sha256`（仅 `READY`）、`failure` 与 `message`（仅 `FAILED`）。凡报告 `UpdateStatus` 之处（`GetStatus`、`CheckUpdateNow` 与上述两条消息的应答）都带有它，进度通过 `GetStatus` 读取。采集服务从本项目发布页取得安装程序及其公布的 SHA-256，两者一致才保留文件；它从不运行该文件，由桌面端在用户再次点击时启动。下载进行中或安装程序已就绪时把 `update_check_enabled` 设为 `false`，下载随即停止、安装程序随之删除，`state` 为 `FAILED`（`DISABLED`）。下载的两个请求只接受本项目该版本的发布目录与 GitHub 的发布资产服务器。旧桌面端忽略该对象即可；旧采集服务没有该对象，对两条新消息答 `ERR_BAD_REQUEST`，桌面端退回到由浏览器下载。

## 2026-10-04 · 成就进度恢复为基数加全部已记录完成；更新状态给出安装包地址

一项取值规则恢复为 1.5.0 的口径，一个新的可选字段。不新增消息类型。

- `GetDashboardStats.achievement_progress` / `remaining`：进度等于 `baseline_completed_count` 加上全部计入进度的已记录完成（`result = COMPLETED` 且 `contributes_to_goal = true`），不论记录何时结束、基数何时填写或修改。2026-10-03 一节中「结束时间早于 `baseline_effective_at` 的完成不再叠加」的口径只存在于 1.5.1-beta.1 与 beta.2，现已撤回；`baseline_effective_at` 仍随请求与应答传递，只记录基数最近一次改变的时间，不参与任何统计。基数不变时保留已保存的 `baseline_effective_at`、目标与基数都不变的保存不算修改，这两条约定不变。
- `UpdateStatus` 新增可选字段 `installer_url`：`latest_version` 对应安装包在本项目发布页上的地址（`releases/download/v<版本>/MentorRecorder-<版本>-setup.exe`），与 `latest_version` 同时出现、同时缺席。采集服务只报告这个地址，从不请求它；桌面端在用户点击下载时把它交给系统浏览器。重启后读回的 `latest_version` 现在同样必须是三段纯数字，否则视为尚未获知。旧桌面端忽略该字段即可。

## 2026-10-04 · 原样保存成就设置不再算作修改

行为说明，传输格式不变，不新增消息类型。

- `UpdateAchievementBaseline`：`goal_count` 与 `baseline_completed_count` 都与已保存的值相同时，不写入设置与修改记录，也不发布 `stats_invalidated`；应答给出已保存的值——`updated_at_utc` 与 `baseline_effective_at` 为已保存的时间，`audit_event_id` 为写下当前值的那条修改记录的编号（修改记录中没有这样一条时为新编号），`idempotent_replay` 为 `false`。同一 `request_id` 重发仍按幂等约定返回首次的结果。

## 2026-10-03 · 请求字段与契约对齐、存储与启动拒绝的约定修正

删除一个从未生效的可选请求字段，`GetResultStats` 改用自己的请求定义，其余是既有字段的取值规则、错误约定与说明文字。不新增消息类型，消息数目不变。

- **`ExportCsv` / `ExportJson` 删除可选字段 `include_revisions`**：它在契约中声明，却从未起作用，导出从不包含修订记录。现在它与其他未声明字段一样答 `ERR_BAD_REQUEST`。桌面端从未发送过它。
- **`GetResultStats` 的载荷改为 `$defs/ResultStatsRequest`**，只有 `filter`。此前它与 `GetDashboardStats` 共用 `$defs/StatsRequest`，契约允许 `trend_granularity`，而采集服务一直拒绝；现在两边一致。
- 信封或载荷任意一层的对象内字段名重复，答 `ERR_BAD_REQUEST`，按可读出的 `request_id` 应答，连接保持可用。此前信封内重复会让该请求得不到应答，载荷内重复答 `ERR_INTERNAL`。
- `UndoRevision` 新增 `ERR_UNDO_NOT_ALLOWED` 情形：撤销程序写下的修订（`actor = SYSTEM`）会让记录回到“进行中”（自动记录、`UNKNOWN`、没有结束时间、不处于待复核状态），或没有进入时间却不是进本前取消时，拒绝且不写入任何内容。此前撤销重启收尾的修订会让记录永久从统计与待复核中消失。判断有误时用 `CorrectRun` 更正。
- `CorrectRun` 把 `content_id` 显式设为 `null`（未知副本）时，记录中观测到的区域 `territory_id` 一并清空，统计、`RunFilter.content_ids` 与副本名称不再把它归回原副本；`UndoRevision` 照旧恢复两者。请求与响应结构不变。
- `GetDashboardStats.achievement_progress` / `remaining`：成就基数大于 0 时，结束时间早于 `baseline_effective_at` 的完成记录不再叠加在基数上（基数已包含它们）；缺结束时间的按进入时间、再按匹配时间判断，都没有的不叠加。基数为 0 时全部计入。`UpdateAchievementBaseline` 的上限校验采用同一口径。字段与类型不变。
- `UpdateAchievementBaseline`：`baseline_completed_count` 与已保存的基数相同时（只改目标，或重新填入同一个数），保留已保存的 `baseline_effective_at`，不采用请求中的时间；只有基数改变时才以请求中的时间为生效时间。响应中的 `baseline_effective_at` 与审计记录都是实际保存的值。此前每次保存都换成请求中的时间，而桌面端每次发送的都是保存时刻，加上前一条的口径，只修改目标就会让基数生效之后记录的完成从进度中消失。请求与响应结构不变。
- `CaptureStatus.npcap_version`（以及诊断报告与取证文件头里的 Npcap 版本）改为 Npcap 自身的版本，取自 `Packet.dll`；此前报告的是其中 libpcap 的版本（例如 Npcap 1.88 报为 1.10.6）。只读得到 libpcap 版本时写作 `libpcap 1.10.6`。
- `CheckDatabaseIntegrity` 的说明更正：它在自己的只读连接上进行，不经过数据库锁，不会让采集写入等待；请求所在连接断开或采集服务停止时中途停止，不给应答。`BackupDatabase` 同样改在独立的只读连接上复制，备份期间采集写入不再等待。
- 进程启动（不经由 IPC）：SQLite 在打开数据库时报告的错误（不是数据库文件、文件损坏、无法读写、磁盘已满）映射为 `ERR_DB_INTEGRITY`，文件被其他程序锁定映射为 `ERR_DB_BUSY`，退出码均为 3，不再以未处理异常结束进程。所有拒绝打开数据库的原因同时写入本机日志 `startup/open_failed`。管道被另一个 Windows 账户（或以管理员身份运行的进程）占用时退出码为 3，不再报为“已有实例无响应”（6）。
- 补记今日其他修正中对契约可见的变化：`UpdateStatus.update_available` 在 `enabled = false` 时恒为 `false`，此前检查到的版本仍在 `latest_version` 中；`SynthesizeSpeech` 的请求所在连接断开时，正在发送与仍在排队的句子都答 `ERR_SPEECH_TIMEOUT` + `details.reason = CANCELLED`；共享校准中，其他玩家发布的校准码若会顶替本机已可用的校准、带冲突标记，或提交人数少于同一版本的另一个校准码，`SharedCalibrationCandidate.criteria[].gate` 中匹配与进本两项核对为 `REQUIRED`（此前为 `AUDIT`），需在本机核对通过才启用；候选按提交人数优先排序，冲突标记只在人数相同时靠后。

## 2026-10-03 · 游戏客户端身份读取与选择状态修正

附加式变更：一个新的可选计数字段，其余是既有字段的取值规则与错误约定。不新增消息类型。

- `CaptureStatus.game_selection_required` 只在 `game_processes` 至少列出一个客户端时为 `true`。没有任何客户端在运行时恒为 `false`，`game_selection_reason` 仍保留原因（例如 `EXITED`）供诊断；此时 `StartCapture` 返回普通的 `ERR_FFXIV_NOT_RUNNING`（`retryable = true`），不再要求选择窗口。
- `game_selection_reason = MULTIPLE` 在所有客户端都关闭后回到 `NONE`，此后单独启动的客户端自动锁定。`EXITED` 在没有客户端时保留，同一安装目录中单独重启的客户端仍自动接续。
- 进程列表读取失败不再等同于“游戏已退出”：锁定保持，状态沿用上一次成功读取的结果，正在进行的采集不因此停止，同时到来的连接中断仍按掉线处理（docs/state-machine.md §3.6）。同一进程（编号与启动时间都相同）在一次漏读后重新出现时重新锁定；已锁定进程的启动时间暂时不可读时不视为退出。
- 启动时间改为从内核进程表读取（`NtQuerySystemInformation(SystemProcessInformation)`），不再打开游戏进程句柄。`game_processes[].started_at_utc` 的取值与格式不变，schema 改为引用 `NullableUtcTimestamp`；`game_selection_reason` 补上 `"type": "string"`。
- `selection_token` 比较不区分大小写。`SelectGameProcess` 缺少 `process_id` 时 `field` 改为 `payload.process_id`，与其他缺失字段一致。
- `SelectGameProcess` 的所有拒绝都发生在停止旧采集之前；旧采集停止之后选择一定提交。所选客户端若在切换过程中退出，应答为 `ERR_FFXIV_NOT_RUNNING`，状态显示 `EXITED` 并等待重新选择，旧客户端不会被悄悄重新接上；同一瞬间开始的采集验证跟随新的选择。各错误码与 `retryable` 见 contracts/error-codes.md。
- `StartCapture` 在有客户端等待选择时返回的 `ERR_FFXIV_NOT_RUNNING` 由 `retryable = false` 改为 `true`：选择之后原样重发即可成功，与该错误码的约定一致。
- `CaptureStatus.ingress` 新增可选计数 `damaged_game_directions`：因序列缺口而放弃的游戏连接方向数。旧桌面端忽略即可。
- 补记 2026-10-02 起的含义变化：`ffxiv_running` / `ffxiv_process_id` 只描述已锁定的客户端，等待选择时为 `false` / `null`，候选客户端只出现在 `game_processes` 中；`StartCapture.process_id` 只能等于已锁定的客户端。

## 2026-10-03 · 备注搜索与单开重启接续

- `RunFilter.text` 同时匹配 `duty_name`、`job_name` 和 `note`，与历史页搜索提示一致；通配符字符仍按字面匹配。请求与响应结构不变。
- 已选择的客户端退出后，同路径中新启动的唯一客户端可自动接续。原本已打开的其他客户端不会接替；多开或身份不明确时仍等待选择。选择仍只保存在内存。

## 2026-10-02 · 多开客户端选择与锁定

- 新增 `SelectGameProcess`：请求带 `process_id` 和 `selection_token`，响应为 `CaptureStatus`。
- `CaptureStatus` 增加可选字段 `game_selection_required`、`game_selection_reason` 和 `game_processes`。候选项只含进程编号、启动时间与本次服务运行中的随机选择令牌，不包含窗口标题、角色名或安装路径。
- 令牌绑定进程编号和完整启动时间。客户端退出、编号被复用或服务重启后，旧令牌失效；选择失效客户端返回 `ERR_FFXIV_NOT_RUNNING`。启动时间不可读时暂停，不能只凭编号继续记录。
- 切换先停止旧采集、排空队列并结束会话；仍未释放资源时拒绝切换。采集验证占用监听资源时也拒绝切换。
- `StartCapture.process_id` 保留兼容，但必须与当前锁定的客户端一致；改变目标必须通过 `SelectGameProcess`，避免抓包目标与区服、版本、协议档案来自不同客户端。
- 单个客户端自动锁定；首次发现多个客户端时等待选择。被选客户端退出后保持暂停，其他客户端不会自动接替。选择只保存在内存，不跨采集服务重启保存。

## 2026-09-21 · 「立即检查」的最短间隔：`CheckSharedCalibration.outcome` 新增 `RECENTLY_CHECKED`（附加）

附加式变更：一个既有枚举新增一个取值，字段与消息数目均不变。**消息数目不变**：`$defs/MessageType` 仍为 49 个业务消息 + `Event` + `Error`。

- **`CheckSharedCalibration` 响应的 `outcome` 新增 `RECENTLY_CHECKED`**：此前手动检查只在已有下载正在进行时受限，上一轮一结束就能立刻再发起一整轮获取（索引最多 3 个源，加上每个校准码最多 3 个源乘最多 8 个候选）。现在两次手动检查之间有一个只存在于内存、不落盘的最短间隔（不影响「游戏更新后自动获取」原有的六小时节流）。间隔之内的请求答 `RECENTLY_CHECKED`。
- 为什么不复用 `ALREADY_FETCHING`：那个取值意味着确实有一次下载正在进行，桌面端据此提示「结果会显示在校准卡片上」；而被间隔拒绝时并没有下载正在进行，上一轮的结果早已出来，沿用那句话会让人等一个不会到来的结果。
- 1.4.0 之前的桌面端不认识这个取值，会落到它的兜底分支（提示「现在不需要获取」），不会报错；采集服务与桌面端随同一版本一起发布。

## 2026-09-20 · 共享校准在用时也读索引：`CalibrationStatus.shared` 新增 `recheck`（附加）

docs/plans/shared-calibration-rollback.md §3。全部为附加式：一个新的可选对象字段与两个新的 `$defs`，缺席或为 `null` 即“未发生过”，旧桌面端忽略即可。**消息数目不变**：`$defs/MessageType` 仍为 49 个业务消息 + `Event` + `Error`。

- **`$defs/SharedCalibrationStatus` 新增可选 `recheck`**（对象或 `null`）：已有档案在记录时仍读取索引的那一次。`last_utc` 为读取时刻，`status` 与 `last_fetch_status` 同一套取值（`$defs/SharedFetchStatus`），`reason` 为新枚举 `$defs/SharedRecheckReason`：`SHARED_IN_USE`（在用的是其他玩家分享的校准）与 `QUEUE_INFERRED_IN_USE`（在用的档案按排本推断匹配）。1.4.0 之前的采集服务不发送该字段。同一对象同时出现在脱敏诊断报告的 `calibration.shared` 中（docs/capture-diagnostics.md §9.6），不含地址、主机名与校准码。
- 行为变化（不在字段上）：`CheckSharedCalibration` 在已有可用档案时不再一律答 `NOT_NEEDED`——在用的档案来自共享校准、或按排本推断匹配时答 `STARTED`。取值集合未变。

## 2026-09-20 — 重新校准与回退：`DiscardCalibration` 新增 `retire_local_profile` / `restore_local_profile`，`CalibrationStatus` 新增 `retired_local_profile_available`（附加）

附加式变更：一个新的可选请求字段，缺省 `false` 即旧行为，旧桌面端不发它，旧采集服务按契约未声明字段拒绝。**不新增消息类型**，`$defs/MessageType` 仍为 49 个业务消息 + `Event` + `Error`。

- **`DiscardCalibration` 请求载荷**（原为 `$defs/EmptyPayload`，现为 `$defs/DiscardCalibrationRequest`）新增可选布尔字段 `retire_local_profile`，缺省 `false`。
  置 `true` 时，若当前生效的是本机校准档案（`profile_origin = LOCAL_CALIBRATION`），则先停用它：文件改名保留（后缀 `.json.retired`，不删除），
  正在进行的记录按停止捕获收尾，校准在当前会话内重新开始观察，其后可以再次导入校准码。
- 与流量证伪后的自动撤下不同：它生成的记录**不**标为待复核，它所认的匹配报文也**不**被拒绝——是玩家要求重新校准，而不是流量证伪了它。
- 当前生效的不是本机校准档案（随包档案、共享校准，或未选中任何档案）时，`true` 与 `false` 等价，即仅重新观察。应答仍为 `{state}`。
- **`DiscardCalibration` 请求载荷**再新增可选布尔字段 `restore_local_profile`，缺省 `false`：把 `retire_local_profile` 停用的那份档案
  （`<profile_id>.json.retired`）改回 `.json` 并立即用它记录，同时放开当前生效的档案。正在使用的共享校准只是被让位：
  不计作被证伪，其校准码不被拒绝，`user_rejected` 不变，已生成的记录也不标待复核。不丢弃校准证据。
  流量证伪后自动撤下的档案（`.json.contradicted`）永远不可恢复。
- `retire_local_profile` 与 `restore_local_profile` 互斥：同时为真答 `ERR_BAD_REQUEST`。
  无可恢复、同名档案已存在、或恢复后无法通过档案校验时，答 `ERR_CALIBRATION_NOT_READY` 并带上可直接展示的中文说明。
- **`$defs/CalibrationStatus` 新增可选 `retired_local_profile_available`**（布尔）：被停用的本机校准还在磁盘上、
  且当前没有本机档案生效时为 `true`，桌面端据此决定是否展示「恢复上一份本机校准」。
  旧采集服务不发该字段，缺席等同于 `false`。同一字段一并出现在脱敏诊断报告的 `calibration` 对象里
  （只是一个文件名事实，不涉及玩家打过什么、也不涉及协议）。

## 2026-09-20 — 再次匹配也播报：`run_state_changed` 新增可选 `match_offer`（附加）

附加式变更：一个新的可选字段，旧桌面端忽略它，旧采集服务不发它。**不新增消息类型**，`$defs/MessageType` 仍为 49 个业务消息 + `Event` + `Error`。

- **事件载荷新增可选 `match_offer`**（整数，自 1 起）：仅出现在 `state = MENTOR_MATCHED` 的 `run_state_changed` 上，表示这是该条记录的第几次匹配。
  有人取消后任务搜索器重新组队，匹配再次弹出时仍是同一条记录、同一个状态，此前因此不发任何事件，桌面端也就无从播报。
  现在同一条记录内与上一次匹配相隔 10 秒及以上的再次匹配（同一次匹配连发的 3–4 条相隔不到 1 秒，不算）会再发一次 `MENTOR_MATCHED`，`match_offer` 加一；
  桌面端的重复播报保护按「记录 + 状态 + `match_offer`」去重，因此会再播报一次，而断线重连后的重放仍然静默。
- 行为变化（不在字段上）：匹配窗口过后再次匹配时，状态机在同一步内收尾旧记录并开启新记录，前后状态同为 `MENTOR_MATCHED`；
  此前同样不发事件，现在记录变化也会发出 `run_state_changed`（`match_offer = 1`）。

## 2026-09-19 — 「匹配成功」报文：`CaptureStatus.last_valid_event_kind` 新增 `MATCH_ANNOUNCED`（附加）

docs/plans/timed-announcement.md。全部为附加式变更：只向一个已有的枚举里加了一个取值，旧桌面端按该字段原本的约定将不认识的令牌当作「某个事件」处理，只显示时间。**不新增消息类型**，`$defs/MessageType` 仍为 49 个业务消息 + `Event` + `Error`。

- **`CaptureStatus.last_valid_event_kind`** 新增取值 `MATCH_ANNOUNCED`：国服 2026.09.15 客户端的匹配通知在任何字节位置都不带轮盘编号，只能按出现时机认出；档案里记为可选消息 `MATCH_ANNOUNCED`，解析器产生同名语义事件。该报文只提供「匹配成功」的时刻，所排的轮盘仍由玩家自己发出的排本申请确定。
- 行为变化（不在字段上）：按排本申请推断匹配的档案，若另带有 `MATCH_ANNOUNCED`，则由它开启的那一次 `MENTOR_MATCHED` 状态事件发 `match_from_queue = false`（字段早已存在），桌面端现有逻辑据此播报「匹配成功」；其余状态仍为 `true`。
- 脱敏诊断报告（不属于 IPC 契约，同步记在这里）：`calibration.evidence` 新增 `timed_candidates[]` 与 `timing_overflow`，只含 opcode、长度、计数与秒数。报告版本仍为 2（只增不删）。

## 2026-09-18 — 更新检查：`CheckUpdateNow`（一条新消息）与启动时检查

docs/privacy-boundary.md §8.4 的两处放宽：用户可以手动检查一次；每次进程启动检查一次。

- **新消息 `CheckUpdateNow {}`**（`$defs/MessageType` 现共 **49** 个业务消息 + `Event` + `Error`）→
  `{ outcome, update }`：`outcome` 为 `CHECKED`（发出了一次检查，或等到了正在进行的那次）、`DISABLED`（`update_check_enabled` 关闭，不发请求）、
  `BLOCKED`（`MR_DISABLE_UPDATE_CHECK` 生效，不发请求）；`update` 与 `CollectorStatus.update` 同一对象（`$defs/UpdateStatus`），
  `last_outcome` 说明这次检查怎么结束。**异步应答**：与 `SynthesizeSpeech` 同类，请求发出后同一连接上的其他请求照常应答，
  应答按 `request_id` 配对；不受每日节流限制。空载荷。
- 行为变化（不在字段上）：采集服务每个进程启动后第一次应答 `GetStatus` 时检查一次（上次检查距今不足 1 小时则不检查，防止反复重启变成反复请求），
  之后仍是每 24 小时最多一次。

## 2026-09-17 — 共享校准：核实门槛按来源分级（附加）

docs/plans/shared-calibration.md §18。全部为附加式变更：新字段在 schema 中都是可选的，旧桌面端收到的应答照常通过校验，
旧采集服务不发这些字段，桌面端按"未报告"处理。**不新增消息类型**，`$defs/MessageType` 仍为 48 个业务消息 + `Event` + `Error`。

- **`$defs/SharedCandidateProvenance`**（新枚举）：`PUBLISHED`（本机最近一次读到的索引列出了这份码——下载来的，或粘贴导入后在索引里找到的；
  登录簇核实通过即绑定，排本与进本在记录中继续核对）与 `IMPORTED`（粘贴导入、任何索引都不认识；排本与进本都核实通过才记录）。
- **`SharedCalibrationCandidate`** 新增可选 `provenance`（可为 null：从磁盘恢复、码未能还原的档案）与 `audit_pending`
  （已绑定或可绑定，但仍有绑定后核对的判据在等待）。
- **`SharedCalibrationCriterion`** 新增可选 `gate`（`REQUIRED` / `AUDIT` / `OPTIONAL`）：该判据是绑定前必过、绑定后核对，还是可选（职业报文）。
- **`SharedCalibrationStatus`** 新增可选 `audit_pending`：正在使用的共享档案仍有绑定后核对的判据在等待。
- **`ImportCalibrationCode` 应答**新增可选 `provenance`（`APPLIED` 时为 `PUBLISHED` 或 `IMPORTED`，其他情况为 null）；
  `reason` 新增取值 `REVOKED`（本机最近一次读到的索引已撤回这份码，`NOT_APPLICABLE`）。
- 行为变化（不在字段上）：共享档案被撤下（对不上或被撤回）时，它自绑定起生成的记录以系统修订标记 `pending_review`，
  桌面端会收到对应的 `RunUpdated` 与统计失效事件；玩家自己选择「不用共享的」不标记。

## 2026-09-17 — 更新检查：`CollectorStatus.update`、`update_check_enabled`（附加）

只提示、不下载的更新检查（docs/privacy-boundary.md §8.4）。全部为附加式变更：新字段在 schema 中都是可选的，
旧桌面端收到的应答照常通过校验。**不新增消息类型**，`$defs/MessageType` 仍为 48 个业务消息 + `Event` + `Error`。
任何字段都不含主机名、URL、IP 或负载字节，唯一的例外是 `release_url`，它与
`GetCalibrationShareCode.issue_url` 同类，是一个交给浏览器打开的固定公开页面地址。

- **`CollectorStatus.update`**（可选，`GetStatus` 的应答）：
  `enabled`（采集设置 `update_check_enabled` 的当前值）、`update_available`、`latest_version`（未取到时为 null）、
  `release_url`（固定为公开发布页 `https://github.com/Harendotes-Tang/MentorRouletteRecorder/releases/latest`，
  不随检查结果变化）、`last_checked_at_utc`（本进程实际发出过请求的最近一次时间，从未发出时为 null）、
  `last_outcome`（该次检查的结果令牌）。检查只在采集服务应答 `GetStatus` 时顺带发起，因此只有桌面端连接并轮询时才会发生；
  同一进程内每 24 小时最多一次，失败一律静默，桌面端据此不显示任何内容。旧采集服务不发这一项，桌面端按"未报告"处理。
- **`CaptureSettings` / `UpdateCaptureSettingsRequest`** 新增 `update_check_enabled`（默认 true）：
  关闭后不再发出任何请求，`CollectorStatus.update.enabled` 随之为 false。采集服务持久化为 `update.check_enabled`。
- 脱敏诊断报告（不属于 IPC 契约，同步记在这里）：`boundary.outbound.update_check =
  {enabled, kill_switch, last_checked_utc, last_outcome, latest_version}`，不含主机名、地址与请求头。
  报告版本仍为 2（只增不删）。

## 2026-09-16 — 在线语音（三条新消息）、`CheckDatabaseIntegrity`、`CaptureStatus.last_valid_event_kind`（附加）

界面改版 P4b 与决策 4、5。全部为附加式变更，旧桌面端收到的应答照常通过校验。
隐私边界已先行修订：在线语音是第二类出站请求，默认关闭（docs/privacy-boundary.md §8.3）。

- **新消息**（`$defs/MessageType` 现共 48 个业务消息 + `Event` + `Error`）：
  - `GetSpeechSettings {}` → `$defs/SpeechSettings`：`provider`（`none` / `azure` / `openai_compatible`）、`azure_region`、
    `openai_base_url`、`openai_model`、`voice`、`has_key`、`configured`、`target_host`（播报文字会发往的主机名，未配置时为 null）、
    `azure_voices[]` 与 `openai_voices[]`（`{name, label}`，设置页的内置音色清单）。**没有密钥字段。**
  - `UpdateSpeechSettings`（`$defs/UpdateSpeechSettingsRequest`，全部可选）→ 同上。四个字符串字段给 null 或 `""` 表示清除；
    `api_key` 只写：省略 = 不变，`""` = 删除，其他值用 DPAPI（当前用户）加密存进 `speech-key.bin`，并与这次更新之后的目标
    （Azure 主机，或完整的 OpenAI 兼容地址）绑定。换服务、换区域或换地址而不带新密钥时，旧密钥被删除。
    所有字段先校验再写入，不合法是 `ERR_BAD_REQUEST`，`field` 指出哪一项。
  - `SynthesizeSpeech {text, rate_percent?, test?}` → `{audio_path, from_cache, provider}`。`text` 1–200 字，`rate_percent`
    50–200（默认 100），`test = true` 跳过缓存读取，但仍会写缓存。**异步应答**：在同一连接上，这条消息等待期间其他请求照常应答，
    应答按 `request_id` 配对，客户端应至少等待 20 秒。`audio_path` 在数据目录的 `tts-cache\` 下，是 44 字节头的 16 位 PCM WAV。
    同一时间只发一个请求，最多三句排队。第五句立即 `ERR_SPEECH_TIMEOUT`（`details.reason = QUEUE_FULL`），排队超过 8 秒为
    `QUEUE_WAIT`。
  - `CheckDatabaseIntegrity {}` → `{passed, detail, checked_at_utc}`：采集服务在自己的一条只读连接上执行 `PRAGMA integrity_check`
    （不占用实时写入的数据库闸门，抓包不受影响），`detail` 为 `ok` 或第一条问题（经日志脱敏、≤ 200 字）。未通过时
    `passed = false`，不是错误；数据库被占用时返回 `ERR_DB_BUSY`。**异步应答**（2026-09-17 起，与 `SynthesizeSpeech` 同一机制）：
    大型数据库的全表扫描可能耗时数秒，期间同一连接上的其他请求照常应答，应答按 `request_id` 配对。
- **新错误码**（contracts/error-codes.md）：`ERR_SPEECH_DISABLED`、`ERR_SPEECH_NOT_CONFIGURED`、`ERR_SPEECH_AUTH`、
  `ERR_SPEECH_QUOTA`、`ERR_SPEECH_NETWORK`、`ERR_SPEECH_TIMEOUT`、`ERR_SPEECH_FORMAT`。`details` 最多带 `http_status` 与大写
  `reason`，从不带语音服务的响应正文。
- **`CaptureStatus.last_valid_event_kind`**（可选，可为 null）：`last_valid_event_at_utc` 那一条事件的语义类型，同时设置，取值
  `CONTENT_FINDER_POP` / `ZONE_INITIALIZATION` / `ZONE_TERRITORY` / `DUTY_RESULT` / `PLAYER_JOB` / `ZONE_LEFT` /
  `INSTANCE_LEFT` / `MATCH_CANCELLED`。界面据此显示"21:38:04 副本结算"。0.8 之前的采集服务不发这一项，桌面端按"未报告"处理。
  无法识别的取值按"某个事件"处理。
- 脱敏诊断报告（不属于 IPC 契约，同步记在这里）：`run.last_valid_event_kind`；`boundary.outbound.online_speech =
  {provider, kill_switch, last_request_utc, last_outcome}`，不含主机、地址、音色、文字或密钥。报告版本仍为 2（只增不删）。
- 四条新消息的请求样本（`tests/Fixtures/ipc-requests/`）先由采集服务侧写出，桌面端包装器实现时必须生成逐字相同的载荷。

## 2026-09-15 — 共享校准：`CalibrationStatus.shared`、五条新消息、`SHARED_CALIBRATION`、`shared_calibration_enabled`（附加）

其他玩家分享、并在本机流量里核实过的校准。全部为附加式变更：
新字段在 schema 里都是可选的，旧桌面端收到的应答照常通过校验。任何字段都不含 URL、主机名、IP 或负载字节。
唯一的例外是 `GetCalibrationShareCode.issue_url`，它是交给浏览器打开的公开 Issue 表单地址。

- **`CaptureStatus.profile_origin`** 新增 `SHARED_CALIBRATION`：生效档案来自其他玩家分享的校准。
  此前 Collector 把这种来源映射成 null；诊断报告的 `profile.origin` 同步。
- **`CalibrationStatus.shared`**（可选，`$defs/SharedCalibrationStatus`）：
  `phase`（`NONE` / `FETCHING` / `UNAVAILABLE` / `VERIFYING` / `AWAITING_CONSENT` / `VERIFIED` / `REJECTED`）、
  `candidates[]`（`sha12`、`source` = `DOWNLOADED` | `MANUAL` | null、`match_source`、`status`、`verdict`、
  `criteria[]` = `{message, verdict, reason, contradicting_sessions}`、`staging_overflowed`；生效中的共享档案排第一、
  核实中的其次、被拒绝的最后）、`last_fetch_status`、`last_index_attempts[]` = `{source, outcome}`
  （`source` 为 `GITHUB_RAW` / `CDN_PRIMARY` / `CDN_FALLBACK`）、`profile_id`、`bound_at_utc`、`last_refusal`（大写短令牌）、
  `rejected_candidates`、`user_rejected`。`user_rejected = true` 表示用户选择了「不用共享的，我自己校准」，此时 `phase = REJECTED`。
  卡片应当显示"已按你的选择改为本机校准"，而不是"对不上"。
- **`CaptureSettings` / `UpdateCaptureSettingsRequest`** 新增 `shared_calibration_enabled`（默认 true）：
  关闭该项会取消进行中的获取并丢弃已下载的候选。已核实生效的共享档案不受影响，手动导入也不受它限制。
- **新消息**（`$defs/MessageType` 现共 44 个业务消息 + `Event` + `Error`）：
  - `GetCalibrationShareCode {}` → `{code, code_sha256, issue_url, code_in_url}`：只对生效中的**本机校准**档案有效，
    校准码由磁盘上的档案文件反推得出。`issue_url` 预填标题与校准码；地址超过 7500 字符时不带码、`code_in_url = false`，
    桌面端改为只复制校准码。无法给出校准码时返回新错误码 `ERR_SHARE_CODE_UNAVAILABLE`，`details.reason` 为
    `NO_PROFILE` / `NOT_LOCAL` / `SHARED` / `NOT_SHAREABLE`。
  - `CheckSharedCalibration {}`（立即检查）→ `{outcome}`：`STARTED` / `ALREADY_FETCHING` / `DISABLED` / `NOT_NEEDED`。
    已有可用档案或用户拒绝过共享时返回 `NOT_NEEDED`，不发出任何请求。
  - `ImportCalibrationCode {code}`（导入校准码）→ `{outcome, reason, message, code_sha256}`：
    `outcome` 为 `APPLIED` / `NOT_APPLICABLE` / `MALFORMED`；`reason` 是大写令牌（码本身的 `E_SHARE_CODE_*` 拒绝码，
    或 `NOT_CALIBRATING` / `OTHER_REGION` / `OTHER_BUILD` / `OTHER_TEMPLATE` / `USER_REJECTED` / `REJECTED` /
    `TOO_MANY_CANDIDATES` / `CHANGED` / `UNBUILDABLE`），应用成功时为 null；`message` 是面向用户的中文整句，不含十六进制；
    `code_sha256` 在无法解码时为 null。`code` 请求上限 65536 字符，超过校准码长度上限（4096）时不解码，直接返回 `MALFORMED`。
  - `AcceptSharedQueueInference {}` → `{outcome}`：`ACCEPTED` / `NOTHING_TO_ACCEPT`。
  - `RejectSharedCalibration {}`（不用共享的，我自己校准）→ `{withdrawn_profile_id, dropped_candidates}`：
    撤下生效中的共享档案（删除文件、重新选择、重新准备校准），丢弃正在核实的候选，并把"用户拒绝"与矛盾记录分开存放。
    在「重新观察」（`DiscardCalibration`）之前，该区服与版本不再获取、导入或绑定任何共享校准。本机校准不受影响。
    游戏版本未知时不执行任何动作，应答 `{null, 0}`。
- **新错误码** `ERR_SHARE_CODE_UNAVAILABLE`（contracts/error-codes.md）。
- **`calibration_changed`** 在共享校准阶段、候选状态或 `user_rejected` 变化时同样发出，载荷不变；桌面端照旧重新读 `GetCaptureStatus`。
- 五条新消息的请求样本（`tests/Fixtures/ipc-requests/`）先由 Collector 侧写出，桌面端包装器在阶段 C 实现时必须生成逐字相同的载荷。

## 2026-09-15 — `CaptureStatus.calibration.progress.job_seen`（附加，可选）

新增可选布尔字段，表示“职业报文已经认出来”。职业报文对档案而言是可选的，校准可以在没有它的情况下完成。
但在它为 true 之前，每条记录的职业都会写成未知，只能在结束时的结果弹窗里补录。校准卡片为此新增“职业”
一行，说明当前的职业识别状态。`required` 未变，0.7.11 之前的 Collector 不发这一项，桌面端按缺席处理。

## 2026-09-14 — `LiveEvent.match_from_queue`（附加，可选）

`run_state_changed` 携带当前状态机绑定档案的匹配来源：`true` 表示以客户端排队请求为起点，
`false` 表示服务器匹配通知。来源随事件保留，重连重放、校准状态刷新或档案更新均不改变它。
桌面端只有收到明确的 `false` 才播报“匹配成功”。旧事件缺少此字段时不播报匹配，进本与结束播报照常。

## 2026-09-13 — `CreateManualRun.duration_ms` 区分省略与显式空值

新建记录时，省略 `duration_ms` 仍按进本、结束时间推算；显式传入 `null` 表示耗时未知，
保持空值并排除在平均耗时之外，与 `CorrectRun.changes.duration_ms` 的空值语义一致。
幂等指纹区分这两种请求；非空数值及省略字段的已有行为不变。未增加字段或数据库列。

## 2026-09-10 — `CaptureStatus.calibration.progress.duty_zone_seen`（附加，可选）

新增可选布尔字段，表示“看到过进入已知副本的换区”，与匹配弹窗是否对得上无关。
`duty_entry_seen` 仍是更严格的一项：只有当某次换区能佐证匹配弹窗时才为 true。
有了这一项，即使尚未与排本对应，“进本”一行也可以如实显示“已看到，还没能和排本对上”，
而不是四行全部显示“还没见到”。`required` 未变，0.3.5 之前的 Collector 不发这一项，桌面端按缺席处理。

## 2026-09-10 — `CaptureStatus.calibration.progress.pop_shape_seen`（附加，可选）

新增可选布尔字段，表示曾见到模板弹窗的方向与长度，仅用于诊断，不代表匹配已经确认。
当它为 true 且 `pop_seen` 为 false 时，卡片显示“尚未确认，等待进本核对”。`required` 未变，
0.3.4 之前的 Collector 不发这一项，桌面端按缺席处理；`pop_seen` 仅在副本证据支持匹配后为 true。

## 2026-09-10 — 本机校准：`ConfirmCalibration` / `DiscardCalibration`、`CaptureStatus.calibration`、`calibration_changed`

游戏补丁会重排 opcode，随包档案随之失效。本条将"换版本后重新认出报文"改为在用户机器上完成。
契约面的变更如下，全部为附加式变更。

- **新消息** `ConfirmCalibration`：请求 `{verdicts: [{event_id, verdict: CORRECT|WRONG}]}`，
  必须覆盖 `calibration.events` 里每一条 `requires_confirmation = true` 的事件。全部 CORRECT →
  Collector 写出本机档案（`<数据目录>\protocol-profiles\<region>\<region>.<build>.local.json`，
  状态 VERIFIED，证据为 OBSERVED_LOCAL_TRAFFIC + USER_CONFIRMED），重新从磁盘读目录，并在当前
  抓包会话尚未绑定解析器时就地绑定；应答 `{profile_id, profile_path, bound_in_session}`。
  任一 WRONG → `ERR_CALIBRATION_REJECTED`，草稿作废、被否决的候选本会话内不再提出。
  没有可核对草稿 → `ERR_CALIBRATION_NOT_READY`。
- **新消息** `DiscardCalibration`：空请求，丢弃本次会话的校准证据重新观察；应答 `{state}`。
- **`CaptureStatus` 新增** `profile_origin`（`SHIPPED` | `LOCAL_CALIBRATION` | null）、
  `calibration_bound_at_utc`、`calibration`（`$defs/CalibrationStatus`：`state`、`game_build`、
  `template_profile_id`、`local_profile_id`、`bound_at_utc`、`blockers[]`、`progress`、`events[]`）。
  事件只含中文标签、轮盘编号、区域编号与副本名，不含 opcode。
- **`CaptureSettings` / `UpdateCaptureSettingsRequest` 新增** `auto_calibration_enabled`（默认 true）。
- **新事件 kind** `calibration_changed`（`event_type = CalibrationChanged`），载荷
  `calibration_state` 与 `ready`；不推送时间线，桌面端收到后重新 `GetCaptureStatus`。
- **新错误码** `ERR_CALIBRATION_NOT_READY`、`ERR_CALIBRATION_REJECTED`（contracts/error-codes.md）。
- **0.3.1 追加**：`CalibrationState` 新增 `WAITING`（有模板、无抓包会话）；
  `CaptureStatus.oodle_signature_source` 新增 `pattern-fallback`（同区服最新 VERIFIED 签名档案的
  模式在新 exe 上重扫成功）。两者均为附加式变更。
- 校准期间 `StartCapture` 不再因 `UNSUPPORTED_BUILD` 返回 `ERR_PROFILE_UNSUPPORTED`。
  前提是随包目录里有同区服、带 `calibration` 段的 VERIFIED 模板，且选择结果确实是"没有档案匹配"。
  目录歧义与加载失败仍然 fail-closed。

## 2026-09-08 — 补记既有消息与事件；研究负载上限 256 → 512；`run_state_changed` 带 `run`（第 22 条）

本条**补记**四组早已存在于 schema 与实现、却漏记在本文件的契约面，另有一处真实的语义变化。
契约与实现的一致性仍由 `tests/Collector.IntegrationTests/ContractSchemaTests.cs`
与 `ContractRequestSampleTests.cs`（每个 `message_type` 至少一条请求样本 + 一条应答/错误例）
以及 `tests/Desktop.Tests/IpcRequestTests.cpp` 强制。

**补记的消息**（`$defs/MessageType` 现共 **37** 个业务消息 + `Event` + `Error`）：

- `UndoRevision`：撤销一条记录**最新**的那条修订。实现方式是追加一条新修订，把被撤销修订的
  `old_value` 逐字段写回，被撤销的那条依然留在链上。请求为
  `{run_id, expected_revision, reason}`（`reason` 必填），应答与其他变更消息一致
  （`revision` / `audit_event_id` / 幂等）。`revision = 1` 是创建记录本身，不可撤销，
  返回新的 `ERR_UNDO_NOT_ALLOWED`（见下）。
- `GetRunEvents`：只读地取回一条记录的事件轨迹（原 release-checklist §5 的缺口 G1）。
- `GetCaptureSettings`：只读地取回当前抓包设置（请求为空对象，应答是 `$defs/CaptureSettings`）。
  它与 2026-09-05 已记过的 `UpdateCaptureSettings` 共用同一个设置对象。

**补记的事件 kind**（`$defs/LiveEvent.kind` 现共 8 个）：

- `run_finished`：一条记录已经收尾。它从**存储行**（`ended_at_utc`）判定，而不是从
  状态机的当前状态，因此"收尾旧记录 + 同一事件里开出新记录"也能各发一条。
- `heartbeat`：空闲订阅上的心跳帧，用于表明订阅仍然有效。它**不受** `event_types`
  过滤器影响。

**补记的订阅参数**：`$defs/SubscribeLiveEventsRequest` 的 `event_types`（字符串数组，
为空或省略表示全部；无法识别的取值会把一切都过滤掉，而不是被忽略）与
`heartbeat_interval_ms`（1000–60000，默认 5000，在订阅应答里原样回显）。

**研究负载上限 256 → 512 字节。** `UpdateCaptureSettings / CaptureSettings` 的
`research_payload_opcodes` 白名单准入条件由"长度上界不超过 256 字节"改为
**不超过 512 字节**，实际负载超过 512 字节时整段不保存、不截取前缀。数据库侧由
`migrations/0007_candidate_research_payload_512.sql` 同步（schema 7）。本条取代
2026-09-05「MRR-PASSIVE-VALIDATION 4.3」里的 256。

**真实的语义变化：`run_state_changed` 现在带 `run`。** `$defs/LiveEvent` 一直允许任何事件
携带 `run`，但 Collector 发布状态变化时只写 `state`。桌面端的进本播报读取的正是
`event.run`，因此每次都播报为"进入 未知副本"。现在存在进行中的记录时，该事件带上**变化之后**
的那条记录。schema 未变，旧客户端不受影响。

由 `tests/Collector.IntegrationTests/{ContractSchemaTests,ContractRequestSampleTests}.cs`
（`ContractSchema.BusinessMessageTypes` 从 `$defs/MessageType` 读出这 37 个名字，
覆盖断言逐条核对）与 `tests/Desktop.Tests/IpcRequestTests.cpp` 持续强制；
`ContractSchemaTests.cs` 的类注释不再写死数字，改为指向 `BusinessMessageTypes`。

## 2026-09-08 — 新增 `ERR_UNDO_NOT_ALLOWED`；退出码 6；幂等结果过期（第 21.1 条）

`$defs/ErrorPayload/properties/code` 新增 **`ERR_UNDO_NOT_ALLOWED`**：`UndoRevision`
指向的是 `revision = 1`（创建记录本身）。此前这里返回 `ERR_BAD_REQUEST`，无法与请求格式错误
区分。`field = "expected_revision"`，`details.run_id` 给出记录标识。

**新的进程退出码 6**（与 `ERR_ALREADY_RUNNING` 同源，同样不经由 IPC 返回）：本机已有一个
Collector 占着同一条管道，**且那条管道确实存在、还能接连接**，但它连续 6 次、每次 500 ms
（合计 ≥ 3 秒）都**不响应** `GetVersion` 探活。4 表示应当连接正在运行的实例，6 表示该实例
已无法服务。收到 6 时，调用方应当先通过 `Local\<管道名>.stop` 请求它停止并等待数秒，
仍未退出再将其结束。**租约被占着却没有管道**（对方正在启动或正在停止）与**管道实例已被占满**
（对方正在服务别的客户端）都仍然返回 4。若这两种情形返回 6，调用方会去结束一个健康的、
或正在优雅收尾的实例。占用者的进程号写在日志目录下的 `serve.pid`；`--pipe` 指定了自定义管道名时写的是
`serve.<管道名>.pid`，而 `serve.pid` 只在迁移、崩溃恢复与管道服务全部就绪之后才写下、
停止时第一个删除。详见 contracts/error-codes.md。

**`ERR_IDEMPOTENCY_CONFLICT` 多了一种 `details.reason`。** 幂等表按 24 小时清理，此后同一个
`request_id` 的迟到重放既查不到幂等行、又会撞上 `run_revisions.request_id` /
`candidate_reviews.request_id` 的 UNIQUE 约束，原本兜底成 `ERR_INTERNAL`。现在返回
`ERR_IDEMPOTENCY_CONFLICT`，`details = {conflict: "idempotency", request_id, reason:
"RESPONSE_EXPIRED"}`，`field = "request_id"`，客户端应换用新的 `request_id` 重发。
**没有新增错误码**，只多了 `details.reason` 这一个可选取值。

**`ERR_BAD_REQUEST` 多了一种来源。** 所选网卡在开始抓包时已经不在设备列表里（用户中途打开
加速器 / VPN、换了 Wi-Fi、重新拿到 IP）时，`StartCapture` 返回
`ERR_BAD_REQUEST`、`field = "adapter_id"`、`retryable = true`、`details.adapter_id` 为原来
那张网卡。此前它被翻译成 `ERR_NPCAP_MISSING`（"请重装 Npcap"），既误导用户，又让控制器按
30 秒退避重试。现在按就绪等待处理。

四项分别由以下用例保证：
`tests/Collector.UnitTests/MutationTests.cs`
（`UndoRevision_CannotUndoTheCreateRevision` 断言 `ErrorCodes.UndoNotAllowed`）、
`tests/Collector.IntegrationTests/LifecycleProcessTests.cs`
（`APipeHeldBySomethingThatNeverAnswersExitsWithItsOwnCode`）、
`tests/Collector.UnitTests/IdempotencyPruneTests.cs`
（`AReplayAfterThePruneIsAContractConflictRatherThanAnInternalError`）、
`tests/Collector.UnitTests/NpcapPacketTests.cs`
（`AVanishedAdapterIsABadRequestAboutTheAdapter_NotAMissingNpcap` 与
`TranslateKeepsTheVanishedAdapterRefusalIntact`）。

## 2026-09-08 — `CorrectRun.changes` 新增 `pending_review`（第 21 条）

`$defs/CorrectRunRequest.changes` 新增可选 `pending_review`，只接受 `false`：确认一条待复核记录。
此前桌面端"确认复核"按钮发送 `{pending_review: false}`，Collector 因字段未声明返回
`ERR_BAD_REQUEST`；即使声明，纯确认也会落入 `ERR_NO_CHANGES`。现在只带 `pending_review: false`
的更正是合法的（确认本身就是改动，会写入一条 `CORRECT` 修订并在 `changes_json` 里记录
`pending_review: true -> false`）；记录不处于待复核状态时仍返回 `ERR_NO_CHANGES`；
`pending_review: true` 返回 `ERR_BAD_REQUEST`。

## 2026-09-08 — 诊断报告不再覆盖不是自己生成的文件；新增 `ERR_ALREADY_RUNNING`（第 20 条）

`$defs/ExportDiagnosticsReportRequest` 新增可选 `overwrite`（布尔，默认 `false`）。
此前该导出无条件以 `overwrite: true` 落盘，因此 `ExportDiagnosticsReport
{target_path: "D:\论文.docx"}` 会直接覆盖该文件，而这只需文件对话框中的一次误操作。
现在只有**本程序自己生成的文件名** `diag_<yyyyMMdd_HHmm>.json` 会被就地替换：一份报告
本身就是一次新的观测，同一分钟内导出两次会落到同一个文件名上，拒绝第二次没有意义。
其余目标文件已存在时返回 `ERR_EXPORT_FAILED`，除非请求里显式带上 `overwrite: true`。
这与 `ExportCsv` / `ExportJson` / `BackupDatabase` 的 `overwrite` 语义一致。
旧客户端不受影响，不传该字段即为默认的"拒绝覆盖"。

`target_path` 的说明同步更正。2026-09-07 已经放开"必须位于用户配置目录之内"的限制，
该行文字此前漏改。

`$defs/ErrorPayload/properties/code` 新增 `ERR_ALREADY_RUNNING`：本机已有一个
Collector 在服务同一条管道时，新进程拒绝启动。它**不经由 IPC 返回**，只出现在
`--serve` 的 stderr 与本机日志里，但错误码枚举是规范来源，因此一并声明。
进程退出码为 4，与表示本机数据异常的 3 区分开。4 是正常结果，
调用方应当连接正在运行的那一个实例。详见 contracts/error-codes.md。

## 2026-09-08 — 抓包"在跑却什么都没记"的可诊断字段（第 19 条）

`$defs/CaptureStatus` 新增可选字段 `raw_packets_observed`、`preexisting_connections`、
`silent_reason` 与 `ingress` 对象（`dropped_no_stream`、`dropped_no_syn`、
`expired_streams`、`unconfirmed_tuples`、`stream_resets`、`adapter_dropped`）；
`$defs/CaptureAdapter` 新增可选 `preference_stale`。全部为附加，旧客户端不受影响。

起因：一次整晚的会话显示 `RUNNING`、档案已匹配、`0 次解析失败、没有有效事件`，
却没有产生任何记录。中途接入（本软件在游戏登录之后才开始监听）会让每一个报文在流重组阶段被
丢弃，`packets_observed` 与 `decode_errors` 因此恒为 0，界面上看不出异常。
`raw_packets_observed` 是网卡这一层的原始计数，用于区分"网卡上没有流量"与
"流量都被丢在重组阶段"。`ingress.*` 给出每一条丢弃路径的计数。

`silent_reason` 取 `NONE` / `MIDSTREAM` / `NO_PACKETS_ON_ADAPTER` / `NO_STREAM_OWNERSHIP`，
`hint` 同时给出对应的中文操作建议。`midstream_suspected` 语义不变，等价于
`silent_reason == "MIDSTREAM"`，保留给既有客户端。

`packets_dropped` 的含义扩展为"有界队列溢出 **或** Npcap 报告的驱动/网卡丢包"，
少量驱动丢包不再中止抓包，只把本次运行标记为 `DEGRADED`。

`preference_stale` 用于加速器/VPN 场景：记住的网卡已经不承载游戏流量而另一张承载时，
推荐会切换到承载流量的那一张，并把记住的那张标记为 `preference_stale`，供界面说明原因。

## 2026-09-08 — 未声明的 opcode 不再计为解析失败（第 18 条）

`$defs/CaptureStatus` 新增可选 `ignored_count`：档案没有声明的 `(direction, opcode)`
现在只计数，**不再**进入 `parse_fail_count`、`recent_parser_errors` 与 `parser_errors` 表。
国服档案只声明弹窗与换区两条消息，客户端每分钟发来的几百种其他报文原本全部被记成
`E_UNKNOWN_OPCODE`。诊断页因此在链路完全健康时显示"解析成功率 0.0%、4298 次失败"，
真正的拒绝（声明消息的长度、偏移、约束错误）被淹没。`parse_fail_count` 的含义收窄为
"声明消息被拒绝的次数"；`parse_ok_count`、`duplicate_count` 不变。桌面端把缺失的
`ignored_count` 渲染成 `—`。`E_UNKNOWN_OPCODE` 保留在 `ParserErrorEntry.code` 枚举里，
供已持久化的旧行与样本重放工具使用。

## 2026-09-07 — 允许选择任意可写本地导出目录

`ExportCsv`、`ExportJson`、`BackupDatabase`、`ExportDiagnosticsReport` 与
`ExportCandidateEvidence` 的 `target_path` 不再限于 `%USERPROFILE%` / `%LOCALAPPDATA%`。
支持用户选择的其他本地盘符目录；继续拒绝 UNC、网络映射盘、设备路径、备用数据流及最终落到
网络位置的链接。覆盖和写入失败语义不变，错误码仍为 `ERR_EXPORT_FAILED`，消息格式无变化。
本条替代下文历史条目中的个人目录限制。

## 2026-09-07 — 采样分段与簇成员入账规则

排本窗口上限从 15 分钟改为 2 小时；每条 finder 组报文（`FINDER_STATE_NOTIFICATION`）或
`FINDER_ACTION` 之后立即把当前分段写入账本并开始新分段，行格式不变。
`zone_load` 组的成员观测不再逐条入账：只在簇成立时写入窗口内成员各一行，簇存续期间新出现的
opcode 追加一行。契约字段无变化。

## 2026-09-06 — 排本窗口采样

`CandidateObservation` 增加必填整数 `occurrences`（≥ 1）。普通观测恒为 1；
新增假设名 `QUEUE_WINDOW_SAMPLE`（`group_name = queue_window`）的行把排队登记到下一次进本簇
之间同一 (方向, opcode, 长度) 的全部报文合并为一行：`t_ms / observed_at_utc` 为首次出现，
`payload_hash12` 为首个报文摘要，`payload_hex` 恒 null（采样不走研究白名单）。
迁移 0006 加列，默认 1。证据导出随行携带该字段；`derive_fields.py` 忽略未知键，不受影响。

候选档案 `cn.2026.08.05.candidate` 的 `QUEUE_CANCELLATION` 改名 `FINDER_ACTION`
（取消与确认进入共用），`FINDER_STATE_NOTIFICATION` 语义改为操作后的状态更新；
旧观测行保留旧名，桌面端把两者都归为“副本查找器操作”。

## 2026-09-06 — 候选假设清单与自动跟随默认值

`CaptureStatus` 增加 `candidate_hypotheses`：当前客户端匹配到的候选档案所声明的假设
（`$defs/CandidateHypothesis`：`profile_id / name / label / opcode(0x 四位) / direction(C2S|S2C) /
group / expected_length / research_eligible`），仅供桌面端按用途、用中文名显示研究白名单，
不影响匹配、资格判定或证据。游戏未运行且目录里恰有一份候选档案时也会列出；无匹配为空数组。
档案格式 `hypotheses[].label` 为可选显示名。

`CaptureSettings.follow_game` 未写入时的默认值从 `false` 改为 **`true`**：抓包必须先于登录，
默认让 Collector 随游戏进程出现自动开始。旧键 `capture.autostart` 只有显式 `true` 才被当作意图。
自动开始被拒绝后按 30 秒退避重试，不再每秒刷新 `last_error_*`。
`hint` 文案改为面向用户的恢复说明；字段语义不变。

## 2026-09-05 — MRR-PASSIVE-VALIDATION 4.3

`UpdateCaptureSettings / CaptureSettings` 增加 `research_payload_opcodes` 字符串数组，
默认空、最多 32 项，规范输出 0x 加四位小写十六进制。null、重复、未知、混淆、
长度上界超过 256 或未开启候选验证时加入非空白名单均返回 ERR_BAD_REQUEST，更新不落盘。
清空立即停止后续负载保存；仅关闭验证会保留历史证据和白名单配置。

普通观测查询与实时事件不携带负载。专用导出每项附加可空 `payload_hex`；文件头
`contains_raw_payload` 和 `research_payload_opcodes` 来自同一快照内实际保存的负载，
所以关闭研究后导出旧证据仍明确标记。迁移 0005 的列约束再次限制长度和十六进制格式。
隐私例外先于代码写入 docs/privacy-boundary.md §5.1。

## 2026-09-05 — MRR-PASSIVE-VALIDATION 4.2

新增 `QueryCandidateObservations`（会话/UTC 范围过滤，倒序分页，每页最多 200）、
`ReviewCandidateObservation`（CORRECT/WRONG/UNSURE，备注最多 2000 字，request_id 幂等并追加历史）
和 `ExportCandidateEvidence`（可选本地 target_path，返回 JSON 路径、SHA256 与 sidecar 路径）。
账本独立保留最多 20000 行 / 30 天，清理时关联核对历史一并清理；重复核对请求返回原结果，
以不同内容复用 request_id 返回 ERR_IDEMPOTENCY_CONFLICT。缺失或过期观测返回
`ERR_CANDIDATE_OBSERVATION_NOT_FOUND`；路径越界或覆盖已有证据返回 ERR_EXPORT_FAILED。

`CaptureStatus` 附加 `candidate_validation_enabled / candidate_profile_id / candidate_observation_count`
（计数为当前保留的全部会话观测）。新事件 `CandidateObserved` 的 kind 为 `candidate_observed`，
只携带 name/group/t_ms 和观测/会话 UUID；不会发出 run 或 stats_invalidated 事件。
证据导出格式 `MentorRecorder.CandidateEvidence` v1，带 CANDIDATE 状态及原始负载声明。

## 2026-09-05 — MRR-PASSIVE-VALIDATION 4.1

`UpdateCaptureSettings` 和 `CaptureSettings` 增加可选布尔 `candidate_validation_enabled`，
默认 false。开启仅允许独立候选观测，正式解析保持 fail-closed；普通会话运行中启用返回
`ERR_CAPTURE_ALREADY_RUNNING`，须先停止。关闭立即停止候选观测，恢复正式选档需重启捕获。

`protocol_version` 仍然是 **1**。本文件记录的每一条都是**附加性（additive）**的：
把契约改成描述两端**已经实现**的传输格式，而不是要求任何一端改变已发出的字节。
唯一的例外是 `ERR_IDEMPOTENCY_CONFLICT`（第 12 条）。该情形此前被错误地归入
`ERR_BAD_REQUEST`，现在有了专用错误码。

## 2026-09-05 — 导随心得 / run reflections（MRR-REFLECTIONS）

`protocol_version` 仍然是 **1**，全部是**附加性**的：新增两条消息、三个 `$defs`、
`$defs/Run` 的一个可选属性与 `$defs/RunFilter` 的一个可选过滤位。既有字段的名字、
类型与语义都没有变，旧客户端不改一行也能继续工作。**没有新增错误码**：
「记录不存在」沿用 `ERR_NOT_FOUND`，参数问题沿用 `ERR_BAD_REQUEST`。

对应实现：`migrations/0003_run_reflections.sql`（schema 版本 3）、
`src/Collector/Storage/Repositories/RunReflectionRepository.cs`、
`src/Collector/Ipc/ReflectionHandlers.cs`、`src/Collector/Export/RunExporter.cs`。
由 `tests/Collector.IntegrationTests/{ContractSchemaTests,ContractRequestSampleTests,ReflectionIpcTests}.cs`
与 `tests/Collector.UnitTests/ReflectionTests.cs` 持续强制。

18. **新增 `$defs/ReflectionMood`**（`good` / `ok` / `bad`）。小写，因为它是用户在界面上
    挑选的取值，而不是从报文里判定出来的领域枚举（与 `trend_granularity` 同一条理由）。
19. **新增 `$defs/RunReflection`**（`{mood, text, created_at_utc, updated_at_utc}`，
    `text` 长度 1–2000）与 **`$defs/ReflectionEntry`**（`{run, reflection}`）。
20. **`$defs/Run` 新增可选 `reflection`**（`RunReflection` 或 `null`，**不进 `required`**）。
    每一处序列化 Run 的地方都会带上它：`QueryRuns.items`、`GetCurrentRun.run`、
    `MutationResult.run`、`LiveEvent.run` 与 JSON 导出；没有心得时是 `null`。
21. **`$defs/RunFilter` 新增可选 `with_reflection`**（bool，默认 `false`）：只保留有心得的记录。
    与 `include_deleted` 一样，它对统计口径没有影响。
22. **新增消息 `SetRunReflection`**（`$defs/SetRunReflectionRequest` →
    `Responses/SetRunReflection`）：写入、替换或清空一条记录的心得。
    - 没有 `reason`，也没有 `expected_revision`。心得是用户自行记录的内容，不是对观测事实的
      更正，因此**不递增 `revision`、不写 `run_revisions`**，存放在独立的 `run_reflections` 表里。
    - `text` 由 Collector `Trim()`。trim 后为空表示**删除**这条心得，应答的 `reflection` 为 `null`。
    - 记录不存在 → `ERR_NOT_FOUND`；**软删除的记录仍可写入心得**。
    - 按 `request_id` 幂等（与其它变更消息同一张 `ipc_idempotency` 表、同一套指纹规则）。
    - 写入成功后发布 `stats_invalidated`（`message = "reflection_changed"`）与
      `run_updated`（携带包含 `reflection` 的 run）两个实时事件。
23. **新增消息 `GetReflectionSummary`**（`$defs/GetReflectionSummaryRequest` →
    `Responses/GetReflectionSummary`）：返回 `{reflection_count, pending_completed_count,
    recent, next_pending}`。`recent` 按 `reflection.updated_at_utc` 倒序、排除软删除；
    `next_pending` 是按 `matched_at_utc` 倒序的第一条"已通关但还没写心得"的记录，
    即界面上「补录心得」的目标；没有时为 `null`。

## 2026-09-04 — 与实现对齐（MRR-CONTRACT-ALIGN）

对齐依据：C# 端 `src/Collector/Ipc/{Wire,IpcEnvelope,FrameCodec,LiveEventBus}.cs`、
`src/Collector/Ipc/MessageDispatcher.cs`、`src/Collector/Export/BackupService.cs`；
C++ 端 `src/Desktop/cpp/{IpcFraming.h,IpcClient.cpp,IBackend.cpp}`。
由 `tests/Collector.IntegrationTests/ContractSchemaTests.cs` 与
`tests/Collector.IntegrationTests/ContractRequestSampleTests.cs` 持续强制。

1. **单帧上限 8 MiB → 4 MiB。** 契约描述文字里的 8388608 与两端实现
   （`FrameCodec.MaxFrameBytes`、`kMaxFrameBytes`）都不一致；两端一直是 4 MiB。
2. **根 `oneOf` → `anyOf`。** 四种信封形状本来就互相包含：一个 `message_type = "Error"`
   的失败信封同时是 `ResponseEnvelope` 与 `ErrorEnvelope`，`oneOf` 会因为匹配到两个分支
   而判定失败。四个分支都保留 `additionalProperties: false`，"拒绝未声明字段"的能力未被削弱。
3. **`ResponseEnvelope` 声明 `ok`（bool，必填）与 `error`（`$defs/ErrorPayload`）。**
   并加上 `if ok === false then required: [error]`。
4. **`EventEnvelope` 声明 `ok`（必填，const `true`）。**
5. **`ErrorEnvelope` 声明 `ok`（const `false`）与 `error`，并把两者列为必填。**
   `error` 与 `payload` 是同一对象的两份拷贝，见 docs/architecture.md §3.2。
6. **`$defs/Run` 新增 `pending_review`（bool，必填）与 `note`（string|null）。**
   对应 schema v2 的两列；`Wire.Run` 一直在写它们。
7. **`$defs/LiveEvent` 新增 `kind`（枚举，必填）**，取值
   `run_state_changed` / `run_created` / `run_updated` / `stats_invalidated` /
   `collector_status`，并把 `sequence` 列为必填。
   `event_type` 枚举**未改动**：本实现发出的五个值（`StateChanged`、`RunStarted`、
   `RunUpdated`、`CaptureStatusChanged`、`DiagnosticsMessage`）本来就都在枚举里。
   缺少的不是分类，而是粒度。`stats_invalidated` 归入 `DiagnosticsMessage`，由 `kind` 区分。
8. **`CreateManualRunRequest` 新增 `note`（string|null，≤1000）。**
9. **`CorrectRunRequest.changes` 新增 `note`。** 与 `RunFields.Correctable` 一致。
10. **`BackupDatabaseRequest.target_path` 改为可选**（可省略或为 `null`）：
    省略时写入数据库旁的托管备份目录，文件名 `mentor_<yyyyMMdd_HHmmss>.db`。
11. **`Responses/BackupDatabase` 新增 `pruned_count`**（integer ≥ 0）：
    保留策略删掉的旧备份数量，`BackupService` 一直在返回它。
12. **`$defs/CollectorStatus` 新增四个可选字段** `game`、`npcap`、`oodle_mode`、
    `reads_game_executable`，对应 `src/Collector/Capture/CaptureWire.StatusExtras`
    为首启与诊断页补充的事实。`game` 与 `npcap` 两个子对象的内部结构由抓包层拥有，
    此处**故意保持开放**（`additionalProperties: true`），待抓包层稳定后再逐字段声明。
    在此之前，它们不受"拒绝未声明字段"保护。
13. **新增错误码 `ERR_IDEMPOTENCY_CONFLICT`**（同一 `request_id` 配不同请求内容）。
    此前该情形返回 `ERR_BAD_REQUEST` + `details.conflict = "idempotency"`；
    `details.conflict` 依旧保留，客户端可以继续按老方式识别。

## 2026-09-04 — 补齐诊断与趋势的四个缺口（MRR-IPC-GAPS）

`protocol_version` 仍然是 **1**，四条全部是**附加性**的：新增可选字段与一条新消息，
既有字段的名字、类型与语义都没有变，旧客户端不改一行也能继续工作。

补齐依据：`src/Collector/Capture/{CaptureDiagnostics,CaptureWire}.cs`、
`src/Collector/Protocol/Parsing/{ParserError,ProfileMessageParser}.cs`、
`src/Collector/Storage/Repositories/StatisticsRepository.cs`、
`src/Collector/Export/DiagnosticsReportExport.cs`。
由 `tests/Collector.IntegrationTests/{ContractSchemaTests,ContractRequestSampleTests,StatisticsTrendTests}.cs`
与 `tests/Desktop.Tests/IpcIntegrationTests.cpp` 持续强制。

14. **`$defs/CaptureStatus` 新增十个可选计数字段**：`connection_count`、
    `messages_decoded`、`decode_errors`、`parse_ok_count`、`parse_fail_count`、
    `duplicate_count`、`message_rate_per_second`、`uptime_ms`、
    `last_valid_event_at_utc`、`recent_parser_errors`。
    这些数字 `CaptureDiagnosticsSnapshot` 一直在测量，此前只出现在导出的脱敏报告里，
    而诊断页要求实时可见（docs/capture-diagnostics.md §5.1）。
    **全部可选**：客户端必须把"字段缺失"渲染成 `—`（未测量），
    不得替 Collector 补一个并未收到的 `0`。
15. **新增 `$defs/ParserErrorEntry`**，即 `recent_parser_errors[]` 的元素：
    `{at_utc, code, opcode, direction, message}`。上限 20 条（解析器自身保留 100 条环形缓冲）。
    `opcode` 是定宽十六进制字符串（`0xNNNN`），`direction` 取 `S2C` / `C2S` / `NONE`，
    `message` 是解析器写出的短句，**永不包含任何报文字节**，
    由 `tests/Collector.UnitTests/CaptureDiagnosticsTests.cs` 逐条正则断言。
16. **新增消息 `ExportDiagnosticsReport`**（`$defs/ExportDiagnosticsReportRequest` →
    `Responses/ExportDiagnosticsReport`）：把 §9 的脱敏诊断报告写成本地 JSON 文件，
    返回 `{target_path, byte_count, completed_at_utc}`。
    `target_path` 可省略（写入 `<db 目录>/diagnostics/diag_<yyyyMMdd_HHmm>.json`）；
    给定路径必须落在 `%USERPROFILE%` 或 `%LOCALAPPDATA%` 之内，否则 `ERR_EXPORT_FAILED`
    （与 `ExportCsv` / `BackupDatabase` 同一条 `ExportPaths` 规则）。
    此前桌面端通过 `QProcess` 调用 Collector 的 `--capture-doctor --json` 获取这份报告，
    该子进程通路已被本消息取代。
17. **`$defs/DashboardStats` 新增可选 `trend`**（`$defs/TrendSeries`），
    `$defs/StatsRequest` 新增可选 `trend_granularity`（`day` / `week` / `month`，默认 `day`）。
    趋势由 Collector 在 SQL 里聚合，桶按 **UTC** 的 `matched_at_utc` 划分、只数 `COMPLETED`、
    排除软删除，空桶以 `completed_count = 0` 显式出现（口径见
    docs/statistics-definitions.md §12.1）。桌面端只负责把 `start_utc` **按本地时区显示**，
    不再自行使用 `QueryRuns(page_size = 200)` 分桶，该做法在记录超过 200 条时会静默截断。
18. **`$defs/DungeonStatsRow` 的聚合口径与 `content_id` 语义**（描述性变更，字段不变）。
    仅按区域识别的记录，当该区域在副本表里只对应一个副本时，归入该副本的行并回报其 `content_id`
    （此前独立成行且 `content_id: null`，同一副本因此出现两行）；区域对应多个副本时保持原样。
    `$defs/RunFilter.content_id` 相应地同时命中 `content_id` 为 NULL 而 `territory_id` 唯一对应该副本的记录，
    使统计行与点进去的历史列表一致（docs/statistics-definitions.md §10）。

---

## 勘误 / Errata —— dc28a27..6d26de2 的四条提交信息与实际内容不符

这四条提交已经推送，重写历史的代价高于收益，因此用本节记录**它们实际改了什么**。
记在契约 changelog 中，是因为其中 `6d26de2` 确实改动了 `contracts/ipc-v1.schema.json`（+41 行），
而提交信息对此只字未提，据此追溯字段进入契约的时间会得到错误结论。
`protocol_version` 仍然是 **1**。本节不改变任何契约，只更正记录。

| 提交 | 提交信息声称 | 实际内容 |
|---|---|---|
| `a115a38` | “Add guidance record management functionality” | 与导随记录管理**无关**。实际是 Oodle 签名查找器（`tools/oodle-signature-finder/find_signatures.py`，Python 约 855 行）、签名档案加载与运行时（`src/Collector/Capture/OodleSignature*.cs`）与 capture trace 三件套。**无新表、无 migration 0004、无 `data/` 改动、无契约改动、无一行 SQL。** |
| `ff716bf` | “Gate live capture on game identity and track Oodle decode failures” | 身份门禁只加在**取证 / 验证**通路（`CaptureValidationController`）；`CaptureController.StartCore`——也就是真正的“live capture”——**没有任何身份检查**。Oodle 解码失败的追踪确实存在，但靠匹配 Machina 的英文 Trace 文本。 |
| `f9a7b81` | “Stabilize capture integration tests and completed-run handling” | **未改动任何生产代码**，纯测试改动；“completed-run handling”没有对应的行为变更。 |
| `6d26de2` | “Improve MentorRecorder verification and packaging workflow” | **未改动 `scripts/` 下任何验证或打包脚本**。实际内容是整个 capture-validation 子系统：IPC（`StartCaptureValidation` / `StopCaptureValidation` / `GetCaptureValidationStatus` / `AddCaptureValidationMarker` 四条消息与相应 `$defs`）+ 后端 + Qt 前端 + 契约。 |

结论：四条中只有 `6d26de2`
改动了 `contracts/`，即上表第四行的四条 capture-validation 消息，其余三条对契约没有改动。后续提交恢复 `docs/git-workflow` 要求的 conventional commits
（`feat:` / `fix:` / …），并保证提交信息描述的是实际改动。
