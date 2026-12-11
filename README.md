# FightLab

用于格斗游戏的 C++17 感知、对手建模与决策框架，附 **《东方非想天则》（Touhou Hisoutensoku / 東方非想天則）1.10a 专用适配器**。

这是项目的公开源码部分。**训练器与已训练模型不开放，也不包含在本仓库、提交历史或附件中。** 此仓库提供框架、适配器源码和契约测试，不提供预训练 AI 或可直接游玩的完整游戏。

## 目录

| 目录 | 内容 |
| --- | --- |
| [`framework/`](framework/) | 游戏无关的感知、对手模型、经验前向模型、推演、后台时间片调度，以及公共协议 schema |
| [`adapters/hisoutensoku/`](adapters/hisoutensoku/) | **非想天则适配器**：原版观测编码、输入/逐帧通信、运行时桥接和推理读取端 |
| [`docs/`](docs/) | 构建、接入方式、公开范围和已知限制 |
| [`tools/`](tools/) | 公开文件检查工具 |

游戏专用实现放在 `adapters/<game>/`，不会混入通用框架。本次公开的游戏适配器是非想天则适配器。

## 能做什么

- 将可见的角色、动作、资源与场上对象编码为版本化观测。
- 按完整对局更新对手出招统计，以固定快照供前台和后台查询。
- 在调用方提供的联合动作推进规则上比较应对，返回覆盖范围与价值区间。
- 在已提交动作后的空余时间推进后台搜索，未命中或未就绪时回退到调用方原决定。
- 为非想天则提供原版状态采集、通信协议与策略文件读取实现；权重须由使用者自行提供。

## 快速构建

需要 CMake 3.23+、C++17 编译器。非想天则原版运行时及策略读取相关目标使用 Windows/MSVC；推荐 Visual Studio 2022 的“使用 C++ 的桌面开发”。

只构建公共框架及其测试，不需要游戏、模型、LibTorch 或训练器：

```powershell
cmake -S . -B build/framework -DFIGHTLAB_BUILD_HISOUTENSOKU=OFF
cmake --build build/framework --config Release
ctest --test-dir build/framework -C Release --output-on-failure
```

构建框架与非想天则适配器契约测试，额外准备 nlohmann/json 3.11.3+ 头文件，并将 `JSON_ROOT` 指向包含 `nlohmann/json.hpp` 的目录：

```powershell
cmake -S . -B build/public -DJSON_ROOT="C:/deps/nlohmann-json/include"
cmake --build build/public --config Release
ctest --test-dir build/public -C Release --output-on-failure
python tools/audit_public_tree.py
```

更详细的独立构建与原版桥接依赖见[构建说明](docs/BUILDING.md)。本地测试结果见[验证记录](docs/VALIDATION.md)。

## 公开边界

公开：公共框架、非想天则适配器源码、推理格式读取代码、必要协议和源码测试。

不公开：训练器源码与界面、优化与训练流水线、训练配方、训练数据、真人录像、模型权重、检查点、实验日志、玩家配置，以及任何游戏本体、素材、压缩引擎镜像或编译二进制。旧版 Python 训练实现也没有随框架目录导出。

模型加载/推理代码开源不代表模型权重开源。没有另附模型下载或二进制发布包。

## 状态与限制

契约测试证明接口在测试用例中的行为，不证明对战强度。运行时依赖合法取得的原版游戏及外部 SDK；仅克隆本仓库不能启动完整游戏。热重启存在前局相关状态影响开局的问题，固定种子不保证相同初态，详见[已知问题](docs/KNOWN_ISSUES.md)。

## 许可证与贡献

原创公开代码使用 [MIT](LICENSE)。随附第三方文件保留其原始声明，见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。本项目为非官方研究项目，与原游戏作者及发行方无隶属关系；仓库许可证不授予游戏本体、素材或未公开模型的使用权。

欢迎通过 Issue 提交可复现的接口、构建或适配器问题，贡献方式见 [CONTRIBUTING.md](CONTRIBUTING.md)。
