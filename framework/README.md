# FightLab 公共框架

这里是游戏无关的 C++17 感知与决策部分。训练器及旧 Python 学习后端不在公开范围内。

- `perception/`：可见状态、动作阶段、对象和资源等感知接口。
- `strategy/`：对手模型、经验前向模型、推演、后台搜索与决策日志。
- `native/`：跨进程协议、校验及原生辅助接口。
- `contracts/`：公共交换格式的 schema；不包含实际训练数据。
- `tests/`：源码契约测试。

CMake 入口为 `FightLab::Perception` 与 `FightLab::Strategy`。可独立配置 `cmake -S framework -B build/framework-only`，或使用[根项目构建](../README.md)。

接入方提供动作词表、当前可见局面、候选指令及可分支的推进规则。对手统计按完整对局提交，并在局间生成只读快照；搜索输出的价值与覆盖不能替代原版对战验证。
