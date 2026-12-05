# 工作站扩展 · Workspace Extensions

从 **基础设置 → 工作站扩展 → 添加扩展包** 选择 ZIP、RAR 或 7z。CWV 在后台解压并校验清单，随后把安装好的扩展加入加载队列。Lua 入口和 `ready` 回调全部完成后，扩展的菜单、窗口和事件才开始生效。**打开扩展目录** 会定位到当前用户数据目录下的 `extensions`。每个已安装的扩展占用 `extensions/<id>/`，其中直接存放清单、脚本和资源。可在这里修改脚本，然后点 **重新加载扩展**。

管理页支持单独启用、停用和删除。停用与删除状态会跨启动保留。确认删除后，手动安装的扩展会清理其程序目录，随程序附带的官方扩展可从 **恢复官方扩展** 重新加入。专属设置保存在 `extension-state/<id>/`，供重装或恢复时使用。运行 `Centweave --no-extensions` 可以在本次启动暂停执行所有扩展，仍可进入管理页删除有问题的包。`--user-data-dir` 可指定独立的用户数据目录。

Lua 入口或回调抛出未处理的错误时，CWV 会停用扩展并在管理页标记崩溃。若 CWV 在扩展执行期间意外退出，下次启动会根据上次的执行记录停用该扩展。崩溃日志保存在用户数据目录的 `logs/extension-*.log`，可从扩展管理页定位。日志会标注扩展 ID、当时的执行阶段、回调及错误；意外退出的日志记录最后的执行现场。修复后勾选 **启用扩展** 即可重试，已有日志会继续保留。

Windows 可运行 `Centweave.exe --console` 查看宿主输出。扩展的 Lua 环境中暂未开放 `print` 和 `warn`。调试扩展时可用 `cwv.storage.write()` 保存状态，未捕获的错误可从管理页打开日志查看。

## 包格式

压缩包根目录可以直接包含下列文件，也可在外面套一层目录。清单和 Lua 源码使用 UTF-8。将下面的两个文件压缩到同一个包，就是一个可以从「工具」打开的节拍与电平面板。

**extension.json**

```json
{
  "type": "centweave.workspace-extension",
  "apiVersion": 1,
  "id": "studio.beat-monitor",
  "name": "节拍与电平",
  "version": "1.0.0",
  "entry": "main.lua"
}
```

`type`、`apiVersion`、`id`、`name`、`version` 和 `entry` 必填。`id` 使用小写 ASCII 字母、数字、点、连字符或下划线，最长 80 字符，安装后作为目录名。`entry` 是包内的相对路径。可选 `dependencies` 为其他扩展的 ID 数组，CWV 按依赖顺序加载。依赖不可用时，扩展会等待。同一 ID 已安装时会拒绝重复安装。包格式或清单校验失败时会显示原因并清理临时文件。包和展开后的文件总量各限 128 MiB，单文件 32 MiB，最多 4096 项。使用单卷、未加密的压缩包。

**main.lua**

```lua
local ui = cwv.ui

cwv.command("open", "节拍与电平", "tools", function()
    cwv.show("monitor")
end)

cwv.command("toggle", "播放 / 暂停", "", function()
    local playing = cwv.context().playing
    cwv.action(playing and "transport.pause" or "transport.play")
end)

cwv.panel("monitor", "节拍与电平", function(w, h)
    local state = cwv.context()
    local title = string.format("%s   %.2f BPM   ·   %.2f 拍",
        state.mode:upper(), state.bpm, state.beat)
    ui.label(title, 8, 6, w - 16, 24)
    local width = math.max(0, w - 16)
    ui.fill(8, 40, width, 8, ui.color("field"))
    ui.fill(8, 40, width * math.min(1, cwv.meter(0)), 8, ui.color("meter"))
    if ui.button("play", "播放 / 暂停", 8, 62, 116, 26) then
        cwv.run("toggle")
    end
    ui.redraw(0.05)
end, 320, 150)
```

## 扩展依赖与事件

例如 `studio.meter-view` 需要 `studio.meter-core`，就在前者的 `extension.json` 中加入 `"dependencies": ["studio.meter-core"]`。核心扩展完成初始化后，界面扩展才开始加载。依赖缺失、禁用、崩溃或形成循环时，受影响的扩展会等待。先安装并启用依赖，即可继续加载。

跨包调用可用带扩展 ID 的事件。把下面的监听分别写进两个包的 Lua 入口。

```lua
-- studio.meter-core/main.lua
cwv.on("extension.studio.meter-view.request", function(data)
    cwv.emit("reply", { token = data.token, peak = cwv.meter(0) })
end)
```

```lua
-- studio.meter-view/main.lua
cwv.on("extension.studio.meter-core.reply", function(data)
    cwv.storage.write(data)
end)
cwv.on("ready", function()
    cwv.emit("request", { token = 1 })
end)
```

`dependencies` 按扩展 ID 匹配。扩展之间各自拥有 Lua 环境，`require()` 读取本包模块，跨包共享数据时可通过事件传递 Lua 表。

## Lua API v1

发行版附带 [调律对照台](../resources/extensions/centweave.tuning-workbench/main.lua)。它是一份完整的官方 Lua 扩展。选择卷帘音符后从「工具」打开，设置基准音、比较方式和要调整的音符，再一次提交。

入口执行时注册面板、命令和事件。每个扩展拥有独立的 Lua 5.4 环境；`require("lib.notes")` 从包内加载 `lib/notes.lua`。运行时可用 `cwv.id`、`cwv.api_version`、`cwv.new_id()` 和 `cwv.asset("relative/path")`。`cwv.storage.write(value)` 与 `cwv.storage.read()` 保存和读取本扩展的 JSON 设置，首次读取返回 `nil`。

| 接口 | 用法 |
| --- | --- |
| `cwv.command(id, title, menu, callback[, icon])` | 在菜单加入命令，可指定图标。顶栏菜单 ID 包括 `file`、`edit`、`add`、`view`、`options`、`tools`、`help`。自动测量高度的原生右键菜单也使用自己的弹出菜单 ID。空字符串注册仅供脚本调用的命令。 |
| `cwv.run(id, payload)` | 将本扩展的命令排队，回调收到可选的 JSON 兼容数据。 |
| `cwv.panel(id, title, draw, width, height[, icon])` | 注册可移动窗口，可指定标题栏图标。`cwv.show(id)` 打开并将窗口带到前面，再调用一次会把已打开的窗口带到前面。`cwv.show(id, false)` 关闭窗口。 |
| `cwv.surface(id, "overlay" / "replace", draw)` | 叠加绘制或替换内置窗口内容。常用 ID 有 `playlist`、`rack`、`roll`、`mixer`、`builtin-effects`、`app.menu`、`app.toolbar`、`app.browser`、`app.desktop`、`app.status`。`"*"` 可注册叠加；模态弹框支持叠加。基础设置保留管理入口。 |
| `cwv.layout(surface, control, options)` | 调整原生控件的位置、尺寸和可见性。支持 `dx`、`dy`、`width`、`height`、`visible`。例如 `cwv.layout("app.toolbar", "play", {dy=2, height=28})` 同时更新播放按钮的绘制和点击区域。按表单中使用的 key 匹配，部分旧表单以本地化标签为 key。 |
| `cwv.on(event, callback)` | 可订阅 `ready`、`project.new`、`project.opened`、`project.changed`、`project.saved`、`transport.changed` 与 `midi.input`。MIDI 短消息提供 `status`、`data1`、`data2`、`timestamp_ns`。 |
| `cwv.emit(name, payload)` | 向其他已加载扩展发送 `extension.<id>.<name>` 事件。 |
| `cwv.context()` | 获取当前播放模式、播放和暂停状态、拍位、BPM、循环开关、当前 Pattern 与通道 ID、选中的音符 ID、语言与主题。字段分别是 `mode`、`playing`、`paused`、`beat`、`bpm`、`loop`、`pattern_id`、`channel_id`、`selected_notes`、`locale`、`theme`。 |
| `cwv.meter(bus)` | 读取混音总线的线性峰值。主输出为 0，插槽从 1 起算。 |
| `cwv.action(name, value)` | 调用原生操作。支持 `transport.play/pause/stop`、`transport.seek`（拍位）、`transport.mode`（`"pattern"` 或 `"song"`）、`history.undo/redo`、`select.channel/pattern`（稳定 ID）、`view.playlist/roll/rack/mixer/settings`。 |
| `cwv.project.get(pointer)` | 按 JSON Pointer 读取工程的一个字段或子树，省略参数可读取完整快照。 |
| `cwv.project.patch(operations)` | 用一组 `add`、`remove`、`replace`、`test` 更新工程。修改先在独立副本上应用，通过 CWV 工程校验后一次提交，可用 Ctrl+Z 撤销。 |
| `cwv.project.selected_notes()` | 读取当前卷帘的选择，返回 `pattern`、`channel`、选区总数 `count` 和最多 512 条 `notes`。音符条目包含 `id`、`beat`、`hz` 和 `name`。 |
| `cwv.project.retune({pattern, channel, notes})` | 在命令或事件中，提交一组 `{id, from, to}`。`from` 与 `to` 都是 Hz。应用前会检查选区、音符 ID 和旧频率，一次提交，可用 Ctrl+Z 撤销。 |
| `cwv.localize(english)` | 使用当前界面的语言查找文案，缺失条目回退到传入文本。 |

工程接口覆盖原生文件模型，例如 `/patterns`、`/clips`、`/channels`、`/mixer`、`/automation`、`/markers`、`/tempo`、`/tuning`。JSON Pointer 数组序号从 0 起，返回的 Lua 数组从 1 起。`cwv.array()` 可创建空 JSON 数组，`cwv.null` 表示 JSON 空值。下面的命令将基础速度和第 1 拍的初始速度点一起设为 128 BPM，后面的变速点继续生效。

```lua
cwv.command("tempo-128", "基础速度 128 BPM", "tools", function()
    local operations = {{op = "replace", path = "/bpm", value = 128}}
    local points = cwv.project.get("/tempo")
    if points[1] and points[1].at.n == "0" then
        table.insert(operations, {op = "replace", path = "/tempo/0/bpm", value = 128})
    end
    cwv.project.patch(operations)
end)
```

### 绘制与交互

菜单命令和面板支持 `tuning`、`tempo`、`piano-roll`、`wave`、`spectrum`、`midi`、`gear` 和 `none` 图标。

`draw(width, height, surfaceId)` 的坐标原点在内容区左上角，绘制与命中都使用 CWV 坐标。所有窗口沿用当前主题、字体、窗口层叠和裁剪。颜色为 `0xAARRGGBB`。绘制回调中可使用以下接口。

| 接口 | 返回值或用途 |
| --- | --- |
| `ui.label(text,x,y,w,h[,color,fontSize,align])` | 绘制文字。对齐方式为 `left`、`center` 或 `right`，默认左对齐。 |
| `ui.button(id,title,x,y,w,h[,enabled,style])` | 点击后返回 `true`，可用 `enabled=false` 禁用。样式为 `normal`、`flat` 或 `accent`。 |
| `ui.checkbox(id,title,x,y,w,h,value)` | 返回新值和是否改变。 |
| `ui.slider(id,x,y,w,h,value,min,max)`、`ui.number(id,x,y,w,h,value,min,max[,step])` | 返回新值和是否改变。 |
| `ui.text_field(id,x,y,w,h,text)` | 返回文本和是否改变。 |
| `ui.fill(x,y,w,h,color[,radius])`、`ui.stroke(x,y,w,h,color[,radius])` | 填充矩形或绘制边框。可指定圆角半径。 |
| `ui.gradient(x,y,w,h,top,bottom)`、`ui.line(x1,y1,x2,y2,color)` | 绘制渐变或线条。 |
| `ui.image("assets/panel.png",x,y,w,h)` | 从扩展包加载 PNG，首次读取后缓存。 |
| `ui.region(id,x,y,w,h)` | 返回 `hovered`、`pressed`、`held`、`released`、`clicked`、`right_clicked`、`double_clicked`、`middle_pressed`。 |
| `ui.mouse()`、`ui.redraw(seconds)` | 读取本地鼠标坐标和修饰键位，或申请下一次刷新。 |
| `ui.color(name)` | 获取主题色，名称包括 `text`、`dim`、`accent`、`panel`、`field`、`border`、`note`、`playhead`、`grid`、`selection`、`meter`。 |

工程编辑与播放操作应放在命令或事件回调中。绘制时通过 `cwv.run` 触发这些操作。MIDI 监听和界面脚本运行在控制线程，音频样本处理仍由 CWV 的音频引擎和 CLAP/VST3 插件负责。依赖加载顺序优先，同级按 ID 排序，第一个成功的替换接管窗口内容；叠加按顺序绘制。重新加载会重新读取已启用扩展的磁盘脚本。
