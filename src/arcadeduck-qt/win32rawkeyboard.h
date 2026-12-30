// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "common/windows_headers.h"

#include <cstdint>
#include <vector>

// Optional Windows Raw Input keyboard for the display window. Key codes are the ones QtUtils::KeyEventToCode()
// produces for the same key, so existing bindings apply. It depends on nothing else in the emulator, so that it can be
// tested on its own.
namespace Win32RawKeyboard {

// `cancelled` marks a release the user did not make: ReleaseAll(), a removed device, or a release that could not
// arrive. Actions which run when a key is let go must not run for it.
using Callback = void (*)(std::uint32_t key_code, bool pressed, bool cancelled);

// Start() and Stop() belong to the thread that receives the keys, which must pump messages. Keys are only reported
// while the focus window is the foreground window. Keys already down at Start() are not reported until pressed again.
// Stop() cancels whatever is still held.
bool Start(Callback callback);
void Stop();

// Any thread.
bool IsRunning();
void SetFocusWindow(HWND window);

// Qt key and modifier combinations the focused window takes for itself; they are not reported. Any thread.
void SetShortcuts(std::vector<std::uint32_t> shortcuts);

// Releases every key reported as pressed and not yet released. Owning thread.
void ReleaseAll();

// After focus returns: forgets keys released while their releases could not arrive, and ignores keys that are already
// down until they are released. Owning thread.
void Resync();

// The Qt key code, including the keypad modifier, for one physical key. Zero for keys with no code.
// `virtual_key` is the generic code Raw Input reports (VK_SHIFT, not VK_LSHIFT).
std::uint32_t Translate(UINT virtual_key, UINT scan_code, bool extended, bool shift, bool control, bool alt,
                        HKL layout);

} // namespace Win32RawKeyboard
