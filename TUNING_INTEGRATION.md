# 音律标记与音阶构建审计

## 原有实现和边界

| 范围 | 审计结论 | 实现位置（相对 src） |
| --- | --- | --- |
| 17 种构建方法、9 种纯律生成模式 | 已实现。按原字段顺序保存输入 | core/ScaleBuilder.cpp、core/JustScaleGenerator.cpp、ui/TuningBuildControls.cpp |
| 固定比例、历史律制、素数限制、Workshop 预设 | 已实现。继续使用原预设来源 | core/TuningPresets.h、core/WorkshopPresets.cpp |
| 周期和等分、Scala、AnaMark、SonicWeave、KBM | 已有基础。等分周期、严格编辑校验和非八度投影需贯通 | core/Tuning.cpp、core/ExternalTuning.cpp、core/KeyboardRows.cpp |
| 自动记谱、音名、背景、音符色、外观预设 | 已有算法和标记 UI。工程及音型缺统一编辑和保存入口 | core/ScaleAppearance.h、core/FrameworkNotation.cpp、ui/TimelineMarkers.cpp、ui/PianoRoll.cpp、project/ProjectIO.cpp |
| Wart、Val、Monzo | 已有质因数和映射基础。SonicWeave 支持分数指数、Hz 和音分项，不能无损压成整数向量。通用整数音程运算缺接口和展示 | core/WartNotation.cpp、core/TuningRatio.h、core/JustScaleGenerator.cpp、core/ExternalTuning.cpp |
| Comma、Regular Temperament | 有历史逗号分配和有限预设 UI。预设可显示逗号，未提供任意核空间和多逗号基求解 | core/ScaleBuilder.cpp、ui/TuningBuildControls.cpp |
| 精确音高、音高关联 | 已有来源信息。实际频率由 Pitch::hz、binding 和 value 决定。exactRatio 可能为空，音高编辑后会失效 | core/Model.cpp、core/PitchLinks.cpp |
| 实时自适应纯律、音差泵时间分析 | 尚未实现。不能从一个固定音阶或单个和弦推断整段调律轨迹 | core/PitchLinks.cpp、analysis/MicrotonalChords.cpp |

## 统一分层

1. 音阶数学层负责原始比例、音分、等分、生成器及映射。按 [Period](https://en.xen.wiki/w/Period) 和 [Equave](https://en.xen.wiki/w/Equave) 区别重复与等价。这里选用相同的音程，物理[八度](https://en.xen.wiki/w/Octave)始终为 2/1。KBM 的 formal octave 计音级数。等分用周期音分除以份数，固定音阶的 Scala 末项是边界。手工改边界时不折叠现有音级。
2. Equal、CPS、MOS、Lattice、Concordance shell、SV3、Fokker block 复用 Equave，Rank-2、Historical、Generator sequence 复用 Period。多段生成的 Number of periods 是数量，输出按生成的完整音列循环。Euler-Fokker 使用整数等价音程。严格纯律生成器需要精确比例。分音列、反向分音列、和弦枚举和步长堆叠依据输出结构解释末项。Regular 和 Ringer 保留原有八度约束。
3. 外观层复用 ScaleAppearance。显式音符色优先于音级覆盖，音级覆盖优先于自动颜色，最后使用主题。背景与音符分别开关。音级命名优先使用自定义名称。标记在其作用区间接管外观，独立音型使用自己的配置，其余使用工程配置。参考 [Color notation](https://en.xen.wiki/w/Color_notation) 和 [Ups and downs](https://en.xen.wiki/w/Ups_and_downs_notation)。
4. 在给定质数基底上，[Monzo](https://en.xen.wiki/w/Monzo) 的向量加减对应比例乘除。[Val](https://en.xen.wiki/w/Val) 与向量点积给出映射步数。映到零表示该映射消去该音程。单行检验不能推导任意[规则律制](https://en.xen.wiki/w/Regular_temperament)的完整逗号基。多行映射必须逐行检验，求完整整数核还需要基约化、秩与饱和性验证。
5. 实时层继续由音符和显式 PitchLinks 控制。[Adaptive JI](https://en.xen.wiki/w/Adaptive_just_intonation) 需要跟踪持续音、根音候选和声部衔接，求解时尊重显式关联、固定音及可用的弯音范围，播放时平滑过渡。应先离线回放和声序列，核对延音、重复和弦、暂停及回跳，再考虑实时接入。
6. [Comma pump](https://en.xen.wiki/w/Comma_pump) 分析需要按时间追踪同一声部或公共音的参考中心，累计有向音程并比较名义闭合路径的实际残差。不能把单个近似比例、普通滑音或重复出现的同名音直接判为音差泵。精确链可保留来源和乘积，测量频率只能报告误差与候选。

## 17 种构建方法逐项审计

中文主入口为「音律标记」。常规预设、音阶家族和标记音级表保留。只有点击「预设音阶 → 更多 → 构建音阶」才进入构建器。「高级」初始折叠。表中的“已有高级参数”包括原来与基础项放在一起的输入。分析结果为只读，输入沿用各方法原有字段顺序。所有方法都复用同一份外观编辑器。

| 方法 | 已有基础参数 | 已有高级参数 | 缺失参数或问题 | 本次修改 |
| --- | --- | --- | --- | --- |
| 1. [Equal temperament](https://en.xen.wiki/w/Equal_division) | 等分数 | Equave、指定音级 | 非八度完整等分缺少原生表示 | 保留等分数和周期，显示已选音级数、每步音分。子集仍按固定音级处理 |
| 2. [Rank-2](https://en.xen.wiki/w/Rank-2_temperament) | 生成元、上下链长 | Period、周期数 | 周期大小和数量容易混淆 | 分别编辑，显示生成元音分和链范围 |
| 3. Harmonic series segment | 最低、最高分音 | 每步细分 | 末音默认被当作循环边界 | 新建默认非周期，可显式循环。按分音号匹配，显示正向范围 |
| 4. [Subharmonic series segment](https://en.xen.wiki/w/Subharmonic_series) | 最低、最高分音 | 每步细分 | 倒向编号及末音身份 | 新建默认非周期，可切回周期。按反向分音号匹配并显示范围 |
| 5. Enumerate chord | 和弦比例序列 | 细分、反转音程 | 缺有限集合 | 新建默认有限，可选周期。显示最小、最大相邻音程 |
| 6. Stack steps | 音程列表 | 原来由音程累积决定末项 | 缺有限终点 | 保留周期默认值，允许有限输出。分析相邻音程 |
| 7. [CPS](https://en.xen.wiki/w/Combination_product_set) | 因子、每组数量 | Equave、保留原始同度 | 缺组合与去重结果对照 | 显示组合数表达式及实际音级数 |
| 8. [MOS](https://en.xen.wiki/w/Mathematics_of_MOS) | L、s 的数量及大小 | Brightness、Equave | 缺旋转、方向及生成元分析 | 增加有符号旋转、正反向，显示签名、生成元、步长、Farey 边界与连分数，区分退化情况 |
| 9. Historical temperament | 纯生成元、音差、每步分数、上下链长 | Period、逐步音差分配 | 缺分配效果汇总 | 显示调窄或调宽后的生成元范围和累计偏移 |
| 10. [Euler-Fokker genus](https://en.xen.wiki/w/Euler-Fokker_genus) | 引导音、根音 | 整数 Equave | 缺生成结果统计 | 保留整数条件，显示输入及去重后的音级数 |
| 11. [Parallelotope / Lattice](https://en.xen.wiki/w/Lattice) | 生成元列表、正负方向数量 | Equave | 缺维数信息 | 显示维数及输出规模 |
| 12. [Generator sequence](https://en.xen.wiki/w/Generator_sequence) | 生成元序列、规模 | Period、周期数 | 缺单周期步数 | 复用整除校验，显示每周期步数 |
| 13. Concordance shell | 分音下界、排他上界、等分数 | 容差、对齐 Equave、精确分音、自由对齐 | 精确输出误把最高音当作边界 | 仅精确输出可选有限或周期。有限输出按分音号识别，显示选中数与候选数 |
| 14. Strict Variety 3 | 步型词、L/M/s 权重 | Equave、精确三种音程 | 精确输入和归一化周期可能冲突 | 选精确音程时由累积值决定周期，隐藏重复输入。显示三种步数，保留原有变体校验 |
| 15. [Fokker block](https://en.xen.wiki/w/Fokker_block) | 音阶大小、MOS 因子及亮度 | Equave | 缺因子统计 | 展示因子数与输出规模，沿用现有构造 |
| 16. [Regular temperament](https://en.xen.wiki/w/Regular_temperament) | 预设、五度链长、适用时的三度链长 | 五度及三度生成元调整、预设音差 | 原来未计算输入比例的映射 | 按秩显示预设基底、映射行及音差映射结果，提供临时比例分析。预设约束重复音程 |
| 17. Custom JI generator | 9 种模式，按模式显示音级数、质数限制、子群、比例、起始分音、反向数量 | 精确 Period、参考频率、Val、搜索界限、复杂度、误差、必含音程、固定分母、成对权重 | 分音模式缺非周期身份，各模式参数适用性不同 | 复用 justGeneratorFields 与 generateJustScale。按模式过滤，分音模式支持非周期，分析实际质数限制 |

纯律生成器保留 Free、Prime Limit、Custom Subgroup、[NEJI](https://en.xen.wiki/w/NEJI)、[Detempering](https://en.xen.wiki/w/Detempering)、Pythagorean、Harmonic Series、Ringer 和 Optimized。NEJI 指定分母时收起无效的搜索控件。Ringer 与 Detempering 使用各自已有的 Val。没有向静态生成器加入实时调律选项。

## 理论核对与实现范围

- [Scale](https://en.xen.wiki/w/Scale) 区分重复音阶和非周期的泛音列。软件仅物化用户所选的有限范围。分音号、身份编码、默认选项和旧数据迁移属于本项目的实现约定。
- [11/9](https://en.xen.wiki/w/11/9) 约 347.408 音分，7 等分约 49.630 音分。以 C = 1200 log₂(P) 换算。P 必须严格大于 1。工程上网格至少 1 音分，精确整数比使用 64 位分子、分母。音分模式的比值仅是近似数。超出浮点范围会报错。
- [Mathematics of MOS](https://en.xen.wiki/w/Mathematics_of_MOS) 给出相邻 Farey 分数的行列式和步数关系。默认 5L 2s 的亮向生成元为周期的 7/12，边界是 1/2 和 3/5，反向边界是 2/5 和 1/2。连分数显示有限项。
- [Marvel](https://en.xen.wiki/w/Marvel) 的七限音差为 225/224。[Meantone](https://en.xen.wiki/w/Meantone) 的 2.3.5.7 情形包含 81/80 与 126/125。对各映射行做点积验证。该分析按预设的质数基底工作，不外推未覆盖的质数。比例探针不改变音阶，不作为构建参数保存。
- 关于 [Fokker block](https://en.xen.wiki/w/Fokker_block) 等条目，链接供对照术语和数学背景。保留 Centweave 原有构造，未验证原有算法能覆盖文献中的全部形式。Concordance shell 未找到可直接核对的同名条目，继续使用项目原有对齐算法。

## 数据、显示与兼容性

- `src/core/Model.h` 第 216 行起保留 TuningScale。ScaleStructure 区分周期、非周期与有限集合。等分网格通过 equalPeriod 记录自定义周期，空值仍为 2/1。周期 Scala 和纯律使用 intervals.back()。其他结构没有重复边界。构建器的输入记录用于复现编辑状态，播放和吸附直接读取构建结果。
- `src/core/Tuning.cpp` 中 parseScalePeriod、withScalePeriod、TuningSnapGrid 处理输入、校验、重复和吸附。周期网格严格编辑时，内部音级从隐含的 0 开始递增并小于边界。有限、非周期网格按实际频率排列，吸附到最近端点。背景分界取相邻频率的几何平均数，最外侧沿相邻间距再延伸半格，之后停止着色。没有为末音添加虚构的下一周期。
- `src/core/ScaleBuilder.cpp` 的 buildScale、scaleBuildAnalysis、analyzeMos、analyzeMapping 分开处理生成和只读分析。以周期音级 ID 匹配循环外观。非周期 pitchIds 持久化，分音使用正整数编号，其他音高用规范化相对音程生成负整数标识。冲突会拒绝构建。插入行不依赖旧行号，更换相对基准或改写音程时 ID 可能变化。键盘映射仍沿用 MIDI 键号。
- `src/ui/TuningBuildControls.cpp` 第 351 行在未打开构建器时直接结束。高级、预览及临时分析均不进入普通设置。restoreScaleBuildControls 按尾部补齐旧参数，原有分音、和弦等旧配方按周期还原，避免重开时擅自改变末音。普通预设没有新增入口。
- `src/ui/TimelineMarkers.cpp` 的 scaleAppearanceFields 复用同一张音级表、外观预设和导入导出流程。工程和音型使用 StoredScaleAppearance 持有不可变的现有 ScaleAppearance，标记继续使用自身的 appearance。只在匹配的音级和分音身份间保留覆盖。修改当前网格外观保留原构建来源和吸附策略，音符本身的 16 色仍有最高优先级。精确比例的非周期集合支持自动 Color Notation，超出音高范围不重复着色。
- `src/project/ProjectIO.cpp` 的 saveScaleSettings、readScaleSettings、requiresScaleSettingsVersion 集中处理持久化。需要新增元数据时写入格式 93。无结构字段的旧网格按周期处理。外观预设继续读取旧格式，有限与周期布局不能错配。格式 93 需要支持它的新版程序。有限集合不支持以循环 Scala 或 KBM 导出，需明确选择周期结构后再使用相关工具。
- `src/core/TuningMonzo.h` 基于 TuningRatio 的因数遍历实现整数 Monzo 加减、倒数、与精确比例互转、质数坐标投影和 Val 点积。沿用质数上限 8191，结果溢出或基底不完整时返回无结果。未加入任意复合子群变基、任意多逗号的整数核求解和实时自适应调律。

## 本批文件

| 范围 | 文件 |
| --- | --- |
| 数学、模型与构建 | `src/core/Model.h`、`Model.cpp`、`Tuning.cpp`、`TuningRatio.h`、`TuningMonzo.h`（新增）、`ScaleBuilder.h`、`ScaleBuilder.cpp`、`JustScaleGenerator.h`、`JustScaleGenerator.cpp`、`TuningPresets.h`、`CustomMarkerScale.h` |
| 记谱、显示和音高工具 | `src/core/FrameworkNotation.cpp`、`KeyboardRows.cpp`、`ScaleAppearance.h`、`PianoNoteTools.cpp`、`src/analysis/MicrotonalChords.cpp` |
| 工程读写 | `src/project/ProjectIO.cpp` |
| 界面 | `src/ui/AppShell.h`、`Workspace.cpp`、`PianoRoll.cpp`、`RollKeyboard.cpp`、`ScorePreview.cpp`、`TimelineMarkers.cpp`、`TuningBuildControls.h`、`TuningBuildControls.cpp`、`TuningControls.h`、`TuningImport.cpp`、`TuningPanel.cpp` |
| 翻译 | `src/core/Localization.cpp`、`resources/language-packs/ja.json` |
| 测试和记录 | `src/app/UiTests.cpp`、`tests/FrameworkNotationTests.cpp`、`tests/ChordVoicingTests.cpp`、`tests/ResponsivePanelsUiCase.h`、`tests/TestMain.cpp`、`TUNING_INTEGRATION.md`（新增） |

保留工作区原有改动。既有的 `src/core/PitchLinks.cpp`、`src/ui/AppShell.cpp`、`tests/PitchLinkTests.cpp` 差异不计入本批。

## 2026-12-12 本地验证

| 范围 | 结果和证据 |
| --- | --- |
| Windows Release | 使用原 windows-release 预设和项目已有工具链完整构建成功。CentweaveRuntime 已安装至 bin。Release 和 bin 下的程序 SHA-256 相同，日语外部语言包与源码资源一致。编译仍有同名变量遮蔽、数值转换等警告 |
| 相关 CTest | 24/24 通过。见 `build/logs/period-ctest-finalreview.log`，覆盖 framework_notation、工程读写、MIDI 音高导入、和弦、音高关联、钢琴卷帘及调律界面等 |
| 定向 TestMain | 8/8 通过。见 `build/logs/period-eight-1.log` 至 `period-eight-8.log`。包含 Scala、KBM、非八度正式步数、SF2 与历史及世界音阶。按当前清单将过期的 37 个预设断言改为 52 并检查名称唯一，未改动预设目录 |
| UI 回归 | 运行内建 `--ui-test tuning-workshop`，中英文均通过。直接用 bin 版本在同一配置下连续两次运行中文通过，英文通过。另跑中文版 piano-note-tools 通过。测试中使用模拟点击、键盘输入和指定草稿状态逐项检查，非人工逐菜单操作 |
| UI 核对项 | 17 种方法默认输入与展开后的分析，64 个 Workshop 预设，5 个规则律制预设，普通菜单隐藏高级，周期输入错误及撤销重做，外观单改不改变工程或音型的调律设置，标记重开。截图在 `build/windows-ninja/test-output/period-bin-zh/` 下的 ordinary-preset.png 和 advanced-1.png 至 advanced-17.png |
| 重跑稳定性 | 旧测试会在输出目录保存双音名偏好，导致下次把截断的窄键标签与完整单音名比较。两份测试数据仅改变 bothNames 即复现差异。单音名场景现在显式设置单音名，后续双音名持久化断言仍执行 |
| 项目范围 CTest | 一次整合过程中的项目用例 1–536 共通过 397 项，失败 139 项。详见 `build/logs/period-project-suite.log`。未执行与应用分开的 40 个 FluidSynth 上游用例。最后的外观、翻译及测试隔离修订后只复跑相关测试，未重跑整套 536 项 |
| 未通过项 | 涉及插件路由、实时音频、MIDI、SF2、布局等。之前的 bin 在 28 个界面对照场景同样失败，见 `period-priorPeriod-comparison.log` 和 `period-priorExtra-comparison.log`。无法据此把所有失败归为历史问题 |
| 额外复测 | midi_master_expression_data、unified_sysex_playback、midi_note_plan_update、midi_held_pitch 单独复跑仍失败，见 `build/logs/period-ctest-followup.log`。后续宜在相同环境对照原始版本，先定位持音重新定音和延迟编辑的播放计划判定。没有改动播放线程和插件调度来绕过断言 |

最终程序 SHA-256 为 `6C858263014CE51CC8EACF9177F726CDF17C66B5AFC237CAF3A4B6E4D97D373C`。日志、截图和程序均为本地构建产物。
