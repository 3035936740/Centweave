# Centweave · 音织

**Beyond the Twelve Notes.**

Centweave 是面向微分音与自由频率作曲的独立桌面 DAW，由 BingAlpha 开发。当前首发目标为 Windows x64，采用 C++20、SDL3 和 Dear ImGui，不使用 Qt。

项目仍在功能完善与稳定性验证阶段，最新进度与未完成项见 [schedule.md](schedule.md)。

## 主要功能

- **音符编辑**：Piano Roll / Frequency Roll 共用连续音高数据，条内显示音名、cents 或 Hz；支持滑音、音高与表达曲线、Ghost Notes、撤销和重做。
- **调律与音阶**：EDO、纯律、历史律制、世界调式预设、Scala `.scl` / `.kbm` 导入；切换网格不自动修改已有音符，部分世界调式预设属于明确标注的近似模型。
- **编曲**：乐器轨道、Pattern / Clip、拍号与调式标记、速度变化、循环、播放定位和工程保存。
- **音源**：默认 CC0 钢琴、SF2、WAV 采样器，以及从用户自有插件迁移的部分 RasterTone DSP；每轨可独立选择音源。
- **混音**：Mixer 路由、dB 输入、声像、静音/独奏、EQ、压缩/侧链、延迟、混响、看前限制器及插件效果链。
- **插件**：VST3 / CLAP 宿主、参数自动化和实验性运行隔离；实际微分音能力取决于插件。
- **录制与分析**：音频输入监听、单次打点录音、MIDI 循环叠录、恢复检查点，以及后台 FFT / STFT 和部分频谱编辑。
- **导出**：WAV、微分音 MIDI，以及经用户安装的 FFmpeg 编码的 OGG / MP3；音频导出可选 LUFS / 真峰值归一化和 PCM 抖动。
- **界面**：中文 / English、深浅主题、采样浏览与拖拽。

## 一键构建

需要 Windows x64、Visual Studio 2022 或更新版本的 **C++ 桌面开发工具及 Windows SDK**、CMake 3.26+、Ninja 和 Python 3.10+。脚本自动查找 Visual Studio，不要求固定安装在 Enterprise 路径；不会替你安装全局开发工具。

在资源管理器双击根目录 **`build.bat`**，或在 PowerShell 执行：

```powershell
.\build.ps1
```

默认构建 Release，完成后运行 **`bin\Centweave.exe`**。`bin` 同时包含必需 DLL、音源、字体、MIT 许可证及第三方许可，编译缓存和日志留在 `build`。

Release 明确使用 MSVC `/O2`，合并重复字符串并移除未使用的代码/数据与重复段，关闭增量链接和 PDB 调试符号。`bin` 不包含 `.pdb`、`.ilk`、测试插件或测试输出；Debug 仍保留调试能力。

```powershell
.\build.ps1 -Configuration Debug   # 调试版本，同样输出到 bin
.\build.ps1 -Test                  # 构建并运行完整 CTest 回归后输出
```

依赖源码缺失时，脚本使用 [dependencies.lock.json](dependencies.lock.json) 下载固定版本并验证 SHA-256；资源缺失时使用现有资源获取工具。首次准备可能需要网络，资源解包和字体生成依赖安装在项目内。已具备完整源码和资源时正常构建无需下载。

## 常用操作

| 操作 | 入口 |
| --- | --- |
| 播放 / 暂停 | Space |
| 设置播放位置 | 点击时间标尺 |
| 垂直缩放 | Alt + 鼠标滚轮 |
| 水平缩放 | Ctrl + 鼠标滚轮 |
| 临时取消吸附 | Alt |
| 选择当前乐器轨全部音符 | Ctrl + A |
| 复制 / 粘贴 / 删除音符 | Ctrl + C / V、Delete |
| 保存工程 | 顶栏保存按钮或 Ctrl + S，选择 `.cwv` 文件位置 |
| 切换语言 | 顶栏语言选择 |

音频设备、缓冲和采样率在顶栏音频设置中选择。OGG / MP3 导出需要自行安装 FFmpeg 并使其可被找到，FFmpeg 不随本项目分发。

## 当前限制

动态插件延迟/总线和完整音频图变更、更多原生插件窗口兼容、真实硬件录音校准、完整 MPE / CC、时间拉伸、完整音符/DSP 历史恢复、高 DPI 与发布验收仍在推进。运行隔离默认关闭，属于实验功能。已通过的测试不代表全部插件、设备和平台均已验证。

内置采样器持续音的历史恢复范围见 [音符播放历史](docs/NOTE_PLAYBACK_HISTORY.md)，测试证据见 [测试记录](docs/TEST_RESULTS.md)。

## 目录

```text
src/          应用、编辑器、音频引擎和插件适配
tests/        核心、音频、插件和界面回归
resources/    默认钢琴、字体及资源来源清单
reuse/        已审计的用户自有 DSP 迁移
LICENSES/     第三方许可证原文、声明和索引
docs/         架构、审计、功能说明和验证记录
tools/        开发工具与资源/许可校验
bin/          一键构建生成的可运行程序
build/        编译缓存、日志和可再生成产物
```

## 许可证与致谢

**Copyright (c) 2026 BingAlpha**。Centweave 自有应用代码使用 [MIT License](LICENSE)。第三方库、字体、音源和对第三方库的修改分别遵循原许可；例如 FluidSynth / libsndfile 保留 LGPL，FluidSynth 局部修改也保留 LGPL，不因应用采用 MIT 而改变。

实际依赖和许可证全文见 [LICENSES 索引](LICENSES/README.md) 与 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。运行包保留这些文件；开发目录中的 `bin` 不等于已完成所有源代码提供义务的正式发行包。

感谢 BioHazard 开源 MusicBoxDesigner 项目，为本项目提供参考和可复用的技术资源。

保留其原始 **Copyright (c) 2023 BioHazard** 与 [MIT 许可](LICENSES/MusicBoxDesigner-MIT.txt)。默认钢琴采用 FreePats Upright Piano KW，来源和 CC0 文件记录在资源清单中。
