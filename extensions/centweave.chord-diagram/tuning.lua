-- JI-DAW / Elisamin123456 and contributors, copyright (c) 2026.
-- Adapted for Centweave by BingAlpha. SPDX-License-Identifier: LicenseRef-JI-DAW-NC-1.0
-- See FAN-WORK.md and JI-DAW-LICENSE.txt.
local T={}
local function cents(value) return 1200*math.log(value,2) end
local function checked(value,low,high)
    assert(type(value)=="number" and value>=low and value<=high,"Invalid tuning value")
    return value
end
local function integer(value,low,high)
    checked(value,low,high);assert(value%1==0,"Expected a whole number")
    return value
end
T.tonics={"C","C#","D","Eb","E","F","F#","G","Ab","A","Bb","B"}
T.systems={{"edo","Equal divisions"},{"preset","Fixed modes"},{"ratio","Free just intonation"},
    {"cents","Custom cents"},{"well","Well temperaments"},{"regular","Regular temperaments"}}
T.modes={{"chromatic","Chromatic",0,1,2,3,4,5,6,7,8,9,10,11},{"ionian","Major",0,2,4,5,7,9,11},
    {"dorian","Dorian",0,2,3,5,7,9,10},{"phrygian","Phrygian",0,1,3,5,7,8,10},
    {"lydian","Lydian",0,2,4,6,7,9,11},{"mixolydian","Mixolydian",0,2,4,5,7,9,10},
    {"aeolian","Minor (natural and melodic)",0,2,3,5,7,8,9,10,11},{"locrian","Locrian",0,1,3,5,6,8,10},
    {"major-pentatonic","Major pentatonic",0,2,4,7,9},{"minor-pentatonic","Minor pentatonic",0,3,5,7,10}}
T.profiles={{"modal","Modal ratios"},{"duodene","Duodene"},{"ptolemy","Ptolemy's intense diatonic"},
    {"pythagorean","Pythagorean"},{"septimal-ji","7-limit JI"}}
T.wells={{"werckmeister-iii","Werckmeister III"},{"kirnberger-iii","Kirnberger III"},{"vallotti","Vallotti"},{"young-ii","Young II"}}
T.regulars={{"quarter-comma","1/4-comma Meantone",1/4},{"third-comma","1/3-comma Meantone",1/3},
    {"two-sevenths-comma","2/7-comma Meantone",2/7},{"septimal-meantone","Septimal meantone",1/4},{"marvel","Marvel",0}}
local fifth,comma=cents(3/2),cents(81/80)
function T.lookup(entries,id)
    for _,entry in ipairs(entries) do if entry[1]==id then return entry end end
end
function T.regular(preset)
    local entry=assert(T.lookup(T.regulars,preset),"Unknown regular temperament")
    return {preset=preset,fifthCents=fifth-comma*entry[3],thirdCents=preset=="marvel" and cents(5/4) or nil,steps=12}
end
function T.factory()
    return {version=1,tonic=0,system="edo",edo=12,mode="chromatic",intervals=cwv.array(),harmonizeRatiosToEdo=false}
end
local profiles={
    modal={"1/1","25/24","9/8","6/5","5/4","4/3","45/32","3/2","8/5","5/3","7/4","15/8"},
    duodene={"1/1","16/15","9/8","6/5","5/4","4/3","45/32","3/2","8/5","5/3","9/5","15/8"},
    ptolemy={[1]="1/1",[3]="9/8",[5]="5/4",[6]="4/3",[8]="3/2",[10]="5/3",[12]="15/8"},
    pythagorean={"1/1","2187/2048","9/8","32/27","81/64","4/3","729/512","3/2","128/81","27/16","16/9","243/128"},
    ["septimal-ji"]={"1/1","16/15","9/8","7/6","5/4","4/3","7/5","3/2","8/5","5/3","7/4","15/8"}}
local minor={dorian=true,phrygian=true,aeolian=true,locrian=true,["minor-pentatonic"]=true}
local natural={0,2,4,5,7,9,11}
local tonicLetter={0,0,1,2,2,3,3,4,5,5,6,6}
local relativeLetter={0,0,1,2,2,3,3,4,5,5,6,6}
local function spell(tonic,offset,mode)
    local rel=relativeLetter[offset+1]
    if (mode=="phrygian" or mode=="locrian") and offset==1 then rel=1 end
    if mode=="locrian" and offset==6 then rel=4 end
    local letter=(tonicLetter[tonic+1]+rel)%7
    local accidental=(tonic+offset-natural[letter+1]+6)%12-6
    return ("CDEFGAB"):sub(letter+1,letter+1)..(accidental<0 and "b" or "#"):rep(math.abs(accidental))
end
local function ratioValue(text)
    local n,d=text:match("^(%d+)/(%d+)$")
    return integer(tonumber(n),1,1e9)/integer(tonumber(d),1,1e9)
end
local function pairText(pair)
    return string.format("%d/%d",integer(pair[1],1,1e9),integer(pair[2],1,1e9))
end
local pcomma,schisma=cents(531441/524288),cents(32805/32768)
local alterations={
    ["werckmeister-iii"]={[0]=pcomma/4,pcomma/4,pcomma/4,[5]=pcomma/4},
    ["kirnberger-iii"]={[0]=comma/4,comma/4,comma/4,comma/4,[6]=schisma},
    vallotti={[0]=pcomma/6,pcomma/6,pcomma/6,pcomma/6,pcomma/6,[11]=pcomma/6},
    ["young-ii"]={[0]=pcomma/6,pcomma/6,pcomma/6,pcomma/6,pcomma/6,pcomma/6}}
function T.grid(d)
    assert(type(d)=="table" and d.version==1 and T.lookup(T.systems,d.system),"Unknown tuning system")
    local tonic=integer(d.tonic or 0,0,11)
    local edo=integer(d.edo or 12,2,9999)
    local intervals=d.intervals or {}
    assert(type(intervals)=="table" and #intervals<=512,"Too many tuning intervals")
    local period=d.periodRatio and cents(ratioValue(pairText(d.periodRatio))) or d.periodCents or 1200
    if d.system=="well" or d.system=="regular" then period=1200 end
    checked(period,1,100000)
    local g={tonic=tonic,system=d.system,edo=edo,period=period,harmonize=d.harmonizeRatiosToEdo==true,
        reference=d.referenceHz and checked(d.referenceHz,1e-8,1e8),rows={}}
    local seen,degreeCents={},{}
    local function add(pitch,name,source,unique)
        degreeCents[#degreeCents+1]=pitch
        pitch=pitch%period
        local key=math.floor(pitch*1e8+.5)
        if key==math.floor(period*1e8+.5) then key,pitch=0,0 end
        if seen[key] then assert(not unique,"Duplicate interval");return end
        seen[key]=true
        assert(type(name)~="string" or #name<=320,"Degree name is too long")
        local keyName=type(name)=="string" and name or spell(tonic,math.floor(pitch/100+.5)%12)
        g.rows[#g.rows+1]={cents=pitch,name=keyName,source=pitch==0 and "1/1" or source}
    end
    if d.system=="preset" then
        local mode=assert(T.lookup(T.modes,d.mode or "chromatic"),"Unknown mode")
        local profile=d.jiPreset or "modal"
        local ratios=assert(profiles[profile],"Unknown JI preset")
        for i=3,#mode do
            local k=mode[i]
            local text=ratios[k+1]
            if not d.jiPreset and d.pitchRatios then text=pairText(d.pitchRatios[k+1])
            elseif profile=="modal" then
                if k==10 and minor[mode[1]] then text="9/5" end
                if k==1 and (mode[1]=="phrygian" or mode[1]=="locrian") then text="16/15" end
                if k==6 and mode[1]=="locrian" then text="64/45" end
            end
            if text and not (profile~="modal" and mode[1]=="aeolian" and (k==9 or k==11)) then
                local name=d.pitchNames and d.pitchNames[k+1]
                add(cents(ratioValue(text)),type(name)=="string" and name~="" and name or spell(tonic,k,mode[1]),text)
            end
        end
    elseif d.system=="well" then
        local tuning=assert(alterations[d.wellPreset or "werckmeister-iii"],"Unknown well temperament")
        local pos=0
        for k=0,11 do
            add(pos%1200,spell(tonic,(k*7)%12),string.format("%.2fc",pos%1200))
            pos=pos+fifth-(tuning[k] or 0)
        end
    elseif d.system=="regular" then
        local t=d.regularTemperament or T.regular("quarter-comma")
        local defaults=T.regular(t.preset)
        local count=integer(t.steps or 12,2,128)
        local first=count==7 and -1 or -((count-1)//2)
        local radius=t.preset=="marvel" and 1 or 0
        local f=checked(t.fifthCents or defaults.fifthCents,.00001,1199.99999)
        local third=radius==1 and checked(t.thirdCents or defaults.thirdCents,.00001,1199.99999) or 0
        local p3=1200+f
        local p5=radius==1 and 2400+third or 4*f
        g.primes={[3]=p3,[5]=p5,[7]=(radius==1 or t.preset=="septimal-meantone") and 2*p3+2*p5-6000 or cents(7)}
        for b=-radius,radius do for a=first,first+count-1 do
            local pitch=(a*f+b*third)%1200
            if math.floor(pitch*1e8+.5)<1200e8 then add(pitch,nil,string.format("%.2fc",pitch)) end
        end end
    elseif d.system=="edo" and #intervals==0 then
        g.equal=edo
    else
        add(0,T.tonics[tonic+1],"1/1")
        for _,v in ipairs(intervals) do
            local pitch,text
            if v.numerator then
                text=pairText({v.numerator,v.denominator});pitch=cents(ratioValue(text))
            elseif v.steps then
                pitch=integer(v.steps,1,edo-1)*period/edo;text=tostring(v.steps).."/"..edo
            else pitch=checked(v.cents,-100000,100000);text=string.format("%.2fc",pitch) end
            if v.scaleDegree then integer(v.scaleDegree,1,9999)
            else assert(pitch>0 and pitch<period,"Interval outside the period") end
            add(pitch,type(v.name)=="string" and v.name~="" and v.name or nil,text,not v.scaleDegree)
        end
    end
    g.count=g.equal or #g.rows
    -- Imported Scala/KBM definitions keep their original degree order for reference-key mapping.
    local m=d.keyboardMapping
    if m then
        if d.system=="well" or d.system=="regular" then
            degreeCents={}
            for _,row in ipairs(g.rows) do degreeCents[#degreeCents+1]=row.cents end
            table.sort(degreeCents)
        end
        local middle=integer(m.middleKey,0,127)
        local key=integer(m.referenceKey,0,127)
        if m.keyFrequencies then
            assert(#m.keyFrequencies==128,"Expected 128 mapped keys")
            g.keyHz={}
            for _,hz in ipairs(m.keyFrequencies) do
                if hz~=cwv.null then g.keyHz[#g.keyHz+1]=checked(hz,1e-8,1e8) end
            end
            assert(#g.keyHz>0,"Empty frequency map")
            table.sort(g.keyHz)
            local f=m.keyFrequencies[middle+1]
            if f~=cwv.null then g.reference=f end
        else
            local degrees=m.degrees
            assert(type(degrees)=="table" and #degrees<=128,"Invalid keyboard mapping")
            local index=key-middle
            if #degrees>0 then
                local mapped=degrees[index%#degrees+1]
                if mapped~=cwv.null then
                    local stride=integer(m.periodDegree or 0,0,9999)
                    index=integer(mapped,-9999,9999)+(index//#degrees)*(stride==0 and (g.equal or #degreeCents) or stride)
                else index=nil end
            end
            if index then
                local size=g.equal or #degreeCents
                local at=index%size
                local offset=g.equal and at*period/g.equal or degreeCents[at+1]
                g.referenceRatio=2^(((index//size)*period+offset)/1200)
                checked(g.referenceRatio,1e-100,1e100)
                g.referenceKey=key
            else g.reference=nil end
        end
    end
    table.sort(g.rows,function(a,b)return a.cents<b.cents end)
    return g
end
function T.row(g,index)
    if g.equal then
        local pitch=index*g.period/g.equal
        return {cents=pitch,name=g.equal==12 and spell(g.tonic,index) or tostring(index),source=string.format("%.2fc",pitch)}
    end
    return g.rows[index+1]
end
function T.root(g,a4)
    if g.referenceRatio then return (g.reference or a4*2^((g.referenceKey-69)/12))/g.referenceRatio end
    return g.reference or a4*2^((g.tonic-9)/12)
end
function T.visibleRows(g,a4,low,high,height,draw)
    if g.keyHz then
        local last=math.huge
        for _,f in ipairs(g.keyHz) do
            local midi=69+12*math.log(f/a4,2)
            local y=(high-midi)*height/(high-low)
            if y>=0 and y<height and last-y>=4 then draw(y);last=y end
        end
        return
    end
    local root=69+12*math.log(T.root(g,a4)/a4,2)
    local first=math.floor((low-root)*100/g.period)*g.count
    local limit=math.ceil((high-root)*100/g.period)*g.count
    local stride=math.max(1,math.ceil((limit-first)/math.max(1,height/4)))
    local last=math.huge
    for i=first-first%stride,limit,stride do
        local degree=i%g.count
        local offset=g.equal and degree*g.period/g.equal or g.rows[degree+1].cents
        local midi=root+((i//g.count)*g.period+offset)/100
        local y=(high-midi)*height/(high-low)
        if y>=0 and y<height and last-y>=4 then draw(y);last=y end
    end
end
function T.snap(hz,g,a4)
    if g.keyHz then
        local lo,hi=1,#g.keyHz
        while lo<hi do
            local mid=(lo+hi)//2
            if g.keyHz[mid]<hz then lo=mid+1 else hi=mid end
        end
        local left,right=g.keyHz[math.max(1,lo-1)],g.keyHz[lo]
        return hz*hz<=left*right and left or right
    end
    local root=T.root(g,a4)
    local position=cents(hz/root)
    local pitch
    if g.equal then pitch=math.floor(position*g.equal/g.period+.5)*g.period/g.equal
    else
        local cycle=math.floor(position/g.period)
        local at=position-cycle*g.period
        local lo,hi=1,#g.rows+1
        while lo<hi do
            local mid=(lo+hi)//2
            if g.rows[mid].cents<at then lo=mid+1 else hi=mid end
        end
        local left=lo>1 and g.rows[lo-1].cents or g.rows[#g.rows].cents-g.period
        local right=g.rows[lo] and g.rows[lo].cents or g.period
        pitch=cycle*g.period+(at-left<=right-at+1e-10 and left or right)
    end
    return root*2^(pitch/1200)
end
function T.relative(parent,n,d,g,a4)
    if not g or not g.harmonize then return parent*(n/d) end
    local offset=cents(n/d)
    if g.system=="edo" then
        offset=math.floor(offset*g.edo/g.period+.5)*g.period/g.edo
    elseif g.system=="regular" then
        for prime,tempered in pairs(g.primes) do
            local power=0
            while n%prime==0 do n=n//prime;power=power+1 end
            while d%prime==0 do d=d//prime;power=power-1 end
            offset=offset+power*(tempered-cents(prime))
        end
    elseif g.system=="well" then
        local pos=cents(parent/T.root(g,a4))
        local best,key=math.huge,0
        for i,row in ipairs(g.rows) do
            local cycle=math.floor((pos-row.cents)/1200+.5)
            local distance=math.abs(pos-row.cents-cycle*1200)
            if distance<best then best,key=distance,cycle*12+i-1 end
        end
        local target=key+math.floor(offset/100+.5)
        offset=((target//12)-(key//12))*1200+g.rows[target%12+1].cents-g.rows[key%12+1].cents
    else return T.snap(parent*n/d,g,a4) end
    return parent*2^(offset/1200)
end
function T.editIntervals(text,system)
    local rows=cwv.array()
    for token in text:gmatch("[^,%s;]+") do
        assert(#rows<512,"Too many tuning intervals")
        local n,d=token:match("^(%d+)/(%d+)$")
        if n then
            assert(system=="ratio","Expected a step or cent value")
            rows[#rows+1]={numerator=integer(tonumber(n),1,1e9),denominator=integer(tonumber(d),1,1e9)}
        elseif system=="edo" then rows[#rows+1]={steps=integer(tonumber(token),1,9998)}
        else
            assert(system=="cents","Expected a frequency ratio")
            rows[#rows+1]={cents=checked(tonumber((token:gsub("c$",""))),1e-6,100000)}
        end
    end
    return rows
end
function T.intervalText(d)
    local text={}
    for i,v in ipairs(d.intervals or {}) do
        text[i]=v.numerator and pairText({v.numerator,v.denominator}) or tostring(v.steps or v.cents)
    end
    return table.concat(text,", ")
end
return T
