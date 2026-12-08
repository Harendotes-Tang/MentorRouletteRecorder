# MentorRecorder.Desktop

C++20 / Qt 6 Quick / QML / Qt Quick Controls / Qt Graphs 桌面端。

> ## 当前状态
>
> 本目录包含可构建的 Qt 6 CMake 目标、Named Pipe 客户端边界、模拟后端与 QML 界面：侧栏有七个玩家页面
> （总览、历史记录、全部心得、副本统计、职业统计、捕获诊断、设置），另有只在维护者工具开启时显示的「对照核对」页。
> 交互运行默认连接真实 Collector，`--screenshot` 与单元测试仍默认使用模拟数据。
> 使用仓库的 `scripts/build.ps1` 构建时，Collector 运行文件部署至 Desktop 可执行文件的同级目录。
> C++ 单元测试与 QML 离屏加载测试位于 `tests/Desktop.Tests/`。

## 目录用途

| 目录 | 内容 |
|---|---|
| `cpp/` | 入口、界面门面、模型、格式化器与进程监督 |
| `cpp/transport/` | 后端接口、命名管道客户端、信封分帧和管道命名；分帧与命名以 Qt Core 独立 target 编译 |
| `cpp/workflows/` | 独立工作流协调器；通过窄回调协作，不依赖界面总控 |
| `qml/pages/` | 页面：总览、历史记录、全部心得、副本与职业统计、捕获诊断、设置、对照核对 |
| `qml/evidence/` | 「捕获诊断」下的「新区服采证」子页：步骤、轮次状态、计时与回传说明 |
| `qml/components/` | 可复用组件 |
| `qml/overlay/` | 统计浮窗、模块、数据投影与浮窗专用控件 |
| `qml/calibration/` | 本机/共享校准、候选验证与校准导入组件 |
| `qml/dialogs/` | 对话框：手工补录、更正、软删除/恢复、导出、备份 |
| `qml/charts/` | 基于 Qt Graphs 的图表封装 |
| `qml/motion/` | MotionKit 动效组件的副本（版本记录见 `MOTIONKIT_VERSION`）。**不得在本目录就地修改**：先在 MotionKit 仓库中修改，再运行 `python <MotionKit 仓库>/tools/sync.py src/Desktop/qml/motion` 同步（同步参数取自 `MOTIONKIT_VERSION` 中记录的那一行），加 `--check` 只核对、不写入；新增或删除组件时同步更新 `CMakeLists.txt`。副本不含 `MotionCurveLoader`（同步时排除）；本项目自己的组件放在其他目录，例如状态脉冲 `components/StatusPulse.qml` |
| `resources/` | 应用图标与版本资源、界面图标、字体、导入模板、本次更新的展示文件、职业图标分类模型、心得分享图模板与统计用数据 |
| `i18n/` | 界面翻译文件 `mentor_recorder_{zh_TW,en,ja}.ts`，构建时编译为 `.qm` 并嵌入可执行文件 |

## 硬约束

1. **桌面端从不直接访问 SQLite。** 所有数据都来自命名管道
   （契约见 [`../../contracts/ipc-v1.schema.json`](../../contracts/ipc-v1.schema.json)）。
2. **桌面端只作客户端，从不监听。** 不得使用 `QTcpServer` / `QLocalServer` /
   `QWebSocketServer` / `QHttpServer`；不得使用 `QNetworkAccessManager`。
   由 `tools/static-boundary-check` 强制检查（规则 `NET-005`、`NET-006`）。
3. 界面默认使用简体中文；所有面向用户的字符串均通过 `qsTr()` 处理并纳入翻译文件。
4. 未定义的统计值（`null`）显示为 `—`，**不得以 0 代替**。
5. `DISCONNECTED` / `INTERRUPTED` / `UNKNOWN` 在任何图表中都必须与
   `LEFT_OR_ABANDONED` 分开，**不得合并**
   （见 [`../../docs/statistics-definitions.md`](../../docs/statistics-definitions.md) §7）。
6. 诊断页的维护者区（以 `--maintainer-tools` 启动时显示）必须展示 `monitor_type` 与 `injected_hook_enabled`，供自行核对边界。
7. 绑定了非常量文字的 `Text` / `Label` 必须设置 `textFormat`（通常为 `Text.PlainText`），使角色名、导入文件中的文字等不被当作标记解释；
   以富文本格式（`RichText`、`StyledText`、`MarkdownText`，或可能得出它们的表达式）显示文字时，`TextEdit` / `TextArea` 也算在内，
   须在 `text:` 行加注释 `// markup: <原因>`，说明其中的外来文字如何转义。由 `tools/static-boundary-check` 强制检查（规则 `TXT-001`）。
8. 应用 QML/JS（不含 `qml/motion/` 下同步的 MotionKit）中，一个句子有多个占位符时用一次 `arg(a, b, …)` 替换，不得连续调用 `.arg()`：
   连续调用会把前一个参数（副本名、备注等）中的 `%1` 再次替换。由同一检查强制执行（规则 `TXT-002`）。转义 HTML 用 `Qt.escapeHtml()`。

## UI 原型

当前视觉依据是受控的 `qml/Theme.qml`、页面与组件，以及
[`docs/ui-design.md`](../../docs/ui-design.md) 中的实现说明；截图参考位于 `docs/screenshots/`。
原始视觉原型仅保留为本地历史设计材料，不随公开源码仓库分发，也不是构建或验收的必要输入。
