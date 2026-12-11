-- Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
local ui = cwv.ui
local T=require("tuning")
local M = {}
M.ratios = {[0]=1,2,3/2,5/4,7/4,11/4,13/4,17/4}
M.ink = {[0]=0xffaaaaaa,0xffaaaaaa,0xfff27992,0xff6cd985,0xffb598ee,0xffffc247,0xffb5b500,0xffed9877}
M.canvas = 0xff676681
function M.ratio(i) return i<0 and 1/M.ratios[-i] or M.ratios[i] end
function M.clamp(x,a,b) return math.max(a,math.min(b,x)) end
local sharps={"C","C#","D","D#","E","F","F#","G","G#","A","A#","B"}
local flats={"C","Db","D","Eb","E","F","Gb","G","Ab","A","Bb","B"}
local function semitones(hz,reference) return 12*math.log(hz/reference,2) end
function M.snapPitch(hz,state)
    if not state.pitchSnap then return hz end
    return T.snap(hz,state.tuningGrid,state.reference)
end
function M.referenceLabel(hz,state)
    local pitch=69+semitones(hz,state.reference)
    local key=math.floor(pitch+.5)
    local name=(state.flatNames and flats or sharps)[key%12+1]..(key//12-1)
    local cents=(pitch-key)*100
    return math.abs(cents)<.005 and name or name..string.format("%+.2fc",cents)
end
local ratiosByDimension={"2/1","3/2","5/4","7/4","11/4","13/4","17/4"}
function M.noteLabel(note,parent,ratio,state,settings)
    local pitch=settings.pitches and M.referenceLabel(note.hz,state)
    local fraction,interval
    if settings.ratios and parent then
        local value=note.hz/parent.hz
        interval=string.format("%.2fc",1200*math.log(value,2))
        if ratio then fraction=ratio.text
        elseif note.interval and parent.id==note.parent and
            math.abs(note.hz-parent.hz*M.ratio(note.interval))<=(1+M.ratio(note.interval))/32+1e-9 then
            fraction=ratiosByDimension[math.abs(note.interval)] or "1/1"
            if note.interval<0 then fraction=fraction:gsub("(%d+)/(%d+)","%2/%1") end
        end
    end
    local compact=pitch or fraction or interval
    if not compact then return end
    if pitch and fraction then compact=pitch.." · "..fraction end
    local full=compact
    if interval and compact~=interval then full=compact.." ("..interval..")" end
    return full,compact,pitch or fraction
end
function M.graph(notes)
    local g={by={},children={},bass={}}
    for _,n in ipairs(notes) do if n.own then g.by[n.id]=n end end
    for _,n in ipairs(notes) do
        if n.own then
            if n.id~=n.parent and g.by[n.parent] then
                local children=g.children[n.parent] or {}
                g.children[n.parent]=children; children[#children+1]=n
            elseif not n.parent and (not g.bass[n.start] or n.hz<g.bass[n.start].hz) then
                g.bass[n.start]=n
            end
        end
    end
    return g
end
function M.branch(g,n,includeRoot)
    local all,seen={n},{[n.id]=true}
    if includeRoot then
        for id,c in pairs(g.by) do
            if not seen[id] and includeRoot(c) then seen[id]=true;all[#all+1]=c end
        end
    end
    local i=1
    while all[i] do
        for _,child in ipairs(g.children[all[i].id] or {}) do
            if not seen[child.id] then seen[child.id]=true;all[#all+1]=child end
        end
        i=i+1
    end
    return all,seen
end
function M.root(g,n)
    local seen={}
    while g.by[n.parent] and not seen[n.id] do seen[n.id]=true;n=g.by[n.parent] end
    return n
end
function M.dimension(n,p)
    if n.interval and n.parent==p.id then
        local r=M.ratio(n.interval)
        if math.abs(n.hz-p.hz*r)<=(1+r)/32+1e-9 then return n.interval,true end
    end
    local cents=1200*math.log(n.hz/p.hz,2)
    if math.abs(cents)<.01 then return 0 end
    if math.abs(math.abs(cents)-1200)<.01 then return cents<0 and -1 or 1 end
    for i=2,7 do
        local step=1200*math.log(M.ratios[i],2)
        for _,s in ipairs{1,-1} do
            if math.abs((cents-s*step+600)%1200-600)<.01 then return s*i end
        end
    end
    return 0
end
function M.link(a,b,from,to,dim,width)
    if math.abs(to-from)<.15 then return end
    local i=math.abs(dim)
    local margin=math.min(width*3.5/48,(b-a)/2)
    local early,late=a+margin,b-margin
    local x,z=(a+b)/2,(a+b)/2
    if i==2 or i==6 then x,z=early,early
    elseif i==3 or i==7 then x,z=late,late
    elseif i==4 or i==5 then
        if (from>to)==(i==4) then x,z=early,late else x,z=late,early end
    end
    local ink=M.ink[i]
    if i<6 then ui.line(x,from,z,to,ink,i==0 and 1 or i==1 and 3 or 7,"horizontal");return end
    local bend=math.min(16,(b-a)*.24)*(i==6 and -1 or 1)
    local points={}
    for k=0,8 do
        local t=k/8
        points[#points+1]=x+4*bend*t*(1-t);points[#points+1]=from+(to-from)*t
    end
    ui.polyline(points,ink,7,"horizontal")
end
function M.glyph(x,y,i)
    local ink=M.ink[i]
    if i==0 then ui.ring(x,y,3.2,ink,1)
    elseif i==1 then ui.line(x-3,y+4,x+3,y-4,ink,1.5)
    else
        ui.polyline({x-5,y+4,x+3,y+4,x+6,y-3,x-2,y-3,x-5,y+4},ink,1.1)
        if i>=3 then ui.line(x+3,y+4,x+3,y-2,ink,1.1) end
        if i>=5 then ui.line(x-7,y+2,x-4,y-5,ink,1.1) end
    end
end
local function powers(r)
    local octave=math.floor(math.log(r,2))
    local normalized=r/2^octave
    local a,b,c,d=0,1,1,0
    local part=normalized
    while part<=1048576 do
        local whole=math.floor(part)
        a,b,c,d=b,whole*b+a,d,whole*d+c
        if b>1048576 or d>1048576 then return end
        if math.abs(b/d-normalized)<1.5e-14*normalized then
            local out={octave}
            for i,p in ipairs{2,3,5,7,11,13,17} do
                local e=0
                while b%p==0 do b=b//p;e=e+1 end
                while d%p==0 do d=d//p;e=e-1 end
                if i==1 then out[1]=out[1]+e
                else out[i]=e;out[1]=out[1]+e*(i==2 and 1 or 2) end
            end
            if b==1 and d==1 then return out end
            return
        end
        if part==whole then return end
        part=1/(part-whole)
    end
end
function M.mark(x,y,w,r)
    local p=powers(r);local ink=ui.color("text")
    if not p then ui.label(string.format("%+.2f c",1200*math.log(r,2)),x,y,w,26);return end
    ui.label("{",x,y,8,26)
    local right=x+w-10; x=x+10
    local empty=true
    for i,e in ipairs(p) do if e~=0 then
        empty=false
        if x+23>right then ui.label("...",x,y,15,26);x=right;break end
        M.glyph(x+6,y+13,i);x=x+13
        local sign=e<0 and -1 or 1
        for k=1,(math.abs(e)>2 and 1 or math.abs(e)) do
            local tip=y+13-5*sign
            ui.line(x+2.5,y+13+4*sign,x+2.5,tip,ink,1.1)
            ui.polyline({x+.4,tip+2.4*sign,x+2.5,tip,x+4.6,tip+2.4*sign},ink,1.1)
            x=x+6
        end
        if math.abs(e)>2 then ui.label(tostring(math.abs(e)),x,y,18,26);x=x+14 end
    end end
    if empty then M.glyph(x+5,y+13,0);x=x+12 end
    ui.label("}",x,y,10,26)
end
return M
