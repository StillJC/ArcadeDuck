// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/types.h"

#include <span>
#include <string_view>

namespace Arcade::Output {

void Reset();
void SetContext(std::string_view game_id, std::string_view system_id);
void SetValue(std::string_view name, s32 value, std::string_view source = {});
// Returns the active bits for up to 32 output names in the supplied order.
u32 GetActiveMask(std::span<const std::string_view> names);
// Fills 'values' with the current value of each output name, 0 for one not yet published.
void GetValues(std::span<const std::string_view> names, std::span<s32> values);
void ClearValues();
void Shutdown();
void ResetStatistics();
void DrawDebugWindow();

} // namespace Arcade::Output