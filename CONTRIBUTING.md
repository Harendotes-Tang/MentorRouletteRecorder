# 贡献指南 / Contributing

感谢您对导随记录器的关注。本文说明报告问题、提出建议和提交代码的流程与要求。

本项目对隐私与网络行为有严格限制。提交任何改动前，请先阅读[项目边界](#项目边界)一节。

## 目录

- [项目边界](#项目边界)
- [贡献方式](#贡献方式)
  - [报告缺陷](#报告缺陷)
  - [提出功能建议](#提出功能建议)
  - [报告安全漏洞](#报告安全漏洞)
  - [提供真机证据](#提供真机证据)
  - [分享协议校准](#分享协议校准)
- [开发环境](#开发环境)
- [开发规范](#开发规范)
  - [代码风格](#代码风格)
  - [界面文案](#界面文案)
  - [协议档案](#协议档案)
  - [测试](#测试)
  - [变更记录](#变更记录)
  - [提交信息](#提交信息)
- [提交 Pull Request](#提交-pull-request)
- [许可](#许可)

## 项目边界

以下限制是本项目的基本前提，违反其中任何一项的 Pull Request 不予合并。

- 不注入进程，不读取游戏进程内存，不安装钩子，不发送数据包，不提供自动化或反检测功能。
- 不监听网络端口，不包含遥测或云端服务。更新只在用户点击「下载安装包」后下载、再点击「立即安装」后安装，
  不接受改为自动下载或自动安装的改动。
- 出站请求仅限以下四类，均由采集服务发出。桌面端不发起任何网络请求。不接受新增其他网络访问。
  - 共享校准的只读下载（[docs/privacy-boundary.md](docs/privacy-boundary.md) §8.2，默认开启，可关闭）；
  - 用户自行启用并填写密钥后的在线语音合成（同文档 §8.3，默认关闭）；
  - 更新：检查时只读取发布页上的版本号并提示用户（同文档 §8.4，默认开启，可关闭）；只有用户点击后，才只读下载该版本的安装程序
    及其校验值（同文档 §8.6）；
  - 「提醒与宏」的副本社区（同文档 §8.7）：用户打开「允许共享库联网」（默认关闭）后只读下载共享库，同一次刷新另读取
    点赞数文件 `likes.json`；用户点击查询投稿进度时只发送 Issue 编号。投稿在用户自己的浏览器中进行；以用户 GitHub 账号
    直接投稿，以及在软件内读取、添加或取消点赞，只存在于配置了 GitHub 应用的构建中，目前发布的版本均未配置。
    以 `--maintainer-tools` 启动并提供核验凭据的维护者点击核验更新时，另请求公开仓库的 GitHub Actions API
    （同文档 §8.7「维护者核验」）。
- 不长期保存原始报文。日志与诊断报告不得包含负载、IP 地址、文件路径或账号信息。
- 不内置或分发 Npcap、`oo2net_9_win64.dll`、`deucalion-*.dll` 或任何游戏客户端文件。
  随包分发的游戏图标依据 FINAL FANTASY XIV Materials Usage License 使用，范围与条件见
  [docs/third-party-licenses.md](docs/third-party-licenses.md)。
- 不从 AGPL 许可的项目复制代码或常量表，不通过逆向游戏客户端获取内部结构。允许在本机读取磁盘上的游戏文件
  （例如为解压流量查找 Oodle 调用位置），范围与限制见 [docs/privacy-boundary.md](docs/privacy-boundary.md) §4。

上述规则由 `tools/static-boundary-check` 静态检查强制执行，`scripts/verify.ps1` 会运行该检查。
完整定义见 [docs/privacy-boundary.md](docs/privacy-boundary.md)。

## 贡献方式

### 报告缺陷

提交前，请先在 [Issues](https://github.com/Harendotes-Tang/MentorRouletteRecorder/issues) 中搜索，确认问题未被报告过。

新建 issue 时请使用「问题反馈 / Bug report」模板，并提供：

- 软件版本（"设置 → 关于"，或 `MentorRecorder.Collector.exe --version` 的输出）；
- 区服与客户端版本；
- 实际行为、期望行为与复现步骤；
- 如有必要，附上"捕获诊断 → 导出诊断报告"生成的 JSON。

**请勿**在公开 issue 中粘贴原始报文、角色名或其他玩家的信息。

### 提出功能建议

请使用「功能建议 / Feature request」模板，说明要解决的问题和建议的方案，
并确认该建议不需要突破[项目边界](#项目边界)。

### 报告安全漏洞

**请勿**通过公开 issue 报告安全问题。请按 [SECURITY.md](SECURITY.md) 的说明，
通过 GitHub Security Advisories 私下报告。

### 提供真机证据

协议相关的问题通常需要真机流量作为证据。请使用候选验证页面的「导出证据」功能生成 JSON
（同目录附有 SHA-256 校验文件），并通过私密渠道提交给维护者，**不要**附在公开 issue 或 PR 中。
操作步骤见 [docs/live-validation-guide.md](docs/live-validation-guide.md) §7.1。

### 分享协议校准

游戏版本更新后，可在软件内使用分享入口，将校准结果发布到公开数据仓库
[MentorRecorder-Calibrations](https://github.com/Harendotes-Tang/MentorRecorder-Calibrations)，
不经过本仓库的 Pull Request。

## 开发环境

所需工具：

| 工具 | 版本 |
|---|---|
| .NET SDK | 能构建 `net8.0` 的版本（8.0 或更新），并装有 .NET 8 运行时；见表下说明 |
| Qt | 6.12.1（MinGW 15.1） |
| CMake | ≥ 3.24 |
| Ninja | — |
| PowerShell | 7 |
| Python | 3.x（运行 `tools/` 下的自测；所需的包列在 `tools/requirements-ci.txt`，以 `python -m pip install -r tools/requirements-ci.txt` 安装，或以 `MR_PYTHON_EXE` 指定已安装这些包的解释器，缺少任何一个时自测在运行前即失败） |

.NET SDK 的版本没有固定：项目目标框架为 `net8.0`（`scripts/bootstrap.ps1` 检查 .NET 8 运行时），仓库没有
`global.json`，`dotnet` 选用本机已安装的最新 SDK，`LangVersion` 为 `latest`，可用的 C# 语法随所选 SDK 而定。
CI 以 `setup-dotnet` 安装 8.0.x，但运行器上预装了更新的 SDK 时，实际构建使用的是后者，因此 CI 通过并不说明
8.0 SDK 能编译全部代码。开发机上验证过的版本见 [docs/build-and-package.md](docs/build-and-package.md)。

工具链路径通过环境变量 `MR_QT_PREFIX`、`MR_MINGW_BIN`、`MR_NINJA_EXE`、`MR_CMAKE_EXE` 指定，
详见 [docs/build-and-package.md](docs/build-and-package.md)。

```powershell
pwsh -File scripts/bootstrap.ps1   # 检查工具链
pwsh -File scripts/build.ps1       # 构建
pwsh -File scripts/test.ps1        # 运行 .NET 与 Qt 测试
pwsh -File scripts/verify.ps1      # 边界检查与全部测试（提交前必须通过）
pwsh -File scripts/static-analysis.ps1   # 桌面端 C++ 的 clang-tidy 与 cppcheck
pwsh -File scripts/security-quality.ps1 -Phase PrePush # 推送前只读核对远端现状及本地依赖
```

`verify.ps1` 已包含本地完整 NuGet 依赖审计和 cppcheck。合入、发布还需绑定准确提交的远端检查，
规则与权限不足时的处理见 [安全与质量门禁](docs/security-quality-gates.md)。

## 开发规范

### 代码风格

- 遵循仓库根目录的 [.editorconfig](.editorconfig)（UTF-8、CRLF、4 空格缩进；JSON / YAML / Markdown 为 2 空格）。
- C#：已启用 `Nullable` 与 `TreatWarningsAsErrors`，构建必须零警告；引入新依赖前请确认不产生警告。
- C++：C++20；QML 使用 Qt 6 Quick。
- Markdown：须通过 markdownlint 检查，规则见 [.markdownlint.json](.markdownlint.json)。

### 界面文案

- 面向玩家的文案使用中文。
- 不向玩家显示十六进制数值或内部术语。
- QML 冒烟测试（`ctest`）以离屏方式加载界面并截图，部分用例通过 `--verify-text` 核对关键文案。修改相关文案时请同步更新测试。

### 协议档案

`protocol-profiles/` 中的每个 opcode、偏移与编号，都必须在 `provenance.evidence` 中注明来源，来源限于以下三类：

- 本机流量观察（注明样本数）；
- 公开且许可证兼容的文档（注明 URL 与访问日期）；
- 用户按[真机验证流程](docs/live-validation-guide.md)完成的核对。

通过试错或推测得到的常量不予接受。修改档案后，请运行以下命令重新签章：

```powershell
python tools/protocol-profile-validator/validate.py --stamp <file>
```

### 测试

- 修改行为时须补充或更新测试。
- 修改 IPC 契约时须同步更新 `contracts/` 及 [contracts/CHANGELOG.md](contracts/CHANGELOG.md)。
- `tools/` 下的 Python 工具由 `scripts/run-python-tool-tests.ps1` 运行自测（`selftest.py` 与 `test_*.py`），`verify.ps1` 会调用该脚本。

### 变更记录

用户可见的改动请记入 [CHANGELOG.md](CHANGELOG.md) 的 `[Unreleased]` 段落，格式遵循
[Keep a Changelog](https://keepachangelog.com/zh-CN/1.1.0/)。已发布版本的段落不得修改，打包脚本会校验这一点。

### 提交信息

遵循 [Conventional Commits](https://www.conventionalcommits.org/zh-hans/v1.0.0/) 规范：

```
<type>(<scope>): <subject>
```

常用类型：`feat`、`fix`、`docs`、`test`、`refactor`、`perf`、`ci`、`chore`。
常用范围：`collector`、`desktop`、`capture`、`calibration`、`diagnostics`、`ci`、`release`。

## 提交 Pull Request

本项目有两条长期分支：`main` 只包含已发布的提交（每个都带 `vX.Y.Z` tag），
`dev` 是集成分支，功能分支合入此处，测试包也从此处切出。
分支模型与发布流程见 [docs/release-checklist.md](docs/release-checklist.md) 第 9 节。

1. Fork 本仓库，并基于 `dev` 创建分支。
2. 完成修改，确保 `pwsh -File scripts/verify.ps1` 在本地通过。
3. 按上文规范更新测试、文档与变更记录。
4. 向 `dev` 发起 Pull Request，在描述中说明改动内容、原因及验证方式；如关联 issue，请注明编号。
5. CI 通过后等待维护者审查。

每个 Pull Request 应只做一件事，无关的改动请分别提交。

## 许可

本项目以 [GPL-3.0-or-later](LICENSE) 发布。提交贡献即表示您同意以相同许可授权您的贡献。
