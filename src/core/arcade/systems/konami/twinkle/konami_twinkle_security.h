// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/types.h"

#include <vector>

/// The security cartridge, reached through two GPIO ports. 1st Style and the substream releases carry an X76F041 secure
/// flash (clock, data and chip select); 2nd Style and later carry an M24C02 I2C EEPROM (clock and data).
class StateWrapper;

namespace KonamiTwinkleSecurity {

enum class Chip
{
  M24C02,
  X76F041,
};

constexpr u32 EEPROM_SIZE = 256;
constexpr u32 X76F041_IMAGE_SIZE = 0x224;

/// Returns the image size a cartridge of the given chip must have.
constexpr u32 ImageSize(Chip chip)
{
  return chip == Chip::X76F041 ? X76F041_IMAGE_SIZE : EEPROM_SIZE;
}

/// An empty image means no cartridge is fitted, so nothing answers on the bus.
void Initialize(Chip chip, const std::vector<u8>& image);
void Reset();

void WriteOutput(u32 value);
u32 ReadInput();

/// Bus state and the cartridge contents, which come from the set and may change while the game runs.
bool DoState(StateWrapper& sw);

} // namespace KonamiTwinkleSecurity
