# IPC 错误码 / IPC Error Codes (protocol_version = 1)

本文件是错误码的**规范来源**。`contracts/ipc-v1.schema.json` 中
`$defs/ErrorPayload/properties/code` 的枚举必须与本表逐字一致。

错误响应的信封如下。`error` 与 `payload` 是同一个对象的两份拷贝，
分别对应 Desktop 客户端的 `ok` 分支与 `message_type == "Error"` 分支。
`message_type` 在能识别出请求类型时回填原类型，否则填 `"Error"`。

```json
{
  "protocol_version": 1,
  "request_id": "6f8f4c7e-2a71-4f0e-9b6e-0f2a5f9f9f11",
  "message_type": "CorrectRun",
  "ok": false,
  "error": {
    "code": "ERR_REVISION_CONFLICT",
    "message": "这条记录已在别处被修改，请刷新后重试。",
    "details": { "run_id": "…", "current_revision": 4, "expected_revision": 3 },
    "field": null,
    "retryable": false
  },
  "payload": {
    "code": "ERR_REVISION_CONFLICT",
    "message": "这条记录已在别处被修改，请刷新后重试。",
    "details": { "run_id": "…", "current_revision": 4, "expected_revision": 3 },
    "field": null,
    "retryable": false
  }
}
```

约定：

- `message` 默认使用简体中文，面向最终用户；`code` 面向程序。
- `message` 出自采集服务的文字目录时，错误对象另带 `message_ref`：同一句话的目录键与参数（`$defs/TextRef`，见 [collector-texts.md](collector-texts.md)），桌面端据此以界面语言显示。`message` 与此前逐字相同，供不认识目录的旧版桌面端显示；没有 `message_ref` 的错误照常显示 `message`。
- 拒绝启动时写入标准错误的说明同理：最后一行仍为 `ERR_XXX: <中文说明>`，说明出自目录时前一行为 `MR-TEXT <TextRef JSON>`（collector-texts.md §2.2）。
- `details` 只包含结构化、非敏感的上下文，**永远不包含原始报文负载**。
- `retryable = true` 表示同一 `request_id` 原样重发是安全且可能成功的。
- 所有可变更消息（`CreateManualRun` / `CorrectRun` / `SoftDeleteRun` /
  `RestoreRun` / `UndoRevision` / `BatchMutateRuns` / `UpdateAchievementBaseline` /
  `CreateCharacterProfile` / `UpdateCharacterProfile` / `DeleteCharacterProfile` / `ResolveCharacterIdentity` /
  `SetRunReflection` / `CommitRunImport`）按 `request_id` 幂等。
  `BatchMutateRuns` 的 `move_region` 在预览之后目标基数已变时以 `ERR_REVISION_CONFLICT` 拒绝，记录不合条件
  （自动记录、已删除、来源区服不一，或目标区服已有相同记录）时以 `ERR_BAD_REQUEST` 拒绝；`move_region` 与
  `PreviewRunRegionMigration` 点名的目标档案不存在时以 `ERR_NOT_FOUND`（`field = "profile_id"`）拒绝，属于另一区服时以
  `ERR_BAD_REQUEST`（`field = "profile_id"`）拒绝；区服修订的 `UndoRevision`
  以 `ERR_UNDO_NOT_ALLOWED` 拒绝。`CorrectRun.changes.region_assignment`（逐条更正已结束自动记录的区服）的拒绝与之对应：
  采集仍在跟随该记录，或记录不是已结束、未删除、非历史导入的自动记录时以 `ERR_BAD_REQUEST`（`mutation.automatic_region.needs_finished`，
  `field = "region_assignment"`）拒绝，同一请求又改副本时同样（`mutation.automatic_region.duty_separate`）；目标区服与原区服相同或不是
  国服、繁中服、国际服时以 `ERR_BAD_REQUEST`（`history.region.different_target`，`field = "region"`）拒绝；目标档案不存在、
  属于另一区服、与目标区服已有记录重复、`expected_baseline` 已变、`baseline_overlap` 超出范围时的错误码与 `move_region` 相同（见下表）；
  撤销这条修订以 `ERR_UNDO_NOT_ALLOWED`（`mutation.undo.automatic_region`）拒绝。`ResolveCharacterIdentity` 的登记确认在该角色已不是这个档案的登记对象时
  以 `ERR_BAD_REQUEST`（`message_ref` 为 `identity.registration_moved`）拒绝。
  重放已应用的请求返回原结果，不再次变更，也不报错；应答带 `idempotent_replay` 字段的置为 `true`，
  `CommitRunImport` 的导入回执置 `replayed = true`。
  仅当**同一个 `request_id` 配上不同的请求内容**时才拒绝，错误码为
  `ERR_IDEMPOTENCY_CONFLICT`（见下表）。
- 并非每个请求都会得到应答。分帧错误答复一次后关闭连接。同一连接上已受理而尚未完成的延迟应答类请求
  （`SynthesizeSpeech` / `CheckDatabaseIntegrity` / `CheckUpdateNow` / `PreviewRunImport` / `CommitRunImport` /
  `ExportCsv` / `ExportJson` / `BackupDatabase` / `ExportDiagnosticsReport` / `ExportCandidateEvidence` / `DutyCommunity`
  等，完整列表见 [docs/architecture.md](../docs/architecture.md) §3.3）最多占 16 个名额。尚未应答的 `CheckUpdateNow`
  无论几条只占一个名额，尚未应答的整文件任务（两种导出、数据库备份、诊断报告与候选证据导出）合计也只占一个，
  这两组各自另以 16 条为限；整文件任务在整个采集服务内逐个执行，跨连接也不并行。`DutyCommunity`、带 `selection_id` 的
  `BatchMutateRuns` 与带 `selection_id` 的 `PreviewRunRegionMigration` 也各自合占一个名额，并各有组内上限（8、2、1）：
  超出组内上限的一条当即答可重试的 `ERR_DB_BUSY`（目录键 `ipc.same_kind_busy`），连接保持。
  名额用尽（或前两组超出组内上限）时，再到达的一条不被处理，Collector 立即关闭连接，不发送错误信封，
  尚未写出的应答一并丢弃，已受理的请求仍执行到底（[docs/architecture.md](../docs/architecture.md) §3.3）。
  客户端应把连接断开视为全部未完成请求的失败，变更类请求重连后以原 `request_id` 重发，以得到确定结果。

`ReviewCandidateObservation` 同样按 `request_id` 幂等。其响应按候选契约仅返回
`observation_id / review_verdict / reviewed_at_utc` 三项，重放时返回原结果，
不额外添加 `idempotent_replay` 字段。候选核对不会创建正式记录、修订或统计失效事件。

## 错误码表

| Code | 触发条件 | 典型消息类型 | retryable | 客户端应有的处理 |
|---|---|---|---|---|
| `ERR_PROTOCOL_VERSION` | 请求信封的 `protocol_version` 不是 1，或帧无法按 4 字节长度前缀解析 | 任意 | false | 提示版本不匹配，停止使用该连接；Desktop 应提示重新安装以使两个进程版本一致 |
| `ERR_BAD_REQUEST` | JSON 结构不合法（包括信封或载荷中同一对象内字段名重复）、缺少必填字段、字段类型错误、出现契约未声明的字段、`page_size > 200`、时间戳不是带毫秒的 UTC ISO-8601 等；**以及**所选网卡在开始抓包时已不在 Npcap 设备列表中（例如用户中途启用加速器 / VPN、切换 Wi-Fi 或重新获取 IP）；**以及** `StartCapture.process_id` 不是当前锁定的客户端；**以及** `CorrectRun` 会使一条自动记录变为「结果未知、没有结束时间且不在待复核中」（修正前已是这一形态的进行中记录除外）；**以及** `PreviewRunImport` 的 `file_path` 不是完整的本地路径、指向网络共享或设备路径、或无法确认位于本机磁盘（`field = "file_path"`）；**以及** `PreviewRunImport` 的预览超出容量，包括分页预览的全批候选超过 3 MiB（`field = "rows"`）；**以及** `StageHistorySelection` 的分块与选择集不符：重发的分块与已接受的同号分块内容不同、分块序号跳号或选择集已封口后再追加、记录编号未按升序排列，或末块到达时全部目标的摘要与 `selection_id` 不一致（`field = "runs"`）；**以及** `CorrectRun` 带 `changes.region_assignment` 时：采集仍在跟随该记录、或记录不是已结束且未删除的非历史导入自动记录（`mutation.automatic_region.needs_finished`，`field = "region_assignment"`），同一请求又改副本（`mutation.automatic_region.duty_separate`，`field = "region_assignment"`），目标区服与原区服相同或不是具名区服（`history.region.different_target`，`field = "region"`），目标档案属于另一区服（`profile.region_mismatch`，`field = "profile_id"`），与目标档案或未分配记录重复（`history.region.duplicate`，`field = "runs"`，`details` 给出 `run_id` 与 `matching_run_id`），`baseline_overlap` 超出 0 至 min(该场计入进度的通关数, 目标基数)（`history.region.invalid_overlap`）或扣减后基数与已记录完成的合计超出上限（`baseline.total_too_large`，两者 `field = "baseline_overlap"`） | 任意；网卡与 `process_id` 情形仅出现在 `StartCapture` | 一般为 false；网卡情形为 **true** | 视为编程错误；`payload.field` 指出出错字段路径。网卡情形下 `field = "adapter_id"`，`details.adapter_id` 为原网卡；客户端应重新选择网卡后按秒重试。该错误不表示 Npcap 未安装。`process_id` 情形下 `field = "process_id"`：改变记录对象须用 `SelectGameProcess`。`CorrectRun` 情形下 `field = "ended_at_utc"`：须填写结束时间或选择实际结果（见 `docs/manual-correction.md` §7） |
| `ERR_NOT_FOUND` | `run_id` 不存在（含从未创建过的 UUID）；**以及**请求点名的角色档案 `profile_id` 不存在（目录键 `profile.not_found`，`field = "profile_id"`）；**以及**请求点名的角色 `identity_id` 不存在（目录键 `identity.not_found`）；**以及**请求点名的历史勾选集 `selection_id` 已不存在（`field = "selection_id"`）：选择集只保存在本次采集服务进程的内存中，空闲 15 分钟后过期，每种最多保留 4 个、超出时丢弃最久未用的一个，`release` 后即删除；暂存时首块以外的分块找不到其选择集同属此类；**以及**按明确的 `run_id` 集合导出时，其中有记录已不存在或已不符合导出条件（目录键 `export.selection_changed`，`details` 给出 `requested_count` 与 `matched_count`，整项导出不写文件） | 记录：`CorrectRun` `SoftDeleteRun` `RestoreRun` `GetRunRevisions` `SetRunReflection`；档案：`UpdateCharacterProfile` `DeleteCharacterProfile` `ResolveCharacterIdentity`（`BIND` 的目标档案） `CreateManualRun` `CommitRunImport` `UpdateAchievementBaseline` `BatchMutateRuns`（`assign_profile`、`move_region`） `PreviewRunRegionMigration` `CorrectRun`（`region_assignment`）；角色：`ResolveCharacterIdentity` `CreateCharacterProfile`（`identity_id`）；勾选集：`QueryHistorySelection`（翻页） `StageHistorySelection` `BatchMutateRuns` `PreviewRunRegionMigration` `ExportCsv` `ExportJson`（均为带 `selection_id` 的形态）；导出集合变化：`ExportCsv` `ExportJson` | false | 刷新列表；档案或角色不存在时刷新档案与角色列表后重新选择；勾选集不存在时重新勾选或重新暂存后以新的 `selection_id` 发出。已执行过的带 `selection_id` 的 `BatchMutateRuns` 以原 `request_id` 重试时先按回执重放，不因选择集过期而被拒绝 |
| `ERR_CANDIDATE_OBSERVATION_NOT_FOUND` | 候选观测不存在或已按容量/保留期清理 | `ReviewCandidateObservation` | false | 刷新对照核对列表 |
| `ERR_REASON_REQUIRED` | 需要理由的操作未提供非空 `reason` | `CreateManualRun` `CorrectRun` `SoftDeleteRun` `RestoreRun` `UndoRevision` `BatchMutateRuns` `UpdateAchievementBaseline` | false | 在 UI 中强制填写理由后重试（新 `request_id`） |
| `ERR_TIME_ORDER` | 时间顺序非法：`matched_at > entered_at`、`entered_at > ended_at`，或两者均非空时 `matched_at > ended_at`（没有进本时间时由这一条约束；`field = "matched_at_utc"`）。按变更后的整行校验，因此已有的时间也可能触发 | `CreateManualRun` `CorrectRun` `UndoRevision`；`PreviewRunImport` 与 `CommitRunImport` 按同一规则把违反的行判为无效行 | false | 在对话框内高亮时间字段 |
| `ERR_NEGATIVE_DURATION` | 显式给出的 `duration_ms < 0`，或按修改后的时间推算出的时长为负 | `CreateManualRun` `CorrectRun` | false | 高亮时长字段 |
| `ERR_NO_CHANGES` | `changes` 为空，或所有字段的新值与当前值相同（不产生新 revision）；**以及** `BatchMutateRuns` 的 `assign_profile` 所选记录已全部属于目标档案（`field = "profile_id"`） | `CorrectRun` `BatchMutateRuns`（`assign_profile`） | false | 不写入修订记录；提示"未做任何修改" |
| `ERR_REVISION_CONFLICT` | `expected_revision` 不等于当前 `revision`（并发修改）；**以及** `BatchMutateRuns` 的 `move_region` 或 `CorrectRun` 的 `changes.region_assignment` 带的 `expected_baseline` 与目标档案当前的基数不同（预览或读取之后基数已被改动，例如导入时扣减了基数；`field = "expected_baseline"`，目录键 `history.region.baseline_changed`），这一情形与 `expected_revision` 无关 | `CorrectRun` `SoftDeleteRun` `RestoreRun` `BatchMutateRuns`（`move_region`） | false | 重新拉取记录，展示差异后由用户决定是否重试；`field = "expected_baseline"` 时记录本身没有变化，应重新读取目标档案的基数（`move_region` 重新调用 `PreviewRunRegionMigration`），按新的基数让用户再确认一次，而不是以原基数重发 |
| `ERR_ALREADY_DELETED` | 对 `soft_deleted = 1` 的记录再次执行软删除（批量时 `details.run_id` 给出第一条已删除的记录） | `SoftDeleteRun` `BatchMutateRuns`（`soft_delete`） | false | 刷新状态 |
| `ERR_NOT_DELETED` | 对 `soft_deleted = 0` 的记录执行恢复或永久删除（批量时 `details.run_id` 给出第一条未删除的记录） | `RestoreRun` `BatchMutateRuns`（`restore`、`purge`） | false | 刷新状态 |
| `ERR_UNDO_NOT_ALLOWED` | `UndoRevision` 指向的是 `revision = 1`，也就是创建记录本身（`mutation.undo.creation`）；**以及**指向 `move_region` 写下的区服修订（`mutation.undo.region_migration`），或 `CorrectRun.changes.region_assignment` 写下的自动记录区服修订（`mutation.undo.automatic_region`）；**以及**指向修复导入来源的系统修订（`mutation.undo.import_source_repair`）；**以及**指向早期版本写下、缺少完整副本标识的副本修订（`mutation.undo.legacy_duty_revision`）；**以及**指向程序写下的修订（`actor = SYSTEM`），而撤销会让自动记录回到“进行中”（`UNKNOWN`、没有结束时间、不在待复核；`mutation.undo.system_settlement`），重启时对未完结记录的收尾属此类；**以及**指向程序写下的修订，而撤销会让一场没有进入时间的记录得到计为尝试的结果（既非 `UNKNOWN` 也非进本前取消），且被撤销的正是改动其结果或清除其进入时间的那一条（`mutation.undo.system_entry_repair`），对早期版本所存此类记录的一次性更正属此类；只加待复核标记的系统修订可以撤销 | `UndoRevision` | false | 撤销只能作用在创建之后的修订上；需要移除记录请改用软删除。程序收尾或改正的修订不能撤销，判断有误时用 `CorrectRun` 直接更正。`field = "expected_revision"`，`details.run_id` 给出记录标识 |
| `ERR_IDEMPOTENCY_CONFLICT` | 同一个 `request_id` 被用于**内容不同**的请求（幂等行里保存的请求指纹不匹配）；`CommitRunImport` 对同一 `preview_id` 改变勾选后重试同样属于此类 | `CreateManualRun` `CorrectRun` `SoftDeleteRun` `RestoreRun` `UndoRevision` `BatchMutateRuns` `UpdateAchievementBaseline` `CreateCharacterProfile` `UpdateCharacterProfile` `DeleteCharacterProfile` `ResolveCharacterIdentity` `SetRunReflection` `CommitRunImport` `ReviewCandidateObservation` | false | 这是客户端 bug：改动内容变了就必须换一个新的 `request_id` 重发；`details.conflict = "idempotency"`。**另一种触发条件**：幂等表按 24 小时清理之后到达的迟到重放——响应正文已经清除，但 `run_revisions.request_id` / `candidate_reviews.request_id` / `run_import_batches.request_id`，或基数、心得、批量修改与角色档案 / 角色识别请求保留的持久执行标记证明它执行过（`candidate_reviews` 的标记随其候选观测一同按容量与保留期清理，观测清理之后同一 `request_id` 不再能被认出）；此时 `details.reason = "RESPONSE_EXPIRED"`、`field = "request_id"`，同样是换一个新的 `request_id` 重发 |
| `ERR_NPCAP_MISSING` | 未检测到 Npcap（注册表与 `wpcap.dll` 均不存在），或 Npcap 存在但无法打开设备列表 | `StartCapture` `ListCaptureAdapters` | false | 显示安装指引；**本软件不内置、不下载、不分发 Npcap** |
| `ERR_FFXIV_NOT_RUNNING` | 未找到 FFXIV 游戏进程/窗口，无法确定要观察的会话；**以及**有客户端可选但尚未锁定（`CaptureStatus.game_selection_required = true`）时启动抓包；**以及** `SelectGameProcess` 的令牌已失效（客户端退出、重启或编号被复用）、所选客户端暂时没有可读的启动时间，或所选客户端在切换过程中退出 | `StartCapture` `SelectGameProcess` | `StartCapture` 为 true；`SelectGameProcess` 为 **false** | `StartCapture`：提示先启动游戏，或先在「记录对象」中选择窗口，之后可原样重试。`SelectGameProcess`：同一令牌不会再生效，刷新 `game_processes` 后重新选择。切换过程中退出时选择已经提交、旧采集已经停止，状态显示 `EXITED`；没有任何客户端在运行时 `game_selection_required` 为 false，不要提示选择 |
| `ERR_CAPTURE_ALREADY_RUNNING` | 抓包已处于 `STARTING` / `RUNNING` / `DEGRADED` 时再次请求启动；**以及**采集验证占用监听资源时请求 `SelectGameProcess`（在停止旧采集之前拒绝，原有选择与采集保持不变） | `StartCapture` `SelectGameProcess` | false | 同步 UI 状态，不重复启动；切换窗口前先停止验证 |
| `ERR_CAPTURE_NOT_RUNNING` | 抓包处于 `STOPPED` / `FAILED` 时请求停止 | `StopCapture` | false | 同步 UI 状态 |
| `ERR_PROFILE_UNSUPPORTED` | 协议档案状态为 `NONE` 或 `UNSUPPORTED_BUILD`：客户端版本未知或无对应档案 | `StartCapture` `GetProtocolProfileStatus` | false | **fail-closed**：不解析任何报文、不写入任何记录；提示用户仅能手动补录。自 0.3.0 起，"无对应档案但有随包模板"的情况不再触发它，而是进入本机校准（`CaptureStatus.calibration.state = OBSERVING`） |
| `ERR_CALIBRATION_NOT_READY` | 本机校准还没有可核对的草稿：没有在校准、还在观察、或已阻塞；**以及** `restore_local_profile` 没能换回上一份本机校准（[docs/protocol-profile-format.md](../docs/protocol-profile-format.md) §11.6.1）；**以及**有导随正在进行（状态机处于 `MENTOR_MATCHED` 或 `ENTERED_DUTY`），或按排本推断匹配的档案保留着一条仍在匹配窗口内的排本申请（玩家已在排队、还没有记录）时，请求 `DiscardCalibration` 的 `retire_local_profile` / `restore_local_profile`，或在共享档案生效时请求 `RejectSharedCalibration`（目录键 `calibration.change_during_run`；只在排队时为 `calibration.change_while_queued`）；**以及** `DiscardCalibration` 删不掉已保存的校准进度文件（例如文件正被其他程序占用）时，什么也不清空，已在同一请求中停用的本机校准保持停用（目录键 `calibration.discard.evidence_busy`）；副本阶段绑定仅部分删除时，可重试（`calibration.discard.stage_files`）；共享校准的核对记录（玩家的「改为本机校准」与本机流量证伪的记录）因文件被占用没能清除时，其余校准进度已经清空，「改为本机校准」的拒绝照旧有效，可重试（`calibration.discard.shared_records`）；**以及** `RejectSharedCalibration` 已在本次运行中停用共享校准，但这一选择没能写进校准记录文件（目录键 `sharing.rejection.write_failed`；诊断报告的 `last_refusal` 为 `USER_REJECTION_NOT_SAVED`，停用只维持到采集服务重启） | `ConfirmCalibration` `DiscardCalibration` `RejectSharedCalibration` | false（删不掉校准进度文件、副本阶段校准文件或共享校准的核对记录，或共享校准的停用没能保存时为 true） | 草稿未就绪时按 `CaptureStatus.calibration.blockers` 提示用户继续游玩或导出证据；其余情形显示 `message`，导随进行中或排队中的拒绝在这一场结束、或那条排本申请失效之后可再次请求；删不掉上述文件时稍后可再次请求 |
| `ERR_CALIBRATION_REJECTED` | 用户把校准时间线里的某一项标为"错"，草稿作废，被否决的候选在本次会话内不再提出 | `ConfirmCalibration` | false | 提示"再打一把随机任务"，界面回到校准中 |
| `ERR_SHARE_CODE_UNAVAILABLE` | 当前生效的档案给不出校准码：没有可用档案（`details.reason = NO_PROFILE`）、是随包档案（`NOT_LOCAL`）、是其他玩家分享的档案且本机尚未核实完毕——还没完整记录过一次随机任务或仍有审计判据在等待（`SHARED_NOT_PROVEN`）、是已在本机核实通过的共享档案但本机没有保存对应的校准码（`SHARED`，例如粘贴导入、从未下载的码；2026-10-15 之前表示「共享来的不再转手」）、或本机档案文件读不出 / 已被改动 / 不符合校准生成的结构（`NOT_SHAREABLE`） | `GetCalibrationShareCode` | false | 不显示「分享给其他玩家」或「这份校准好用，告诉其他玩家」；按 `details.reason` 说明原因，不重试 |
| `ERR_SPEECH_DISABLED` | 环境变量 `MR_DISABLE_ONLINE_SPEECH` 已设置（除空、`0`、`false` 以外的值）。最先检查，连缓存也不读 | `SynthesizeSpeech` | false | 本次用本机语音播报；这是验证、测试、打包时的正常状态 |
| `ERR_SPEECH_NOT_CONFIGURED` | 服务为 `none`，或所选服务缺区域 / 地址 / 模型 / 音色，或没有为当前目标保存密钥（换服务、换区域、换地址会删除旧密钥） | `SynthesizeSpeech` | false | 用本机语音播报；设置页提示去填写 |
| `ERR_SPEECH_AUTH` | 语音服务返回 401 / 403 | `SynthesizeSpeech` | false | 用本机语音播报，并提示一次"密钥无效或与区域不匹配"；`details.http_status` |
| `ERR_SPEECH_QUOTA` | 语音服务返回 429 | `SynthesizeSpeech` | true | 用本机语音播报，并提示一次"额度或频率用完"；`details.http_status` |
| `ERR_SPEECH_NETWORK` | 其他非 2xx 状态（`details.reason = HTTP_STATUS`）、任何 3xx（`REDIRECT_REFUSED`，从不跟随）、连接或读取失败（`details.reason` 为 `NAME_RESOLUTION_ERROR`、`CONNECTION_ERROR` 之类的大写记号） | `SynthesizeSpeech` | true | 用本机语音播报，并提示一次；响应正文从不回传 |
| `ERR_SPEECH_TIMEOUT` | 单次请求连接与读取合计超过 8 秒；或队列已满（同时一条发送中、三条等待，第五条直接失败，`details.reason = QUEUE_FULL`）；或等待超过 8 秒仍未轮到（`QUEUE_WAIT`）；或请求被取消，即采集服务正在停止或该请求所在的连接已断开（`CANCELLED`，正在发送与仍在排队的句子相同） | `SynthesizeSpeech` | true | 该句改用本机语音播报。超出队列的句子不排队，以免播报持续滞后 |
| `ERR_SPEECH_FORMAT` | 响应 `Content-Type` 不是 `audio/*` / `application/octet-stream`（`details.reason = CONTENT_TYPE`）、超过 5 MB（`TOO_LARGE`）、不是 RIFF/WAVE 16 位 PCM（`NOT_RIFF_WAVE`、`NOT_PCM`、`NOT_16_BIT`、`BAD_FMT`、`NO_DATA` 等）。可播放的音频在本机写不进 `tts-cache\` 不属此类，见 `ERR_INTERNAL` | `SynthesizeSpeech` | false | 用本机语音播报，并提示一次；这样的响应不写缓存 |
| `ERR_DB_BUSY` | SQLite 返回 `SQLITE_BUSY` / `SQLITE_LOCKED`，且已超过重试预算；或 `CheckDatabaseIntegrity` 请求到达时已有一次全库校验在执行（同时只允许一次，不排队）；或 `PreviewRunImport` / `CommitRunImport` 到达时已有一次导入预览或提交在执行（两者共用一个名额，跨连接，不排队）：`CommitRunImport` 先按 `request_id` 查找，已经完成的提交即使此时另一次导入占着名额也照常重放原结果，只有该 `request_id` 的提交仍在执行、或这是一次新的提交时才答 `ERR_DB_BUSY`；或 `QueryHistorySelection` 建立选择集时已有另一次建立在执行（同时只允许一次，不排队）；或 `BatchMutateRuns`（带 `selection_id` 或直接列出 `runs`，含 `purge` 与 `move_region`）、`PreviewRunRegionMigration`（两种形态）、回收站的永久清理或 `CommitRunImport` 执行期间，一次实时写入（抓包线程上的写库：语义事件，以及角色登录识别、解析错误、候选观察记录与共享校准标记；以及请求驱动、在管线锁内的写库：状态机的每一步，含确认校准或共享校准码之后的重放，确认校准本身，开始抓包时载入角色识别密钥，停止抓包时结束进行中的记录）等待数据库锁已达 200 ms：该操作让步，整个事务回滚，不改动任何记录、不写回执，文本键 `history.batch.yielded_to_recording`（`CommitRunImport` 为 `import.commit.yielded_to_recording`）；或在 IPC 读循环上应答的只读请求（`MessageDispatcher.ReadOnlyMessageTypes`：状态轮询、历史与统计查询、设置的读取、`GetCurrentRun`、`QueryHistorySelection`）等待数据库锁超过 1 秒（文本键 `database.busy`；其余请求照常等待，不以此拒绝）；或 `DutyCommunity`、带 `selection_id` 的 `BatchMutateRuns`、带 `selection_id` 的 `PreviewRunRegionMigration` 在同一连接上已有组内上限（8、2、1）条未应答时又到一条（文本键 `ipc.same_kind_busy`，连接保持，[docs/architecture.md](../docs/architecture.md) §3.3）；或带 `selection_id` 的 `BatchMutateRuns` 到达时有一场记录正在进行（未删除、处于进行中形态、所属采集会话尚未结束的记录）：开始前即拒绝，文本键 `history.batch.run_in_progress`，已经执行过的同一 `request_id` 仍按回执重放；直接列出 `runs` 的批量不做这项预先检查；**以及**进程启动时数据库文件被其他程序锁定 | 任意写操作；读循环上应答的只读请求；`CheckDatabaseIntegrity`；`PreviewRunImport` `CommitRunImport`；`QueryHistorySelection`；`PreviewRunRegionMigration`；`DutyCommunity`；进程启动（不经由 IPC 返回） | true | 稍后以相同 `request_id` 重试（幂等）。启动时的情形：采集服务拒绝启动，退出码 **3**，标准错误的最后一行为带数据库文件位置的中文说明，本机日志记 `startup/open_failed` |
| `ERR_DB_INTEGRITY` | `PRAGMA integrity_check` 失败、迁移失败或迁移校验失败、检测到 schema 版本高于本程序支持的版本、升级前快照未能写出或未通过完整性校验（文案键 `startup.pre_upgrade_copy_failed`，此前为 `ERR_EXPORT_FAILED`）；**以及** SQLite 在打开数据库时报告的其他错误（不是数据库文件或文件已损坏、无法以读写方式打开、磁盘已满、读写出错） | 进程启动（不经由 IPC 返回） | false | 采集服务拒绝启动，退出码 **3**，管道不会打开，因此桌面端收不到这个码；没有只读模式，也无法调用 `BackupDatabase`。标准错误的最后一行为 `ERR_DB_INTEGRITY: <中文说明>`，说明中给出数据库文件位置；同一原因连同 SQLite 的原话记入本机日志 `startup/open_failed`。先把该文件复制一份留底再排查 |
| `ERR_EXPORT_FAILED` | 目标路径不可写、磁盘空间不足、目标已存在且 `overwrite = false`、路径穿越等；**以及** `BackupDatabase` 的副本未通过完整性校验（此时不清理既有备份）；**以及** `ConfirmCalibration` 写不出本机校准档案（文件被占用或系统拒绝写入：`calibration.write_failed.busy`；写盘出错：`calibration.write_failed.disk`；档案未通过自检：`calibration.write_failed.refused`），草稿保持可再次核对 | `ExportCsv` `ExportJson` `BackupDatabase` `ExportDiagnosticsReport` `ExportCandidateEvidence` `ConfirmCalibration` | false | 导出类：让用户重新选择路径。`ConfirmCalibration`：显示 `message`，按其中的说明稍后再核对，或清空校准进度后重新校准 |
| `ERR_ALREADY_RUNNING` | 本机已有一个 Collector 在服务同一条管道：单实例租约已被占用，或管道已存在 | 进程启动（`--serve`，不经由 IPC 返回） | false | 连接正在运行的实例，不再启动新实例；进程退出码为 **4**，与本机数据故障（3）区分。仅当管道**存在且可接受连接**、占用者却连续 6 次（每次 500 ms，合计 ≥ 3 秒）不应答 `GetVersion` 探活时，退出码改为 **6**，表示占用者已无响应：应先请其停止并等待退出，必要时结束该进程（进程号记录在日志目录下的 `serve.pid`，或 `--pipe` 自定义管道对应的 `serve.<管道名>.pid`），然后重试。租约被占用但管道尚未建立或已拆除（对方正在启动或停止），以及管道实例已满（对方正在服务其他客户端），退出码仍为 **4**。探活连接因管道属于另一个 Windows 账户（或以管理员身份运行的进程）而被拒绝时，退出码为 **3**：没有可复用的实例，也没有本账户的进程可结束；标准错误给出中文说明，日志 `startup/already_running` 记 `holder = OTHER_ACCOUNT` |
| `ERR_INTERNAL` | 其他未归类的异常；**以及**旧采集的协议处理线程或数据源尚未退出、会话资源被保留时请求 `StopCapture` 或 `SelectGameProcess`（此时选择不会改变）；**以及** `SynthesizeSpeech` 拿到了可播放的音频，却无法在本机写入 `tts-cache\`（磁盘已满、文件夹不可写等；`details.reason = CACHE_WRITE`，目录键 `speech.failure.other`） | 任意 | false | 记录到本地诊断日志（不含报文负载），提示用户上报**手动复制**的日志；资源被保留的情形可稍后再试一次；语音缓存写不进时这一句改用本机语音播报 |

## 非法状态的显式约定

以下情形**必须**返回上表中的显式错误码，不允许静默成功、不允许返回空结果：

1. 抓包未运行时请求停止 → `ERR_CAPTURE_NOT_RUNNING`。
2. 抓包已运行时请求启动 → `ERR_CAPTURE_ALREADY_RUNNING`。
3. 协议档案不可用时启动抓包 → `ERR_PROFILE_UNSUPPORTED`（fail-closed）。
4. 修改一条不存在的记录 → `ERR_NOT_FOUND`（而不是创建它）。
   写心得（`SetRunReflection`）同理；但**软删除的记录仍可写心得**，那不是非法状态。
5. 修改与当前值完全相同 → `ERR_NO_CHANGES`（而不是写一条空修订）。
6. 并发修改 → `ERR_REVISION_CONFLICT`（而不是后写覆盖）。
7. 重复软删除 / 重复恢复 → `ERR_ALREADY_DELETED` / `ERR_NOT_DELETED`。
8. 同一个 `request_id` 用于内容不同的请求 → `ERR_IDEMPOTENCY_CONFLICT`
   （而不是返回上一次的结果，也不是按新内容再改一次）。
9. 导出诊断报告时目标文件已存在，且该文件名**不是**本程序自己生成的
   `diag_<yyyyMMdd_HHmm>.json` → `ERR_EXPORT_FAILED`（而不是直接覆盖）。
   只有请求里显式带上 `overwrite = true` 才允许替换，以免文件对话框中的一次误操作
   覆盖用户既有的文档。桌面端只对用户在系统保存对话框中选定（对话框已就替换征得同意）的路径发送
   `overwrite = true`（`ExportCsv`、`ExportJson`、`ExportDiagnosticsReport` 相同），`--export-target` 给出的路径从不替换已有文件。
10. 本机已有 Collector 在服务时再启动一个 → `ERR_ALREADY_RUNNING`，退出码 4
    （而不是 `ERR_INTERNAL` + 退出码 3）。这是正常结果，不是故障，
    调用方应当连接正在运行的那一个实例。
11. 管道的占用者不响应探活 → 同样是 `ERR_ALREADY_RUNNING`，但退出码 **6**
    （而不是 4）。退出码 4 对应连接既有实例，退出码 6 对应结束既有实例，
    两者不得依靠匹配错误文本来区分。
12. 撤销 `revision = 1` → `ERR_UNDO_NOT_ALLOWED`（而不是 `ERR_BAD_REQUEST`）。
    创建记录本身不是可撤销的修订，不属于请求格式错误。
13. 幂等结果已超出 24 小时保留期，但该 `request_id` 确实执行过 →
    `ERR_IDEMPOTENCY_CONFLICT` + `details.reason = "RESPONSE_EXPIRED"`
    （而不是 `ERR_INTERNAL`，也不是把这次变更再应用一遍）。
14. 在线语音的任何失败 → 七个 `ERR_SPEECH_*` 之一，`details` 最多带 `http_status` 与一个大写 `reason`，
    而不是 `ERR_INTERNAL`。唯一的例外是服务已答出可播放的音频、本机却写不进 `tts-cache\`：那不是语音服务的失败，
    答 `ERR_INTERNAL`（`details.reason = CACHE_WRITE`）。语音服务的响应正文一律不回传，该正文可能引用请求头里的密钥。
    `UpdateSpeechSettings` 的字段不合法仍是 `ERR_BAD_REQUEST`，并用 `field` 指出是哪一项。
15. 完整性校验没通过 → `CheckDatabaseIntegrity` 正常应答 `passed = false`（而不是 `ERR_DB_INTEGRITY`）。
    该消息查询的正是校验结果，未通过是应答内容，不是故障。
16. 用失效的令牌选择客户端 → `ERR_FFXIV_NOT_RUNNING`，`retryable = false`（而不是改为锁定同一编号的新进程）。
    令牌绑定进程编号与完整启动时间，比较不区分大小写。可能导致拒绝的检查都在停止旧采集之前完成；
    旧采集停止之后选择一定提交，所选客户端若已在此期间退出，应答同为 `ERR_FFXIV_NOT_RUNNING`，
    状态显示 `EXITED`，旧客户端不会被重新接上。
17. 撤销程序为未完结记录写下的收尾修订 → `ERR_UNDO_NOT_ALLOWED`（而不是把记录恢复成“进行中”）。
    “进行中”的自动记录不进入任何统计和待复核，而重启收尾每条记录只做一次，恢复后它将永远不再出现。
18. 同一对象内字段名重复 → `ERR_BAD_REQUEST`，按可读出的 `request_id` 应答，连接保持可用
    （而不是断开连接或答 `ERR_INTERNAL`）。

## 与 HTTP 的关系

无。IPC 只经由命名管道 `MentorRecorder.<UserSidHash>.v1`（开发构建为 `MentorRecorder.<UserSidHash>.dev.v1`）。
不存在 HTTP 状态码映射，也不存在任何监听端口。
