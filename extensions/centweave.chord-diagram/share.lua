-- Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
-- Read the published Nafchanaphata URL format locally. Dictionary symbols in
-- JSONCrush may be non-ASCII; percent escapes encode UTF-8, not form data.
local invalid = "Invalid Nafchanaphata share link or score."
local tooLarge = "Score exceeds the import limit."
local function check(ok) if not ok then error(invalid, 0) end end
local maxBytes = 1024 * 1024
local function unpackLink(link)
    local query = link:match("^%s*https?://rtt398%.github%.io/nafchanaphata/?%?([^#%s]+)%s*$")
    check(query and query:sub(-1) == "_")
    query = query:sub(1,-2)
    check(not query:gsub("%%%x%x", ""):find("%%"))
    query = query:gsub("%%(%x%x)", function(pair) return string.char(tonumber(pair,16)) end)
    local body, keys = query:match("^(.-)\1([^\1]*)$")
    if not body then check(not query:find("\1",1,true)); body, keys = query, "" end
    check(#keys <= 448)
    for _, cp in utf8.codes(keys) do
        check(cp >= 32 and cp <= 255)
        local token = utf8.char(cp)
        local escaped = token:gsub("%W", "%%%0")
        local suffix = body:match("^.*" .. escaped .. "()")
        check(suffix)
        local definition = body:sub(suffix)
        local prefix = body:sub(1,suffix-#token-1)
        local _, count = prefix:gsub(escaped,"")
        if #prefix + count * (#definition - #token) > maxBytes then error(tooLarge,0) end
        body = prefix:gsub(escaped,function() return definition end)
    end
    -- Each swap is simultaneous, including the two multi-character swaps.
    body = body:gsub("[{(})]", {["{"]="(",["("]="{",["}"]=")",[")"]="}"})
    -- The delimiter is forbidden in the original JSONCrush input.
    body = body:gsub(",'","\1"):gsub("~",",'"):gsub("\1","~")
    body = body:gsub("':","\1"):gsub("!","':"):gsub("\1","!")
    body = body:gsub("[\"']", {['"']="'",["'"]='"'})
    return cwv.json_decode(body)
end

local ticks = 192
local maxTick = ticks * 1000000
local ratios = {2, 3/2, 5/4, 7/4, 11/4, 13/4, 17/4}
local function beat(t) return {n=tostring(t), d=tostring(ticks)} end
local function integer(v, min, max)
    check(type(v) == "number" and math.tointeger(v) and v >= min and v <= max)
    return math.tointeger(v)
end

return function(link)
    local score = unpackLink(link)
    check(type(score) == "table" and getmetatable(score) ~= "array")
    check(not next(score) or score.n or score.s)
    local changes = {}
    local function set(path, value)
        changes[#changes+1] = {op="add", path=path, value=value}
    end
    local notes, lastTick = cwv.array(), 0
    local function visit(list, parent, rootTick, inheritedDelay, parentHz)
        check(getmetatable(list) == "array")
        for i, item in ipairs(list) do
            check(type(item) == "table")
            local id = parent and (parent .. "." .. (i-1)) or ("r" .. (i-1))
            local root, delay, nominal, dim = rootTick, 0, nil, nil
            if parent then
                dim = integer(item.i or 0,-7,7)
                local ratio = ratios[math.abs(dim)] or 1
                nominal = parentHz * (dim < 0 and 1/ratio or ratio)
                delay = integer(item.d or 0,-maxTick,maxTick)
                if delay == 0 then delay = inheritedDelay end
            else
                root = integer(item.x or 0,0,maxTick)
                nominal = integer(item.h,1,math.maxinteger)/16
            end
            local hz = item.h and integer(item.h,1,math.maxinteger)/16 or nominal
            local duration = integer(item.l,1,maxTick)
            local start = integer(root+delay,0,maxTick-duration)
            local volume = tonumber(item.v or 0)
            check(volume and volume >= -50 and volume <= 50 and hz > 0 and hz < math.huge)
            check(item.m == nil or type(item.m) == "boolean")
            notes[#notes+1] = {id=id, channelId="piano", start=beat(start), duration=beat(duration),
                pitch={binding="absolute",value=hz}, velocity=(50+volume)/100, muted=item.m,
                diagramParent=parent, diagramInterval=dim}
            lastTick = math.max(lastTick,start+duration)
            if item.s then visit(item.s,id,root,delay,nominal) end
        end
    end
    if score.n then visit(score.n,nil,0,0,0) end
    if score.s then
        check(type(score.s) == "table")
        local ms, tonic = tonumber(score.s.b), tonumber(score.s.t)
        if ms then check(ms > 0); set("/bpm",60000/ms) end
        if tonic then check(tonic > 0); set("/tuning/rootCents",1200*math.log(tonic/440,2)) end
        local a = integer(score.s.s or 0,0,maxTick)
        local b = integer(score.s.e or 0,0,maxTick)
        if b > a then
            set("/loopRange",true); set("/loopStart",beat(a)); set("/loopEnd",beat(b))
            lastTick = math.max(lastTick,b)
        elseif a ~= b then error(invalid,0) end
    end
    set("/patterns/0/name","Nafchanaphata")
    set("/patterns/0/notes",notes)
    if lastTick > 0 then set("/clips/0/length",beat(lastTick)) end
    return changes
end
