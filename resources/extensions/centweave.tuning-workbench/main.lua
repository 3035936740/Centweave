-- Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
local ui, project, tr = cwv.ui, cwv.project, cwv.localize
local ratios = {1, 16/15, 9/8, 6/5, 5/4, 4/3, 45/32, 3/2, 8/5, 5/3, 9/5, 15/8}
local modes = {"12-EDO", "5-limit just", "Manual cents"}
local mode, anchorId, selectionKey, page = 1, nil, nil, 1
local include, desired = {}, {}
local message, messageBad = nil, false

local function cents(a, b) return 1200 * (math.log(a, 2) - math.log(b, 2)) end

local function targetInterval(interval, noteId)
    if mode == 3 then
        local text = desired[noteId]
        if not text or text == "" then return interval end
        local number = tonumber(text)
        if number and number >= -14400 and number <= 14400 then return number end
        return nil
    end
    local step = math.floor(interval / 100 + .5)
    if mode == 1 then return step * 100 end
    return 1200 * (math.floor(step / 12) + math.log(ratios[step % 12 + 1], 2))
end

cwv.on("ready", function()
    local prefs = cwv.storage.read()
    if type(prefs) == "table" and modes[prefs.mode] then mode = prefs.mode end
end)
cwv.on("project.new", function() selectionKey = nil end)
cwv.on("project.opened", function() selectionKey = nil end)

cwv.command("open", "Tuning Workbench", "tools", function() cwv.show("workbench") end, "tuning")
cwv.command("save-mode", "Save comparison mode", "", function()
    cwv.storage.write({mode = mode})
end)
cwv.command("apply", "Apply tuning comparison", "", function(batch)
    local ok, error = pcall(project.retune, batch)
    messageBad = not ok
    message = ok and tr("Tuning applied. Ctrl+Z restores the notes.") or tr(error)
end)

local function tint(color, opacity)
    return (math.floor(opacity * 255 + .5) << 24) | (color & 0xffffff)
end

local function correctionText(delta)
    if not delta then return "—" end
    local magnitude = math.abs(delta)
    if magnitude < .0005 then return "0.00" end
    return string.format(magnitude < .005 and "%+.3f" or "%+.2f", delta)
end

cwv.panel("workbench", "Tuning Workbench", function(w, h)
    if w < 338 or h < 205 then
        ui.label(tr("Enlarge the window to see the comparison."), 12, 10, w - 24, 24)
        return
    end

    local snapshot = project.selected_notes()
    local notes, ids = snapshot.notes, {}
    for i, note in ipairs(notes) do ids[i] = note.id end
    table.sort(ids)
    local key = snapshot.pattern .. "/" .. snapshot.channel .. "/" .. table.concat(ids, ",")
    if key ~= selectionKey then
        selectionKey, anchorId, page = key, nil, 1
        include, desired, message = {}, {}, nil
    end

    local x, width = 12, w - 24
    local accent, border, dim = ui.color("accent"), ui.color("border"), ui.color("dim")
    local text, bright = ui.color("text"), ui.color("bright")
    local surface = tint(text, .04)
    local divider = tint(border, .42)
    local active = tint(accent, .13)
    local wide = width >= 448

    ui.fill(x, 9, width, 32, surface, 5)
    local tabW = (width - 6) / 3
    for i, name in ipairs(modes) do
        local left = x + 3 + (i - 1) * tabW
        if mode == i then
            ui.fill(left, 12, tabW, 26, active, 4)
            ui.fill(left + tabW / 2 - 12, 36, 24, 2, accent, 1)
        end
        if ui.button("mode-" .. i, tr(name), left, 12, tabW, 26, true, "flat") and mode ~= i then
            mode, message = i, nil
            cwv.run("save-mode")
        end
    end

    if #notes == 0 then
        ui.fill(x, 51, width, h - 63, surface, 5)
        ui.label(tr("Select notes in the piano roll."), x + 10, 51, width - 20, h - 63, dim, 13, "center")
        return
    end

    table.sort(notes, function(a, b)
        if a.hz ~= b.hz then return a.hz < b.hz end
        if a.beat ~= b.beat then return a.beat < b.beat end
        return a.id < b.id
    end)
    local anchor = notes[1]
    for _, note in ipairs(notes) do
        if note.id == anchorId then anchor = note break end
    end
    ui.fill(x, 49, width, 35, surface, 5)
    ui.fill(x, 56, 3, 21, accent, 1)
    ui.label(tr("Tuning anchor"), x + 12, 49, 92, 35, dim, 12)
    ui.fill(x + 105, 56, 44, 21, active, 4)
    ui.label(anchor.name, x + 105, 56, 44, 21, bright, 13, "center")
    ui.label(string.format("%.3f Hz", anchor.hz), x + 159, 49, 94, 35, text, 13)
    if wide then
        ui.label(tr("Click a note name to change the anchor."), x + 258, 49, width - 270, 35, dim, 11, "right")
    end

    local tableY, headerH, rowH = 92, 25, 28
    local footer = h - 45
    local perPage = math.max(1, math.floor((footer - 8 - tableY - headerH) / rowH))
    local pages = math.ceil(#notes / perPage)
    page = math.min(page, pages)
    local pageWidth, arrowWidth = 100, 26
    local pageX = math.floor((w - pageWidth) / 2)
    ui.line(x, footer - 4, w - x, footer - 4, divider)
    ui.fill(pageX, footer, pageWidth, 23, surface, 4)
    if ui.button("prev", "‹", pageX, footer, arrowWidth, 23, page > 1, "flat") then page = page - 1 end
    if ui.button("next", "›", pageX + pageWidth - arrowWidth, footer, arrowWidth, 23, page < pages, "flat") then
        page = page + 1
    end
    ui.label(string.format("%d / %d", page, pages), pageX + arrowWidth, footer, pageWidth - 2 * arrowWidth, 23,
        text, 12, "center")
    ui.label(string.format(tr("%d selected"), snapshot.count), x, footer, pageX - x - 6, 23, dim, 11)

    local first, last = (page - 1) * perPage + 1, math.min(page * perPage, #notes)
    local tableH = headerH + (last - first + 1) * rowH
    local noteX, noteW = x + 30, wide and 104 or 78
    local col = (width - 30 - noteW) / (wide and 3 or 2)
    local pitchX = noteX + noteW
    local valueX = pitchX + col
    local diffX = wide and valueX + col or valueX
    local function valueLabel(value, px, y, lineH, color, size)
        ui.label(value, px, y, col - 12, lineH, color, size, "right")
    end

    ui.fill(x, tableY, width, tableH, ui.color("field"), 5)
    ui.fill(x + 1, tableY + 1, width - 2, headerH - 1, surface, 4)
    if ui.stroke then ui.stroke(x, tableY, width, tableH, divider, 5) end
    ui.label(tr("Note"), noteX, tableY, noteW - 8, headerH, dim, 12, "center")
    valueLabel(tr(mode == 3 and "Target ct" or "Current Hz"), pitchX, tableY, headerH, dim, 12)
    if wide then valueLabel(tr(mode == 3 and "Current Hz" or "Target Hz"), valueX, tableY, headerH, dim, 12) end
    valueLabel(tr("Change ct"), diffX, tableY, headerH, dim, 12)

    local invalid, batch = false, {}
    for i, note in ipairs(notes) do
        local interval = cents(note.hz, anchor.hz)
        local isAnchor = note.id == anchor.id
        local target = isAnchor and 0 or targetInterval(interval, note.id)
        local checked = not isAnchor and include[note.id] ~= false
        if i >= first and i <= last then
            local row = tableY + headerH + (i - first) * rowH
            ui.line(x + 1, row, w - x - 1, row, divider)
            if not isAnchor then
                local new, changed = ui.checkbox("use-" .. note.id, "", x + 9, row, 21, rowH, checked)
                if changed then include[note.id], checked = new, new end
            end
            if isAnchor then ui.fill(noteX + 2, row + 4, noteW - 12, rowH - 8, active, 4) end
            if ui.button("anchor-" .. note.id, note.name, noteX + 2, row + 4, noteW - 12, rowH - 8, true, "flat") and not isAnchor then
                anchorId, message = note.id, nil
                ui.redraw(1 / 120)
            end
            if mode == 3 and not isAnchor then
                local fieldW = math.min(92, col - 14)
                local value, changed = ui.text_field("cents-" .. note.id, pitchX + col - fieldW - 12, row + 4, fieldW, rowH - 8,
                    desired[note.id] or string.format("%.3f", interval))
                if changed then
                    desired[note.id] = value
                    target = targetInterval(interval, note.id)
                end
            else
                valueLabel(string.format(mode == 3 and "%.2f" or "%.3f", mode == 3 and 0 or note.hz),
                    pitchX, row, rowH, text, 13)
            end
            if wide then
                local hz = (mode == 3 or isAnchor) and note.hz or (target and anchor.hz * 2 ^ (target / 1200))
                valueLabel(hz and string.format("%.3f", hz) or "—", valueX, row, rowH, text, 13)
            end
            local delta = target and target - interval
            if delta and math.abs(delta) >= .0005 then
                local badgeW = math.min(72, col - 12)
                ui.fill(diffX + col - badgeW - 8, row + 4, badgeW, rowH - 8, active, 4)
            end
            valueLabel(correctionText(delta), diffX, row, rowH, not delta and ui.color("red") or
                (math.abs(delta) >= .0005 and bright or dim), 13)
        end
        if checked then
            if not target then invalid = true
            elseif math.abs(target - interval) >= .0005 then
                batch[#batch + 1] = {id = note.id, from = note.hz, to = anchor.hz * 2 ^ (target / 1200)}
            end
        end
    end

    local total = #batch
    local canApply = total > 0 and not invalid
    local applyW = wide and 122 or 88
    local title = tr("Apply") .. (total > 0 and " (" .. total .. ")" or "")
    if ui.button("apply", title, w - x - applyW, footer, applyW, 23, canApply, canApply and "accent" or "normal") then
        batch[#batch + 1] = {id = anchor.id, from = anchor.hz, to = anchor.hz}
        cwv.run("apply", {pattern = snapshot.pattern, channel = snapshot.channel, notes = batch})
    end
    local hint = invalid and tr("Enter a target from -14400 to 14400 cents.") or message or
        (#notes < snapshot.count and tr("Showing up to 512 selected notes.")) or
        (not wide and tr("Click a note name to change the anchor."))
    if hint then
        ui.label(hint, x, footer + 23, width, 20,
            (invalid or message and messageBad) and ui.color("red") or dim, 11)
    end
end, 610, 290, "tuning")
