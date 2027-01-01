// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/types.h"

#include <array>
#include <string>
#include <string_view>

class Error;

namespace Arcade::Database {
struct GameDefinition;
}

// Host side of the Bemanitools 5 I/O API. A user-supplied iidxio or ddrio DLL drives the cabinet hardware from its own
// thread; the emulator only exchanges state with that thread and never calls the DLL from a guest access. One library
// is open at a time.
namespace Arcade::Bemanitools {

// The BT5 I/O interface a game's system uses. None hides the settings and never loads a library.
enum class Interface : u8
{
  None,
  IIDX,
  DDR,
};

Interface GetInterface(const Database::GameDefinition& game);

// Section "Bemanitools" of the running game's settings. Global settings are never consulted, so BT5 is only enabled
// for a game that has it enabled in its own Controls settings. BT5 libraries are Windows DLLs, so elsewhere the
// settings always read as disabled.
struct GameSettings
{
  bool enabled = false;
  std::string library;
  u32 poll_interval_ms = 1;
  bool lights = true;
  bool display = true;
  bool standard_inputs = true;
};

GameSettings GetGameSettings();

// iidxio bit layout. Keys: bits 0-6 P1 1-7, bits 7-13 P2 1-7. Panel: P1 Start, P2 Start, VEFX, Effect.
// Sys: Test, Service, Coin. Turntables are absolute positions in 1/256 turn, sliders 0 (bottom) to 15 (top).
struct IIDXInputs
{
  u16 keys;
  u8 panel;
  u8 sys;
  std::array<u8, 2> turntables;
  std::array<u8, 5> sliders;
};

// Deck lights use bits 0-13 in key order. iidxio.h's enum puts P2 at bits 8-14, but every iidxio implementation
// (generic, BIO2, EZUSB, and the BIO2 game emulation) packs the 14 lights contiguously.
struct IIDXOutputs
{
  u16 deck_lights = 0;
  u8 panel_lights = 0;
  u8 top_lamps = 0;
  bool top_neons = false;
  std::array<char, 9> text = {};
};

// Loads and initializes the DLL at path and starts the I/O thread. poll_interval_ms is the shortest time between two
// exchanges; a DLL whose receive blocks on the hardware runs at the hardware's own rate.
bool OpenIIDX(std::string_view path, u32 poll_interval_ms, Error* error);

// Turns the cabinet outputs off, stops the I/O thread, shuts the DLL down and unloads it.
void CloseIIDX();

bool IsIIDXOpen();

// The latest inputs received by the I/O thread. Does not block.
IIDXInputs GetIIDXInputs();

// Queues the outputs for the I/O thread. Does not block.
void SetIIDXOutputs(const IIDXOutputs& outputs);

// ddrio.h pad bits, set while pressed. The four bits per panel are the panel as a whole: ddrio has no individual
// sensors. The menu up and down buttons of later cabinets are bits 0-3.
namespace DDRPad {
constexpr u32 TEST = 1u << 0x04;
constexpr u32 COIN = 1u << 0x05;
constexpr u32 SERVICE = 1u << 0x06;
constexpr u32 P2_START = 1u << 0x08;
constexpr u32 P2_UP = 1u << 0x09;
constexpr u32 P2_DOWN = 1u << 0x0A;
constexpr u32 P2_LEFT = 1u << 0x0B;
constexpr u32 P2_RIGHT = 1u << 0x0C;
constexpr u32 P2_MENU_LEFT = 1u << 0x0E;
constexpr u32 P2_MENU_RIGHT = 1u << 0x0F;
constexpr u32 P1_START = 1u << 0x10;
constexpr u32 P1_UP = 1u << 0x11;
constexpr u32 P1_DOWN = 1u << 0x12;
constexpr u32 P1_LEFT = 1u << 0x13;
constexpr u32 P1_RIGHT = 1u << 0x14;
constexpr u32 P1_MENU_LEFT = 1u << 0x16;
constexpr u32 P1_MENU_RIGHT = 1u << 0x17;
} // namespace DDRPad

// ddrio.h light bits of the EXTIO (pad arrows and bass neon) and of the P3IO (menu buttons and the four top lamps).
namespace DDRLight {
constexpr u32 EXTIO_NEONS = 1u << 0x0E;
constexpr u32 EXTIO_P2_RIGHT = 1u << 0x13;
constexpr u32 EXTIO_P2_LEFT = 1u << 0x14;
constexpr u32 EXTIO_P2_DOWN = 1u << 0x15;
constexpr u32 EXTIO_P2_UP = 1u << 0x16;
constexpr u32 EXTIO_P1_RIGHT = 1u << 0x1B;
constexpr u32 EXTIO_P1_LEFT = 1u << 0x1C;
constexpr u32 EXTIO_P1_DOWN = 1u << 0x1D;
constexpr u32 EXTIO_P1_UP = 1u << 0x1E;
constexpr u32 P3IO_P1_MENU = 1u << 0;
constexpr u32 P3IO_P2_MENU = 1u << 1;
constexpr u32 P3IO_P2_LOWER_LAMP = 1u << 4;
constexpr u32 P3IO_P2_UPPER_LAMP = 1u << 5;
constexpr u32 P3IO_P1_LOWER_LAMP = 1u << 6;
constexpr u32 P3IO_P1_UPPER_LAMP = 1u << 7;
} // namespace DDRLight

// The HD cabinet panel and RGB lights are kept off; no System 573 output corresponds to them.
struct DDROutputs
{
  u32 extio_lights = 0;
  u32 p3io_lights = 0;

  bool operator==(const DDROutputs&) const = default;
};

// As OpenIIDX, for a ddrio DLL. Only its init, read_pad, fini and set_loggers exports are required; light exports the
// library leaves out are not called.
bool OpenDDR(std::string_view path, u32 poll_interval_ms, Error* error);

// Turns the cabinet lights off, stops the I/O thread, shuts the DLL down and unloads it.
void CloseDDR();

bool IsDDROpen();

// The latest read_pad result received by the I/O thread. Does not block.
u32 GetDDRPad();

// Queues the lights for the I/O thread. Does not block.
void SetDDROutputs(const DDROutputs& outputs);

} // namespace Arcade::Bemanitools
