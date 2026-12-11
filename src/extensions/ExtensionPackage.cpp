// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "extensions/ExtensionPackage.h"
#include "core/Model.h"
#include "core/Paths.h"
#include <archive.h>
#include <archive_entry.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <fstream>
#include <memory>
#include <set>
#include <stdexcept>

namespace cw::extensions {
namespace fs = std::filesystem;
namespace {
constexpr std::size_t mib = 1024 * 1024;
std::string asciiLower(std::string text) {
    for (auto &c : text) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return text;
}
bool deviceName(const std::string &name) {
    auto stem = asciiLower(name.substr(0, name.find('.')));
    return stem == "con" || stem == "prn" || stem == "aux" || stem == "nul" ||
           stem == "conin$" || stem == "conout$" ||
           ((stem.starts_with("com") || stem.starts_with("lpt")) && stem.size() >= 4 &&
            (stem.substr(3).find_first_not_of("0123456789") == std::string::npos ||
             stem.substr(3) == "¹" || stem.substr(3) == "²" || stem.substr(3) == "³"));
}
fs::path relativePath(std::string name) {
    std::replace(name.begin(), name.end(), '\\', '/');
    while (name.starts_with("./")) name.erase(0, 2);
    if (name.empty() || name.size() > 512 || name.front() == '/' || name.find("//") != name.npos)
        throw std::runtime_error("Invalid path in extension package.");
    fs::path result;
    std::size_t pos = 0;
    while (pos < name.size()) {
        const auto slash = name.find('/', pos);
        const auto part = name.substr(pos, slash - pos);
        if (part.empty() || part == "." || part == ".." || part.back() == '.' || part.back() == ' ' ||
            part.size() > 200 || part.find_first_of(":*?\"<>|") != part.npos || deviceName(part) ||
            std::ranges::any_of(part, [](unsigned char c) { return c < 32; }))
            throw std::runtime_error("Invalid path in extension package.");
        result /= pathFromUtf8(part);
        if (slash == name.npos) break;
        pos = slash + 1;
    }
    return result;
}
std::string readBytes(const fs::path &file, std::size_t limit) {
    if (!fs::is_regular_file(file) || fs::file_size(file) > limit)
        throw std::runtime_error("Missing or oversized extension file: " + pathToUtf8(file.filename()));
    std::ifstream in(file, std::ios::binary | std::ios::ate);
    if (!in || in.tellg() < 0 || std::uint64_t(in.tellg()) > limit)
        throw std::runtime_error("Cannot read extension file.");
    std::string bytes(static_cast<std::size_t>(in.tellg()), '\0');
    in.seekg(0);
    if (!in.read(bytes.data(), std::streamsize(bytes.size()))) throw std::runtime_error("Cannot read extension file.");
    return bytes;
}
void checkArchive(archive *reader, int status) {
    if (status == ARCHIVE_OK) return;
    const char *message = archive_error_string(reader);
    throw std::runtime_error(message ? message : "Invalid or unsupported extension archive.");
}
void unpack(const fs::path &source, const fs::path &stage) {
    auto bytes = readBytes(source, 128 * mib);
    std::unique_ptr<archive, decltype(&archive_read_free)> reader(archive_read_new(), archive_read_free);
    if (!reader) throw std::bad_alloc();
    auto *ar = reader.get();
    archive_read_support_format_zip(ar);
    archive_read_support_format_7zip(ar);
    archive_read_support_format_rar(ar);
    archive_read_support_format_rar5(ar);
    checkArchive(ar, archive_read_open_memory(ar, bytes.data(), bytes.size()));
    std::set<std::string> files;
    std::size_t count = 0, total = 0;
    archive_entry *entry = nullptr;
    std::array<char, 32768> buffer{};
    for (;;) {
        int status = archive_read_next_header(ar, &entry);
        if (status == ARCHIVE_EOF) break;
        checkArchive(ar, status);
        if (++count > 4096) throw std::runtime_error("Too many files in extension package.");
        auto type = archive_entry_filetype(entry);
        if ((type != AE_IFDIR && type != AE_IFREG) || archive_entry_symlink(entry) || archive_entry_hardlink(entry) ||
            archive_entry_is_encrypted(entry) > 0)
            throw std::runtime_error("Unsupported link, special file or encrypted extension archive.");
        std::string name;
        if (const char *utf8 = archive_entry_pathname_utf8(entry)) name = utf8;
#ifdef _WIN32
        else if (const wchar_t *wide = archive_entry_pathname_w(entry)) name = pathToUtf8(fs::path(wide));
#endif
        else if (const char *native = archive_entry_pathname(entry)) name = pathToUtf8(fs::path(native));
        if (type == AE_IFDIR && (name == "." || name == "./")) continue;
        const auto relative = relativePath(std::move(name));
        const auto target = stage / relative;
        if (type == AE_IFDIR) { fs::create_directories(target); continue; }
        if (archive_entry_size(entry) > 32 * static_cast<la_int64_t>(mib) ||
            !files.insert(asciiLower(pathToUtf8(relative))).second)
            throw std::runtime_error("Oversized or duplicate file in extension package.");
        fs::create_directories(target.parent_path());
        if (fs::exists(target)) throw std::runtime_error("Duplicate file in extension package.");
        std::ofstream out(target, std::ios::binary);
        out.exceptions(std::ios::badbit | std::ios::failbit);
        std::size_t size = 0;
        for (;;) {
            auto n = archive_read_data(ar, buffer.data(), buffer.size());
            if (n == 0) break;
            if (n < 0) checkArchive(ar, int(n));
            size += std::size_t(n);
            total += std::size_t(n);
            if (size > 32 * mib || total > 128 * mib) throw std::runtime_error("Extension package is too large.");
            out.write(buffer.data(), std::streamsize(n));
        }
        out.close();
    }
    checkArchive(ar, archive_read_close(ar));
}
} // namespace

bool validId(std::string_view id) {
    if (id.empty() || id.size() > 80 || id.front() == '.' || id.back() == '.' ||
        id.find("..") != id.npos || deviceName(std::string(id))) return false;
    return std::ranges::all_of(id, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
    });
}
std::string readAsset(const fs::path &directory, std::string_view relative, std::size_t limit) {
    const auto root = fs::canonical(directory);
    const auto file = fs::weakly_canonical(root / relativePath(std::string(relative)));
    const auto inside = file.lexically_relative(root);
    if (inside.empty() || *inside.begin() == "..") throw std::runtime_error("Asset outside the extension directory.");
    return readBytes(file, limit);
}
Manifest readManifest(const fs::path &root) {
    if (!fs::is_regular_file(root / "extension.json"))
        throw std::runtime_error("Missing CWV extension manifest (extension.json).");
    const auto j = nlohmann::json::parse(readAsset(root, "extension.json", 64 * 1024));
    if (!j.is_object() || j.value("type", std::string{}) != "centweave.workspace-extension")
        throw std::runtime_error("This archive is not a CWV workspace extension.");
    if (!j.contains("apiVersion") || !j["apiVersion"].is_number_integer() || j["apiVersion"] != 1)
        throw std::runtime_error("Unsupported workspace extension API version.");
    Manifest m{j.at("id"), j.at("name"), j.at("version"), j.at("entry"), {}};
    if (!validId(m.id) || m.name.empty() || m.name.size() > 160 || m.version.empty() || m.version.size() > 64 ||
        !m.entry.ends_with(".lua")) throw std::runtime_error("Invalid workspace extension manifest.");
    if (j.contains("dependencies")) {
        m.dependencies = j.at("dependencies").get<std::vector<std::string>>();
        if (m.dependencies.size() > 64 || std::ranges::any_of(m.dependencies, [&](auto &id) { return !validId(id) || id == m.id; }))
            throw std::runtime_error("Invalid extension dependencies.");
    }
    if (j.contains("translations")) j.at("translations").get_to(m.translations);
    (void)readAsset(root, m.entry, 2 * mib);
    return m;
}
StagedPackage::~StagedPackage() {
    if (!temporary.empty()) { std::error_code ec; fs::remove_all(temporary, ec); }
}
void StagedPackage::publish(const fs::path &extensions) {
    const auto dest = extensions / manifest.id;
    if (fs::exists(dest)) throw std::runtime_error("An extension with this ID is already installed.");
    fs::rename(root, dest);
}
std::unique_ptr<StagedPackage> stagePackage(const fs::path &archivePath, const fs::path &extensions) {
    fs::create_directories(extensions);
    auto result = std::make_unique<StagedPackage>();
    const auto stage = extensions.parent_path() / (".cwv-extension-" + newId());
    if (!fs::create_directory(stage)) throw std::runtime_error("Cannot create extension staging directory.");
    result->temporary = stage;
    unpack(archivePath, stage);
    auto root = stage;
    if (!fs::is_regular_file(root / "extension.json")) {
        auto it = fs::directory_iterator(stage);
        if (it != fs::directory_iterator{} && it->is_directory()) {
            const auto wrapper = it->path();
            if (++it == fs::directory_iterator{}) root = wrapper;
        }
    }
    result->root = std::move(root);
    result->manifest = readManifest(result->root);
    return result;
}
} // namespace cw::extensions
