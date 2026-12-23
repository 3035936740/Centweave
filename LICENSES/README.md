# 第三方许可证索引

Centweave 自有应用代码：**Copyright (c) 2026 BingAlpha**，使用根目录 [MIT License](../LICENSE)。第三方代码与资源保持下列许可证和原作者版权，不统一改为 MIT。

## 实际依赖

| 库 | 用途 | 许可证原文 |
| --- | --- | --- |
| Lua 5.4.8 | 工作站扩展脚本 | [Lua MIT](Lua-MIT.txt) |
| libarchive 3.8.11 | 读取 ZIP、RAR、7z 扩展包 | [发行许可](libarchive-COPYING.txt)、[源文件声明](libarchive-source-notices.txt) |
| liblzma 5.8.5、zlib 1.3.2 | 扩展包解压 | [liblzma 0BSD](liblzma-0BSD.txt)、[zlib](zlib-LICENSE.txt) |
| SDL3 3.4.18 | 窗口、输入、DPI | [zlib](SDL-zlib.txt) |
| stb_vorbis 1.22（固定提交见锁文件） | 读取 SF3 内的 Vorbis 采样 | [MIT / Unlicense 全文](stb_vorbis-MIT-or-Unlicense.txt)，本项目选择 MIT |
| stb_truetype 1.26（固定提交见锁文件） | 自有界面的字体栅格化 | [MIT / Unlicense 全文](stb_truetype-MIT-or-Unlicense.txt)，本项目选择 MIT |
| miniaudio 0.11.25 | WASAPI 音频设备 | [MIT-0 / Public Domain 原文](miniaudio-MIT0-and-PublicDomain.txt)，本项目选择 MIT-0 |
| FluidSynth 2.6.1 | SF2 合成，共享库 | [LGPL-2.1-or-later](FluidSynth-LGPL.txt) |
| libsndfile 1.2.2 | 音频文件读写，共享库 | [LGPL-2.1-or-later](libsndfile-LGPL.txt) |
| GCEM 1.18.0 | FluidSynth 数学依赖 | [Apache-2.0](GCEM-Apache2.txt)、[NOTICE](GCEM-NOTICE.txt) |
| nlohmann/json 3.12.0 | 工程序列化 | [MIT](JSON-MIT.txt) |
| miniz 3.0.2 | 工程 ZIP 容器 | [MIT](miniz-MIT.txt) |
| CLAP SDK | 插件宿主接口 | [MIT](CLAP-MIT.txt) |
| VST3 pluginterfaces | 插件接口与基础实现 | [MIT](VST3-Pluginterfaces-MIT.txt) |
| KISS FFT 131.1.0 | 频谱分析 | [BSD-3-Clause](KISS-FFT-BSD3.txt) |
| libsamplerate 0.2.2 | 带限 sinc 重采样 | [BSD-2-Clause](libsamplerate-BSD2.txt) |
| Signalsmith Stretch 1.4.0（固定提交） | 离线保持音高的时间拉伸 | [MIT](signalsmith-stretch-MIT.txt) |
| Signalsmith Linear 0.6.6 | Stretch 所需 FFT / STFT 内核 | [MIT](signalsmith-linear-MIT.txt) |
| Signalsmith Basics | 混响与限制器 | [MIT](signalsmith-basics-MIT.txt) |
| Signalsmith DSP 1.7.1 | DSP 支持头文件 | [MIT](signalsmith-dsp-MIT.txt) |
| libebur128 1.2.6 | LUFS / 真峰值测量 | [MIT](libebur128-MIT.txt)、[内嵌 BSD 队列](libebur128-queue-BSD3.txt) |

固定提交、下载地址及归档 SHA-256 见 [dependencies.lock.json](../dependencies.lock.json)。

## 内嵌组件与附加声明

- libsndfile 内的 Apple ALAC：[Apache-2.0 全文](libsndfile-ALAC-Apache2.txt)、[Apple 原始版权声明](libsndfile-ALAC-copyright.txt)。
- libsndfile 内的 GSM：[原始版权和许可全文](libsndfile-GSM-COPYRIGHT.txt)；G72x：[Sun 原始许可声明](libsndfile-G72x-Sun-notice.txt)。
- SDL 内的 yuv2rgb：[BSD-3-Clause](SDL-yuv2rgb-BSD3.txt)；数学代码的 Sun/FreeBSD 等原始声明位于 [bundled/SDL-libm](bundled/SDL-libm)。
- SDL 的 [qsort 原始 zlib 声明](SDL-qsort-zlib.txt) 及内嵌 [stb_image 双许可原文](SDL-stb_image-MIT-or-PD.txt)。
- 旧版 ImGui 及其内嵌 stb 和 OpenGL loader 的许可文件继续保留供历史版本溯源；当前构建不再使用 ImGui。当前直接使用的 stb_truetype 另从锁定头文件提取完整许可，登记独立来源和哈希。
- Khronos 平台类型声明：[MIT 原文](Khronos-platform-MIT.txt)。
- libebur128 上游示例的 [R128Scan MIT 声明](libebur128-R128Scan-MIT.txt) 亦保留；该示例不编入程序。

## 字体、音源与设计参考

| 项目 | 许可与来源声明 |
| --- | --- |
| 默认 FreePats Upright Piano KW | [CC0 全文](FreePats-UprightPianoKW-CC0.txt)、[原包 README](FreePats-UprightPianoKW-readme.txt) |
| Centweave Sans SC，源自 Noto Sans SC | [OFL-1.1 及原字体版权](NotoSansSC-OFL.txt)；修改和来源见资源清单 |
| MusicBoxDesigner 设计参考 | [MIT，Copyright (c) 2023 BioHazard](MusicBoxDesigner-MIT.txt) |

感谢 BioHazard 开源 MusicBoxDesigner 项目，为本项目提供参考和可复用的技术资源。

## 开发工具与分发范围

Windows 安装程序使用 NSIS 的 zlib 压缩安装引导，原始声明见 [NSIS 3.13](development/NSIS-3.13-COPYING.txt)。NSIS 编译器作为独立的打包工具使用。

可选 MIDI 文件独立验证使用 mido 1.3.3（[MIT](development/mido-1.3.3-MIT.txt)）及 packaging 24.1（[许可入口](development/packaging-24.1-LICENSE)、[Apache-2.0](development/packaging-24.1-LICENSE.APACHE)、[BSD](development/packaging-24.1-LICENSE.BSD)）。这些 Python 模块不随 DAW 分发；缺失时相应解析专项明确跳过。

资源提取工具使用的项目内 py7zr 及其依赖声明另存于 [development](development)。这些 Python 工具不编入 DAW，也不需要安装在最终用户的机器上。Windows SDK、MSVC、CMake、Ninja 和 Python 是外部开发/系统组件；FFmpeg 由用户另外安装，不随 `bin` 分发。

FluidSynth 的 SF3 加载器修改（`cmake/FluidSynthSf3.cmake`）、局部连续音高修改和 MIDI 状态扩展仍使用 LGPL-2.1-or-later，参见 `cmake/FluidSynthContinuousPitch.cmake`、`cmake/FluidSynthMidiState.cmake` 与 `src/instruments/sf2/FluidMidiState.c`。正式分发共享库时仍须满足对应源码、修改记录及可替换共享库等原许可要求；应用的 MIT 许可不免除这些义务。

[manifest.json](manifest.json) 登记每份许可的原始来源、SHA-256 和依赖关联。`python tools/verify_resources.py` 检查许可证完整性、固定依赖覆盖和资源哈希。`bin/LICENSES` 随构建复制本目录。
