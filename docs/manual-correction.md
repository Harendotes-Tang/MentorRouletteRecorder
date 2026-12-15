# 手工补录与更正 / Manual Entry and Correction

本文档说明手工补录与更正的数据模型、写操作、校验规则与界面要求，面向桌面端与采集服务的开发者及维护者。
文中出现的消息名、字段名与错误码均与 IPC 契约一致。

自动记录可能因以下情况失效：游戏版本更新、Npcap 缺失、用户中途才开始使用本软件、网络掉线。
因此，手工补录与更正是本软件的**核心功能**，而非事后补救措施。
普通更正、软删除与恢复保留追加式审计。永久删除是用户确认或保留期到期后执行的受控例外。

修正已有记录时，仅凭区域识别得到的副本，以及不在当前副本表中的副本，均保留原有名称；
只修改结果、职业或时间不会清空副本信息。主动选择新的副本编号时，采集服务同步采用副本表中的名称与分类，
请求中明确填写的名称与分类优先。把副本改为「未知副本」（`content_id` 显式置空）时，
记录观测到的区域随之清除，统计、历史筛选与副本名称都不再把它算回原来的副本；撤销该次更正时一并恢复。

结束弹窗在记录缺少职业时提供可选的职业补录，该补录与用户确认的结果写入同一条修订；
记录已有职业时不再询问。用户选择稍后补录时，职业保持未知。

## 1. 四类写操作

| 操作 | 消息 | 效果 |
|---|---|---|
| 手工新建 | `CreateManualRun` | 新建一条 `source = MANUAL`、`manually_created = 1` 的记录 |
| 更正 | `CorrectRun` | 修改已有记录的字段，`revision + 1`；改动了软件已记下的内容时置 `manually_corrected = 1`（见 §7） |
| 软删除 / 恢复 | `SoftDeleteRun` / `RestoreRun` | 翻转 `soft_deleted`，`revision + 1` |
| 撤销 | `UndoRevision` | 追加一条新修订，把上一条修订的 `old_value` 逐字段写回；**被撤销的那条修订依然留在链上** |

`UndoRevision` 是一条正式的 IPC 消息。请求体为 `{run_id, expected_revision, reason}`，其中 `reason` 必填；
应答与其他变更消息一致，包含 `revision`、`audit_event_id` 与幂等标记。

`UndoRevision` 只能撤销**当前最新**的那条修订，且不能撤销 `revision = 1`，即创建修订本身。
撤销创建修订时返回 `ERR_UNDO_NOT_ALLOWED`，其中 `field = "expected_revision"`，
`details.run_id` 给出记录标识。需要移除记录时应使用软删除。
以下五类修订同样不能撤销，并返回 `ERR_UNDO_NOT_ALLOWED`（`field = "expected_revision"`）：

- 改动了记录区服的修订。批量迁移提示 `mutation.undo.region_migration`，自动记录的单条区服更正提示
  `mutation.undo.automatic_region`。需要再次变更区服时，使用该修订对应的原入口；
- 修复导入来源的系统修订：理由为导入来源审计维护的系统修订，或差异中含 `source` 的系统修订
  （`mutation.undo.import_source_repair`）。撤销会把记录还原为错误的来源，需要调整时应直接更正记录内容；
- 撤销后会使记录无法正常收尾的系统修订（`actor = SYSTEM`），也就是程序为未完结记录写下的收尾与待复核标记：
  重启时的崩溃恢复、启动时对早期记录的一次性改正，以及启动时为看似仍在进行的早期记录加上的待复核标记（见 §9）。
  无法正常收尾的状态指自动记录结果未知、
  没有结束时间且不待复核（即被当作仍在进行、不计入任何统计也不出现在待复核中的形态）。
  判断有误时应直接用 `CorrectRun` 更正该记录（`mutation.undo.system_settlement`）；
- 撤销后会使一场没有进入副本的记录重新计为尝试的系统修订：撤销后记录没有进入时间，结果既非 `UNKNOWN` 也非
  `CANCELLED_BEFORE_ENTRY`（[statistics-definitions.md](statistics-definitions.md) §2 因而把它计为一次尝试），
  而被撤销的修订正是改动了其结果或清除了其进入时间的那一条。这类修订来自启动时对早期记录的一次性改正，
  它把这样的记录改为「进本前取消」（`mutation.undo.system_entry_repair`）。只为这类记录加上待复核标记的系统修订
  不改动结果与进入时间，可以照常撤销；判断有误时同样应直接更正该记录；
- 早期版本写下的副本修订（`mutation.undo.legacy_duty_revision`）：修订差异中只有 `content_id`，没有完整的副本标识，无法安全还原区域与
  副本来源。此时应通过更正重新选择副本。

该错误码与 `ERR_BAD_REQUEST` 分开，用于让客户端区分请求格式错误与该修订按定义不可撤销两种情形。

`BatchMutateRuns` 支持 `soft_delete`、`restore`、`purge`、`assign_profile` 与 `move_region`。
桌面端可直接提交最多 2000 条 `runs[{run_id,expected_revision}]`。更多记录先通过
`StageHistorySelection` 分页传送，再以同一份已封存的 `selection_id` 提交；一份暂存选择最多 100000 条，
超出的分块整块拒绝（`ERR_BAD_REQUEST`，`history.batch.ids_invalid`）。两种方式均需填写理由，
整批先检查版本及状态，任何冲突均不写入。
批量操作为实时记录让路：以 `selection_id` 提交时若有一场记录正在进行（未删除、处于进行中形态、所属采集会话尚未结束），
开始前即答 `ERR_DB_BUSY`（`history.batch.run_in_progress`）；已执行过的同一 `request_id` 仍按回执重放。
两种方式在执行中，一旦实时抓包写入等待数据库锁达 200 ms，整批回滚、不写回执，答 `ERR_DB_BUSY`
（`history.batch.yielded_to_recording`）。两种情形都没有改动任何记录，可以相同 `request_id` 原样重试。
`purge` 仅接受已软删除记录；普通审计写入仍只追加，永久清理事务获得指定记录的删除授权。

`assign_profile` 改动记录所属的角色档案（[data-model.md](data-model.md) §1.6）：`profile_id` 为同区服的档案编号，
或显式的 `null`（改为未分配）；该字段只属于这一动作：其他动作带上它按未声明的字段拒绝，这一动作缺少它按缺少必填字段拒绝，
都答 `ERR_BAD_REQUEST`。
有效记录与回收站中的记录都可以改。已在目标档案名下的记录保持原样、不写修订，也不出现在应答的 `run_ids` 中；
一条都不需要改时答 `ERR_NO_CHANGES`。档案不存在答 `ERR_NOT_FOUND`，记录与档案不同区服答 `ERR_BAD_REQUEST`
（`details.run_id` 给出第一条不符的记录）。每条被改动的记录追加一条 `CORRECT` 修订，差异只有 `profile_id`；
归属不是软件记录的副本事实，这条修订不置 `manually_corrected`，可以像其他修订一样撤销。改归属不会改动任何档案的
基数，各角色的起始次数由用户分别校准。

`move_region` 把记录迁移到另一个区服及该区服的一个档案，用于更正手动补录或导入时选错的区服；
自动记录通过单条手动修正更正区服。批量动作带 `region`（目标区服，只能是国服、繁中服或国际服，且不同于来源区服）、
`profile_id`（目标区服的档案）、`expected_baseline` 与 `baseline_overlap`。界面先以只读的 `PreviewRunRegionMigration`
取得来源区服、计入进度的通关数、目标档案的基数与已计入的通关数，再发送迁移（[ui-design.md](ui-design.md) §4.2）。

- 所选记录须全部是未删除的手动补录或导入记录（没有抓包会话），且属于同一来源区服，否则答 `ERR_BAD_REQUEST`；
  目标档案不存在答 `ERR_NOT_FOUND`（`field = "profile_id"`），不属于目标区服答 `ERR_BAD_REQUEST`。
- 有记录与目标区服中属于目标档案或未分配的记录、或与本批另一条记录重复时，整批以 `ERR_BAD_REQUEST`
  拒绝（`history.region.duplicate`，`details` 给出 `run_id` 与 `matching_run_id`）。
- `expected_baseline` 须等于预览时目标档案的基数，否则答 `ERR_REVISION_CONFLICT`（`field = "expected_baseline"`），
  应重新预览。`baseline_overlap` 是这些通关中已算进目标基数的条数，取值为 0 至 min(计入进度的通关数, 目标基数)，
  超出答 `ERR_BAD_REQUEST`。
- 每条记录追加一条 `CORRECT` 修订，差异为 `region` 与 `profile_id`，不置 `manually_corrected`，也不改变待复核状态；
  记录上的角色识别标记一并清除。目标档案的基数减去 `baseline_overlap`，大于 0 时追加一条基数审计；
  来源档案的基数不变（[statistics-definitions.md](statistics-definitions.md) §4）。这类修订不能撤销（见上文）。

`CorrectRun.changes.region_assignment` 用于逐条更正已结束、未删除的自动记录，字段为 `region`、`profile_id`、
`expected_baseline` 与 `baseline_overlap`。目标必须是不同区服的档案，目标档案及未分配记录参与查重。
采集仍在跟随该记录时拒绝操作。新归属、角色识别标记清除、记录修订和已确认的起始次数扣减在同一事务提交。
`baseline_overlap` 为 0，或在该场计数且已包含在目标起始次数中时取 1。原抓包会话保留当时识别的区服。
需要修改副本时，在保存区服和角色后按目标区服的目录修正；同一请求又改副本时以 `ERR_BAD_REQUEST`
（`mutation.automatic_region.duty_separate`）拒绝。各项拒绝见 [error-codes.md](../contracts/error-codes.md)。
自动记录的区服是软件识别的事实，因此这次更正置 `manually_corrected = 1`（原区服为 `UNKNOWN` 时除外），记录显示「已修正」；
同一次保存即使同时回答了待复核，也不显示「已确认」（`review_confirmed`，[data-model.md](data-model.md) §1.2）。
这条修订不能撤销（见上文）。单条更正不为实时记录让步，记录进行中也照常提交；桌面端随后读取统计时不把这次移动当作达成里程碑。

## 2. 修订链（append-only revisions）

每条记录的历史是一条修订链：

```
mentor_runs.revision = 1  ──►  run_revisions(revision=1, change_kind=CREATE_AUTO|CREATE_MANUAL|IMPORT)
                     = 2  ──►  run_revisions(revision=2, change_kind=CORRECT,     reason="…")
                     = 3  ──►  run_revisions(revision=3, change_kind=SOFT_DELETE, reason="…")
                     = 4  ──►  run_revisions(revision=4, change_kind=RESTORE,     reason="…")
```

以下不变量由测试强制保证：

1. `run_revisions` 中每个 `(run_id, revision)` 唯一。
2. `revision` 从 1 开始，连续递增，无空洞。
3. `revision = 1` 的 `change_kind` 必属于 `CREATE_AUTO` / `CREATE_MANUAL` / `IMPORT`。
4. `mentor_runs.revision` 恒等于该记录 `run_revisions` 中最大的 `revision`。
5. 普通操作不 `UPDATE` 或 `DELETE` 已写入修订；永久删除同时清除该记录的整条修订链。
6. `changes_json` 完整记录每个被改字段的 `old_value` 与 `new_value`；
   `CREATE_*` 记录全量初值。

`GetRunRevisions` 按 `revision` 升序分页返回整条修订链，桌面端以时间线形式呈现。

## 3. 乐观并发：`expected_revision`

`CorrectRun`、`SoftDeleteRun` 与 `RestoreRun` 均必须携带 `expected_revision`。

- 若 `expected_revision` 与 `mentor_runs.revision` 不相等，返回 `ERR_REVISION_CONFLICT`，
  并在 `details` 中给出 `current_revision`。
- 客户端应重新拉取该记录，将差异展示给用户，由用户决定是否以新的 `request_id` 重试。
- 后写的请求**绝不覆盖**先写的结果。
- 桌面表单保留打开时的版本号，不能仅因实时事件更新了版本号就改变提交所用的版本号。详情面板可刷新完整记录，但不替换正在编辑的表单。「本次导随结果」遇到冲突时，仅在核对中间修订没有修改结果、待复核状态或本次待补职业后，才自动重试一次；有冲突则保留表单并要求重新查看记录。

## 4. 幂等：`request_id`

- 每个变更请求都携带一个由客户端生成的 UUID `request_id`。
- `run_revisions.request_id` 上有 `UNIQUE` 约束。
- 收到已经成功应用过的 `request_id` 时，采集服务**不再次应用**该请求，
  而是原样返回上一次的结果，并置 `idempotent_replay = true`。
- 因此，请求发出后连接断开、客户端重发是安全的，不会产生重复记录或重复修订。
- 幂等表随 `run_revisions` 一起持久化，跨进程重启依然有效。
- 幂等行同时保存请求内容的指纹（SHA-256）。若同一个 `request_id` 被用于**内容不同**的请求，
  采集服务拒绝执行，返回 `ERR_IDEMPOTENCY_CONFLICT` 并保留 `details.conflict = "idempotency"`；
  若此时返回上一次的结果，客户端会误认为新的改动已经生效。

**可重放的窗口是 24 小时。** 幂等表按 `created_at_utc` 清理，清理规则见
[data-model.md](data-model.md) §7.1。因此，原样重放可跨进程重启，但受上述保留时长限制。
超过 24 小时之后重发同一个 `request_id` 时，采集服务仍可凭 `run_revisions.request_id`
与 `candidate_reviews.request_id` 的 `UNIQUE` 约束识别出该请求已经执行过，但无法再取出当时的应答。
此时采集服务既不重复应用变更，也不返回笼统的内部错误，而是返回 `ERR_IDEMPOTENCY_CONFLICT`，
并附 `details.reason = "RESPONSE_EXPIRED"` 与 `field = "request_id"`。
客户端应换用新的 `request_id` 重发。

永久删除后的旧请求只保留编号、指纹及清理时间等墓碑，不保留原始记录、心得或应答快照。
重放涉及已永久删除内容的旧请求返回幂等冲突，不能取回旧正文或重新创建该记录。

## 5. 理由 `reason`

以下操作必须携带非空 `reason`，长度为 1–500 字符；缺失时返回 `ERR_REASON_REQUIRED`：

- `CreateManualRun`（说明补录的原因，例如“7 月 3 日掉线未记录”）
- `CorrectRun`
- `SoftDeleteRun`
- `RestoreRun`
- `UpdateAchievementBaseline`
- `UndoRevision`（§1）
- `BatchMutateRuns`（§1，各动作均需填写）

理由写入修订链，并在桌面端的历史时间线中展示，使用户在很久之后仍能了解某条记录当初被更正的原因。

## 6. 校验规则

`CreateManualRun` 与 `CorrectRun` 的字段校验以**变更后的最终值**为对象，
而不仅校验请求中出现的字段；导入的每一行（预览与提交）按下表中的同一组时间规则校验：

| 规则 | 违反时的错误码 |
|---|---|
| `matched_at_utc <= entered_at_utc`（两者均非空时） | `ERR_TIME_ORDER` |
| `entered_at_utc <= ended_at_utc`（两者均非空时） | `ERR_TIME_ORDER` |
| `matched_at_utc <= ended_at_utc`（两者均非空时；没有进本时间时由这一条约束匹配与结束的先后） | `ERR_TIME_ORDER`（`field = "matched_at_utc"`） |
| `duration_ms >= 0` | `ERR_NEGATIVE_DURATION` |
| 时间戳为带毫秒的 UTC ISO-8601 | `ERR_BAD_REQUEST` |
| `result` 属于六个合法取值 | `ERR_BAD_REQUEST` |
| `changes` 非空且至少有一个字段的新值不同于当前值 | `ERR_NO_CHANGES` |
| 记录存在 | `ERR_NOT_FOUND` |
| 同一 `request_id` 只用于内容相同的请求 | `ERR_IDEMPOTENCY_CONFLICT` |
| 软删除操作的目标当前未被删除 | `ERR_ALREADY_DELETED` |
| 恢复操作的目标当前处于删除态 | `ERR_NOT_DELETED` |

补充规则：

- 新建时若提供了 `entered_at_utc` 与 `ended_at_utc` 而未提供 `duration_ms`，
  或更正时实际改变了任一起止时间，采集服务按 `ended - entered` 计算时长，并要求结果 `>= 0`。
  手工记录没有单调时钟可用，这是推算时长的唯一场景。计算得出的时长在 `changes_json` 中如实记录。
- 若三者同时提供且互相矛盾，以显式的 `duration_ms` 为准，不做静默调整。
- 新建或更正时显式传入 `duration_ms: null` 表示耗时未知，该记录不参与推算，也不计入平均耗时。
  桌面端再次编辑耗时未知的记录时，若进本时间是由匹配时间估算的（进本时间等于匹配时间），
  只修改结束时间仍保留空耗时，以免把排队时间算作副本用时；将原进本时间替换为实际时间之后，才重新计算时长。
  进本时间是实测值的记录（例如崩溃恢复时以重启时刻收尾的记录）补上实际结束时间后即按两者之差计算时长。
- 手工创建的记录取 `detection_confidence = NONE`、`source = MANUAL`、
  `capture_session_id = NULL`、`protocol_profile_id = NULL`。

## 7. 可更正的字段

`content_id`、`duty_name`、`duty_category`、`job_id`、
`matched_at_utc`、`entered_at_utc`、`ended_at_utc`、`duration_ms`、
`result`、`contributes_to_goal`、`note`、`pending_review`、`joined_in_progress`。

`joined_in_progress` 接受 `true`（中途加入）、`false`（开局进入）与 `null`（不知道）。
填入原本为 `null` 的值是补充软件没有看到的事实，不算更正；改掉软件记下的 `true` / `false` 算更正。
手工补录（`CreateManualRun`）可带同名字段，缺省为 `null`。

`pending_review` 只接受 `false`，表示确认复核。仅包含该字段的更正是合法的：
确认复核本身即是一次人工决定，与其他更正一样写入修订记录。
记录不处于待复核状态时返回 `ERR_NO_CHANGES`；传入 `true` 返回 `ERR_BAD_REQUEST`，
因为待复核状态只由系统在观察不到结局时设置。
提交 `result` 同样表示确认结果，为待复核记录再次提交当前结果亦属确认。
结果未知且没有结束时间的待复核自动记录不能只凭确认退出复核：确认时须同时补上 `ended_at_utc` 或改选实际结果，
否则返回 `ERR_BAD_REQUEST`（`field = "ended_at_utc"`，见下文最终值规则）。
仅修改备注、职业或时间不清除待复核状态。`manually_corrected` 只记录人工更正历史，不代表结果已确认。

`job_name` 与 `role` **不由客户端直接给出**。更正 `job_id` 时，采集服务按
`data/jobs/jobs.json` 重新推导这两列，并在 `changes_json` 中如实记录其变化，
以保证职业名称与职能始终与 `job_id` 一致。

`note` 是 schema v2 新增的列，定义见 [data-model.md](data-model.md) §1.1。
契约中的 `CorrectRunRequest.changes` 与 `CreateManualRunRequest` 均已声明该字段，
见 [../contracts/CHANGELOG.md](../contracts/CHANGELOG.md) 第 8、9 条。

更正的校验对象是**变更后的整行**，而不是请求中出现的字段。因此，仅修改 `ended_at_utc`
也可能因数据库中已有的 `entered_at_utc` 而返回 `ERR_TIME_ORDER`。此外：

- `source = AUTO_NETWORK`、`result = UNKNOWN` 且更正之后不处于待复核的记录必须有 `ended_at_utc`，
  更正之前已经处于这一形态的记录（状态机仍在跟随的进行中记录）除外。没有结束时间、结果未知又不待复核的自动记录
  会被当作仍在进行：不计入任何统计，不出现在待复核中，此后也不会再被收尾
  （[statistics-definitions.md](statistics-definitions.md) §0）。「更正之后」的待复核状态已计入本次确认：
  提交 `result`（包括再次提交 `UNKNOWN`）或 `pending_review=false` 都会清除待复核，因此确认一条结果未知、
  没有结束时间的待复核自动记录时，须同时补上结束时间或改选实际结果。违反这一条时返回 `ERR_BAD_REQUEST`，
  `payload.field = "ended_at_utc"`。

`entered_at_utc` 与 `ended_at_utc` 都可以为空，与结果和来源无关（2026-10-21 起；此前除 `CANCELLED_BEFORE_ENTRY`
外都必须有进本时间、`COMPLETED` 必须有结束时间，只有历史导入豁免）：未知时间无需补造，已知结果仍计数——
任何来源的记录（手动记录、历史导入，以及用户更正过的采集记录）没有进本时间而结果不是未知、也不是进本前取消时，
照常计入 `attempt_count`（[statistics-definitions.md](statistics-definitions.md) §2）；例如把一条进本前取消的
采集记录更正为通关，它即计为一次尝试。缺少任一端点时 `duration_ms` 为 `null`，不计入平均耗时。
历史导入缺时间的事实在历史页显示「待补充」，手动记录不作标记；都不会仅因缺时间进入总览待复核。
若进本时间或结束时间实际发生变化，而请求未显式给出 `duration_ms`，
采集服务按 `ended - entered` 重算时长。起止时间未发生变化时保留原时长，
包括自动记录的单调时长与用户此前明确填写的时长。

以下字段**不可更正**，由系统维护：`run_id`、`revision`、`source`、`capture_session_id`、
`protocol_profile_id`、`game_build`、`detection_confidence`、
`manually_created`、`created_at_utc`、`updated_at_utc`。`region` 与 `profile_id` 可经 `CorrectRun` 的 `region_assignment`
（已结束的自动记录）或 `BatchMutateRuns` 的 `move_region`（手动补录与导入）一起改动。同区服的角色归属经 `assign_profile` 改动。
`manually_corrected` 由系统在某次 `CorrectRun` 改动了软件已记下的内容时置 1，且不会因后续操作回退。
确认待复核记录的结果（`result`、`pending_review`、`contributes_to_goal`）、补上原本为空的职业、副本或进入方式
（`joined_in_progress` 原为 `null`）、编辑备注、改动角色归属（`profile_id`）都不算更正，不置该标志；改动自动记录由抓包识别的
区服（`region_assignment`，原区服不是 `UNKNOWN`）算更正（`RunMutationRules.OverrulesTheRecord`，见
[data-model.md](data-model.md) §1）。

正在进行的记录按字段保护人工更正：后续的自动观察与重启恢复（§9 所述的一次性待复核标记除外）从已有人工修订中读取实际被变更的字段，
保留当前人工值，其余字段继续自动补齐。职业标识与职业名称、职能一并保留；
副本标识与其关联的展示字段一并保留。旧版本曾回退过历史标记的行同样以修订证据为准。
自动观察不新增人工修订，也不修改既有修订号；重启恢复仍追加原有的系统修订与事件。

**撤回本轮更正会解除该字段的保护。** 保护集合由 `actor = USER`、`change_kind = CORRECT` 的修订
按顺序重放得出。字段尚未受保护时，以这次修订的 `old_value` 作为本轮参照；改为其他值即进入保护集合。
同一轮内继续更正仍沿用这个参照；改回本轮参照值时解除保护，之后的自动观察可以继续补齐该字段。
`UndoRevision` 写回被撤销修订的 `old_value`：撤销本轮首次更正会解除保护；撤销同一轮的后续更正，
若只是回到另一个人工值，则仍保留保护。

新一轮更正以当时的自动值重新建立参照，不沿用创建初值或历史第一轮的旧值。例如职业先从 19 改为 24、
撤销回 19，随后自动观察改为 21；此时再人工选回 19 也会重新受到保护，撤销这轮回到 21 后才恢复自动补齐。
保护由持久修订重建，重启不丢失轮次。`manually_corrected` 与整条修订链不受撤销影响：
历史不会被抹除，撤销本身也是一次新的修订。

时间字段的合并分为两种情形：

- 记录**存在**受保护的人工字段时：人工时间与后续自动采集的起止时间冲突，
  或保留受保护的空时间字段会产生不完整的 `COMPLETED` 记录时，保留当前合法的时间与时长，
  未确认的结果维持 `UNKNOWN` 并标记待复核。采集服务不伪造时间，也不因合并而导致采集写入失败。
- 记录**不存在**任何受保护字段，即完全由自动写入时：不符合时间顺序的墙钟时间会被调整为相邻时间点，
  `matched` 调整为 `entered`，`ended` 调整为 `entered`，而不将整组时间恢复为上一版本的值。
  `duration_ms` 取自单调时钟，不受影响。因此，本机时钟与服务器时间存在偏差时，
  一次正常的收尾仍然产生已关闭的记录，不会出现 `ended_at_utc` 为 NULL、
  每次启动都被重新发现的“未知 · 永远未完结”记录。

## 8. 软删除的语义

- 软删除将 `pending_review` 置 0：删除一条记录同样构成一次复核。恢复（`RestoreRun` 与 `BatchMutateRuns` 的 `restore`）
  把 `pending_review` 还原为删除前的值（取自最近一次删除修订的改动），恢复修订因此可能记下 `pending_review` 由 0 变 1。
  删除与恢复都不会让记录显示「已确认」（`review_confirmed`，[data-model.md](data-model.md) §1.2）。
  撤销本身也不算确认：撤销一次确认后不再显示「已确认」，再撤销这次撤销后恢复；撤销系统修订或撤销把某项清空的改动，
  都不会显示「已确认」。
- `soft_deleted = 1` 的记录**永远不参与任何统计**，
  定义见 [statistics-definitions.md](statistics-definitions.md) §0。
- 软删除的记录默认不出现在列表中，只有 `RunFilter.include_deleted = true` 时才显示，
  并带有明显的“已删除”标记。
- 软删除的记录在永久删除前保留 `run_id` 与完整修订链，可通过 `RestoreRun` 恢复。
- 默认保留 30 天；设置页可改为其他天数，0 表示永不自动清理。升级前已有的软删除记录从升级日起计时。
  采集服务启动时检查一次，此后每小时检查一次；每天至多成功清理一次，清理失败或为实时记录让步时由下一次检查重试。用户也可立即永久删除已软删除记录。恢复会清除删除时间，再次删除重新计时。
- 永久删除清除当前记录、事件、修订、导入元数据、心得与缓存正文，持久附件清理队列由桌面端安全处理并确认。
  旧备份与已导出的文件保留；本地未成功清理的附件在以后连接时重试。
- 导出默认不含软删除记录；如需包含，须由用户在导出对话框中显式勾选。
- 选择导出使用 `RunFilter.run_id` 精确编号集合，不重新应用当前页面其他筛选；目标缺失时整项导出失败，
  答 `ERR_NOT_FOUND`（`export.selection_changed`，`details` 给出 `requested_count` 与 `matched_count`）。
- `history_date` 日期筛选同时携带 UTC 时间边界与 `history_from_day` / `history_to_day` 日历日期。
  已知实际或原站时间使用 UTC 边界；仅有原站日期的记录使用日历日期比较，避免负时区筛选遗漏。
- 历史排序把仅有原站日期的记录按该日在显示时区（设置 › 通用，未选时为本机时区）的第一个时刻排序；这只是查询投影，不写回游戏字段。完成趋势按同一显示时区分桶，只有原站日期的记录在趋势中计入该日期（[statistics-definitions.md](statistics-definitions.md) §12.1）。

## 9. 与“重启后待复核”的关系

进程重启时，未完结记录中未受保护的结果按是否进入过副本收尾：已进入副本的置为
`result = INTERRUPTED`，从未进入副本的置为 `result = CANCELLED_BEFORE_ENTRY`，
两者均为 `detection_confidence = LOW` 并标为待复核，详见 [state-machine.md](state-machine.md) §3.9。
早期版本曾把从未进本的此类记录写成 `INTERRUPTED` 或 `UNKNOWN`，因此无法通过更正来确认这些记录的结果或补充说明；
采集服务启动时将这些记录一次性改记为 `CANCELLED_BEFORE_ENTRY` 并标为待复核，留下一条系统修订。
人工保护在此过程中仍然适用，时间冲突时将结果保留为未知。
早期版本允许撤销重启收尾的系统修订，也允许把自动记录更正为结果未知、没有结束时间且不待复核的形态；
这样的记录被当作仍在进行，既不计入统计，也不出现在待复核中，以后也不会再被收尾。采集服务启动时为这些记录
（未删除、已带有 `PROCESS_RESTART` 事件）一次性加上待复核标记，只改动 `pending_review`，结果、时间与其他字段保持不变，并留下一条系统修订。
这一标记不受人工保护的约束：用户本人在早期版本中清除过待复核标记的记录同样被标记。
上述系统修订都不可撤销（见 §1）。
桌面端按 `pending_review` 将需要确认的记录列为“待复核”。用户可采取两种处理方式：

- 通过 `CorrectRun` 提交实际结果（含 `COMPLETED`），或显式提交 `pending_review=false`，
  并附上理由。该操作清除待复核状态，记录随之移出列表；仅修改备注不会将其移出。
  结果未知且没有结束时间的自动记录须同时补上结束时间或改选实际结果，否则返回 `ERR_BAD_REQUEST`（见 §7）。
- 通过 `SoftDeleteRun` 删除该记录，适用于该次实际上并未进入副本的情形。

**系统自身永远不会把待复核记录自动改为 `COMPLETED`。**

## 10. UI 要求

- 更正对话框必须显示“当前值 → 新值”的对照，以及必填的理由输入框。
- 记录详情页必须设有“修改历史”区域，按时间倒序展示修订链，包括操作者、时间、变更内容与理由。
- 由人工创建或更正过的记录在列表中带有可见标记（`manually_created` / `manually_corrected`），
  使用户能够区分自动记录与人工数据。
- 导出结果必须自带可信度信息。

### 10.1 导出格式（已实现）

**CSV**：UTF-8 编码并**带 BOM**，这是 Excel 正确打开中文副本名的前提；
转义遵循 RFC 4180，含 `,`、`"` 或换行的字段加引号，字段内部的引号写成 `""`；行尾为 `CRLF`。
表头为 19 列，前 17 列顺序保持不变，新列只能追加在末尾，既有列的位置永不变动。
旧 14、16、17 列原生 CSV 仍可导入：

```
date, matched_at, entered_at, ended_at, duty_name, duty_category, job_name,
result, duration, source, manually_corrected, run_id, content_id, job_id,
reflection_mood, reflection_text, joined_in_progress, region, game_build
```

- `date` 取 `entered_at` 在**显示时区**（设置 › 通用，跟随系统时为电脑的时区；以导出时采集服务所用的时区为准）中的
  `yyyy-MM-dd`；`entered_at` 缺失时依次回退到 `matched_at`、`ended_at`。同一行的 `matched_at`、`entered_at`、`ended_at`
  仍是完整的 UTC ISO-8601 时间戳。1.10.1-beta.3 及更早版本导出的 `date` 是 **UTC 日历日**：UTC+8 的用户在当地
  00:00 至 07:59 进行的一场，其 `date` 落在前一天；需要按本地日重新分组这类旧文件时，应依据这三列换算。
  导入不读取 `date`，新旧文件的查重结果相同。
- `duration` 为**整数毫秒**，与 `duration_ms` 同值，留空表示未知。
- `manually_corrected` 取 `0` 或 `1`。
- `reflection_mood` 取 `good` / `ok` / `bad`，导入来源没有心情时可为 `unknown`；`reflection_text` 为心得正文；
  没有心得时两列均为空，字段定义见 [data-model.md](data-model.md) §1.3。
- `joined_in_progress` 取 `1`（中途加入进行中的副本）或 `0`（开局进入），软件没有看到进入方式时为空
  （[data-model.md](data-model.md) §1.5）。
- `region` 保存 `CN / TC / GLOBAL / UNKNOWN` 服务区服；`game_build` 保存原记录游戏版本，未知时为空。
  两者随导入往返保留，跨区相同副本与时间的记录不互判重复。

**防公式注入只作用于自由文本列。** 电子表格会把以 `=`、`+`、`-`、`@`、制表符或回车开头的
单元格当作公式执行。因此，`duty_name`、`duty_category`、`job_name`、`reflection_text`、`game_build`
这五列的内容若以上述字符开头，导出时会在引号**内部**加上一个前导撇号（`'`）。
Excel 与 LibreOffice 均会隐藏该撇号并显示原文；以脚本解析时，需去掉首字符还原原文。

其余 14 列（`date`、`matched_at`、`entered_at`、`ended_at`、`result`、`duration`、
`source`、`manually_corrected`、`run_id`、`content_id`、`job_id`、`reflection_mood`、`joined_in_progress`、`region`）
**原样导出**，不加撇号。这些列的取值来自枚举、UUID 与数字，不可能构成公式。
早期实现对全部 16 列无差别处理，会改写心得中形如 `+1，很顺`、`-记得先清小怪` 的正文，
导致导出结果与 `QueryRuns` 读到的不再是同一份文本。

**JSON**：由契约 `$defs/Run` 对象组成的数组，`revision`、`manually_created`、`soft_deleted`、
`pending_review`、`note`、`reflection` 等全部字段均包含在内。
需要完整可信度信息时应导出 JSON；CSV 的 19 列是面向电子表格的精简视图。

两种导出遵循与 `QueryRuns` **完全相同**的 `RunFilter`，导出范围与列表中可见的范围一致。
导出目录可以选择个人文件夹之外的本地目录，例如其他盘符下的文件夹，该目录须具备写入权限。
UNC 共享、网络映射盘、设备路径及备用数据流仍返回 `ERR_EXPORT_FAILED`；
目录或文件链接的最终位置同样必须是本地路径。已有文件的覆盖规则不变。
