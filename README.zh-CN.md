<p align="center">
  <img src="centweave-icon.svg" alt="Centweave 图标" width="112" height="112">
</p>

<h1 align="center">Centweave · 音织</h1>

<p align="center"><strong>面向微分音作曲的桌面数字音频工作站</strong></p>

<p align="center">
  <a href="README.md">English</a> · <a href="README.zh-CN.md">简体中文</a>
</p>

<p align="center">
  <a href="#开始使用">开始使用</a> ·
  <a href="#主要功能">主要功能</a> ·
  <a href="#构建与打包">构建与打包</a> ·
  <a href="#文档与许可证">文档与许可证</a>
</p>

在钢琴卷帘里写下 **C♯5 + 32 cents**，或在频率卷帘里直接输入 **431 Hz**。两个卷帘编辑的是同一组音符，切换视图时保留音高、时值和表达。你可以给不同音型使用不同律制，把 SF2、采样器或插件放在各自的轨道上，最终导出音频或微分音 MIDI。

## 开始使用

1. 打开 Centweave，新工程会加载 **Upright Piano KW** 钢琴。从通道机架选中乐器，打开钢琴卷帘。
2. 在**律制**面板选音高网格。可从 24 或 31 平均律开始，或导入 Scala 音阶。时间吸附和音高吸附可以分别开关。
3. 在卷帘里画音符，再切换到**频率卷帘**查看 Hz。试听前点击时间标尺设置播放起点，按 **Space** 播放。
4. 在编曲器安排音型与音频片段，从顶栏保存为 `.cwv`，或在**文件 → 导出**中选择输出格式。

| 操作 | 快捷键或入口 |
| --- | --- |
| 播放／暂停 | Space |
| 设置播放起点 | 点击卷帘或编曲器的时间标尺 |
| 垂直／水平缩放卷帘 | Alt + 滚轮／Ctrl + 滚轮 |
| 平移卷帘 | 按住鼠标中键拖动 |
| 保存／另存为 | Ctrl + S／Ctrl + Shift + S |
| 更换轨道音源 | 将样本或 SF2 拖到通道机架的目标乐器 |
| 音频设备与缓冲 | 顶栏的音频设置 |

## 主要功能

| 模块 | 可用功能 |
| --- | --- |
| **音符与律制** | 钢琴卷帘显示音名与音分，频率卷帘显示 Hz。支持逐音滑音与表达、幽灵音符、独立时间和音高吸附、纯律、历史律制、世界调式预设和 Scala `.scl`／`.kbm`。每个音型可有独立音高网格。 |
| **编曲与工程** | 在 Playlist 排列音型和音频片段，设置循环、拍号、调式标记和速度变化。支持撤销、自动恢复和收集工程资源。 |
| **乐器** | 每条乐器轨可使用默认 CC0 钢琴、其他 SF2、WAV 采样器、RasterTone、泛音合成器或第三方插件。泛音合成器可用 `.cwa` 交换音色。 |
| **混音与插件** | dB 推子、声像、总线、EQ、侧链压缩、延迟、混响、限制器和效果链。可加载 VST3／CLAP 乐器与效果，并录制和编辑参数自动化。逐音调律取决于插件支持的表达接口。 |
| **录音与分析** | 支持音频监听、循环录音、多段打点和 Take 拼接，以及 MIDI 录制、逐音表达和事件编辑。频谱工具包含 FFT／STFT、基频与泛音分析、时频遮罩和 WAV 重建。 |
| **时间拉伸与导出** | Tempo Sync 保持音高并随工程速度变化。导出支持 WAV、微分音 MIDI，以及通过 FFmpeg 编码的 OGG／MP3。 |
| **工作区** | 界面可切换中文和英文，支持深浅主题、采样拖放及可浮动窗口。 |

微分音 MIDI 用独立通道和弯音表达音高。外部宿主需要按端口路由，并正确响应弯音范围。导出 OGG 或 MP3 时，需让 Centweave 能找到本机的 FFmpeg。

## 构建与打包

### Windows x64

需要 Visual Studio 的 **C++ 桌面开发工具**和 Windows SDK、CMake 3.26+、Ninja、Python 3.10+。

```powershell
.\build.bat
```

默认构建 Release，完成后运行 `bin\Centweave.exe`。首次构建会按锁定清单获取缺失的依赖和资源。构建缓存与日志位于 `build`，可运行文件及许可证位于 `bin`。

```powershell
.\build.bat -Package Portable
.\build.bat -Package Installer
```

便携 ZIP 和安装程序生成到 `build/windows-ninja/packages`。生成安装程序需要 NSIS 3.03 或更新版本。Windows 音频后端使用 WASAPI。

### Linux 和 macOS

需要 C++20 编译器、CMake 3.26+、Ninja 和 Python 3.10+。Linux 需要 X11 与 GLib 开发包。macOS 需要 Xcode Command Line Tools 及 FluidSynth 所需的 GLib 开发环境。

```bash
./build.sh
./bin/Centweave
```

使用 `./build.sh --package` 生成便携归档。Linux x64 已在 Ubuntu WSL 编译和打包。macOS 提供源码构建入口，实际构建、设备与桌面运行仍待 Mac 验证。

## 文档与许可证

- [世界律制与音型网格](docs/WORLD_TUNING.md) · 历史律制、世界调式预设及其音高模型
- [MusicBoxDesigner 离线转换](docs/MUSICBOX_INTERCHANGE.md) · MIDI、EMID 和 FMP 之间的交换及格式限制
- [开发清单](DEVELOPMENT_CHECKLIST.md) · 交付与验收记录
- [开发日志](schedule.md) · 按日期记录的改动

Centweave 自有代码采用 [MIT](LICENSE)，版权为 **Copyright (c) 2026 BingAlpha**。第三方组件和资源保留各自的许可，详见 [第三方声明](THIRD_PARTY_NOTICES.md) 与 [许可证目录](LICENSES/)。

感谢 BioHazard 开源 MusicBoxDesigner 项目，为本项目提供参考和可复用的技术资源。默认钢琴为 FreePats 的 Upright Piano KW，采用 CC0 1.0。

## TODO: 未测试

- [ ] **PC-02** · 使用实体 MPE 控制器和独占 `0x4` 输入、支持独立逐音表达的 CLAP 音源完成端到端验收
- [ ] **MI-02** · 通过实体 MIDI OUT → IN 回环测量延迟并核对录制落点
- [ ] **AR-01** · 通过音频输出 → Line In 实体回接测量延迟并验收录音补偿
