# 音图同人协议与致谢

音图是供 Centweave 使用的独立 Lua 同人扩展。在「基础设置 → 工作站扩展」中安装 `extension-packages/centweave.chord-diagram.zip`，即可从钢琴卷帘右上角的菜单切换到音图。扩展可以在同一设置页停用或卸载。

- 感谢 **LΛMPLIGHT** 创作沙萨夫式音乐理论及和音图记法。介绍、转发或展示本扩展时，请保留创作者的名字及原始资料链接。 [LΛMPLIGHT 官网](https://lamplight0.sakura.ne.jp/a/) · [使用条款](https://lamplight0.sakura.ne.jp/a/terms-policy.html) · [关于音乐同人创作的答复 #138](https://lamplight0.sakura.ne.jp/en/a/requests.php?page=2)
- 感谢 **Rtt** 创作 Nafchanaphata。它的底音、子音与连线编辑为本扩展提供了交互参考。 [Nafchanaphata 项目](https://github.com/Rtt398/nafchanaphata)
- 感谢 **JI-DAW / Elisamin123456 与项目贡献者**。BingAlpha 将其调律体系、分数音程、连线和纯律和弦预设适配为 Centweave 的 Lua 模块 `tuning.lua` 和 `ji_intervals.lua`。对应上游版本为 `4a85aa6`。 [项目仓库](https://github.com/Elisamin123456/JI-DAW) · [对应版本](https://github.com/Elisamin123456/JI-DAW/tree/4a85aa6b2a457605a127a30da2a89da7236f4e55)
- `ji_intervals.lua` 和 `tuning.lua` 沿用 **JI-DAW 非商业同人社区源码授权协议 1.0**（`LicenseRef-JI-DAW-NC-1.0`），允许非商业使用和免费再分发，商业用途须另获权利人书面许可。包内附有原版授权和第三方声明。其余 Centweave 原创实现使用本包的 MIT 许可证。LΛMPLIGHT 的原始资料与 Nafchanaphata 的代码、字体、音源和素材各自遵循权利人的使用条件。 [原版协议](JI-DAW-LICENSE.txt) · [上游第三方声明](JI-DAW-THIRD-PARTY.md) · [Centweave 许可](LICENSE)
- 本扩展由 Centweave 发布。使用原作者的作品时，请保留署名并遵循各自的原始条款。

## 交互

滚轮上下移动视图，中键拖动画布。与钢琴卷帘一样，Shift 加滚轮横向滚动，Ctrl 加滚轮缩放时间轴，Alt 加滚轮缩放音高。左键点击空白处添加底音，点击音符可试听，Shift 加左键可多选。左右拖动音符线身可移动起拍，上下拖动可移调，斜拖可同时调整两者。拖动底音时，子音保持相对位置和音程，多选的音符也会一起移动。拖音头时固定音尾，拖音尾时改变时值。按住 Shift 拖底音的音尾，后续底音和子音会一起移动。也可以在工具栏开启「联动后续底音」。

右键音符可设置频率、力度、起点和时值，以及添加音程、静音、复制或删除。复制后用 CWV 的 Ctrl+V 粘贴。空格控制播放和暂停，点击标尺定位。点击「从 Nafchanaphata 分享链接导入」，粘贴链接即可在新工程中打开谱例。工程保存后，钢琴卷帘和音图使用同一组音符。

已有同一拍的音在画面上以最低音为参考显示音程。用音图的添加音程按钮建立的连接会保存到工程，并决定联动、复制和删除的范围。

切入音图时，音高默认吸附到以工程 A4 为基准的十二平均律。关闭「音高吸附」或按住 Alt 可自由调音。拖动音头或音尾时，时值跟随 CWV 工具栏选择的时间网格。关闭时间吸附或按住 Alt 可自由拉伸。切回钢琴卷帘后沿用卷帘自己的吸附设置。

在「谱线与标签」中可分别开启「音程频率比与音分」和「12 平均律音名 ± 音分」。前者显示子音相对父音的音程，后者显示实际音高相对最近十二平均律音的偏差。短音符会缩短标签，将鼠标停在音线上可查看完整读数。

「调律设置」可为当前音图选择主音、体系与调式。「应用」后，添加或上下拖动音符使用所选调律。固定调式中的 A 小调同时提供 F、F♯、G、G♯。自由纯律用逗号分隔频率比，例如 5/4, 3/2。等分律的音级栏留空即可使用全部音级。勾选「把新增的比例音程映射到此律制」可让新增子音与和弦按所选体系计算。调律随 CWV 工程保存，也可以单独导入和导出 JI-DAW 的 .jituning 文件。「设为默认」用于尚未单独设置调律的工程。 [原版固定调式](https://github.com/Elisamin123456/JI-DAW/blob/4a85aa6b2a457605a127a30da2a89da7236f4e55/src/tuning.ts) · [良律与规则律制](https://github.com/Elisamin123456/JI-DAW/blob/4a85aa6b2a457605a127a30da2a89da7236f4e55/complete-src/src/temperament.ts)

右键音符，打开「纯律比例与和弦」。在「音程」中输入频率比，例如 `19/16`，点击「取倒数」可改为 `16/19`。「添加子音」在当前音上叠加该音程。「按比例移调」将原位置保留为静音参考音，原有子音继续连接那里。「和弦」按 3、5、7、11 限提供预设，每个按钮列出各声部的整数比。一次操作可一起撤销。卷帘中手动改变音高后，音图按实际频率显示连线。

## 适配源码和打包

ZIP 内的 Lua 文件即对应源码，运行依赖 Centweave 的工作站扩展 API 1 和内置 Lua。解压后可以直接阅读和修改。在 Centweave 源码树编译 Windows 版本时，使用项目的开发环境执行 `cmake --build --preset windows-release --target centweave_diagram_package`，即可重新生成扩展 ZIP。包中保留本说明、各模块的版权声明及两份许可证。 [Centweave 源码与构建说明](https://github.com/3035936740/Centweave)
