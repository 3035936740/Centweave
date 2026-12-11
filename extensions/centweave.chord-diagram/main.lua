-- Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
local importLink = require("share")
local ui, tr = cwv.ui, cwv.localize
local title = "Import from Nafchanaphata share link"
local hint = "Wheel scrolls pitch. Middle-drag pans. Left-click adds notes. Right-click opens properties."
local settings={hz=0,octaves=true,fifths=false,ripple=false,ratios=true,pitches=false,tuningGuides=true}
local T=require("tuning")
local function persist()
    cwv.storage.write({hz=settings.hz,octaves=settings.octaves,fifths=settings.fifths,
        ratios=settings.ratios,pitches=settings.pitches,tuningGuides=settings.tuningGuides,defaultTuning=settings.defaultTuning})
end
cwv.on("ready",function()
    local saved=cwv.storage.read()
    if type(saved)=="table" then
        settings.hz=type(saved.hz)=="number" and math.max(0,math.min(40000,saved.hz)) or 0
        settings.fifths=saved.fifths==true;settings.octaves=saved.octaves~=false
        settings.ratios=saved.ratios~=false;settings.pitches=saved.pitches==true
        settings.tuningGuides=saved.tuningGuides~=false
        if saved.defaultTuning and pcall(T.grid,saved.defaultTuning) then settings.defaultTuning=saved.defaultTuning end
    end
end)
cwv.on("project.imported",function() settings.hz=0 end)
cwv.command("toggle","Chord diagram","roll.editors",function()
    cwv.action("view.roll.editor",{id=cwv.id,pitchSnap=true})
end)
cwv.command("about","About the chord diagram","roll.editors",function() cwv.show("about") end)
cwv.panel("about","About the chord diagram",function(w)
    ui.label(tr("Shasavistic chord diagrams by LΛMPLIGHT."),12,10,w-24,22)
    ui.label(tr("Workflow inspired by Nafchanaphata by Rtt."),12,36,w-24,22)
    ui.label(tr("Fan-work notice"),12,70,w-24,22,ui.color("accent"))
    ui.label(tr("A Centweave fan work. LΛMPLIGHT and Rtt are credited as the original creators."),12,96,w-24,24)
    ui.web_link(tr("LΛMPLIGHT website"),"https://lamplight0.sakura.ne.jp/a/",12,126,w-24,24)
    ui.web_link(tr("LΛMPLIGHT terms"),"https://lamplight0.sakura.ne.jp/en/a/requests.php?page=2",12,152,w-24,24)
    ui.web_link(tr("Nafchanaphata repository"),"https://github.com/Rtt398/nafchanaphata",12,178,w-24,24)
    ui.label(tr("JI-DAW by Elisamin123456 and contributors"),12,217,w-24,22,ui.color("accent"))
    ui.label(tr("Adapted by BingAlpha: tuning systems, ratio editing and chord presets."),12,242,w-24,22)
    ui.web_link(tr("JI-DAW repository"),"https://github.com/Elisamin123456/JI-DAW",12,269,w-24,24)
    ui.web_link(tr("JI-DAW Noncommercial Fan Community Source License 1.0"),
        "https://github.com/Elisamin123456/JI-DAW/blob/4a85aa6b2a457605a127a30da2a89da7236f4e55/LICENSE",12,295,w-24,24)
    ui.label(tr("The adapted module uses this license. Commercial use requires written permission."),12,320,w-24,18,ui.color("dim"),11)
end,540,365,"piano-roll")
local tuningGrid=require("tuning_panel")(settings,persist)
cwv.surface("roll.editor.canvas","replace",require("editor")(settings,tuningGrid))
local link, message, focus = "", nil, false

local function openImport()
    link, message, focus = "", nil, true
    cwv.show("import-link")
end

cwv.surface("roll.editor.toolbar", "replace", function(w,h,_,state)
    local about=math.min(w*.15,85)
    local ripple=math.min(w*.24,155)
    local guides=math.min(w*.17,108)
    local gx=w-about-ripple-guides
    local tuning=math.min(w*.18,105)
    local tx=gx-tuning
    local width=math.min(tx-4,235)
    if ui.button("import",tr(title),0,0,width,h,true,"flat") then openImport() end
    if tx > width+100 then
        ui.label(tr(settings.editError or hint),width+6,0,tx-width-6,h,ui.color(settings.editError and "red" or "dim"),12)
    end
    if ui.button("tuning",tr("Tuning settings"),tx,0,tuning,h,true,"flat") then cwv.run("tuning-open") end
    if ui.button("about",tr("About"),w-about,0,about,h,true,"flat") then cwv.show("about") end
    settings.ripple=ui.checkbox("ripple",tr("Shift later roots"),gx+guides,0,ripple,h,settings.ripple)
    if ui.button("guides",tr("Guides and labels"),gx,0,guides,h,true,"flat") then ui.open_popup("guides") end
    ui.popup("guides",gx,0,guides,h,285,settings.hz>0 and 202 or 177,false,function(pw)
        local follow,changed=ui.checkbox("follow",tr("Follow project tuning"),0,0,pw,24,settings.hz==0)
        if changed then settings.hz=follow and 0 or state.tonic;persist() end
        local y=24
        if settings.hz>0 then
            ui.label(tr("Reference frequency (Hz)"),0,y,pw-100,24)
            settings.hz,changed=ui.number("ref",pw-97,y,97,24,settings.hz,10,40000,.05,2)
            if changed then persist() end
            y=y+25
        end
        settings.octaves,changed=ui.checkbox("octaves",tr("Octave guides (1D)"),0,y,pw,24,settings.octaves)
        if changed then persist() end
        settings.fifths,changed=ui.checkbox("fifths",tr("Fifth guides (2D)"),0,y+25,pw,24,settings.fifths)
        if changed then persist() end
        settings.tuningGuides,changed=ui.checkbox("tunings",tr("Tuning degree guides"),0,y+50,pw,24,settings.tuningGuides)
        if changed then persist() end
        ui.label(tr("Note labels"),0,y+76,pw,17,ui.color("accent"),11)
        settings.ratios,changed=ui.checkbox("ratios",tr("Interval ratio and cents"),0,y+94,pw,24,settings.ratios)
        if changed then persist() end
        settings.pitches,changed=ui.checkbox("pitches",tr("12-EDO pitch ± cents"),0,y+119,pw,24,settings.pitches)
        if changed then persist() end
    end)
end)

cwv.command("import-link", title, "", function(url)
    local ok, changes = pcall(importLink,url)
    if not ok then
        message = changes == "Score exceeds the import limit." and changes or "Invalid Nafchanaphata share link or score."
        return
    end
    local opened, reason = pcall(cwv.action,"project.import",changes)
    if opened then cwv.show("import-link",false) else message = tostring(reason) end
end)

cwv.panel("import-link", title, function(w,h)
    ui.label(tr("Paste the share link to open a new project."),12,6,w-24,24)
    local edited, enter
    link, edited, enter = ui.text_field("link",12,36,w-24,26,link,focus)
    focus = false
    if edited then message = nil end
    if #link > 65536 then link, message = "", "Score exceeds the import limit." end
    if message then ui.label(tr(message),12,65,w-24,24,ui.color("red")) end
    local submit = ui.button("open",tr("Import"),w-204,h-35,92,25,link ~= "","accent")
    if link ~= "" and (submit or enter) then cwv.run("import-link",link) end
    if ui.button("cancel",tr("Cancel"),w-104,h-35,92,25) then cwv.show("import-link",false) end
end,530,167,"piano-roll")
