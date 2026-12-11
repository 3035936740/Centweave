-- JI-DAW / Elisamin123456 and contributors, copyright (c) 2026.
-- Lua adaptation for Centweave by BingAlpha. SPDX-License-Identifier: LicenseRef-JI-DAW-NC-1.0
-- Source, changes and build instructions: FAN-WORK.md. License: JI-DAW-LICENSE.txt.
local M = {}
local tuning=require("tuning")
local colors = {
    [2]=0xffaaaaaa, [3]=0xfff27992, [5]=0xff6cd985, [7]=0xffb598ee,
    [11]=0xffffc247, [13]=0xffb5b500, [17]=0xffed9877, [19]=0xffc8cdd6,
    [23]=0xff5d9bff, [29]=0xffe879d4, [31]=0xff5ce8b8
}
M.intervals = {
    [2]={"2/1"}, [3]={"9/8","4/3","3/2"}, [5]={"10/9","6/5","5/4","8/5","5/3","9/5"},
    [7]={"8/7","7/6","9/7","7/5","10/7","7/4"},
    [11]={"12/11","11/10","11/9","14/11","11/8","16/11","11/7","18/11","20/11","11/6"},
    [13]={"14/13","13/12","13/11","16/13","13/10","18/13","13/9","20/13","13/8","22/13","24/13","13/7"},
    [17]={"17/8","32/17"}, [19]={"19/16","32/19"}
}
M.defaultIntervals = {[2]="2/1",[3]="3/2",[5]="5/4",[7]="7/4",[11]="11/8",[13]="13/8",[17]="17/8",[19]="19/16"}
M.chords = {
    [3]={{64,81,96},{54,64,81},{8,9,12},{6,8,9}},
    [5]={{4,5,6},{10,12,15}}, [7]={{6,7,9},{14,18,21},{4,5,6,7}},
    [11]={{18,22,27},{22,27,33}}
}

-- Factor even the largest editable terms within the draw callback's instruction budget.
local primes={2}
do
    local composite={}
    for p=3,31623,2 do
        if not composite[p] then
            primes[#primes+1]=p
            for multiple=p*p,31623,2*p do composite[multiple]=true end
        end
    end
end
local function largestPrime(n)
    local largest = 2
    for _,p in ipairs(primes) do
        if p*p>n then break end
        while n % p == 0 do largest,n=p,n//p end
    end
    return math.max(n, largest)
end
local function primeColor(limit)
    if colors[limit] then return colors[limit] end
    local hue = (limit * 137.507764) % 360
    local function component(offset)
        local k = (offset + hue/30) % 12
        return math.floor(255*(.87 - .117*math.max(-1, math.min(k-3, 9-k, 1)))+.5)
    end
    return 0xff000000 | (component(0)<<16) | (component(8)<<8) | component(4)
end

local cache, keys, slot = {}, {}, 1
function M.parse(text)
    if type(text) ~= "string" or #text > 48 then return end
    if cache[text] then return cache[text] end
    local n,d = text:match("^%s*(%d+)%s*/%s*(%d+)%s*$")
    n,d = tonumber(n),tonumber(d)
    if not n or not d or n<1 or d<1 or n>1000000000 or d>1000000000 then return end
    local a,b = n,d
    while b~=0 do a,b=b,a%b end
    n,d = n//a,d//a
    local reduced = n.."/"..d
    if cache[reduced] then return cache[reduced] end
    local limit = math.max(largestPrime(n),largestPrime(d))
    local ratio = {n=n,d=d,text=reduced,value=n/d,limit=limit,color=primeColor(limit)}
    if keys[slot] then cache[keys[slot]]=nil end
    keys[slot],cache[reduced] = reduced,ratio
    slot = slot%1024+1
    return ratio
end

-- A piano-roll edit can move either endpoint independently of the stored spelling.
function M.frequency(base,ratio,state)
    return tuning.relative(base,ratio.n,ratio.d,state and state.tuningGrid,state and state.reference)
end
function M.edge(child,parent,state)
    if not child.ratio or not parent or child.parent~=parent.id then return end
    local ratio=M.parse(child.ratio)
    if ratio and (math.abs(child.hz/parent.hz-ratio.value)<=ratio.value*2e-12 or
        state and math.abs(child.hz-M.frequency(parent.hz,ratio,state))<=child.hz*2e-12) then return ratio end
end

local function dashedPath(points,color,width,viewW,viewH)
    local phase=0
    for i=1,#points-2,2 do
        local x,y=points[i],points[i+1]
        local dx,dy=points[i+2]-x,points[i+3]-y
        local length=math.sqrt(dx*dx+dy*dy)
        if length>0 then
            local lo,hi=0,1
            local function clip(p,dp,bound)
                if dp==0 then
                    if p< -width or p>bound+width then hi=-1 end
                else
                    local a,b=(-width-p)/dp,(bound+width-p)/dp
                    lo,hi=math.max(lo,math.min(a,b)),math.min(hi,math.max(a,b))
                end
            end
            clip(x,dx,viewW);clip(y,dy,viewH)
            local start=(math.floor((lo*length+phase)/15)*15-phase)
            for pos=start,hi*length,15 do
                local a,b=math.max(lo,pos/length),math.min(hi,(pos+8)/length)
                if b>a then cwv.ui.line(x+dx*a,y+dy*a,x+dx*b,y+dy*b,color,width,"horizontal") end
            end
            phase=(phase+length)%15
        end
    end
end
function M.drawLink(ratio,left,right,from,to,pixelsPerBeat,ghost,viewW,viewH)
    local prime,color = ratio.limit,ratio.color
    local width = prime==2 and 4 or 9
    local inset = math.min((right-left)/2,width/2)
    local first,last,center = left+inset,right-inset,(left+right)/2
    local parent,child = center,center
    if prime==3 or prime==13 then parent,child=first,first
    elseif prime==5 or prime==17 then parent,child=last,last
    elseif prime==7 or prime==11 then
        if (from>to)==(prime==7) then parent,child=first,last else parent,child=last,first end
    elseif prime==19 then
        parent=math.max(first,math.min(last,left+.62*(right-left)))
        child=parent
    end
    if prime==13 or prime==17 then
        local bend = (prime==13 and -16 or 16)*pixelsPerBeat/48
        local points={}
        for i=0,12 do
            local t=i/12
            points[#points+1]=parent+4*bend*t*(1-t)
            points[#points+1]=from+(to-from)*t
        end
        if ghost then dashedPath(points,color,width,viewW,viewH)
        else cwv.ui.polyline(points,color,width,"horizontal") end
    elseif ghost then
        dashedPath({parent,from,child,to},color,width,viewW,viewH)
    else
        cwv.ui.line(parent,from,child,to,color,width,"horizontal")
    end
end

local function derived(note,ratio,state)
    local hz=M.frequency(note.hz,ratio,state)
    if hz<10 or hz>40000 then return end
    return {create=true,id=cwv.new_id(),parent=note.id,ratio=ratio.text,hz=hz,
        start=note.start,duration=note.duration,velocity=note.velocity,colorIndex=note.colorIndex or 0}
end

function M.extend(note,ratio,state)
    local child=derived(note,ratio,state)
    if child then return {child},child end
end

function M.move(note,ratio,graph,state)
    local target=derived(note,ratio,state)
    if not target then return end
    -- Keep the sounding CWV note's identity, expressions, slides and native edits.
    -- Existing children remain branches of the original pitch.
    local anchor={create=true,id=target.id,hz=note.hz,start=note.start,duration=note.duration,
        velocity=note.velocity,muted=true,colorIndex=note.colorIndex or 0,parent=note.parent,
        interval=note.interval,ratio=note.ratio}
    local moved={id=note.id,parent=anchor.id,ratio=ratio.text,interval=cwv.null,hz=target.hz}
    local changes={anchor,moved}
    for _,child in ipairs(graph.children[note.id] or {}) do
        changes[#changes+1]={id=child.id,parent=anchor.id}
    end
    return changes,moved
end

function M.chord(note,harmonics,graph,state)
    local changes={}
    for i=2,#harmonics do
        local ratio=M.parse(harmonics[i].."/"..harmonics[1])
        local voice=derived(note,ratio,state)
        if not voice then return end
        local present=false
        for _,other in pairs(graph.by) do
            if not other.muted and other.start==note.start and other.duration==note.duration and
               math.abs(math.log(other.hz/voice.hz,2))<1e-9 then present=true;break end
        end
        if not present then
            voice.muted=note.muted
            changes[#changes+1]=voice
        end
    end
    return changes
end
return M
