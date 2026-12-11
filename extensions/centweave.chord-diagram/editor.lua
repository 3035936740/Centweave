-- Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
local N=require("notation")
local JI=require("ji_intervals")
local T=require("tuning")
local noteMenu=require("note_menu")
local ui=cwv.ui
local clamp=N.clamp
local function strokeWidth(note)
    if note.muted then return 3 end
    return note.selected and 3.5 or 2.5
end
local drag, menu = nil, {}
local function reset()
    drag,menu=nil,{}
end
local function sameNote(a,b)
    return b and a.start==b.start and a.duration==b.duration and a.hz==b.hz and a.parent==b.parent
end
local function changesFor(d,dx,dy,state,height)
    local g,n=d.graph,d.note
    if not d.family then
        local includeRoot
        if n.selected or (d.edge=="body" and d.ripple) then
            includeRoot=function(c)
                return (n.selected and c.selected) or
                    (d.edge=="body" and d.ripple and not g.by[c.parent] and c.start>n.start)
            end
        end
        d.family,d.linked=N.branch(g,n,includeRoot)
    end
    local family,linked=d.family,d.linked
    local start=n.start
    local function snap(v) return clamp(cwv.roll_snap(clamp(v,0,1e6-1/192)),0,1e6-1/192) end
    local changes={}
    if d.edge~="body" then
        if dx==0 then return changes end
        local head=d.edge=="head"
        local step=cwv.roll_time_step(start)
        local minimum=math.max(1/192,step)
        local length=n.duration+(head and -dx or dx)/state.width
        if step>0 then length=math.floor(length/step+.5)*step end
        local dt=(math.max(minimum,length)-n.duration)*(head and -1 or 1)
        local function selected(c) return c==n or n.selected and c.selected end
        for _,c in ipairs(family) do
            local shortest=math.min(c.duration,minimum)
            if head then dt=clamp(dt,-c.start,selected(c) and c.duration-shortest or 1e6-c.start-c.duration)
            elseif selected(c) then dt=clamp(dt,shortest-c.duration,1e6-c.start-c.duration) end
        end
        if not head and d.ripple and not d.following then
            d.following={}
            for _,c in pairs(g.by) do
                if not linked[c.id] and N.root(g,c).start>start then d.following[#d.following+1]=c end
            end
        end
        for _,c in ipairs(d.following or {}) do dt=clamp(dt,-c.start,1e6-c.start-c.duration) end
        if dt==0 then return changes end
        for _,c in ipairs(family) do
            if head then changes[c.id]={id=c.id,start=c.start+dt,duration=selected(c) and c.duration-dt or nil}
            elseif selected(c) then changes[c.id]={id=c.id,duration=c.duration+dt} end
        end
        for _,c in ipairs(d.following or {}) do
            changes[c.id]={id=c.id,start=c.start+dt}
        end
    else
        local dt,ratio=0,1
        if dx~=0 then
            dt=snap(start+dx/state.width)-start
            for _,c in ipairs(family) do dt=clamp(dt,-c.start,math.max(0,1e6-c.start-c.duration)) end
        end
        if dy~=0 then
            local hz=n.hz*2^(-dy*(state.high-state.low)/(height*12))
            ratio=clamp(N.snapPitch(hz,state),10,40000)/n.hz
            for _,c in ipairs(family) do
                ratio=clamp(ratio,math.min(1,10/c.hz),math.max(1,40000/c.hz))
            end
        end
        if dt~=0 or ratio~=1 then
            for _,c in ipairs(family) do
                changes[c.id]={id=c.id,start=dt~=0 and c.start+dt or nil,hz=ratio~=1 and c.hz*ratio or nil}
            end
        end
    end
    return changes
end
return function(settings,tuningGrid)
    cwv.on("project.new",reset)
    cwv.on("project.opened",reset)
    cwv.command("roll-edit","Edit notes","",function(data)
        local ok, reason=pcall(cwv.action,"roll."..data.action,data)
        settings.editError=not ok and tostring(reason) or nil
    end)
    return function(w,h,_,s)
        local customTuning
        s.tuningGrid,customTuning=tuningGrid(s)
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
        local hit,best=nil,10
        ui.fill(0,0,w,h,N.canvas)
        if customTuning and settings.tuningGuides then
            T.visibleRows(s.tuningGrid,s.reference,s.low,s.high,h,function(py) ui.fill(0,py,w,1,0xff72718a) end)
        end
        for _,b in ipairs(s.beats) do ui.line(x(b[1]),0,x(b[1]),h,b[2] and 0xff9496ac or 0xff767791) end
        local tonic=settings.hz>0 and settings.hz or customTuning and T.root(s.tuningGrid,s.reference) or s.tonic
        local rootMidi=69+12*math.log(tonic/s.reference,2)
        local function guides(span,color)
            for i=math.ceil((s.low-rootMidi)/span),math.floor((s.high-rootMidi)/span) do
                if i~=0 then local py=(s.high-rootMidi-i*span)*h/(s.high-s.low);ui.fill(0,py,w,1.5,color) end
            end
        end
        if settings.fifths then guides(12*math.log(1.5,2),0xff8c6f88) end
        if settings.octaves then guides(12,0xff7e7d93) end
        if y(tonic)>=0 and y(tonic)<=h then ui.fill(0,y(tonic),w,2,0xffb5b4c2) end
        local marks,labels={},{}
        local function parent(n)
            -- A deleted parent leaves a separate branch, even beside other notes at the same beat.
            if n.parent then return view.by[n.parent] end
            if not view.children[n.id] and view.bass[n.start]~=n then return view.bass[n.start] end
        end
        -- Connect the exact rows the notes use, then paint those notes over their joints.
        for _,n in ipairs(rows) do
            local p=n.own and parent(n)
            if p then
                local a,b=x(n.start),x(n.start+n.duration)
                local from,to=y(p.hz),y(n.hz)
                if b>=0 and a<=w and math.max(from,to)>=0 and math.min(from,to)<=h and math.abs(to-from)>=.15 then
                    local direction=to>from and 1 or -1
                    from=from-direction*strokeWidth(p)/2
                    to=to+direction*strokeWidth(n)/2
                    local ratio=JI.edge(n,p,s)
                    if ratio then JI.drawLink(ratio,a,b,from,to,s.width,n.muted or p.muted,w,h)
                    else N.link(a,b,from,to,N.dimension(n,p),s.width) end
                end
            end
        end
        for _,n in ipairs(rows) do
            local a,b,py=x(n.start),x(n.start+n.duration),y(n.hz)
            if b>=0 and a<=w and py>=0 and py<h then
                local ink=not n.own and 0xffa6a6b6 or n.color or n.selected and not n.muted and 0xffffecd0 or 0xffffffff
                if n.muted then
                    local period=s.width*17/48
                    local pos=a+math.max(0,math.floor(-a/period))*period
                    while pos<math.min(b,w) do
                        local l,r=math.max(pos,0),math.min(pos+s.width*10/48,b,w)
                        if r>l then ui.line(l,py,r,py,ink,strokeWidth(n),true) end
                        pos=pos+period
                    end
                else ui.line(math.max(0,a),py,math.min(w,b),py,ink,strokeWidth(n),true) end
                if n.own then
                    local p=parent(n)
                    if not p and a>=0 then marks[#marks+1]={a,py,ink} end
                    local ratio=JI.edge(n,p,s)
                    local full,compact,short=N.noteLabel(n,p,ratio,s,settings)
                    if full then
                        labels[#labels+1]={left=math.max(a,0)+5,right=math.min(b,w)-1,y=py,
                            full=full,compact=compact,short=short}
                    end
                    local dist=((my-py)^2+(mx-clamp(mx,a,b))^2)^.5
                    if dist<=best then hit=n;best=dist end
                end
            end
        end
        -- Keep labels on their pitch lines and shorten them for close or short notes.
        local font=math.floor(clamp(9*s.width/48,7,12)+.5)
        local textHeight=font+2
        local occupied={}
        table.sort(labels,function(a,b)
            if a.left==b.left then return a.y<b.y end
            return a.left<b.left
        end)
        for _,label in ipairs(labels) do
            local top=clamp(label.y-textHeight/2,0,math.max(0,h-textHeight))
            local first,last=math.floor(top),math.ceil(top+textHeight)-1
            local left=label.left
            for row=first,last do left=math.max(left,occupied[row] or 0) end
            for _,text in ipairs({label.full,label.compact,label.short}) do
                local width=math.ceil(utf8.len(text)*font*.62)+6
                if left+width<=label.right then
                    ui.fill(left,top,width,textHeight,0xff454456,2)
                    ui.label(text,left,top,width,textHeight,0xfffaf9ff,font,"center")
                    for row=first,last do occupied[row]=left+width+3 end
                    break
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
            local label=N.noteLabel(hit,p,JI.edge(hit,p,s),s,settings)
            if label then ui.hint(label)
            elseif p then
                local ratio=JI.edge(hit,p,s)
                local name=ratio and ratio.text or string.format("%dD",N.dimension(hit,p))
                ui.hint(string.format("%s  %+.2f c",name,1200*math.log(hit.hz/p.hz,2)))
            end
        end
        if s.right and hit and not drag then
            send("select",{id=hit.id})
            menu.id,menu.details,menu.down,menu.ji=hit.id,false,{false,false},nil
            ui.open_popup("settings")
        end
        local press=ui.region("canvas",0,0,w,h)
        if press.pressed and s.editable and s.mouseActive then
            drag={x=mx,y=my,pattern=s.pattern,channel=s.channel,
                shift=s.shift,graph=graph,note=hit and graph.by[hit.id]}
            if hit then
                local len=hit.duration*s.width
                local edge=math.min(12,len/3)
                local offset=mx-x(hit.start)
                drag.edge=offset<=edge and "head" or offset>=len-edge and "tail" or "body"
                drag.ripple=(s.shift or settings.ripple) and not graph.by[hit.parent]
            end
        end
        if drag and (press.held or press.released) then
            local dx,dy=mx-drag.x,my-drag.y
            drag.moved=drag.moved or dx*dx+dy*dy>9
            if drag.moved and drag.note then
                drag.changes=changesFor(drag,dx,dy,s,h)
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
                        local f=clamp(N.snapPitch(pitch(my),s),10,40000)
                        send("edit",{changes={{id=cwv.new_id(),create=true,start=at,duration=math.min(1,1e6-at),hz=f}}})
                        send("preview",{hz=f})
                    end
                end
                drag=nil
            end
        elseif drag and not s.down then drag=nil end
        if menu.id and graph.by[menu.id] then noteMenu(s,graph.by[menu.id],graph,menu,send) end
    end
end
