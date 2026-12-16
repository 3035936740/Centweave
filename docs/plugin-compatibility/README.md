# Centweave 插件兼容与专门处理

在乐器通道打开 **音准测试**。先选好预设和弯音范围，测试结束后在 **更多** 查看实测值。换预设、插件版本、内部调律或弯音范围后应重新测试。已启用逐键补偿时，先移除补偿再重新评估基础调音方式。

## 自动适配

1. 加载、点音试听、按空格播放时不做新一轮测试。用户发起测试后，Windows 版本用单独的插件实例测量当前通道快照。测试在混音之前以 48 kHz 运行。
2. 比较 E4、A4 持音与新起音的响应。持音使用 ±50¢、±25¢，新起音用 ±25¢ 避免半音中点换键。检查 12、19、24 等分、五限纯律、适用的当前调律，以及 C、F♯、G♭ 的 I–IV–V–I。按原顺序和反向发送同一组三和弦，避免只测到最后一个音的弯音。
3. 根据接口和偏差试验弯音缩放、中心补偿、独立通道、VST3 起音调音或独立弯音映射、CLAP MPE、MIDI 2.0、Pitch 7.9、MTS 等方式。对于先建声部才接受弯音的接收器，可试验在同一时间点交换弯音和起音顺序。候选取决于插件接口和当前状态。
4. 候选须通过音高覆盖、原键和四分音检查，正反序三和弦的三音与五音相对根音均须落在 ±3¢ 内。比较 RMS、P95 和最坏误差。明显失去原先可测的力度或控制器响应时也会拒绝切换。未通过时保留现有配置。插件内部弯音范围为零时，只在隔离副本试验可识别且唯一的可写范围参数，修改原插件仍需用户确认。
5. 通过验证的宿主方案随工程通道快照保存，可重置。不同音色之间不共用全局校准表。可选的逐键补偿另测 C2–C7，不改变工程里的原始音高或 MIDI 文件。音源内部拉伸、颤音、共振和随机起音均可能影响测量。

### 跨工程校准缓存

Windows 版在后台执行音准测试时，先测当前音色，再尝试复用以前通过验证的宿主调音方案。点击 **测量并验证各键** 时也会尝试复用逐键表，复测 C2–C7 后仍需手动应用。两种方案都要重新核对弯音、当前调律、正反序和弦和控制器。验证失败会回到完整测量。正常加载、试听、播放和导出不查询缓存，已应用的设置仍随工程保存。

匹配条件包括实际插件模块路径与文件内容的 SHA-256 指纹、格式、插件索引、完整原生状态和参数快照、宿主路由、测试采样率与目标频率。没有原生快照、参数还在等待提交或插件每次生成不同快照时，可能每次都需完整测量。插件内部参数的修改（例如弯音范围）不会跨工程套用。

缓存位于设置中的插件扫描缓存目录下的 `pitch-v1`。文件只保存宿主校准数据和校验信息。可以在退出应用后删除该子目录来清空缓存，不影响已有工程。

### 读懂控制器测量

| 项目 | 测试输入 | 读数 |
|---|---|---|
| 力度 | 25% 与 95% | 两次发声的总电平差 |
| CC7 | 24 与 127 | 通道音量变化 |
| CC10 | 24 与 103 | 右声道与左声道电平之差的变化 |
| CC64 | 0 与 127 | 松键后约 256 ms 开始测量的电平变化 |

单位为 dB。显示两个键中幅度较小的同向响应，方向不一致时记为零。横线表示未得到有效对照。零值也可能来自音色设计、长尾音、单声道输出或控制器映射。测试不会自动绑定 CC、重写力度曲线或改动音色。控制器检查限于隔离测试路径。

## 专门插件处理

下表的版本来自宿主匹配条件。**本机验证** 指本轮 Windows x64 宿主运行的插件二进制架构。没有实测的条目标明编译条件，未限定平台的分支仍需对应格式的宿主和插件支持。x86 VST2 经 32 位工作进程加载。文件版本与接口报告版本可不同。

| 插件 | 格式 | 版本或身份条件 | 平台与 CPU | 专门处理 |
|---|---|---|---|---|
| Serum | VST2 | 1.301，ID 0x58667358，声明 MPE | 本机验证 Windows x86 | MPE 成员通道、±48 半音区、未映射力度的增益和停播尾音。x86 编辑器关闭另按文件名 Serum 处理 |
| Pianoteq 6 | VST2 | 6.7.0，ID 0x50743671，需可写参数 2 | 本机验证 Windows x64 | 读取上下弯音范围，分通道弯音，宽弯音时恢复其他声部。首次 CC120 会改变后续起音，在静音预热时统一全新与已恢复实例的清音顺序 |
| Pianoteq 9 | VST2 | 9.0.2，ID 0x50743971 | 本机验证 Windows x64 | 独立弯音、状态保存与复位，避免把音量参数当作 6 代音高参数 |
| Pianoteq 9 | VST3 | Modartt 和名称匹配，未限制小版本，实测 9.0.2 | 本机验证 Windows x64 | 独立 MIDI 弯音映射。Windows 工作进程按插件身份处理停止后残留声部，保留原有文件名判断作为兼容措施 |
| Magical8bitPlug2 | VST2 | 1.0.0，ID 0x73796e6a，26 个参数 | 本机验证 Windows x64 | 按通道分配弯音，读取参数 12 的范围。先发 Note On，随即在同一批事件中发送弯音 |
| Magical8bitPlug2 | VST2 | 1.1.0，ID 0x73796e6a，27 个参数 | 本机验证 Windows x64 | 读取参数 13 的弯音范围并分配通道，保留先弯音后起音的顺序 |
| Magical8bitPlug2 | VST3 | YMCK / Ymck，1.1.0 或 1.1.0.0，匹配 DSP 类 ID | 本机验证 Windows x64 | 独立弯音映射、弯音范围与释放尾音保护 |
| FAMISYNTH-II | VST3 | mu-station 1.0.0.0，实测封装文件版本 1.4.409.1 | 本机验证 Windows x64 | 验证共享弯音和参数 3，使用独立声部分担不同音高 |
| RasterTone | VST3 | RasterTone Private Project 0.1.23 或 0.1.23.0 | 本机验证 Windows x64 | 独立 MIDI 通道弯音。内置 RasterTone 不走此分支 |
| RasterTone | VST3 | 0.1.22 或 0.1.22.0 | 未限定平台或 CPU，未复测 | 标注旧版音高支持限制 |
| Chiptune Synth | CLAP | com.chiptunesynth.osc 0.2.0 | 本机验证 Windows x64 | 共享振荡器调音，分配独立音高声部 |
| Six Sines / Seven Outs | CLAP | 发行版 1.2.1，描述符 1.2.0.18ecb36 | 未限定平台或 CPU，未复测 | 先起音后弯音、上区映射、延音与成员表达 |
| Six Sines / Seven Outs | VST3 | 同上，BaconPaul，分别匹配类 ID | Windows，CPU 未限定，未复测 | 显式释放、踏板顺序、恢复音色后重发已有输出增益 |
| Dexed | CLAP | Digital Suburban 1.0.1 | Windows，CPU 未限定，未复测 | MPE 上区、弯音范围和状态反馈处理 |
| Dexed | VST3 | Digital Suburban 1.0.1，匹配类 ID | Windows，CPU 未限定，未复测 | 音色恢复等待、64 帧处理对齐、显式释放与尾音 |
| Exakt | CLAP | com.Sonicbits.Exakt v1.4.0 | 未限定平台或 CPU，未复测 | 先起音后弯音、成员表达与上区映射 |
| dsynth | CLAP | dsuite 0.1.3，描述符 0.1.0 | 未限定平台或 CPU，未复测 | 上区映射，延音期间保留成员通道 |
| Polyphone | CLAP | io.polyphone.plugin 2.7.3 | 未限定平台或 CPU，未复测 | 延音与选择延音期间保留成员通道 |
| Obtuse SynthFM / Sampler | CLAP | 0.1.1，描述符无版本，匹配 ID、文件大小与摘要 | Windows，限定已知二进制，CPU 未另判，未复测 | 防止全局弯音误当作独立 MPE |
| orDrumbox | CLAP | io.github.cadeli.ordrumbox，未限制版本 | 未限定平台或 CPU，未复测 | 旧程序声部退出时停止传输 |
| 4K EQ 2 | VST3 效果器 | Dusk Audio 1.0.6，匹配类 ID | 未复测，CPU 未限定 | 过采样参数 23 切换时由宿主接管干声过渡 |
| Note Expression Synth With UI | VST3 | 3.8.0.0，匹配类 ID | Windows，CPU 未限定，未复测 | 插件报告零尾音时按尾音未知处理 |

## Windows 插件加载与试听

- 隔离模式下，先按插件位数启动对应的工作进程。主实例准备好就能点音。编辑器打开耗时与乐器能发声的时间分开统计。
- VST2 和 VST3 的工程快照不超过 64 KiB 时，加载请求可以直接携带快照。大的音色库仍分块传输。Serum 1.301 在启动前接收音色与 MPE 设置，静音预热仍使用初始主音量，随后恢复音色的主音量，避免改变起音时的音量过渡。CLAP 保留原有的重启和参数确认流程。
- 两个音频设备都已停止且采样率、缓冲、端口、路由、MPE 配置等兼容时，PAT 可以临时使用工程里的乐器实例。停止后归还给工程。需要独立处理 MIDI 控制历史、程序切换或插件参数自动化时，保留独立实例。
- 自动连接 MIDI 端口后，只为当前乐器预备一个输入实例。需要隔离各 MIDI 通道时，其余接收器在首次使用时准备。若编辑器改过音色，匹配失败的备用实例会被弃用。首次外接键盘输入可能需要等待新实例。无窗口的独立输入实例收到正常退出请求后，控制线程可在后续界面帧检查退出结果。最多同时跟踪 16 个待退出进程，超出容量时沿用同步回收。
- 添加乐器时复用符合条件的原有乐器和效果器。导出使用当前工程的音色快照和独立的渲染实例。
- 停止后重播时，隔离效果器会丢弃音频桥和插件所报告的延迟内的旧输出。CLAP 效果器还会在工作进程处理下一块音频时重置延迟和反馈。正常循环保留原来的处理。带预读的效果器仍有实际延迟。
- 上表中的 Pianoteq 6 / 9、FAMISYNTH-II 和 RasterTone 0.1.23 在停止后仍可能输出前一遍的声音。Windows 工作进程继续运行这些乐器，收到新音符或原生编辑器按键后恢复输出。其中，只有 Pianoteq 9 会额外重启音频处理。正常循环时保留自然尾音。
- 上表中的 Magical8bitPlug2 在创建编辑器时会切断持音。带界面的播放实例在发声前准备隐藏窗口，之后开关界面复用它。无窗口的输入备用实例和离线测量无需这个步骤。

### 关闭隔离后的同进程播放

以下两项只对上表匹配的 Windows x64 版本启用。宿主在原线程同步调用 Windows Fiber，分开实例使用的运行库状态。不会为此启动工作进程，或改写音色、弯音范围、校准值和音量。

- Pianoteq 6.7.0 VST2 只在激活处理器时使用独立状态，避免第二个实例的起音系统性偏响。连续渲染同一音色仍可能有细小的波形差异。
- FAMISYNTH-II 1.0.0.0 VST3 的主处理器和四个独立弯音声部共享该乐器自己的连续状态。宿主重建处理器时也恢复这四个声部和已保存的音色。设备启动时准备调用环境。若设备已经运行，且当时没有准备好调用环境，首次热插入可沿用原调用方式，直至设备下次启动。
- 停止重播后，这两款乐器会继续处理残余声音，在下一次发音或编辑器输入前保持输出静音。正常循环、普通松键都保留尾音。对照播放和导出时，需从相同音色与处理历史开始，并计入隔离模式的预处理帧数。

可在运行 `core_and_audio` 前用 `CW_TEST_PIANOTEQ6` 和 `CW_TEST_FAMISYNTH` 指向上述版本的本机插件文件，启用双实例、停止重播和 FAMISYNTH-II 重建和弦测试。仓库不分发这两个测试插件。

### 复测首次播放

在项目根目录使用 PowerShell 运行。需要本机有可用的音频输出设备。测试程序在设备回调里采集后将输出静音。用 `plugin-interaction-song` 可测 SONG。

```powershell
.\bin\Centweave.exe --ui-test plugin-interaction-pattern "$PWD\build\interaction\local" --fixture "$PWD\bin\resources\preset-plugins\windows-x64\ChiptuneSynth.clap"
```

[测试用例](../../tests/PluginInteractionUiCase.h) 在 `interaction.json` 中记录导入、点音、移音、和弦、混音修改和重播。时间单位为毫秒。`readyMs` 是乐器就绪时间，`editorMs` 是等待编辑器后累计的时间。`playMs` 是播放操作耗时，`soundMs` 是从请求播放到设备回调首次检测到非静音信号的时间，未计入扬声器延迟。

| 可选环境变量 | 场景 |
| --- | --- |
| `CW_TEST_OPEN_EDITOR=1`、`CW_TEST_EARLY_INPUT=1` | 打开原生编辑器，后者表示不等待编辑器就开始下一项操作 |
| `CW_TEST_SAMPLER=1` | 将测试工程的初始 SF2 通道换成采样器 |
| `CW_TEST_REOPEN=1` | 在测试输出目录保存并重开工程，核对已保存的插件音色，再测编辑和播放 |
| `CW_TEST_EMPTY_REPLAY=1` | 停止并清掉开头的和弦，检查重播前 1.35 秒无残音且第 4 拍的新音符能发声。适用于静音输入时无声音的效果器 |
| `CW_TEST_STARTUP_MIDI=1` | 走应用自动连接 MIDI 设备的流程 |
| `CW_TEST_MIDI_KEY=1`、`CW_TEST_WARM_INPUT=1`、`CW_TEST_MIDI_PEDAL=1` | 使用独立 MIDI 回环端口送音，可选等待预载、测试踏板 |
| `CW_TEST_SECOND_INSTRUMENT`、`CW_TEST_INSERT` | 分别指定预先添加的乐器、混音台效果器的完整文件路径 |
| `CW_TEST_APPEND_AFTER_PLAY=1`、`CW_TEST_FX_EDIT=1`、`CW_TEST_CURVE=1` | 首次播放后再加一个乐器、修改效果器参数、编辑音量自动化 |

要检查原生编辑器打开和重开时的断音，可将命令中的测试名换成 `plugin-editor-pattern` 或 `plugin-editor-playing`（SONG），并用 `--fixture` 指向待测插件。默认连续弹奏和弦。对可以持续发声的音色，设置 `CW_TEST_EDITOR_DRONE=1` 可用单个长音排查新音符掩盖的断音。结果保存在 `legacy-vst2.json`。测试会实际打开和关闭插件窗口。

### 对照 Serum 已编辑音色

在 Windows Release 测试构建下，可将环境变量 `CENTWEAVE_TEST_SERUM_VST2` 指向本机 Serum 1.301 DLL，再运行以下命令。测试使用独立进程，调整主音量、振荡器音量、声像、波表位置和起始相位。两条恢复路径载入同一份快照，比较所有参数、MPE 设置和纯律三和弦的立体声采样。设置 `CENTWEAVE_TEST_SERUM_24=1` 可再检查 24 半音弯音范围。

```powershell
.\build\windows-ninja\bin\Release\centweave_tests.exe tests/fixtures/calibrated-sine.sf2 build/interaction/controls --isolated-controls-only
```

## 维护入口

- [测试与候选比较](../../src/app/PluginPitchCalibration.h)、[音频测量](../../src/analysis/PluginPitchTest.h)、[面板](../../src/ui/PluginPanel.cpp)
- [VST2](../../src/plugins/Vst2Host.cpp)、[VST3](../../src/plugins/Vst3Host.cpp)、[VST3 版本条件](../../src/plugins/Vst3ProgramCompatibility.h)、[CLAP](../../src/plugins/ClapHost.cpp)
- [通道快照](../../src/plugins/PluginHost.cpp)、[桥接实例](../../src/plugins/RemoteInstrument.cpp)、[工作进程](../../src/plugins/PluginWorker.cpp)

新增特例时应记录插件接口报告的版本、厂商和复现条件，先验证通用候选是否已经能够解决问题。
