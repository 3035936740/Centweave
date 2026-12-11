-- Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
local N=require("notation")
local noteMenu=require("note_menu")
local ui=cwv.ui
local clamp=N.clamp
local drag, menu = nil, {}
local function reset()
    drag,menu=nil,{}
end
local function sameNote(a,b)
    return b and a.start==b.start and a.duration==b.duration and a.hz==b.hz and a.parent==b.parent
end
local function changesFor(d,dx,dy,state,height)
    local g,n=d.graph,d.note
    local family,linked=N.branch(g,n)
    if d.edge=="body" and n.selected then
        for _,c in pairs(g.by) do if c.selected and not linked[c.id] then
            for _,child in ipairs(N.branch(g,c)) do linked[child.id]=true end
        end end
    end
    local start,stop=n.start,n.start+n.duration
    local function snap(v) return clamp(cwv.roll_snap(clamp(v,0,1e6-1/192)),0,1e6-1/192) end
    local changes={}
    if d.edge=="head" then
        local dt=clamp(snap(start+dx/state.width),0,math.max(0,stop-1/192))-start
        if not g.by[n.parent] then
            for _,c in ipairs(family) do if c~=n then dt=clamp(dt,-c.start,1e6-c.start-c.duration) end end
            for _,c in ipairs(family) do if c~=n then changes[c.id]={id=c.id,start=c.start+dt} end end
        end
        changes[n.id]={id=n.id,start=start+dt,duration=math.max(1/192,n.duration-dt)}
    else
        local function later(c) return d.ripple and not linked[c.id] and N.root(g,c).start>start end
        if d.edge=="tail" then
            local len=math.max(1/192,snap(stop+dx/state.width)-start)
            changes[n.id]={id=n.id,duration=len}
            for _,c in pairs(g.by) do if later(c) then
                changes[c.id]={id=c.id,start=clamp(c.start+len-n.duration,0,1e6-c.duration)}
            end end
        elseif dy~=0 then
            local hz=n.hz*2^(-dy*(state.high-state.low)/(height*12))
            local ratio=clamp(cwv.roll_snap(start,hz),10,40000)/n.hz
            for _,c in pairs(g.by) do if linked[c.id] or later(c) then
                ratio=clamp(ratio,math.min(1,10/c.hz),math.max(1,40000/c.hz))
            end end
            for _,c in pairs(g.by) do if linked[c.id] or later(c) then changes[c.id]={id=c.id,hz=c.hz*ratio} end end
        end
    end
    return changes
end
return function(settings)
    cwv.on("project.new",reset)
    cwv.on("project.opened",reset)
    cwv.command("roll-edit","Edit notes","",function(data)
        local ok, reason=pcall(cwv.action,"roll."..data.action,data)
        settings.editError=not ok and tostring(reason) or nil
    end)
    return function(w,h,_,s)
        local function send(action,data)
            data.action=action;data.pattern=s.pattern;data.channel=s.channel
            cwv.run("roll-edit",data)
        end
        local mx,my=ui.mouse()
        if drag and (s.lost or s.pattern~=drag.pattern or s.channel~=drag.channel) then drag=nil end
        local ox=s.first
        local function x(t) return (t-ox)*s.width end
        local function y(hz) return (s.high-69-12*math.log(hz/s.reference,2))*h/(s.high-s.low) end
        local function pitch(py) return s.reference*2^((s.high-py*(s.high-s.low)/h-69)/12) end
        local graph=N.graph(s.notes)
        local rows=s.notes
        if drag and drag.changes then
            rows={}
            for i,n in ipairs(s.notes) do
                local delta=drag.changes[n.id]
                if delta then
                    local copy={}
                    for k,v in pairs(n) do copy[k]=v end
                    for k,v in pairs(delta) do copy[k]=v end
                    rows[i]=copy
                else rows[i]=n end
            end
        end
        local view=rows==s.notes and graph or N.graph(rows)
        local nominal=N.nominal(view)
        local hit,best=nil,10
        ui.fill(0,0,w,h,N.canvas)
        for _,b in ipairs(s.beats) do ui.line(x(b[1]),0,x(b[1]),h,b[2] and 0xff9496ac or 0xff767791) end
        local tonic=settings.hz>0 and settings.hz or s.tonic
        local rootMidi=69+12*math.log(tonic/s.reference,2)
        local function guides(span,color)
            for i=math.ceil((s.low-rootMidi)/span),math.floor((s.high-rootMidi)/span) do
                if i~=0 then local py=(s.high-rootMidi-i*span)*h/(s.high-s.low);ui.fill(0,py,w,1.5,color) end
            end
        end
        if settings.fifths then guides(12*math.log(1.5,2),0xff8c6f88) end
        if settings.octaves then guides(12,0xff7e7d93) end
        if y(tonic)>=0 and y(tonic)<=h then ui.fill(0,y(tonic),w,2,0xffb5b4c2) end
        local marks={}
        local function parent(n)
            if view.by[n.parent] then return view.by[n.parent] end
            if not view.children[n.id] and view.bass[n.start]~=n then return view.bass[n.start] end
        end
        for _,n in ipairs(rows) do
            local a,b,py=x(n.start),x(n.start+n.duration),y(n.hz)
            if b>=0 and a<=w and py>=0 and py<h then
                local ink=not n.own and 0xffa6a6b6 or n.selected and not n.muted and 0xffffecd0 or 0xffffffff
                if n.muted then
                    local period=s.width*17/48
                    local pos=a+math.max(0,math.floor(-a/period))*period
                    while pos<math.min(b,w) do
                        local l,r=math.max(pos,0),math.min(pos+s.width*10/48,b,w)
                        if r>l then ui.line(l,py,r,py,ink,3) end
                        pos=pos+period
                    end
                else ui.line(math.max(0,a),py,math.min(w,b),py,ink,n.selected and 3.5 or 2.5) end
                if n.own then
                    if not parent(n) and a>=0 then marks[#marks+1]={a,py,ink} end
                    local dist=((my-py)^2+(mx-clamp(mx,a,b))^2)^.5
                    if dist<=best then hit=n;best=dist end
                end
            end
        end
        for _,n in ipairs(rows) do
            local p=n.own and parent(n)
            if p then
                local a,b=x(n.start),x(n.start+n.duration)
                local from,to=y(nominal[p.id] or p.hz),y(nominal[n.id] or n.hz)
                if b>=0 and a<=w and math.max(from,to)>=0 and math.min(from,to)<=h then
                    N.link(a,b,from,to,N.dimension(n,p),s.width)
                end
            end
        end
        for _,m in ipairs(marks) do
            local tip=m[1]>=12 and m[1]-3 or m[1]+8
            if tip>m[1] then ui.triangle(tip-7,m[2]-4,tip,m[2],tip-7,m[2]+4,N.canvas) end
            ui.polyline({tip-7,m[2]-4,tip,m[2],tip-7,m[2]+4,tip-7,m[2]-4},m[3],1.5)
        end
        if hit and not drag and s.mouseActive then
            local p=parent(hit)
            if p then ui.hint(string.format("%dD  %+.2f c",N.dimension(hit,p),1200*math.log(hit.hz/p.hz,2))) end
        end
        if s.right and hit and not drag then
            send("select",{id=hit.id})
            menu.id,menu.details,menu.down=hit.id,false,{false,false}
            ui.open_popup("settings")
        end
        local press=ui.region("canvas",0,0,w,h)
        if press.pressed and s.editable then
            drag={x=mx,y=my,first=ox,low=s.low,high=s.high,pattern=s.pattern,channel=s.channel,
                shift=s.shift,graph=graph,note=hit and graph.by[hit.id]}
            if hit then
                local len=hit.duration*s.width
                local edge=math.min(10,len/3)
                local offset=mx-x(hit.start)
                drag.edge=offset<=edge and "head" or offset>=len-edge and "tail" or "body"
                drag.ripple=(s.shift or settings.ripple) and not graph.by[hit.parent]
            end
        end
        if drag and (press.held or press.released) then
            local dx,dy=mx-drag.x,my-drag.y
            drag.moved=drag.moved or dx*dx+dy*dy>9
            if drag.moved then
                if drag.note then drag.changes=changesFor(drag,dx,dy,s,h)
                else
                    local delta=dy*(drag.high-drag.low)/h
                    send("pan",{first=drag.first-dx/s.width,low=drag.low+delta,high=drag.high+delta})
                end
                ui.redraw(1/120)
            end
            if press.released then
                if drag.changes then
                    local list={}
                    for id,change in pairs(drag.changes) do
                        if not sameNote(drag.graph.by[id],graph.by[id]) then list={};break end
                        list[#list+1]=change
                    end
                    if #list>0 then send("edit",{changes=list}) end
                elseif not drag.moved and press.clicked then
                    if drag.note then
                        send("select",{id=drag.note.id,toggle=drag.shift})
                        if not drag.shift and not drag.note.muted then send("preview",{hz=drag.note.hz}) end
                    elseif not drag.shift then
                        local at=clamp(cwv.roll_snap(ox+mx/s.width),0,1e6-1/192)
                        if menu.clipboard then send("paste",{at=at});menu.clipboard=false
                        else
                            local f=clamp(cwv.roll_snap(at,pitch(my)),10,40000)
                            send("edit",{changes={{id=cwv.new_id(),create=true,start=at,duration=math.min(1,1e6-at),hz=f}}})
                            send("preview",{hz=f})
                        end
                    end
                end
                drag=nil
            end
        elseif drag and not s.down then drag=nil end
        if menu.id and graph.by[menu.id] then noteMenu(s,graph.by[menu.id],graph,menu,send) end
    end
end
