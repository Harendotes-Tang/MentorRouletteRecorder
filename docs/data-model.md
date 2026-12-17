# 数据模型 / Data Model

本文档描述本软件所用 SQLite 数据库的表结构、约束、索引与数据保留策略，
面向参与开发、评审与数据核对的读者。
表结构以 `migrations/` 下的迁移脚本为准。本文档为主要的表给出列表；只以文字说明的表（候选观察与核对、导入来源与批次、
回收站与清理队列、请求墓碑、提醒与宏等），其列、`CHECK`、索引与触发器一律以对应的迁移脚本为准。

存储引擎：**SQLite**（通过 `Microsoft.Data.Sqlite`）。
文件位置：`%LOCALAPPDATA%\MentorRecorder\mentor_recorder.db`（开发构建的桌面端改用
`%LOCALAPPDATA%\MentorRecorder-dev\mentor_recorder.db`，见 [architecture.md](architecture.md) §2.3）。
数据库文件可由 `--db <path>` 单独指定，也可由环境变量 `MR_DATA_DIR` 连同日志、备份、
默认导出目录一并迁移（见 [architecture.md](architecture.md) §2.3）；以管理员身份运行时只能使用默认位置
（[privacy-boundary.md](privacy-boundary.md) §4.4）。
只有 `MentorRecorder.Collector.exe` 打开写连接，Desktop 端**永不**直接访问数据库。

连接参数：`journal_mode = WAL`、`synchronous = FULL`、`foreign_keys = ON`、
`busy_timeout = 5000`（超时后返回 `ERR_DB_BUSY`）。
**例外**：实时抓包写入把**两项**预算一起降到 1 秒，分别是 SQLite 自身的 `busy_timeout`，
以及驱动层的命令超时（`SqliteConnection.DefaultTimeout`，事务的 `BEGIN IMMEDIATE`
同样受其限制）。只降低 `busy_timeout` 无效：SQLite 等待锁的时限到期并返回 BUSY 之后，
Microsoft.Data.Sqlite 仍会自行重试至命令超时（默认 5 秒）为止，3 次尝试合计接近 15 秒。
同时降低两项超时之后，3 次重试合计约 3 秒。数据库被外部占用时，`GetCurrentRun` 一类 IPC 请求
不会被解析线程阻塞十余秒。人工变更仍使用 5000 ms。
上述 1 秒预算从实时写入取得进程内的写连接锁之后才开始计算。取锁之前的等待由长时间的工作让步来限定：
历史批量变更（`BatchMutateRuns`）、区服迁移及其预览、永久删除、历史保留期清理与导入提交（`CommitRunImport`）在逐条处理之间检查，
实时写入已等待 200 ms（`SqliteDatabase.LiveCaptureYieldAfterMs`）时整个事务回滚并答可重试的 `ERR_DB_BUSY`
（导入提交的文案键为 `import.commit.yielded_to_recording`，其余为 `history.batch.yielded_to_recording`），实时写入随即取得锁。
单条更正（`CorrectRun`，包括 `region_assignment`）不让步。
"实时写入"指抓包线程处理一条报文期间的全部写库：语义事件之外，还包括角色登录识别、解析错误、候选观察记录与共享校准的标记；
另有请求驱动、在管线锁内写库的步骤：状态机的每一步（含确认校准或共享校准码之后的重放）、确认校准本身、
开始抓包时载入角色识别密钥，以及停止抓包时结束进行中的记录；凡持有管线锁期间等待写连接锁的线程都算在内
（[architecture.md](architecture.md) §3.3）。
自动的保留期清理以每小时的定时器检查，每天至多成功执行一次，失败或让步时由下一次定时检查重试（[manual-correction.md](manual-correction.md) §8）。
IPC 读循环上应答的只读请求（状态轮询、历史与统计查询、设置的读取，`MessageDispatcher.ReadOnlyMessageTypes`）等待写连接锁最多 1 秒，
之后答可重试的 `ERR_DB_BUSY`（`database.busy`）；其余请求照常等待（[architecture.md](architecture.md) §3.3）。
备份、CSV / JSON 导出与完整性校验使用各自的只读连接，不占用写连接锁。

## 0. 通用约定

| 约定 | 规则 |
|---|---|
| 时间 | 一律 **UTC ISO-8601 带毫秒**，形如 `2026-09-04T11:22:33.456Z`，以 `TEXT` 存储。绝不存本地时间，绝不存不带毫秒的形式。 |
| 时长 | `duration_ms` 为整数毫秒，来自**单调时钟**（`Stopwatch`）。绝不由两个墙钟时间戳相减得出。手工补录时若只给出起止时间，则由它们计算，并要求结果 `>= 0`。 |
| 主键 | 记录、事件、修订、抓包会话等业务表用 UUID v4 的 `TEXT`（小写带连字符）。例外是整数主键：`character_profiles.profile_id`、`character_identities.identity_id`（`AUTOINCREMENT`）、`schema_migrations.version`，以及单行表的固定键（如 `history_retention_settings.id`、`community_cache.singleton`）。 |
| 布尔 | `INTEGER`，取值 0 或 1，并加 `CHECK` 约束。 |
| 删除 | 先软删除（`soft_deleted = 1`）；保留期内可恢复。已软删除记录可经受控永久清理移除，普通修订仍只追加。 |
| 未知 | 未知即 `NULL`，绝不填占位数值。展示层把 `job_id IS NULL` 显示为 `未知`（自成一类）。 |

## 1. `mentor_runs` —— 一次导随尝试

| 列 | 类型 | 约束 | 说明 |
|---|---|---|---|
| `run_id` | TEXT | PK | UUID |
| `revision` | INTEGER | NOT NULL, `>= 1` | 乐观并发版本号；每次成功变更 +1 |
| `capture_session_id` | TEXT | NULL, FK → `capture_sessions.capture_session_id` | 手工补录为 NULL |
| `region` | TEXT | NOT NULL, IN (`CN`,`GLOBAL`,`TC`,`UNKNOWN`) | 服务区服，与界面语言独立；schema 12 通过前向迁移扩展原约束，schema 13 把 schema 12 之前写下的无区服手工与导入记录归入 `CN`（§4）；手工补录与导入记录之后可由用户以 `move_region` 迁到另一具名区服，已结束的自动记录可由用户以 `CorrectRun.changes.region_assignment` 逐条更正区服（§1.6），这两种修订都不能撤销 |
| `profile_id` | INTEGER | NULL, FK → `character_profiles.profile_id` | 记录所属的角色档案，必须与记录同区服；NULL 表示未分配（schema v14 新增，见 §1.6） |
| `identity_id` | INTEGER | NULL, FK → `character_identities.identity_id` | 匹配成功时登录的角色（§4.3）；未经角色识别写入的记录一律为 NULL。仅供内部使用，不进入 IPC 与导出（schema v15 新增，见 §1.7） |
| `game_build` | TEXT | NULL | 识别到的客户端版本标识 |
| `protocol_profile_id` | TEXT | NULL | 产生该记录所用的协议档案 id；手工补录为 NULL |
| `mentor_roulette_id` | INTEGER | NULL | 判定为导随所依据的 roulette id |
| `content_id` | INTEGER | NULL | 副本 content id；**仅在报文中确实携带该字段时才写入**，绝不由 `territory_id` 反推 |
| `territory_id` | INTEGER | NULL | 地图/区域 id；进本标记不带区域时由 `ZONE_TERRITORY` 播报补齐（[state-machine.md](state-machine.md) §3.11）。用户把副本更正为「未知副本」（`content_id` 显式置空）时随之清空，撤销该次更正时恢复 |
| `duty_source` | TEXT | NULL, IN (`CONTENT_ID`,`TERRITORY`,`MANUAL`) | 副本身份的来源（schema v8 新增，见 §1.4） |
| `duty_name` | TEXT | NULL | 副本名称（本地化，来自 `data/duties/`）；可由 `content_id` 或 `territory_id` 反查。按区域反查只填补空值；进本时若 `content_id` 与记录已有的不同（再次匹配换了副本），名称与分类按新副本重新映射，副本表中查不到时清空旧的自动名称；人工更正过的字段不被覆盖 |
| `duty_category` | TEXT | NULL | 副本分类（如 迷宫挑战 / 讨伐战 / 大型任务） |
| `job_id` | INTEGER | NULL | 职业 id |
| `job_name` | TEXT | NULL | 职业名称；`job_id IS NULL` 时为 `未知` |
| `role` | TEXT | NOT NULL, IN (`TANK`,`HEALER`,`DPS`,`UNKNOWN`) | 由 `job_id` 推导 |
| `matched_at_utc` | TEXT | NULL | 匹配弹窗出现时间 |
| `entered_at_utc` | TEXT | NULL | 进入副本时间。非空即计为 attempt；为空的记录按结果判定，结果既非 `UNKNOWN` 也非 `CANCELLED_BEFORE_ENTRY` 时同样计为 attempt，不分来源（[statistics-definitions.md](statistics-definitions.md) §2） |
| `ended_at_utc` | TEXT | NULL | 结束时间。没有进入时间的记录不得早于 `matched_at_utc`：自动写入时遇到本机时钟回拨，按匹配时间收拢；早期版本写下的结束早于匹配的记录由启动时的一次性改正处理（[state-machine.md](state-machine.md) §3.9） |
| `duration_ms` | INTEGER | NULL, `>= 0` | 单调时钟测得的时长 |
| `result` | TEXT | NOT NULL, IN (`COMPLETED`,`LEFT_OR_ABANDONED`,`CANCELLED_BEFORE_ENTRY`,`DISCONNECTED`,`INTERRUPTED`,`UNKNOWN`) | 结果 |
| `detection_confidence` | TEXT | NOT NULL, IN (`HIGH`,`MEDIUM`,`LOW`,`NONE`) | 自动判定置信度；手工记录为 `NONE` |
| `source` | TEXT | NOT NULL, IN (`AUTO_NETWORK`,`MANUAL`,`IMPORT`) | 数据来源 |
| `contributes_to_goal` | INTEGER | NOT NULL, 0/1, default 1 | 是否计入成就进度 |
| `manually_created` | INTEGER | NOT NULL, 0/1 | 是否为手工创建 |
| `manually_corrected` | INTEGER | NOT NULL, 0/1 | 是否被人工**更正**过：某次 `CorrectRun` 改动了软件已记下的内容后置 1，且不再回退。仅确认待复核记录的结果（`result` / `pending_review` / `contributes_to_goal`）、补上原本为空的职业或副本、或编辑备注，不算更正（`RunMutationRules.OverrulesTheRecord`）。改动角色归属（`profile_id`）与手工补录、导入记录的区服不算更正；改动自动记录由抓包识别的区服（原值不是 `UNKNOWN`，经 `region_assignment`）算更正。1.3.1 之前每次 `CorrectRun` 都置 1；旧数据在采集服务启动时按各自的修订链重新判定（`CorrectedFlagMaintenance`，不产生修订、不改 `updated_at_utc`） |
| `soft_deleted` | INTEGER | NOT NULL, 0/1, default 0 | 软删除标记 |
| `pending_review` | INTEGER | NOT NULL, 0/1, default 0 | 「待复核」标记：记录等待用户确认，来源见 §1.1；标记本身不改动结果（schema v2 新增） |
| `note` | TEXT | NULL | 用户手工填写的备注（schema v2 新增） |
| `deleted_at_utc` | TEXT | NULL, UTC 格式 `CHECK` | 软删除时刻，回收站保留期的计时起点；由触发器随 `soft_deleted` 维护，恢复时清空（schema v10 新增，见 §11） |
| `joined_in_progress` | INTEGER | NULL, 0/1 | 是否中途加入了进行中的副本：`1` 是，`0` 副本在玩家在场时才开始，`NULL` 软件没有看到（schema v11 新增，见 §1.5） |
| `created_at_utc` | TEXT | NOT NULL | 创建时间 |
| `updated_at_utc` | TEXT | NOT NULL | 最近变更时间 |

约束与索引：

```
CHECK (matched_at_utc IS NULL OR entered_at_utc IS NULL OR matched_at_utc <= entered_at_utc)
CHECK (entered_at_utc IS NULL OR ended_at_utc IS NULL OR entered_at_utc <= ended_at_utc)
CHECK (duration_ms IS NULL OR duration_ms >= 0)

INDEX ix_runs_entered      ON mentor_runs(entered_at_utc)
INDEX ix_runs_result       ON mentor_runs(result)
INDEX ix_runs_content      ON mentor_runs(content_id)
INDEX ix_runs_job          ON mentor_runs(job_id)
INDEX ix_runs_live         ON mentor_runs(soft_deleted, entered_at_utc)
INDEX ix_runs_session      ON mentor_runs(capture_session_id)
INDEX ix_runs_pending_review ON mentor_runs(pending_review) WHERE pending_review = 1
INDEX ix_runs_region       ON mentor_runs(region, soft_deleted, entered_at_utc)   -- schema 12
INDEX ix_runs_profile      ON mentor_runs(profile_id, soft_deleted, entered_at_utc)   -- schema 14
INDEX ix_runs_identity     ON mentor_runs(identity_id) WHERE identity_id IS NOT NULL   -- schema 15
INDEX ix_runs_retention    ON mentor_runs(soft_deleted, deleted_at_utc)   -- schema 10

TRIGGER trg_runs_deleted_at_insert   -- 插入已软删除的行且未给 deleted_at_utc 时取 updated_at_utc
TRIGGER trg_runs_deleted_at_update   -- soft_deleted 变化时置为 updated_at_utc 或清空
TRIGGER trg_runs_no_purged_reinsert  -- 已永久删除的 run_id（purged_run_tombstones）不得再次插入
```

各时间列另有 UTC 格式 `CHECK`（`strftime('%Y-%m-%dT%H:%M:%fZ', 列) = 列`），具体见迁移脚本。

违反时间顺序 → `ERR_TIME_ORDER`；`duration_ms < 0` → `ERR_NEGATIVE_DURATION`。

### 1.1 `pending_review` 与 `note`（schema v2）

两列由 `migrations/0002_pending_review_and_note.sql` 追加，`0001_initial.sql` 永不修改
（其校验和是识别篡改的依据，见 [migrations/README.md](../migrations/README.md)）。

- `pending_review = 1` 表示这条记录的结果尚未经人工确认：例如由**崩溃恢复**收尾的未完结记录
  （已进入副本的置为 `INTERRUPTED`，从未进入副本的置为 `CANCELLED_BEFORE_ENTRY`，见
  [state-machine.md](state-machine.md) §3.9），或由不声明 `DUTY_RESULT` 的档案在离开副本前没有收到通关结算时
  置为 `UNKNOWN`（§3.10）；全部来源见 [statistics-definitions.md](statistics-definitions.md) §12。
  待复核不等于结果未知：生成记录的校准事后被撤下时，记录只加上该标记，原结果（可能是 `COMPLETED`）不变，
  照常计入统计与成就进度。非历史导入且具备统计资格的记录中，该标志是
  `GetDashboardStats.unfinished_pending_review` 的计数依据。此前该口径由
  `result = INTERRUPTED AND detection_confidence = LOW AND manually_corrected = 0` 推断，
  现已改为直接读取该列，不再通过置信度间接判断待复核状态。
- 普通采集不会自行清除该标记。用户通过 `CorrectRun` 提交结果或显式设置
  `pending_review=false`，以及 `SoftDeleteRun`（软删除该记录），会将其置 0。
  仅更正备注等其他字段时，待复核标记保留；人工字段保护读取 `run_revisions`，
  不以历史标记冻结整行。
- 历史导入不因未知游戏时间进入总览待复核。升级时，兼容维护仅依据明确导入来源、导入元数据或
  IMPORT 创建修订恢复导入身份，并审计清除旧的时间缺口标志；不会据缺进本时间猜测导入身份或改写结果。
  该导入兼容维护修订不能撤销，缺失事实仍显示「待补充」。
  旧记录被重启收尾误改为取消或中断时，仅在同库完整 IMPORT 初值、连续系统修订、对应重启事件与当前末态
  都证明该误写且无人为游戏字段决定时，恢复审计中的已知结果及被误写的时间字段；保留其他人工编辑。
  审计缺失、损坏、断链或冲突时不恢复结果，外部备份中的缺失链不能用于推断。
- `note` 是用户在更正对话框中手工填写的本地备注文本，永远不来自抓包内容，也不离开本机。

迁移 0002 会把历史上符合旧口径的记录回填为 `pending_review = 1`，因此升级前后
"待复核"的条数一致。

### 1.2 契约中的对应字段

`contracts/ipc-v1.schema.json` 的 `$defs/Run` 是 `additionalProperties: false`，
而本实现在 `Run` 载荷中输出 `pending_review` 与 `note`。
契约**已经**声明了这两个属性（连同 `CreateManualRunRequest` 与
`CorrectRunRequest.changes` 里的 `note`），逐条记录见
[`../contracts/CHANGELOG.md`](../contracts/CHANGELOG.md)。

`Run` 载荷另有可选布尔字段 `review_confirmed`（「已确认」）。它**不是数据表列**，没有迁移，由采集服务读取
该记录的全部 `run_revisions`（§3，系统修订也在内）按从旧到新的顺序推出：

- **撤销按结构识别。**`actor = USER`、`change_kind = CORRECT`、编号紧接上一条修订，且恰好把上一条修订（无论由谁写入）
  全部改回的修订是撤销：上一条修订除 `manually_corrected` 之外的每一项改动，在撤销中都有同一字段、旧值等于其新值、
  新值等于其旧值的改动（`profile_id` 的新值也可以是 null，即撤销时重置已删除的档案），上一条修订至少有一项这样的改动，
  撤销也不改动其他字段（`manually_corrected` 与重置为 null 的 `profile_id` 除外）。撤销本身永远不是确认修订：
  它切换整条撤销链最终撤回的那条修订是否生效，撤销 B 使 B 失效，撤销这次撤销使 B 重新生效，依此类推；其余修订写入时即生效。
- **确认修订。**不是撤销、`actor = USER`、`change_kind = CORRECT`，至少把 `pending_review` 由 1 改为 0，
  或把 `UNKNOWN` 的结果改为其他值，或把空白（null、空串、`未知` 或 `UNKNOWN`）的职业、副本编号、副本名或进入方式
  （`joined_in_progress`）补上，且没有推翻任何已记录内容（与 `manually_corrected` 同一规则）。
- 存在最近一次确认修订、且它仍然生效时为 true。因此撤销一次确认后为 false，再撤销这次撤销后恢复为 true
  （被找回的确认重新生效，而不是撤销本身算数）；撤销系统修订、撤销玩家把某项清空的修订都不会使它为 true。
  `pending_review = 1` 时恒为 false；该记录有任何一条修订无法读取时同样为 false。
  改角色、迁移区服、删除、恢复与系统修订都不会使它为 true。
- 改动了区服（原区服不是 `UNKNOWN`）的修订推翻了已记录内容，即使同时回答了待复核也不是确认修订；
  手工补录与导入记录的区服只经 `move_region` 改动，那条修订不含任何确认改动，因此这一规则不区分来源。
- 已知局限：系统修订只把 `pending_review` 由 0 改为 1（例如撤下共享档案后标记待复核）之后，紧接着只把它改回 0 的普通确认，
  与撤销那条系统修订在结构上无法区分，因此不显示「已确认」；同时补上结果的常规复核回答不受影响。

带这个字段的是采集服务为显示而返回的 `Run`：`QueryRuns` 的条目，`CreateManualRun`、`CorrectRun`、`UndoRevision`、
`SoftDeleteRun`、`RestoreRun` 应答中的 `run`，实时事件中的 `run`，`ReflectionEntry.run`，`SetRunReflection` 应答中的 `run`，
`GetReflectionSummary.next_pending`，以及 `GetCurrentRun.run`（进行中的记录恒为 false）。导入预览（`PreviewRunImport`）的候选记录
与导出文件不带；旧版采集服务不发送。

### 1.3 `run_reflections` —— 导随心得（schema v3，v9 扩展导入心情）

由 `migrations/0003_run_reflections.sql` 追加，与 `mentor_runs` 是 **1 : 0..1**。

| 列 | 类型 | 约束 | 说明 |
|---|---|---|---|
| `run_id` | TEXT | PK，FK → `mentor_runs(run_id)` ON DELETE CASCADE | 一条记录最多一条心得 |
| `mood` | TEXT | NOT NULL，取 `good` / `ok` / `bad` / `unknown` | 顺利 / 一般 / 糟心；仅 IMPORT 可保留来源未提供的心情 `unknown` |
| `text` | TEXT | NOT NULL，`length BETWEEN 1 AND 2000` | 用户填写的正文，已去除首尾空白 |
| `created_at_utc` | TEXT | NOT NULL | UTC ISO-8601（毫秒） |
| `updated_at_utc` | TEXT | NOT NULL | UTC ISO-8601（毫秒） |

`INDEX ix_run_reflections_updated ON run_reflections(updated_at_utc DESC)`。

不将其实现为 `mentor_runs` 上的两列，原因是**心得由用户自行撰写，不是抓包得到的事实**。
因此，写入心得时：

- **不**递增 `mentor_runs.revision`，**不**追加 `run_revisions`，也**不需要** `reason`，
  因为没有任何"被更正的观测值"需要留痕；
- 允许写在**软删除**的记录上，因为用户记述的是当时发生过的事，而不是在编辑一条已丢弃的记录；
- `text` 经 `Trim()` 后为空即表示**删除**这条心得（`SetRunReflection` 的一条消息同时承担写入与清空）。

按 `request_id` 幂等，与其他变更消息共用 `ipc_idempotency` 表与同一套指纹规则
（见 §7.1）。写入成功后 Collector 发布 `stats_invalidated`（`message = "reflection_changed"`）
与 `run_updated` 两个实时事件。

`$defs/Run` 的 `reflection` 属性由该表填充。**每一处**序列化 Run 的位置都会带上它，
没有心得时取值为 `null`。填充发生在 `RunRepository` 读取行的位置，而非五处序列化位置。

### 1.4 `duty_source` —— 副本身份的来源（schema v8）

由 `migrations/0008_run_duty_source.sql` 追加一列，不改动 0001–0007 及其校验和。

| 取值 | 含义 |
|---|---|
| `CONTENT_ID` | 报文里带了明确的 `content_id`（弹窗或进本标记） |
| `TERRITORY` | 由观察到的 `territory_id` 经本地副本表反查而来 |
| `MANUAL` | 由人工新增或更正填写 |
| `NULL` | 这条记录还没有任何副本身份，或者是 0008 之前写入的历史行 |

引入该列的原因是：`ZONE_TERRITORY` 的字段偏移尚未在副本内负载上核实。此前
`SetDuty` 会把由 `territory_id` 反查出的 `content_id` 写入 `content_id` 列，
一个错误的偏移足以污染副本统计。现在**自动写入只保存 `territory_id` 与显示用的
名称、分类**，`content_id` 保持 `NULL`，该列用于说明这条记录的副本身份来自何种依据。

副本统计因此按副本身份聚合：带 `content_id` 的记录按 `content_id` 聚合；只有 `territory_id` 时，
若本地副本表中该区域只对应一个副本（只查该记录所属区服），归入那个副本的 `content_id`，
与观察到内容编号的记录同属一行；该区域对应多个副本时按 `territory_id` 单独成行。
`territory_id` 位于独立的键空间，不会与任何 content id 冲突。按区域唯一反查归入的那一组在
IPC 中返回副本表给出的 `content_id`，区域对应多个副本的那一组返回 `content_id: null`，
名称均取自本地副本表。见 [statistics-definitions.md](statistics-definitions.md) §10。

**该列不进入 IPC。** `$defs/Run` 未变，`MentorRun.DutySource` 带 `[JsonIgnore]`，
界面、实时事件与导出中均不包含该列。它只是本机数据库中供维护者排查偏移的来源标注，
也不单独产生一条修订。

### 1.5 `joined_in_progress` —— 是否中途加入进行中的副本（schema v11）

由 `migrations/0011_run_joined_in_progress.sql` 追加一列，不改动 0001–0010 及其校验和。

| 取值 | 含义 |
|---|---|
| `1` | 进本后，副本的导演报文先报告了剩余时间而没有宣布开始：副本在进入之前已经开始，玩家是中途加入的 |
| `0` | 进本后，副本的导演报文先宣布了开始：副本在玩家在场时才开始 |
| `NULL` | 软件没有看到：两种报文都没有收到（例如进本后很快离开、抓包在副本中停止）、绑定的档案不比较这两种报文（繁中服）、0011 之前写入的历史行、人工补录时没有填写 |

两种导演报文按内容识别（[protocol-profile-format.md](protocol-profile-format.md) §13），状态机在 `ENTERED_DUTY`
期间只写一次，之后不再改动（[state-machine.md](state-machine.md) §3.14）。该列**进入 IPC**（`$defs/Run.joined_in_progress`，
每条记录都带，`NULL` 以 `null` 传输），可由 `CorrectRun` 更正、由 `CreateManualRun` 填写：填入原本为 `NULL` 的值
不算更正（不置 `manually_corrected`），改掉软件记下的值算更正（[manual-correction.md](manual-correction.md) §7）。
自动写入与人工更正的先后由 `ManualRunFieldProtection` 按修订链处理，与其他字段相同。

统计口径见 [statistics-definitions.md](statistics-definitions.md) §12.2：按尝试计数，占比的分母是该列非空的尝试。
CSV 导出在末尾追加同名列（`1` / `0` / 空），备份与 JSON 导入接受同名字段。

### 1.6 `profile_id` —— 记录所属的角色档案（schema v14）

由 `migrations/0014_character_profiles.sql` 追加一列，并建立索引 `ix_runs_profile(profile_id, soft_deleted, entered_at_utc)`。

| 取值 | 含义 |
|---|---|
| 档案编号 | 记录属于该角色档案（§4），计入该档案的成就进度 |
| `NULL` | 未分配：记录仍属于它的区服，出现在该区服的列表与次数类统计中，但不计入任何档案的进度 |

写入规则：

- **创建时确定。**自动记录在匹配成功、写入该行时取所属区服的「当前档案」；采集服务区分出这一场所属的角色时，
  改取该角色绑定的档案，角色尚未绑定时为未分配（§1.7、[state-machine.md](state-machine.md) §3.1）；手工补录与导入取请求指定的档案
  （`CreateManualRun.profile_id` / `CommitRunImport.profile_id`），未指定时同样取当前档案。区服尚无档案时先按默认值
  建立一个。因此在只有一个档案、且没有尚未绑定的角色（§4.3）的区服里，新建的记录都属于它；不属于任何档案的记录只来自
  用户自己把记录改为未分配（或撤销一条指向已删除档案的归属修订），以及角色识别遇到尚未绑定的角色或无法确定这一场所属的角色（§1.7），这样的记录以 `RegionalAchievement.unassigned_run_count` 计数，
  桌面端此时即使区服只剩一个档案也照常显示角色相关的入口，供用户重新分配。
- **之后不随当前档案改变。**延迟到达的结算、崩溃恢复与人工更正都不改这一列：切换当前档案之后，
  先前匹配的那一场仍记在匹配时的档案名下（[state-machine.md](state-machine.md) §3.1）。
- **只由用户改动。**`BatchMutateRuns` 的 `assign_profile` 把选中的记录改到指定档案或改为未分配，每条记录追加一条
  `CORRECT` 修订，差异只有 `profile_id`；它不是对记录事实的更正，不置 `manually_corrected`，也不改动任何档案的基数
  （[manual-correction.md](manual-correction.md) §1）。撤销这条修订时，
  若修订记下的旧档案已被删除，记录改为未分配。被 `assign_profile` 改动归属的记录在同一事务中清除 `identity_id`（§1.7）。
  `BatchMutateRuns` 的 `move_region`（schema 16 起）把选中的手工补录与导入记录迁到另一具名区服（`CN`、`TC` 或 `GLOBAL`）
  的指定档案：每条记录追加一条 `CORRECT` 修订，差异为 `region` 与 `profile_id`，同样不置 `manually_corrected`，并清除 `identity_id`；
  已删除的记录、抓包记录、混合来源区服的选择、目标区服已有相同记录，以及其他区服的档案均被拒绝。确认已计入目标起始次数的通关数
  （`baseline_overlap`）大于 0 时，在同一事务中从目标档案的基数中扣除并追加基数审计（§4.2）；来源档案的基数不变。
  这条修订不能撤销（`ERR_UNDO_NOT_ALLOWED`，[manual-correction.md](manual-correction.md) §1）。
  已结束的自动记录可经 `CorrectRun.changes.region_assignment` 逐条更正区服及角色，沿用同样的区服一致性、查重和计数规则：
  差异为 `region` 与 `profile_id`，同一事务中清除 `identity_id`（§1.7）并按 `baseline_overlap`（0 或 1）扣减目标档案的基数。
  与 `move_region` 不同，它改动的是软件识别的事实，因此置 `manually_corrected`（原区服为 `UNKNOWN` 时除外），
  这条修订不算确认（§1.2）。它同样不能撤销（`mutation.undo.automatic_region`）。当时识别的区服保存在原抓包会话中。
  唯一的例外是角色登记：用户说明一个尚未绑定的角色属于哪个档案时，该角色名下仍为未分配的记录随之归入该档案，
  不写修订（§1.7）。
- **区服一致由数据库保证。**触发器 `trg_runs_profile_region_insert` / `trg_runs_profile_region_update` 拒绝把记录
  写到其他区服的档案名下；外键使仍有记录引用的档案无法删除。

该列**进入 IPC**（`$defs/Run.profile_id`，每条记录都带，未分配以 `null` 传输），`RunFilter.profile_id` /
`profile_unassigned` 按它筛选。它是本地档案的自增编号，不是游戏内的任何标识（[privacy-boundary.md](privacy-boundary.md) §5）。

### 1.7 `identity_id` —— 匹配时登录的角色（schema v15）

由 `migrations/0015_character_identities.sql` 追加一列，并建立部分索引 `ix_runs_identity(identity_id) WHERE identity_id IS NOT NULL`。

| 取值 | 含义 |
|---|---|
| 角色编号 | 匹配这一场时采集服务区分出的角色（§4.3） |
| `NULL` | 未经角色识别写入：0015 之前写入的全部记录、手工补录、导入，以及写入时不区分角色的自动记录（繁中服与未知区服、关闭了角色识别、本次抓包会话没有可用的密钥、本次会话没有认出任何登录报文、匹配报文所在的连接在本会话中没有登录报文或记录不来自某条连接（此时记录同时为未分配），或该区服已记下 64 个角色而这是又一个未见过的角色）；此外还有被用户以 `assign_profile` 改动过归属、以 `move_region` 迁过区服、以 `CorrectRun.changes.region_assignment` 更正过区服，或其角色在密钥更换时被删除的记录 |

写入规则：

- **只在创建时写入。**自动记录与该行在同一事务中写入（[state-machine.md](state-machine.md) §3.1），之后只会被置空，不会改为另一个角色：
  - 用户以 `BatchMutateRuns` 的 `assign_profile` 改动这条记录的归属（改到某个档案或改为未分配）时，在同一事务中置空。
    用户亲手作出的归属取代自动标记，之后对该角色的登记不再移动这条记录。归属未改变的选中记录不受影响。
  - 用户以 `move_region` 把这条记录迁到另一区服时，在同一事务中置空。
  - 用户以 `CorrectRun.changes.region_assignment` 更正这条已结束自动记录的区服时，在同一事务中置空；之后对原角色的登记不再移动它。
  - 在其他密钥下记下的角色被删除时（§4.3），指向它们的记录置空，`profile_id` 保持不变。
- **用途是让迟到的登记找到记录。**角色尚未登记（待登记或不统计）时，记录的 `profile_id` 为 `NULL`。用户说明该角色属于哪个档案时
  （`ResolveCharacterIdentity` 的 `BIND`，或带 `identity_id` 的 `CreateCharacterProfile`），`identity_id` 等于该角色且 `profile_id`
  仍为 `NULL` 的全部记录（含回收站）在同一事务中归入该档案。这是延迟到达的自动归属，不是对记录的编辑：不追加修订，
  不改 `revision` 与 `updated_at_utc`，不置 `manually_corrected`；此前已由用户分配到某个档案的记录不受影响。
- **该列不进入 IPC。**`$defs/Run` 没有对应字段，界面不显示，CSV 与 JSON 导出不包含它，从备份导入的记录也不带入它。
  数据库备份是完整副本，因此包含该列。

## 2. `run_events` —— 一次尝试内的事件轨迹

该表用于解释判定结果的成因，同时用于诊断。**只存元数据，不存报文正文。**

| 列 | 类型 | 约束 | 说明 |
|---|---|---|---|
| `event_id` | TEXT | PK | UUID |
| `run_id` | TEXT | NOT NULL, FK → `mentor_runs` ON DELETE RESTRICT | 所属记录 |
| `sequence` | INTEGER | NOT NULL, `>= 0` | 记录内单调递增 |
| `occurred_at_utc` | TEXT | NOT NULL | 事件时间 |
| `monotonic_offset_ms` | INTEGER | NOT NULL, `>= 0` | 相对该记录起点的单调时钟偏移 |
| `event_type` | TEXT | NOT NULL | 如 `CONTENT_FINDER_POP` / `ZONE_INITIALIZATION` / `DUTY_RESULT` / `PROCESS_RESTART` |
| `from_state` | TEXT | NULL | 迁移前状态 |
| `to_state` | TEXT | NULL | 迁移后状态 |
| `confidence` | TEXT | NOT NULL | `HIGH` / `MEDIUM` / `LOW` / `NONE` |
| `detail_json` | TEXT | NULL | 结构化元数据（**不含负载**，见下） |
| `event_key` | TEXT | NULL | 去重键；非空时在表内唯一 |

`detail_json` 允许的内容：opcode 编号、方向、报文长度、被解析出的 id 型字段
（`content_id`、`territory_id`、`roulette_id`、`job_id`）、档案 id，以及副本导演报文携带的秒数
（`DUTY_COMMENCED` 的 `time_limit_seconds`、`DUTY_TIME_REMAINING` 的 `remaining_seconds`），
以及观测缺口事件丢失的观测条数（`dropped_count`）。
**禁止**：原始字节、十六进制转储、字符串聊天内容、角色名、任何其他玩家的信息。

```
UNIQUE (run_id, sequence)
INDEX ix_events_run ON run_events(run_id, sequence)
UNIQUE INDEX ux_events_key ON run_events(event_key) WHERE event_key IS NOT NULL
```

## 3. `run_revisions` —— 只追加的审计表

每次普通变更写一行，不 UPDATE 或 DELETE（含软删除与恢复本身）。schema v10 的永久清理事务
通过指定 `run_id` 的临时授权删除对应整条修订链，普通写操作不具备该授权。

| 列 | 类型 | 约束 | 说明 |
|---|---|---|---|
| `revision_id` | TEXT | PK | UUID，即 IPC 返回的 `audit_event_id` |
| `run_id` | TEXT | NOT NULL, FK → `mentor_runs` | |
| `revision` | INTEGER | NOT NULL, `>= 1` | 本次变更后的 `mentor_runs.revision` |
| `changed_at_utc` | TEXT | NOT NULL | |
| `change_kind` | TEXT | NOT NULL, IN (`CREATE_AUTO`,`CREATE_MANUAL`,`CORRECT`,`SOFT_DELETE`,`RESTORE`,`IMPORT`) | |
| `actor` | TEXT | NOT NULL, IN (`USER`,`SYSTEM`) | |
| `reason` | TEXT | NULL | `CREATE_MANUAL` / `CORRECT` / `SOFT_DELETE` / `RESTORE` 必填，去除首尾空白后长度为 1–500，否则 `ERR_REASON_REQUIRED` |
| `request_id` | TEXT | NULL | 触发本次变更的 IPC `request_id`，用于幂等 |
| `changes_json` | TEXT | NOT NULL | `[{"field":…,"old_value":…,"new_value":…}]`；`CREATE_*` 为全量初值 |

```
UNIQUE (run_id, revision)
UNIQUE (request_id)                 -- 幂等：同一 request_id 只能产生一次变更
INDEX ix_revisions_run ON run_revisions(run_id, revision)
```

`revision = 1` 一定是 `CREATE_AUTO` / `CREATE_MANUAL` / `IMPORT`。

## 4. `character_profiles` —— 角色档案：成就目标与基线

每个服务区服可以保存多个角色档案，每个档案有各自的目标与基数，支持用户从中途开始使用本软件；
一条记录至多属于一个档案（§1.6）。只有一个角色的用户始终只有一个档案，记录全部计入它；升级前就存在的档案可以请玩家起一次名字（§4.4）。

| 列 | 类型 | 约束 | 说明 |
|---|---|---|---|
| `profile_id` | INTEGER | PK, AUTOINCREMENT | 本地档案编号。删除后不再复用：修订记录里保存着记录曾经所属的档案，复用编号会在撤销时指向另一个角色 |
| `region` | TEXT | NOT NULL, IN (`CN`,`TC`,`GLOBAL`,`UNKNOWN`) | 档案所属服务区服，建立后不可更改（触发器 `trg_character_profiles_region_fixed`） |
| `display_name` | TEXT | NOT NULL, default `''`，长度 `<= 24`，同一区服内唯一 | 用户填写的显示名称，如「大号」「小号」。软件自行建立的档案（升级时接收区服原有记录的档案、区服的第一个档案）名称为空，由桌面端显示为「原有记录」。**不从游戏读取角色名** |
| `is_current` | INTEGER | NOT NULL, 0/1；部分唯一索引保证每个区服至多一个 1 | 当前档案：不区分角色时，新建的记录记在它名下；区分角色时，已绑定的角色登录或为它创建记录时把它的档案设为当前档案（§4.3）；延后重放的匹配属于已经下线的角色时，记录仍归那个角色，但不改当前档案 |
| `goal_count` | INTEGER | NOT NULL, `>= 1`, **default 2000** | 目标次数 |
| `baseline_completed_count` | INTEGER | NOT NULL, `>= 0`, default 0 | 该角色开始使用本软件之前已完成的次数（用户自报）。计入进度的已记录完成不论何时结束，全部叠加在其上 |
| `baseline_effective_at` | TEXT | NOT NULL | 基数最近一次改变的时间（UTC），从未改变时为建立该档案的时间；只作记录，不参与进度或任何统计。只在基数改变时更新为请求中的时间；只改目标或重新填入同一基数时保持不变（[statistics-definitions.md](statistics-definitions.md) §4）。1.5.0 及更早版本每次保存都会改写它，这些版本写入的值可能是最近一次保存的时间，升级后保持原样 |
| `created_at_utc` | TEXT | NOT NULL | 建立时间；由 0014 迁入的档案为迁移执行的时间 |
| `updated_at_utc` | TEXT | NOT NULL | |

规则：

- 采集服务启动时为国服与繁中服各保证一个档案；其他区服在写入第一条记录或第一次保存目标、基数时建立。
  一个区服至少保留一个档案，至多 16 个。
- 档案由 `CreateCharacterProfile`、`UpdateCharacterProfile`（改名、设为当前）与 `DeleteCharacterProfile` 管理，
  三者都按 `request_id` 幂等。删除只接受既不是当前档案、也不是区服最后一个档案、且名下没有任何记录
  （含回收站）的档案：记录要先由用户改到其他档案，归属的每次变化因此都有修订可查。
  schema 15 起，`CreateCharacterProfile` 可带 `identity_id`，把一个尚未绑定的角色在同一事务中绑定到新档案；
  `UpdateCharacterProfile` 可带 `forget_identities`，把绑定到该档案的角色恢复为待登记；删除档案时，绑定到它的角色同样恢复为待登记（§4.3）。
- 目标与基数由 `UpdateAchievementBaseline` 修改：带 `profile_id` 时改该档案，否则改 `region`（缺省 CN）的当前档案。

schema 14（`0014_character_profiles.sql`）以本表取代按区服一行的 `achievement_settings`：每个区服原有的目标、基数与
基数修改时间迁入一个名称为空的当前档案，只有记录而没有设置行的区服按默认值（目标 2000、基数 0）建立档案；
该区服的全部记录（含回收站）的 `profile_id` 指向这个档案，基数修改历史改按档案保存（见下）。迁移不写修订、
不改 `updated_at_utc`，升级前后各区服的目标、基数与进度逐项相等。旧表随后删除。

### 4.1 区服划分的由来（schema 12、13）

schema 12 将旧单行设置归入 CN，TC 初始基数为 0；不复制基数。
schema 13（`0013_legacy_region_cn.sql`）再把没有抓包会话、且创建时间（`created_at_utc`）早于 `schema_migrations`
中第 12 版应用时间的 `UNKNOWN` 记录（即 1.8.0 及更早版本写下的手工补录与无区服列的导入）归入 `CN`：
这些版本只服务国服，这些通关原本计入唯一的成就，「已包含」导入的扣减也随旧基数归入了 CN。数据库升到 12 之后才创建的
`UNKNOWN` 记录是在区服划分之后有意选择的「未知区服」，保持不变；同一次升级从 11 直接到 13 时，第 12 版的应用记录先于 0013
在同一事务中写入。该迁移只改 `region` 一列，不写修订、不改 `updated_at_utc`；采集记录保留其会话记下的区服。
各区服成就进度独立，全部视图分别展示。

### 4.2 基数修改历史

基线的每次修改都必须带 `reason`，并写入 `application_settings` 中该档案的审计键
`achievement.baseline_history.profile.<profile_id>`（JSON 数组，每个档案最多保留最近 100 条）；
schema 13 及更早按区服保存的键 `achievement.baseline_history`（国服）与 `achievement.baseline_history.<REGION>`
由 0014 改名到接收该区服设置的档案名下。删除档案时其历史一并删除，其中的请求编号先记入幂等表（§7.1）。
审计键的内容无法解析时按空历史读取，但下一次修改不覆盖原文：原文以 JSON 字符串原样另存到
`achievement.baseline_history.profile.<profile_id>.unreadable.<audit_event_id>`，新的历史从这次修改开始；
另存的副本不被读取，删除档案时一并删除。
`UpdateAchievementBaseline` 返回 `audit_event_id`。保存时，目标与基数均未发生变化则不算修改：
除用于重发判定的幂等记录外不写入任何内容，返回的 `audit_event_id` 是写下当前值的那条审计记录的编号
（审计记录中没有这样一条时为新编号）。

### 4.3 `character_identities` —— 角色识别：采集服务见过的角色（schema v15）

由 `migrations/0015_character_identities.sql` 新增。采集服务在国服与国际服的游戏流量中按登录报文区分登录的角色
（[state-machine.md](state-machine.md) §3.1），每个见过的角色一行，记下它是哪个档案。行中不含任何游戏内标识的原值，也不含角色名。

| 列 | 类型 | 约束 | 说明 |
|---|---|---|---|
| `identity_id` | INTEGER | PK, AUTOINCREMENT | 本地编号，删除后不再复用 |
| `region` | TEXT | NOT NULL, IN (`CN`,`TC`,`GLOBAL`,`UNKNOWN`) | 见到该角色时所在的服务区服 |
| `key_id` | TEXT | NOT NULL, 长度 1–16 | 计算 `digest` 所用密钥自身的指纹（8 位十六进制），用于识别并删除在其他密钥下写入的行 |
| `digest` | TEXT | NOT NULL, 长度恰为 32 | 角色永久标识的带密钥摘要：登录报文负载前 8 字节的 HMAC-SHA256 的前 32 位十六进制（[privacy-boundary.md](privacy-boundary.md) §5） |
| `profile_id` | INTEGER | NULL, FK → `character_profiles.profile_id` | 该角色绑定的档案；NULL 表示尚未绑定 |
| `ignored` | INTEGER | NOT NULL, 0/1, default 0 | 1 表示用户选择不为该角色统计进度 |
| `first_seen_at_utc` | TEXT | NOT NULL | 第一次记下该角色的时间 |
| `last_seen_at_utc` | TEXT | NOT NULL | 最近一次见到该角色登录的时间 |

约束与索引：

```
CHECK (profile_id IS NULL OR ignored = 0)
UNIQUE INDEX ux_character_identities_digest  ON character_identities(region, key_id, digest)
INDEX ix_character_identities_profile        ON character_identities(profile_id) WHERE profile_id IS NOT NULL
```

触发器 `trg_character_identities_region_insert` / `trg_character_identities_region_update` 拒绝把角色绑定到其他区服的档案。
一个档案可以绑定多个角色：同一角色也可能以另一个标识出现。

一行的三种状态由 `profile_id` 与 `ignored` 决定：

| 状态 | 条件 | 该角色的新记录 |
|---|---|---|
| 已绑定 | `profile_id` 非空 | 归入该档案；该角色登录或为它创建记录时，该档案成为区服的当前档案 |
| 待登记（`PENDING`） | `profile_id IS NULL AND ignored = 0` | 未分配，等待用户说明它是哪个档案 |
| 不统计（`IGNORED`） | `ignored = 1` | 未分配，不再询问 |

规则：

- **何时写入。**采集服务认出一个从未见过的角色的登录报文（[state-machine.md](state-machine.md) §3.1）时立即记下；
  登录时未能记下的，最迟在为它创建记录的那个事务中记下。区服只有一个档案（或尚无档案）且尚未记下任何角色时，第一个角色直接绑定到该档案，
  其记录立即计入；该档案在 `character_profile_registrations` 中待起名时，同时把这个角色作为询问对象（§4.4）。其他情况下记为待登记。
  两种情况都发布 `stats_invalidated`，桌面端据此重新读取统计。
  每个区服至多记下 64 个角色；超出后再出现的新角色不记下，其记录为未分配。
- **用户的回答。**`ResolveCharacterIdentity` 的 `BIND` 把尚未绑定（待登记或不统计）的角色绑定到同区服的档案，
  并按 §1.7 归入该角色未分配的记录；不改动任何档案的基数。已绑定的角色被拒绝，唯一的例外是一次性登记：
  `BIND` 带 `display_name` 时，确认正就该档案询问的角色（已绑定的也可以）属于该档案并为档案命名（§4.4）。
  `IGNORE` 把尚未绑定的角色设为不统计；`ASK_AGAIN` 把不统计的角色恢复为待登记。
  `CreateCharacterProfile.identity_id` 在新建档案的同一事务中完成同样的绑定。
  绑定本身不改变区服的当前档案。采集服务在应答之前重新核对本次抓包会话最近一次登录的角色（[state-machine.md](state-machine.md) §3.1）：
  该角色已绑定到某个档案时，该档案成为当前档案。因此，对正在游玩的角色的回答立即生效；对其他角色的回答不改变当前档案；
  游戏未运行时当前档案不变，直到该角色下次登录或下次为它创建记录。
  `UpdateCharacterProfile.forget_identities` 与 `DeleteCharacterProfile` 把绑定到该档案的角色恢复为待登记，已有记录的归属不变。
  这些请求都按 `request_id` 幂等（§7.1）。
- **密钥。**`digest` 所用的密钥保存在数据库所在文件夹的 `character-identity.key` 中（[privacy-boundary.md](privacy-boundary.md) §5）。
  采集服务在每次抓包会话开始时读取密钥（会话开始之后才开启角色识别或才得知区服时，改在第一次认出登录报文时读取），
  每个会话只读一次；读到可用的密钥后，先删除 `key_id` 与之不同的全部行（并先把指向这些行的记录的
  `identity_id` 置空），再开始比较。这样的行只在密钥文件被替换或重新生成之后出现。现行的密钥指纹还包含摘要方案标记 `login-identifier.v1`，
  因此 1.9.0-beta.3 测试构建（按段头编号计算摘要）写下的行也读作其他密钥下的行，同样被删除。这些记录的 `profile_id` 不变，
  相应的角色再次出现时按「何时写入」重新处理。旧行未能删除时，本次会话不使用密钥。
  密钥文件存在但当前用户无法解密时，不立即替换：连续无法使用的抓包会话数记在设置 `capture.character_identity_key_failures` 中（§6），
  连续 3 次（`KeyFailuresBeforeReplacing`）之后才以新密钥替换该文件；在此之前，以及文件暂时读不到时，本次会话不区分角色，
  新记录归入当前档案。

`identity_id` 是本地自增编号，经 IPC 传给桌面端（`$defs/CharacterIdentity`，列出尚未绑定的角色，以及已绑定、但其档案仍在等待一次性登记的角色）；`key_id` 与 `digest`
不离开采集服务：仓储层没有任何读取它们的方法，IPC、日志、诊断导出、记录导出与共享校准都不包含它们。

### 4.4 `character_profile_registrations` —— 升级档案的一次性登记（schema v16）

由 `migrations/0016_character_registration.sql` 新增。升级前就存在、尚未命名的国服档案（有记录、改过目标或基数，或已绑定角色）
各有一行，表示这个档案还可以请玩家起一次名字。

| 列 | 类型 | 约束 | 说明 |
|---|---|---|---|
| `profile_id` | INTEGER | PK, FK → `character_profiles.profile_id` ON DELETE CASCADE | 待起名的档案 |
| `identity_id` | INTEGER | UNIQUE, NULL, FK → `character_identities.identity_id` ON DELETE SET NULL | 正在就这个档案询问的角色；NULL 表示还没有可问的角色 |

这张表只决定是否询问，不影响记录的归属：区服只有一个档案时，首个认出的角色照常绑定到该档案并立即计入，
同时成为这一行的 `identity_id`。玩家起名（`ResolveCharacterIdentity` 的 `BIND` 带 `display_name`，或在设置中给该档案改名）后删除该行；
玩家说明该角色属于别的档案、不统计，或解除绑定时，改问同区服下一个尚未回答的角色。
schema 16 写入后，旧版本无法打开该数据库（采集服务拒绝版本高于自身的库），升级前的自动备份保留在数据目录的 `backups` 下。

## 5. `schema_migrations` —— 迁移记录

| 列 | 类型 | 约束 | 说明 |
|---|---|---|---|
| `version` | INTEGER | PK | 迁移版本号，单调递增 |
| `name` | TEXT | NOT NULL | 迁移文件名 |
| `checksum` | TEXT | NOT NULL | 迁移脚本内容的 SHA-256，检测被篡改的历史迁移 |
| `applied_at_utc` | TEXT | NOT NULL | |

启动时向前迁移到本程序支持的最高版本（当前为 **20**，`0020_community_source_links.sql`；
逐版说明见 [migrations/README.md](../migrations/README.md)）。若库中版本**高于**本程序支持的版本，
或历史迁移的名称或 checksum 不匹配，则以 `ERR_DB_INTEGRITY` 拒绝启动（进程退出码 3，IPC 管道不会打开）；
错误信息会给出数据库文件位置，提示先把该文件复制一份留底再处理。历史中缺少的版本不导致拒绝，而是补执行该脚本。本软件没有只读模式。

## 6. `application_settings` —— 键值设置

| 列 | 类型 | 约束 | 说明 |
|---|---|---|---|
| `key` | TEXT | PK | 如 `capture.adapter_id`、`capture.region_override`、`update.check_enabled` |
| `value_json` | TEXT | NOT NULL | JSON 编码的值 |
| `updated_at_utc` | TEXT | NOT NULL | |

默认值：`capture.follow_game = true`（未写入时视为开启；
旧键 `capture.autostart` 的初始值仍为 `false`，只有显式取值 `true` 才被视为用户意图）。采集服务启动时仍写入
早期版本的默认项 `ui.language = "zh-Hans"` 与 `tts.enabled = false`，但没有任何代码读取它们：界面语言与播报设置
保存在桌面端的 `desktop.ini` 中。
`capture.character_identification_enabled` 决定是否区分登录的角色（§4.3），未写入时视为开启；它属于抓包设置
（`CaptureSettings` / `UpdateCaptureSettings` 的 `character_identification_enabled`）。关闭后各区服的新记录回到当前档案，
已绑定的角色保留，重新开启后继续使用。
`capture.character_identity_key_failures` 是采集服务自用的计数，不是用户设置：角色识别密钥文件连续无法解密的抓包会话数，
密钥可用时归 0，达到 3 时替换密钥文件（§4.3）。
`capture.region_override` 保存用户手动指定的区服；`capture.region_override_install` 保存这次选择所绑定的那份客户端安装：
空字符串表示已选择、尚未绑定，64 位十六进制为该客户端程序路径（转为大写）的 SHA-256 指纹，不保存路径本身；
缺失或为 `null` 表示未绑定（1.8.x 保存的选择即是如此）。这项绑定仍会写入，但判定区服时不再读取：
手动指定的区服对每一个安装路径不能明确表明区服的客户端都生效。规则见 [capture-diagnostics.md](capture-diagnostics.md) §3。
先行版 1.5.1-beta.1 与 1.5.1-beta.2 曾在启动时检查一次成就基数的 `baseline_effective_at` 并视情况改动，可能留下键
`achievement.baseline_effective_at_checked`，以及基数修改历史（§4.2）中请求标识为
`system:baseline-effective-at-repair` 的一条审计记录。现行版本不再读写前者，后者按普通审计记录对待，两者都不影响进度。
**此表不存放任何凭据、令牌或个人身份信息。**

## 7. `capture_sessions` —— 一次抓包会话

| 列 | 类型 | 约束 | 说明 |
|---|---|---|---|
| `capture_session_id` | TEXT | PK | UUID |
| `started_at_utc` | TEXT | NOT NULL | |
| `ended_at_utc` | TEXT | NULL | 非空表示正常结束；进程崩溃后重启时若仍为 NULL，则其未完结记录标为待复核：已进入副本的转 `INTERRUPTED_PENDING_REVIEW`，从未进入副本的记为 `CANCELLED_BEFORE_ENTRY` |
| `collector_version` | TEXT | NOT NULL | |
| `region` | TEXT | NOT NULL, default `UNKNOWN`, IN (`CN`,`GLOBAL`,`TC`,`UNKNOWN`) | schema 12 重建该表以加入 `TC` |
| `game_build` | TEXT | NULL | |
| `protocol_profile_id` | TEXT | NULL | |
| `profile_status` | TEXT | NOT NULL, default `NONE`, `CHECK` 取值限于右栏 | `NONE` / `UNVERIFIED` / `VERIFIED` / `UNSUPPORTED_BUILD` |
| `adapter_id` | TEXT | NULL | Npcap 设备名 |
| `packets_observed` | INTEGER | NOT NULL, default 0 | |
| `packets_dropped` | INTEGER | NOT NULL, default 0 | 丢失的消息数：有界队列溢出 + 收尾超时放弃的积压（`LostCount`）。两者在诊断日志中分开记录（`dropped` / `abandoned`），只有前者会把进行中的记录降级为"中断" |
| `end_reason` | TEXT | NULL, `CHECK` 取值限于右栏 | `USER_STOP` / `PROCESS_EXIT` / `ERROR` / `UNKNOWN` |

索引：`ix_sessions_open ON capture_sessions(ended_at_utc)`。`started_at_utc` 与 `ended_at_utc` 另有 UTC 格式 `CHECK`，计数列要求 `>= 0`。

**不存储**适配器的 MAC 地址、公网 IP、其他主机地址等可用于识别网络环境的信息；
`adapter_id` 视为不透明标识。

## 7.1 `ipc_idempotency` —— 变更消息的幂等表

| 列 | 类型 | 约束 | 说明 |
|---|---|---|---|
| `request_id` | TEXT | PK | 客户端信封里的 `request_id` |
| `message_type` | TEXT | NOT NULL | 首次应用时的消息类型 |
| `response_json` | TEXT | NOT NULL | 首次成功时的变更快照（含请求内容的**指纹**），用于原样重放；过期的基数、心得、批量变更与角色档案 / 角色识别请求为 JSON 文本 `null`，仅保留已执行标记 |
| `created_at_utc` | TEXT | NOT NULL | UTC ISO-8601（毫秒） |

`INDEX ix_idempotency_created ON ipc_idempotency(created_at_utc)`。

同一 `request_id` 再次到达且请求指纹**相同**时，不重新应用变更，直接回放已保存的结果，
并带上 `idempotent_replay = true`。
指纹**不同**时（同一个 `request_id` 被复用于另一份内容）返回
`ERR_IDEMPOTENCY_CONFLICT`。回放旧结果会使客户端误认为其**新**改动已经生效，
拒绝是唯一安全的处理方式。
该表存**结果快照**与指纹，以及上述这几类请求的轻量已执行标记，不存请求原文。

**结果快照保留期是 24 小时。** 每次写入后按 `created_at_utc` 清理过期响应
（`IdempotencyRepository.RetentionWindow`）。普通请求删除幂等行；
`UpdateAchievementBaseline`、`SetRunReflection` 与 `BatchMutateRuns` 将 `response_json` 改为 JSON 文本 `null`，保留
`request_id`、消息类型及执行时间：基数审计历史有上限、心得没有修订号、批量修订带派生的子编号，三者在快照清理之后
都无法再证明原请求已经执行。角色档案与角色识别的四种请求（`CreateCharacterProfile`、`UpdateCharacterProfile`、
`DeleteCharacterProfile`、`ResolveCharacterIdentity`）同样只留标记、不留快照。包括成功的同值保存，这些标记都跨进程重启保留，
防止旧请求把后续修改的基数（或心得、批量变更、档案）写回旧值，或再次执行。展示用的基数修改历史（§4.2）仍只为每个档案保留最近 100 条；
永久执行标记不保存基数、心得、变更或档案的正文，并随这几类请求的次数增长。

因此“同一 `request_id` 原样重放”的保证只在 24 小时响应窗口内成立。
超过保留期后，`run_revisions.request_id` / `candidate_reviews.request_id` /
`run_import_batches.request_id` 的持久审计，或上述已执行标记，仍证明请求已执行。
此时**不会**再次应用变更，也不会笼统地报告内部错误，而是返回
`ERR_IDEMPOTENCY_CONFLICT`，`details = {conflict: "idempotency", request_id, reason: "RESPONSE_EXPIRED"}`、
`field = "request_id"`，提示调用方换用新的 `request_id` 重发。

基数更新在同一事务内保全旧版仍存在的历史请求标识，再追加/轮转展示历史；
业务写入失败时，这些标记与设置、审计、响应清理一起回滚。
旧版若已同时删除请求响应并轮出历史，该请求的执行证据无法追溯；本实现不会虚构它。

## 7.2 `parser_errors` —— 有界的解析拒绝诊断

| 列 | 类型 | 约束 | 说明 |
|---|---|---|---|
| `error_id` | TEXT | PK | UUID |
| `occurred_at_utc` | TEXT | NOT NULL | UTC ISO-8601（毫秒） |
| `capture_session_id` | TEXT | NULL | 所属抓包会话；离线重放时是测试样本的合成会话 |
| `kind` | TEXT | NOT NULL | 拒绝分类：`E_UNKNOWN_OPCODE` / `E_LEN_MISMATCH` / `E_OFFSET_OOB` / `E_FIELD_CONSTRAINT` / `E_PROFILE_UNSUPPORTED` / `E_INTERNAL`（见 [protocol-profile-format.md](protocol-profile-format.md) §9） |
| `detail` | TEXT | NULL | **非敏感**说明，例如 `ZONE_INITIALIZATION: payload length 12 violates the declared length rule` |

`INDEX ix_parser_errors_time ON parser_errors(occurred_at_utc)`。

**该表中绝不会出现报文正文、角色名或地址。** `detail` 只由解析器自行拼出的
"哪条消息的哪个字段违反了哪条声明的规则"构成，不含从报文中读出的字节。

该表是**有界**的：`ParserErrorRepository` 每次写入后只保留最新的 1000 行，
因此一份错误的档案不会使数据库无限增长。
写入失败不会打断解析循环；丢失的诊断行不再补写，计数仍保留在 `IParserStats` 中。

## 8. 数据保留

- 原始报文：默认不落盘，解析后立即释放；仅显式研究模式允许下述候选负载例外（见 [privacy-boundary.md](privacy-boundary.md) §5.1）。
- `run_events`：随记录长期保留（仅元数据）。
- 诊断日志：按大小滚动，单文件上限 **2 MiB**、最多 **5** 个文件，另按保留天数清理（抓包设置 `log_retention_days`，1–90 天，默认 **7 天**），不含报文正文。
  当前文件无法滚动时最多增长到 **4 MiB**，之后的日志行不再写入（[capture-diagnostics.md](capture-diagnostics.md) §8）。
- 幂等结果快照：**24 小时**（§7.1）。
- 数据库备份：桌面端的"每日自动备份"**默认开启**，每天执行一次：启动后连上 Collector 时，
  以及程序持续运行期间（每小时检查一次日期，跨过零点后的下一次检查即会触发）；当天已有备份
  则跳过，导随进行中（已匹配或已进本）时顺延到这一场结束 5 分钟之后，其间再次匹配则继续顺延。备份写入 `<数据库目录>\backups\`（默认 `%LOCALAPPDATA%\MentorRecorder\backups\`），
  保留最近 **14** 份，超出部分按时间删除；同时清理该目录中遗留超过 1 小时的
  `.mentor-export-*.tmp` 暂存文件。用户显式请求的 `BackupDatabase` 可写入自选路径，
  **本软件一律不清理该目录**。备份是数据库的完整副本，因此可能包含 §8.1 的研究负载，
  不是脱敏产物（见 [privacy-boundary.md](privacy-boundary.md) §8.1）。
- 升级前快照：数据库结构需要升级时，采集服务在执行迁移之前把整个数据库复制为
  `backups/pre_schema_<旧版本>_upgrade_<UTC 时间>_<编号>.db` 并核对副本的完整性；复制或核对失败时不执行迁移，
  采集服务以 `ERR_DB_INTEGRITY`（文案 `startup.pre_upgrade_copy_failed`，点名数据库文件）拒绝启动。
  迁移随后失败并回滚时，数据库文件保持原样，本次刚写出的快照随即删除，因此反复失败的升级不会每次多留一份副本；
  迁移进行中进程被强行结束时，该次快照仍会留下。升级成功后的快照保留升级前的结构，供旧版程序打开，
  不参加上述 14 份的滚动清理，也不会被本软件删除。

### 8.1 候选研究负载

`candidate_observations.payload_hex` 是独立的可空研究列。schema 7 允许最多 512 字节
（1024 个小写 ASCII 十六进制字符），字符数必须与 `payload_length` 一致；超限不截断，
只保留观测元数据。默认关闭，写入前必须同时满足候选验证已开启和明确的合法白名单。
`ZONE_LOAD` 锚点及窗口聚合样本不带负载。普通 IPC 查询、实时事件、日志和诊断不返回该列；
专用证据导出保留正文并如实标记 `contains_raw_payload`，关闭研究后旧证据仍然保留。

schema 17 增加可空的 `player_round_id`。玩家在第二轮卡片上开始后，属于本轮协议档案的观测在入库时取得轮次标识。
玩家导出按轮次与档案读取观测及其复核历史。升级前的观测保持原样，维护者仍可从本地全账本查看。

0007 在一个事务内升级既有 256 字节约束，不修改旧迁移 checksum，不重建观测父表，保留
核对记录的外键与只追加的历史记录。观测保留上限为 20000 条 / 30 天；删除到期观测时清理关联核对。
数据库备份可能包含这些原始负载，不能视为脱敏诊断文件。

## 9. 与 IPC 的映射

schema v9 通过 `migrations/0009_personal_record_import.sql` 增加 `run_import_metadata` 与
`run_import_batches`。前者按 `run_id` 保存来源类型/名称、原站时间原文及可确定的 UTC、导入时间、
唯一的来源指纹和 `mentor_confirmed`；后者保存预览/请求编号、选择指纹和提交回执，支持重启后确认同一批次。
`Run.import_metadata` 是可选投影，`incomplete` 按结果及所需游戏时间字段计算，不是另一份可修改的数据库标志，
也不是是否计数或是否待复核的判断条件。
原站只有日期时保留原文，UTC 未知；原站时间不填入实际匹配、进本或结束时间。
表格来源（XLS、XLSX、CSV 与粘贴的表格）的「开始时间」只有日期而没有时刻时（`yyyy-MM-dd`、`yyyy/M/d` 或
`yyyy.M.d`），该日期不写入 `entered_at_utc`，也不补出零点，而是以 `yyyy-MM-dd` 写入 `source_recorded_at`，
进本时间保持未知；历史排序、日期筛选与完成趋势按该日期处理（[statistics-definitions.md](statistics-definitions.md) §12.1）。
同一行已有原站时间时，与该日期同一天的原值（包括带时刻的）保留不变；日期不同，或原站时间只以 UTC 给出、
无法按本地日期核对时，该行以 `import.row.start_date_source_conflict` 拒绝。
候选中不带时区或偏移的本地游戏时间（`matched_at_utc`、`entered_at_utc`、`ended_at_utc`、`created_at_utc`）
在预览应答的 `candidate` 中保持原文，`run` 中给出按所选时区换算的 UTC；更改时区后重新校验，即按新时区重新换算。
没有 `run_id` 与 `source_key` 的行以自身内容识别：采集服务对该行解析出的各单元格取值（按列名排序、去掉首尾空白、
省略空值）计算哈希，附上它在完全相同的行中的序号，作为默认 `source_key` 计入来源指纹。在表格中增删或移动其他行之后
再次导入，原有的行仍判为重复。此前的版本以整份文件的哈希加行号作为默认键；这种旧键仍会一并计算，并与已保存的来源指纹
及永久清理留下的墓碑核对，此前导入过的文件因此照常识别。职业只能靠中文别名（如「白魔」）或繁中服客户端的职业名（如「騎士」）识别的行，还会按早先版本的职业解析结果再算指纹一并核对
（旧的整文件键与按自身内容计算的键下各一份），早先版本（包括 1.8.0）导入或清理过的这类行因此也照常识别。
「可能重复」（`possible_duplicate`，仍可导入，桌面端不预先勾选）包括：与某条本地记录副本相同，且进本时间相差不超过
1 分钟、原站时间相同，或双方至少一方没有具体时刻而原站日期相同（双方都有职业时职业也须相同）；以及同一批次中与前面
某一行副本、进本时间、原站时间与心得正文都相同且带有具体时刻的行，其 `matching_run_id` 指向前面那一行。
记录的区服取自来源中的 `region` 列（表头也可写作「区服」或「區服」；取值为 国服 / 國服 / 繁中服 / 国际服 / 國際服 /
未知区服 / 未知區服，或 `CN` / `TC` / `GLOBAL` / `UNKNOWN`）。没有该列、单元格留空，或写明 未知区服 / 未知區服 / `UNKNOWN`
的行，采集服务一律按 `UNKNOWN` 预览，候选中两者无法区分；桌面端在第一次读取之后，把这类行（带 `run_id` 的本软件记录除外，
它们保留原有区服）改为默认区服，写明「未知区服」的行也不例外：截图来源（dlog 记录）一律为 `CN`；
其他来源为导入窗口起始页「记录区服」所选的区服（`CN`、`TC` 或 `GLOBAL`；预选总览所选的区服，总览为「全部区服」或「未知区服」时预选 `CN`）。默认值只改候选的 `region`，
不像用户手动改选区服那样清除来源给出的副本编号、领地与类别或确认待复核的识别结果；行的 `source_key` 不变，导入前仍可在预览中修改。
同一行在其他区服下的身份也一并核对：每一行都在自身区服之外的每个区服（`CN`、`GLOBAL`、`TC`、`UNKNOWN`）下各算一份
来源指纹，副本身份与目录事实按该区服重新解析，因此同一行曾以另一区服导入过（例如上一次在预览中改选了区服，或 1.8.0
不带区服导入、经 schema 13 归入 `CN`）时同样能找到，带不带具体时刻都一样。以这些身份命中的本地记录只报告为「可能重复」，
不判为重复或合并；唯一的例外是已经用 `move_region` 迁到该行所在区服的记录：迁移保留原有的来源指纹，同一来源在记录现在的区服再次导入时判为重复。按时间查找相近记录时，只有区服仍为 `UNKNOWN` 的行（命令行或 JSON 调用方，或桌面端导入中保留「未知区服」的候选）
查所有区服；桌面端填入默认区服的行与写明区服的行一样，只在本区服与 `UNKNOWN` 中按时间查找，但指纹仍在其他每个区服下比对；
两个具名区服之间不按时间互判（契约 2026-10-24：跨区相同时间与副本编号不会互判重复）。
来源缺少结果时，导入预览按用户选择默认通关并允许修改；确认本人导随及实际结果后，缺游戏时间的记录
只显示待补充，仍计入完成次数与所属区服的成就。结果未知或未经确认的导入不计统计。
备份导入只合并记录和心得，不复制来源数据库的采集外键、设置或备注附件。
提交带 `deduct_from_baseline = true` 时，同一事务内还会按记录所属区服，把本次新写入且计入进度的通关数从这些记录所属档案的 `character_profiles.baseline_completed_count`
中扣除（最低到 0），并以该提交的请求编号追加基数审计；记录归入 `CommitRunImport.profile_id` 指定的档案（只对该档案所在区服的记录生效），
其余归入各自区服的当前档案。回执的 `baseline_adjustments` 按档案返回扣减与扣减后基数（含 `region` 与 `profile_id`），旧标量保留扣减总数与 CN 当前档案的基数投影
（[statistics-definitions.md](statistics-definitions.md) §4）。

`contracts/ipc-v1.schema.json` 中的 `$defs/Run` 与本表一一对应，
差别仅在于：布尔以 JSON `true/false` 表示；`NULL` 以 JSON `null` 表示；
IPC 不暴露 `run_events.detail_json` 的原始内容，只暴露归纳后的字段；
以及 `$defs/Run.reflection` 来自 `run_reflections`（§1.3）、可选 `import_metadata` 来自导入来源表，而不是 `mentor_runs` 的列；
`mentor_runs.identity_id`（§1.7）不进入 `$defs/Run`。`character_identities`（§4.3）中尚未绑定的行，以及已绑定但其档案仍在等待一次性登记（§4.4）的行，以 `$defs/CharacterIdentity`
出现在 `DashboardStats.identities` 与 `CharacterIdentityResult.identities` 中，只含 `identity_id`、`region`、`state`、两个时间与
`run_count`，不含 `key_id` 与 `digest`。

导出同样包含心得：JSON 导出的每个 run 对象含 `reflection`（对象或 `null`），
CSV 在原有 14 列**之后**追加 `reflection_mood`、`reflection_text` 两列（无心得时为空），
schema 11 起再追加 `joined_in_progress`（`1` / `0` / 空），schema 12 起再追加 `region` 与 `game_build`，共 19 列。列顺序只增不改，
见 [manual-correction.md](manual-correction.md) §10.1。

CSV 的 `date` 列是导出时采集服务**显示时区**中的日期（`SetDisplayTimeZone`，跟随系统时为电脑的时区；
取 `entered_at` / `matched_at` / `ended_at` 里第一个非空的那一个），与完成趋势、历史日历使用同一时区
（[statistics-definitions.md](statistics-definitions.md) §12.1）。同一行的 `matched_at` / `entered_at` / `ended_at`
仍是完整的 UTC ISO-8601 时间戳。1.10.1-beta.3 及更早版本写出的 `date` 是 **UTC 日历日**：对 UTC+8 的用户而言，
当地 00:00 至 07:59 进行的一场，其 `date` 落在**前一天**。导入不读取 `date` 列，新旧两种文件的查重结果相同。
`duty_source`（§1.4）与 `identity_id`（§1.7）不在导出里。

## 11. 回收站与永久清理（schema v10）

本文档没有第 10 节；节号沿用既有编号，以免其他文档的引用失效。

`migrations/0010_history_retention.sql` 增加 `mentor_runs.deleted_at_utc`、默认 30 天的
`history_retention_settings`（0 为永不自动清理）以及索引。旧软删除记录的计时起点为升级时刻，
恢复后时间清空，再次软删除重新计时。升级旧库前保留并验证数据库快照，即 §8 所述的升级前快照
`backups/pre_schema_<旧版本>_upgrade_<UTC 时间>_<编号>.db`，不参加常规备份的滚动清理；
快照未能完成或校验失败时中止升级并拒绝启动，升级失败时删除该次快照（§8）。

永久清理事务仅处理已软删除记录，删除记录、事件、修订、心得、导入来源及包含正文的旧回执。
`run_purge_authorizations` 临时授权对应修订删除，事务结束不保留授权；
`ipc_request_tombstones` 与 `purged_run_tombstones` 保存无正文的编号/指纹/时间，阻止旧请求重放取回或重建内容。
`pending_image_cleanup` 保留桌面端尚未确认的附件清理任务，只有成功清理后才删除队列项。
队列按最近尝试顺序轮转，单页清理失败不会挡住后续记录；永久删除后的采集迟到事件只推进跟随状态，
不重建记录或向已删除记录写入事件。
原有备份及用户导出文件不参与永久清理。

到期清理按本机墙钟计算，在启动时和此后每天执行一次。墙钟可能出错，处理如下：

- **走快**会提前清理。采集服务运行期间，每日检查比较墙钟与单调时钟（含睡眠与休眠时间）自本进程上一次完成的检查以来各走了多少：
  墙钟多走超过 1 小时时，本次不清理、写一条诊断日志（`storage/history_retention_clock_jumped`），之后的检查继续与那次检查比较，
  直到两者重新一致；采集服务下次启动时重新以当时的墙钟为准。
- **启动时墙钟已经走快无法识别**：数据库中没有晚于当前墙钟的时间可供比较，此时到期记录会按走快的时钟被清理。
  删除时墙钟走慢、之后被校正，记录的删除时间偏早，同样会比预期早清理。
- **走慢**只会让截止时间提前，不会提前清理，因此照常清理。本机时间早于库中记录最近一次的 `updated_at_utc` 时
  （`created_at_utc` 不参与比较，导入记录的这一列来自源文件），每次运行只写一条诊断日志（`storage/history_retention_clock_behind`），
  不跳过清理：否则时钟走快时写下的一条记录在校正后会让清理永远停止。

每个事务最多清理 500 条到期记录，其余在同一次检查的后续事务中继续，期间实时采集可以写库。
本机时钟被拨回到上一次检查之前时，每日检查照常进行，不会等时钟重新走到上一次检查的时间。

## 副本社区内容（schema 18 至 20）

`community_local` 以稳定 UUID 保存提醒或宏，内部包含本地修订号、排序、收藏、正文、关联 ID 及导入时的来源快照。内容关联通过 Collector 在同一事务中校验。来源快照是更新对比的基准，合并时保留本地修改过的字段；提醒的标题不单独合并，本地改过正文或标题时按合并后的正文重新生成。来源撤回只改变显示状态。

schema 19（`0019_community_local_edit_order.sql`）增加 `edit_sequence`（`CHECK (edit_sequence > 0)`），本地列表按
`edit_sequence DESC, position, id` 排序（索引 `community_local_order` 随之重建），最近编辑的条目排在最前。正文有变化的保存、
复制、安装、应用更新与导入取当前最大值加一；只改收藏或排序的保存，以及删除条目时从其他条目移除关联，不改变它。
升级前已有的条目该列为 NULL（满足 CHECK），排在所有编辑过的条目之后，彼此仍按 `position`、`id` 排序，直到下一次编辑。

schema 20 增加可空的 `source_links_json`。安装或应用更新时，保存来源当时提供的关联（即使用户的关联里少了其中几项也照样记下，以便下次更新时认出用户删掉的关联）。“保留我的修改”按这份基线、用户的关联与新来源的关联三方合并：用户删掉的关联不再加回，用户加上的保留，新来源新增的加入，来源删去而用户未动过的随之删去；随后只安装合并结果实际引用、而本机尚未有的关联条目。用户未改过关联时，结果即新来源的关联。旧库及分享文件没有这份本地基线，沿用完整来源比较，用户可通过“使用来源版本”覆盖本地关联。另存个人版本会复制原条目的已知基线。

`community_cache` 原子保存已验证的索引与快照字节，以便断网或刷新失败后继续使用。`community_receipts` 保存本地变更的 IPC 请求 ID、请求摘要和结果，用于安全重放；只保留按写入顺序最新的 500 条。联网开关只存在于 `application_settings`。这些表使用现有数据库迁移和升级前备份机制，与副本识别、历史记录、个人心得和校准表独立。
