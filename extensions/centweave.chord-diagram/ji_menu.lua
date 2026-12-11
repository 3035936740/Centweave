-- Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
local JI=require("ji_intervals")
local ui,tr=cwv.ui,cwv.localize

return function(w,n,graph,menu,send,state)
    local editable=state.editable
    local function button(id,text,x,y,width,selected,enabled)
        return ui.button(id,text,x,y,width,23,enabled~=false,selected and "accent" or "normal")
    end
    local tabWidth=(w-8)/3
    if button("ratios",tr("Intervals"),0,56,tabWidth,menu.ji=="ratios") then
        menu.ji,menu.jiError="ratios",nil
    end
    if button("chords",tr("Chords"),tabWidth+4,56,tabWidth,menu.ji=="chords") then
        menu.ji,menu.jiError="chords",nil
    end
    if button("back",tr("Back"),2*(tabWidth+4),56,tabWidth) then menu.ji=nil;return end

    local function limits(list,selected,y)
        local width=(w+3)/#list
        local clicked
        for i,p in ipairs(list) do
            if button("limit"..p,tostring(p),width*(i-1),y,width-3,p==selected) then
                menu.jiError=nil
                clicked=p
            end
        end
        return clicked
    end
    if menu.ji=="chords" then
        ui.label(tr("Chord prime limit"),0,84,w,18,ui.color("dim"),12)
        menu.chordLimit=limits({3,5,7,11},menu.chordLimit,106) or menu.chordLimit
        local width=(w+4)/2
        for i,voices in ipairs(JI.chords[menu.chordLimit]) do
            local name=table.concat(voices,":")
            if button("voices"..i,name,(i-1)%2*width,139+(i-1)//2*27,width-4,false,editable) then
                local changes=JI.chord(n,voices,graph,state)
                if not changes then menu.jiError="Pitch outside 10–40000 Hz."
                elseif #changes==0 then menu.jiError="These notes already exist."
                else send("edit",{changes=changes});ui.close_popup();return end
            end
        end
        if menu.jiError then ui.label(tr(menu.jiError),0,200,w,22,ui.color("accent"),12) end
        return
    end

    ui.label(tr("Frequency ratio"),0,85,100,24)
    local edited
    menu.ratioText,edited=ui.text_field("ratio-value",104,85,w-163,24,menu.ratioText)
    if edited then menu.jiError=nil end
    local r=JI.parse(menu.ratioText)
    if button("invert",tr("Invert"),w-55,85,55,false,r~=nil) then
        menu.ratioText=r.d.."/"..r.n
        r=JI.parse(menu.ratioText)
    end
    ui.label(tr("Prime limit"),0,115,90,20,ui.color("dim"),12)
    if r then ui.label(string.format("%+.2f c",1200*math.log(r.value,2)),100,115,w-100,20,ui.color("dim"),12,"right") end
    local limit=limits({2,3,5,7,11,13,17,19},menu.intervalLimit,137)
    if limit then
        menu.intervalLimit,menu.ratioText=limit,JI.defaultIntervals[limit]
        r=JI.parse(menu.ratioText)
    end
    local cell=(w+3)/6
    for i,text in ipairs(JI.intervals[menu.intervalLimit]) do
        if button("preset"..i,text,(i-1)%6*cell,165+(i-1)//6*26,cell-3,r and r.text==text) then
            menu.ratioText,r,menu.jiError=text,JI.parse(text),nil
        end
    end
    local targetHz=r and JI.frequency(n.hz,r,state)
    local inRange=targetHz and targetHz>=10 and targetHz<=40000
    local status=not r and "Enter a positive fraction (e.g. 19/16)." or not inRange and "Pitch outside 10–40000 Hz."
    if status then ui.label(tr(status),0,220,w,20,ui.color("accent"),12) end
    local half=(w-5)/2
    local extend=button("extend-ratio",tr("Add ratio child"),0,245,half,false,editable and inRange==true)
    local move=button("move-ratio",tr("Move by ratio"),half+5,245,half,false,editable and inRange==true)
    if extend or move then
        local changes,target
        if move then changes,target=JI.move(n,r,graph,state) else changes,target=JI.extend(n,r,state) end
        if changes then
            send("edit",{changes=changes})
            send("select",{id=target.id})
            if extend or not n.muted then send("preview",{hz=target.hz}) end
            ui.close_popup()
        end
    end
end
