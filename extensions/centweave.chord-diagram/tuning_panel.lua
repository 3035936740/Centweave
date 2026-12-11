-- Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
local T=require("tuning")
local ui,tr=cwv.ui,cwv.localize
local tonics={}
for i,name in ipairs(T.tonics) do tonics[i]={i-1,name} end

local function selectMenu(id,options,value,x,y,width,height)
    local cols=options==tonics and 3 or 1
    local menuWidth=cols==3 and 186 or math.max(width,180)
    ui.popup(id,x,y,width,height,menuWidth,math.ceil(#options/cols)*24+8,false,function(pw)
        for i,item in ipairs(options) do
            local col=(i-1)%cols
            if ui.button(id..i,tr(item[2]),col*pw/cols,((i-1)//cols)*24,pw/cols,24,true,
                item[1]==value and "accent" or "flat") then
                value=item[1];ui.close_popup()
            end
        end
    end)
    return value
end
local function field(id,title,options,value,x,y,width)
    local selected=T.lookup(options,value)
    ui.label(tr(title),x,y,width,16,ui.color("dim"),12)
    local top=y+17
    if ui.button(id,"",x,top,width,25) then ui.open_popup(id) end
    ui.label(selected and tr(selected[2]) or "—",x+9,top,width-31,25)
    ui.triangle(x+width-19,top+11,x+width-11,top+11,x+width-15,top+15,ui.color("dim"))
    return selectMenu(id,options,value,x,top,width,25)
end
local function tuningName(d,grid)
    local options,value
    if d.system=="preset" then options,value=T.modes,d.mode or "chromatic"
    elseif d.system=="well" then options,value=T.wells,d.wellPreset or "werckmeister-iii"
    elseif d.system=="regular" then options,value=T.regulars,d.regularTemperament and d.regularTemperament.preset or "quarter-comma"
    elseif d.system=="edo" then
        return string.format(grid and math.abs(grid.period-1200)<1e-7 and "%d EDO" or tr("%d equal divisions"),d.edo or 12)
    else options,value=T.systems,d.system end
    return tr(T.lookup(options,value)[2])
end
local function tonicInk(accent,fieldColor)
    local function lightness(rgb)
        return ((rgb>>16&255)*299+(rgb>>8&255)*587+(rgb&255)*114)/1000
    end
    return math.abs(lightness(accent)-lightness(fieldColor))>=100 and accent or ui.color("bright")
end
local function tuningHeader(d,grid,w)
    local x,y,width,height=14,12,w-28,76
    local tonic=d.tonic or 0
    local accent,dim,surface=ui.color("accent"),ui.color("dim"),ui.color("field")
    ui.fill(x,y,width,height,surface,3)
    ui.fill(x,y+4,3,height-8,accent)
    if ui.button("tonic","",x+4,y,83,height,true,"flat") then ui.open_popup("tonic") end
    ui.label(tr("Tonic"),x+15,y+8,64,18,dim,12)
    ui.label(T.tonics[tonic+1],x+14,y+26,49,39,tonicInk(accent,surface),29)
    ui.triangle(x+63,y+43,x+71,y+43,x+67,y+47,dim)
    ui.fill(x+88,y+12,1,height-24,ui.color("border"))
    local left,right=x+106,x+width-16
    local compact=width<570
    local infoWidth=compact and 0 or math.min(175,math.floor((right-left)*.42))
    ui.label(tuningName(d,grid),left,y+(compact and 2 or 7),right-left-infoWidth-6,33,ui.color("bright"),compact and 18 or 20)
    if grid then
        local period=string.format("%.2f",grid.period):gsub("%.?0+$","")
        local info=string.format(tr("%d degrees · %s c period"),grid.count,period)
        if compact then ui.label(info,left,y+31,right-left,17,dim,12)
        else ui.label(info,right-infoWidth,y+9,infoWidth,30,dim,12,"right") end
        local axis=y+(compact and 59 or 54)
        ui.fill(left,axis,right-left,1,dim)
        -- Show actual spacing within one period, including unequal intervals.
        local stride=math.max(1,math.ceil(grid.count/math.max(1,(right-left)/5)))
        for i=stride,grid.count-1,stride do
            local fraction=grid.equal and i/grid.equal or grid.rows[i+1].cents/grid.period
            ui.fill(left+math.floor(fraction*(right-left)),axis-4,1,9,ui.color("text"))
        end
        ui.fill(left,axis-7,2,15,accent)
        ui.fill(right-2,axis-7,2,15,accent)
    end
    return selectMenu("tonic",tonics,tonic,x+4,y,83,height)
end
local function degreePreview(grid,page,problem,x,y,width,height)
    local dim,bright,accent=ui.color("dim"),ui.color("bright"),ui.color("accent")
    local surface,text=ui.color("field"),ui.color("text")
    local rootInk=tonicInk(accent,surface)
    ui.label(tr("Scale degrees"),x,y,width-90,21,bright,14)
    if problem then
        local text=tr(problem:match("^%s*(.-)%s*$"))
        ui.label(text,x,y+28,width,height-28,ui.color("red"),13)
        if ui.region("tuning-error",x,y+28,width,height-28).hovered then ui.hint(text) end
        return 0
    end
    if not grid then return 0 end
    local gap=4
    local cols=width>=365 and 3 or 2
    local available=math.max(23,height-25)
    local maxRows=math.max(1,math.min(12,math.floor((available+gap)/27)))
    local perPage=maxRows*cols
    local pages=(grid.count+perPage-1)//perPage
    page=math.max(0,math.min(page,pages-1))
    if pages>1 then
        local right=x+width
        if ui.button("prev","<",right-100,y-1,23,22,page>0,"flat") then page=page-1 end
        ui.label(string.format("%d/%d",page+1,pages),right-77,y-1,54,22,dim,12,"center")
        if ui.button("next",">",right-23,y-1,23,22,page+1<pages,"flat") then page=page+1 end
    end
    local rows=math.min(maxRows,(grid.count+cols-1)//cols)
    local cellH=math.min(34,math.floor((available+gap)/rows)-gap)
    local cellW=math.floor((width-(cols-1)*gap)/cols)
    local begin=page*perPage
    for index=begin,math.min(begin+perPage,grid.count)-1 do
        local row=T.row(grid,index)
        local col=x+((index-begin)%cols)*(cellW+gap)
        local top=y+25+((index-begin)//cols)*(cellH+gap)
        ui.fill(col,top,cellW,cellH,surface,2)
        if index==0 then ui.fill(col,top+3,2,cellH-6,accent) end
        ui.label(row.name or tostring(index),col+8,top,cellW*.48-8,cellH,index==0 and rootInk or bright,15)
        ui.label(row.source,col+cellW*.48,top,cellW*.52-7,cellH,text,12,"right")
    end
    return page
end
local function copy(t)
    local result={}
    for k,v in pairs(t) do result[k]=v end
    return result
end
local function message(err) return tostring(err):match("([^:]+)$") or tostring(err) end

return function(settings,persist)
    local draft,intervals,intervalError,page,preview,problem,notice
    local cachedSource,cachedGrid
    local function rebuild()
        if intervalError then preview,page,problem,notice=nil,0,intervalError,nil;return end
        local ok,result=pcall(T.grid,draft)
        preview,problem=ok and result or nil,not ok and message(result) or nil
        page,notice=0,nil
    end
    local function stage(d)
        draft=copy(d)
        if d.regularTemperament then draft.regularTemperament=copy(d.regularTemperament) end
        intervals,intervalError=T.intervalText(d),nil
        rebuild()
    end
    cwv.command("tuning-open","Tuning settings","",function()
        local d=cwv.project.get("/extensionSettings")[cwv.id] or settings.defaultTuning or T.factory()
        stage(d)
        cwv.show("tuning",true)
    end)
    cwv.command("tuning-file","Tuning file","",function(d)
        cwv.preset_file("jituning",type(d)=="table" and d or nil)
    end)
    local function apply(d)
        T.grid(d)
        cwv.project.patch(cwv.array{{op="add",path="/extensionSettings/"..cwv.id,value=d}})
    end
    cwv.on("extension."..cwv.id..".preset-imported",function(d)
        local ok,err=pcall(apply,d)
        if ok then stage(d);notice="Tuning imported"
        else notice=nil;problem=message(err) end
    end)
    cwv.command("tuning-apply","Apply","",function(d)
        local ok,err=pcall(apply,d)
        if ok then cwv.show("tuning",false) else notice=nil;problem=message(err) end
    end)
    cwv.command("tuning-default","Set as default","",function(d)
        T.grid(d)
        settings.defaultTuning=d
        persist()
        notice="Default tuning saved"
    end)
    cwv.on("project.opened",function() cwv.show("tuning",false) end)
    cwv.on("project.new",function() cwv.show("tuning",false) end)
    cwv.panel("tuning","Tuning settings",function(w,h)
        if not draft then return end
        local function change(key,v)
            if draft[key]~=v then draft[key]=v;rebuild() end
        end
        local x,gap=14,22
        local width=math.min(330,math.floor((w-2*x-gap)*.46))
        local top=99
        local footer=h-40
        local optionsY=footer-35
        local bodyH=optionsY-top-9
        local step=math.max(43,math.min(52,math.floor(bodyH/4)))
        local function number(id,title,value,left,y,space,low,high,increment,decimals)
            ui.label(tr(title),left,y,space,16,ui.color("dim"),12)
            return ui.number(id,left,y+17,space,25,value,low,high,increment,decimals)
        end
        local tonic=tuningHeader(draft,preview,w)
        if tonic~=(draft.tonic or 0) then change("tonic",tonic) end
        local system=field("system","Tuning system",T.systems,draft.system,x,top,width)
        if system~=draft.system then
            local d=T.factory()
            d.tonic,d.system,d.edo=draft.tonic,system,draft.edo or 12
            if system=="ratio" then d.intervals=T.editIntervals("5/4, 3/2",system)
            elseif system=="cents" then d.intervals=T.editIntervals("400, 700",system)
            elseif system=="regular" then d.regularTemperament=T.regular("quarter-comma") end
            stage(d)
        end
        local y=top+step
        if system=="preset" then
            local mode=field("mode","Mode",T.modes,draft.mode or "chromatic",x,y,width)
            if mode~=(draft.mode or "chromatic") then draft.pitchRatios,draft.pitchNames=nil,nil;change("mode",mode) end
            local profile=field("profile","JI preset",T.profiles,draft.jiPreset or "modal",x,y+step,width)
            if profile~=(draft.jiPreset or "modal") then
                draft.jiPreset=profile~="modal" and profile or nil
                draft.pitchRatios,draft.pitchNames=nil,nil;rebuild()
            end
        elseif system=="well" then
            local preset=field("well","Preset",T.wells,draft.wellPreset or "werckmeister-iii",x,y,width)
            if preset~=(draft.wellPreset or "werckmeister-iii") then change("wellPreset",preset) end
        elseif system=="regular" then
            local reg=draft.regularTemperament or T.regular("quarter-comma")
            local preset=field("regular","Preset",T.regulars,reg.preset,x,y,width)
            if preset~=reg.preset then reg=T.regular(preset);draft.regularTemperament=reg;rebuild() end
            local function parameter(key,title,left,fieldY,space,low,high,increment,decimals)
                local v,edited=number(key,title,reg[key],left,fieldY,space,low,high,increment,decimals)
                if edited then reg[key]=v;draft.regularTemperament=reg;rebuild() end
            end
            y=y+step
            local intervalW=reg.preset=="marvel" and math.floor((width-8)/2) or width
            parameter("fifthCents","Fifth (cents)",x,y,intervalW,.001,1199.999,.01,4)
            if reg.preset=="marvel" then parameter("thirdCents","Third (cents)",x+intervalW+8,y,intervalW,.001,1199.999,.01,4) end
            parameter("steps","Chain length",x,y+step,width,2,128,1,0)
        else
            if system=="edo" then
                local value,edited=number("edo","Equal divisions",draft.edo or 12,x,y,width,2,9999,1,0)
                if edited then change("edo",math.floor(value+.5)) end
                y=y+step
            end
            local title=system=="edo" and "Steps (all if empty)" or system=="ratio" and "Frequency ratios" or "Intervals (cents)"
            ui.label(tr(title),x,y,width,16,ui.color("dim"),12)
            local edited
            intervals,edited=ui.text_field("intervals",x,y+17,width,25,intervals)
            if edited then
                local ok,result=pcall(T.editIntervals,intervals,system)
                if ok then draft.intervals=result;intervalError=nil else intervalError=message(result) end
                rebuild()
            end
        end
        local previewX=x+width+gap
        ui.fill(previewX-gap/2,top+3,1,bodyH-3,ui.color("border"))
        page=degreePreview(preview,page,problem,previewX,top,w-x-previewX,bodyH)
        local advancedWidth=math.min(160,math.floor(w*.28))
        local advancedX=w-x-advancedWidth
        local harmonize,changed=ui.checkbox("harmonize",tr("Fit new ratio intervals to this tuning"),x,optionsY,advancedX-x-8,24,
            draft.harmonizeRatiosToEdo==true)
        if changed then change("harmonizeRatiosToEdo",harmonize) end
        if ui.button("reference-options",tr("Period and reference"),advancedX,optionsY,advancedWidth,24,true,"flat") then
            ui.open_popup("reference-options")
        end
        ui.triangle(w-x-9,optionsY+11,w-x-3,optionsY+11,w-x-6,optionsY+15,ui.color("dim"))
        local editablePeriod=system~="regular" and system~="well"
        ui.popup("reference-options",advancedX,optionsY,advancedWidth,24,258,editablePeriod and 113 or 61,false,function(pw)
            local fieldY=3
            if editablePeriod then
                local value,edited=number("period","Period (cents)",draft.periodCents or (preview and preview.period) or 1200,4,fieldY,pw-8,1,100000,.1,3)
                if edited then draft.periodRatio=nil;change("periodCents",value) end
                fieldY=fieldY+52
            end
            local value,edited=number("reference","Reference Hz (0 = auto)",draft.referenceHz or 0,4,fieldY,pw-8,0,40000,.01,3)
            if edited then change("referenceHz",value>0 and value or nil) end
        end)
        ui.fill(0,footer-5,w,1,ui.color("border"))
        if ui.button("import",tr("Import"),x,footer+3,62,26,true,"flat") then cwv.run("tuning-file") end
        if ui.button("export",tr("Export"),x+64,footer+3,62,26,preview~=nil,"flat") then cwv.run("tuning-file",draft) end
        if notice then ui.label(tr(notice),x+136,footer+3,w-385,26,ui.color("text"),12) end
        if ui.button("default",tr("Set as default"),w-x-214,footer+3,110,26,preview~=nil,"flat") then cwv.run("tuning-default",draft) end
        if ui.button("apply",tr("Apply"),w-x-96,footer+1,96,30,preview~=nil,"accent") then cwv.run("tuning-apply",draft) end
    end,656,398,"piano-roll",530,380)
    return function(state)
        local source=state.editorSettings or settings.defaultTuning or false
        if source~=cachedSource then
            local ok,result=pcall(function()
                return T.grid(type(source)=="string" and cwv.json_decode(source) or source or T.factory())
            end)
            cachedSource,cachedGrid=source,ok and result or T.grid(T.factory())
            if not ok then settings.editError=message(result) end
        end
        return cachedGrid,source~=false
    end
end
