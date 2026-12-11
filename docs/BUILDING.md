# 构建与接入

## 标准公开构建

根 CMake 使用 C++17，框架不链接训练器、LibTorch 或 Arrow。只构建框架时设置 `FIGHTLAB_BUILD_HISOUTENSOKU=OFF`。非想天则契约测试要求 `JSON_ROOT` 指向 nlohmann/json 的 include 目录。

框架、适配器也可单独配置：

```powershell
cmake -S framework -B build/framework-only
cmake --build build/framework-only --config Release
ctest --test-dir build/framework-only -C Release --output-on-failure

cmake -S adapters/hisoutensoku -B build/soku-only -DJSON_ROOT="C:/deps/nlohmann-json/include"
cmake --build build/soku-only --config Release
ctest --test-dir build/soku-only -C Release --output-on-failure
```

Windows 推荐 Visual Studio 2022 + Windows SDK。x64 契约/宿主目标与注入原版 x86 游戏的模块是不同目标，不要混用库的位数。

## 原版桥接源码

`adapters/hisoutensoku/soku_live/build.ps1` 保留外部依赖入口 `-Dependencies` 和 `-ArenaSource`；也可通过环境变量 `CHATGPT_DEPENDENCE`、`FIGHTLAB_SOKU_ARENA_SOURCE` 指定。部分历史脚本带有开发机默认路径，外部使用者必须显式提供自己的路径。

构建原版模块需自行准备 SokuLib、MinHook 和脚本所用 SDK。SokuLib 的头文件和静态库必须来自匹配的版本与位数。`runtime/game/CMakeLists.txt` 还要求 `STOCK_BOOTSTRAP`、`STOCK_BRIDGE` 及许可证文件；打包模式可能要求 `STOCK_PACKED_IMAGE`。这些是使用者本地准备的外部输入，不是从本仓库自动下载的游戏文件。

随附的 Soku Sure 观测头文件来源与逐文件摘要保存在 `soku_live/sure_v4/UPSTREAM.md`。默认契约构建不需要这些原版运行时依赖，也不会自动构建或分发游戏。

## 接入自己的运行环境

先以公共框架定义自己的动作与观测，再将实时状态映射到适配器接口。场间学习或状态更新通过已有接口提交；模型文件只由使用者在本地提供。此公开版本不包含用于产生权重的训练实现，也不提供训练器命令行入口。
