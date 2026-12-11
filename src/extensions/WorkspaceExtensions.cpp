// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "extensions/LuaExtension.h"
#include "extensions/ExtensionJournal.h"
#include "core/Model.h"
#include "core/Paths.h"
#include "ui/ManagedPackFile.h"
#include <algorithm>
#include <ctime>
#include <set>
#include <utility>

namespace cw::extensions {
namespace fs = std::filesystem;
WorkspaceExtensions::WorkspaceExtensions(fs::path user, Host host, bool suspended, fs::path bundled)
    : directory_(user / "extensions"), state_(user / "extension-state"), logs_(user / "logs"),
      bundled_(std::move(bundled)), host_(std::move(host)), suspended_(suspended),
      journal_(std::make_unique<ExtensionJournal>(state_ / ".running")) {
    reload();
}
WorkspaceExtensions::~WorkspaceExtensions() = default;
void WorkspaceExtensions::reload() {
    journal_->recover([this](auto id, auto phase, auto callback, auto error) {
        if (validId(id) && (fs::is_directory(directory_ / id) || (!bundled_.empty() && fs::is_directory(bundled_ / id))) &&
            !fs::exists(state_ / id / "crashed.json"))
            saveFault(id, phase, callback, error);
    });
    order_.clear();
    pending_.clear();
    calls_.clear();
    slots_.clear();
    removedOfficial_.clear();
    fs::create_directories(directory_);
    std::optional<std::set<std::string>> shipped;
    if (!bundled_.empty() && fs::is_regular_file(bundled_ / "bundled.json"))
        shipped = Json::parse(readAsset(bundled_, "bundled.json", 64 * 1024)).get<std::set<std::string>>();
    const auto scan = [&](const fs::path &source, bool bundled) {
        for (const auto &entry : fs::directory_iterator(source)) {
            const auto id = pathToUtf8(entry.path().filename());
            // An in-place upgrade can leave directories from a previous release.
            if (bundled && shipped && !shipped->contains(id)) continue;
            if (!validId(id) || !fs::is_directory(entry.symlink_status()) || slots_.contains(id)) continue;
            auto slot = readSlot(entry.path(), id, bundled);
            if (bundled && fs::exists(state_ / id / "official-removed"))
                removedOfficial_.emplace(id, slot.manifest.name);
            else slots_.emplace(id, std::move(slot));
        }
    };
    if (!bundled_.empty() && fs::is_directory(bundled_)) scan(bundled_, true);
    scan(directory_, false);
    resolve();
}
WorkspaceExtensions::Slot WorkspaceExtensions::readSlot(const fs::path &path, const std::string &id, bool bundled) const {
    Slot slot;
    slot.bundled = bundled;
    slot.path = path;
    slot.manifest.id = slot.manifest.name = id;
    try {
        auto manifest = readManifest(path);
        if (manifest.id != id) throw std::runtime_error("Extension ID must match the installed directory.");
        slot.manifest = std::move(manifest);
    } catch (const std::exception &e) { slot.error = e.what(); }
    slot.fault = readFault(id);
    slot.enabled = !slot.fault && !fs::exists(state_ / id / "disabled");
    return slot;
}
void WorkspaceExtensions::resolve() {
    order_.clear();
    const bool hadPending = !pending_.empty();
    pending_.clear();
    std::set<std::string, std::less<>> planned;
    std::set<std::string, std::less<>> ready;
    for (;;) {
        const auto old = planned.size();
        for (auto &[id, slot] : slots_) {
            if (suspended_ || planned.contains(id) || !slot.enabled || !slot.error.empty()) continue;
            const auto &dependencies = slot.manifest.dependencies;
            if (!std::ranges::all_of(dependencies, [&](auto &dep) { return planned.contains(dep); })) continue;
            planned.insert(id);
            if (slot.vm && std::ranges::all_of(dependencies, [&](auto &dep) { return ready.contains(dep); })) {
                order_.push_back(&slot);
                ready.insert(id);
            } else pending_.push_back(&slot);
        }
        if (planned.size() == old) break;
    }
    for (auto &[id, slot] : slots_) if (!ready.contains(id)) slot.vm.reset();
    std::erase_if(calls_, [&](const Call &call) { return !call.owner.empty() && !ready.contains(call.owner); });
    if (!hadPending && !pending_.empty()) showLoading_ = true;
}
void WorkspaceExtensions::advanceLoading(gui::Gui &gui) {
    if (pending_.empty()) return;
    gui.requestRedraw();
    if (std::exchange(showLoading_, false)) return;
    auto &slot = *pending_.front();
    try {
        ExtensionJournal::Scope scope(*journal_, slot.manifest.id, "load", slot.manifest.entry);
        auto vm = std::make_unique<LuaExtension>(*this, slot.manifest, slot.path);
        vm->load();
        slot.vm = std::move(vm);
    } catch (const std::exception &error) {
        crash(slot, "load", slot.manifest.entry, error.what());
    }
    if (slot.vm) {
        const auto listeners = slot.vm->listeners.find("ready");
        if (listeners != slot.vm->listeners.end())
            for (const auto callback : listeners->second)
                if (!invoke(slot, "initialize", "ready", callback, nullptr)) break;
    }
    resolve();
}
std::vector<ExtensionInfo> WorkspaceExtensions::list() const {
    std::vector<ExtensionInfo> result;
    for (auto &[id, slot] : slots_) {
        auto status = ExtensionStatus::Disabled;
        std::string error;
        fs::path log;
        if (slot.fault) {
            status = ExtensionStatus::Crashed;
            error = slot.fault->message.substr(0, slot.fault->message.find('\n'));
            log = slot.fault->log;
        } else if (slot.enabled && suspended_) status = ExtensionStatus::Suspended;
        else if (!slot.error.empty()) {
            status = ExtensionStatus::Failed;
            error = slot.error;
        } else if (slot.vm) status = ExtensionStatus::Active;
        else if (std::ranges::find(pending_, &slot) != pending_.end()) status = ExtensionStatus::Loading;
        else if (slot.enabled) {
            status = ExtensionStatus::Waiting;
            for (auto &dep : slot.manifest.dependencies) {
                auto found = slots_.find(dep);
                if (found == slots_.end() || !found->second.vm || !found->second.enabled) {
                    error = "Dependency unavailable or cyclic: " + dep;
                    break;
                }
            }
        }
        result.push_back({id, slot.manifest.name, slot.manifest.version, std::move(error), std::move(log), slot.enabled, status, slot.bundled});
    }
    return result;
}
void WorkspaceExtensions::install(const fs::path &path) {
    if (suspended_) throw std::runtime_error("Extensions are suspended for this session.");
    if (installing()) throw std::runtime_error("Another extension is being installed.");
    installJob_ = std::async(std::launch::async, stagePackage, path, directory_);
}
std::optional<std::string> WorkspaceExtensions::finishInstall() {
    if (!installing() || installJob_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return {};
    auto staged = installJob_.get();
    auto &manifest = staged->manifest;
    if (slots_.contains(manifest.id)) throw std::runtime_error("An extension with this ID is already installed.");
    staged->publish(directory_);
    auto &slot = slots_[manifest.id];
    slot.path = directory_ / manifest.id;
    slot.manifest = std::move(manifest);
    slot.fault = readFault(slot.manifest.id);
    slot.enabled = !slot.fault && !fs::exists(state_ / slot.manifest.id / "disabled");
    resolve();
    return slot.manifest.name;
}
void WorkspaceExtensions::enable(const std::string &id, bool enabled) {
    auto &slot = slots_.at(id);
    const auto marker = state_ / id / "disabled";
    if (enabled) {
        fs::remove(marker);
        fs::remove(state_ / id / "crashed.json");
        slot.fault.reset();
    } else writeManagedPack(marker, "", "Could not save the extension setting.");
    slot.enabled = enabled;
    resolve();
}
void WorkspaceExtensions::remove(const std::string &id) {
    auto &slot = slots_.at(id);
    const bool bundled = slot.bundled;
    fs::path removed;
    if (bundled) {
        const auto marker = state_ / id / "official-removed";
        if (!fs::exists(marker)) writeManagedPack(marker, "", "Could not save the extension setting.");
        removedOfficial_.insert_or_assign(id, slot.manifest.name);
    } else {
        removed = directory_.parent_path() / (".cwv-removed-" + newId());
        fs::rename(slot.path, removed);
    }
    order_.clear();
    pending_.clear();
    slots_.erase(id);
    resolve();
    if (!bundled) {
        fs::remove_all(removed);
        fs::remove(state_ / id / "disabled");
        fs::remove(state_ / id / "crashed.json");
    }
}
std::vector<std::pair<std::string, std::string>> WorkspaceExtensions::removedOfficial() const {
    std::vector<std::pair<std::string, std::string>> result;
    for (const auto &[id, name] : removedOfficial_)
        if (!slots_.contains(id)) result.emplace_back(id, name);
    return result;
}
void WorkspaceExtensions::restoreOfficial(const std::string &id) {
    if (!removedOfficial_.contains(id) || slots_.contains(id)) return;
    auto slot = readSlot(bundled_ / id, id, true);
    fs::remove(state_ / id / "official-removed");
    slots_.emplace(id, std::move(slot));
    removedOfficial_.erase(id);
    resolve();
}
std::optional<WorkspaceExtensions::Fault> WorkspaceExtensions::readFault(const std::string &id) const {
    const auto file = state_ / id / "crashed.json";
    if (!fs::exists(file)) return {};
    try {
        const auto data = Json::parse(readAsset(file.parent_path(), "crashed.json", 64 * 1024));
        const auto name = data.at("log").get<std::string>();
        const auto path = pathFromUtf8(name);
        return Fault{data.at("error").get<std::string>(), path.has_filename() && path == path.filename() &&
                     path.extension() == ".log" ? logs_ / path : fs::path{}};
    } catch (const std::exception &) {
        return Fault{"Could not read the extension crash record.", {}};
    }
}
WorkspaceExtensions::Fault WorkspaceExtensions::saveFault(std::string_view id, std::string_view phase,
                                                          std::string_view callback, std::string_view error) {
    const auto logName = "extension-" + std::string(id) + "-" + newId() + ".log";
    auto log = logs_ / logName;
    const Json report{{"extension", id}, {"phase", phase}, {"callback", callback},
                      {"unix_time", std::time(nullptr)}, {"error", error}};
    const auto contents = report.dump(2, ' ', false, Json::error_handler_t::replace);
    try { writeManagedPack(log, contents + '\n', "Could not write the extension crash log."); }
    catch (const std::exception &) { log.clear(); }
    auto record = Json::parse(contents);
    record["log"] = log.empty() ? "" : logName;
    auto message = record["error"].get<std::string>();
    if (log.empty()) {
        message += " · Could not write the extension crash log.";
        record["error"] = message;
    }
    writeManagedPack(state_ / std::string(id) / "crashed.json", record.dump(2), "Could not save the extension crash record.");
    return {std::move(message), std::move(log)};
}
void WorkspaceExtensions::crash(Slot &slot, std::string_view phase, std::string_view callback, std::string_view error) {
    slot.enabled = false;
    try { slot.fault = saveFault(slot.manifest.id, phase, callback, error); }
    catch (const std::exception &e) { slot.fault = Fault{std::string(error) + " · " + e.what(), {}}; }
}
bool WorkspaceExtensions::invoke(Slot &slot, std::string_view phase, std::string_view callback, int function,
                                 const Json *data, gui::Gui *gui, gui::Rect rect) {
    if (!slot.enabled) return false;
    try {
        ExtensionJournal::Scope scope(*journal_, slot.manifest.id, phase, callback);
        if (slot.vm->invoke(function, data, gui, rect, callback)) return true;
    } catch (const std::exception &e) {
        crash(slot, phase, callback, e.what());
        return false;
    }
    crash(slot, phase, callback, slot.vm->error);
    return false;
}
bool WorkspaceExtensions::hasRollEditor(std::string_view owner) const {
    const auto found=slots_.find(owner);
    return found!=slots_.end() && found->second.enabled && found->second.vm &&
        std::ranges::any_of(found->second.vm->surfaces,[](const auto &s){return s.replace && s.name=="roll.editor.canvas";});
}
bool WorkspaceExtensions::drawRollSurface(std::string_view owner,std::string_view name,gui::Gui &ui,gui::Rect area,const Json &state) {
    const auto found=slots_.find(owner);
    if(found==slots_.end() || !found->second.enabled || !found->second.vm)return false;
    for(const auto &s:found->second.vm->surfaces)if(s.replace && s.name==name)
        return invoke(found->second,"surface",name,s.callback,&state,&ui,area);
    return false;
}
std::string WorkspaceExtensions::localized(std::string_view owner, std::string_view key) const {
    const auto found = slots_.find(owner);
    if (found != slots_.end() && host_.locale) {
        const auto &translations = found->second.manifest.translations;
        const auto locale = host_.locale();
        auto lang = translations.find(locale);
        if (lang == translations.end()) lang = translations.find(locale.substr(0,locale.find_first_of("-_")));
        if (lang != translations.end()) {
            const auto label = lang->second.find(key);
            if (label != lang->second.end()) return label->second;
        }
    }
    return host_.localize ? host_.localize(key) : std::string(key);
}
bool WorkspaceExtensions::listens(std::string_view name) const {
    return std::ranges::any_of(order_, [&](auto slot) { return slot->enabled && slot->vm->listeners.contains(name); });
}
void WorkspaceExtensions::event(std::string_view name, Json data) {
    if (name == "project.opened" || name == "project.new")
        calls_.clear();
    if (!listens(name) || calls_.size() >= 1024) return;
    if (name == "project.changed" && std::ranges::any_of(calls_, [](const Call &call) {
        return !call.command && call.name == "project.changed";
    })) return;
    calls_.push_back({{}, std::string(name), std::move(data), false});
}
void WorkspaceExtensions::queueCommand(LuaExtension &vm, std::string_view id, Json data) {
    if (std::ranges::find(vm.commands, id, &LuaExtension::Command::id) == vm.commands.end())
        throw std::runtime_error("Unknown extension command.");
    if (calls_.size() >= 1024) throw std::runtime_error("Extension action queue is full.");
    calls_.push_back({vm.id, std::string(id), std::move(data), true});
}
bool WorkspaceExtensions::drawSurface(gui::Gui &gui, std::string_view name, gui::Rect area, bool replace) {
    // Always leave the manager accessible to recover from a replacement.
    if (name == "basic-settings" || name.starts_with("extension:")) return false;
    for (auto *slot : order_) {
        auto &vm = *slot->vm;
        if (!slot->enabled) continue;
        for (const auto &surface : vm.surfaces) if (surface.replace == replace && (surface.name == name || (!replace && surface.name == "*"))) {
            if (!invoke(*slot, "surface", name, surface.callback, nullptr, &gui, area)) break;
            if (replace) return true;
        }
    }
    return false;
}
void WorkspaceExtensions::drawMenu(gui::Gui &gui, std::string_view key) {
    bool first = true;
    for (auto *slot : order_) {
        auto &vm = *slot->vm;
        if (!slot->enabled) continue;
        gui::Gui::Scope owner(gui, vm.id);
        for (const auto &command : vm.commands) if (command.menu == key) {
            if (first) { gui.menuSeparator(); first = false; }
            gui::Gui::Scope item(gui, command.id);
            if (gui.menuItem(localized(vm.id, command.title), {}, false, true, command.icon) &&
                calls_.size() < 1024)
                queueCommand(vm, command.id);
        }
    }
}
bool WorkspaceExtensions::hasLayouts() const {
    return std::ranges::any_of(order_, [](auto *slot) { return !slot->vm->layouts.empty(); });
}
bool WorkspaceExtensions::placeControl(std::string_view surface, std::string_view key, gui::Rect &area) const {
    for (const auto *slot : order_) {
        const auto &vm = *slot->vm;
        if (!slot->enabled) continue;
        const auto group = vm.layouts.find(surface);
        if (group == vm.layouts.end()) continue;
        const auto widget = group->second.find(key);
        if (widget == group->second.end()) continue;
        const auto &layout = widget->second;
        if (!layout.visible) return false;
        area.x += layout.dx;
        area.y += layout.dy;
        if (layout.width) area.w = *layout.width;
        if (layout.height) area.h = *layout.height;
    }
    return true;
}
void WorkspaceExtensions::drawPanels(gui::Gui &gui) {
    for (auto *slot : order_) {
        auto &vm = *slot->vm;
        if (!slot->enabled) continue;
        for (auto &panel : vm.panels) if (panel.open) {
            const auto key = "extension:" + vm.id + ":" + panel.id;
            if (!panel.placed) {
                panel.rect = gui.screen().centered(panel.rect.w, panel.rect.h);
                panel.placed = true;
            }
            if (std::exchange(panel.raise, false)) gui.bringToFront(key);
            if (gui.beginWindow(key, localized(vm.id, panel.title),
                                panel.rect, &panel.open, gui::WindowNone, panel.icon, panel.minimum))
                invoke(*slot, "panel", key, panel.callback, nullptr, &gui, gui.windowContent());
            gui.endWindow();
            if (!slot->enabled) break;
        }
    }
}
void WorkspaceExtensions::dispatch(gui::Gui &gui) {
    const auto disabled = [](auto slot) { return !slot->enabled; };
    const bool faulted = std::ranges::any_of(order_, disabled);
    if (faulted) resolve();
    // Events queued by an edit or another handler arrive next frame.
    const auto count = std::min<std::size_t>(calls_.size(), 64);
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(5);
    for (std::size_t i = 0; i < count && !calls_.empty(); ++i) {
        auto call = std::move(calls_.front());
        calls_.pop_front();
        for (auto *slot : order_) {
            auto &vm = *slot->vm;
            if ((!call.owner.empty() && call.owner != vm.id) || !slot->enabled) continue;
            if (call.command) {
                auto command = std::ranges::find(vm.commands, call.name, &LuaExtension::Command::id);
                if (command != vm.commands.end()) invoke(*slot, "command", call.name, command->callback, &call.data);
            } else if (const auto listeners = vm.listeners.find(call.name); listeners != vm.listeners.end()) {
                for (auto cb : listeners->second) if (!invoke(*slot, "event", call.name, cb, &call.data)) break;
            }
            if (!slot->enabled) break;
        }
        if (std::ranges::any_of(order_, disabled)) { resolve(); break; }
        if (std::chrono::steady_clock::now() >= until) break;
    }
    if (faulted || count || !calls_.empty()) gui.requestRedraw();
}
} // namespace cw::extensions
