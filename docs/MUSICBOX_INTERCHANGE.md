# MusicBoxDesigner 离线交换

`tools/musicbox_bridge.py` 可以在标准 MIDI（`.mid` 或 `.midi`）、纸带 EMID 和 FairyMusicBox FMP 之间转换。EMID 与 FMP 之间经内存中的 MIDI 转换。请指定尚不存在的输出文件，工具完整写入后才发布文件。Centweave 侧的入口是工程「导出」，工具生成的 MIDI 可在有标准 MIDI 导入功能的软件里打开。

## 准备

工具使用 Python 3.13 或更新版本，从本机提供的 [MusicBoxDesigner 固定提交](https://github.com/BiologyHazard/music-box-designer/tree/56531b9e8319b58311a8c1b7cd2dd02c59d2303d) 加载转换模块并校验 Git blob。上游作者为 BioHazard，许可为 [MIT](../LICENSES/MusicBoxDesigner-MIT.txt)。工具仅加载转换模块和它们的依赖，准备完成后可离线使用。

在 Centweave 源码根目录运行以下 PowerShell 命令。

```powershell
git clone https://github.com/BiologyHazard/music-box-designer.git ../MusicBoxDesigner
git -C ../MusicBoxDesigner checkout --detach 56531b9e8319b58311a8c1b7cd2dd02c59d2303d
py -3.13 -m venv ../musicbox-venv
$musicboxPython = "../musicbox-venv/Scripts/python.exe"
& $musicboxPython -m pip install mido==1.3.3 loguru==0.7.3 pydantic==2.12.2
```

Linux 和 macOS 可用 `python3.13 -m venv ../musicbox-venv` 创建环境，再用 `../musicbox-venv/bin/python` 运行相同的安装和转换命令。已有固定提交的本地目录时，直接将该目录传给 `--upstream`。

## 转换

```powershell
& $musicboxPython tools/musicbox_bridge.py --upstream ../MusicBoxDesigner score.mid score.fmp
& $musicboxPython tools/musicbox_bridge.py --upstream ../MusicBoxDesigner score.mid score.emid --transpose 12
& $musicboxPython tools/musicbox_bridge.py --upstream ../MusicBoxDesigner score.emid from-emid.mid
& $musicboxPython tools/musicbox_bridge.py --upstream ../MusicBoxDesigner score.fmp from-fmp.emid
```

扩展名决定转换方向。`--transpose` 对每次转换应用一次整数半音移调。MIDI 输入支持按四分音符计时的标准 MIDI 0/1 型。转换成功会显示输入及输出的起音数，MIDI 向纸带格式转换时也会列出忽略的 MIDI 消息类型。

## 交换范围

- **EMID** 使用固定的 30 个 MIDI 键位和每拍 8 tick，只记录起音和轨道。超出固定键位的音符会跳过。时值、力度、速度和拍号无法写入 EMID。从 EMID 转回 MIDI 时，上游为每个起音生成一拍时值，播放速度由 MIDI 接收端默认值决定。
- **FMP** 通过 MusicBoxDesigner 的 FairyMusicBox 3.1 系列转换器处理。MIDI 导入 FMP 保存音符、轨道名称、速度和拍号，按每拍 96 tick 取整，力度按格式换算。上游在同一 MIDI 轨道内按键位配对起止，重叠的同键音符可能改变配对关系。FMP 导出 MIDI 时应用乐器移调，采用上游默认的通道与音色。静音轨也会导出，工程缩放、SoundFont、效果和注释不进入 MIDI。
- **Centweave 导出的 MIDI** 含整数键号和用于还原音高的弯音等表达数据。EMID 和 FMP 只使用整数键号，弯音、控制器、SysEx、MIDI 端口和独立声道路由会丢失。使用起音计数可查找被跳过的音符，时值、音高表达及发声细节仍取决于目标格式。
