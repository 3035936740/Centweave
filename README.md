# Centweave · 音织

<img src="centweave-icon.svg" alt="Centweave 图标" width="96" height="96">

Centweave 是一款面向微分音作曲的独立桌面 DAW。你可以用音名与音分编辑钢琴卷帘，也可以直接以 Hz 作曲。两个视图共享同一套音符数据。

## 主要功能

- **作曲** · 钢琴卷帘、频率卷帘、连续音高与滑音、纯律、历史律制、世界调式、Scala `.scl` / `.kbm` 和每音型独立音高网格
- **编曲** · 乐器轨道、Pattern、Playlist、拍号和调式标记、速度变化、循环、录音与 Take 拼接
- **音源** · 默认 CC0 钢琴、SF2、WAV 采样器、RasterTone 和泛音合成器。每轨可选择独立音源，泛音音色可用 `.cwa` 文件交换
- **混音** · dB 推子、总线、EQ、侧链压缩、混响、延迟、限制器和效果链
- **插件** · VST3 / CLAP 乐器与效果，支持参数自动化。逐音调律取决于插件所提供的表达接口
- **分析与导出** · FFT / STFT、泛音分析、频谱遮罩、Tempo 同步拉伸、WAV 和微分音 MIDI。OGG / MP3 使用你安装的 FFmpeg
- **界面** · 中文 / English，支持深浅主题、采样拖放和可浮动窗口

## 构建与运行

Windows x64 需要 Visual Studio 的 C++ 桌面开发工具和 Windows SDK、CMake 3.26+、Ninja 与 Python 3.10+。

```powershell
.\build.bat
```

运行 `bin\Centweave.exe`。首次构建会按锁定清单获取缺少的依赖和资源。生成文件与日志在 `build`，可运行文件与资源在 `bin`。

`.\build.ps1 -Package Portable` 生成 Windows ZIP，`.\build.ps1 -Package Installer` 生成 Windows 安装程序（需要 NSIS 3.03+）。打包文件位于 `build/windows-ninja/packages`。Linux 可用 `./build.sh --package` 生成便携归档。

Linux 和 macOS 的源码构建入口为 `./build.sh`，需要 C++20 编译器、CMake 3.26+、Ninja 和 Python 3.10+。Linux 需要 X11 和 GLib 开发包；macOS 需要 Xcode Command Line Tools。

## 常用操作

| 操作 | 方法 |
| --- | --- |
| 播放 / 暂停 | Space |
| 设置播放起点 | 点击卷帘或编曲器的时间标尺 |
| 缩放卷帘 | Alt + 滚轮垂直缩放，Ctrl + 滚轮水平缩放 |
| 平移卷帘 | 按住鼠标中键拖动 |
| 保存工程 | 点击顶栏保存按钮或按 Ctrl + S，首次保存选择 `.cwv` 位置 |

另见 [世界律制与音型网格](docs/WORLD_TUNING.md) 和 [EMID / FMP 离线转换](docs/MUSICBOX_INTERCHANGE.md)。开发记录见 [schedule.md](schedule.md)，功能交付见 [开发清单](DEVELOPMENT_CHECKLIST.md)。

## 许可证与致谢

Copyright (c) 2026 BingAlpha。Centweave 自有代码采用 [MIT](LICENSE)。第三方代码与资源保留各自的许可证，见 [第三方声明](THIRD_PARTY_NOTICES.md) 和 [许可证目录](LICENSES/)。

感谢 BioHazard 开源 MusicBoxDesigner 项目，为本项目提供参考和可复用的技术资源。默认钢琴为 FreePats Upright Piano KW，采用 CC0 1.0。

## TODO: 未测试

- [ ] **PC-02** · 用实体 MPE 控制器和独占 `0x4` 输入、支持独立逐音表达的 CLAP 音源验收逐音表达
- [ ] **MI-02** · 用实体 MIDI OUT → IN 回环测量延迟并核对录制落点
- [ ] **AR-01** · 用音频输出 → Line In 实体回接测量延迟并验收录音补偿
