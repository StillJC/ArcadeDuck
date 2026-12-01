// SPDX-FileCopyrightText: 2019-2022 Connor McLaughlin <stenzek@gmail.com>
// SPDX-License-Identifier: (GPL-3.0 OR CC-BY-NC-ND-4.0)

#pragma once

#include "util/imgui_manager.h"

#include <string>

namespace ImGuiManager {
void RenderCabinetOverlays();
void RenderPunchManiaOverlay();
void RenderTextOverlays();
void RenderDebugWindows();

void RenderOverlayWindows();
void DestroyOverlayTextures();
} // namespace ImGuiManager

namespace SaveStateSelectorUI {

static constexpr float DEFAULT_OPEN_TIME = 7.5f;

bool IsOpen();
void Open(float open_time = DEFAULT_OPEN_TIME);
void RefreshList(const std::string& serial);
void Clear();
void ClearList();
void Close();

void SelectNextSlot(bool open_selector);
void SelectPreviousSlot(bool open_selector);

s32 GetCurrentSlot();
bool IsCurrentSlotGlobal();
void LoadCurrentSlot();
void SaveCurrentSlot();

/// Selects a per-game slot (1-based) and loads from or saves to it.
void LoadSlot(s32 slot);
void SaveSlot(s32 slot);

} // namespace SaveStateSelectorUI
