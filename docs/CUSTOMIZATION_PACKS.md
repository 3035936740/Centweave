# 自定义语言与主题包

语言、主题和已安装的包保存在本机用户配置中，可以跨项目使用。导入会复制一份，界面中的删除操作只移除安装的副本。再次导入同一个标识会更新现有包。需要添加命令、窗口或工程操作时，可用 [Lua 工作站扩展](WORKSPACE_EXTENSIONS.md)。

官方外置包和自定义包共用导入与删除入口。发布版默认提供「日本語」、「拟物风」与「FA 风」供选用。删除官方包后，隐藏状态会跨版本保留。重新导入安装目录 `resources` 下的原包可恢复，并继续接收随版本发布的更新。

## 语言包 `.json`

在「基础设置 → 常规 → 语言」列表底部选择「导入语言包」。文件使用 UTF-8 JSON。

```json
{
  "formatVersion": 1,
  "locale": "fr-FR",
  "title": "Français",
  "author": "Example",
  "font": ["NotoSans-Regular.ttf", { "file": "Example.ttc", "face": 0 }],
  "translations": {
    "Basic settings": "Préférences",
    "Channel rack": "Canaux",
    "Insert %d": "Insert %d"
  }
}
```

- `locale` 使用语言标签，例如 `fr` 或 `fr-FR`。自动模式先查找完整系统语言标签，随后查找父标签，最后使用英语。`en`、`zh` 和 `auto` 已保留。
- `title` 是列表显示的原生语言名称。`author` 可选。`formatVersion` 当前为 `1`。
- `font` 按优先顺序列出字体文件名，从程序资源或系统字体目录查找。合集字体可指定从零开始的 `face`。缺少字体或单个字形时使用程序基础字体。需要自带字形的语言可以在系统中安装字体后按文件名引用。
- `translations` 用界面英文原文作为键。未收录或留空的条目直接显示英文原文。请保留 `%d`、`%.2f`、`%s` 等占位符的类型和顺序，并保留界面标识后缀（如 `##Playlist`）。
- 随程序提供的 [日本語示例](../resources/language-packs/ja.json) 可以直接参考或在删除后重新导入。语言包最大 2 MiB。

## 社区主题包 `.cwt` 或 `.zip`

在「基础设置 → 主题」选择「导入主题包」。将 UTF-8 的 `manifest.json` 和 `assets/` 放在 ZIP 根目录中。

```text
manifest.json
assets/cover.png
assets/desktop.png
assets/panel.png
LICENSE.txt
```

```json
{
  "formatVersion": 1,
  "id": "blue-studio",
  "name": { "zh": "蓝色工作室", "en": "Blue Studio", "ja": "青いスタジオ" },
  "base": "porcelain",
  "colors": {
    "accent": "#207EA6",
    "panel": "#DAEDF7",
    "gridBg": "#E1F1F9",
    "note": "#5AAED2"
  },
  "cover": "assets/cover.png",
  "textures": {
    "desktop": { "file": "assets/desktop.png", "opacity": 0.3, "fit": "cover" },
    "panel": { "file": "assets/panel.png", "opacity": 0.15, "fit": "stretch" }
  }
}
```

- `id` 使用 3～48 个小写英文字母、数字或连字符，开头须是字母或数字。`dark`、`light`、`porcelain` 和 `wisteria` 已保留。
- `name` 可以用单个名称，也可以按语言标签提供翻译。`base` 支持 `dark`、`light`、`porcelain`，未填写时使用深色主题。
- 颜色和贴图只需填写想覆盖的部分。其余控件使用基础主题的外观。
- `colors` 里的颜色接受 `#RRGGBB` 或 `#RRGGBBAA`。完整色键见 [ThemePack.cpp](../src/ui/ThemePack.cpp)。
- `cover` 选填。留空时主题卡片显示「没有提供封面」。`textures` 支持 `desktop`、`panel`、`titleBar`、`toolbar`、`arrangement`、`pianoRoll`、`button`、`scorePreview`。`scorePreview` 用于音乐可视化的视频画框外侧。`fit` 支持拉伸填满（`stretch`）或保持比例裁切填满（`cover`），`opacity` 范围为 0～1。
- 封面和贴图使用 `assets/` 下的 PNG。包最大 20 MiB，单图最大 2048 × 2048 像素。发布社区主题时请确认你有权分发其中的图片。
- `windowGlass` 可设置窗口毛玻璃，例如 `{"blur": 16, "tintOpacity": 0.56}`。模糊半径以界面像素为单位，范围 0～32。玻璃下方会采样并柔化已绘制的窗口和桌面。可选的 `textures.glassDecoration` 贴图绘制在控件下方。将 `windowGlass.riseSpeed` 设为正数可让贴图在桌面和玻璃面板中从下向上缓缓漂浮，范围 0～120 个界面像素每秒，默认 0。

## 官方包维护

新增界面文案时，使用英文原文作为本地化键，并更新 `resources/language-packs/ja.json`。暂时没有译文时可缺省该键，运行时显示英文。调整控件时同时考虑暗色主题和外置贴图的可读性。新控件、新颜色和新贴图槽应先有暗色默认值，再按需要写入官方外置主题包。

「拟物风」和「FA 风」共用[打包工具](../tools/build_factory_themes.py)。安装 Pillow 后，在仓库根目录执行 `python tools/build_factory_themes.py` 即可使用 [CC0 摄影素材](../tools/theme-art) 离线重建 FA 风。若要同时重建拟物风，给脚本传入 Memos Plus 的 `example/stylepacks/skeuomorphism/assets` 目录。构建后请更新资源清单中的包哈希和文件大小。两个 `.cwt` 包内附 `LICENSE.txt`，也可查看 [CC0 素材来源](../LICENSES/Factory-Theme-Art-CC0.txt)。
