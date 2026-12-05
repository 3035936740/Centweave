// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#include <filesystem>
#include <functional>
#include <memory>
#include <string_view>

namespace cw::extensions {
// A session holds an exclusive OS lock. Only an abandoned session can be
// recovered, even when multiple Centweave windows share a data directory.
class ExtensionJournal {
    struct Session;
    std::filesystem::path directory_, path_;
    std::unique_ptr<Session> session_;

public:
    explicit ExtensionJournal(std::filesystem::path directory);
    ~ExtensionJournal();
    class Scope {
    public:
        Scope(ExtensionJournal &, std::string_view id, std::string_view phase, std::string_view callback);
        ~Scope();
        Scope(const Scope &) = delete;
    private:
        ExtensionJournal &owner_;
    };
    void recover(const std::function<void(std::string_view, std::string_view, std::string_view, std::string_view)> &);
};
}
