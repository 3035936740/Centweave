// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "core/Localization.h"
#include "gui/Gui.h"

namespace cw {
inline void editorAbout(gui::Gui &g, gui::Rect anchor, bool roll, Language language) {
    const bool zh = language == Language::Chinese;
    const auto title = roll ? (zh ? "关于钢琴卷帘" : "About Piano Roll")
                            : (zh ? "关于编排" : "About Arrangement");
    if (g.iconButton("editor-about",gui::Icon::Info,anchor,g.isPopupOpen("editor-about"),title))
        g.togglePopup("editor-about");
    if (!g.beginPopup("editor-about",anchor,440)) return;
    const auto paragraph = [&](const char *en, const char *cn) {
        const auto *text = zh ? cn : en;
        const auto width = g.popupContent().w - 24;
        g.textWrapped(g.menuRow(g.wrappedHeight(width,text)+8).cutRight(12).shrink(5,3),
                      text,g.theme().text);
    };
    g.menuLabel(title);
    g.menuLabel(zh ? "标记 · 核心功能" : "Markers · A core feature");
    paragraph("Right-click the ruler to add a text, time signature or scale marker. Drag a marker to move it. Right-click a marker to edit or delete it.",
              "右键点击标尺可添加文本、拍号或音阶标记。拖动可调整位置，右键点击已有标记可编辑或删除。");
    if (roll) {
        paragraph("Scale markers set the pitch grid from that point for the pattern or current instrument. Use pitch snap or fold to scale while editing.",
                  "音阶标记从指定位置起设置模式或当前乐器的音高网格，编辑时可开启音高吸附或折叠到音阶。");
        paragraph("The 5n + 7m layout distinguishes key groups with grayscale keys and grid rows. Just-intonation Color Notation is controlled by the note notation setting.",
                  "五音组与七音组布局用灰阶琴键和网格区分键组。纯律色彩记谱由音符标记选项控制。");
        paragraph("Choose a pattern and instrument. Click to draw a note, drag it to move, or drag its right edge to change its length. Enable Slide mode and click a note's slide handle to connect it. Edit velocity and other note controls in the lower lane.",
                  "先选模式和乐器。点击画音符，拖动可移动，拖动右缘可调整时值。打开滑音模式后点击滑音手柄建立连接。下方控制区可编辑力度等音符参数。");
    } else {
        paragraph("Arrangement markers apply on the song timeline. Use text markers for sections and time signature or scale markers where the song changes.",
                  "编排标记应用在歌曲时间线上。用文本标记段落，在歌曲变化处设置拍号或音阶标记。");
        paragraph("Choose a pattern, audio clip or automation item from the left and place it on the timeline. Drag clips to move them, or drag an edge to change their bounds. Double-click a pattern clip to edit its notes.",
                  "从左侧选择模式、音频或自动化，再在时间线上放置。拖动片段可移动，拖动边缘可调整范围。双击模式片段可编辑音符。");
    }
    g.menuSeparator();
    g.menuLabel(zh ? "快捷键与鼠标操作" : "Keyboard and mouse shortcuts");
    paragraph("P Draw · B Paint · D Erase · E Select · C Slice · T Mute",
              "P 绘制 · B 涂抹 · D 擦除 · E 选择 · C 切割 · T 静音");
    paragraph("Ctrl+A Select all · Ctrl+I / Shift+I Invert selection · Esc Clear selection or cancel",
              "Ctrl+A 全选 · Ctrl+I / Shift+I 反选 · Esc 取消选择或操作");
    paragraph("Ctrl+X Cut · Ctrl+C Copy · Ctrl+V Paste · Ctrl+Shift+V Paste at cursor · Ctrl+D Duplicate",
              "Ctrl+X 剪切 · Ctrl+C 复制 · Ctrl+V 粘贴 · Ctrl+Shift+V 粘贴到光标 · Ctrl+D 克隆选中内容");
    paragraph("Delete clears the editor's current scope when nothing is selected. Delete / Backspace remove selected items. Alt+M Mute · Alt+Shift+M Unmute.",
              "有选中项时，Delete / Backspace 删除选中项。无选中项时，Delete 清空当前编辑范围。Alt+M 静音 · Alt+Shift+M 取消静音。");
    paragraph("Shift+Left/Right Nudge in time · Page Up/Down Zoom time · Home/End Start/end · Z Zoom to selection · Ctrl+Enter Set selection range",
              "Shift+左/右 沿时间微移 · Page Up/Down 缩放时间 · Home/End 跳到首尾 · Z 缩放到选区 · Ctrl+Enter 设置选区范围");
    if (roll) {
        paragraph("Double-click the ruler to clear the loop range.", "在标尺任意位置双击左键可清除循环范围。");
        paragraph("Up/Down Transpose · Shift+Up/Down Move by tuning step · Ctrl+Up/Down Move by octave · Y Audition selection",
                  "上/下 移调 · Shift+上/下 按律制音级移动 · Ctrl+上/下 移动八度 · Y 试听选中音符");
        paragraph("Ctrl+Q Quick quantize · Shift+Q Quantize starts · Alt+Q Quantizer · Ctrl+L Quick legato · Alt+L Articulate · Ctrl+U Quick chop · Alt+U Chop · Ctrl+G Glue",
                  "Ctrl+Q 快速量化 · Shift+Q 量化起点 · Alt+Q 量化器 · Ctrl+L 快速连奏 · Alt+L 矫音 · Ctrl+U 快速切割 · Alt+U 切割 · Ctrl+G 粘合");
        paragraph("Alt+A Arpeggiate · Alt+S Strum · Alt+F Flam · Alt+W Claw · Alt+K Limit · Alt+Y Flip · Alt+R Randomize · Alt+X Scale levels · Alt+O LFO",
                  "Alt+A 琶音 · Alt+S 扫弦 · Alt+F 装饰音 · Alt+W 耙爪器 · Alt+K 限制 · Alt+Y 翻转 · Alt+R 随机 · Alt+X 缩放电平 · Alt+O 低频振荡器");
    } else {
        paragraph("Up/Down Move between tracks · Shift+Up/Down Nudge vertically · Ctrl+B Duplicate · Ctrl+Q Quantize clip starts",
                  "上/下 移到相邻轨道 · Shift+上/下 沿轨道方向微移 · Ctrl+B 克隆 · Ctrl+Q 量化片段起点");
    }
    paragraph("Click the ruler to set the playhead. Shift+drag on the ruler sets a range. Ctrl+wheel zooms time, Shift+wheel scrolls time, and Alt+wheel changes vertical scale.",
              "点击标尺设置播放起点，Shift+拖动标尺设置范围。Ctrl+滚轮缩放时间，Shift+滚轮横向滚动，Alt+滚轮调整垂直尺寸。");
    paragraph("Space Play/pause · F5 Arrangement · F6 Channel Rack · F7 Piano Roll · F8 Browser · F9 Mixer · Ctrl+Z Undo · Ctrl+Shift+Z / Ctrl+Y Redo · Ctrl+N New · Ctrl+O Open · Ctrl+S Save · Ctrl+Shift+S Save as · Ctrl+R Export",
              "空格 播放/暂停 · F5 编排 · F6 通道机架 · F7 钢琴卷帘 · F8 浏览器 · F9 混音台 · Ctrl+Z 撤销 · Ctrl+Shift+Z / Ctrl+Y 重做 · Ctrl+N 新建 · Ctrl+O 打开 · Ctrl+S 保存 · Ctrl+Shift+S 另存为 · Ctrl+R 导出");
    g.endPopup();
}
} // namespace cw
