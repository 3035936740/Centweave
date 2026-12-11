# 音图同人协议与致谢

音图是供 Centweave 使用的独立 Lua 同人扩展。在「基础设置 → 工作站扩展」中安装 `extension-packages/centweave.chord-diagram.zip`，即可从钢琴卷帘右上角的菜单切换到音图。扩展可以在同一设置页停用或卸载。

- 感谢 **LΛMPLIGHT** 创作沙萨夫式音乐理论及和音图记法。介绍、转发或展示本扩展时，请保留创作者的名字及原始资料链接。 [LΛMPLIGHT 官网](https://lamplight0.sakura.ne.jp/a/) · [使用条款](https://lamplight0.sakura.ne.jp/a/terms-policy.html) · [关于音乐同人创作的答复 #138](https://lamplight0.sakura.ne.jp/en/a/requests.php?page=2)
- 感谢 **Rtt** 创作 Nafchanaphata。它的底音、子音与连线编辑为本扩展提供了交互参考。 [Nafchanaphata 项目](https://github.com/Rtt398/nafchanaphata)
- Centweave 的新增实现采用项目的 MIT 许可证。LΛMPLIGHT 的原始资料与 Nafchanaphata 的代码、字体、音源和素材各自遵循权利人的使用条件。Nafchanaphata 在核查的版本中未附开源许可证。本扩展使用 Centweave 的原生控件、配色和音源。
- 使用原作者的作品或安排相关商业用途时，请以权利人当时发布的条款为准。请避免让读者误以为两位原作者参与制作或背书本扩展。

## 交互

左键点击空白处添加底音，拖动空白处平移。点击音符可试听，Shift 加左键可多选。上下拖动音符线身可以移调，拖动底音会带动子音。拖音头时固定音尾，拖音尾时改变时值。按住 Shift 拖底音的音尾，后续底音和子音会一起移动。也可以在工具栏开启「联动后续底音」。

右键音符可设置频率、力度、起点和时值，以及添加音程、静音、复制或删除。空格控制播放和暂停，点击标尺定位。点击「从 Nafchanaphata 分享链接导入」，粘贴链接即可在新工程中打开谱例。工程保存后，钢琴卷帘和音图使用同一组音符。

已有同一拍的音在画面上以最低音为参考显示音程。用音图的添加音程按钮建立的连接会保存到工程，并决定联动、复制和删除的范围。
