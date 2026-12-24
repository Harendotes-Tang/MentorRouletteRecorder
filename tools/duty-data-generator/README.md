# 副本数据生成器 / Duty Data Generator

本工具从公开来源生成 `data/duties/<region>.<data_version>.json`。本文面向需要更新副本映射数据的维护者。
本工具基于 Python 3，**只使用标准库**；`--game-names` 与 `--status-icons` 模式仅在需要繁体转换时额外使用 OpenCC，见下文。

```bash
python tools/duty-data-generator/generate.py --version 2026-09-04
python tools/duty-data-generator/generate.py --dry-run       # 抓取并统计，不写文件
python tools/duty-data-generator/generate.py --add-party-size data/duties/cn.2026-09-04.json data/duties/global.2026-09-04.json
                                                             # 给已有文件补 party_size，其余不动
python tools/duty-data-generator/generate.py --add-name-preferences data/duties/cn.2026-09-04.json data/duties/global.2026-09-04.json
                                                             # 补经审计的按名优先字段，保留原名与编号
python tools/duty-data-generator/test_generate.py            # 离线单元测试，不联网
```

## 更新导随池

在仓库根目录运行下列命令。第一条只打印各区服的版本、条数以及新增、删除和改名的副本。核对变化后再写出。

```powershell
python -X utf8 tools/duty-data-generator/generate.py --mentor-pool --dry-run
python -X utf8 tools/duty-data-generator/generate.py --mentor-pool
python -X utf8 tools/duty-data-generator/test_mentor_pool.py
```

审核 `data/mentor-pool/` 下的 `cn.json`、`tc.json`、`global.json`，将变更文件原样发布到
`MentorRecorder-Calibrations` 仓库 `main` 分支的 `mentor-pool/v1/`。采集服务随包内嵌同一组文件。
生成器不会推送。单服 `generation` 是生成时的 UTC Unix 秒，发生变更时必须高于已发布值。
重复抓取相同来源版本和名单时保留原文件与原发布序号。不要只改名单却沿用原发布序号。

三服均读取各自的 `ContentFinderCondition.MentorRoulette`，只收录标记为真的行，按副本编号排序，
不从旧版本或其他区服补行。国服和繁中服的导出分别由 `--cn-ref`、`--tc-ref` 固定提交，
默认解析 `master`、`main` 的最新提交。国际服 `--game-version` 接受 XIVAPI 版本键，默认最新，
每页均要求相同的版本。实际提交、版本键、请求地址与响应摘要见各表 `provenance`。
此模式不接受 `--version`，默认不保存原始下载。

国服已核验的导出格式把练级随机表头标在数字列，轮盘布尔段实际后移一列。仅对已核验的国服列名与类型组合
做此校正。遇到未知布局要复核轮盘字段与布尔段后再更新 `mentor_pool.py` 中的布局指纹，不能仅替换摘要。
缺列、重复编号、非法标记、空名单、超过客户端上限或抓取失败时，整批不写入。

## 参数

| 参数 | 默认 | 说明 |
|---|---|---|
| `--version <label>` | 当天的 UTC 日期（`YYYY-MM-DD`） | 写进文件名与 `data_version` 的**数据版本**标签；各模式都只接受 `YYYY-MM-DD` |
| `--out-dir <dir>` | `data/duties` | 输出目录 |
| `--raw-dir <dir>` | 临时目录 | 原始下载的存放位置，不进入仓库：指向仓库目录或其子目录时直接拒绝运行（退出码 2）；未指定时在系统临时目录（`TMP` / `TEMP`）下新建，临时目录本身位于仓库内时同样拒绝运行。`--dry-run` 时不保存原始下载 |
| `--dry-run` | 关 | 抓取并打印统计，**不写任何文件**：不写输出、不保存原始下载、不创建临时目录 |
| `--game-version <key>` | XIVAPI 当前版本 | 将每一页请求固定到该游戏版本，即 `provenance.xivapi_game_version` 记录的键。无论是否指定，`ContentFinderCondition` 的每一页都必须报告同一个游戏版本：某页未报告版本、与指定的版本不同或与第 1 页不同时，生成器报错退出（退出码 1），不写任何文件 |
| `--add-party-size <file>…` | — | 为已有的 `CN` 和 `GLOBAL` 目录逐行补写 `party_size`（置于 `level` 之后），保留行顺序与其余字段；按各文件记录的 `xivapi_game_version` 抓取（`--game-version` 只用于未记录版本的文件，与记录的版本不同时拒绝），来源记入 `provenance.party_size`。联网前检查所有输入的 `region`，包含 TC 文件的批次会退出。TC 队伍人数由 `--tc-catalogues` 从繁中服来源生成 |
| `--add-name-preferences <file>…` | — | 按文件原有游戏版本复核显式规则，只为经审计的编号补 `preferred_for_name_matching: true`，来源记入 `provenance.name_matching`；不抓取当前中文名称，不改旧来源、字段或顺序。拒绝覆盖游戏版本；校验失败不写任何文件。与其他生成／补写模式分开运行。繁中服文件（`region` 为 `TC`）不经 XIVAPI，离线按该文件自身的行复核同一规则（见「繁中服目录」）；对它指定 `--game-version` 即拒绝运行 |

一次运行**同时**写出 `global.<version>.json` 与 `cn.<version>.json`。
两者共用同一次 XIVAPI 抓取，仅名称所用的列不同。
普通生成、繁中服生成及批量补写都在文件完整写入同目录的临时文件后才替换目标。
替换其中一份失败时，恢复已经替换的文件。恢复也失败时，错误消息会列出对应文件及可用备份。

## 数据来源与字段

| 步骤 | 来源 | 请求数 |
|---|---|---|
| 英文名 / `TerritoryType` / `ContentType` / 等级需求 / 队伍人数 | `https://v2.xivapi.com/api/sheet/ContentFinderCondition?fields=…&limit=500&after=…[&version=…]` | ≤ 10（分页，2026-09-04 版本实际为 3） |
| 简体中文名与国服客户端的 `TerritoryType` | 先经 `https://api.github.com/repos/thewakingsands/ffxiv-datamining-cn/commits?sha=<--cn-ref>&per_page=1` 将 `--cn-ref`（默认 `master`）解析为一个提交，再读 `https://raw.githubusercontent.com/thewakingsands/ffxiv-datamining-cn/<提交>/ContentFinderCondition.csv`；该提交、提交说明与客户端版本记入 `provenance.datamining_cn`，`datamining_cn_url` 为固定到该提交的地址 | 2 |

XIVAPI 侧只请求这些字段：
`Name,ClassJobLevelRequired,ContentType.Name,TerritoryType.ExVersion.Name,ContentMemberType.MembersPerParty,ContentMemberType.PartyCount,HighEndDuty,MentorRoulette,TerritoryType.ContentFinderCondition.Name`。
`territory_id` 取自 `TerritoryType` 链接自身的 row id；国服文件的行改用国服导出 CSV 自己的 `TerritoryType`（采集服务按国服客户端发送的领地查找国服副本，而 XIVAPI 描述的是国际服客户端，重制副本会先在国际服换到新领地）。两者不同的行号记入 `provenance.datamining_cn_territory_differs_from_xivapi`；国服列能读出数字的行不足九成、或不同的行超过 5 行且超过 5%（与 `game_names.TerritoryAudit` 相同的阈值）时，说明导出的列或行号变了，生成失败且不写文件。2026-12-16 用 `cn.2026-09-04.json` 记录的同一份 CSV（SHA-256 一致）核对：857 行领地全部一致。
`expansion` 取自其下一层的 `ExVersion.Name`，取不到时写 `UNKNOWN`。
`party_size` 为 `MembersPerParty × PartyCount`，取值如 4 / 8 / 24；两者缺一或非正整数时写 `null`。
`大型任务` 中 8 人副本与 24 人团队副本共用一个 `ContentType`，由该字段区分。

`preferred_for_name_matching` 是显式审计后的按名解析偏好，由本工具唯一维护。
当前仅有 `{944: 69}`：两者英文名忽略大小写相同，均为 `Trials`、90 级、8 人且
`HighEndDuty=false`；69 的 `MentorRoulette=false`，944 为 `true`，两者领地均回指 944。
上述事实任一变化即拒绝生成优先项，要求重新核对。完整生成和补写模式采用同一校验；
补写另检查旧文件中的两个启用条目仍同名。只为 944 增加 `true`，保留 69 的真实身份。
这些资格字段仅用于验证这条规则，不对其他同名副本自动套用；不能把领地回指理解为身份合并。
繁中服目录中 69 与 944 同样同名（`阿修羅殲滅戰`），同一规则也写入 TC 文件，复核方式见「繁中服目录」一节。

两个来源按 `ContentFinderCondition` 的**行号**（`content_id`）关联。
TLS 最低版本为 1.2，证书校验开启。两项均定义在 `http_get()` 中，任何降级都会是一次可见的改动。
每次下载最多读取 64 MiB（`MAX_DOWNLOAD_BYTES`；图标另有更小的上限），超出即失败；重定向最多跟随 3 次，
且只跟随到 https 上的三个来源主机（`SOURCE_HOSTS`：XIVAPI、GitHub API 与 raw.githubusercontent.com），
指向其他主机或明文 http 的重定向直接失败（`SourceRedirects`）。
User-Agent 固定为 `MentorRecorder-duty-data-generator/1.0 (+local, no telemetry)`。

## 游戏版本更新后的处理

副本映射是**纯展示数据**，与协议档案无关，因此无需等待任何证据：

1. 执行一次 `--dry-run`，核对行数与上一版的差异。差异过大通常意味着上游结构变更；
2. `python tools/duty-data-generator/generate.py --version <新的 UTC 日期>`；
3. 新文件与旧文件**并列保留**，不得删除旧文件。`DutyCatalog` 采用最新版本，
   并用更旧的版本**补充缺失项**，使新表中已删除的 `content_id` 仍可查到名称；
4. `provenance.xivapi_game_version` 记录 XIVAPI 报告的游戏版本串，用于事后核对。

CSV 的 `Name` 列**按列名定位**。上游表头变更时，生成器**报错退出**，退出码为 1，
不会将各值整体错位一列，现有文件保持原样。
XIVAPI 侧的链接字段允许缺失：取不到时写 `null` / `UNKNOWN` / `其他`，不作猜测。
因此更新版本后应检查 `duty_category` 中 `其他` 的数量是否异常增长。

## 不做的事项

- **不复制游戏数据文件**：只取出"行号 → 名称 / 分类 / 领地 / 等级"这一层映射。
- **不把原始下载放进仓库**：原始 JSON/CSV 写入临时目录，仓库中只保留其 SHA-256；
  `--raw-dir` 指向仓库内，或未指定时系统临时目录位于仓库内，均拒绝运行。
- **不编造中文名**：没有中文名的行不会进入 `cn.*.json`，UI 显示 `未知副本`。
- **不在抓取失败时写文件**：任一来源失败 → 打印原因，退出码 1，现有文件保持不变。
- **不按队伍人数改写分类**：`duty_category` 只由 `ContentType` 决定，人数单独写入
  `party_size`。详见 `data/duties/README.md` 中关于 24 人副本的说明。

## 多语言名称（`--game-names`）

`generate.py --game-names` 生成 `data/i18n/game-names.<data_version>.json`：
为基准简体中文数据（`data/duties/cn.<date>.json`、`data/jobs/jobs.json`、`data/roulettes/cn.json`）
中的每个编号补充繁体中文（zh-TW）、英文（en）、日文（ja）名称，并给出副本分类与资料片标签的译名。
副本分类的译名取该分类所由来的 `ContentType` 的名称；`团队任务` 例外，取随机任务编号 15（Alliance Raids）的名称
（`game_names.py` 的 `CATEGORY_LABEL_ROULETTES`），因为软件把全部标准 24 人团队任务显示为这一分类，
而它所由来的 `Chaotic Alliance Raid` 只是其中一个副本。该编号缺少名称而分类又被用到时，生成器报错退出。

```bash
python tools/duty-data-generator/generate.py --game-names --version 2026-12-14 --tc-ref 8adc04cbe4eb469017025a80d9a439451805523d --cn-ref 2c6741cffe3cfe70f093c54c463791364e515d8d
python tools/duty-data-generator/generate.py --game-names --dry-run   # 抓取并统计，不写任何文件
python tools/duty-data-generator/test_game_names.py                   # 离线单元测试（解析、合并、写出）
python tools/duty-data-generator/test_generate_game_names.py          # 含 --game-names 的抓取与命令行测试
```

职责按静态硬边界检查（NET-007 / NET-010，见 `docs/privacy-boundary.md`）划分：
`generate.py` 是本工具中唯一联网的脚本，也是仓库中唯一下载游戏数据表的脚本（`NET-010` 另外只按精确路径放行
CI 发布同步脚本 `tools/release-mirror/sync_release.py`），负责全部请求、URL 构造与原始下载的记录；
`game_names.py` 不联网，只接收已抓取的数据，负责解析 CSV、合并译名、OpenCC 回退与写出文件。

- 英文与日文取自 XIVAPI v2（`language=en` / `language=ja`），固定为基准副本文件记录的 `xivapi_game_version`；
- 繁体中文取自 `thewakingsands/ffxiv-datamining-tc`（繁體中文版客户端的 SaintCoinach 导出），固定为运行时解析出的提交；
- 繁中客户端尚未收录的名称以 OpenCC `s2twp` 由简体中文转换，并列入 `zh-TW_converted`。
  OpenCC 是本工具唯一的第三方依赖，且只在需要转换时才导入（`python -m pip install opencc`）；
  离线测试多以替身函数代替，未安装 OpenCC 时单独运行仍可执行，只跳过核对真实转换的一项。
  经 `scripts/run-python-tool-tests.ps1`（`verify.ps1` 的工具自测关卡）运行时则必须安装：`tools/requirements-ci.txt`
  固定了 `opencc==1.4.2`，缺少它时自测在运行前即失败；任何一项被跳过也会使该次验证只算部分验证。

`--raw-dir`、`--dry-run` 与失败时不写文件的规则与生成副本数据时相同；
`--out-dir` 在 `--game-names` 模式下默认为 `data/i18n`。
来源、字段、文本规则与许可说明见 [`../../data/i18n/README.md`](../../data/i18n/README.md)。

## 繁中服目录（`--tc-catalogues`）

```bash
python tools/duty-data-generator/generate.py --tc-catalogues --version 2026-12-14 --tc-ref 8adc04cbe4eb469017025a80d9a439451805523d
python tools/duty-data-generator/test_tc_catalog.py
```

此模式仅从同一固定提交的繁中客户端导出读取 `ContentFinderCondition`、`TerritoryType`、
`ContentType`、`ExVersion`、`ContentMemberType`、`ContentRoulette`，生成
`data/duties/tc.<version>.json` 和 `data/roulettes/tc.json`；不改 CN/GLOBAL 或游戏译名文件。
`--out-dir` 控制副本目录，`--roulettes-out-dir` 控制随机任务目录。
所有联网仍由 `generate.py` 执行，`tc_catalog.py` 只做离线解析。

只有 TC 源中实际具名的行才会进入目录，名称和领地直接取 TC 值，不用简转繁回退，也不从 CN 文件
继承任何字段。经审计的同名解析偏好（当前为 `{944: 69}`，见「数据来源与字段」）是按 `content_id` 定义、
已对照 XIVAPI 审计过的规则，生成目录时离线套用于 TC 行：两行均启用、本地化名称相同、等级相同、领地不同时，
为 944 写入 `preferred_for_name_matching: true`，并在 `provenance.name_matching` 记录依据与规则；
TC 导出缺少其中一行时不套用，两行不再符合上述条件时报错退出，留待重新核对。对已有 TC 文件补写同一偏好用
`--add-name-preferences`，同样离线完成。
分类与资料片通过 TC 的链接编号投影为项目已有的稳定键，原文标签另记入来源。
源包含该行只证明客户端导出存在该行，不能证明实服开放、线上的随机任务编号或协议可用。
随机任务 `enabled` 对应源 `IsInDutyFinder`，不代表经过实服验收。

解析器要求列名、类型、行宽、整数编号及引用完整性一致，并拒绝缺失来源、重复编号、
空目录或无法追溯客户端版本的提交。当前 TC 导出的队伍人数列没有具名字段，因此
`party_size` 为 `null`；生成器不猜列号，也不在文件中从其他区服补值。若未来来源提供具名的
`MembersPerParty` / `PartyCount`，再使用其乘积。文件中的 `null` 表示「没有信息」：采集服务与桌面端组装目录时，
让这样的行借用其他区服同一 `content_id` 的行一致给出的人数（各区服不一致时不借），TC 的标准团队任务因此按 24 人归入
`团队任务`，见 [`../../data/duties/README.md`](../../data/duties/README.md)。

`provenance` 保存完整提交、提交消息中的客户端版本、每张 CSV 的固定 URL/SHA-256、
抓取时间和原始/具名行数。`--tc-ref` 省略时先解析当前 `main` 为完整提交；复现时使用
已记录的完整提交，并把 `provenance.fetched_at_utc` 传给 `--tc-fetched-at`，即可保留时间字段并生成
字节相同的结果。原始下载仍留在仓库外，`--dry-run` 不保留文件。

## 状态效果图标（`--status-icons`）

`generate.py --status-icons` 生成桌面端在提醒正文中显示的状态效果图标及其四种客户端语言的名称：
`src/Desktop/resources/icons/statuses/icon_<icon_id>.png` 与 `src/Desktop/resources/icons/statuses.json`。
收录哪些状态由 `status_icons.py` 的 `CURATED` 表决定（53 种副本攻略常提到的状态），因是日常用词而不收录的状态记在 `EXCLUDED` 中。
收录状态中同时是日常用词的个别名称（`加重`、`Heavy`、`Slow`，会给「伤害加重」或句首的 “Heavy tankbuster” 配上图标）记在 `EXCLUDED_NAMES` 中，
与少于 2 个字符的名称一样写入该行的 `left_out_names`、不参与匹配，该状态的其他名称照常匹配（维护者 2026-12-06 决定）。
`test_status_icons.py` 的 `BundledStatusIconsTests` 核对提交的 `statuses.json` 与 `statuses/*.png`：行序与 `CURATED` 一致、
每个图标的字节数、SHA-256 与尺寸与该行记录一致、目录中没有无行对应的图标、名称遵守上述排除规则，且文件正是生成器写出的格式。

```bash
python tools/duty-data-generator/generate.py --status-icons --dry-run   # 抓取并打印表格，不写任何文件
python tools/duty-data-generator/generate.py --status-icons             # 最新数据，覆盖图标与 statuses.json
python tools/duty-data-generator/generate.py --status-icons --game-version <键> --cn-ref <提交> --tc-ref <提交>
                                                                         # 按 statuses.json 记录的版本重建
python tools/duty-data-generator/test_status_icons.py                   # 离线单元测试（挑选、合并、写出）
python tools/duty-data-generator/test_generate_status_icons.py          # 含 --status-icons 的抓取与命令行测试
```

重建所需的三个值分别是 `provenance.xivapi.game_version`、`provenance.datamining_cn.commit` 与 `provenance.datamining_tc.commit`。

- 英文与日文名称、图标编号与 `_hr1.tex` 路径取自 XIVAPI v2 的 `Status` 表（`language=en` / `language=ja`），每页固定到同一游戏版本；
- 简体中文与繁体中文名称取自 `ffxiv-datamining-cn` 与 `ffxiv-datamining-tc` 的 `Status.csv`，各固定为运行时解析出的提交；繁中客户端缺少的状态以 OpenCC `s2twp` 由简体中文转换，并在该行记为 `zh_hant_source: opencc`；
- 图标取自 XIVAPI 的 `api/asset`（`format=png`，同一游戏版本）。单个响应最多 16 MiB，PNG 的宽高各最多 1024 像素。生成器先验证数据块、校验和、结束标记和完整的压缩像素流，再写入图标并在 `statuses.json` 记录尺寸、字节数与 SHA-256。

`statuses.json` 位于 `src/` 下，静态边界检查不允许其中出现 GitHub API 与原始内容主机名（NET-007），因此它只记录两个 CSV 的仓库、提交、客户端版本与 SHA-256，不记录请求地址。
联网与 URL 构造只在 `generate.py` 中；`status_icons.py` 不联网，负责挑选、合并名称与写出。全部下载成功后才写文件：每个文件先完整写到目标旁的临时文件，
全部写好后，先把每个将被替换的原有文件复制一份在旁，再逐个替换（清单最后）；某一个替换失败时，已替换的文件改回原有内容
（原先没有的图标删去），然后才报告错误；全部替换成功后才删去不再使用的 `icon_*.png`。因此写出或替换中途失败时原有的图标与清单保持不变；
恢复也失败时（例如文件被其他程序占用），错误会列出未能恢复的文件及可用备份，备份保留在目标目录。`--raw-dir`、`--dry-run` 的规则与其他模式相同，`--out-dir` 在本模式下默认为 `src/Desktop/resources/icons`。
图标与名称的版权说明见 [`../../src/Desktop/resources/icons/LICENSE-NOTE.md`](../../src/Desktop/resources/icons/LICENSE-NOTE.md)。

## 输出

字段说明与加载/回退规则见 [`../../data/duties/README.md`](../../data/duties/README.md)。
`provenance` 记录逐页 URL、抓取时间、行数与原始下载的 SHA-256，
因此一份结果可以在不再分发上游数据的前提下复现与核对。

## 许可

- 游戏数据 © SQUARE ENIX CO., LTD.；本项目与 SE 无关联。
- XIVAPI v2 是公开只读 API。
- **`thewakingsands/ffxiv-datamining-cn` 没有 LICENSE 文件**
  2026-09-04 核对结果为：GitHub API 返回 `license: null`，`raw.../LICENSE` 返回 404。
  该来源因此没有明示的再分发许可。此情况已记入
  [`../../data/duties/README.md`](../../data/duties/README.md)。
  在此问题解决之前，应将 `cn.*.json` 视为可能需要改为"安装时本地生成"的数据。

## 离线测试

`sample/` 下为一份**人为缩小的**样例，包含 4 行 XIVAPI 数据（其中两行带人数）与 4 行 CSV 数据。
副本目录的测试 `test_generate.py` 仅使用该样例，因此可以在完全无法访问外网的 CI 上运行（`--game-names` 的抓取测试在
`test_generate_game_names.py`，使用 `sample/game-names/` 下的合成来源，同样不联网）：

```bash
python tools/duty-data-generator/test_generate.py
```

覆盖范围：CSV 表头按列名定位（上游结构变更时报错而非错位）、
英文与中文两种本地化的行筛选、分类映射与未映射回落、
`territory_id` / `expansion` / `level` 的透传、`party_size` 的计算与缺失时的 `null`、
`--add-party-size` 只增加一个字段且不改变行序、排序稳定性、`provenance` 组装、
`--dry-run` 不写任何文件（使用模拟下载函数，不保存原始下载、不留临时目录）、`--raw-dir` 或系统临时目录位于仓库内时拒绝运行。
另有一条测试读取随包的 `data/duties/*.2026-09-04.json`，确认随机任务涉及的各类行均带有人数。
