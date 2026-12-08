# 第三方声明 / Third-Party Notices

**FF14 导随记录器 / FF14 Mentor Roulette Recorder**
本项目以 **GPL-3.0-or-later** 发布。完整许可证文本见 [`LICENSE`](LICENSE)。

本文件列出本软件使用的第三方组件及其许可证。
详细的调查记录、版本证据与结论推导见
[`docs/third-party-licenses.md`](docs/third-party-licenses.md)。

调查日期：2026-09-04。

---

## 决定本项目许可证的两个组件

### Machina / Machina.FFXIV

- 版本：`Machina.FFXIV` 2.4.8.3、`Machina` 2.3.1.3
- 作者：Ravahn
- 许可证：**GNU General Public License v3.0**
- 来源：https://github.com/ravahn/machina

用于重组已确认属于 FF14 的 TCP 流并解码 FFXIV 消息。实时原始报文由
SharpPcap 的只读 Npcap 入口交付。本软件不使用 Raw Socket，也不使用注入式钩子。
包内附带的原生载荷 `deucalion-*.dll` 在构建阶段即从输出中剔除。

### Qt 6.12.1

- 许可证：多数模块 **GNU LGPL v3.0**；本软件使用的 **Qt Graphs** 为 **GNU GPL v3.0 only**
- 来源：https://www.qt.io/ ，许可说明 https://doc.qt.io/qt-6/licensing.html

本软件代码直接使用的模块：Qt Core、Qt Gui、Qt Qml、Qt Quick、Qt Quick Controls、
**Qt Graphs**（GPLv3-only）、Qt TextToSpeech、Qt Multimedia、Qt Svg、Qt Widgets（仅系统托盘）。
`windeployqt` 按导入关系另行收集并随包分发的模块包括 Qt Network、Qt OpenGL、Qt Quick Layouts、Qt Quick Shapes、
Qt Quick Effects、Qt ShaderTools、Qt Quick 3D（GPLv3-only）、**Qt Lottie Animation**（GPLv3-only）与
**Qt Virtual Keyboard**（GPLv3-only）；随包分发的完整清单以发行包中的 `Qt6*.dll` 为准。

`windeployqt` 另从 Qt 安装目录复制不属于 Qt 模块的 DLL，同样随包分发：

- `opengl32sw.dll`：Qt 预编译包附带的 Mesa llvmpipe 软件 OpenGL 渲染器，系统没有可用的 OpenGL 2.0 实现时由 Qt 加载。
  Qt 文档的 Mesa llvmpipe 归属说明登记其许可为 MIT License 与 Boost Software License 1.0（Copyright (C) 1999-2007 Brian Paul 等）。
- `D3Dcompiler_47.dll`：Microsoft 的 Direct3D HLSL 编译器（文件说明为 “Direct3D HLSL Compiler for Redistribution”，
  版本 6.3.9600.16384，© Microsoft Corporation），随 Qt 6.11.2 预编译包提供，只在以 Qt 6.11.2 构建的发行包中。
  Qt 6.12.1 的预编译包不再附带它，`windeployqt` 也不再部署它。其再分发条款本项目尚未核对。

Qt Multimedia（LGPL-3.0）仅用于播放在线语音返回的 WAV 音频（`QSoundEffect`）。
发行包仅包含其 Windows 多媒体后端（`multimedia\windowsmediaplugin.dll`，使用 Windows
自带的 Media Foundation），**不包含** FFmpeg 后端与 FFmpeg 库（`avcodec` / `avformat` /
`avutil` / `swresample` / `swscale`）。发行包中一旦出现上述文件，`scripts/package.ps1` 即判定失败。

由于 Machina.FFXIV（GPLv3）与 Qt Graphs（GPLv3-only），
本项目**必须**以 GPL-3.0-or-later 发布，**无法**闭源分发。

LGPL-3.0 全文随包提供于 `docs/licenses/LGPL-3.0.txt`。发行包中的 `libgcc_s_seh-1.dll`、
`libstdc++-6.dll`、`libwinpthread-1.dll` 为 MinGW-w64 / GCC 运行时库，按 GPL-3.0 附
GCC Runtime Library Exception 3.1 分发（`docs/licenses/GCC-RUNTIME-LIBRARY-EXCEPTION-3.1.txt`）。

QtGraphs 6.11.2 使用本项目专用的两行修补版：Windows 纹理尺寸探测改用 D3D11，不屏蔽日志，也不关闭 2D/3D 功能。对应原始源码包、补丁、固定哈希、GPL-3.0-only 正文和重建说明均随包提供于 `docs/licenses/qtgraphs/`；实际 DLL 与 SDK 指纹记录于其中的 `runtime.json`。以 Qt 6.12.1 构建的版本不再修补：该 SDK 的 Qt Gui 编译了 Direct3D 12 支持，原样的 QtGraphs 探测不再报警，发行包随附 SDK 自带的未修改 `Qt6Graphs.dll`。`docs/licenses/qtgraphs/` 仍随包提供，只对以 Qt 6.11.2 构建的版本有效，这样的包里才有 `runtime.json`。

---

## 其他组件

### Excel 97–2003 二进制 XLS 导入

仅 XLS 只读导入使用固定 **NPOI 2.7.6**（Apache-2.0），来源为
[NPOI 对应提交](https://github.com/nissl-lab/npoi/tree/a0f50a01a845aa4dd793cee0ac5b776745966cb6)。
不使用 Excel COM、不运行公式或宏、不解码工作簿内图片。NPOI 2.8 系列未进入本项目。

| 组件 | 实际版本 | 许可证 |
|---|---|---|
| NPOI | 2.7.6 | Apache-2.0 |
| BouncyCastle.Cryptography | 2.6.2 | MIT |
| Enums.NET | 5.0.0 | MIT |
| ExtendedNumerics.BigDecimal | 2025.1001.2.129 | MIT |
| MathNet.Numerics.Signed | 5.0.0 | MIT |
| Microsoft.IO.RecyclableMemoryStream | 3.0.1 | MIT |
| NSax | 1.0.2 | LGPL-3.0-only |
| SharpZipLib | 1.4.2 | MIT |
| SixLabors.Fonts | 1.0.1 | Apache-2.0 |
| Microsoft.Bcl.Cryptography | 10.0.15 | MIT |
| System.Formats.Asn1 | 10.0.15 | MIT |
| System.Security.Cryptography.Pkcs | 10.0.15 | MIT |
| System.Security.Cryptography.Xml | 10.0.15 | MIT |
| System.IO.Hashing | 8.0.0 | MIT |
| ZString | 2.6.0 | MIT |

字体库由 NPOI 公式解析内部引用，保留其未经修改的 Apache-2.0 二进制。
**SixLabors.ImageSharp 4.1.4 仅用于编译，不进入运行或发布资产**；三个项目只取
`compile` 资产，旧版本的五项告警抑制已删除。其原始 Split License 第 2 节对本项目的
GPL-3.0-or-later 开源使用授予 Apache-2.0，适用说明和原始全文均保留在下述目录。
实际还原包、版本、源码提交、版权、包 SHA256/内容 SHA512、运行 DLL 哈希与许可证全文
在 [`docs/licenses/xls/`](docs/licenses/xls/)；其中 NSax 保留 LGPL-3.0 全文和确切源码地址。
审核说明见 [`docs/licenses/xls/README.md`](docs/licenses/xls/README.md)。

### 离线截图文字识别

随包的 `ocr/` 使用 **RapidOCR 3.10.0**（Apache-2.0）、**ONNX Runtime
1.32.0**（MIT）和 **CPython 3.12.16**（PSF-2.0 及内嵌第三方声明）。固定本地模型为
`PP-OCRv6_det_small.onnx`、`PP-OCRv6_rec_small.onnx` 和
`ch_ppocr_mobile_v2.0_cls_mobile.onnx`（Apache-2.0）。
识别程序由 PyInstaller 冻结为自包含 Windows x64 CPU 程序；PyInstaller 按
GPL-2.0-or-later 附 Bootloader Exception，程序不依赖用户安装的 Python 或 GPU。
运行时不下载模型、不上传截图。

实际冻结依赖包括 NumPy、OpenCV、Pillow、PyYAML、Shapely、pyclipper、
colorlog/colorama、requests 及其传递依赖，以及 CPython 内嵌的
OpenSSL、Expat、XZ liblzma 和 zlib。构建来源记录还保留 PyInstaller 构建工具的声明。
每个实际文件、内嵌组件、版本、来源、SHA256 和许可证归属均记录于
`ocr/OCR-DEPENDENCIES.json`；完整许可证和上游版权声明位于 `ocr/licenses/`。
源码中的固定依赖清单为 `docs/licenses/ocr/dependency-manifest.json`，其所列许可证文本的源码副本位于
`docs/licenses/ocr/local-ai/`。`docs/licenses/ocr/` 顶层另有 39 份许可证文本（Tesseract、tessdata-fast、Leptonica、
libarchive、JBIG-KIT、libiconv、Python 3.11.9、OpenSSL 3.0.13、xz 5.2.5 等），随 1.7.0-beta.1 加入，属于 1.7.0-beta.3
改用上述本地识别程序之前的 Tesseract 方案。本软件已不包含这些组件，依赖清单也不引用这些文本；它们只保留在源码仓库中，
不随发行包分发（打包时排除，`scripts/package.ps1`、`scripts/package-docs.txt`）。

识别框架来源：[RapidOCR](https://github.com/RapidAI/RapidOCR)；
推理运行时来源：[ONNX Runtime](https://github.com/microsoft/onnxruntime)；
模型来源与固定文件哈希逐项记录在上述清单中。

小型职业图标分类器由现有本地游戏图标派生，来源记录位于
`src/Desktop/resources/models/job-icon-classifier.metadata.json`。它遵循已有游戏素材的
素材开关和非商业分发边界，不建立新的上游许可。维护者于 2026-10-10 明确要求发布
本次 Beta，当前固定权重的发布授权、版本与 SHA256 登记在上述元数据中；新训练产物仍默认待审核。

| 组件 | 版本 | 许可证 |
|---|---|---|
| Microsoft.Data.Sqlite / .Core | 10.0.15 | MIT |
| SQLitePCLRaw.core / .bundle_e_sqlite3 / .config.e_sqlite3 / .provider.e_sqlite3 | 3.0.5 | Apache-2.0 |
| SQLite（`e_sqlite3`，经由 `SQLite` 包附带） | 3.53.4 | Public Domain |
| SharpPcap | 6.3.1 | MIT |
| PacketDotNet（SharpPcap 的传递依赖） | 1.4.8 | MPL-2.0 |
| System.Memory | 4.6.3 | MIT |
| System.Text.Encoding.CodePages | 9.0.5 | MIT |
| System.Runtime.CompilerServices.Unsafe | 6.0.0 | MIT |
| .NET 8 运行时（Collector 以自包含方式发布，随包分发） | 8.0.x：补丁版本随打包所用的 .NET SDK 而定，以包内 `MentorRecorder.Collector.runtimeconfig.json` 的 `includedFrameworks` 为准（1.10.0 为 8.0.29，1.10.1-beta.3 为 8.0.34） | MIT |
| MinGW-w64 GCC 运行时（`libstdc++`、`libgcc`） | GCC 15.1 | GPL-3.0 **with GCC Runtime Library Exception** |
| xUnit.net（仅测试，不随发布分发） | 2.9.3 | Apache-2.0 |
| xunit.runner.visualstudio（仅测试） | 4.0.0 | Apache-2.0 |
| Microsoft.NET.Test.Sdk（仅测试） | 18.12.0 | MIT |
| JsonSchema.Net（仅测试） | 7.4.0 | MIT |
| Json.More.Net（仅测试，JsonSchema.Net 的传递依赖） | 2.1.1 | MIT |
| JsonPointer.Net（仅测试，JsonSchema.Net 的传递依赖） | 5.3.1 | MIT |
| Humanizer.Core（仅测试，JsonPointer.Net 的传递依赖） | 2.14.1 | MIT |

SharpPcap 与 PacketDotNet 使用未经修改的 NuGet 二进制。许可证全文分别见
`docs/licenses/SharpPcap-MIT.txt`、`docs/licenses/PacketDotNet-MPL-2.0.txt`。
对应源码：[SharpPcap 6.3.1](https://github.com/dotpcap/sharppcap/tree/bfedf297e7410ffcf44e05d14f7fbef304f20895)、
[PacketDotNet 1.4.8](https://github.com/dotpcap/packetnet/tree/690707ce56d6e9c266daf6236c4f76ac5035334c)。
SQLitePCLRaw 的原始包声明、包哈希、实际发布 DLL 哈希及 Apache-2.0 全文见
[`docs/licenses/sqlite/`](docs/licenses/sqlite/)；SQLite 本体的 public domain 声明见
[SQLite 官方版权说明](https://www.sqlite.org/copyright.html)。
新增 .NET 组件的 MIT 文本与 CodePages 附带声明见 `docs/licenses/dotnet-MIT.txt`、
`docs/licenses/System.Text.Encoding.CodePages-NOTICES.txt`。

> **`JsonSchema.Net` 仅出现在 `tests/Collector.IntegrationTests/`**，
> 用于按 `contracts/ipc-v1.schema.json` 校验 Collector 的每一条应答、事件与请求样本。
> 产品代码中的 JSON Schema 校验由本仓库自有的
> `src/Collector/Protocol/Profiles/JsonSchemaValidator.cs` 承担。协议档案 schema 是硬安全边界，
> 该实现有意保留在本仓库及本仓库的许可证之内。因此这四个包**不进入发布产物**。

### 内置字体（SIL Open Font License 1.1）

四款字体原样编入 `MentorRecorder.Desktop.exe` 的 Qt 资源，各自的许可证全文一并编入
（Cinzel、IBM Plex Mono、Noto Serif SC、Noto Sans SC 的 OFL 文本），源文件位于
`src/Desktop/resources/fonts/`。逐项说明见 [`docs/third-party-licenses.md`](docs/third-party-licenses.md) §3.2–3.3。

| 字体 | 字重 | 版权 | 许可证全文 | 来源 |
|---|---|---|---|---|
| Cinzel | Regular、Bold | Copyright 2020 The Cinzel Project Authors | `src/Desktop/resources/fonts/OFL.txt` | https://github.com/NDISCOVER/Cinzel |
| IBM Plex Mono 2.005 | Medium、SemiBold | Copyright © 2017 IBM Corp. with Reserved Font Name "Plex" | `src/Desktop/resources/fonts/IBMPlexMono-OFL.txt` | https://github.com/IBM/plex（`@ibm/plex-mono@2.5.0`） |
| Noto Serif SC 2.003 | Regular、Bold | © 2017-2024 Adobe | `src/Desktop/resources/fonts/NotoSerifSC-OFL.txt` | https://github.com/notofonts/noto-cjk（固定提交和 SHA256 见字体目录 README） |
| Noto Sans SC 2.004 | Regular | © 2014-2021 Adobe | `src/Desktop/resources/fonts/NotoSansSC-OFL.txt` | 同上 |

---

### 内置图标（ISC License）

按钮上的线条图标来自 **Lucide**（<https://lucide.dev>），版本 1.76.0，许可证 ISC，
版权 Copyright (c) 2026 Lucide Icons and Contributors。所用 83 个图标中，`arrow-down`、`arrow-right`、
`arrow-up`、`calendar`、`check`、`chevron-down`、`chevron-left`、`chevron-right`、`chevrons-down`、
`circle-alert`、`circle-help`、`clock`、`external-link`、`frown`、`info`、`lock`、`log-out`、`meh`、`minimize-2`、
`minus`、`moon`、`plus`、`radio`、`search`、`server`、`smile`、`square`、`target`、`x` 二十九个由 Lucide 从 **Feather** 项目派生，同时受
**The MIT License (MIT)**，Copyright (c) 2013-present Cole Bemis 约束；该名单列于 Lucide 的
许可证文件中（`circle-alert`、`circle-help` 在名单上写作旧名 `alert-circle`、`help-circle`）。SVG 原件与许可证全文（ISC 与 MIT 两段）位于
`src/Desktop/resources/icons/lucide/`。进入构建产物的是由其生成的
`src/Desktop/qml/components/Lucide.js`，该文件头部载有 ISC 与 MIT 两份版权与许可声明，随
`MentorRecorder.Desktop.exe` 的 QML 模块一并编入。逐项说明见
[`docs/third-party-licenses.md`](docs/third-party-licenses.md) §3.4。

### 动效组件 MotionKit

界面动效使用 **MotionKit**，即本项目维护者自行编写的 QML 动效组件库（独立仓库，版本 0.7.4，提交 `ab754f4`）。
其组件以副本形式放在 `src/Desktop/qml/motion/`（版本、同步参数与文件清单记录在同目录 `MOTIONKIT_VERSION`），随 QML 模块编入
`MentorRecorder.Desktop.exe`，与本项目其余代码一样以 GPL-3.0-or-later 分发。MotionKit 仓库本身没有许可证文件。
部分组件的设计参考了以下公开来源，均以 QML 或着色器重新实现，没有复制其代码：

- **guanmo-ai/ui-moments**（<https://github.com/guanmo-ai/ui-moments>，MIT）：动效的时长、过冲量、先后次序与形态。
- **Vibe Design Tips**（<https://vibedesign.tips/>）第 005 期与第 013 期：`MotionDragRipple`、`MotionRippleLean`、
  `MotionDropLine` 的让位公式与数值，`MotionShockwave` 的色环、透镜弯曲、色散与边缘衰减的做法与数值。
  该网站的使用条款尚未记录。
- **Paidax01/math-curve-loaders**（<https://github.com/Paidax01/math-curve-loaders>）：MotionKit 的 `MotionCurveLoader` 的曲线种类、
  公式、参数取值与呈现方式直接取自该仓库，按其公式写成 QML Canvas 版本。**该仓库没有许可证文件，授权条件不明。**
  因此 **`MotionCurveLoader` 不随本软件分发**：同步副本时排除该组件（`--exclude MotionCurveLoader`），它不编入
  `MentorRecorder.Desktop.exe`，只保留在 MotionKit 仓库中（维护者决定，2026-12-07）。

## 游戏美术素材与游戏文本：随发行版分发，附来源与版权声明

职业、职能、副本类型与状态效果的 PNG 图标（`src/Desktop/resources/icons/`）为**从 FINAL FANTASY XIV
客户端提取的美术素材**；`data/duties/*.json` 与 `data/jobs/jobs.json` 中的副本、职业名称，
以及 `src/Desktop/resources/icons/statuses.json` 中的状态名称为游戏文本。
两者版权均归 SQUARE ENIX CO., LTD.，**不适用**本项目的 GPL 许可证，而是依据
**FINAL FANTASY XIV Materials Usage License** 作**非商业**用途使用，并按其要求保留版权声明。
版权声明显示在软件的“设置 → 版权与来源”，同时写入本文件与 `src/Desktop/resources/icons/LICENSE-NOTE.md`；
副本、职业与界面名称的数据文件在 `source` 字段注明来源，`statuses.json` 在 `note` 字段注明版权、在 `provenance` 中记录来源。
本项目不得用于任何销售或商业用途。
使用 `-DMR_BUNDLE_GAME_ICONS=OFF` 可构建不含图标的版本：界面改用文字徽章；状态名称表 `statuses.json` 只含游戏文本，
仍然编入，玩家未自备状态效果图标时提醒正文中不显示这些图标（见 `LICENSE-NOTE.md`）。

- 适用条款：**FINAL FANTASY XIV Materials Usage License**
  （<https://support.na.square-enix.com/rule.php?id=5382&tag=authc>，2026-05-07 生效版本），
  **禁止任何销售或商业用途**。该条款面向截图、影片与直播制定，
  **未**专门覆盖将图标打包进可分发软件的情形，属于灰色地带。
- 获取途径 XIVAPI v2 与 Gamer Escape 均为社区服务或维基，
  **不拥有亦无法转授**这些素材的版权。
- 结论：随本项目分发，附来源与版权声明，仅限非商业用途。该决定由维护者于 2026-09-07 做出，
  相应风险由维护者承担。

逐目录说明见
[`src/Desktop/resources/icons/LICENSE-NOTE.md`](src/Desktop/resources/icons/LICENSE-NOTE.md)。

---

## 未分发但为运行所必需的组件

### Npcap

- 许可证：**Npcap 专有许可**（不是 BSD）
- 来源：https://npcap.com/

免费版允许个人或内部使用，**最多 5 台机器，且不得对外再分发**。
商业再分发须向 Nmap Software LLC 购买 OEM 许可。

**因此本软件不内置、不分发 Npcap。**
本软件仅**检测** Npcap 是否已安装，未安装时显示官方站点的安装指引。
安装器（`installer/MentorRecorder.iss`）在检测不到 Npcap 时，从官方站点
`https://npcap.com/dist/` 下载**未经修改的官方安装程序**（固定版本，校验 SHA-256）并启动。
用户在 Npcap 自身的向导中完成安装并接受其许可条款。安装器不包含、不缓存、不改写 Npcap。

### Oodle / 游戏文件

- 本软件**不分发** `oo2net_9_win64.dll`（RAD Game Tools 专有组件）。
- 本软件**不分发**任何 FINAL FANTASY XIV 的文件、资源或数据表。
- 关于运行时是否会读取/加载游戏可执行文件（Oodle 解压所需），
  见 [`docs/privacy-boundary.md`](docs/privacy-boundary.md) §4，
  决策项 `DEC-OODLE-01`（已定稿）。

FINAL FANTASY XIV 是 SQUARE ENIX CO., LTD. 的商标。
本项目与 SQUARE ENIX 无任何关联，未获其授权、认可或赞助。

---

## 代码来源声明

- 本项目**未从任何 AGPL-3.0 项目复制代码或资源**。
- 界面动效组件 MotionKit 参考的设计与公式来源见上文「动效组件 MotionKit」。
- 本项目未逐行复制任何第三方实现。对上游行为的了解来自其公开源码与文档，
  引用地址已记录在 [`docs/third-party-licenses.md`](docs/third-party-licenses.md) §8。
- `data/duties/`、`data/jobs/` 中的 id ↔ 名称映射为本项目自行整理的公开信息，
  每个文件需注明来源；**不复制游戏数据文件**。
- 随包的国服协议档案 `protocol-profiles/cn/cn.2026.08.05.json` 在证据记录中引用了两个公开项目，均只作参考、
  未复制代码：**karashiiro/FFXIVOpcodes**（<https://github.com/karashiiro/FFXIVOpcodes>，`opcodes.json` 中国服 7.55a 的
  opcode 与长度，`ZONE_TERRITORY` 与 `PLAYER_JOB` 两条消息的 opcode 另经本机抓包核对），以及
  **SapphireServer/Sapphire**（<https://github.com/SapphireServer/Sapphire>，`ServerZoneDef.h` 中的公开结构体定义，
  是 `ZONE_TERRITORY.territory_id` 与 `PLAYER_JOB.job_id` 两个字段偏移的唯一出处）。这两个偏移尚未用本机报文样本核对，
  只影响区域与职业的显示；Sapphire 的许可证本项目尚未核对，是否改以本机样本作为依据由维护者决定
  （见 [`docs/protocol-profile-format.md`](docs/protocol-profile-format.md) §5）。

### `data/duties/*.json` 的上游

由 `tools/duty-data-generator/generate.py` 生成。逐页 URL、抓取时间、行数与原始下载的
SHA-256 均记录在每个文件的 `provenance` 中。**原始下载不纳入仓库。**

| 上游 | 用途 | 许可证状况 |
|---|---|---|
| **XIVAPI v2**（<https://v2.xivapi.com>） | 英文名、`TerritoryType`、`ContentType`、等级需求 | 公开的只读 API；社区服务，本身不拥有游戏数据的版权 |
| **thewakingsands/ffxiv-datamining-cn**（<https://github.com/thewakingsands/ffxiv-datamining-cn>） | 简体中文名（`ContentFinderCondition.csv`） | ⚠️ **没有 LICENSE 文件** |
| **thewakingsands/ffxiv-datamining-tc**（<https://github.com/thewakingsands/ffxiv-datamining-tc>） | 繁中服副本表 `data/duties/tc.<version>.json` 与随机任务表 `data/roulettes/tc.json`（固定提交的台湾繁体中文版客户端社区导出）；`data/jobs/jobs.json` 的 `aliases_zh_tw`（繁中服客户端的职业名，只用于导入识别） | ⚠️ **没有 LICENSE 文件**，按与 `ffxiv-datamining-cn` 相同的方式处理 |

> **未决的许可问题**：2026-09-04 核对，
> `GET /repos/thewakingsands/ffxiv-datamining-cn` 返回 `license: null`，
> `raw.../master/LICENSE` 返回 404，即**没有任何明示的再分发许可**。
> 本项目仅保存由其派生的 `content_id → 中文名` 映射，
> 且映射的原始内容为 © SQUARE ENIX 的游戏文本。
>
> `ffxiv-datamining-tc` 的情况相同。在该问题解决之前，`data/duties/cn.<version>.json` 与 `tc.<version>.json` 应视为可随时移出仓库、
> 改为安装时在本地生成的数据。详见
> [`data/duties/README.md`](data/duties/README.md) 与
> [`docs/third-party-licenses.md`](docs/third-party-licenses.md)。

### `data/i18n/game-names.*.json`：界面语言的显示名称

由 `tools/duty-data-generator/generate.py --game-names` 生成，只保存 id → 繁體中文 / English / 日本語
名称的**显示映射**，记录与统计仍使用简体中文名称。名称均为 FINAL FANTASY XIV 游戏文本，
© SQUARE ENIX CO., LTD.，依 FINAL FANTASY XIV Materials Usage License 作非商业展示。

| 上游 | 用途 | 许可证状况 |
|---|---|---|
| **XIVAPI v2**（<https://v2.xivapi.com>） | English 与日本語名称 | 公开的只读 API；社区服务，本身不拥有游戏数据的版权 |
| **thewakingsands/ffxiv-datamining-tc**（<https://github.com/thewakingsands/ffxiv-datamining-tc>） | 繁體中文名称（台湾繁体中文版客户端的社区导出） | ⚠️ **没有 LICENSE 文件**，按与 `ffxiv-datamining-cn` 相同的方式处理 |

繁体中文版尚未收录的名称由简体中文机械转换（OpenCC `s2twp`），列于文件的 `zh-TW_converted`。
详见 [`data/i18n/README.md`](data/i18n/README.md)。

### `src/Desktop/resources/icons/statuses.json`：状态效果名称与图标

由 `tools/duty-data-generator/generate.py --status-icons` 生成，只保存 53 种状态效果的图标（`statuses/` 下的 PNG）与
四种客户端语言的名称，供桌面端在提醒正文中显示状态图标，不写入提醒正文。名称与图标均为 FINAL FANTASY XIV 的游戏素材，
© SQUARE ENIX CO., LTD.，依 FINAL FANTASY XIV Materials Usage License 作非商业展示。XIVAPI 的请求地址与游戏版本、两份 `Status.csv`
的仓库、固定提交与客户端版本，以及原始下载的 SHA-256 记录在文件的 `provenance` 中，每个图标的游戏内路径、字节数与 SHA-256 记录在对应行中。**原始下载不纳入仓库。**

| 上游 | 用途 | 许可证状况 |
|---|---|---|
| **XIVAPI v2**（<https://v2.xivapi.com>） | English 与日本語状态名（`Status` 表）；状态效果图标（`api/asset`） | 公开的只读 API；社区服务，本身不拥有游戏数据的版权 |
| **thewakingsands/ffxiv-datamining-cn**（<https://github.com/thewakingsands/ffxiv-datamining-cn>） | 简体中文状态名（固定提交的 `Status.csv`） | ⚠️ **没有 LICENSE 文件** |
| **thewakingsands/ffxiv-datamining-tc**（<https://github.com/thewakingsands/ffxiv-datamining-tc>） | 繁體中文状态名（固定提交的 `Status.csv`） | ⚠️ **没有 LICENSE 文件**，按与 `ffxiv-datamining-cn` 相同的方式处理 |

---

## 分发状态

> 本文件不记录 `PUBLIC_DISTRIBUTION_READY` 的取值。每个发行包的取值写在其自身 `BUILD-METADATA.json` 的
> `public_distribution_ready` 中，由 `scripts/package.ps1` 在打包时按 [`docs/release-checklist.md`](docs/release-checklist.md) §7
> 的前提计算，未满足的前提逐条列在 `public_distribution_blockers` 中；测试版（`X.Y.Z-beta.N`）按定义为 `false`。
>
> 这一计算只包含构建与验证方面的前提，不包含许可证条件。许可证一侧的前置条件见
> [`docs/third-party-licenses.md`](docs/third-party-licenses.md) §7，由维护者在发布正式版之前核对。其中第 10 项（游戏图标）与
> 第 11 项（没有许可证文件的社区导出名称数据）由维护者决定以“随包分发 + 来源与版权声明 + 仅限非商业用途”的方式落实；
> `D3Dcompiler_47.dll` 的再分发条款（第 3 项）与 Vibe Design Tips 的使用条款（第 12 项）尚未核对。
>
> **`LIVE_CAPTURE_STATUS = VERIFIED_POP_TO_EXIT`**：国服 `2026.08.05` 的弹窗与换区已在真实流量上验证；
> 通关结算按内容识别，仅在国服 `2026.09.15` 的一种副本上实测（[`docs/live-validation-guide.md`](docs/live-validation-guide.md) §0）。
