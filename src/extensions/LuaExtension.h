// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "extensions/WorkspaceExtensions.h"
#include <chrono>
#include <lua.h>

namespace cw::extensions {
class LuaExtension {
public:
    LuaExtension(WorkspaceExtensions &, const Manifest &, std::filesystem::path directory);
    ~LuaExtension();
    LuaExtension(const LuaExtension &) = delete;
    void load();
    struct Command {
        std::string id, title, menu;
        int callback;
        gui::Icon icon = gui::Icon::None;
    };
    struct Panel {
        std::string id, title;
        int callback;
        gui::Rect rect;
        gui::Icon icon = gui::Icon::None;
        gui::Vec2 minimum{220,120};
        bool open = false, placed = false, raise = false;
    };
    struct Surface { std::string name; bool replace; int callback; };
    std::vector<Command> commands;
    std::vector<Panel> panels;
    std::vector<Surface> surfaces;
    struct ControlLayout { float dx, dy; std::optional<float> width, height; bool visible; };
    std::map<std::string, std::map<std::string, ControlLayout, std::less<>>, std::less<>> layouts;
    std::map<std::string, std::vector<int>, std::less<>> listeners;
    std::string error;
    const std::string id;
    bool invoke(int callback, const Json *data, gui::Gui *gui = nullptr, gui::Rect rect = {}, std::string_view surface = {});

private:
    WorkspaceExtensions &manager_;
    std::filesystem::path directory_;
    std::string entry_;
    gui::Gui *gui_ = nullptr;
    gui::Rect rect_{};
    std::string_view surface_;
    std::map<std::string, std::shared_ptr<const gui::Texture>, std::less<>> images_;
    std::size_t imagePixelsLeft_ = 4 * 1024 * 1024;
    lua_State *L_ = nullptr;
    bool registering_ = false;
    std::size_t allocated_ = 0;
    unsigned steps_ = 0;
    std::chrono::steady_clock::time_point deadline_;
    unsigned hostCalls_ = 0;
    unsigned projectCalls_ = 0;
    bool exhausted_ = false;
    int callback_ = 0;
    const Json *data_ = nullptr;
    static void *allocate(void *, void *, std::size_t, std::size_t);
    static void count(lua_State *, lua_Debug *);
    static LuaExtension &self(lua_State *);
    static int initialize(lua_State *);
    static int callLua(lua_State *);
    static int binding(lua_State *);
    static int protectedCall(lua_State *);
    void budget(bool loading);
    void checkResult(int status);
    int api(lua_State *, int operation);
};
} // namespace cw::extensions
