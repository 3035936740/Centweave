// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#pragma once
#ifdef _WIN32
#ifdef CW_WINDOW_GUARD_EXPORTS
#define CW_WINDOW_GUARD_API __declspec(dllexport)
#else
#define CW_WINDOW_GUARD_API __declspec(dllimport)
#endif
// GUI ownership only. Each caller balances begin/end on the same GUI thread;
// nested host/worker observations on different GUI threads remain independent.
extern "C" CW_WINDOW_GUARD_API bool cwBeginPluginThreadGuard() noexcept;
extern "C" CW_WINDOW_GUARD_API void cwEndPluginThreadGuard() noexcept;
#undef CW_WINDOW_GUARD_API
#endif
