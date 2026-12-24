# 统计口径定义 / Statistics Definitions

> 本文件中的口径是**固定的**。任何实现、UI 文案与导出结果都必须与此一致。
> 若将来需要调整，必须先修改本文件并同步修改契约与测试，不允许在实现中就地变通。

本文件定义本软件全部统计指标的计算口径，包括待统计记录的过滤条件、各项计数与比率的公式，
以及必须覆盖的边界用例。桌面端、采集服务与导出功能均以本文件为唯一依据，
供实现者与审阅者查阅。

## 0. 通用过滤前提

除非另有说明，所有待统计记录都须先满足：

```sql
soft_deleted = 0
```

软删除的记录**永远不参与任何统计**，无论查询是否带 `include_deleted`。
`include_deleted` 只影响列表展示，不影响统计。

**进行中的记录同样不参与任何统计：**

```sql
NOT (source = 'AUTO_NETWORK' AND result = 'UNKNOWN' AND ended_at_utc IS NULL AND pending_review = 0)
```

自动记录在副本尚未结束时以 `result = 'UNKNOWN'`、`ended_at_utc IS NULL`、`pending_review = 0` 保存。
它还没有结果：计入尝试次数会使完成率在整场副本期间被拉低，并在「未知结果」中多出一条。
副本结束后（`ended_at_utc` 已写入）即正常计入，结果未知的记录仍计入尝试次数与「未知」。
崩溃恢复交给用户复核的未结束记录（`pending_review = 1`，见 state-machine.md §3.9）**不属于**进行中：
该次游玩已经结束，只是结果无人见证，照常计入，并继续计入 `unfinished_pending_review`。
更正（`CorrectRun`）不能把不处于这一形态的自动记录改成这一形态（[manual-correction.md](manual-correction.md) §7），
否则该记录会一直被当作进行中，既不计入统计也不出现在待复核中。

用户提供的 `RunFilter`（时间范围、副本、职业、结果、来源、文本等）在此基础上叠加。

## 1. 确认为导随（confirmed mentor）

一条记录被视为"确认为导随"，当且仅当满足以下任一条件：

- `source = 'AUTO_NETWORK'` 且 `mentor_roulette_id IS NOT NULL`，
  即状态机因 `roulette_id == mentor_roulette_id` 成立而创建该记录；
- `source = 'MANUAL'`，即用户手工补录的记录，按定义即为导随；
- `source = 'IMPORT'` 且导入源显式标注为导随。

不满足上述条件的记录不进入任何统计。

导入本人记录时的显式导随标记保存在 `run_import_metadata.mentor_confirmed`；旧导入记录仍可由
`mentor_roulette_id` 确认。历史导入在预览中确认本人导随及实际结果后，即使缺少进本或结束时间，仍进入统计。
结果未知或真正未经确认的导入不进入统计。时间缺失仅在历史记录标为「待补充」，不因此标记待复核；
未知时间与耗时保持空值，平均耗时继续排除不具备合法游戏时间的记录。

## 2. 尝试次数 `attempt_count`

```
attempt_count = COUNT(*) WHERE
      (entered_at_utc IS NOT NULL
       OR result NOT IN ('UNKNOWN', 'CANCELLED_BEFORE_ENTRY'))
  AND soft_deleted = 0
  AND confirmed_mentor
```

说明：

- 记录**必须真正进入过副本**。因此 `CANCELLED_BEFORE_ENTRY` 的记录
  （`entered_at_utc IS NULL`）**不计入** `attempt_count`，也不出现在完成率与离开率的分母中。
- 有进本时间的记录一律计入。没有进本时间时以结果为凭，不分来源：结果不是未知、也不是进本前取消的记录计入，
  耗时保持未知。历史导入与手动记录（`source = 'MANUAL'`）可以没有进本时间；自 2026-10-21 起，用户更正过的
  采集记录同样可以没有进本时间（[manual-correction.md](manual-correction.md) §7），例如把一条进本前取消的采集记录
  改为通关。采集服务自己只会把没有看到进本的记录收尾为进本前取消或未知，因此按结果计入的采集记录都出自人工更正。
  这样每一条通关记录都是一次尝试，完成率不会超过 1。
- `attempt_count` 是所有比率指标的**唯一分母**。

## 3. 完成次数 `completed_count`

```
completed_count = COUNT(*) WHERE
      result = 'COMPLETED'
  AND soft_deleted = 0
  AND confirmed_mentor
```

采集服务只有在记录经历 `ENTERED_DUTY` 之后才把它判为 `COMPLETED`；用户更正采集记录时可以把没有进本时间的记录
改为通关（[manual-correction.md](manual-correction.md) §7），这样的记录按 §2 同样计为一次尝试。已确认历史导入可在
未知进本时间时记为通关，不将原站日期写成真实进本或结束时间；手动记录同样可以在没有进本或结束时间时记为通关，
耗时保持未知（§8）。

## 4. 成就进度 `achievement_progress`

成就目标、基数与进度按**角色档案**独立计算（[data-model.md](data-model.md) §4）：每个档案属于一个服务区服，
有自己的目标与基数；下面公式中的记录必须属于同一个档案（`mentor_runs.profile_id`）。未分配给任何档案的记录
（`profile_id IS NULL`）不计入任何档案的进度，但仍计入所在区服的次数类统计。日期、职业、副本等列表筛选
不改变档案的全生命周期进度；改动记录的归属不会改动任何档案的基数。例外是把记录迁移到另一个区服，有两条途径：
`BatchMutateRuns` 的 `move_region`（手动补录与导入记录，可多条），以及 `CorrectRun.changes.region_assignment`
（一条已结束的自动记录，`baseline_overlap` 取 0 或 1）。两者都把确认「已包含在目标起始次数中」的通关数从**目标**档案的
基数中扣除，并追加一条基数审计；来源档案的基数不变，需要时由用户在「设置 › 成就」中自行调整。

- `DashboardStats.profiles` 列出全部区服的全部档案及各自的进度，不受任何筛选影响。
- `DashboardStats.achievements` 仍按区服各给一项，取该区服**当前档案**的数值，并附 `profile_id`、
  `profile_count` 与 `unassigned_run_count`（该区服未分配的有效记录数）。区服只有一个档案时，它就是整个区服的进度，
  与引入档案之前相同。各区服、各档案的进度分别展示，不相加：区服有多个档案时，「全部角色」的视图只展示次数类统计，
  不展示进度与目标。
- 每一项另附 `identification`，说明该区服新记录的归属方式（[state-machine.md](state-machine.md) §3.1）：`AUTOMATIC`
  按登录的角色归入其绑定的档案（目前为国服与国际服）；`MANUAL_REGION` 表示该区服尚未核实角色识别，`MANUAL_OFF` 表示已在设置中关闭，
  两者的新记录都归入当前档案。
- `DashboardStats.profiles` 的每个档案附 `identity_count`：绑定到该档案的角色数（[data-model.md](data-model.md) §4.3），
  只靠手动切换的档案为 0。
- `DashboardStats.identities` 列出全部区服中尚未绑定档案的角色，以及已绑定、但其档案仍在等待一次性登记的角色
  （`BOUND`，[data-model.md](data-model.md) §4.4），不受任何筛选影响：按区服排列（CN、TC、其他区服），
  同一区服内正就一次性登记询问的角色在前，其余的待登记（`PENDING`）在前、不统计（`IGNORED`）在后，各自按记下的先后排列。每项的 `run_count` 是为该角色记下、
  目前未分配的有效记录数，即登记该角色时会归入所选档案的有效记录。回收站中的同类记录也随之归入，但不计入该数，
  因此 `CharacterIdentityResult.assigned_run_count` 可能大于登记前的 `run_count`。
  待登记或不统计的角色的记录未分配，按本节开头的规则不计入任何档案的进度；用户登记之后，这些记录才计入所选档案。
  登记不改动任何档案的基数。
- 为旧桌面端保留的标量字段（`goal_count`、`baseline_completed_count`、`achievement_progress`、`remaining`）在请求带
  `filter.profile_id` 时投影该档案，否则投影选定区服的当前档案，全部区服请求时投影 CN 的当前档案。

schema 12 将原有设置只归入 CN，繁中服 TC 从 0 基数开始。
schema 13 把 1.8.0 及更早版本写下的无区服手工补录与导入记录（`region = 'UNKNOWN'`、没有抓包会话，且创建于数据库升到 schema 12 之前）归入 CN
（[data-model.md](data-model.md) §4）：这些版本只服务国服，这些通关原本计入唯一的成就，「已包含」导入的扣减也已随
旧基数归入 CN，因此两者在升级后仍留在同一个区服，国服进度与升级前相同。

```
achievement_progress =
      character_profiles.baseline_completed_count
    + COUNT(*) WHERE
          profile_id = character_profiles.profile_id
      AND contributes_to_goal = 1
      AND result = 'COMPLETED'
      AND soft_deleted = 0
      AND confirmed_mentor
```

- `baseline_completed_count` 是用户自行申报的、开始使用本软件之前已完成的次数，
  经 `UpdateAchievementBaseline` 设置。可选 `profile_id` 指定档案；不带时修改 `region`（省略仍为 CN）的当前档案。
  该消息必须携带 `reason`；目标或基数有变化时写入该档案的审计。
  目标与基数都与已保存的相同时不算修改：不写入设置与审计，也不发布 `stats_invalidated`，应答给出已保存的值。
- 满足上述条件的已记录通关次数**全部**叠加在基数之上，不论何时结束（缺少结束时间的记录同样计入），
  也不论基数何时填写、修改过几次。
- **导入历史记录时可以从基数中扣除。**基数是安装前游戏成就面板显示的完成数，用表格或截图导入的那段历史
  通常已经在其中；若再按本节口径叠加，就会被计两次。`CommitRunImport` 带 `deduct_from_baseline = true` 时，
  采集服务在同一事务内统计本次**新写入**的记录中满足本节条件（确认为导随、`result = COMPLETED`、
  `contributes_to_goal = 1`、已确认实际结果）的条数，从这些记录所属档案的 `baseline_completed_count` 中扣除同样多的次数，
  最低减至 0，并以提交的 `request_id` 写入一条基数修改记录（原因写明导入条数）。重复与冲突的行没有写入，
  不参与扣除；之后这些记录照常按本节叠加，因此 `completed_count` 增加，而进度在扣除未触及下限时不变；
  本次计入的通关数超过原基数时，基数减至 0，进度增加超出的部分。不带该字段时基数不动。
  桌面端只在已保存的基数大于 0 且勾选的记录会计入进度时询问「是否已包含在基数中」；勾选了会计入进度的记录而
  基数尚未读到时，不允许提交。备份，以及每条记录都带非空 `run_id` 与 `source` 的 JSON（本软件自己的导出）
  默认「未包含」；其他 JSON（包括填写后的 JSON 模板）、表格、粘贴与截图默认「已包含」；扣除多少以采集服务的统计为准，
  不以桌面端的预估为准。
- `baseline_effective_at` 只记录基数最近一次改变的时间，不参与任何统计。基数改变时，它取 `UpdateAchievementBaseline`
  请求中的值；桌面端每次保存成就设置（首次引导、设置页「成就」）都以保存时刻提交。基数与已保存的相同时
  （只修改目标值，或重新填入同一个数），保留原有的时间，请求中的值不被采用。
  存储的值、审计记录与应答中的 `baseline_effective_at` 都是实际保留的那一个。
- `UpdateAchievementBaseline` 校验「基数 + 已记录完成」是否超出 Int32 时，使用与本节完全相同的口径
  （`CountContributingCompleted`），同样计入全部满足上述条件的已记录通关次数，不论何时结束。
- 记录被用户取消勾选 `contributes_to_goal` 后**不计入进度**，但**仍计入**
  `attempt_count` 与 `completed_count`，因为它仍然是一次真实的完成。
- `pending_review` 不参与本口径：结果为 `COMPLETED` 而待复核的记录（例如生成它的校准事后被撤下，见 §12）
  照常计入进度；结果为 `UNKNOWN` 的待复核记录在用户确认通关之前不计入，因为它不是 `COMPLETED`。
- 成就进度**不受 `RunFilter` 的时间范围影响**，始终采用全量口径。
  仪表盘上的「近 7 天」「近 30 天完成」是按日完成趋势最后 7／30 个桶的 `completed_count` 之和（§12.1），
  而非 `achievement_progress`。

## 5. 剩余次数 `remaining`

```
remaining = MAX(goal_count - achievement_progress, 0)
```

`goal_count` 默认 **2000**。永不为负。

## 6. 完成率 `completion_rate`

```
completion_rate = completed_count / attempt_count        (attempt_count > 0)
completion_rate = null                                   (attempt_count = 0)
```

`attempt_count = 0` 时返回 `null`，UI 显示 `—`。**绝不显示 0%**，也绝不以 0 代替未定义值。

## 7. 离开率 `leave_rate`

```
leave_rate = COUNT(result = 'LEFT_OR_ABANDONED') / attempt_count   (attempt_count > 0)
leave_rate = null                                                  (attempt_count = 0)
```

> **`DISCONNECTED`、`INTERRUPTED`、`UNKNOWN` 单独展示，永远不并入离开率。**
>
> 理由：掉线与程序中断并非用户主动放弃的行为，将其计入离开率会给出错误且不公平的
> 自我评价。UI 上这三类必须各自成行，并可单独查看。
>
> `DISCONNECTED` 一行由真实链路产生：进本之后，最后一条仍在投递解码消息的游戏连接收到 FIN/RST、
> 同一连接上出现新的握手，或持续约 1 秒的监测结果均表明该连接已从系统连接表中消失，而游戏进程仍在运行时，
> 即产生该结果（见 [state-machine.md](state-machine.md) §3.6）。仍有其他连接在投递消息时（例如只有聊天服务器的
> 连接断开重连），不产生该结果。连接的单个方向被放弃也不产生该结果；此时记录在什么条件下会因观测丢失而收尾为 `INTERRUPTED`，
> 见同一文件 §3.7 与 §7.5。
> 此前没有任何路径会生成该结果，该行恒为 0，掉线只会归入 `INTERRUPTED` 或 `UNKNOWN`。

## 8. 平均时长 `avg_duration_ms`

```
avg_duration_ms = AVG(duration_ms) WHERE
      result = 'COMPLETED'
  AND soft_deleted = 0
  AND confirmed_mentor
  AND duration_ms IS NOT NULL
  AND duration_ms >= 0
  AND entered_at_utc IS NOT NULL
  AND ended_at_utc IS NOT NULL
  AND entered_at_utc <= ended_at_utc
```

没有记录满足条件时返回 `null`。

说明：

- **只统计 `COMPLETED`**，未完成的副本时长不具可比性。
- 时间必须合法，即非空且顺序正确，同时 `duration_ms >= 0`。
- `duration_ms` 来自单调时钟。统计时不允许通过 `ended - entered` 临时计算并补齐缺失值，
  缺失的记录一律排除。
- 由国服或国际服按内容识别的通关结算自动收尾的记录，时长计算至收到结算时；由用户把 `UNKNOWN` 确认为通关的记录，
  时长仍计算至离开副本时（[state-machine.md](state-machine.md) §3.4.1）。两者都是 `COMPLETED`，均计入平均时长，
  统计口径不变。

## 9. 结果分布 `GetResultStats`

对 `RunResult` 的**全部六个取值**各输出一个桶，即使计数为 0：

`COMPLETED`、`LEFT_OR_ABANDONED`、`CANCELLED_BEFORE_ENTRY`、`DISCONNECTED`、
`INTERRUPTED`、`UNKNOWN`。

- 桶**永不合并**。`count` 统计通过通用过滤和当前筛选的全部同结果记录，即使记录不符合 §2 的尝试条件。
- `share` 的分子是该桶内符合 §2 的尝试次数，分母是当前筛选下的总尝试次数 `attempt_count`。
  例如 `UNKNOWN` 桶会报告无进本时间的未知记录数量，占比只计入该桶中有进本时间的记录。
  `attempt_count = 0` 时 `share = null`。
- `CANCELLED_BEFORE_ENTRY` 的 `count` 可以大于 0，而 `attempt_count` 并不包含它。
  因此 `CANCELLED_BEFORE_ENTRY` 桶的 `share` 恒为 `null`，UI 需单独说明
  "未进入副本，不计入尝试"。

## 10. 副本统计 `GetDungeonStats`

- **按（区服，副本身份）聚合**，不按 `duty_name` 聚合，因为名称可能随版本或语言变化。区服是聚合键的一部分
  （`DungeonStatsRow.region`）：选「全部区服」时，同一 `content_id` 在国服与国际服各有记录会得到两行。
  报文中带有 `content_id` 时按其聚合；仅观察到区域时，若本地副本表里该区域**只对应一个副本**
  （`DutyCatalog.FindUniqueByTerritory`，只查该记录所属区服），就按那个副本的 `content_id` 聚合，
  与观察到内容编号的记录归入**同一行**；该区域对应多个副本（国服 632 个区域中有 21 个）时无法断定是哪一个，
  按 `territory_id` 聚合，且位于**独立的键空间**内，不会与任何 content id 归入同一组。
  该规则的必要性在于：自动记录不再将由 `territory_id` 反推出的 `content_id` 写入记录
  （见 [state-machine.md](state-machine.md) §3.11 与 [data-model.md](data-model.md) §1.4）。
  若仍只按 `content_id` 聚合，仅按区域识别出的副本会全部并入"未知副本"一行；
  若按原始 `territory_id` 聚合，同一副本会因识别方式不同而出现两行。
- 按区域唯一反查得到的那一组在 IPC 中返回副本表给出的 **`content_id`**（这是副本表的事实，
  不是采集观测，记录本身仍不写入）；区域对应多个副本的那一组返回 **`content_id: null`**，
  名称取自 `DutyCatalog.FindByTerritory` 在并列项中选出的结果。
- 与此对应，`content_id` 筛选（`RunFilter.content_id`，用于 `QueryRuns` 与各统计的 `filter`）
  同时命中 `content_id` 相符的记录，以及 `content_id` 为 NULL 而 `territory_id` 唯一对应该副本的记录，
  因此从副本统计点进历史列表看到的记录集与统计行一致（`RunFilterSql.AddContentIds`）。
  返回 `content_id: null` 的行（「未知副本」与同一区域对应多个副本的行）没有可用于筛选的副本标识，
  桌面端点击这类行时不跳转，只提示历史记录无法单独列出它们；职业统计中 `job_id` 为空的行同理。
- 同一区服中 `content_id` 与 `territory_id` **均**为 NULL 的记录聚成**一行**，
  `content_id = null`，`duty_name = "未知副本"`。`territory_id` 在本地副本表中查不到的记录没有可用的副本身份，
  同样归入这一行，因此每个区服最多一行这样的「未知副本」。
  带有本地副本表中查不到的 `content_id` 的记录（例如副本表版本之后新增的副本）按该 `content_id` 单独成行，
  组内没有记录写有名称时，名称同样显示为「未知副本」，但它有 `content_id`，不是上述无副本身份的一行。用户把副本更正为「未知副本」时，
  记录观测到的 `territory_id` 随之清空（撤销时恢复，见 [data-model.md](data-model.md) §1），
  该记录因此归入这一行，不会再按区域算回原来的副本。
- 每行输出 `attempt_count`、`completed_count`、`completion_rate`、`avg_duration_ms`，
  口径与上文完全一致，仅将候选集限制在该组之内。
- `duty_category` 按有效分类返回，`RunFilter.duty_category` 的筛选按同一口径（`DutyCategoryProjection`）：
  副本表分类为「大型任务」且小队人数为 24 的标准团本显示为「团队任务」，其余保持记录的分类。记录所属区服的副本表
  决定这一点。记录分类为空时，使用明确副本编号或唯一领地对应的目录分类。共享领地不推断副本编号，
  其中所有候选一致的普通分类仅作图表标签，不能据此跳转历史。显式自定义分类保持原值。
  区服为 `UNKNOWN` 的记录只在各区服副本表对该副本的分类一致、且写明的人数一致时投影（未写人数的行不参与比较）。
  繁中服副本表不含人数，组合副本表时，未写人数的行借用其他区服对同一 `content_id` 一致给出的人数；
  各区服给出的人数不一致时不借用。
- `duty_name` 取该组下最近一次非空的名称，查不到时回退到 `data/duties/` 映射表。
  「未知副本」一行除外：它没有副本身份，`duty_name` 恒为「未知副本」，`duty_category` 为 `null`，
  不取组内记录的名称或类型（例如导入时填写、未能对应到副本表的副本名）。
- 排序依次按 `attempt_count` 降序、`content_id`，最后以 `duty_name` 确定并列项的稳定顺序，
  否则两组 `content_id = null` 的行顺序不确定。

## 11. 职业统计 `GetJobStats`

- **按 `job_id` 聚合**。
- `job_id IS NULL` 自成一类，`job_name = "未知"`，**绝不并入任何具体职业**；映射表中查不到的 `job_id`
  按编号单独成行，名称同样为「未知」、`role = UNKNOWN`，不与 `job_id IS NULL` 的一行合并，
  非零未知项在桌面图表中保留；未知／未识别占位项为 0 时隐藏，已知零值项目保留。
- 每行输出与 §10 相同，并附加 `role`。`role` 由 `job_id` 推导，未知职业的 `role = UNKNOWN`。
- 桌面端的细分职能显示优先采用已知职能组和职业编号；编号不可用时，可由本地职业表中精确、无歧义的完整职业名称补出类别。
  列表和职能占比使用同一显示类别，不回填原始 `job_id`、不合并统计行，也不据此启用编号筛选。

## 12. 仪表盘 `GetDashboardStats`

一次返回：

| 字段 | 口径 |
|---|---|
| `attempt_count` | §2 |
| `completed_count` | §3 |
| `baseline_completed_count` | `character_profiles`，取值的档案见 §4 |
| `achievement_progress` | §4（全量口径，不受时间过滤影响） |
| `goal_count` | `character_profiles`，默认 2000，取值的档案见 §4 |
| `achievements` | 按区服分别给出的成就数组（各取该区服当前档案的数值），不受日期、职业、副本筛选影响；选定区服时只含该区服，全部区服请求时含 CN、TC 与 GLOBAL，以及另有记录或档案的其他区服，见 §4 |
| `profiles` | 全部角色档案及各自的进度，不受任何筛选影响，见 §4 |
| `identities` | 全部区服中尚未绑定档案的角色、已绑定但档案仍待一次性登记的角色，及各自未分配的有效记录数，不受任何筛选影响，见 §4 |
| `remaining` | §5 |
| `completion_rate` | §6 |
| `leave_rate` | §7 |
| `avg_duration_ms` | §8 |
| `result_breakdown` | §9 |
| `unfinished_pending_review` | 具备统计资格的非历史导入记录中满足未删除条件及当前筛选、且 `pending_review = 1` 的条数（见下） |
| `trend` | §12.1 |
| `joined_in_progress_count` / `joined_in_progress_rate` | §12.2 |

`unfinished_pending_review` 在具备统计资格的非历史导入记录中读取 `pending_review` 标志，而非
`result = 'INTERRUPTED'`。历史导入的时间缺口不产生该提示；有明确导入审计的旧标志在兼容维护时纠正。
需要用户复核的采集记录包括以下几类：

- 重启后恢复出的未完结记录（见 [state-machine.md](state-machine.md) §3.9）：已进入副本的记为
  `INTERRUPTED` + `LOW`；从未进入副本的记为 `CANCELLED_BEFORE_ENTRY` + `LOW`，后者的
  `entered_at_utc` 为 `NULL`，不计入 attempt。早期版本把从未进本的此类记录写成 `INTERRUPTED`
  或 `UNKNOWN`，采集服务启动时将其一次性改记为 `CANCELLED_BEFORE_ENTRY` + `LOW` 并标为待复核；
- 早期版本中撤销了重启收尾、或被更正为结果未知且没有结束时间的自动记录：它们被当作进行中，既不计入统计
  也不出现在待复核中，采集服务启动时只为其加上待复核标志，结果与时间不变（见同一文件 §3.9），此后按 §0 照常计入；
- 离开副本前没有收到通关结算时的收尾：档案不声明 `DUTY_RESULT`，副本内又没有收到按内容识别的通关结算（国服与国际服）
  （见同一文件 §3.4.1）时，离开副本的这一场以 `UNKNOWN` + `LOW` 收尾（见同一文件 §3.10）；
- 匹配之后、进本之前丢失了观测（解析队列溢出；或一条游戏连接有一个方向被放弃，且该方向本次会话交出过
  当前档案能解析的报文，尚无任何方向交出过时任一方向均算，见同一文件 §7.5）、游戏连接全部断开，
  或抓包因错误停止：按 `CANCELLED_BEFORE_ENTRY` + `LOW` 收尾（见同一文件 §3.3），同样不计入 attempt；
- 匹配窗口内排到**其他随机任务**而按进本前取消收尾的记录
  （`CANCELLED_BEFORE_ENTRY` + `LOW`，见同一文件 §3.3 第 5 条）。该判断依赖尚无样本核对过的
  `roulette_id` 偏移，因此按 fail-safe 原则交由用户确认，而不是静默改写一场导随。
  此类记录的 `entered_at_utc` 为 `NULL`，因此**不计入 attempt**，也不进入完成率分母，
  只增加一条待复核；
- 纯自动写入时结果为 `COMPLETED`、但进入或结束时刻缺失的记录。此类记录改记为
  `UNKNOWN` + `LOW` 并交由用户复核，而不是将自相矛盾的行原样写入；
- 共享校准被撤回或被本机流量证伪而撤下时，开始使用这份校准之后生成的记录；本机校准被本机流量
  证伪而撤下时，它生成的记录。这类记录只经一条系统修订加上待复核标志，结果与其他字段不变，
  用户已经作出决定的字段照常受人工字段保护。

以上记录均由系统置 `pending_review = 1`。用户通过 `CorrectRun` 提交结果，或显式设置
`pending_review=false` 之后，该记录退出计数。仅更正备注、职业或时间的记录仍保留待复核状态，
不因 `manually_corrected = 1` 而被排除。软删除记录依旧不参与统计。

## 12.1 完成趋势 `trend`

副本统计中的类型占比图与「主线 / 行会令 / 其他 / 未识别」占比图（均为环形图）以同一筛选下的通关次数为分母，不受 Top10 展示限制，
不使用尝试次数或成就基数。用户在「自定义显示」中隐藏某些分类后，被隐藏的分类同时从分母中去掉，各块的比例按**所选分类**的
通关次数之和计算，圆环中心的小字随之由「通关次数」改为「所选通关」；未隐藏任何分类时分母即全量 `completed_count`。
隐藏只改变这两张图的显示，不改变任何统计接口的返回值。分母为零时比例为空。
类型占比图按副本分类计数，另在「讨伐歼灭战」之后单列一块「极神」：带数字 `content_id`、在本地副本目录中
分类为讨伐歼灭战、名称按目录判定为「极」难度且不以「幻巧战」结尾的副本，其通关次数计入「极神」，
不计入「讨伐歼灭战」；「讨伐歼灭战」一块因此只含其余的讨伐歼灭战。没有副本编号的行仍按其分类计入。
国际服目录的英文名称同样参与判定：以 "(Extreme)" 结尾或以 "the Minstrel's Ballad" 开头的为「极」，计入「极神」；
以 "(Unreal)" 结尾的为「极」但与幻巧战一样不计入「极神」；含 "(Savage)" 的为「零式」；"(Ultimate)" 与国服的绝境战一样按普通难度处理。
比较不区分大小写。
这一拆分只在桌面端显示，不改变 `GetDungeonStats` 的任何字段。
主线指的是导随排入官方主线随机对应的副本，成员编号保存在本地版本化资源
`src/Desktop/resources/statistics/main-scenario-membership.json`；行会令按副本目录类型判定，
没有可确认副本身份的记录归入未识别，不根据名称或随机任务编号猜测。

`GetDashboardStats` 同时返回一条完成趋势序列。请求可带
`trend_granularity`（`day` / `week` / `month`，默认 `day`）及 `trend_time_zone`，后者决定按哪个日历分桶：

- 省略：按 UTC 日历分桶，应答不带 `start_day`（较早的调用方式）；
- `null`：按采集服务当前的显示时区（`SetDisplayTimeZone`；跟随系统时即 Windows 中设置的本机时区，与
  `QueryRunCalendarDays` 的日历相同）；
- 时区标识（IANA 标识，如 `Asia/Tokyo`；Windows 标识同样可以解析）：按该时区。采集服务无法解析时（含空白标识）
  不拒绝请求，按当前显示时区分桶，并在应答中置 `TrendSeries.time_zone_unresolved = true`。

**完成趋势与「近 7 天」「近 30 天完成」按显示时区（设置 › 通用，「跟随系统」时为电脑的时区）划分日期**，与历史记录
按显示时区确定日期的规则一致（2026-12-07 确定）。1.10.1-beta.3 及更早的版本按 UTC 日历分桶，UTC+8 当地 00:00 至 07:59
完成的一场计入前一天的柱。桌面端跟随系统时发送 `null`，选定显示时区时发送该时区的标识。1.10.1-beta.3 及更早的采集服务
不认识该字段，以 `ERR_BAD_REQUEST`（`ipc.field.unknown`）拒绝；桌面端随即不带该字段重发，并在本次连接内不再发送，
此时趋势按 UTC 日历分桶，总览在完成趋势下方说明日期可能差一天。采集服务没能解析所选时区（`time_zone_unresolved`）、
趋势改按其当前显示时区分桶时，总览同样加以说明。

导出的 CSV 的 `date` 列同样取显示时区中的日期（[manual-correction.md](manual-correction.md) §10.1），但取的是进本时间
（缺失时依次回退到匹配、结束时间），只有原站日期的导入记录该列为空；因此匹配与进本跨越零点的记录，CSV 与趋势的日期可能差一天。

| 粒度 | 桶数 | 桶的起点 |
|---|---|---|
| `day` | 30 | 每个自然日的起点，含所选时区的今天 |
| `week` | 12 | 每周一的起点，含所选时区的本周 |
| `month` | 6 | 每月 1 日的起点，含所选时区的本月 |

口径：

- 时间取 `history_date` 投影：依次采用真实匹配、进本、结束时间，然后采用独立保存的原站时间。
  原站仅有合法日期时，以该日期参与排序、筛选和分桶，不回填任何游戏时间字段。
- 只统计 `result = 'COMPLETED'` 的记录。上述日期全部未知的记录不进入任何桶。
- §0 的通用前提继续适用：`soft_deleted = 0`，且只含 §1 定义的"确认为导随"。
- 调用方提供的 `RunFilter` 在此基础上叠加，再与最近 N 个桶的窗口取交集。
- **空桶必须显式出现**，其 `completed_count = 0`。序列长度恒等于上表的桶数，不允许压缩。

### 时区与日期标签

采集服务按所用日历的规则分桶，起点 `start_utc` 以 UTC 表达。请求带 `trend_time_zone`（含 `null`）时，每个桶同时携带
该日历中的日期 `start_day`，桌面用它标注日期和对齐日、周、月图形；不带 `start_day` 的旧序列按 `start_utc` 换算。
夏令时的边界按该时区当天的第一个时刻确定。

显示时区改变后，桌面重新请求趋势；跟随系统时，电脑的时区改变后同样重新请求。新的应答到达之前，原有的数字与柱保留，
不先清零。仪表盘的「近 7 天」「近 30 天完成」累加按日趋势的最后 7／30 个桶。

在 2026-09-04 之前，桌面端使用 `QueryRuns(page_size = 200)` 自行拉取一页已完成记录，
再按**本地日期**分桶。该做法在记录超过 200 条时会静默截断，趋势图开始少计，
而界面上没有任何提示。服务端聚合已取代该做法（contracts/CHANGELOG.md 第 17 条）。

## 12.2 中途加入 `joined_in_progress_count` / `joined_in_progress_rate`

```
joined_in_progress_count = COUNT(*) WHERE
      attempt                                  -- §2 的尝试条件
  AND joined_in_progress = 1
  AND soft_deleted = 0
  AND confirmed_mentor

joined_in_progress_rate = joined_in_progress_count
                        / COUNT(*) WHERE attempt AND joined_in_progress IS NOT NULL AND soft_deleted = 0 AND confirmed_mentor
joined_in_progress_rate = null                （分母为 0）
```

- `mentor_runs.joined_in_progress` 记录这一场是否中途加入了进行中的副本（[data-model.md](data-model.md) §1.5）：
  `1` 进本后先收到副本的剩余时间而不是开始宣布，副本在进入之前已经开始；`0` 先收到开始宣布，副本在玩家在场时才开始；
  `NULL` 软件没有看到（两种导演报文都没有收到、档案不比较它们、schema 11 之前写入的记录、未填写的手工记录）。
  判定见 [state-machine.md](state-machine.md) §3.14。
- **只按尝试计数。**`CANCELLED_BEFORE_ENTRY` 的记录没有进入副本，无论该列取什么值都不计入，也不进入分母。
- **分母是软件看到过进入方式的尝试**，不是全部尝试：取值为 `NULL` 的记录既不是中途加入也不是开局进入，
  把它们算进分母会让升级前的旧记录和人工记录把占比压低到没有意义。分母为 0 时占比为 `null`，UI 显示 `—`。
- 人工更正或补录填写的值与自动记录的值同样计入；填写的是 `NULL` 时视为没有看到。
- 该口径**不改变任何既有统计**：`attempt_count`、`completed_count`、各比率、平均时长、结果分布与成就进度都不读取该列。
- `GetDungeonStats` 与 `GetJobStats` 的每一行附 `joined_in_progress_count`，候选集限制在该组之内，口径相同；
  行级不给出占比。
- 用户提供的 `RunFilter` 照常叠加；`RunFilter.joined_in_progress = true / false` 只命中该列为 1 / 0 的记录，
  `NULL` 两种取值都不命中。

## 12.3 浮窗的「排本次数」

统计浮窗的「排本次数」模块显示的是 §2 的 `attempt_count`，不是排队的次数：只计进入过副本（或按 §2 以结果计入）的
导随，匹配后未进本即取消的记录（`CANCELLED_BEFORE_ENTRY`）不计入。桌面端以 `GetDashboardStats` 读取它，筛选为：

- 「启动后」按 `history_date` 筛选从本次桌面程序启动至本次刷新时刻的记录，包含两个端点。跨零点、切换时区、隐藏浮窗或重新监听都沿用同一起点。重启程序后起点更新。
  仅有日期的导入记录沿用精确时间筛选的规则，按原站日期的 UTC 零点归属。没有日期的记录仅在「全部」中出现。
- 「近七天」「近30天」按显示时区的自然日划定窗口，包含今天，以 `history_date` 投影（§12.1）判断记录落在哪一天。跨过零点或显示时区变化后重新读取。
- 周期「全部」：不加日期条件；
- 总览选定了具体区服时只计该区服，选「全部区服」时不限区服。

浮窗中的副本统计与职业统计模块使用同一个周期与区服筛选。

## 13. 边界用例（必须有测试覆盖）

| 用例 | 期望 |
|---|---|
| 库为空 | 所有计数 0；`completion_rate` / `leave_rate` / `avg_duration_ms` 均为 `null`；`remaining = goal_count` |
| 只有一条 `CANCELLED_BEFORE_ENTRY` | `attempt_count = 0`，率均为 `null`；结果分布中该桶 `count = 1`、`share = null` |
| 一条 `COMPLETED` 与两条无进本时间的手工 `UNKNOWN` | `attempt_count = 1`；`UNKNOWN.count = 2`，`UNKNOWN.share = 0` |
| 一条 `COMPLETED` 但 `contributes_to_goal = 0` | `completed_count = 1`，`achievement_progress` 不增加 |
| 一条 `COMPLETED` 被软删除 | 完全不出现在任何统计中 |
| `baseline = 1500`，3 条 `COMPLETED` | `achievement_progress = 1503`，`remaining = 497` |
| `baseline = 1500`，导入 2 条计入进度的 `COMPLETED`、1 条 `contributes_to_goal = 0` 的 `COMPLETED` 与 1 条结果未知的记录，`deduct_from_baseline = true` | `baseline = 1498`，`completed_count = 3`，`achievement_progress = 1500`，基数修改记录一条 |
| `baseline = 1`，导入 2 条计入进度的 `COMPLETED`，`deduct_from_baseline = true` | `baseline = 0`，`achievement_progress = 2` |
| `baseline = 10`，再次导入同一批（全部重复），`deduct_from_baseline = true` | 没有写入，`baseline = 10` 不变，不写修改记录 |
| `baseline = 1500`，3 条 `COMPLETED` 均在保存基数的时间之前结束 | `achievement_progress = 1503`，`remaining = 497`，`completed_count = 3` |
| `baseline = 1500`，两条 `COMPLETED` 缺结束时间，进本时间分别在保存基数的时间前后 | 都计入，`achievement_progress = 1502` |
| `baseline = 0`，2 条 `COMPLETED`（不论何时结束） | 全部计入，`achievement_progress = 2` |
| `baseline = 227`，已记录 20 条 `COMPLETED`（其中 2 条在首次保存基数之前结束，进度 247）；之后把基数改为 229 | `achievement_progress = 249`，`remaining = goal_count − 249` |
| `baseline = 1500`，一条 `COMPLETED` 在保存基数之后结束（进度 1501）；之后只把目标改为 2500，或原样重存 1500，请求带较晚的时间 | `baseline_effective_at` 不变，`achievement_progress = 1501`，`remaining = goal_count − 1501` |
| `baseline = 1500`，一条 `COMPLETED` 在保存基数之后结束；之后把基数改为 1510，请求的时间晚于该完成 | `baseline_effective_at` 更新为请求中的值，`achievement_progress = 1511`；此后结束的完成照常叠加 |
| `baseline` 大于 `goal_count` | `remaining = 0`（不为负） |
| `COMPLETED` 但 `duration_ms IS NULL` | 计入 `completed_count`，**不**计入 `avg_duration_ms` |
| 5 条尝试：3 完成 / 1 离开 / 1 掉线 | `completion_rate = 0.6`，`leave_rate = 0.2`，掉线单独成行为 0.2，两者不相加为 0.4 |
| `job_id` 为 NULL 的 4 条 | 职业统计出现 `未知` 一行，`attempt_count = 4` |
| 趋势：库为空 | `day` 返回 30 个桶，每个 `completed_count = 0`；`week` 12 个；`month` 6 个 |
| 趋势：一条 `COMPLETED`，真实时间与合法原站日期全部未知 | 不进任何桶，但仍计入 `completed_count` |
| 趋势：一条 `COMPLETED` 被软删除 | 不进任何桶 |
| 趋势：一条 31 天前的 `COMPLETED` | 不在 `day` 序列里，但在 `month` 序列里 |
| 趋势：显示时区为 UTC+8，一条 `COMPLETED` 的匹配时间为当地 01:00（UTC 前一天 17:00），`trend_time_zone = null` | 计入当地当天的桶；不带 `trend_time_zone` 时计入 UTC 前一天的桶 |
| 趋势：`trend_time_zone` 为采集服务无法解析的标识 | 照常应答，按当前显示时区分桶，`time_zone_unresolved = true`，其余数字不变 |
| 同一 `content_id` 在 CN 与 GLOBAL 各有一条记录，选「全部区服」 | 副本统计两行，`region` 分别为 `CN` 与 `GLOBAL` |
| 一条计入进度的 `COMPLETED` 自动记录经 `CorrectRun.changes.region_assignment` 从 GLOBAL 更正到 CN 档案（基数 10），`baseline_overlap = 1` | CN 档案 `baseline = 9`、`achievement_progress` 不变，写入一条基数审计；GLOBAL 档案基数不变、进度减 1；记录 `manually_corrected = 1` |

## 14. 数值与展示

副本和职业统计跨页时，Collector 为每页返回完整有序统计结果的指纹 `snapshot_id`。桌面只发布同一指纹的全部页。读取中途指纹变化会从第一页重试一次，连续变化时显示刷新提示。

- 副本、职业统计按每页 200 项读取所有分页，收齐后一次性更新列表、总次数与占比；「前 10 / 前 20 / 全部」只影响展示，不截断计算分母。读取中切换筛选或刷新会丢弃旧请求的响应，分页失败不会发布部分统计。
- 比率以 `[0, 1]` 区间内的浮点数经 IPC 传输，由 UI 负责格式化为百分比，默认保留一位小数。
- 平均时长以毫秒数传输，由 UI 格式化为 `mm:ss` 或 `hh:mm:ss`。
- 计数为整数，永不为负。
- `null` 一律显示为 `—`，并在悬停提示中说明"样本不足"。
