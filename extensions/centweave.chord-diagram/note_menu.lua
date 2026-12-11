-- Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
local N=require("notation")
local JI=require("ji_intervals")
local T=require("tuning")
local jiMenu=require("ji_menu")
local ui,tr=cwv.ui,cwv.localize
return function(state,n,g,menu,send)
    local p=g.by[n.parent]
    local group=N.branch(g,n)
    local function edit(changes) send("edit",{changes=changes}) end
    local function retune(hz,interval)
        local r=hz/n.hz
        local changes={}
        for _,c in ipairs(group) do
            local f=c.hz*r
            if f<10 or f>40000 then return end
            changes[#changes+1]={id=c.id,hz=f}
        end
        if p then changes[1].interval=interval or cwv.null;changes[1].ratio=cwv.null end
        edit(changes)
        if not n.muted then send("preview",{hz=hz}) end
    end
    local function members()
        local ids={}
        for _,c in ipairs(group) do ids[#ids+1]=c.id end
        return ids
    end
    local reference=p
    if not reference then
        for _,c in pairs(g.by) do
            if not g.by[c.parent] and c.start<n.start and (not reference or reference.start<c.start) then reference=c end
        end
    end
    local height=menu.ji and (menu.ji=="chords" and 250 or 291) or (menu.details and 243 or 184)
    ui.popup("settings",0,0,1,1,380,height,true,function(w)
        local function icon(key,kind,x,active,label)
            return ui.icon_button(key,kind,x,2,24,24,active,tr(label))
        end
        if icon("play","play",0,false,"Play chord diagram") then send("audition",{ids=members()});ui.close_popup();return end
        if icon("delete","trash",w-28,false,"Delete chord diagram notes") and state.editable then
            send("edit",{remove=members()});ui.close_popup();return
        end
        if icon("copy","copy",w-56,false,"Copy chord diagram notes") then
            send("copy",{ids=members()});ui.close_popup();return
        end
        if icon("mute","mute",w-84,n.muted,"Mute") and state.editable then edit{{id=n.id,muted=not n.muted}} end
        if icon("details","gear",w-112,menu.details and not menu.ji,"Note properties") then
            menu.details,menu.ji=menu.ji~=nil or not menu.details,nil
        end
        ui.label("Hz",29,0,22,28,ui.color("dim"),11)
        local hz,changed=ui.number("hz",54,2,76,24,n.hz,10,40000,.01,3)
        if changed and state.editable then retune(hz) end
        local edge=JI.edge(n,p,state)
        if edge then
            ui.label(edge.text,135,1,w-251,26)
        elseif reference then
            local ratio=n.hz/reference.hz
            if p then
                ratio=1
                local at,seen=n,{}
                while g.by[at.parent] and not seen[at.id] do
                    seen[at.id]=true
                    local up=g.by[at.parent]
                    local dim,explicit=N.dimension(at,up)
                    ratio=ratio*(explicit and N.ratio(dim) or at.hz/up.hz)
                    at=up
                end
            end
            N.mark(135,1,w-251,ratio)
        end
        ui.label(tr("Velocity"),0,29,49,24,ui.color("dim"),11)
        local velocity,levelChanged=ui.slider("level",52,31,w-55,22,n.velocity*100,0,100)
        if levelChanged and state.editable then edit{{id=n.id,velocity=velocity/100}} end
        if menu.ji then jiMenu(w,n,g,menu,send,state);return end
        local y=56
        if menu.details then
            local width=(w-30)/2
            ui.fill(1,y,w-2,56,ui.color("field"),4)
            ui.label(tr("Start (beats)"),10,y+2,width,15,ui.color("dim"),11)
            ui.label(tr("Duration (beats)"),w/2+5,y+2,width,15,ui.color("dim"),11)
            local start,ch=ui.number("onset",10,y+20,width,25,n.start,0,1e6-n.duration,.01,3)
            if ch and state.editable then
                local changes,dt={},start-n.start
                local moving=p and {n} or group
                for _,c in ipairs(moving) do dt=N.clamp(dt,-c.start,1e6-c.start-c.duration) end
                for _,c in ipairs(moving) do changes[#changes+1]={id=c.id,start=c.start+dt} end
                edit(changes)
            end
            local len,chLen=ui.number("duration",w/2+5,y+20,width,25,n.duration,1/192,1e6-n.start,.01,3)
            if chLen and state.editable then edit{{id=n.id,duration=len}} end
            y=y+59
        end
        for row,caption in ipairs{"Progress","Extend"} do
            local down=menu.down[row]
            ui.label(tr(caption),0,y,59,36,ui.color("dim"),11)
            if ui.icon_button("direction"..row,down and "down" or "up",w-22,y,22,28,down,tr("Reverse interval direction")) then
                down=not down;menu.down[row]=down
            end
            local cell=(w-84)/8
            for i=0,7 do
                local x=59+i*cell
                local d=down and -i or i
                local area=ui.region(caption..i,x,y+1,cell-2,35)
                ui.fill(x,y+1,cell-2,35,ui.color(area.hovered and "border" or "field"),3)
                N.glyph(x+(cell-2)/2,y+12,i)
                ui.label(string.format("%+dD",d),x,y+19,cell-2,17,ui.color("text"),11,"center")
                if area.clicked and state.editable then
                    local r=JI.parse(({"1/1","2/1","3/2","5/4","7/4","11/4","13/4","17/4"})[i+1])
                    local num,den=d<0 and r.d or r.n,d<0 and r.n or r.d
                    if row==1 then
                        retune(T.relative((p or i==0) and reference and reference.hz or n.hz,num,den,state.tuningGrid,state.reference),d)
                    else
                        local f=T.relative(n.hz,num,den,state.tuningGrid,state.reference)
                        if f>=10 and f<=40000 then
                            edit{{create=true,id=cwv.new_id(),start=n.start,duration=n.duration,hz=f,
                                velocity=n.velocity,parent=n.id,interval=d}}
                            send("preview",{hz=f})
                        end
                    end
                    ui.close_popup();return
                end
            end
            y=y+39
        end
        if ui.button("ji-editor",tr("JI ratios and chords"),0,y+4,w,24) then
            menu.ji,menu.jiError="ratios",nil
            menu.ratioText=edge and edge.text or "3/2"
            menu.intervalLimit=edge and JI.intervals[edge.limit] and edge.limit or 3
            menu.chordLimit=5
        end
    end)
end
