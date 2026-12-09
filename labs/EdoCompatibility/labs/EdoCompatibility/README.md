# 可用平均律

独立的 Windows C++ 工具。输入每八度等分数，或从列表选择 118 以内通过判定的等分数，即可查看五限的 11 个音程和涉及质数 7 的 6 个音程的战术映射、战略映射。两组通过时显示 `5/7`。

安装 CMake、Visual Studio 2022 的 C++ 桌面开发组件和 Windows SDK 后，从 EdoCompatibility 根目录构建。

```powershell
cmake -S labs/EdoCompatibility -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
```

如果 Visual Studio 自动选中了不完整的 SDK，可在 CMake 3.27 或以上用 `--fresh` 重新配置，并把 `-A x64` 改成 `-A "x64,version=10.0.19041.0"`。版本号填本机已完整安装的 Windows SDK。

默认输出 `bin/EdoCompatibility.exe`。判定算法随项目保存在 `EdoCompatibility.h`，可独立构建和运行。
