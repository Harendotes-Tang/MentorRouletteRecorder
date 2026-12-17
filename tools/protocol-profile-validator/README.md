# 协议档案校验器 / Protocol Profile Validator

本工具校验一份[协议档案](../../docs/protocol-profile-format.md)是否可被 Collector 接受。
本文面向新增或修改协议档案的维护者，说明校验流程、逐项检查规则与两份实现之间的差异。

**校验逻辑的权威实现位于 Collector**（`src/Collector/Protocol/Profiles/`）。
本目录下的 `validate.py` 是其**独立实现**，用于 CI，以及不启动 .NET 而修改档案的场景。
两份实现分别编写，用于交叉检查各自的疏漏。

```bash
# 权威实现（C#，与运行时用的是同一份代码）
MentorRecorder.Collector.exe --validate-profile <file> [--json]
MentorRecorder.Collector.exe --list-profiles [--profiles-dir <path>] [--json]

# 复刻实现（Python 3，无第三方依赖）
python tools/protocol-profile-validator/validate.py [--stamp] <file>...
```

退出码（两侧一致）：`0` 通过；`1` 校验失败；`2` **校验器自身无法运行**。

「无法运行」在两侧的含义不同，但均不表示档案有问题。
Collector 侧指命令行解析失败，或内嵌的 schema 资源缺失；
`validate.py` 侧指无法读取 `protocol-profiles/profile.schema.json`。
**档案不可读或 JSON 不合法记为 1，不记为 2**，Collector 分别记 `E_PROFILE_UNREADABLE` 与
`E_PROFILE_PARSE`。

---

## 检查项

`ProfileLoader.Validate` 按以下顺序执行。**任一步失败即整份拒绝**：不降级，不修补，
不以默认值补齐缺失的常量。

### 1. 可读、可解析

文件不可读 → `E_PROFILE_UNREADABLE`；JSON 不合法 → `E_PROFILE_PARSE`。

### 2. JSON Schema

按 `protocol-profiles/profile.schema.json` 校验，失败记 `E_PROFILE_SCHEMA`，
且**在该步返回**。后续语义检查不会在结构不合法的文档上继续执行。

校验器为本仓库自行实现的 `JsonSchemaValidator.cs`，只支持 draft 2020-12 的一个子集：
`$ref`（仅本地指针）、`type`、`enum`、`const`、`required`、`properties`、
`additionalProperties`、`items`、`minItems`、`maxItems`、`minimum`、`maximum`、
`minLength`、`maxLength`、`pattern`。
未采用现成的库，是因为**档案 schema 是一条硬安全边界**。解析器从字节缓冲中读出的一切
都须先通过这一关，因此这段代码保留在本仓库内，并沿用本仓库的许可证。
正则匹配设有 200 ms 超时。`$defs` 之外的未知关键字被忽略，而非视为"已满足"。
schema 仅使用上述关键字这一点本身也有测试覆盖。
`integer` 指可放入有符号 64 位整数的值，超出该范围的整数按类型不符拒绝；
`minLength` / `maxLength` 按 UTF-16 码元计数，BMP 之外的字符计为 2。`validate.py` 与此一致。

Schema 在构建时**内嵌进 Collector 程序集**，因此运行时校验使用的是构建时的版本，
而非磁盘上可被任意修改的文件。

### 3. `profile_sha256`：规范化哈希

`profile_sha256` 为移除该字段后、将文档按**规范化 JSON**序列化再取的 SHA-256（小写十六进制）。
不匹配 → `E_PROFILE_HASH`。

规范化语法刻意收窄，实现见 `CanonicalJson.cs` 与 `validate.py` 的 `canonical()`：

- 对象键按**字符序数**排序；
- 无任何空白；
- **数字必须是整数**。出现小数时直接拒绝档案（`E_PROFILE_CANONICAL`），而不是四舍五入。
  这是为了避免数字格式化方式影响哈希结果；
- 字符串只用 `\" \\ \b \f \n \r \t` 短转义，其余 `< 0x20` 的控制字符用 `\u00xx`，
  非 ASCII 原样以 UTF-8 输出。

重新盖章：

```bash
python tools/protocol-profile-validator/validate.py --stamp protocol-profiles/synthetic/synthetic-v1.json
```

`--stamp` 仅 Python 侧提供，该选项会**改写文件**，且先按 schema 校验、通过后才写入。
Collector 侧只校验，不写入。

`generated_at` 符合 schema 的拼写但不是有效的 UTC 时间（例如 2 月 30 日）时拒绝（`E_PROFILE_TIMESTAMP`）。

### 4. 身份规则

| 检查 | 代码 |
|---|---|
| `profile_id` 必须等于文件名主干 | `E_PROFILE_ID` |
| `region` 必须与所在目录一致（`cn`→`CN`、`global`→`GLOBAL`、`tc`→`TC`、`synthetic`→`UNKNOWN`） | `E_PROFILE_REGION` |
| `SYNTHETIC` 只能在 `synthetic/`，`synthetic/` 里也只能放 `SYNTHETIC` | `E_PROFILE_SYNTHETIC_LOCATION` |

目录名不是 `cn` / `global` / `tc` / `synthetic` 时，C# 侧跳过后两项检查，因此校验临时目录中的
草稿档案不受目录名影响。Python 侧的 `SYNTHETIC` 位置检查则是无条件的。
对于放在任意目录中的同一份 `SYNTHETIC` 档案，Python 会报错而 Collector 不会。
这是两份实现已知的行为差异之一，全部差异见文末。

### 5. 消息规则

- 消息名不得重复（`E_PROFILE_DUPLICATE_MESSAGE`）；
- `(direction, opcode)` 不得重复（`E_PROFILE_DUPLICATE_OPCODE`）；
- `expected_length` 与 `min_length`/`max_length` **二选一**，不能都有也不能都没有；
  `max_length < min_length` 也拒绝（`E_PROFILE_LENGTH_RULE`）；
- 字段名不得重复（`E_PROFILE_DUPLICATE_FIELD`）；
- `bytes` 字段必须带 `length`，其余类型不得带（`E_PROFILE_FIELD_LENGTH`）；
- 字段的 `offset + 大小` 不得超过 `expected_length`（或 `max_length`）
  （`E_PROFILE_FIELD_OOB`）；
- `constraints.max < constraints.min` 拒绝（`E_PROFILE_CONSTRAINT`）；
- `bytes` 字段不得带 `constraints` 或 `role`：解析器不从它读取值，筛选永远不会生效（`E_PROFILE_CONSTRAINT`，
  Python 侧报告 `a bytes field cannot carry constraints or a role`）；
- 必需字段齐全（`E_PROFILE_MISSING_FIELD`）：
  `CONTENT_FINDER_POP.roulette_id`、`ZONE_TERRITORY.territory_id`、`DUTY_RESULT.outcome`、`PLAYER_JOB.job_id`；
  `ZONE_INITIALIZATION` / `ZONE_LEFT` / `INSTANCE_LEFT` / `MATCH_CANCELLED` / `MATCH_ANNOUNCED` 无必需字段；
  必需字段必须是整数类型，声明为 `bytes` 同样记 `E_PROFILE_MISSING_FIELD`（否则每条消息都会因缺少该值被拒）；
- 同时列在 `obfuscated_opcodes` 中的 opcode 不得再声明为消息（`E_PROFILE_OBFUSCATED_MESSAGE`）；
- `MATCH_ANNOUNCED` 的方向必须为 `SERVER_TO_CLIENT`，且只允许出现在 `CONTENT_FINDER_POP` 方向为
  `CLIENT_TO_SERVER` 的档案里（`E_PROFILE_MESSAGE_CONTEXT`）；
- 假设的 `guesses`（未证实的猜测位置，格式文档 §3.5.1）要求所在假设有不超过 512 字节的 `expected_length`、
  位置不越界、每种 `kind` 全档案至多一次（`E_PROFILE_GUESS`）；
- `hypotheses` 只允许出现在 `CANDIDATE` 档案中（`E_PROFILE_HYPOTHESES_STATUS`）；假设名与
  `(direction, opcode)` 均不得重复（`E_PROFILE_DUPLICATE_HYPOTHESIS` / `E_PROFILE_DUPLICATE_HYPOTHESIS_OPCODE`），
  长度规则与消息相同；
- `DUTY_RESULT` 的 `victory_values` 必须非空（`E_PROFILE_NO_VICTORY`）；
- `calibration` 只允许出现在 `VERIFIED` 档案中（`E_PROFILE_CALIBRATION_STATUS`）。
  其 `finder_request.roulette_field` 按普通字段读取，因此同样执行上面的字段检查
  （非 `bytes` 不得带 `length`、不得越过 `expected_length`、`constraints.max` 不得小于 `min`），
  且类型只能是 `u8` / `u16` / `u32`（`E_PROFILE_CALIBRATION_FIELD`）、名称必须是 `roulette_id`（按排本推断的
  `CONTENT_FINDER_POP` 照抄这个字段，而 `CONTENT_FINDER_POP.roulette_id` 是必需字段，名称不同时这条退路写不出档案，2026-12-06 审计 Q5-7；
  两侧都拒绝，但拒绝的环节不同，见文末「两份实现的已知差异」）。
  可选的 `finder_reply`（回执与匹配通知是两条报文的模板，格式文档 §11.1）的 `roulette_field` 执行同样的检查；
  另外它不得描述 `CONTENT_FINDER_POP` 本身、此时 `CONTENT_FINDER_POP` 不得声明选择器、`player_job` 为真时必须有方向与精确长度
  都与回执相同的 `PLAYER_JOB`（`E_PROFILE_CALIBRATION_REPLY`）；`VERIFIED` 模板还须有
  `calibration.finder_reply.roulette_field` 的证据条目（`E_PROFILE_NO_EVIDENCE`）。

### 6. 状态规则

| `compatibility_status` | 要求 | 违反时 |
|---|---|---|
| `UNSUPPORTED` | **不得声明任何消息**；`mentor_roulette_id` 必须为 `null` | `E_PROFILE_UNSUPPORTED_MESSAGES` / `E_PROFILE_UNSUPPORTED_ROULETTE` |
| `CANDIDATE` / `VERIFIED` / `SYNTHETIC` | `mentor_roulette_id` 非 `null`；`CONTENT_FINDER_POP`、`ZONE_INITIALIZATION` 两条消息齐全。`DUTY_RESULT` 可以缺少：缺少时，国服与国际服档案由按内容识别的通关结算给出通关（`docs/protocol-profile-format.md` §12），没有收到结算的副本退出（以及繁中服档案的每一次退出）记为待复核的 `UNKNOWN`，不会推断为完成（`docs/state-machine.md` §3.10） | `E_PROFILE_NO_ROULETTE` / `E_PROFILE_MISSING_MESSAGE` |
| 只含 `hypotheses`、不含消息的 `CANDIDATE` | `mentor_roulette_id` 必须为 `null` | `E_PROFILE_CANDIDATE_ROULETTE` |
| `VERIFIED` | **每一条消息的 opcode** 都要在 `provenance.evidence` 里有一条 `field = "messages.<NAME>.opcode"` 且 `method != "SYNTHETIC"` 的条目 | `E_PROFILE_NO_EVIDENCE` |

`SYNTHETIC` 的特殊之处仅在于此：它**通过**校验，编造常量正是其用途。
但它在实时采集的档案选择中不可见。只有显式传入路径（`--profile` / `--replay-decoded`），
或调用方显式指定 `allowSynthetic`，才能选中它（`ProfileSelector`）。
`AMBIGUOUS` 不是档案中可以写的取值，它由**目录级**判定产生，见下一节。

### 7. 测试样本哈希

`fixtures[]` 中**存在**的文件必须匹配其 `sha256`，不匹配 → `E_PROFILE_FIXTURE_HASH`，拒绝该档案。
`path` 无法构成合法路径（例如含 NUL 字符）→ `E_PROFILE_FIXTURE_PATH`，同样拒绝；Python 校验器对此报告
`fixture path is invalid`。
**不存在**的文件只记一条警告 `W_PROFILE_FIXTURE_MISSING`，并将 `fixture_verified` 置为 `false`。
测试树不会随档案一同部署，缺失不等于被篡改。
路径按档案文件所在目录解析。
以管理员身份运行的 Collector 读取数据目录中的档案（本机校准、共享档案）时另有一条：解析后的路径不在数据目录内也记为
`E_PROFILE_FIXTURE_PATH`，不读取该文件（[privacy-boundary.md](../../docs/privacy-boundary.md) §4.4）。这些档案由 Collector 自己写出，
`fixtures` 总是空的，本校验器与普通权限运行的 Collector 都没有这一条，它也不属于下文的已知差异。

---

## `--list-profiles` 与 `AMBIGUOUS`

单文件校验无法发现两份档案声明同一版本的情况。`ProfileCatalog` 递归扫描整个目录树
（`profile.schema.json` 自身跳过），逐个校验，然后执行一次**冲突判定**：

> 两份**都通过校验**的档案声明了同一个 `(region, game_build)` → **两份都判为 `AMBIGUOUS`，
> 两份都不用。**

按文件名、修改时间或 `compatibility_status` 择一，等于让记录的数据取决于
哪份文件恰好排在前面。协议常量不接受这种隐式选择。

档案根目录的查找顺序为：`--profiles-dir` 显式指定；否则，Release 构建只查找可执行文件目录下的
`protocol-profiles`，Debug 构建另从可执行文件目录与当前工作目录出发逐级向上查找同名目录
（`ProfileCatalog.FindDefaultRoot`）。均未找到时按空目录处理，整体 fail-closed。

---

## 实际输出

### 通过

```console
$ MentorRecorder.Collector.exe --validate-profile protocol-profiles/synthetic/synthetic-v1.json
<repo-root>\protocol-profiles\synthetic\synthetic-v1.json
  profile_id:  synthetic-v1
  region:      UNKNOWN
  game_build:  synthetic-build-1
  status:      SYNTHETIC
  messages:    7
  fixtures:    verified
  result:      VALID
$ echo $?
0
```

### 被拒（将 `mentor_roulette_id` 由 42 改为 43，且未重新盖章）

```console
$ MentorRecorder.Collector.exe --validate-profile build/docs-replay/bad/synthetic-v1.json
<repo-root>\build\docs-replay\bad\synthetic-v1.json
  profile_id:  synthetic-v1
  region:      UNKNOWN
  game_build:  synthetic-build-1
  status:      SYNTHETIC
  messages:    7
  fixtures:    not verified
  warning W_PROFILE_FIXTURE_MISSING at ../../tests/Fixtures/decoded/synthetic_complete.decoded.json: referenced fixture is not present
  …（其余 9 条同类警告省略）
  error E_PROFILE_HASH at $.profile_sha256: profile_sha256 does not match the document
  result:      REFUSED
$ echo $?
1
```

测试样本警告源于该副本位于 `build/` 下，相对路径无法指向测试树。
该警告只会使 `fixture_verified` 变为 `false`，并非拒绝的原因。

### `--json`

```console
$ MentorRecorder.Collector.exe --validate-profile protocol-profiles/cn/cn-unsupported.json --json
{
  "path": "D:\\PRJ\\\u5BFC\u968F\u8BB0\u5F55\\protocol-profiles\\cn\\cn-unsupported.json",
  "profile_id": "cn-unsupported",
  "region": "CN",
  "game_build": "unknown",
  "status": "UNSUPPORTED",
  "message_count": 0,
  "fixture_verified": true,
  "errors": [],
  "warnings": [],
  "ok": true
}
```

`errors[]` / `warnings[]` 的元素形如 `{"code": …, "path": …, "message": …}`。
`ok` 表示 `errors` 为空。

### `--list-profiles`

```console
$ MentorRecorder.Collector.exe --list-profiles --profiles-dir protocol-profiles
protocol profiles root: <repo-root>\protocol-profiles
  cn-unsupported       CN       unknown                UNSUPPORTED fail-closed messages=0
  cn.2026.08.05        CN       2026.08.05.0000.0000   VERIFIED    usable      messages=4
  global-unsupported   GLOBAL   unknown                UNSUPPORTED fail-closed messages=0
  global.2026.11.03    GLOBAL   2026.11.03.0000.0000   VERIFIED    usable      messages=3
  synthetic-cn-shape-v1 UNKNOWN  synthetic-build-3      SYNTHETIC   usable      messages=4
  synthetic-v1         UNKNOWN  synthetic-build-1      SYNTHETIC   usable      messages=7
  tc-unsupported       TC       unknown                UNSUPPORTED fail-closed messages=0
```

各行按文件路径排序。候选档案（`cn/cn.2026.08.05.candidate.json`，状态 `CANDIDATE`）不出现在此列表中。

第四列为**目录级**状态，取值可能为 `AMBIGUOUS`；第五列表示该绑定是否允许状态机工作。
`synthetic-v1` 显示 `usable`，因为合成绑定对**离线重放**可用；
它在实时抓包路径上仍不可见。`--json` 另外给出 `path` / `fixture_verified` /
`error_count`。

### Python 侧

```console
$ python tools/protocol-profile-validator/validate.py protocol-profiles/synthetic/synthetic-v1.json protocol-profiles/cn/cn-unsupported.json protocol-profiles/global/global-unsupported.json
protocol-profiles/synthetic/synthetic-v1.json: OK
protocol-profiles/cn/cn-unsupported.json: OK
protocol-profiles/global/global-unsupported.json: OK
$ echo $?
0
```

失败时逐条打印原因，退出码取所有文件中的最大值：

```console
$ python tools/protocol-profile-validator/validate.py build/docs-replay/bad/synthetic-v1.json
build/docs-replay/bad/synthetic-v1.json: FAILED
  - profile_sha256 mismatch: expected 305694db4442593ebf3cb8ebd3c319c809af116d05fb6f7a940cc194904c07b1
  - a SYNTHETIC profile may only live in protocol-profiles/synthetic/
```

---

## 两份实现的已知差异

两侧检查项一一对应，目标是 Collector 拒绝的档案 Python 校验器也一定拒绝；反过来并不处处成立。
已知差异有以下三处，每一处都是 Python 侧更严格，即 Python 拒绝而 Collector 接受：

1. §4 中 `SYNTHETIC` 位置检查的适用范围：Python 侧无条件检查。
2. UTF-8 BOM：Python 的 `json` 模块拒绝以 BOM 开头的文件，Collector 读取时去掉 BOM 后照常校验。
3. 非法 UTF-8 字节：Python 按严格 UTF-8 读取，遇到非法字节即报告无法读取档案；Collector 的
   `File.ReadAllText` 把非法字节替换为 U+FFFD 后照常校验。

含孤立代理项转义（如 `"\ud800"`）的字符串无法编码为 UTF-8，因而算不出规范化哈希：Python 将该档案判为无效
（`cannot compute the canonical hash`），`--stamp` 不写文件，命令行上其余档案照常检查；Collector 读取该字符串时同样失败。

`enum` 与 `const` 的比较先区分 JSON 类型，与 Collector 的 `JsonSchemaValidator.SameValue` 一致：布尔值不等于任何数字，
因此 `"size": true` 不满足 `[1, 2]`，两侧都拒绝（Python 中 `True == 1`，曾使 Python 侧误判为通过）。

此处保留而非抹平这些差异，是因为 Python 侧的严格检查正是预期的默认要求。
**若将来统一实现，应由 C# 向 Python 看齐，而非放松 Python 侧。**
2026-10-03 审计前，Python 侧曾在四处比 Collector 宽松：`calibration` 的 `roulette_field`
未执行普通字段检查、超出 64 位范围的整数被当作整数、重复键被合并后按合并结果计算哈希、
字符串长度按码点而非 UTF-16 码元计数。四处均已对齐，并各有一条反例测试（`test_loader_parity.py`）。

`calibration.finder_request.roulette_field` 的名称不是 `roulette_id` 时两侧都拒绝，只是环节不同：Python 侧把整份档案判为无效
（`must be named roulette_id`）；Collector 的加载器不检查名称（不报告 `E_PROFILE_CALIBRATION_FIELD`），档案照常加载，
但 `CalibrationTemplate.From` 拒绝把它当作校准模板（返回 `null`），本机校准不会以它为模板。

另有一处**表述**差异，判定结果相同：Python 侧对 `DUTY_RESULT.victory_values`
的非空检查不区分 `compatibility_status`，C# 侧对 `UNSUPPORTED` 跳过该检查。
由于 `UNSUPPORTED` 档案本就不允许声明任何消息，两侧结论始终一致。

---

## 相关文件

| 文件 | 作用 |
|---|---|
| [`../../docs/protocol-profile-format.md`](../../docs/protocol-profile-format.md) | 格式规范、字段语义、证据要求 |
| [`../../protocol-profiles/README.md`](../../protocol-profiles/README.md) | 目录索引与状态含义 |
| `src/Collector/Protocol/Profiles/ProfileLoader.cs` | 权威校验流程 |
| `src/Collector/Protocol/Profiles/JsonSchemaValidator.cs` | 最小 JSON Schema 子集 |
| `src/Collector/Protocol/Profiles/CanonicalJson.cs` | 规范化 JSON 写入器 |
| `src/Collector/Protocol/Profiles/ProfileValidationReport.cs` | 报告与 `--json` 形状 |
| `src/Collector/Protocol/Profiles/ProfileCatalog.cs` | 目录扫描与 `AMBIGUOUS` 判定 |
| `src/Collector/Protocol/Profiles/ProfileSelector.cs` | `region` + `game_build` 选档，`allowSynthetic` |
| `tests/Collector.UnitTests/Protocol/Profiles/ProtocolProfileTests.cs` | 上述每一条检查的测试 |
