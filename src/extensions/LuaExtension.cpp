// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "extensions/LuaExtension.h"
#include "core/Model.h"
#include "ui/ManagedPackFile.h"
#include "ui/ThemePack.h"
#include <lauxlib.h>
#include <lualib.h>
#include <SDL3/SDL_misc.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <stdexcept>

namespace cw::extensions {
namespace {
constexpr std::size_t memoryLimit = 64 * 1024 * 1024;
char nullToken, arrayToken, moduleCache;
std::string stringArg(lua_State *L, int at, std::size_t max = 1024) {
    if (lua_type(L, at) != LUA_TSTRING) throw std::runtime_error("Expected a string.");
    std::size_t size;
    const char *s = lua_tolstring(L, at, &size);
    if (size > max) throw std::runtime_error("String is too long.");
    return {s, size};
}
void pushString(lua_State *L, std::string_view s) { lua_pushlstring(L, s.data(), s.size()); }
gui::LineCap lineCapArg(lua_State *L,int at) {
    if(lua_type(L,at)==LUA_TSTRING && stringArg(L,at)=="horizontal")return gui::LineCap::Horizontal;
    return lua_toboolean(L,at)?gui::LineCap::Flat:gui::LineCap::Round;
}
gui::Icon iconArg(lua_State *L, int at) {
    using gui::Icon;
    if (lua_isnoneornil(L, at)) return Icon::None;
    const auto name = stringArg(L, at, 32);
    static constexpr std::pair<std::string_view, Icon> icons[] = {
        {"none", Icon::None}, {"tuning", Icon::Tuning}, {"tempo", Icon::Tempo}, {"piano-roll", Icon::PianoRoll},
        {"wave", Icon::Wave}, {"spectrum", Icon::Spectrum}, {"midi", Icon::Midi}, {"gear", Icon::Gear},
        {"play",Icon::Play},{"trash",Icon::Trash},{"copy",Icon::Duplicate},{"mute",Icon::Mute},
        {"up",Icon::ChevronUp},{"down",Icon::ChevronDown}
    };
    for (const auto &[key, icon] : icons) if (key == name) return icon;
    throw std::runtime_error("Unknown workspace extension icon.");
}
double number(lua_State *L, int at) {
    auto value = luaL_checknumber(L, at);
    if (!std::isfinite(value)) throw std::runtime_error("Expected a finite number.");
    return value;
}
float coordinate(lua_State *L, int at) {
    const auto value = number(L, at);
    if (std::abs(value) > 1000000) throw std::runtime_error("UI coordinate is out of range.");
    return float(value);
}
void pushJson(lua_State *L, const Json &j, unsigned depth = 0) {
    if (depth > 64 || !lua_checkstack(L, 5)) throw std::runtime_error("Data exceeds the Lua stack limit.");
    if (j.is_null()) lua_pushlightuserdata(L, &nullToken);
    else if (j.is_boolean()) lua_pushboolean(L, j.get<bool>());
    else if (j.is_number_integer()) lua_pushinteger(L, j.get<lua_Integer>());
    else if (j.is_number_float()) lua_pushnumber(L, j.get<double>());
    else if (j.is_string()) pushString(L, j.get_ref<const std::string &>());
    else if (j.is_array()) {
        lua_createtable(L, int(j.size()), 0);
        lua_rawgetp(L, LUA_REGISTRYINDEX, &arrayToken);
        lua_setmetatable(L, -2);
        lua_Integer index = 0;
        for (const auto &v : j) { pushJson(L, v, depth + 1); lua_rawseti(L, -2, ++index); }
    } else {
        lua_createtable(L, 0, int(j.size()));
        for (const auto &[key, v] : j.items()) { pushString(L, key); pushJson(L, v, depth + 1); lua_rawset(L, -3); }
    }
}
Json readJson(lua_State *L, int at, unsigned &remaining, unsigned depth = 0) {
    if (!remaining || depth > 48 || !lua_checkstack(L, 5)) throw std::runtime_error("Data is cyclic or too large.");
    --remaining;
    at = lua_absindex(L, at);
    switch (lua_type(L, at)) {
    case LUA_TNONE: case LUA_TNIL: return nullptr;
    case LUA_TLIGHTUSERDATA: if (lua_touserdata(L, at) == &nullToken) return nullptr; break;
    case LUA_TBOOLEAN: return bool(lua_toboolean(L, at));
    case LUA_TNUMBER: return lua_isinteger(L, at) ? Json(lua_tointeger(L, at)) : Json(number(L, at));
    case LUA_TSTRING: return stringArg(L, at, 2 * 1024 * 1024);
    case LUA_TTABLE: {
        bool numeric = false, named = false;
        if (lua_getmetatable(L, at)) {
            lua_rawgetp(L, LUA_REGISTRYINDEX, &arrayToken);
            numeric = lua_rawequal(L, -1, -2) != 0;
            lua_pop(L, 2);
        }
        // Detect mixed or sparse keys before allocating an indexed array.
        std::size_t count = 0, length = lua_rawlen(L, at);
        lua_pushnil(L);
        while (lua_next(L, at)) {
            if (++count > remaining) throw std::runtime_error("Too many table entries.");
            if (lua_isinteger(L, -2)) {
                numeric = true;
                auto index = lua_tointeger(L, -2);
                if (index < 1 || std::uint64_t(index) > length) throw std::runtime_error("Expected a dense Lua array.");
            } else if (lua_type(L, -2) == LUA_TSTRING) named = true;
            else throw std::runtime_error("Invalid table key.");
            lua_pop(L, 1);
        }
        if (numeric && (named || count != length)) throw std::runtime_error("Mixed or sparse Lua table.");
        Json result = numeric ? Json::array() : Json::object();
        if (numeric) {
            for (std::size_t i = 1; i <= length; ++i) {
                lua_rawgeti(L, at, lua_Integer(i));
                result.push_back(readJson(L, -1, remaining, depth + 1));
                lua_pop(L, 1);
            }
        } else {
            lua_pushnil(L);
            while (lua_next(L, at)) {
                auto key = stringArg(L, -2);
                result[key] = readJson(L, -1, remaining, depth + 1);
                lua_pop(L, 1);
            }
        }
        return result;
    }
    default: break;
    }
    throw std::runtime_error("Expected a JSON-compatible Lua value.");
}
Json value(lua_State *L, int at) {
    unsigned remaining = 65536;
    return readJson(L, at, remaining);
}
enum Op {
    On, RegisterCommand, RegisterPanel, RegisterSurface, RegisterLayout, Run, Show, Action, Context, NewId, Asset, Emit, Array, Module,
    ReadProject, PatchProject, SelectedNotes, Retune, Localize, ReadState, WriteState, Meter, DecodeJson, SnapRoll, RollTimeStep, PresetFile,
    Popup, OpenPopup, ClosePopup, Polyline, Triangle, Ring, IconButton, Hint, WebLink,
    Label, Button, Checkbox, Slider, Number, TextField, Fill, Stroke, Gradient, Line, Image, Region, Mouse, ThemeColor, Redraw
};
struct Function { const char *name; Op op; };
int callProtected(lua_State *L, lua_CFunction function) {
    lua_pushcfunction(L, [](lua_State *state) -> int {
        const auto *error = lua_type(state, 1) == LUA_TSTRING ? lua_tostring(state, 1) : "Extension raised an error.";
        luaL_traceback(state, state, error, 1);
        return 1;
    });
    const int trace = lua_gettop(L);
    lua_pushcfunction(L, function);
    const int result = lua_pcall(L, 0, 0, trace);
    lua_remove(L, trace);
    return result;
}
} // namespace

LuaExtension::LuaExtension(WorkspaceExtensions &manager, const Manifest &m, std::filesystem::path dir)
    : id(m.id), manager_(manager), directory_(std::move(dir)), entry_(m.entry) {
    L_ = lua_newstate(allocate, this);
    if (!L_) throw std::bad_alloc();
    *static_cast<LuaExtension **>(lua_getextraspace(L_)) = this;
}
LuaExtension::~LuaExtension() { if (L_) lua_close(L_); }
void *LuaExtension::allocate(void *ud, void *ptr, std::size_t old, std::size_t size) {
    auto &used = static_cast<LuaExtension *>(ud)->allocated_;
    if (!ptr) old = 0;
    if (!size) { used -= old; std::free(ptr); return nullptr; }
    if (size > memoryLimit - (used - old)) return nullptr;
    auto *result = std::realloc(ptr, size);
    if (result) used = used - old + size;
    return result;
}
LuaExtension &LuaExtension::self(lua_State *L) {
    return **static_cast<LuaExtension **>(lua_getextraspace(L));
}
void LuaExtension::budget(bool loading) {
    steps_ = loading ? 2000 : 300;
    hostCalls_ = 0;
    projectCalls_ = 0;
    exhausted_ = false;
    deadline_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(loading ? 750 : 80);
    lua_sethook(L_, count, LUA_MASKCOUNT, 1000);
}
void LuaExtension::count(lua_State *L, lua_Debug *) {
    auto &vm = self(L);
    if (vm.exhausted_ || --vm.steps_ == 0 || std::chrono::steady_clock::now() > vm.deadline_) {
        vm.exhausted_ = true;
        luaL_error(L, "Extension callback exceeded its execution budget.");
    }
}
int LuaExtension::protectedCall(lua_State *L) {
    int nargs = lua_gettop(L);
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_call(L, nargs, LUA_MULTRET);
    if (self(L).exhausted_) return luaL_error(L, "Extension callback exceeded its execution budget.");
    return lua_gettop(L);
}
void LuaExtension::checkResult(int result) {
    if (result == LUA_OK) return;
    const auto *message = lua_type(L_, -1) == LUA_TSTRING ? lua_tostring(L_, -1) : nullptr;
    std::string issue = message ? std::string(message).substr(0, 8192) : "Extension raised an error.";
    lua_pop(L_, 1);
    throw std::runtime_error(issue);
}
void LuaExtension::load() {
    registering_ = true;
    budget(true);
    checkResult(callProtected(L_, initialize));
    registering_ = false;
}
int LuaExtension::initialize(lua_State *L) {
    try {
        auto &vm = self(L);
        for (auto [name, open] : {std::pair<const char *, lua_CFunction>{"_G", luaopen_base},
                {LUA_TABLIBNAME, luaopen_table}, {LUA_STRLIBNAME, luaopen_string},
                {LUA_MATHLIBNAME, luaopen_math}, {LUA_UTF8LIBNAME, luaopen_utf8}}) {
            luaL_requiref(L, name, open, 1);
            lua_pop(L, 1);
        }
        for (auto name : {"load", "loadfile", "dofile", "collectgarbage", "print", "warn"}) {
            lua_pushnil(L); lua_setglobal(L, name);
        }
        for (auto name : {"pcall", "xpcall"}) {
            lua_getglobal(L, name); lua_pushcclosure(L, protectedCall, 1); lua_setglobal(L, name);
        }
        // Table finalizers can execute during VM teardown, outside normal callbacks.
        lua_getglobal(L, "setmetatable");
        lua_pushcclosure(L, [](lua_State *s) -> int {
            if (lua_istable(s, 2)) {
                lua_pushliteral(s, "__gc"); lua_rawget(s, 2);
                if (!lua_isnil(s, -1)) return luaL_error(s, "Table finalizers are unavailable.");
                lua_pop(s, 1);
            }
            lua_settop(s, 2); lua_pushvalue(s, lua_upvalueindex(1)); lua_insert(s, 1); lua_call(s, 2, 1);
            return 1;
        }, 1);
        lua_setglobal(L, "setmetatable");
        lua_newtable(L);
        lua_pushliteral(L, "array"); lua_setfield(L, -2, "__metatable");
        lua_rawsetp(L, LUA_REGISTRYINDEX, &arrayToken);
        lua_newtable(L); lua_rawsetp(L, LUA_REGISTRYINDEX, &moduleCache);
        const auto bind = [&](std::initializer_list<Function> functions) {
            for (auto f : functions) { lua_pushinteger(L, f.op); lua_pushcclosure(L, binding, 1); lua_setfield(L, -2, f.name); }
        };
        lua_pushinteger(L, Module); lua_pushcclosure(L, binding, 1); lua_setglobal(L, "require");
        lua_newtable(L);
        bind({{"on",On},{"command",RegisterCommand},{"panel",RegisterPanel},{"surface",RegisterSurface},{"layout",RegisterLayout},{"run",Run},{"show",Show},
              {"action",Action},{"context",Context},{"new_id",NewId},{"asset",Asset},{"emit",Emit},{"array",Array},{"meter",Meter},
              {"localize",Localize},{"json_decode",DecodeJson},{"roll_snap",SnapRoll},{"roll_time_step",RollTimeStep}});
        lua_pushinteger(L, 1); lua_setfield(L, -2, "api_version");
        pushString(L, vm.id); lua_setfield(L, -2, "id");
        lua_pushlightuserdata(L, &nullToken); lua_setfield(L, -2, "null");
        lua_newtable(L); bind({{"get",ReadProject},{"patch",PatchProject},{"selected_notes",SelectedNotes},{"retune",Retune}});
        lua_setfield(L, -2, "project");
        lua_newtable(L); bind({{"read",ReadState},{"write",WriteState}}); lua_setfield(L, -2, "storage");
        lua_pushinteger(L,PresetFile);lua_pushcclosure(L,binding,1);lua_setfield(L,-2,"preset_file");
        lua_newtable(L); bind({{"label",Label},{"button",Button},{"checkbox",Checkbox},{"slider",Slider},{"number",Number},
            {"text_field",TextField},{"fill",Fill},{"stroke",Stroke},{"gradient",Gradient},{"line",Line},{"image",Image},{"region",Region},
            {"mouse",Mouse},{"color",ThemeColor},{"redraw",Redraw},{"popup",Popup},{"open_popup",OpenPopup},
            {"close_popup",ClosePopup},{"polyline",Polyline},{"triangle",Triangle},{"ring",Ring},
            {"icon_button",IconButton},{"hint",Hint},{"web_link",WebLink}}); lua_setfield(L, -2, "ui");
        lua_setglobal(L, "cwv");
        auto source = readAsset(vm.directory_, vm.entry_, 2 * 1024 * 1024);
        if (luaL_loadbufferx(L, source.data(), source.size(), ("@" + vm.id + "/" + vm.entry_).c_str(), "t") != LUA_OK)
            return lua_error(L);
        lua_call(L, 0, 0);
        return 0;
    } catch (const std::exception &e) { lua_pushstring(L, e.what()); }
    return lua_error(L);
}
int LuaExtension::callLua(lua_State *L) {
    try {
        auto &vm = self(L);
        lua_rawgeti(L, LUA_REGISTRYINDEX, vm.callback_);
        if (vm.gui_) {
            lua_pushnumber(L, vm.rect_.w); lua_pushnumber(L, vm.rect_.h); pushString(L, vm.surface_);
            if(vm.data_) pushJson(L,*vm.data_); else lua_pushnil(L);
            lua_call(L, 4, 0);
        } else {
            if (vm.data_ && !vm.data_->is_null()) pushJson(L, *vm.data_); else lua_pushnil(L);
            lua_call(L, 1, 0);
        }
        return 0;
    } catch (const std::exception &e) { lua_pushstring(L, e.what()); }
    return lua_error(L);
}
bool LuaExtension::invoke(int cb, const Json *data, gui::Gui *gui, gui::Rect rect, std::string_view surface) {
    if (!error.empty()) return false;
    callback_ = cb; data_ = data; gui_ = gui; rect_ = rect; surface_ = surface;
    if (gui) { gui->drawingExtension = true; gui->pushId(id); gui->pushId(std::uint64_t(cb)); gui->pushClip(rect); }
    budget(false);
    try { checkResult(callProtected(L_, callLua)); }
    catch (const std::exception &e) { error = e.what(); }
    if (gui) { gui->popClip(); gui->popId(); gui->popId(); gui->drawingExtension = false; }
    gui_ = nullptr; data_ = nullptr; surface_ = {};
    return error.empty();
}
int LuaExtension::binding(lua_State *L) {
    try { return self(L).api(L, int(lua_tointeger(L, lua_upvalueindex(1)))); }
    catch (const std::exception &e) { lua_pushstring(L, e.what()); }
    return lua_error(L);
}
int LuaExtension::api(lua_State *L, int op) {
    if (++hostCalls_ > 4096) throw std::runtime_error("Too many host calls in one callback.");
    const auto registerCallback = [&](int at) {
        luaL_checktype(L, at, LUA_TFUNCTION);
        lua_pushvalue(L, at);
        return luaL_ref(L, LUA_REGISTRYINDEX);
    };
    if (op == Module) {
        auto name = stringArg(L, 1, 160);
        if (name.empty() || name.front() == '.' || name.back() == '.' || name.find("..") != name.npos ||
            name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-") != name.npos)
            throw std::runtime_error("Invalid local module name.");
        lua_rawgetp(L, LUA_REGISTRYINDEX, &moduleCache);
        const int cache = lua_gettop(L);
        lua_getfield(L, cache, name.c_str());
        if (!lua_isnil(L, -1)) {
            if (lua_touserdata(L, -1) == &moduleCache) throw std::runtime_error("Cyclic local module import.");
            return 1;
        }
        lua_pop(L, 1);
        auto file = name;
        std::replace(file.begin(), file.end(), '.', '/');
        file += ".lua";
        auto bytes = readAsset(directory_, file, 2 * 1024 * 1024);
        if (luaL_loadbufferx(L, bytes.data(), bytes.size(), ("@" + id + "/" + file).c_str(), "t") != LUA_OK) return lua_error(L);
        lua_pushlightuserdata(L, &moduleCache); lua_setfield(L, cache, name.c_str());
        if (lua_pcall(L, 0, 1, 0) != LUA_OK) {
            lua_pushnil(L); lua_setfield(L, cache, name.c_str()); return lua_error(L);
        }
        if (lua_isnil(L, -1)) { lua_pop(L, 1); lua_pushboolean(L, 1); }
        lua_pushvalue(L, -1); lua_setfield(L, cache, name.c_str());
        return 1;
    }
    if (op == DecodeJson) {
        const auto json = Json::parse(stringArg(L, 1, 2 * 1024 * 1024), [](int depth, Json::parse_event_t, Json &) {
            if (depth > 64) throw std::runtime_error("JSON is nested too deeply.");
            return true;
        });
        pushJson(L, json);
        return 1;
    }
    if (op == Array) {
        if (lua_isnoneornil(L, 1)) lua_newtable(L);
        else { luaL_checktype(L, 1, LUA_TTABLE); lua_pushvalue(L, 1); }
        lua_rawgetp(L, LUA_REGISTRYINDEX, &arrayToken); lua_setmetatable(L, -2);
        return 1;
    }
    if (op == Asset) { pushString(L, readAsset(directory_, stringArg(L, 1), 8 * 1024 * 1024)); return 1; }
    if (op == RegisterLayout) {
        if (!registering_) throw std::runtime_error("Register layouts in the entry script.");
        const auto surface = stringArg(L, 1, 128), widget = stringArg(L, 2, 160);
        const auto options = value(L, 3);
        if (!options.is_object() || surface.empty() || widget.empty() || layouts.size() > 128)
            throw std::runtime_error("Invalid control layout.");
        auto &controls = layouts[surface];
        if (controls.size() >= 256) throw std::runtime_error("Too many control layouts.");
        const auto dimension = [&](const char *key, bool size) -> std::optional<float> {
            if (!options.contains(key)) return {};
            const float v = options.at(key).get<float>();
            if (!std::isfinite(v) || std::abs(v) > 16384 || (size && v <= 0))
                throw std::runtime_error("Invalid control layout dimension.");
            return v;
        };
        controls[widget] = {dimension("dx", false).value_or(0), dimension("dy", false).value_or(0),
                            dimension("width", true), dimension("height", true), options.value("visible", true)};
        return 0;
    }
    if (op == On || op == RegisterCommand || op == RegisterPanel || op == RegisterSurface) {
        if (!registering_) throw std::runtime_error("Register contributions in the entry script.");
        auto key = stringArg(L, 1, 128);
        if (key.empty()) throw std::runtime_error("Empty extension identifier.");
        if (op == On) {
            auto &callbacks = listeners[key];
            if (listeners.size() > 128 || callbacks.size() >= 16) throw std::runtime_error("Too many event handlers.");
            callbacks.push_back(registerCallback(2));
        } else if (op == RegisterSurface) {
            auto phase = stringArg(L, 2);
            if ((phase != "overlay" && phase != "replace") || (key == "*" && phase == "replace") || surfaces.size() >= 128)
                throw std::runtime_error("Invalid UI surface registration.");
            surfaces.push_back({key, phase == "replace", registerCallback(3)});
        } else {
            if (!validId(key)) throw std::runtime_error("Invalid command or panel ID.");
            auto title = stringArg(L, 2, 160);
            if (title.empty()) throw std::runtime_error("Missing command or panel title.");
            if (op == RegisterCommand) {
                if (commands.size() >= 256 || std::ranges::find(commands, key, &Command::id) != commands.end())
                    throw std::runtime_error("Duplicate command or too many commands.");
                commands.push_back({key, title, stringArg(L, 3, 128), registerCallback(4), iconArg(L, 5)});
            } else {
                if (panels.size() >= 64 || std::ranges::find(panels, key, &Panel::id) != panels.end())
                    throw std::runtime_error("Duplicate panel or too many panels.");
                const float w = lua_isnoneornil(L, 4) ? 400.f : std::clamp(coordinate(L, 4), 220.f, 4096.f);
                const float h = lua_isnoneornil(L, 5) ? 260.f : std::clamp(coordinate(L, 5), 120.f, 4096.f);
                const float minW = lua_isnoneornil(L, 7) ? 220.f : std::clamp(coordinate(L, 7), 220.f, w);
                const float minH = lua_isnoneornil(L, 8) ? 120.f : std::clamp(coordinate(L, 8), 120.f, h);
                panels.push_back({key, title, registerCallback(3), {0, 0, w, h}, iconArg(L, 6), {minW,minH}});
            }
        }
        return 0;
    }
    if (registering_) throw std::runtime_error("Use the ready event for runtime operations.");
    auto &host = manager_.host_;
    if (op == Run) { manager_.queueCommand(*this, stringArg(L, 1), value(L, 2)); return 0; }
    if (op == Show) {
        auto found = std::ranges::find(panels, stringArg(L, 1), &Panel::id);
        if (found == panels.end()) throw std::runtime_error("Unknown workspace panel.");
        found->open = lua_isnone(L, 2) || lua_toboolean(L, 2);
        found->raise = found->open;
        if (gui_) gui_->requestRedraw();
        return 0;
    }
    if (op == Emit) {
        auto name = stringArg(L, 1, 80);
        if (!validId(name)) throw std::runtime_error("Invalid extension event.");
        manager_.event("extension." + id + "." + name, value(L, 2)); return 0;
    }
    if (op == Context) { pushJson(L, host.context()); return 1; }
    if (op == Localize) { pushString(L, manager_.localized(id, stringArg(L, 1))); return 1; }
    if (op == NewId) { pushString(L, newId()); return 1; }
    if (op == SnapRoll) {
        lua_pushnumber(L,host.snapRoll(number(L,1),lua_isnoneornil(L,2)?std::nullopt:std::optional(number(L,2))));
        return 1;
    }
    if (op == RollTimeStep) { lua_pushnumber(L,host.rollTimeStep(number(L,1))); return 1; }
    if (op == PresetFile) {
        if(gui_)throw std::runtime_error("Open the file chooser from an extension command.");
        auto suffix=stringArg(L,1,16);
        if(suffix.empty() || suffix.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789")!=std::string::npos)
            throw std::runtime_error("Invalid preset file extension.");
        host.presetFile(id,"."+suffix,lua_isnoneornil(L,2)?std::nullopt:std::optional(value(L,2)));
        return 0;
    }
    if (op == Meter) { lua_pushnumber(L, host.meter(int(luaL_checkinteger(L, 1)))); return 1; }
    if (op == ReadProject || op == PatchProject || op == SelectedNotes || op == Retune) {
        if (++projectCalls_ > 8) throw std::runtime_error("Read a project snapshot once per operation.");
        if (op == ReadProject) {
            pushJson(L, host.readProject(lua_isnoneornil(L, 1) ? std::string{} : stringArg(L, 1)));
            return 1;
        }
        if (op == SelectedNotes) { pushJson(L, host.selectedNotes()); return 1; }
        if (gui_) throw std::runtime_error("Run project edits in a command or event handler.");
        if (op == Retune) host.retune(value(L, 1));
        else host.patchProject(value(L, 1));
        return 0;
    }
    if (op == Action) {
        if (gui_) throw std::runtime_error("Run host actions from a command or event handler.");
        host.action(stringArg(L, 1), value(L, 2));
        return 0;
    }
    if (op == ReadState || op == WriteState) {
        auto root = manager_.state_ / id;
        if (op == ReadState) {
            if (!std::filesystem::exists(root / "settings.json")) { lua_pushnil(L); return 1; }
            pushJson(L, Json::parse(readAsset(root, "settings.json", 1024 * 1024))); return 1;
        }
        auto bytes = value(L, 1).dump();
        if (bytes.size() > 1024 * 1024) throw std::runtime_error("Extension settings exceed 1 MiB.");
        writeManagedPack(root / "settings.json", bytes, "Could not save extension settings.");
        return 0;
    }
    if (!gui_) throw std::runtime_error("UI functions require a drawing callback.");
    auto &g = *gui_;
    auto rect = [&](int at) {
        return gui::Rect{rect_.x + coordinate(L, at), rect_.y + coordinate(L, at + 1),
                         std::max(0.f, coordinate(L, at + 2)), std::max(0.f, coordinate(L, at + 3))};
    };
    auto color = [&](int at) { return gui::Rgba(luaL_checkinteger(L, at)); };
    switch (op) {
    case OpenPopup: g.openPopup(stringArg(L,1)); return 0;
    case ClosePopup: g.closePopup(); return 0;
    case Hint: g.hint(stringArg(L,1)); return 0;
    case WebLink: {
        const auto url=stringArg(L,2,2048);
        if(!url.starts_with("https://") || url.find_first_of(" \r\n\t")!=url.npos)
            throw std::runtime_error("Expected an HTTPS link.");
        if(g.button(stringArg(L,1),rect(3),gui::ButtonStyle::Flat) && !SDL_OpenURL(url.c_str()))g.setClipboard(url);
        return 0;
    }
    case Popup: {
        const auto key=stringArg(L,1);
        const auto anchor=rect(2);
        const float w=coordinate(L,6),h=coordinate(L,7);
        luaL_checktype(L,9,LUA_TFUNCTION);
        if(g.beginPopup(key,anchor,w,h,lua_toboolean(L,8)?gui::Side::Cursor:gui::Side::Below)) {
            const auto original=rect_;
            rect_=g.popupContent();
            lua_pushvalue(L,9);
            lua_pushnumber(L,rect_.w);lua_pushnumber(L,rect_.h);
            const auto status=lua_pcall(L,2,0,0);
            rect_=original;g.endPopup();
            if(status!=LUA_OK)return lua_error(L);
        }
        return 0;
    }
    case Polyline: {
        luaL_checktype(L,1,LUA_TTABLE);
        const auto n=lua_rawlen(L,1);
        if(n<4 || n%2 || n>2048) throw std::runtime_error("Invalid polyline");
        std::vector<gui::Vec2> points;
        for(std::size_t i=1;i<=n;i+=2){
            lua_rawgeti(L,1,i);lua_rawgeti(L,1,i+1);
            points.push_back({rect_.x+coordinate(L,-2),rect_.y+coordinate(L,-1)});lua_pop(L,2);
        }
        g.dl().polyline(points.data(),points.size(),color(2),coordinate(L,3),lineCapArg(L,4));return 0;
    }
    case Triangle:
        g.dl().triangle({rect_.x+coordinate(L,1),rect_.y+coordinate(L,2)},
                        {rect_.x+coordinate(L,3),rect_.y+coordinate(L,4)},
                        {rect_.x+coordinate(L,5),rect_.y+coordinate(L,6)},color(7));return 0;
    case Ring: g.dl().ring({rect_.x+coordinate(L,1),rect_.y+coordinate(L,2)},coordinate(L,3),color(4),coordinate(L,5));return 0;
    case IconButton: lua_pushboolean(L,g.iconButton(stringArg(L,1),iconArg(L,2),rect(3),lua_toboolean(L,7),stringArg(L,8)));return 1;
    case Label: {
        auto align = gui::Align::Left;
        if (!lua_isnoneornil(L, 8)) {
            const auto name = stringArg(L, 8, 16);
            if (name == "center") align = gui::Align::Center;
            else if (name == "right") align = gui::Align::Right;
            else if (name != "left") throw std::runtime_error("Unknown label alignment.");
        }
        g.label(rect(2), stringArg(L, 1, 8192), lua_isnoneornil(L, 6) ? 0 : color(6),
                int(std::clamp<lua_Integer>(luaL_optinteger(L, 7, g.fontSize()), 6, 96)), align);
        return 0;
    }
    case Button: {
        auto style = gui::ButtonStyle::Normal;
        if (!lua_isnoneornil(L, 8)) {
            const auto name = stringArg(L, 8, 16);
            if (name == "flat") style = gui::ButtonStyle::Flat;
            else if (name == "accent") style = gui::ButtonStyle::Accent;
            else if (name != "normal") throw std::runtime_error("Unknown button style.");
        }
        gui::Gui::Scope scope(g, stringArg(L, 1));
        lua_pushboolean(L, g.button(stringArg(L, 2), rect(3), style,
                                   lua_isnoneornil(L, 7) || lua_toboolean(L, 7))); return 1;
    }
    case Checkbox: {
        gui::Gui::Scope scope(g, stringArg(L, 1));
        bool v = lua_toboolean(L, 7);
        bool changed = g.checkbox(stringArg(L, 2), rect(3), v);
        lua_pushboolean(L, v); lua_pushboolean(L, changed); return 2;
    }
    case Slider: case Number: {
        double v = number(L, 6), lo = number(L, 7), hi = number(L, 8);
        if (lo >= hi) throw std::runtime_error("Invalid numeric range.");
        v = std::clamp(v, lo, hi);
        bool changed;
        if (op == Slider) changed = g.slider(stringArg(L, 1), rect(2), v, lo, hi);
        else {
            const double step = lua_isnoneornil(L, 9) ? 1 : number(L, 9);
            if (step <= 0) throw std::runtime_error("Expected a positive step.");
            const int decimals=lua_isnoneornil(L,10)?2:int(std::clamp<lua_Integer>(luaL_checkinteger(L,10),0,9));
            const auto format="%."+std::to_string(decimals)+"f";
            changed = g.number(stringArg(L, 1), rect(2), v, lo, hi, step,format.c_str());
        }
        lua_pushnumber(L, v); lua_pushboolean(L, changed); return 2;
    }
    case TextField: {
        auto text = stringArg(L, 6, 65536);
        const auto key = stringArg(L, 1);
        if (lua_toboolean(L, 7)) g.focusSelectAll(g.id(key));
        const bool enter = g.focused() == g.id(key) && g.keyDownAny(gui::Key::Enter);
        bool changed = g.textField(key, rect(2), text);
        pushString(L, text); lua_pushboolean(L, changed); lua_pushboolean(L, enter); return 3;
    }
    case Fill: case Stroke: {
        const auto box = rect(1);
        const float radius = lua_isnoneornil(L, 6) ? 0.f :
            std::clamp(coordinate(L, 6), 0.f, .5f * std::min(box.w, box.h));
        if (op == Stroke) {
            if (radius > 0) g.dl().roundStroke(box, radius, color(5));
            else g.dl().stroke(box, color(5));
        } else if (radius > 0) g.dl().roundFill(box, radius, color(5));
        else g.dl().fill(box, color(5));
        return 0;
    }
    case Gradient: g.dl().gradient(rect(1), color(5), color(6)); return 0;
    case Line: {
        g.dl().line({rect_.x+coordinate(L,1),rect_.y+coordinate(L,2)},
                    {rect_.x+coordinate(L,3),rect_.y+coordinate(L,4)},color(5),
                    lua_isnoneornil(L,6)?1.f:coordinate(L,6),lineCapArg(L,7));
        return 0;
    }
    case Image: {
        auto file = stringArg(L, 1);
        auto &texture = images_[file];
        if (!texture) texture = readPackTexture(readAsset(directory_, file, 8 * 1024 * 1024), imagePixelsLeft_);
        g.dl().texture(rect(2), texture); return 0;
    }
    case Region: {
        const auto press = g.behavior(g.id(stringArg(L, 1)), rect(2));
        pushJson(L, {{"hovered",press.hovered},{"pressed",press.pressed},{"held",press.held},
                     {"released",press.released},{"clicked",press.clicked},{"right_clicked",press.rightClicked},
                     {"double_clicked",press.doubleClicked},{"middle_pressed",press.middlePressed}}); return 1;
    }
    case Mouse:
        lua_pushnumber(L, g.mouse().x - rect_.x); lua_pushnumber(L, g.mouse().y - rect_.y);
        lua_pushinteger(L, g.mods()); return 3;
    case ThemeColor: {
        auto key = stringArg(L, 1);
        const auto &t = g.theme();
        using ThemeColorMember = decltype(&gui::Theme::text);
        static constexpr std::pair<std::string_view, ThemeColorMember> roles[] = {
            {"text",&gui::Theme::text},{"dim",&gui::Theme::textDim},{"accent",&gui::Theme::accent},{"panel",&gui::Theme::panel},
            {"field",&gui::Theme::field},{"border",&gui::Theme::border},{"note",&gui::Theme::note},{"playhead",&gui::Theme::playhead},
            {"grid",&gui::Theme::gridBg},{"selection",&gui::Theme::selection},{"meter",&gui::Theme::meterLow},
            {"bright",&gui::Theme::textBright},{"red",&gui::Theme::red},{"ruler",&gui::Theme::rulerText}};
        for (auto [name, member] : roles) if (key == name) { lua_pushinteger(L, t.*member); return 1; }
        throw std::runtime_error("Unknown theme color.");
    }
    case Redraw: g.requestRedraw(std::clamp(number(L, 1), 1. / 120, 60.)); return 0;
    default: throw std::logic_error("Unknown workspace extension API.");
    }
}
} // namespace cw::extensions
