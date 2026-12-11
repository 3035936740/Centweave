// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include "extensions/ExtensionPackage.h"
#include "gui/Gui.h"
#include <nlohmann/json.hpp>
#include <deque>
#include <future>
#include <map>
#include <memory>
#include <optional>

namespace cw::extensions {
using Json = nlohmann::json;
struct Host {
    std::function<Json(std::string_view)> readProject;
    std::function<void(const Json &)> patchProject;
    std::function<Json()> selectedNotes;
    std::function<void(const Json &)> retune;
    std::function<std::string(std::string_view)> localize;
    std::function<std::string()> locale;
    std::function<Json()> context;
    std::function<void(std::string_view, const Json &)> action;
    std::function<double(int)> meter;
    std::function<double(double, std::optional<double>)> snapRoll;
    std::function<double(double)> rollTimeStep;
    std::function<void(std::string, std::string, std::optional<Json>)> presetFile;
};
enum class ExtensionStatus { Disabled, Loading, Active, Waiting, Failed, Crashed, Suspended };
struct ExtensionInfo {
    std::string id, name, version, error;
    std::filesystem::path log;
    bool enabled;
    ExtensionStatus status;
    bool bundled;
};
class ExtensionJournal;
class LuaExtension;
class WorkspaceExtensions {
public:
    WorkspaceExtensions(std::filesystem::path user, Host host, bool suspended, std::filesystem::path bundled = {});
    ~WorkspaceExtensions();
    const std::filesystem::path &directory() const { return directory_; }
    bool suspended() const { return suspended_; }
    std::vector<ExtensionInfo> list() const;
    void reload();
    void install(const std::filesystem::path &path);
    bool installing() const { return installJob_.valid(); }
    std::optional<std::string> finishInstall();
    void enable(const std::string &id, bool enabled);
    void remove(const std::string &id);
    std::vector<std::pair<std::string, std::string>> removedOfficial() const;
    void restoreOfficial(const std::string &id);
    bool active() const { return !order_.empty(); }
    std::string localized(std::string_view owner, std::string_view key) const;
    bool hasRollEditor(std::string_view owner) const;
    bool drawRollSurface(std::string_view owner, std::string_view surface, gui::Gui &, gui::Rect, const Json &);
    bool listens(std::string_view event) const;
    void event(std::string_view name, Json data = nullptr);
    bool drawSurface(gui::Gui &, std::string_view name, gui::Rect area, bool replace);
    bool hasLayouts() const;
    bool placeControl(std::string_view surface, std::string_view key, gui::Rect &area) const;
    void drawMenu(gui::Gui &, std::string_view key);
    void drawPanels(gui::Gui &);
    void dispatch(gui::Gui &);
    void advanceLoading(gui::Gui &);

private:
    friend class LuaExtension;
    struct Fault {
        std::string message;
        std::filesystem::path log;
    };
    struct Slot {
        Manifest manifest;
        std::filesystem::path path;
        std::string error;
        bool enabled = true;
        bool bundled = false;
        std::optional<Fault> fault;
        std::unique_ptr<LuaExtension> vm;
    };
    struct Call { std::string owner, name; Json data; bool command; };
    std::filesystem::path directory_, state_, logs_, bundled_;
    Host host_;
    bool suspended_;
    std::map<std::string, Slot, std::less<>> slots_;
    std::map<std::string, std::string, std::less<>> removedOfficial_;
    std::vector<Slot *> order_;
    std::vector<Slot *> pending_;
    bool showLoading_ = true;
    std::deque<Call> calls_;
    std::future<std::unique_ptr<StagedPackage>> installJob_;
    std::unique_ptr<ExtensionJournal> journal_;
    void resolve();
    Slot readSlot(const std::filesystem::path &, const std::string &id, bool bundled) const;
    std::optional<Fault> readFault(const std::string &) const;
    Fault saveFault(std::string_view id, std::string_view phase, std::string_view callback, std::string_view error);
    void crash(Slot &, std::string_view phase, std::string_view callback, std::string_view error);
    bool invoke(Slot &, std::string_view phase, std::string_view callback, int function,
                const Json *data, gui::Gui *gui = nullptr, gui::Rect rect = {});
    void queueCommand(LuaExtension &, std::string_view, Json data = nullptr);
};
} // namespace cw::extensions
