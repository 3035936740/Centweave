# 历史律制与世界调式预设

2026-10-10；实现：`src/core/TuningPresets.h`。新增原创数学表与公式，不复制来源网页代码、音频、图片或文字。共37项：5历史、9 Jins、7 Maqam、10 Thaat、6土耳其模型。现有五限纯律和自定义EDO/Scala继续可用。

## 历史律制

C-relative 五度链。毕达哥拉斯采用 Eb–G# 12音拼写并保留整数比例；四分之一音差中庸全音采用同一链，每个五度比3/2窄1/4 syntonic comma（81/80），G#–Eb为狼音程。Werckmeister III 的 C–G、G–D、D–A、B–F# 窄1/4毕达哥拉斯音差；其余纯五度。Vallotti 采用今日常见通行模型：F–C–G–D–A–E–B 六个五度窄1/6毕达哥拉斯音差，不标为原1754版本。

参考：[音乐调律数学资料](https://www.lpthe.jussieu.fr/~talon/MUSIC5.PDF)、[调律五度链研究](https://webspace.eecs.qmul.ac.uk/s.e.dixon/pub/2010/Tidhar-Fazekas-Mauch-Dixon-JNMR-2010.pdf)。公式：pure fifth=1200 log2(3/2)，syntonic=1200 log2(81/80)，Pythagorean comma=12×pure fifth−8400。

## 阿拉伯 Jins / Maqam

音分是图片记谱对应的24-EDO编辑近似，不是从MaqamWorld播放器提取的演奏音高。Jins是3/4/5音片段；预设补1200cent周期，使现有编辑器可跨八度重复。Saba片段只含0/150/300/400，不宣称它构成完整八度音阶。Rast中性三度为350cent；Sikah相对中性主音为0/150/350，主音由用户设置Hz，不自动选E半降。

Maqam 目录包含 Rast、Bayati、Hijaz、Nahawand、Ajam、Kurd 和 Nikriz 的音高网格。Rast、Bayati、Hijaz 和 Nahawand 还可以在「Maqam 音阶变体」选择谱例中的另一种音组拼接。 [MaqamWorld Jins](https://www.maqamworld.com/en/jins.php)

| Maqam | 原网格的上部音组 | 可选上部音组 | 相对主音的变化 |
| --- | --- | --- | --- |
| [Rast](https://www.maqamworld.com/en/maqam/rast.php) | 第 5 音级接 Upper Rast | 第 5 音级接 Nahawand | 第 7 音级 1050 → 1000 音分 |
| [Bayati](https://www.maqamworld.com/en/maqam/bayati.php) | 第 4 音级接 Nahawand | 第 4 音级接 Rast | 第 6 音级 800 → 850 音分 |
| [Hijaz](https://www.maqamworld.com/en/maqam/hijaz.php) | 第 4 音级接 Nahawand | 第 4 音级接 Rast | 第 6 音级 800 → 850 音分 |
| [Nahawand](https://www.maqamworld.com/en/maqam/nahawand.php) | 第 5 音级接 Kurd | 第 5 音级接 Hijaz | 第 7 音级 1000 → 1100 音分 |

四组变体继续采用 24 平均律记谱近似，用户可按乐句显式选择。演奏音准与旋律发展（sayr）随流派、乐句和演奏者而变。自定义 Scala 可输入演奏者提供的音程。MaqamWorld 播放器实测音高、完整 Saba 和 Sikah Maqam 尚待核对。 [MaqamWorld 的 Hijaz 音组说明](https://www.maqamworld.com/en/jins/hijaz.php)

## 分段使用不同网格

1. 打开所要编辑的音型，在调律窗口将「音高网格范围」选为「音型音高网格」。
2. 点「新建音型音高网格」，选择调式及变体，或导入、编辑自己的 Scala 音阶。可单独设置每个音型的主音。
3. 启用「音高吸附」，在钢琴卷帘或频率卷帘按该音型的网格绘制和移动音符。Alt 可临时跳过吸附。
4. 编排上行、下行或转调乐句时，为不同乐句使用各自的音型。重复引用同一个音型的编排片段共享该音型的网格。可用「此音型改用工程网格」恢复继承。

音型网格控制卷帘网格与编辑吸附。已有音符保留已储存的音高，MIDI 键位继续使用工程级 KBM。启用音型网格的 `.cwv` 工程以格式 50 保存各音型的主音、音阶和 EDO 分割数。在对应范围导出 `.scl` 可复用音程，完整网格仍由工程文件保存。

## 印度 Thaat

图片中的十种Thaat：Bilawal、Kalyan、Khamaj、Bhairav、Kafi、Asavari、Bhairavi、Poorvi、Marwa、Todi。采用12-EDO七音级骨架，根Hz即Sa；Thaat不等于Raga，未指定统一22-shruti、装饰音或升降行规则。可用自定义Scala配置特定演奏体系。参考：[Swar Sudha Trust](https://swarsudhatrust.org/Thaats.html)。

## 土耳其 Makam

Cargah步数来自用户图：0/9/18/22/31/40/49/53；音分=step×1200/53，不使用图中取整204/408等值。其他5项Rast/Huseyni/Ussak/Hicaz/Nihavend是明确标注的静态53等分编辑近似；尚未逐项验证AEU原始比例及seyir，不称为完整AEU实现。参考：[ITU课程：传统调律体系与演奏实践](https://ninova.itu.edu.tr/en/courses/faculty-of-science-and-letters/38075/itb-236/)。

## 行为与测试

律制菜单按类别分组。选择变体或新预设保留所选范围内的主音。更换工程级音阶会清除旧 KBM。预设名称和音程写入已有的 Scala 调律字段，音符内容原样保存，网格编辑可撤销。

自动回归遍历37项，检查音程递增/八度周期、根音吸附、工程保存重开及音符数据不变；单独验证中庸全音纯5/4大三度、Rast350cent、Cargah9/53八度。

## 律制音级表与实际菜单回归（2026-10-10）

- 律制窗口显示根音Hz、预设模型说明和虚拟化音级表：0主音、原比例/音分token、计算音分和实际Hz，包含周期音。
- KBM启用时Hz列显示“—”，说明键盘频率由KBM决定；不展示错误的未映射根音派生频率。原有Scala/KBM导入继续保留。
- 补齐历史预设说明的中英文文本；世界模型近似说明从悬浮提示改为常驻文字。
- 扩展现有KBM GUI回归：真实点击历史菜单与Werckmeister III，验证音符不变、不携带旧KBM、Undo/Redo和工程保存；实际截图 docs/tuning-inspector-preview.png。

