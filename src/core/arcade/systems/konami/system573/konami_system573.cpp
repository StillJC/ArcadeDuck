// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/systems/konami/system573/konami_system573.h"
#include "core/arcade/systems/konami/system573/konami_system573_adc.h"
#include "core/arcade/systems/konami/system573/konami_system573_analog_io.h"
#include "core/arcade/systems/konami/system573/konami_system573_cdda.h"
#include "core/arcade/systems/konami/system573/konami_system573_dio.h"
#include "core/arcade/systems/konami/system573/konami_system573_jvs.h"
#include "core/arcade/systems/konami/system573/konami_system573_link.h"
#include "core/arcade/systems/konami/system573/konami_system573_martial.h"
#include "core/arcade/systems/konami/system573/konami_system573_msu.h"
#include "core/arcade/systems/konami/system573/konami_system573_punch.h"
#include "core/arcade/systems/konami/system573/konami_system573_security.h"
#include "core/arcade/systems/konami/system573/konami_system573_stage.h"
#include "core/arcade/systems/konami/system573/konami_system573_storage.h"
#include "core/arcade/systems/konami/twinkle/konami_twinkle_link.h"

#include "core/arcade/arcade_bemanitools.h"
#include "core/arcade/arcade_database.h"
#include "core/arcade/arcade_input.h"
#include "core/arcade/arcade_output.h"
#include "core/arcade/arcade_rom_loader.h"
#include "core/arcade/arcade_save_state.h"
#include "core/bus.h"
#include "core/cdrom.h"
#include "core/dma.h"
#include "core/host.h"
#include "core/interrupt_controller.h"
#include "core/settings.h"
#include "core/sio.h"
#include "core/system.h"
#include "core/timing_event.h"

#include "util/cd_image.h"
#include "util/imgui_manager.h"
#include "util/state_wrapper.h"

#include "common/error.h"
#include "common/file_system.h"
#include "common/log.h"
#include "common/md5_digest.h"
#include "common/path.h"
#include "common/string_util.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <numeric>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#ifdef _WIN32
#include "common/windows_headers.h"
#else
#include <sys/stat.h>
#endif

#include "fmt/format.h"
#include "fmt/ranges.h"

Log_SetChannel(KonamiSystem573);

namespace KonamiSystem573 {
namespace {

constexpr u32 FLASH_WINDOW_OFFSET = 0x00000000;
constexpr u32 FLASH_WINDOW_SIZE = 0x00400000;
constexpr u32 INTERNAL_FLASH_SIZE = 0x01000000;
constexpr u32 STORAGE_CHIP_SIZE = 0x00200000;
constexpr u32 BANK_CONTROL_OFFSET = 0x00500000;
constexpr u32 BASE_IO_OFFSET = 0x00400000;
constexpr u32 BASE_IO_SIZE = 0x10;
constexpr u32 ATAPI_COMMAND_OFFSET = 0x00480000;
constexpr u32 ATAPI_CONTROL_OFFSET = 0x004c0000;
constexpr u32 ATAPI_RESET_OFFSET = 0x00560000;
constexpr u32 TIMEKEEPER_OFFSET = 0x00620000;
constexpr u32 TIMEKEEPER_WINDOW_SIZE = 0x00004000;
constexpr u32 M48T58_DATA_SIZE = M48T58::DATA_SIZE;
constexpr TickCount STORAGE_FLUSH_DELAY = System::MASTER_CLOCK * 2;
constexpr u32 SECURITY_LATCH_OFFSET = 0x006a0000;
constexpr u32 EXPANSION_OFFSET = 0x00640000;
constexpr u32 ATAPI_TRACE_LIMIT = 1024;
constexpr u32 STORAGE_TRACE_LIMIT = 256;
constexpr u32 TIMEKEEPER_TRACE_LIMIT = 512;
constexpr u32 SECURITY_LATCH_TRACE_LIMIT = 96;
constexpr u32 DS2401_SERIAL_SIZE = 8;
constexpr u32 PCCARD_SLOT_COUNT = 2;
constexpr u32 PCCARD_MAX_BANKS = 8;
constexpr u16 BASE_IO_MISC_ADC_DO = UINT16_C(0x0001);
constexpr u16 BASE_IO_MISC_SECURITY_SDA = UINT16_C(0x0004);
constexpr u16 BASE_IO_MISC_JVS_SENSE = UINT16_C(0x0008);
constexpr u16 BASE_IO_MISC_JVS_READY = UINT16_C(0x0010);
constexpr u32 BASE_IO_JVS_RECEIVE = 0x0a;
constexpr u16 BASE_IO_MISC_SERVICE = UINT16_C(0x1000);
constexpr u16 BASE_IO_EXTRA_TEST = UINT16_C(0x0400);
constexpr u64 INPUT_SAMPLE_INTERVAL = System::MASTER_CLOCK / 1000;
constexpr u32 BASE_IO_MISC = 0x06;
constexpr u32 BASE_IO_JAMMA = 0x08;
constexpr u32 BASE_IO_EXTRA_P1 = 0x0c;
constexpr u32 BASE_IO_EXTRA_P2 = 0x0e;
constexpr u16 BASE_IO_STATUS_SERIAL_LINE = UINT16_C(0x4000);
constexpr u16 BASE_IO_STATUS_NETWORK_OFF = UINT16_C(0x1000);
constexpr u16 BASE_IO_STATUS_STARTUP_CDROM = UINT16_C(0x0008);
constexpr u16 BANK_CONTROL_ZS01_SDA = UINT16_C(0x0040);
constexpr u32 CASSETTE_SLOT_COUNT = 2;
// Save-state NVRAM component names of the memory cards in the reader's ports.
constexpr std::array<std::string_view, JVSBus::MEMORY_CARD_SLOTS> MEMORY_CARD_IDS = {"memcard1", "memcard2"};
constexpr std::array<const char*, JVSBus::MEMORY_CARD_SLOTS> MEMORY_CARD_SETTING_KEYS = {"MemoryCard1", "MemoryCard2"};

std::string GetMemoryCardName(u32 slot)
{
  return fmt::format(TRANSLATE_FS("KonamiSystem573", "Player {} memory card"), slot + 1);
}

constexpr u32 CASSETTE_GAME = 0;
constexpr u32 CASSETTE_INSTALL = 1;

// Player controls wired to the base I/O input registers, per MAME input profile (database "inputProfile"). The
// inputs are active low. An entry without a key is a line the cabinet ties low; OPERATOR_PORT entries are operator
// panel switches. Profiles not listed here have no player controls on these registers yet.
constexpr u8 OPERATOR_PORT = 0xff;

struct InputBit
{
  u8 reg;
  u8 bit;
  u8 port;
  std::string_view key;
};

// An analog control on a main-board ADC0834 channel, scaled to the range the cabinet's potentiometer covers.
struct AnalogInput
{
  u8 channel;
  u8 port;
  std::string_view key;
  u8 minimum;
  u8 maximum;
};

// A cabinet lamp or other output on an I/O board output line or a bit of the main board's lamp latch (0x1F600000),
// published under its MAME output name. 'inverted' outputs are on while the line is low.
enum class OutputSource : u8
{
  IOBoard,
  LampLatch,
};

struct OutputLine
{
  OutputSource source;
  u8 line;
  std::string_view name;
  bool inverted;
};

// A relative dial read as a 2-bit position on two adjacent register bits, from the port's rotary counter.
struct DialInput
{
  u8 reg;
  u8 bit;
  u8 port;
};

struct CabinetInputs
{
  std::string_view input_profile;
  std::span<const InputBit> bits;
  std::span<const AnalogInput> analog = {};
  std::span<const OutputLine> outputs = {};
  std::span<const DialInput> dials = {};
  // Lines that read high while pressed, per register from IN1 (0x06); every other input is active low.
  std::array<u16, 5> active_high = {};
};

constexpr std::array<InputBit, 24> DEFAULT_INPUTS = {{
  {BASE_IO_MISC, 8, 0, "Coin"},       {BASE_IO_MISC, 9, 1, "Coin"},
  {BASE_IO_JAMMA, 8, 0, "Left"},      {BASE_IO_JAMMA, 9, 0, "Right"},     {BASE_IO_JAMMA, 10, 0, "Up"},
  {BASE_IO_JAMMA, 11, 0, "Down"},     {BASE_IO_JAMMA, 12, 0, "Button1"},  {BASE_IO_JAMMA, 13, 0, "Button2"},
  {BASE_IO_JAMMA, 14, 0, "Button3"},  {BASE_IO_JAMMA, 15, 0, "Start"},
  {BASE_IO_JAMMA, 0, 1, "Left"},      {BASE_IO_JAMMA, 1, 1, "Right"},     {BASE_IO_JAMMA, 2, 1, "Up"},
  {BASE_IO_JAMMA, 3, 1, "Down"},      {BASE_IO_JAMMA, 4, 1, "Button1"},   {BASE_IO_JAMMA, 5, 1, "Button2"},
  {BASE_IO_JAMMA, 6, 1, "Button3"},   {BASE_IO_JAMMA, 7, 1, "Start"},
  {BASE_IO_EXTRA_P1, 8, 0, "Button4"}, {BASE_IO_EXTRA_P1, 9, 0, "Button5"}, {BASE_IO_EXTRA_P1, 11, 0, "Button6"},
  {BASE_IO_EXTRA_P2, 8, 1, "Button4"}, {BASE_IO_EXTRA_P2, 9, 1, "Button5"}, {BASE_IO_EXTRA_P2, 11, 1, "Button6"},
}};

// Three players with red, green and blue buttons; the third player uses the first player's stick lines.
constexpr std::array<InputBit, 14> HYPERBBC_INPUTS = {{
  {BASE_IO_MISC, 8, 0, "Coin"},      {BASE_IO_MISC, 9, 1, "Coin"},
  {BASE_IO_JAMMA, 8, 2, "Button1"},  {BASE_IO_JAMMA, 9, 2, "Button3"},  {BASE_IO_JAMMA, 10, 2, "Start"},
  {BASE_IO_JAMMA, 11, 2, "Button2"}, {BASE_IO_JAMMA, 12, 0, "Button1"}, {BASE_IO_JAMMA, 13, 0, "Button2"},
  {BASE_IO_JAMMA, 14, 0, "Button3"}, {BASE_IO_JAMMA, 15, 0, "Start"},
  {BASE_IO_JAMMA, 4, 1, "Button1"},  {BASE_IO_JAMMA, 5, 1, "Button2"},  {BASE_IO_JAMMA, 6, 1, "Button3"},
  {BASE_IO_JAMMA, 7, 1, "Start"},
}};

// Step Champ uses the same lines, but its nine step panels read high while stepped on; the starts stay active low.
constexpr std::array<u16, 5> STEPCHMP_ACTIVE_HIGH = {0, 0x7b70, 0, 0, 0};

// Two players with two eight-way sticks each (MAME gchgchmp). The first player's sticks use both players' stick
// lines; the second player's use the button lines, with Down on button 5.
constexpr std::array<InputBit, 20> GCHGCHMP_INPUTS = {{
  {BASE_IO_MISC, 8, 0, "Coin"},          {BASE_IO_MISC, 9, 1, "Coin"},
  {BASE_IO_JAMMA, 8, 0, "Left"},         {BASE_IO_JAMMA, 9, 0, "Right"},        {BASE_IO_JAMMA, 10, 0, "Up"},
  {BASE_IO_JAMMA, 11, 0, "Down"},        {BASE_IO_JAMMA, 0, 0, "SelectLeft"},   {BASE_IO_JAMMA, 1, 0, "SelectRight"},
  {BASE_IO_JAMMA, 2, 0, "SelectUp"},     {BASE_IO_JAMMA, 3, 0, "SelectDown"},   {BASE_IO_JAMMA, 15, 0, "Start"},
  {BASE_IO_JAMMA, 12, 1, "Left"},        {BASE_IO_JAMMA, 13, 1, "Up"},          {BASE_IO_JAMMA, 14, 1, "Right"},
  {BASE_IO_EXTRA_P1, 9, 1, "Down"},      {BASE_IO_JAMMA, 4, 1, "SelectLeft"},   {BASE_IO_JAMMA, 5, 1, "SelectUp"},
  {BASE_IO_JAMMA, 6, 1, "SelectRight"},  {BASE_IO_EXTRA_P2, 9, 1, "SelectDown"}, {BASE_IO_JAMMA, 7, 1, "Start"},
}};

// GunMania: the gun trigger and the lit Left and Right buttons on the first player's button lines. The cabinet's
// under-side safety sensor (IN2 bit 9), front-side safety sensor, tank shutter and cable holder are answered by the
// GunMania board; the bullet tube sensors (IN2 bits 10-11) stay at their idle level.
constexpr std::array<InputBit, 5> GUNMANIA_INPUTS = {{
  {BASE_IO_MISC, 8, 0, "Coin"},      {BASE_IO_JAMMA, 12, 0, "Trigger"}, {BASE_IO_JAMMA, 13, 0, "Button2"},
  {BASE_IO_JAMMA, 14, 0, "Button3"}, {BASE_IO_JAMMA, 15, 0, "Start"},
}};

// Two players; the second player's buttons and start use the first player's stick lines.
constexpr std::array<InputBit, 10> HYPBBC2P_INPUTS = {{
  {BASE_IO_MISC, 8, 0, "Coin"},      {BASE_IO_MISC, 9, 1, "Coin"},
  {BASE_IO_JAMMA, 8, 1, "Button1"},  {BASE_IO_JAMMA, 9, 1, "Button3"},  {BASE_IO_JAMMA, 10, 1, "Start"},
  {BASE_IO_JAMMA, 11, 1, "Button2"}, {BASE_IO_JAMMA, 12, 0, "Button1"}, {BASE_IO_JAMMA, 13, 0, "Button2"},
  {BASE_IO_JAMMA, 14, 0, "Button3"}, {BASE_IO_JAMMA, 15, 0, "Start"},
}};

// Two guitars: red, green and blue neck buttons, pick and wailing. Each side has its own service button on IN3.
constexpr std::array<InputBit, 15> GTRFRKS_INPUTS = {{
  {BASE_IO_MISC, 8, 0, "Coin"},      {BASE_IO_MISC, 9, 1, "Coin"},
  {BASE_IO_JAMMA, 12, 0, "Button1"}, {BASE_IO_JAMMA, 13, 0, "Button2"}, {BASE_IO_JAMMA, 14, 0, "Button3"},
  {BASE_IO_JAMMA, 10, 0, "Button4"}, {BASE_IO_JAMMA, 11, 0, "Button5"}, {BASE_IO_JAMMA, 15, 0, "Start"},
  {BASE_IO_JAMMA, 4, 1, "Button1"},  {BASE_IO_JAMMA, 5, 1, "Button2"},  {BASE_IO_JAMMA, 6, 1, "Button3"},
  {BASE_IO_JAMMA, 2, 1, "Button4"},  {BASE_IO_JAMMA, 3, 1, "Button5"},  {BASE_IO_JAMMA, 7, 1, "Start"},
  {BASE_IO_EXTRA_P1, 8, OPERATOR_PORT, "Service"},
}};

// The effect knob of each guitar: a 2-bit position that counts down as the knob turns right.
constexpr std::array<DialInput, 2> GTRFRKS_DIALS = {{
  {BASE_IO_JAMMA, 8, 0},
  {BASE_IO_JAMMA, 0, 1},
}};

// Rotary counter units per knob position.
constexpr u32 DIAL_STEP_SHIFT = 4;

// One drum kit: high tom, low tom, hi-hat, snare, cymbal and bass pedal, with select buttons on the second player's
// left and right lines.
constexpr std::array<InputBit, 10> DRMN_INPUTS = {{
  {BASE_IO_MISC, 8, 0, "Coin"},
  {BASE_IO_JAMMA, 8, 0, "Button1"},  {BASE_IO_JAMMA, 9, 0, "Button2"},  {BASE_IO_JAMMA, 10, 0, "Button3"},
  {BASE_IO_JAMMA, 11, 0, "Button4"}, {BASE_IO_JAMMA, 12, 0, "Button5"}, {BASE_IO_JAMMA, 14, 0, "Button6"},
  {BASE_IO_JAMMA, 15, 0, "Start"},   {BASE_IO_JAMMA, 0, 0, "SelectLeft"}, {BASE_IO_JAMMA, 1, 0, "SelectRight"},
}};

// One stage with six panels (left, up-left, down, up, up-right, right) of two sensors each. The second player's start
// line is tied low on these cabinets.
constexpr std::array<InputBit, 18> DDRSOLO_INPUTS = {{
  {BASE_IO_MISC, 8, 0, "Coin"},      {BASE_IO_MISC, 9, 1, "Coin"},
  {BASE_IO_JAMMA, 8, 0, "Left"},     {BASE_IO_JAMMA, 13, 0, "Left"},
  {BASE_IO_JAMMA, 9, 0, "Right"},    {BASE_IO_JAMMA, 5, 0, "Right"},
  {BASE_IO_JAMMA, 10, 0, "Up"},      {BASE_IO_JAMMA, 4, 0, "Up"},
  {BASE_IO_JAMMA, 11, 0, "Down"},    {BASE_IO_JAMMA, 14, 0, "Down"},
  {BASE_IO_JAMMA, 0, 0, "Button1"},  {BASE_IO_JAMMA, 12, 0, "Button1"},
  {BASE_IO_JAMMA, 1, 0, "Button2"},  {BASE_IO_JAMMA, 6, 0, "Button2"},
  {BASE_IO_JAMMA, 15, 0, "Start"},   {BASE_IO_JAMMA, 7, 0, ""},
  {BASE_IO_EXTRA_P1, 9, 0, "SelectLeft"}, {BASE_IO_EXTRA_P2, 9, 0, "SelectRight"},
}};

// The beam sensors are read through the I/O on SIO1. Start, the select buttons and cancel are on IN2.
constexpr std::array<InputBit, 5> MRTLBEAT_INPUTS = {{
  {BASE_IO_MISC, 8, 0, "Coin"},          {BASE_IO_JAMMA, 15, 0, "Start"}, {BASE_IO_JAMMA, 13, 0, "SelectLeft"},
  {BASE_IO_JAMMA, 14, 0, "SelectRight"}, {BASE_IO_JAMMA, 7, 0, "Select"},
}};

// The pads are read through the cassette's analog interface, not these registers.
constexpr std::array<InputBit, 4> PNCHMN_INPUTS = {{
  {BASE_IO_MISC, 8, 0, "Coin"}, {BASE_IO_JAMMA, 0, 0, "SelectLeft"}, {BASE_IO_JAMMA, 1, 0, "SelectRight"},
  {BASE_IO_JAMMA, 15, 0, "Start"},
}};

// Punch Mania pads in ADC channel order (left top, middle, bottom, right top, middle, bottom) and the layout buttons
// that punch them.
constexpr std::array<std::string_view, PunchPads::NUM_PADS> PUNCH_PAD_KEYS = {{
  "Button1", "Button3", "Button5", "Button2", "Button4", "Button6",
}};

// Analog I/O board output lines that drive each pad's motor out and in.
struct PadMotorLines
{
  u8 out;
  u8 in;
};
constexpr std::array<PadMotorLines, PunchPads::NUM_PADS> PUNCH_PAD_MOTOR_LINES = {{
  {16, 19}, {17, 18}, {20, 23}, {22, 21}, {27, 30}, {26, 31},
}};

// MAME's output names for the pad positions, in ADC channel order.
constexpr std::array<std::string_view, PunchPads::NUM_PADS> PUNCH_PAD_OUTPUTS = {{
  "left top pad", "left middle pad", "left bottom pad", "right top pad", "right middle pad", "right bottom pad",
}};

constexpr u16 LATCH_ADC_CS = UINT16_C(0x0001);
constexpr u16 LATCH_ADC_CLK = UINT16_C(0x0002);
constexpr u16 LATCH_ADC_DI = UINT16_C(0x0020);
constexpr u16 BASE_IO_STATUS_ADC_DO = UINT16_C(0x0100);
constexpr u16 BASE_IO_STATUS_ADC_SARS = UINT16_C(0x0200);

// Two wheels and two accelerator pedals. The wheels are absolute: 0x48 full left, 0xB7 full right; the pedals read
// 0xC0 released and 0xF0 fully pressed.
constexpr std::array<AnalogInput, 4> HNDLCHMP_ANALOG = {{
  {0, 1, "Accelerator", 0xc0, 0xf0},
  {1, 0, "Accelerator", 0xc0, 0xf0},
  {2, 1, "Steering", 0x48, 0xb7},
  {3, 0, "Steering", 0x48, 0xb7},
}};

// The Marlin Challenge stick: Y on channel 0 (reversed), X on channel 1, 0x20-0xDF. The reel is the uPD4701 counter on
// the fishing I/O board (FishingIOBoard).
constexpr std::array<AnalogInput, 2> FBAITMC_ANALOG = {{
  {0, 0, "LeftStickY", 0xdf, 0x20},
  {1, 0, "LeftStickX", 0x20, 0xdf},
}};

// Two players with six hand sensors each: upper left/right, and two rows (D1, D0) of lower left/right sensors.
constexpr std::array<InputBit, 20> DMX_INPUTS = {{
  {BASE_IO_MISC, 8, 0, "Coin"},          {BASE_IO_MISC, 9, 1, "Coin"},
  {BASE_IO_JAMMA, 8, 0, "Button1"},      {BASE_IO_JAMMA, 9, 0, "Button2"},       {BASE_IO_JAMMA, 10, 0, "SelectLeft"},
  {BASE_IO_JAMMA, 11, 0, "SelectRight"}, {BASE_IO_JAMMA, 12, 0, "Button3"},      {BASE_IO_JAMMA, 13, 0, "Button4"},
  {BASE_IO_JAMMA, 15, 0, "Start"},
  {BASE_IO_JAMMA, 0, 1, "Button1"},      {BASE_IO_JAMMA, 1, 1, "Button2"},       {BASE_IO_JAMMA, 2, 1, "SelectLeft"},
  {BASE_IO_JAMMA, 3, 1, "SelectRight"},  {BASE_IO_JAMMA, 4, 1, "Button3"},       {BASE_IO_JAMMA, 5, 1, "Button4"},
  {BASE_IO_JAMMA, 7, 1, "Start"},
  {BASE_IO_EXTRA_P1, 8, 0, "Button5"},   {BASE_IO_EXTRA_P1, 9, 0, "Button6"},
  {BASE_IO_EXTRA_P2, 8, 1, "Button5"},   {BASE_IO_EXTRA_P2, 9, 1, "Button6"},
}};

// Three congas (left, centre, right) with three pads each; every pad has two sensors, spread over IN1-IN3. The
// second coin switch line carries one of the right conga's sensors. Start and the select buttons stay on the first
// player's start and left/right lines.
constexpr std::array<InputBit, 22> MAMBOAGG_INPUTS = {{
  {BASE_IO_MISC, 8, 0, "Coin"},          {BASE_IO_JAMMA, 15, 0, "Start"},
  {BASE_IO_JAMMA, 8, 0, "SelectLeft"},   {BASE_IO_JAMMA, 9, 0, "SelectRight"},
  {BASE_IO_JAMMA, 13, 0, "Button1"},     {BASE_IO_JAMMA, 7, 0, "Button1"},
  {BASE_IO_JAMMA, 11, 0, "Button2"},     {BASE_IO_JAMMA, 2, 0, "Button2"},
  {BASE_IO_MISC, 9, 0, "Button3"},       {BASE_IO_JAMMA, 5, 0, "Button3"},
  {BASE_IO_JAMMA, 12, 0, "Button4"},     {BASE_IO_EXTRA_P1, 9, 0, "Button4"},
  {BASE_IO_JAMMA, 0, 0, "Button5"},      {BASE_IO_JAMMA, 3, 0, "Button5"},
  {BASE_IO_JAMMA, 4, 0, "Button6"},      {BASE_IO_EXTRA_P2, 9, 0, "Button6"},
  {BASE_IO_JAMMA, 14, 0, "Button7"},     {BASE_IO_EXTRA_P1, 8, 0, "Button7"},
  {BASE_IO_JAMMA, 10, 0, "Button8"},     {BASE_IO_JAMMA, 1, 0, "Button8"},
  {BASE_IO_JAMMA, 6, 0, "Sensor"},       {BASE_IO_EXTRA_P2, 8, 0, "Sensor"},
}};

// Cabinet outputs per input profile, with the line wiring and names of MAME's output callbacks (ksys573.cpp).
constexpr std::array<OutputLine, 16> DDR_OUTPUTS = {{
  {OutputSource::IOBoard, 0, "foot 1p up", true},       {OutputSource::IOBoard, 1, "foot 1p left", true},
  {OutputSource::IOBoard, 2, "foot 1p right", true},    {OutputSource::IOBoard, 3, "foot 1p down", true},
  {OutputSource::IOBoard, 8, "foot 2p up", true},       {OutputSource::IOBoard, 9, "foot 2p left", true},
  {OutputSource::IOBoard, 10, "foot 2p right", true},   {OutputSource::IOBoard, 11, "foot 2p down", true},
  {OutputSource::IOBoard, 17, "lamp0", true},           {OutputSource::IOBoard, 18, "lamp1", true},
  {OutputSource::IOBoard, 20, "body right low", true},  {OutputSource::IOBoard, 21, "body left low", true},
  {OutputSource::IOBoard, 22, "body left high", true},  {OutputSource::IOBoard, 23, "body right high", true},
  {OutputSource::IOBoard, 28, "speaker", true},         {OutputSource::IOBoard, 30, "speaker", true},
}};

// The same DDR lamps in the light layout of a Bemanitools ddrio library: the pad arrows and bass neon on its EXTIO
// word, the menu buttons and top lamps on its P3IO word. A lamp is lit while its line is low. The first player's top
// lamps are the left ones, by the MAME output names.
struct CabinetIOLight
{
  u8 line;
  u32 extio;
  u32 p3io;
};

constexpr std::array<CabinetIOLight, 14> DDR_CABINET_IO_LIGHTS = {{
  {0, Arcade::Bemanitools::DDRLight::EXTIO_P1_UP, 0},
  {1, Arcade::Bemanitools::DDRLight::EXTIO_P1_LEFT, 0},
  {2, Arcade::Bemanitools::DDRLight::EXTIO_P1_RIGHT, 0},
  {3, Arcade::Bemanitools::DDRLight::EXTIO_P1_DOWN, 0},
  {8, Arcade::Bemanitools::DDRLight::EXTIO_P2_UP, 0},
  {9, Arcade::Bemanitools::DDRLight::EXTIO_P2_LEFT, 0},
  {10, Arcade::Bemanitools::DDRLight::EXTIO_P2_RIGHT, 0},
  {11, Arcade::Bemanitools::DDRLight::EXTIO_P2_DOWN, 0},
  {17, 0, Arcade::Bemanitools::DDRLight::P3IO_P1_MENU},
  {18, 0, Arcade::Bemanitools::DDRLight::P3IO_P2_MENU},
  {20, 0, Arcade::Bemanitools::DDRLight::P3IO_P2_LOWER_LAMP}, // body right low
  {21, 0, Arcade::Bemanitools::DDRLight::P3IO_P1_LOWER_LAMP}, // body left low
  {22, 0, Arcade::Bemanitools::DDRLight::P3IO_P1_UPPER_LAMP}, // body left high
  {23, 0, Arcade::Bemanitools::DDRLight::P3IO_P2_UPPER_LAMP}, // body right high
}};

// The bass neon ("speaker") is line 28 on the digital I/O board and line 30 on the analog one.
constexpr u8 DDR_NEON_LINE_DIGITAL = 28;
constexpr u8 DDR_NEON_LINE_ANALOG = 30;

constexpr std::array<OutputLine, 9> DDRSOLO_OUTPUTS = {{
  {OutputSource::IOBoard, 8, "extra 4", true},      {OutputSource::IOBoard, 9, "extra 2", true},
  {OutputSource::IOBoard, 10, "extra 1", true},     {OutputSource::IOBoard, 11, "extra 3", true},
  {OutputSource::IOBoard, 16, "speaker", true},     {OutputSource::IOBoard, 20, "lamp0", true},
  {OutputSource::IOBoard, 21, "body center", true}, {OutputSource::IOBoard, 22, "body right", true},
  {OutputSource::IOBoard, 23, "body left", true},
}};

// The first DrumMania drives these from the analog I/O board (lines 16-31), the later mixes from the digital one.
constexpr std::array<OutputLine, 20> DRMN_OUTPUTS = {{
  {OutputSource::IOBoard, 0, "hi-hat", true},             {OutputSource::IOBoard, 16, "hi-hat", true},
  {OutputSource::IOBoard, 1, "high tom", true},           {OutputSource::IOBoard, 17, "high tom", true},
  {OutputSource::IOBoard, 2, "low tom", true},            {OutputSource::IOBoard, 18, "low tom", true},
  {OutputSource::IOBoard, 3, "snare", true},              {OutputSource::IOBoard, 19, "snare", true},
  {OutputSource::IOBoard, 8, "spot left & right", true},  {OutputSource::IOBoard, 30, "spot left & right", true},
  {OutputSource::IOBoard, 9, "neon top", false},          {OutputSource::IOBoard, 31, "neon top", false},
  {OutputSource::IOBoard, 11, "neon woofer", false},      {OutputSource::IOBoard, 27, "neon woofer", false},
  {OutputSource::IOBoard, 12, "cymbal", true},            {OutputSource::IOBoard, 20, "cymbal", true},
  {OutputSource::IOBoard, 13, "lamp0", false},            {OutputSource::IOBoard, 21, "lamp0", false},
  {OutputSource::IOBoard, 14, "select button", false},    {OutputSource::IOBoard, 22, "select button", false},
}};

// Lamp latch bits are active low.
constexpr std::array<OutputLine, 4> GTRFRKS_OUTPUTS = {{
  {OutputSource::LampLatch, 7, "spot left", true}, {OutputSource::LampLatch, 6, "spot right", true},
  {OutputSource::LampLatch, 5, "lamp0", true},     {OutputSource::LampLatch, 4, "lamp1", true},
}};

constexpr std::array<OutputLine, 8> PNCHMN_OUTPUTS = {{
  {OutputSource::IOBoard, 8, "select left right", true},  {OutputSource::IOBoard, 9, "left bottom lamp", true},
  {OutputSource::IOBoard, 10, "left middle lamp", true},  {OutputSource::IOBoard, 11, "start lamp", true},
  {OutputSource::IOBoard, 12, "left top lamp", true},     {OutputSource::IOBoard, 13, "right middle lamp", true},
  {OutputSource::IOBoard, 14, "right top lamp", true},    {OutputSource::IOBoard, 15, "right bottom lamp", true},
}};

constexpr u32 MAX_CABINET_OUTPUTS = 32;

constexpr std::array<CabinetInputs, 17> CABINET_INPUTS = {{
  {"konami573", DEFAULT_INPUTS},
  {"dmx", DMX_INPUTS},
  {"fbaitbc", DEFAULT_INPUTS},
  {"fbaitmc", DEFAULT_INPUTS, FBAITMC_ANALOG},
  {"mamboagg", MAMBOAGG_INPUTS},
  {"ddr", DEFAULT_INPUTS, {}, DDR_OUTPUTS}, // stage panels on the player directions, read through the stage boards
  {"ddrsolo", DDRSOLO_INPUTS, {}, DDRSOLO_OUTPUTS},
  {"drmn", DRMN_INPUTS, {}, DRMN_OUTPUTS},
  {"gchgchmp", GCHGCHMP_INPUTS},
  {"gtrfrks", GTRFRKS_INPUTS, {}, GTRFRKS_OUTPUTS, GTRFRKS_DIALS},
  {"gunmania", GUNMANIA_INPUTS},
  {"hndlchmp", DEFAULT_INPUTS, HNDLCHMP_ANALOG},
  {"hyperbbc", HYPERBBC_INPUTS},
  {"hypbbc2p", HYPBBC2P_INPUTS},
  {"mrtlbeat", MRTLBEAT_INPUTS},
  {"pnchmn", PNCHMN_INPUTS, {}, PNCHMN_OUTPUTS},
  {"stepchmp", HYPERBBC_INPUTS, {}, {}, {}, STEPCHMP_ACTIVE_HIGH},
}};

[[nodiscard]] const CabinetInputs* FindCabinetInputs(std::string_view input_profile)
{
  for (const CabinetInputs& cabinet : CABINET_INPUTS)
  {
    if (cabinet.input_profile == input_profile)
      return &cabinet;
  }
  return nullptr;
}

constexpr u8 ATA_STATUS_BSY = UINT8_C(0x80);
constexpr u8 ATA_STATUS_DRDY = UINT8_C(0x40);
constexpr u8 ATA_STATUS_DSC = UINT8_C(0x10);
constexpr u8 ATA_STATUS_DRQ = UINT8_C(0x08);
constexpr u8 ATA_STATUS_ERR = UINT8_C(0x01);
constexpr u8 ATA_DIAGNOSTIC_PASSED = UINT8_C(0x01);

constexpr u8 ATAPI_IREASON_COMMAND = UINT8_C(0x01);
constexpr u8 ATAPI_IREASON_IO = UINT8_C(0x02);
constexpr u8 ATAPI_PACKET_SIZE = UINT8_C(12);
constexpr u8 ATAPI_SENSE_SIZE = UINT8_C(18);
constexpr u8 ATAPI_INQUIRY_SIZE = UINT8_C(36);
constexpr u8 ATAPI_MODE_SENSE_10_AUDIO_SIZE = UINT8_C(24);
constexpr u8 ATAPI_MODE_HEADER_SIZE = UINT8_C(8);
constexpr u32 ATAPI_DATA_OUT_MAX_SIZE = 64;
constexpr u8 ATAPI_READ_CAPACITY_SIZE = UINT8_C(8);
constexpr u32 ATAPI_SECTOR_SIZE = 2048;
constexpr TickCount ATAPI_NEXT_SECTOR_DELAY = 4096;
constexpr TickCount ATAPI_IDLE_EVENT_DELAY = 0x7fffffff;

// READ TOC response: 4-byte header and one 8-byte descriptor per track, plus the lead-out.
constexpr u32 ATAPI_TOC_HEADER_SIZE = 4;
constexpr u32 ATAPI_TOC_DESCRIPTOR_SIZE = 8;
constexpr u32 ATAPI_MAX_TRACKS = 99;
constexpr u32 ATAPI_RESPONSE_MAX_SIZE = ATAPI_TOC_HEADER_SIZE + (ATAPI_MAX_TRACKS + 1) * ATAPI_TOC_DESCRIPTOR_SIZE;
constexpr u32 ATAPI_MAX_BYTE_COUNT = 0xfffe;
// Absolute CD addresses carry the 2 second lead-in pregap that logical block addresses leave out.
constexpr u32 CD_MSF_LBA_OFFSET = 2 * CDImage::FRAMES_PER_SECOND;

constexpr u8 SENSE_KEY_NOT_READY = UINT8_C(0x02);
constexpr u8 SENSE_KEY_MEDIUM_ERROR = UINT8_C(0x03);
constexpr u8 SENSE_KEY_ILLEGAL_REQUEST = UINT8_C(0x05);

constexpr u16 PackATAChars(char first, char second)
{
  return static_cast<u16>((static_cast<u16>(static_cast<u8>(first)) << 8) |
                          static_cast<u16>(static_cast<u8>(second)));
}

[[nodiscard]] constexpr u16 GetIdentifyPacketWord(u16 word_index)
{
  switch (word_index)
  {
    case 0:
      // ATAPI CD-ROM, removable media, 12-byte packet command set.
      return UINT16_C(0x85c0);

    case 23:
      return PackATAChars('1', '.');
    case 24:
      return PackATAChars('0', 'b');
    case 25:
    case 26:
      return PackATAChars(' ', ' ');

    case 27:
      return PackATAChars('M', 'A');
    case 28:
      return PackATAChars('T', 'S');
    case 29:
      return PackATAChars('H', 'I');
    case 30:
      return PackATAChars('T', 'A');
    case 31:
      return PackATAChars(' ', 'C');
    case 32:
      return PackATAChars('R', '-');
    case 33:
      return PackATAChars('5', '8');
    case 34:
      return PackATAChars('9', ' ');
    case 35:
    case 36:
    case 37:
    case 38:
    case 39:
    case 40:
    case 41:
    case 42:
    case 43:
    case 44:
    case 45:
    case 46:
      return PackATAChars(' ', ' ');

    case 49:
      // DMA capable. The System 573 DMA channel-5 data path is a later S573-02 step.
      return UINT16_C(0x0400);

    default:
      return 0;
  }
}

struct SenseData
{
  u8 key = 0;
  u8 asc = 0;
  u8 ascq = 0;
};

constexpr SenseData SENSE_INVALID_COMMAND = {SENSE_KEY_ILLEGAL_REQUEST, 0x20, 0x00};
constexpr SenseData SENSE_INVALID_FIELD = {SENSE_KEY_ILLEGAL_REQUEST, 0x24, 0x00};
constexpr SenseData SENSE_LBA_OUT_OF_RANGE = {SENSE_KEY_ILLEGAL_REQUEST, 0x21, 0x00};
constexpr SenseData SENSE_MEDIUM_NOT_PRESENT = {SENSE_KEY_NOT_READY, 0x3a, 0x00};
constexpr SenseData SENSE_UNRECOVERED_READ_ERROR = {SENSE_KEY_MEDIUM_ERROR, 0x11, 0x00};
constexpr SenseData SENSE_PARAMETER_LIST_LENGTH_ERROR = {SENSE_KEY_ILLEGAL_REQUEST, 0x1a, 0x00};
constexpr SenseData SENSE_INVALID_FIELD_IN_PARAMETER_LIST = {SENSE_KEY_ILLEGAL_REQUEST, 0x26, 0x00};
constexpr SenseData SENSE_ILLEGAL_MODE_FOR_TRACK = {SENSE_KEY_ILLEGAL_REQUEST, 0x64, 0x00};

// INQUIRY data of the Matsushita CR-589. The game matches the vendor and product, and the revision of the firmware its
// CD-ROM update installs.
constexpr std::array<u8, ATAPI_INQUIRY_SIZE> ATAPI_INQUIRY_DATA = {
  0x05, 0x80, 0x00, 0x21, 0x1f, 0x00, 0x00, 0x00, // header
  'M',  'A',  'T',  'S',  'H',  'I',  'T',  'A',  // vendor
  'C',  'D',  '-',  'R',  'O',  'M',  ' ',  'C',  // product
  'R',  '-',  '5',  '8',  '9',  ' ',  ' ',  ' ',  //
  'g',  's',  'c',  'b'};                         // revision

// Reads the user data of one sector, physical_lba counted from the start of the disc. The shared reader's data-only
// mode assumes Mode 2 Form 1 sectors: it skips a 24-byte header. System 573 discs also use Mode 1 sectors (16-byte
// header) and cooked tracks that store only the user data, so the offset follows the track's mode and, for raw tracks,
// the mode byte of the sector.
[[nodiscard]] static bool ReadDiscUserSector(CDImage& media, u32 physical_lba, std::span<u8, ATAPI_SECTOR_SIZE> data)
{
  std::array<u8, CDImage::RAW_SECTOR_SIZE> raw;
  if (!media.Seek(physical_lba))
    return false;

  const CDImage::TrackMode track_mode = media.GetTrackMode(static_cast<u8>(media.GetTrackNumber()));
  if (media.Read(CDImage::ReadMode::RawSector, 1, raw.data()) != 1)
    return false;

  constexpr u32 SECTOR_MODE_OFFSET = 15;
  constexpr u32 MODE1_DATA_OFFSET = 16;
  constexpr u32 MODE2_FORM1_DATA_OFFSET = 24;
  constexpr u32 MODE2_COOKED_DATA_OFFSET = 8; // after the subheader
  u32 data_offset = MODE2_FORM1_DATA_OFFSET;
  switch (track_mode)
  {
    case CDImage::TrackMode::Mode1:
    case CDImage::TrackMode::Mode2Form1:
      data_offset = 0;
      break;

    case CDImage::TrackMode::Mode2:
      data_offset = MODE2_COOKED_DATA_OFFSET;
      break;

    case CDImage::TrackMode::Mode1Raw:
    case CDImage::TrackMode::Mode2Raw:
      data_offset = (raw[SECTOR_MODE_OFFSET] == 1) ? MODE1_DATA_OFFSET : MODE2_FORM1_DATA_OFFSET;
      break;

    default:
      break;
  }

  std::copy_n(raw.begin() + data_offset, data.size(), data.begin());
  return true;
}

struct ATAPIState
{
  ATAPIState()
  {
    data_ready_event =
      std::make_unique<TimingEvent>("System 573 ATAPI Data Ready", 1, 1, &ATAPIState::DataReadyEventCallback, this);
  }

  ~ATAPIState()
  {
    if (data_ready_event)
      data_ready_event->Deactivate();
  }

  static void DataReadyEventCallback(void* param, TickCount, TickCount)
  {
    static_cast<ATAPIState*>(param)->OnDataReadyEvent();
  }

  void ScheduleDataReady(TickCount ticks)
  {
    data_ready_event->SetIntervalAndSchedule(ticks);
  }

  void OnDataReadyEvent()
  {
    // Park the reusable event first. If DMA immediately drains the sector,
    // FinishDiscSector() will replace this with the next-sector pacing delay.
    data_ready_event->Schedule(ATAPI_IDLE_EVENT_DELAY);

    if (completion_irq_pending)
    {
      completion_irq_pending = false;
      irq_pending = true;
      UpdateIRQ();
      return;
    }

    if (!disc_read_active || disc_sectors_remaining == 0)
      return;

    if (!LoadDiscSector(disc_lba))
      WARNING_LOG("[S573ATAPI] scheduled CD sector load failed lba={}", disc_lba);
  }

  void UpdateDMARequest() const
  {
    DMA::SetRequest(DMA::Channel::PIO,
                    disc_read_active && (status & ATA_STATUS_DRQ) != 0);
  }

  void SetMedia(std::unique_ptr<CDImage> image)
  {
    if (data_ready_event)
      data_ready_event->Deactivate();

    completion_irq_pending = false;
    data_out_active = false;
    media = std::move(image);
    cdda.SetMedia(media.get());
    disc_read_active = false;
    disc_lba = 0;
    disc_sectors_remaining = 0;
    disc_data_position = 0;
    data_buffer.fill(0);
    UpdateDMARequest();

    if (media)
    {
      INFO_LOG("[S573ATAPI] CD mounted path='{}' tracks={} disc_lba_count={} user_lba_count={} user_lba_offset={}",
               media->GetFileName(), media->GetTrackCount(), media->GetLBACount(),
               GetUserLBACount(), GetUserLBAOffset());
    }
    else
    {
      INFO_LOG("[S573ATAPI] CD media detached");
    }
  }

  [[nodiscard]] bool ReadUserSector(u32 physical_lba) { return ReadDiscUserSector(*media, physical_lba, data_buffer); }

  [[nodiscard]] u32 GetUserLBAOffset() const
  {
    if (!media || media->GetTrackCount() == 0)
      return 0;

    return media->GetTrackStartPosition(1);
  }

  [[nodiscard]] u32 GetUserLBACount() const
  {
    if (!media)
      return 0;

    const u32 offset = GetUserLBAOffset();
    const u32 disc_lba_count = media->GetLBACount();
    return (disc_lba_count > offset) ? (disc_lba_count - offset) : 0;
  }

  // Builds a READ TOC format 0 response from the mounted track list and returns its size. Returns 0 when start_track
  // is not a track of the disc. Track addresses are absolute positions on the disc: MSF form reports them as is and
  // LBA form drops the 150 frame lead-in pregap.
  [[nodiscard]] u32 BuildReadTOC(u8 start_track, bool msf)
  {
    const u32 track_count = std::min<u32>(media->GetTrackCount(), ATAPI_MAX_TRACKS);
    u32 index = 0;
    if (start_track == CDImage::LEAD_OUT_TRACK_NUMBER)
    {
      index = track_count;
    }
    else if (start_track != 0)
    {
      while (index < track_count && media->GetTrack(index + 1).track_number != start_track)
        index++;
      if (index == track_count)
        return 0;
    }

    const CDImage::Track& last_track = media->GetTrack(track_count);
    const u32 entry_count = track_count - index + 1;
    const u32 size = ATAPI_TOC_HEADER_SIZE + entry_count * ATAPI_TOC_DESCRIPTOR_SIZE;
    const u32 data_length = size - sizeof(u16);
    response[0] = static_cast<u8>(data_length >> 8);
    response[1] = static_cast<u8>(data_length);
    response[2] = static_cast<u8>(media->GetTrack(1).track_number);
    response[3] = static_cast<u8>(last_track.track_number);

    for (u32 i = 0; i < entry_count; i++)
    {
      const bool lead_out = (index + i) == track_count;
      const CDImage::Track& track = lead_out ? last_track : media->GetTrack(index + i + 1);
      const u32 address = lead_out ? media->GetLBACount() : track.start_lba;

      u8* descriptor = &response[ATAPI_TOC_HEADER_SIZE + i * ATAPI_TOC_DESCRIPTOR_SIZE];
      descriptor[0] = 0;
      descriptor[1] = static_cast<u8>((1u << 4) | (track.control.bits >> 4)); // ADR 1, control from the Q channel
      descriptor[2] = lead_out ? static_cast<u8>(CDImage::LEAD_OUT_TRACK_NUMBER) : static_cast<u8>(track.track_number);
      descriptor[3] = 0;
      if (msf)
      {
        const CDImage::Position position = CDImage::Position::FromLBA(address);
        descriptor[4] = 0;
        descriptor[5] = position.minute;
        descriptor[6] = position.second;
        descriptor[7] = position.frame;
      }
      else
      {
        const u32 lba = address - CD_MSF_LBA_OFFSET;
        descriptor[4] = static_cast<u8>(lba >> 24);
        descriptor[5] = static_cast<u8>(lba >> 16);
        descriptor[6] = static_cast<u8>(lba >> 8);
        descriptor[7] = static_cast<u8>(lba);
      }
    }

    return size;
  }

  // MODE SENSE(10) for page 0x0E (CD audio control), allocation length 24: an 8-byte header (medium type 0, no block
  // descriptors) followed by the 16-byte page.
  [[nodiscard]] u16 GetModeSense10AudioControlWord(u8 word_index) const
  {
    std::array<u8, ATAPI_MODE_SENSE_10_AUDIO_SIZE> data{};
    data[1] = ATAPI_MODE_SENSE_10_AUDIO_SIZE - sizeof(u16);
    std::array<u8, CDAudio::MODE_PAGE_SIZE> page;
    cdda.GetModePage(page);
    std::copy(page.begin(), page.end(), data.begin() + ATAPI_MODE_HEADER_SIZE);
    return static_cast<u16>(data[word_index * 2] | (data[(word_index * 2) + 1] << 8));
  }

  void BuildSenseResponse()
  {
    std::fill_n(response.begin(), ATAPI_SENSE_SIZE, UINT8_C(0));
    response[0] = 0x70; // current error, fixed format
    response[2] = sense.key;
    response[7] = static_cast<u8>(ATAPI_SENSE_SIZE - 8);
    response[12] = sense.asc;
    response[13] = sense.ascq;
    sense = {};
  }

  // Applies the CD audio control page of a MODE SELECT(10) parameter list: an 8-byte header, block descriptors and
  // then pages. The drive supports no other page.
  void CompleteModeSelect()
  {
    if (data_out_size < ATAPI_MODE_HEADER_SIZE)
    {
      CheckCondition(SENSE_PARAMETER_LIST_LENGTH_ERROR);
      return;
    }

    std::array<u8, CDAudio::MODE_PAGE_SIZE> audio_page;
    bool audio_page_present = false;
    u32 position =
      ATAPI_MODE_HEADER_SIZE + ((static_cast<u32>(data_out[6]) << 8) | static_cast<u32>(data_out[7]));
    while (position < data_out_size)
    {
      const u32 page_length = (position + 1) < data_out_size ? data_out[position + 1] : 0;
      if ((position + 2 + page_length) > data_out_size)
      {
        CheckCondition(SENSE_PARAMETER_LIST_LENGTH_ERROR);
        return;
      }

      if ((data_out[position] & 0x3f) != CDAudio::MODE_PAGE_CODE || page_length != (CDAudio::MODE_PAGE_SIZE - 2))
      {
        CheckCondition(SENSE_INVALID_FIELD_IN_PARAMETER_LIST);
        WARNING_LOG("[S573ATAPI] MODE SELECT(10) page=0x{:02X} length={} -> CHECK CONDITION",
                    static_cast<u32>(data_out[position] & 0x3f), page_length);
        return;
      }

      std::copy_n(data_out.begin() + position, audio_page.size(), audio_page.begin());
      audio_page_present = true;
      position += 2 + page_length;
    }

    if (audio_page_present)
      cdda.SetModePage(audio_page);

    CompleteGood();
  }

  void CompleteGood()
  {
    error = 0;
    sector_count = ATAPI_IREASON_COMMAND | ATAPI_IREASON_IO;
    status = ATA_STATUS_DRDY | ATA_STATUS_DSC;
    irq_pending = true;
    UpdateIRQ();
  }

  void CheckCondition(const SenseData& new_sense)
  {
    sense = new_sense;
    response_active = false;
    disc_read_active = false;
    disc_data_position = 0;
    disc_sectors_remaining = 0;
    UpdateDMARequest();

    error = static_cast<u8>(sense.key << 4);
    sector_count = ATAPI_IREASON_COMMAND | ATAPI_IREASON_IO;
    status = ATA_STATUS_DRDY | ATA_STATUS_ERR;
    irq_pending = true;
    UpdateIRQ();
  }

  // Starts a data-in phase of the first length bytes of the response buffer, one DRQ block per byte count limit.
  void BeginResponse(u32 length)
  {
    if (length == 0)
    {
      CompleteGood();
      return;
    }

    response_size = std::min<u32>(length, static_cast<u32>(response.size()));
    response_position = 0;
    response_active = true;
    BeginResponseBlock();
  }

  void BeginResponseBlock()
  {
    const u32 block_size = std::min(response_size - response_position, byte_count_limit);
    response_block_end = response_position + block_size;

    error = 0;
    sector_count = ATAPI_IREASON_IO;
    cylinder_low = static_cast<u8>(block_size);
    cylinder_high = static_cast<u8>(block_size >> 8);
    status = ATA_STATUS_DRDY | ATA_STATUS_DRQ;
    irq_pending = true;
    UpdateIRQ();
  }

  // An odd final byte is returned in the low half of the last word.
  [[nodiscard]] u16 ReadResponseWord()
  {
    const u16 low = response[response_position];
    const u16 high = ((response_position + 1) < response_size) ? response[response_position + 1] : 0;
    response_position = std::min(response_position + static_cast<u32>(sizeof(u16)), response_size);

    if (response_position >= response_block_end)
    {
      if (response_position >= response_size)
      {
        response_active = false;
        CompleteGood();
      }
      else
      {
        BeginResponseBlock();
      }
    }

    return static_cast<u16>(low | (high << 8));
  }

  [[nodiscard]] u16 GetReadCapacityWord(u8 word_index) const
  {
    const u32 last_lba =
      (GetUserLBACount() > 0) ? (GetUserLBACount() - 1) : UINT32_C(0xffffffff);

    switch (word_index)
    {
      case 0:
        return static_cast<u16>(((last_lba >> 24) & 0xff) |
                                (((last_lba >> 16) & 0xff) << 8));
      case 1:
        return static_cast<u16>(((last_lba >> 8) & 0xff) |
                                ((last_lba & 0xff) << 8));
      case 2:
        return UINT16_C(0x0000);
      case 3:
        return UINT16_C(0x0008);
      default:
        return 0;
    }
  }

  bool LoadDiscSector(u32 lba)
  {
    const u32 user_lba_count = GetUserLBACount();
    if (!media || lba >= user_lba_count)
    {
      ERROR_LOG("[S573ATAPI] READ user LBA {} outside mounted CD (user_lba_count={} disc_lba_count={})",
                lba, user_lba_count, media ? media->GetLBACount() : 0);
      CheckCondition(media ? SENSE_LBA_OUT_OF_RANGE : SENSE_MEDIUM_NOT_PRESENT);
      return false;
    }

    const u32 physical_lba = lba + GetUserLBAOffset();
    if (!ReadUserSector(physical_lba))
    {
      ERROR_LOG("[S573ATAPI] Failed reading CD user LBA {} (physical LBA {}) from '{}'",
                lba, physical_lba, media->GetFileName());
      CheckCondition(SENSE_UNRECOVERED_READ_ERROR);
      return false;
    }

    disc_lba = lba;
    disc_data_position = 0;
    status = ATA_STATUS_DRDY | ATA_STATUS_DRQ;
    sector_count = ATAPI_IREASON_IO;
    error = 0;
    irq_pending = true;
    UpdateDMARequest();
    UpdateIRQ();

    VERBOSE_LOG("[S573ATAPI] CD READ ready lba={} remaining={}",
                disc_lba, disc_sectors_remaining);
    return true;
  }

  void FinishDiscSector()
  {
    if (!disc_read_active)
      return;

    irq_pending = false;
    status = ATA_STATUS_BSY;
    UpdateDMARequest();
    UpdateIRQ();

    if (disc_sectors_remaining > 1)
    {
      disc_sectors_remaining--;
      disc_lba++;
      disc_data_position = 0;
      sector_count = ATAPI_IREASON_IO;
      ScheduleDataReady(ATAPI_NEXT_SECTOR_DELAY);
      return;
    }

    disc_sectors_remaining = 0;
    disc_read_active = false;
    disc_data_position = 0;
    status = ATA_STATUS_DRDY | ATA_STATUS_DSC;
    sector_count = ATAPI_IREASON_COMMAND | ATAPI_IREASON_IO;
    UpdateDMARequest();

    // DMARead() runs inside the DMA engine's device-to-RAM transfer callback, so the completion interrupt is raised
    // from the data-ready event after the transfer returns.
    irq_pending = false;
    UpdateIRQ();
    completion_irq_pending = true;
    ScheduleDataReady(ATAPI_NEXT_SECTOR_DELAY);
  }

  u16 ReadDiscDataWord()
  {
    if (!disc_read_active || (status & ATA_STATUS_DRQ) == 0 ||
        (disc_data_position + sizeof(u16)) > ATAPI_SECTOR_SIZE)
      return UINT16_C(0xffff);

    const u16 value = static_cast<u16>(data_buffer[disc_data_position]) |
                      (static_cast<u16>(data_buffer[disc_data_position + 1]) << 8);
    disc_data_position += sizeof(u16);
    if (disc_data_position >= ATAPI_SECTOR_SIZE)
      FinishDiscSector();
    return value;
  }

  void DMARead(u32* words, u32 word_count)
  {
    DEBUG_LOG("[S573ATAPI] DMA5 entry words={} active={} drq={} status=0x{:02X} lba={} pos={} remaining={}",
              word_count, disc_read_active ? 1 : 0,
              (status & ATA_STATUS_DRQ) != 0 ? 1 : 0,
              status, disc_lba, disc_data_position, disc_sectors_remaining);

    if (!disc_read_active || (status & ATA_STATUS_DRQ) == 0)
    {
      DEBUG_LOG("[S573ATAPI] DMA5 early return active={} drq={} status=0x{:02X}",
                disc_read_active ? 1 : 0,
                (status & ATA_STATUS_DRQ) != 0 ? 1 : 0,
                status);
      std::fill_n(words, word_count, UINT32_C(0xffffffff));
      return;
    }

    const u32 available_words =
      (ATAPI_SECTOR_SIZE - disc_data_position) / sizeof(u32);
    const u32 words_to_copy = std::min(word_count, available_words);

    for (u32 i = 0; i < words_to_copy; i++)
    {
      const u32 p = disc_data_position;
      words[i] = static_cast<u32>(data_buffer[p]) |
                 (static_cast<u32>(data_buffer[p + 1]) << 8) |
                 (static_cast<u32>(data_buffer[p + 2]) << 16) |
                 (static_cast<u32>(data_buffer[p + 3]) << 24);
      disc_data_position += sizeof(u32);
    }

    if (words_to_copy < word_count)
      std::fill(words + words_to_copy, words + word_count, UINT32_C(0xffffffff));

    if (disc_data_position >= ATAPI_SECTOR_SIZE)
      FinishDiscSector();

    DEV_LOG("[S573ATAPI] DMA5 transfer words={} lba={} bytes_consumed={} remaining_sectors={}",
            words_to_copy, disc_lba, disc_data_position, disc_sectors_remaining);
  }
  void Reset()
  {
    reset_asserted = false;
    sense = {};
    feature = 0;
    error = ATA_DIAGNOSTIC_PASSED;
    sector_count = 1;
    sector_number = 1;
    cylinder_low = UINT8_C(0x14);
    cylinder_high = UINT8_C(0xeb);
    device_head = 0;
    status = ATA_STATUS_DSC;
    command = 0;
    device_control = 0;
    identify_active = false;
    identify_word_index = 0;
    packet_active = false;
    packet_byte_index = 0;
    packet.fill(0);
    response_active = false;
    mode_sense_10_audio_active = false;
    mode_sense_10_audio_word_index = 0;
    read_capacity_active = false;
    read_capacity_word_index = 0;
    disc_read_active = false;
    disc_lba = 0;
    disc_sectors_remaining = 0;
    disc_data_position = 0;
    completion_irq_pending = false;
    data_out_active = false;
    cdda.Reset();
    data_buffer.fill(0);
    if (data_ready_event)
      data_ready_event->Deactivate();
    DMA::SetRequest(DMA::Channel::PIO, false);
    irq_pending = false;
    UpdateIRQ();
  }

  void SetDedicatedReset(bool asserted)
  {
    reset_asserted = asserted;
    sense = {};
    identify_active = false;
    identify_word_index = 0;
    packet_active = false;
    packet_byte_index = 0;
    packet.fill(0);
    response_active = false;
    mode_sense_10_audio_active = false;
    mode_sense_10_audio_word_index = 0;
    read_capacity_active = false;
    read_capacity_word_index = 0;
    disc_read_active = false;
    disc_lba = 0;
    disc_sectors_remaining = 0;
    disc_data_position = 0;
    completion_irq_pending = false;
    data_out_active = false;
    cdda.Reset();
    if (data_ready_event)
      data_ready_event->Deactivate();
    DMA::SetRequest(DMA::Channel::PIO, false);
    irq_pending = false;

    if (asserted)
    {
      error = 0;
      sector_count = 0;
      sector_number = 0;
      cylinder_low = 0;
      cylinder_high = 0;
      device_head = 0;
      status = ATA_STATUS_BSY;
      UpdateIRQ();
      return;
    }

    error = ATA_DIAGNOSTIC_PASSED;
    sector_count = 1;
    sector_number = 1;
    cylinder_low = UINT8_C(0x14);
    cylinder_high = UINT8_C(0xeb);
    device_head &= UINT8_C(0x10);
    status = ATA_STATUS_DSC;
    UpdateIRQ();
  }

  [[nodiscard]] u8 ReadCS0Byte(u32 byte_offset) const
  {
    if ((byte_offset & 1) != 0)
      return UINT8_C(0xff);

    switch (byte_offset)
    {
      case 0x02:
        return error;
      case 0x04:
        return sector_count;
      case 0x06:
        return sector_number;
      case 0x08:
        return cylinder_low;
      case 0x0a:
        return cylinder_high;
      case 0x0c:
        return device_head;
      case 0x0e:
        return status;
      default:
        return UINT8_C(0xff);
    }
  }

  [[nodiscard]] u32 ReadCS0(u32 width, u32 byte_offset)
  {
    if (byte_offset == 0x00 && width == 2)
    {
      if (disc_read_active)
        return ReadDiscDataWord();

      if (response_active)
        return ReadResponseWord();

      if (read_capacity_active)
      {
        const u16 value = GetReadCapacityWord(read_capacity_word_index);
        read_capacity_word_index++;
        if (read_capacity_word_index >= (ATAPI_READ_CAPACITY_SIZE / 2))
        {
          read_capacity_active = false;
          status = ATA_STATUS_DRDY | ATA_STATUS_DSC;
          sector_count = ATAPI_IREASON_COMMAND | ATAPI_IREASON_IO;
          irq_pending = true;
          UpdateIRQ();
        }
        return value;
      }

      if (mode_sense_10_audio_active)
      {
        const u16 value = GetModeSense10AudioControlWord(mode_sense_10_audio_word_index);
        mode_sense_10_audio_word_index++;
        if (mode_sense_10_audio_word_index >= (ATAPI_MODE_SENSE_10_AUDIO_SIZE / 2))
        {
          mode_sense_10_audio_active = false;
          status = ATA_STATUS_DRDY | ATA_STATUS_DSC;
          sector_count = ATAPI_IREASON_COMMAND | ATAPI_IREASON_IO;
          irq_pending = true;
          UpdateIRQ();
        }
        return value;
      }

      if (!identify_active)
        return UINT32_C(0x0000ffff);

      const u16 value = GetIdentifyPacketWord(identify_word_index);
      identify_word_index++;
      if (identify_word_index >= 256)
      {
        identify_active = false;
        status = ATA_STATUS_DRDY | ATA_STATUS_DSC;
        sector_count = ATAPI_IREASON_COMMAND | ATAPI_IREASON_IO;
        irq_pending = true;
        UpdateIRQ();
      }
      return value;
    }

    u32 value = 0;
    for (u32 i = 0; i < width; i++)
      value |= static_cast<u32>(ReadCS0Byte(byte_offset + i)) << (i * 8);

    // Reading the primary status register acknowledges the current ATA interrupt.
    if (byte_offset <= 0x0e && (byte_offset + width) > 0x0e)
    {
      irq_pending = false;
      UpdateIRQ();
    }

    return value;
  }

  [[nodiscard]] u32 ReadCS1(u32 width, u32 byte_offset) const
  {
    if (width == 1 && byte_offset == 0x0c)
      return status;
    return UINT32_C(0xffffffff);
  }

  bool WriteCS0(u32 width, u32 byte_offset, u32 value)
  {
    if (byte_offset == 0x00 && width == 2 && packet_active)
    {
      const u8 index = packet_byte_index;
      if ((index + 1) >= ATAPI_PACKET_SIZE)
        return false;

      packet[index] = static_cast<u8>(value);
      packet[index + 1] = static_cast<u8>(value >> 8);
      packet_byte_index = static_cast<u8>(index + 2);

      if (packet_byte_index >= ATAPI_PACKET_SIZE)
      {
        packet_active = false;

        DEV_LOG("[S573ATAPI] PACKET CDB captured: {:02X} {:02X} {:02X} {:02X} {:02X} {:02X} {:02X} {:02X} {:02X} "
                "{:02X} {:02X} {:02X}",
                static_cast<u32>(packet[0]), static_cast<u32>(packet[1]), static_cast<u32>(packet[2]),
                static_cast<u32>(packet[3]), static_cast<u32>(packet[4]), static_cast<u32>(packet[5]),
                static_cast<u32>(packet[6]), static_cast<u32>(packet[7]), static_cast<u32>(packet[8]),
                static_cast<u32>(packet[9]), static_cast<u32>(packet[10]), static_cast<u32>(packet[11]));

        // Sense data is kept until the next command that is not REQUEST SENSE or INQUIRY.
        if (packet[0] != 0x03 && packet[0] != 0x12)
          sense = {};

        switch (packet[0])
        {
          case 0x00: // TEST UNIT READY
            if (!media)
            {
              CheckCondition(SENSE_MEDIUM_NOT_PRESENT);
              WARNING_LOG("[S573ATAPI] TEST UNIT READY without media -> CHECK CONDITION");
              break;
            }

            CompleteGood();
            DEV_LOG("[S573ATAPI] TEST UNIT READY -> GOOD");
            break;

          case 0x03: // REQUEST SENSE
          {
            const u32 length = std::min<u32>(packet[4], ATAPI_SENSE_SIZE);
            BuildSenseResponse();
            BeginResponse(length);
            DEV_LOG("[S573ATAPI] REQUEST SENSE alloc={} -> {} byte data-in phase", static_cast<u32>(packet[4]), length);
            break;
          }

          case 0x12: // INQUIRY
          {
            if ((packet[1] & 0x03) != 0 || packet[2] != 0)
            {
              CheckCondition(SENSE_INVALID_FIELD);
              WARNING_LOG("[S573ATAPI] INQUIRY unsupported fields byte1=0x{:02X} page=0x{:02X} -> CHECK CONDITION",
                          static_cast<u32>(packet[1]), static_cast<u32>(packet[2]));
              break;
            }

            // The data is zero padded to the allocation length: the game's INQUIRY waits for every byte it asked for.
            const u32 length = packet[4];
            std::fill_n(response.begin(), length, UINT8_C(0));
            std::copy_n(ATAPI_INQUIRY_DATA.begin(), std::min<u32>(length, ATAPI_INQUIRY_SIZE), response.begin());
            BeginResponse(length);
            DEV_LOG("[S573ATAPI] INQUIRY alloc={} -> {} byte data-in phase", static_cast<u32>(packet[4]), length);
            break;
          }

          case 0x1b: // START STOP UNIT
          {
            // The drive has no tray model: eject, and any power condition other than start/stop, are rejected.
            const u32 power_condition = packet[4] >> 4;
            const bool load_eject = (packet[4] & 0x02) != 0;
            const bool start = (packet[4] & 0x01) != 0;
            if (power_condition != 0 || (load_eject && !start))
            {
              CheckCondition(SENSE_INVALID_FIELD);
              WARNING_LOG("[S573ATAPI] START STOP UNIT unsupported byte4=0x{:02X} -> CHECK CONDITION",
                          static_cast<u32>(packet[4]));
              break;
            }

            if (start && !media)
            {
              CheckCondition(SENSE_MEDIUM_NOT_PRESENT);
              WARNING_LOG("[S573ATAPI] START STOP UNIT start without media -> CHECK CONDITION");
              break;
            }

            if (!start)
              cdda.Stop();

            CompleteGood();
            DEV_LOG("[S573ATAPI] START STOP UNIT byte4=0x{:02X} -> GOOD", static_cast<u32>(packet[4]));
            break;
          }

          case 0xbb: // SET CD SPEED
          {
            // The emulated drive has no spindle speed. The read speed (kB/s, 0xFFFF for the maximum) and the write
            // speed are accepted; the reserved CDB bytes must be zero.
            if (packet[1] != 0 || std::any_of(packet.begin() + 6, packet.begin() + 11, [](u8 b) { return b != 0; }))
            {
              CheckCondition(SENSE_INVALID_FIELD);
              WARNING_LOG("[S573ATAPI] SET CD SPEED unsupported reserved fields -> CHECK CONDITION");
              break;
            }

            CompleteGood();
            DEV_LOG("[S573ATAPI] SET CD SPEED read={} kB/s -> GOOD",
                    (static_cast<u32>(packet[2]) << 8) | static_cast<u32>(packet[3]));
            break;
          }

          case 0x25: // READ CAPACITY(10)
          {
            bool unsupported_fields = false;
            for (u8 i = 1; i < ATAPI_PACKET_SIZE; i++)
              unsupported_fields |= (packet[i] != 0);

            if (unsupported_fields)
            {
              CheckCondition(SENSE_INVALID_FIELD);
              WARNING_LOG("[S573ATAPI] READ CAPACITY unsupported nonzero CDB fields -> CHECK CONDITION");
              break;
            }

            if (!media)
            {
              CheckCondition(SENSE_MEDIUM_NOT_PRESENT);
              WARNING_LOG("[S573ATAPI] READ CAPACITY without media -> CHECK CONDITION");
              break;
            }

            mode_sense_10_audio_active = false;
            mode_sense_10_audio_word_index = 0;
            read_capacity_active = true;
            read_capacity_word_index = 0;
            error = 0;
            sector_count = ATAPI_IREASON_IO;
            cylinder_low = ATAPI_READ_CAPACITY_SIZE;
            cylinder_high = 0;
            status = ATA_STATUS_DRDY | ATA_STATUS_DRQ;
            irq_pending = true;
            UpdateIRQ();
            DEV_LOG("[S573ATAPI] READ CAPACITY -> 8-byte capacity data-in phase");
            break;
          }

          case 0x43: // READ TOC/PMA/ATIP
          {
            const bool msf = (packet[1] & 0x02) != 0;
            u8 format = packet[2] & 0x0f;
            if (format == 0)
              format = packet[9] >> 6; // format field of the original ATAPI CDB layout
            const u32 allocation_length = (static_cast<u32>(packet[7]) << 8) | static_cast<u32>(packet[8]);

            if (format != 0)
            {
              CheckCondition(SENSE_INVALID_FIELD);
              WARNING_LOG("[S573ATAPI] READ TOC unsupported format={} -> CHECK CONDITION", static_cast<u32>(format));
              break;
            }

            if (!media || media->GetTrackCount() == 0)
            {
              CheckCondition(SENSE_MEDIUM_NOT_PRESENT);
              WARNING_LOG("[S573ATAPI] READ TOC without media -> CHECK CONDITION");
              break;
            }

            const u32 size = BuildReadTOC(packet[6], msf);
            if (size == 0)
            {
              CheckCondition(SENSE_INVALID_FIELD);
              WARNING_LOG("[S573ATAPI] READ TOC start=0x{:02X} is not a track -> CHECK CONDITION",
                          static_cast<u32>(packet[6]));
              break;
            }

            const u32 length = std::min(size, allocation_length);
            BeginResponse(length);
            DEV_LOG("[S573ATAPI] READ TOC {} start=0x{:02X} alloc={} -> {} of {} bytes", msf ? "MSF" : "LBA",
                    static_cast<u32>(packet[6]), allocation_length, length, size);
            break;
          }

          case 0x5a: // MODE SENSE(10)
          {
            const u16 allocation_length =
              static_cast<u16>((static_cast<u16>(packet[7]) << 8) | static_cast<u16>(packet[8]));
            if (packet[1] != 0 || packet[2] != UINT8_C(0x0e) || packet[3] != 0 || packet[4] != 0 ||
                packet[5] != 0 || packet[6] != 0 || allocation_length != ATAPI_MODE_SENSE_10_AUDIO_SIZE ||
                packet[9] != 0 || packet[10] != 0 || packet[11] != 0)
            {
              CheckCondition(SENSE_INVALID_FIELD);
              WARNING_LOG(
                "[S573ATAPI] MODE SENSE(10) unsupported fields byte1=0x{:02X} page=0x{:02X} alloc={} -> "
                "CHECK CONDITION",
                static_cast<u32>(packet[1]), static_cast<u32>(packet[2]), static_cast<u32>(allocation_length));
              break;
            }

            mode_sense_10_audio_active = true;
            mode_sense_10_audio_word_index = 0;
            error = 0;
            sector_count = ATAPI_IREASON_IO;
            cylinder_low = ATAPI_MODE_SENSE_10_AUDIO_SIZE;
            cylinder_high = 0;
            status = ATA_STATUS_DRDY | ATA_STATUS_DRQ;
            irq_pending = true;
            UpdateIRQ();
            DEV_LOG("[S573ATAPI] MODE SENSE(10) page=0x0E -> 24-byte CD Audio Control data-in phase");
            break;
          }

          case 0x55: // MODE SELECT(10)
          {
            // Page format only: the parameter list is the 8-byte header followed by mode pages.
            const u32 length = (static_cast<u32>(packet[7]) << 8) | static_cast<u32>(packet[8]);
            if (packet[1] != UINT8_C(0x10) || packet[2] != 0 || packet[3] != 0 || packet[4] != 0 || packet[5] != 0 ||
                packet[6] != 0 || packet[9] != 0 || packet[10] != 0 || packet[11] != 0 ||
                length > ATAPI_DATA_OUT_MAX_SIZE)
            {
              CheckCondition(SENSE_INVALID_FIELD);
              WARNING_LOG("[S573ATAPI] MODE SELECT(10) unsupported fields byte1=0x{:02X} length={} -> CHECK CONDITION",
                          static_cast<u32>(packet[1]), length);
              break;
            }

            if (length == 0)
            {
              CompleteGood();
              break;
            }

            data_out_size = length;
            data_out_position = 0;
            data_out_active = true;
            error = 0;
            sector_count = 0;
            cylinder_low = static_cast<u8>(length);
            cylinder_high = static_cast<u8>(length >> 8);
            status = ATA_STATUS_DRDY | ATA_STATUS_DRQ;
            irq_pending = true;
            UpdateIRQ();
            DEBUG_LOG("[S573ATAPI] MODE SELECT(10) length={} -> data-out phase", length);
            break;
          }

          case 0x45: // PLAY AUDIO(10)
          case 0xa5: // PLAY AUDIO(12)
          {
            // Both take a 32-bit starting LBA; the transfer length is 16 bits in the 10-byte form and 32 in the 12-byte.
            const bool play12 = (packet[0] == 0xa5);
            const char* name = play12 ? "PLAY AUDIO(12)" : "PLAY AUDIO(10)";
            const u32 lba = (static_cast<u32>(packet[2]) << 24) | (static_cast<u32>(packet[3]) << 16) |
                            (static_cast<u32>(packet[4]) << 8) | static_cast<u32>(packet[5]);
            const u32 sector_count_to_play =
              play12 ? ((static_cast<u32>(packet[6]) << 24) | (static_cast<u32>(packet[7]) << 16) |
                        (static_cast<u32>(packet[8]) << 8) | static_cast<u32>(packet[9])) :
                       ((static_cast<u32>(packet[7]) << 8) | static_cast<u32>(packet[8]));
            if (packet[1] != 0 || packet[10] != 0 || packet[11] != 0 || (!play12 && (packet[6] != 0 || packet[9] != 0)))
            {
              CheckCondition(SENSE_INVALID_FIELD);
              WARNING_LOG("[S573ATAPI] {} unsupported reserved fields -> CHECK CONDITION", name);
              break;
            }

            if (!media)
            {
              CheckCondition(SENSE_MEDIUM_NOT_PRESENT);
              WARNING_LOG("[S573ATAPI] {} without media -> CHECK CONDITION", name);
              break;
            }

            // A transfer length of zero plays nothing and is not an error.
            if (sector_count_to_play == 0)
            {
              CompleteGood();
              break;
            }

            switch (cdda.Play(lba, sector_count_to_play))
            {
              case CDAudio::PlayResult::Started:
                CompleteGood();
                DEBUG_LOG("[S573ATAPI] {} lba={} count={} -> GOOD", name, lba, sector_count_to_play);
                break;

              case CDAudio::PlayResult::OutOfRange:
                CheckCondition(SENSE_LBA_OUT_OF_RANGE);
                WARNING_LOG("[S573ATAPI] {} lba={} count={} out of range -> CHECK CONDITION", name, lba,
                            sector_count_to_play);
                break;

              case CDAudio::PlayResult::NotAudio:
                CheckCondition(SENSE_ILLEGAL_MODE_FOR_TRACK);
                WARNING_LOG("[S573ATAPI] {} lba={} is not an audio track -> CHECK CONDITION", name, lba);
                break;

              case CDAudio::PlayResult::ReadError:
                CheckCondition(SENSE_UNRECOVERED_READ_ERROR);
                WARNING_LOG("[S573ATAPI] {} lba={} read error -> CHECK CONDITION", name, lba);
                break;
            }
            break;
          }

          case 0x4b: // PAUSE/RESUME
          {
            bool unsupported_fields = (packet[8] & ~UINT8_C(0x01)) != 0;
            for (u8 i = 1; i < 8; i++)
              unsupported_fields |= (packet[i] != 0);
            for (u8 i = 9; i < ATAPI_PACKET_SIZE; i++)
              unsupported_fields |= (packet[i] != 0);

            if (unsupported_fields)
            {
              CheckCondition(SENSE_INVALID_FIELD);
              WARNING_LOG("[S573ATAPI] PAUSE/RESUME unsupported nonzero CDB fields -> CHECK CONDITION");
              break;
            }

            if (!media)
            {
              CheckCondition(SENSE_MEDIUM_NOT_PRESENT);
              WARNING_LOG("[S573ATAPI] PAUSE/RESUME without media -> CHECK CONDITION");
              break;
            }

            if ((packet[8] & 0x01) != 0)
              cdda.Resume();
            else
              cdda.Pause();

            CompleteGood();
            DEBUG_LOG("[S573ATAPI] PAUSE/RESUME {} -> GOOD", (packet[8] & 0x01) != 0 ? "resume" : "pause");
            break;
          }

          case 0x42: // READ SUB-CHANNEL
          {
            const bool msf = (packet[1] & 0x02) != 0;
            const bool current_position = (packet[2] & 0x40) != 0;
            const u32 allocation_length = (static_cast<u32>(packet[7]) << 8) | static_cast<u32>(packet[8]);
            if ((packet[1] & ~UINT8_C(0x02)) != 0 || (packet[2] & ~UINT8_C(0x40)) != 0 ||
                (current_position && packet[3] != 0x01) || packet[4] != 0 || packet[5] != 0 || packet[6] != 0 ||
                packet[9] != 0 || packet[10] != 0 || packet[11] != 0)
            {
              CheckCondition(SENSE_INVALID_FIELD);
              WARNING_LOG("[S573ATAPI] READ SUB-CHANNEL unsupported fields byte1=0x{:02X} byte2=0x{:02X} format={} "
                          "-> CHECK CONDITION",
                          static_cast<u32>(packet[1]), static_cast<u32>(packet[2]), static_cast<u32>(packet[3]));
              break;
            }

            if (!media)
            {
              CheckCondition(SENSE_MEDIUM_NOT_PRESENT);
              WARNING_LOG("[S573ATAPI] READ SUB-CHANNEL without media -> CHECK CONDITION");
              break;
            }

            const u32 size = cdda.BuildSubChannel(response.data(), msf, current_position);
            BeginResponse(std::min(size, allocation_length));
            DEBUG_LOG("[S573ATAPI] READ SUB-CHANNEL {} alloc={} -> {} bytes", msf ? "MSF" : "LBA", allocation_length,
                      std::min(size, allocation_length));
            break;
          }

          case 0x28: // READ(10)
          case 0xa8: // READ(12)
          {
            const u32 requested_lba =
              (static_cast<u32>(packet[2]) << 24) |
              (static_cast<u32>(packet[3]) << 16) |
              (static_cast<u32>(packet[4]) << 8) |
              static_cast<u32>(packet[5]);

            const u32 transfer_length =
              (packet[0] == UINT8_C(0xa8)) ?
                ((static_cast<u32>(packet[6]) << 24) |
                 (static_cast<u32>(packet[7]) << 16) |
                 (static_cast<u32>(packet[8]) << 8) |
                 static_cast<u32>(packet[9])) :
                ((static_cast<u32>(packet[7]) << 8) |
                 static_cast<u32>(packet[8]));

            if (transfer_length == 0)
            {
              disc_read_active = false;
              UpdateDMARequest();
              CompleteGood();
              DEV_LOG("[S573ATAPI] READ(10/12) zero transfer length -> GOOD");
              break;
            }

            if (!media)
            {
              CheckCondition(SENSE_MEDIUM_NOT_PRESENT);
              WARNING_LOG("[S573ATAPI] READ(10/12) requested without mounted CD -> CHECK CONDITION");
              break;
            }

            if (static_cast<u64>(requested_lba) + static_cast<u64>(transfer_length) >
                static_cast<u64>(GetUserLBACount()))
            {
              CheckCondition(SENSE_LBA_OUT_OF_RANGE);
              WARNING_LOG("[S573ATAPI] READ(10/12) out of range lba={} count={} capacity={} -> CHECK CONDITION",
                          requested_lba, transfer_length, GetUserLBACount());
              break;
            }

            identify_active = false;
            identify_word_index = 0;
            mode_sense_10_audio_active = false;
            mode_sense_10_audio_word_index = 0;
            read_capacity_active = false;
            read_capacity_word_index = 0;

            disc_read_active = true;
            disc_lba = requested_lba;
            disc_sectors_remaining = transfer_length;
            disc_data_position = 0;
            cylinder_low = 0;
            cylinder_high = UINT8_C(0x08);
            status = ATA_STATUS_DRDY | ATA_STATUS_DRQ;
            sector_count = ATAPI_IREASON_IO;
            error = 0;
            irq_pending = false;
            UpdateIRQ();

            if (LoadDiscSector(disc_lba))
            {
              DEV_LOG("[S573ATAPI] READ(10/12) lba={} count={} -> CD sector ready/DMA5", requested_lba,
                      transfer_length);
            }
            else
            {
              WARNING_LOG("[S573ATAPI] READ(10/12) lba={} count={} -> sector load failed",
                          requested_lba, transfer_length);
            }
            break;
          }

          default:
            mode_sense_10_audio_active = false;
            mode_sense_10_audio_word_index = 0;
            read_capacity_active = false;
            read_capacity_word_index = 0;
            CheckCondition(SENSE_INVALID_COMMAND);
            WARNING_LOG("[S573ATAPI] PACKET opcode 0x{:02X} not implemented -> CHECK CONDITION",
                        static_cast<u32>(packet[0]));
            break;
        }
      }

      return true;
    }

    if (byte_offset == 0x00 && width == 2 && data_out_active)
    {
      data_out[data_out_position] = static_cast<u8>(value);
      data_out[data_out_position + 1] = static_cast<u8>(value >> 8);
      data_out_position += sizeof(u16);
      if (data_out_position >= data_out_size)
      {
        data_out_active = false;
        CompleteModeSelect();
      }
      return true;
    }

    if (width != 1 || (byte_offset & 1) != 0)
      return false;

    const u8 data = static_cast<u8>(value);
    switch (byte_offset)
    {
      case 0x02:
        feature = data;
        return true;
      case 0x04:
        sector_count = data;
        return true;
      case 0x06:
        sector_number = data;
        return true;
      case 0x08:
        cylinder_low = data;
        return true;
      case 0x0a:
        cylinder_high = data;
        return true;
      case 0x0c:
        device_head = data;
        return true;

      case 0x0e:
        command = data;
        irq_pending = false;
        UpdateIRQ();

        if (command == UINT8_C(0xa0))
        {
          // PACKET command phase. Request one 12-byte CDB through the 16-bit
          // data register. Completed CDBs are dispatched by the narrow opcode
          // subset proven by the current GX700 drive-check trace.
          identify_active = false;
          identify_word_index = 0;
          response_active = false;
          mode_sense_10_audio_active = false;
          mode_sense_10_audio_word_index = 0;
          read_capacity_active = false;
          read_capacity_word_index = 0;
          data_out_active = false;
          packet.fill(0);
          packet_byte_index = 0;
          packet_active = true;

          // The host byte count limit bounds each data-in DRQ block; zero selects the largest even count.
          const u32 limit = static_cast<u32>(cylinder_low) | (static_cast<u32>(cylinder_high) << 8);
          byte_count_limit = (limit == 0) ? ATAPI_MAX_BYTE_COUNT : (std::min(limit, ATAPI_MAX_BYTE_COUNT) & ~1u);
          error = 0;
          sector_count = ATAPI_IREASON_COMMAND;
          status = ATA_STATUS_DRQ;
          return true;
        }

        if (command == UINT8_C(0xa1))
        {
          // IDENTIFY PACKET DEVICE: one 512-byte PIO data-in phase.
          error = 0;
          sector_count = ATAPI_IREASON_IO;
          cylinder_low = 0;
          cylinder_high = UINT8_C(0x02);
          status = ATA_STATUS_DRDY | ATA_STATUS_DRQ;
          identify_active = true;
          identify_word_index = 0;
          packet_active = false;
          packet_byte_index = 0;
          response_active = false;
          mode_sense_10_audio_active = false;
          mode_sense_10_audio_word_index = 0;
          read_capacity_active = false;
          read_capacity_word_index = 0;
          irq_pending = true;
          UpdateIRQ();
          return true;
        }

        if (command == UINT8_C(0xef))
        {
          // SET FEATURES. The System 573 BIOS uses this during ATAPI drive
          // initialization after IDENTIFY PACKET DEVICE. The selected feature
          // and sector-count parameter remain latched as task-file state.
          identify_active = false;
          identify_word_index = 0;
          packet_active = false;
          packet_byte_index = 0;
          response_active = false;
          mode_sense_10_audio_active = false;
          mode_sense_10_audio_word_index = 0;
          read_capacity_active = false;
          read_capacity_word_index = 0;
          error = 0;
          status = ATA_STATUS_DRDY | ATA_STATUS_DSC;
          irq_pending = true;
          UpdateIRQ();
          return true;
        }

        return false;

      default:
        return false;
    }
  }

  bool WriteCS1(u32 width, u32 byte_offset, u32 value)
  {
    if (width != 1 || byte_offset != 0x0c)
      return false;

    const u8 data = static_cast<u8>(value);
    const bool old_srst = (device_control & UINT8_C(0x04)) != 0;
    const bool new_srst = (data & UINT8_C(0x04)) != 0;
    device_control = data;

    if (!old_srst && new_srst)
      SetDedicatedReset(true);
    else if (old_srst && !new_srst)
      SetDedicatedReset(false);
    else
      UpdateIRQ();

    return true;
  }

  void ClearIRQ()
  {
    irq_pending = false;
    UpdateIRQ();
  }

  bool DoState(StateWrapper& sw)
  {
    sw.Do(&reset_asserted);
    sw.Do(&feature);
    sw.Do(&error);
    sw.Do(&sector_count);
    sw.Do(&sector_number);
    sw.Do(&cylinder_low);
    sw.Do(&cylinder_high);
    sw.Do(&device_head);
    sw.Do(&status);
    sw.Do(&command);
    sw.Do(&device_control);
    sw.Do(&identify_active);
    sw.Do(&identify_word_index);
    sw.DoArray(packet.data(), packet.size());
    sw.Do(&packet_byte_index);
    sw.Do(&packet_active);
    sw.Do(&sense.key);
    sw.Do(&sense.asc);
    sw.Do(&sense.ascq);
    sw.DoArray(response.data(), response.size());
    sw.Do(&response_size);
    sw.Do(&response_position);
    sw.Do(&response_block_end);
    sw.Do(&byte_count_limit);
    sw.Do(&response_active);
    sw.Do(&mode_sense_10_audio_word_index);
    sw.Do(&mode_sense_10_audio_active);
    sw.Do(&read_capacity_word_index);
    sw.Do(&read_capacity_active);
    sw.DoArray(data_out.data(), data_out.size());
    sw.Do(&data_out_size);
    sw.Do(&data_out_position);
    sw.Do(&data_out_active);
    sw.DoArray(data_buffer.data(), data_buffer.size());
    sw.Do(&disc_data_position);
    sw.Do(&disc_lba);
    sw.Do(&disc_sectors_remaining);
    sw.Do(&disc_read_active);
    sw.Do(&completion_irq_pending);
    sw.Do(&irq_pending);

    bool event_active = data_ready_event->IsActive();
    sw.Do(&event_active);
    if (sw.IsReading())
    {
      if (sw.HasError() || packet_byte_index > packet.size() || response_size > response.size() ||
          response_position > response.size() || response_block_end > response.size() ||
          data_out_size > data_out.size() || data_out_position > data_out.size() ||
          disc_data_position > data_buffer.size() || identify_word_index > 256 ||
          byte_count_limit > ATAPI_MAX_BYTE_COUNT || (byte_count_limit & 1) != 0)
      {
        return false;
      }

      // A transfer in progress has its next word inside its data; a finished one may leave its position at the end.
      // The packet and data-out buffers are filled a word at a time from the start.
      if ((packet_active && (packet_byte_index >= packet.size() || (packet_byte_index & 1) != 0)) ||
          (response_active && (response_position >= response_size || response_block_end > response_size)) ||
          (data_out_active && (data_out_position >= data_out_size || (data_out_position & 1) != 0)) ||
          (identify_active && identify_word_index >= 256) ||
          (mode_sense_10_audio_active && mode_sense_10_audio_word_index >= (ATAPI_MODE_SENSE_10_AUDIO_SIZE / 2)) ||
          (read_capacity_active && read_capacity_word_index >= (ATAPI_READ_CAPACITY_SIZE / 2)))
      {
        return false;
      }

      if (event_active)
        data_ready_event->Schedule(1);
      else
        data_ready_event->Deactivate();
    }

    if (!cdda.DoState(sw))
      return false;

    if (sw.IsReading())
    {
      UpdateDMARequest();
      UpdateIRQ();
    }
    return !sw.HasError();
  }

  void UpdateIRQ() const
  {
    const bool irq_enabled = (device_control & UINT8_C(0x02)) == 0;
    InterruptController::SetLineState(InterruptController::IRQ::IRQ10, irq_pending && irq_enabled);
  }

  bool reset_asserted = false;
  u8 feature = 0;
  u8 error = ATA_DIAGNOSTIC_PASSED;
  u8 sector_count = 1;
  u8 sector_number = 1;
  u8 cylinder_low = UINT8_C(0x14);
  u8 cylinder_high = UINT8_C(0xeb);
  u8 device_head = 0;
  u8 status = ATA_STATUS_DSC;
  u8 command = 0;
  u8 device_control = 0;
  bool identify_active = false;
  u16 identify_word_index = 0;
  std::array<u8, ATAPI_PACKET_SIZE> packet{};
  u8 packet_byte_index = 0;
  bool packet_active = false;
  SenseData sense;
  std::array<u8, ATAPI_RESPONSE_MAX_SIZE> response{};
  u32 response_size = 0;
  u32 response_position = 0;
  u32 response_block_end = 0;
  u32 byte_count_limit = ATAPI_MAX_BYTE_COUNT;
  bool response_active = false;
  u8 mode_sense_10_audio_word_index = 0;
  bool mode_sense_10_audio_active = false;
  u8 read_capacity_word_index = 0;
  bool read_capacity_active = false;
  std::array<u8, ATAPI_DATA_OUT_MAX_SIZE> data_out{};
  u32 data_out_size = 0;
  u32 data_out_position = 0;
  bool data_out_active = false;

  std::unique_ptr<CDImage> media;
  CDAudio cdda;
  std::array<u8, ATAPI_SECTOR_SIZE> data_buffer{};
  u32 disc_data_position = 0;
  u32 disc_lba = 0;
  u32 disc_sectors_remaining = 0;
  bool disc_read_active = false;
  std::unique_ptr<TimingEvent> data_ready_event;
  bool completion_irq_pending = false;

  bool irq_pending = false;
};

u32 s_security_latch_trace_count = 0;

// GE765-PWB(B)A I/O board of the fishing games. A NEC uPD4701 counts the reel's encoder on its Y axis: each read
// latches the 12-bit count, the low byte at 0x98 and the upper four bits at 0x9A, whose upper nibble holds the
// chip's switch inputs; the reel button is on the second (bit 5). The game's I/O check shows the button only while
// bit 7 stays clear. The game clears the count by writing 0xA0 after each read. The reel motor and brake drive
// levels are written to 0x80 and 0x88.
class FishingIOBoard
{
public:
  static constexpr u32 WINDOW_SIZE = 0x100;

  void Reset(u32 position)
  {
    m_start = position;
    m_motor = 0;
    m_brake = 0;
  }

  [[nodiscard]] u16 ReadRegister(u32 byte_offset, u32 position, bool reel_button) const
  {
    const u32 count = (position - m_start) & 0xfff;
    switch (byte_offset)
    {
      case 0x98:
        return static_cast<u16>(count & 0xff);
      case 0x9a:
        return static_cast<u16>((count >> 8) | (reel_button ? 0x20 : 0x00));
      default:
        return 0;
    }
  }

  void WriteRegister(u32 byte_offset, u16 value, u32 position)
  {
    switch (byte_offset)
    {
      case 0x80:
        m_motor = static_cast<u8>(value);
        break;
      case 0x88:
        m_brake = static_cast<u8>(value);
        break;
      case 0xa0:
        m_start = position;
        break;
      default:
        break;
    }
  }

  [[nodiscard]] u8 GetMotor() const { return m_motor; }
  [[nodiscard]] u8 GetBrake() const { return m_brake; }

  bool DoState(StateWrapper& sw)
  {
    sw.Do(&m_start);
    sw.Do(&m_motor);
    sw.Do(&m_brake);
    return !sw.HasError();
  }

private:
  u32 m_start = 0;
  u8 m_motor = 0;
  u8 m_brake = 0;
};

// GunMania's I/O board. The register map comes from the GL906 JAA program; MAME documents the motor bits at 0xA8 and
// the tank shutter and cable holder lines on IN2/IN3. The cabinet fires real airsoft pellets at a target sensor in
// front of the screen. Here the mechanism is functional: a trigger press makes the game command a shot, and the
// emulated board answers with the muzzle sensor pulse and a target sensor impact where the light gun points. The
// game's own hit decoding, calibration, targets and scoring are unchanged.
//
// 0x80 R  target sensor column (bits 0-6, 0 = no impact), board DS2401 line (bit 7)
// 0x88 R  target sensor row (bits 0-6), front-side gun safety sensor (bit 7, low: gun inside the firing area)
// 0x90 W  bit 0 enables the target sensor, bit 2 the gun safety sensors (bit 1 is pulsed with it), bits 4-6 button
//         lamps
// 0x98 W  bits 1/4/6 shot outputs, bit 5 DS2401 line (low pulls it low)
// 0xA8 W  tank shutter (bit 1 close, bit 3 open), pellet feed (bit 4 forward, bit 6 reverse), cable holder (bit 5
//         release, bit 7 catch)
// 0xB0 W  bit 4 latches the feed motor encoder count into 0xD0 and clears it
// 0xC0 R  bit 7 pellet sensor: pellets passing in the feed, and the shot leaving the gun
// 0xD0 R  latched feed encoder count
class GunManiaIOBoard
{
public:
  static constexpr u32 WINDOW_SIZE = 0x100;

  void Initialize(const std::optional<DS2401Serial>& identity, u64 ticks_per_second)
  {
    m_ticks_per_second = std::max<u64>(ticks_per_second, 1);
    m_has_identity = identity.has_value();
    if (m_has_identity)
      m_identity.Initialize(*identity, m_ticks_per_second, "GunMania board DS2401");
  }

  void Reset(u64 now)
  {
    m_control = 0;
    m_gun = 0;
    m_motor = 0;
    m_encoder_control = 0;
    m_last_update = now;
    m_shutter_travel = 0;
    m_cable_released = false;
    m_encoder_fraction = 0;
    m_encoder_count = 0;
    m_encoder_latch = 0;
    m_feed_time = 0;
    m_shot_time = 0;
    m_shot_fired = false;
    m_impact_column = 0;
    m_impact_row = 0;
    if (m_has_identity)
      m_identity.Reset();
  }

  [[nodiscard]] u16 ReadRegister(u32 offset, u64 now)
  {
    Advance(now);
    switch (offset)
    {
      case 0x80:
        return static_cast<u16>((IsImpactVisible(now) ? m_impact_column : 0) |
                                ((!m_has_identity || m_identity.ReadLine(now)) ? 0x80 : 0));
      case 0x88:
        return static_cast<u16>((IsImpactVisible(now) ? m_impact_row : 0) |
                                (IsGunInFiringArea() ? 0 : FRONT_SAFETY_LINE));
      case 0xc0:
        return IsPelletSensed(now) ? 0x80 : 0;
      case 0xd0:
        return m_encoder_latch;
      default:
        return 0;
    }
  }

  void WriteRegister(u32 offset, u16 value, u64 now)
  {
    Advance(now);
    switch (offset)
    {
      case 0x90:
        m_control = value;
        break;

      case 0x98:
        // The shot outputs rise together when the game accepts a trigger press.
        if ((value & GUN_SHOT_OUTPUTS) != 0 && (m_gun & GUN_SHOT_OUTPUTS) == 0)
          FireShot(now);
        if (m_has_identity)
          m_identity.SetHostDrive((value & GUN_DS2401_LINE) == 0, now);
        m_gun = value;
        break;

      case 0xa8:
        if ((value & MOTOR_CABLE_MASK) == MOTOR_CABLE_RELEASE)
          m_cable_released = true;
        else if ((value & MOTOR_CABLE_MASK) == MOTOR_CABLE_CATCH)
          m_cable_released = false;
        if (value != m_motor)
        {
          DEV_LOG("GunMania motors 0x{:02X}: shutter {}, feed {}, cable {}", value & 0xff,
                  (value & MOTOR_SHUTTER_CLOSE) ? "close" : (value & MOTOR_SHUTTER_OPEN) ? "open" : "stop",
                  (value & MOTOR_FEED_FORWARD) ? "forward" : (value & MOTOR_FEED_REVERSE) ? "reverse" : "stop",
                  m_cable_released ? "released" : "caught");
        }
        m_motor = value;
        break;

      case 0xb0:
        if ((value & ENCODER_LATCH) != 0 && (m_encoder_control & ENCODER_LATCH) == 0)
        {
          m_encoder_latch = static_cast<u16>(std::min<u32>(m_encoder_count, 0xff));
          m_encoder_count = 0;
        }
        m_encoder_control = value;
        break;

      default:
        break;
    }
  }

  // The tank shutter line (IN2 bit 8) reads high when the shutter is closed and the cable holder line (IN3 bit 25)
  // high when the cable is released; both are pulled up, so the other states pull them low. The under-side gun
  // safety sensor (IN2 bit 9) reads low, like the front-side one, while the gun is inside the firing area.
  void ApplySensorLines(std::array<u16, 5>& pressed, u64 now)
  {
    Advance(now);
    if (m_shutter_travel != 0)
      pressed[(BASE_IO_JAMMA - BASE_IO_MISC) / 2] |= UINT16_C(0x0100);
    if (IsGunInFiringArea())
      pressed[(BASE_IO_JAMMA - BASE_IO_MISC) / 2] |= UINT16_C(0x0200);
    if (!m_cable_released)
      pressed[(BASE_IO_EXTRA_P2 - BASE_IO_MISC) / 2] |= UINT16_C(0x0200);
  }

  bool DoState(StateWrapper& sw)
  {
    sw.Do(&m_control);
    sw.Do(&m_gun);
    sw.Do(&m_motor);
    sw.Do(&m_encoder_control);
    sw.Do(&m_last_update);
    sw.Do(&m_shutter_travel);
    sw.Do(&m_cable_released);
    sw.Do(&m_encoder_fraction);
    sw.Do(&m_encoder_count);
    sw.Do(&m_encoder_latch);
    sw.Do(&m_feed_time);
    sw.Do(&m_shot_time);
    sw.Do(&m_shot_fired);
    sw.Do(&m_impact_column);
    sw.Do(&m_impact_row);
    if (sw.IsReading() && (m_shutter_travel > Microseconds(SHUTTER_TRAVEL_US) ||
                           m_encoder_fraction >= m_ticks_per_second || m_impact_column > 0x7f || m_impact_row > 0x7f))
    {
      return false;
    }
    return (!m_has_identity || m_identity.DoState(sw)) && !sw.HasError();
  }

private:
  static constexpr u16 FRONT_SAFETY_LINE = 0x0080;
  static constexpr u16 GUN_SHOT_OUTPUTS = 0x0012;
  static constexpr u16 GUN_DS2401_LINE = 0x0020;
  static constexpr u16 CONTROL_SENSOR_ENABLE = 0x0001;
  static constexpr u16 CONTROL_SAFETY_ENABLE = 0x0004;
  static constexpr u16 MOTOR_SHUTTER_CLOSE = 0x0002;
  static constexpr u16 MOTOR_SHUTTER_OPEN = 0x0008;
  static constexpr u16 MOTOR_FEED_FORWARD = 0x0010;
  static constexpr u16 MOTOR_FEED_REVERSE = 0x0040;
  static constexpr u16 MOTOR_CABLE_MASK = 0x00a0;
  static constexpr u16 MOTOR_CABLE_RELEASE = 0x0020;
  static constexpr u16 MOTOR_CABLE_CATCH = 0x0080;
  static constexpr u16 ENCODER_LATCH = 0x0010;

  // Mechanism timing (HLE). The game closes the shutter for up to 30 frames, reads the encoder every other frame and
  // treats fewer than 2 counts per read as a stalled feed, and polls the target sensor once a frame, ignoring it for
  // 8 frames after a hit and faulting when it stays set for 300.
  static constexpr u32 SHUTTER_TRAVEL_US = 200000;
  static constexpr u32 ENCODER_PULSES_PER_SECOND = 600;
  static constexpr u32 FEED_PELLET_PERIOD_US = 100000;
  static constexpr u32 FEED_PELLET_SENSED_US = 30000;
  static constexpr u32 MUZZLE_DELAY_US = 10000;
  static constexpr u32 MUZZLE_SENSED_US = 50000;
  static constexpr u32 IMPACT_DELAY_US = 30000;
  static constexpr u32 IMPACT_SENSED_US = 50000;

  [[nodiscard]] u64 Microseconds(u32 us) const { return (static_cast<u64>(us) * m_ticks_per_second) / 1000000; }

  void Advance(u64 now)
  {
    if (now <= m_last_update)
      return;
    const u64 elapsed = now - m_last_update;
    m_last_update = now;

    const u16 shutter = m_motor & (MOTOR_SHUTTER_CLOSE | MOTOR_SHUTTER_OPEN);
    if (shutter == MOTOR_SHUTTER_OPEN)
      m_shutter_travel = std::min(m_shutter_travel + elapsed, Microseconds(SHUTTER_TRAVEL_US));
    else if (shutter == MOTOR_SHUTTER_CLOSE)
      m_shutter_travel = (elapsed < m_shutter_travel) ? (m_shutter_travel - elapsed) : 0;

    const u16 feed = m_motor & (MOTOR_FEED_FORWARD | MOTOR_FEED_REVERSE);
    if (feed == MOTOR_FEED_FORWARD || feed == MOTOR_FEED_REVERSE)
    {
      const u64 pulses = m_encoder_fraction + elapsed * ENCODER_PULSES_PER_SECOND;
      m_encoder_count = static_cast<u32>(std::min<u64>(m_encoder_count + pulses / m_ticks_per_second, 0xffff));
      m_encoder_fraction = pulses % m_ticks_per_second;
    }
    m_feed_time = (feed == MOTOR_FEED_FORWARD) ? (m_feed_time + elapsed) : 0;
  }

  void FireShot(u64 now)
  {
    m_shot_time = now;
    m_shot_fired = true;
    m_impact_column = 0;
    m_impact_row = 0;

    const ArcadeInput::LightgunPresentationPort gun = ArcadeInput::GetLightgunPresentationState().ports[0];
    if (gun.active && !gun.offscreen)
    {
      // Inverse of the game's conversion (0x80065324): the sensor's columns and rows map to pixels from the centre
      // of the 320x240 picture with Y = 3.5 * row - 98 and X = 141 * (column - 38) / (37 - 3 * (row - 1) / 56), the
      // sensor's columns spreading towards the bottom. Columns are wired as three overlapping 32-line strips (the
      // game subtracts 7 above raw 0x20 and 14 above 0x40) and rows as two (4 above 0x20).
      const float gx = (gun.x - 0.5f) * 320.0f;
      const float gy = (gun.y - 0.5f) * 240.0f;
      const s32 row = static_cast<s32>(std::lround((gy + 98.0f) / 3.5f));
      const s32 column =
        static_cast<s32>(std::lround(38.0f + gx * (37.0f - 3.0f * static_cast<float>(row - 1) / 56.0f) / 141.0f));
      if (row >= 1 && row <= 56 && column >= 1 && column <= 75)
      {
        m_impact_column = static_cast<u8>((column <= 32) ? column : (column <= 57) ? (column + 7) : (column + 14));
        m_impact_row = static_cast<u8>((row <= 32) ? row : (row + 4));
      }
    }

    if (m_impact_column != 0)
      DEV_LOG("GunMania shot: impact column {} row {}", m_impact_column, m_impact_row);
    else
      DEV_LOG("GunMania shot: outside the target sensor");
  }

  // The player holds the gun inside the firing area whenever a game has the safety sensors enabled. The game permits
  // a shot only while both sensors see the gun (0x80063608, else the "move the gun into the firing area" warning,
  // 0x8003dbf8), and reports a fault if either stays active for 120 polls while they are disabled (0x80063ba0).
  [[nodiscard]] bool IsGunInFiringArea() const { return (m_control & CONTROL_SAFETY_ENABLE) != 0; }

  [[nodiscard]] bool IsImpactVisible(u64 now) const
  {
    return m_shot_fired && (m_control & CONTROL_SENSOR_ENABLE) != 0 && m_impact_column != 0 &&
           now >= m_shot_time + Microseconds(IMPACT_DELAY_US) &&
           now < m_shot_time + Microseconds(IMPACT_DELAY_US + IMPACT_SENSED_US);
  }

  [[nodiscard]] bool IsPelletSensed(u64 now) const
  {
    const bool muzzle = m_shot_fired && now >= m_shot_time + Microseconds(MUZZLE_DELAY_US) &&
                        now < m_shot_time + Microseconds(MUZZLE_DELAY_US + MUZZLE_SENSED_US);
    const bool feed =
      m_feed_time != 0 && (m_feed_time % Microseconds(FEED_PELLET_PERIOD_US)) < Microseconds(FEED_PELLET_SENSED_US);
    return muzzle || feed;
  }

  DS2401 m_identity;
  bool m_has_identity = false;
  u64 m_ticks_per_second = 1;
  u16 m_control = 0;
  u16 m_gun = 0;
  u16 m_motor = 0;
  u16 m_encoder_control = 0;
  u64 m_last_update = 0;
  u64 m_shutter_travel = 0;
  bool m_cable_released = false;
  u64 m_encoder_fraction = 0;
  u32 m_encoder_count = 0;
  u16 m_encoder_latch = 0;
  u64 m_feed_time = 0;
  u64 m_shot_time = 0;
  bool m_shot_fired = false;
  u8 m_impact_column = 0;
  u8 m_impact_row = 0;
};

struct RuntimeState
{
  RuntimeState()
  {
    flush_event =
      std::make_unique<TimingEvent>("System 573 Storage Flush", 1, 1, &RuntimeState::FlushEventCallback, this);
  }

  ~RuntimeState()
  {
    if (flush_event)
      flush_event->Deactivate();
  }

  static void FlushEventCallback(void* param, TickCount, TickCount)
  {
    RuntimeState* const state = static_cast<RuntimeState*>(param);
    state->flush_pending = false;
    state->FlushStorage();
    state->flush_event->Schedule(ATAPI_IDLE_EVENT_DELAY);
  }

  [[nodiscard]] bool IsStorageDirty() const
  {
    return internal_flash.IsDirty() || timekeeper.IsDirty() || (pccard[0].has_value() && pccard[0]->IsDirty()) ||
           (pccard[1].has_value() && pccard[1]->IsDirty()) || cassettes[CASSETTE_GAME].IsDirty() ||
           cassettes[CASSETTE_INSTALL].IsDirty() || jvs.IsMemoryCardDirty(0) || jvs.IsMemoryCardDirty(1);
  }

  // A deferred flush is scheduled when storage first becomes dirty, rather than writing on every access.
  void NotifyStorageWrite()
  {
    if (flush_pending || !IsStorageDirty())
      return;

    flush_pending = true;
    flush_event->SetIntervalAndSchedule(STORAGE_FLUSH_DELAY);
  }

  void FlushStorage()
  {
    // A state being restored has already been matched against the files; nothing is written meanwhile.
    if (Arcade::SaveState::IsRestoring())
      return;

    Error error;
    const auto save = [&](FlashMemory& flash, const std::vector<std::string>& paths,
                          Arcade::SaveState::PersistentFile& file) {
      if (!flash.IsDirty())
        return;

      if (SaveFlashChips(paths, flash.GetData(), flash.GetDirtyChips(), &file, &error))
        flash.ClearDirty();
      else
        ERROR_LOG("Failed to save System 573 flash: {}", error.GetDescription());
    };

    save(internal_flash, flash_paths, flash_file);
    for (u32 slot = 0; slot < pccard.size(); slot++)
    {
      if (pccard[slot].has_value())
        save(*pccard[slot], pccard_paths[slot], pccard_files[slot]);
    }

    if (timekeeper.IsDirty())
    {
      const std::vector<u8> image = timekeeper.Serialize();
      if (SavePersistentImage(timekeeper_path, image, &error))
      {
        timekeeper.ClearDirty();
        timekeeper_file.RecordDiskContents(image);
      }
      else
      {
        ERROR_LOG("Failed to save System 573 storage '{}': {}", timekeeper_path, error.GetDescription());
      }
    }

    for (u32 slot = 0; slot < CASSETTE_SLOT_COUNT; slot++)
    {
      Cassette& cassette = cassettes[slot];
      if (!cassette.IsDirty())
        continue;

      if (SavePersistentImage(cassette_paths[slot], cassette.GetImage(), &error))
      {
        cassette.ClearDirty();
        cassette_files[slot].RecordDiskContents(cassette.GetImage());
      }
      else
      {
        ERROR_LOG("Failed to save System 573 storage '{}': {}", cassette_paths[slot], error.GetDescription());
      }
    }

    // A card that could not be written is tried again only after the game writes to it again.
    for (u32 slot = 0; slot < JVSBus::MEMORY_CARD_SLOTS; slot++)
    {
      if (jvs.IsMemoryCardDirty(slot) && memory_card_failed_write_count[slot] != jvs.GetMemoryCardWriteCount(slot))
        StoreMemoryCard(slot);
    }
  }

  // Writes a card's changes to its file. A file changed by another program since it was last read or written is not
  // overwritten; the card stays dirty so the session's writes are not lost.
  bool StoreMemoryCard(u32 slot)
  {
    if (!jvs.IsMemoryCardDirty(slot))
      return true;

    Error error;
    const std::span<const u8> image = jvs.GetMemoryCardData(slot);
    const bool changed_externally = !memory_card_files[slot].CheckDiskUnchanged(MEMORY_CARD_IDS[slot], &error);
    if (changed_externally)
    {
      Error::SetStringView(&error, TRANSLATE_SV("KonamiSystem573", "another program changed the file after the card "
                                                                   "was inserted"));
    }
    else if (SavePersistentImage(memory_card_paths[slot], image, &error))
    {
      jvs.ClearMemoryCardDirty(slot);
      memory_card_files[slot].RecordDiskContents(image);
      memory_card_failed_write_count[slot].reset();
      memory_card_save_failures[slot].reset();
      return true;
    }

    // A recovery copy written for an earlier failure stays recorded.
    if (!memory_card_save_failures[slot].has_value())
      memory_card_save_failures[slot].emplace();
    // Strip trailing punctuation for inline error messages.
    std::string reason = error.GetDescription();
    while (!reason.empty() && (reason.back() == '.' || reason.back() == ' '))
      reason.pop_back();
    memory_card_save_failures[slot]->reason = std::move(reason);
    memory_card_save_failures[slot]->changed_externally = changed_externally;

    ERROR_LOG("Failed to save memory card {} '{}': {}", slot + 1, memory_card_paths[slot], error.GetDescription());
    if (!memory_card_failed_write_count[slot].has_value())
    {
      Host::AddOSDMessage(fmt::format(TRANSLATE_FS("KonamiSystem573", "The {} could not be saved to {}: {}"),
                                      GetMemoryCardName(slot), Path::GetFileName(memory_card_paths[slot]),
                                      error.GetDescription()),
                          Host::OSD_ERROR_DURATION);
    }
    memory_card_failed_write_count[slot] = jvs.GetMemoryCardWriteCount(slot);
    return false;
  }

  // Writes data that could not be saved to a new file beside its destination, named base.unsaved.ext or
  // base.unsaved-N.ext. The file is created exclusively, so an existing recovery copy is never replaced. Returns the
  // path written, or an empty string.
  static std::string SaveRecoveryCopy(std::string_view destination, std::string_view extension,
                                      std::span<const u8> data)
  {
    const std::string_view base = Path::StripExtension(destination);
    const std::string suffix = extension.empty() ? std::string() : fmt::format(".{}", extension);
    Error error;
    for (u32 n = 1;; n++)
    {
      std::string path =
        (n == 1) ? fmt::format("{}.unsaved{}", base, suffix) : fmt::format("{}.unsaved-{}{}", base, n, suffix);
      std::FILE* fp = FileSystem::OpenCFile(path.c_str(), "wbx", &error);
      if (!fp)
      {
        if (FileSystem::FileExists(path.c_str()))
          continue;

        ERROR_LOG("Failed to create '{}': {}", path, error.GetDescription());
        return {};
      }

      const bool written = std::fwrite(data.data(), 1, data.size(), fp) == data.size();
      if (std::fclose(fp) == 0 && written)
        return path;

      ERROR_LOG("Failed to write '{}'", path);
      FileSystem::DeleteFile(path.c_str());
      return {};
    }
  }

  // Writes the unsaved contents of a card whose file cannot be written to a new file beside it.
  void SaveMemoryCardRecoveryCopy(u32 slot)
  {
    if (memory_card_recovery_write_count[slot] == jvs.GetMemoryCardWriteCount(slot))
      return;

    const std::string path = SaveRecoveryCopy(memory_card_paths[slot], "mcd", jvs.GetMemoryCardData(slot));
    if (path.empty())
    {
      ERROR_LOG("Failed to save the unsaved memory card {} data", slot + 1);

      // A copy from an earlier failure holds older contents, so it is no longer reported as the game's data.
      if (memory_card_save_failures[slot].has_value())
        memory_card_save_failures[slot]->recovery_path.clear();
      return;
    }

    memory_card_recovery_write_count[slot] = jvs.GetMemoryCardWriteCount(slot);
    if (memory_card_save_failures[slot].has_value())
      memory_card_save_failures[slot]->recovery_path = path;
    WARNING_LOG("Unsaved memory card {} data written to '{}'", slot + 1, path);
    Host::AddOSDMessage(fmt::format(TRANSLATE_FS("KonamiSystem573", "The unsaved data of the {} was written to {}."),
                                    GetMemoryCardName(slot), Path::GetFileName(path)),
                        Host::OSD_ERROR_DURATION);
  }

  // The message for storage the final save could not write, naming its recovery copy if one was written.
  static std::string GetUnsavedMessage(std::string_view path, std::string_view copy)
  {
    if (copy.empty())
    {
      return fmt::format(TRANSLATE_FS("KonamiSystem573", "{} could not be saved, and its changes are lost."),
                         Path::GetFileName(path));
    }

    return fmt::format(TRANSLATE_FS("KonamiSystem573", "{} could not be saved. Its contents were written to {}."),
                       Path::GetFileName(path), Path::GetFileName(copy));
  }

  // At shutdown, storage that the final flush could not write keeps its contents in a recovery copy; the previous file
  // is untouched because saves replace it atomically. The outcome of each is added to 'messages'.
  void SaveUnsavedStorage(std::vector<std::string>* messages)
  {
    const auto recover = [messages](const std::string& path, std::span<const u8> data) {
      const std::string copy = SaveRecoveryCopy(path, Path::GetExtension(path), data);
      if (!copy.empty())
        WARNING_LOG("Unsaved System 573 storage '{}' written to '{}'", path, copy);
      messages->push_back(GetUnsavedMessage(path, copy));
    };

    // Each changed chip of a flash array gets its own recovery copy, named after its file.
    const auto recover_chips = [messages](std::string_view name, const std::vector<std::string>& paths,
                                          const FlashMemory& flash) {
      std::vector<u8> chip(FlashMemory::CHIP_SIZE);
      bool saved = true;
      for (size_t i = 0; i < paths.size(); i++)
      {
        if ((flash.GetDirtyChips() & (1u << i)) == 0)
          continue;

        ExtractFlashChip(flash.GetData(), i, chip);
        const std::string copy = SaveRecoveryCopy(paths[i], Path::GetExtension(paths[i]), chip);
        if (copy.empty())
          saved = false;
        else
          WARNING_LOG("Unsaved System 573 storage '{}' written to '{}'", paths[i], copy);
      }
      messages->push_back(saved ? fmt::format(TRANSLATE_FS("KonamiSystem573", "{} could not be saved. Its chips were "
                                                                              "written to files named .unsaved."),
                                              name) :
                                  GetUnsavedMessage(name, {}));
    };

    if (internal_flash.IsDirty())
      recover_chips("flash", flash_paths, internal_flash);
    for (u32 slot = 0; slot < pccard.size(); slot++)
    {
      if (pccard[slot].has_value() && pccard[slot]->IsDirty())
        recover_chips(slot == 0 ? "pccard1" : "pccard2", pccard_paths[slot], *pccard[slot]);
    }
    if (timekeeper.IsDirty())
      recover(timekeeper_path, timekeeper.Serialize());
    for (u32 slot = 0; slot < CASSETTE_SLOT_COUNT; slot++)
    {
      if (cassettes[slot].IsDirty())
        recover(cassette_paths[slot], cassettes[slot].GetImage());
    }
  }

  // Only the inserted cassette is connected to the security lines.
  [[nodiscard]] Cassette& GetInsertedCassette() { return cassettes[inserted_cassette]; }

  BaseIOASIC base_io;
  ATAPIState atapi;
  std::array<Cassette, CASSETTE_SLOT_COUNT> cassettes;
  std::array<std::string, CASSETTE_SLOT_COUNT> cassette_paths;
  std::optional<AnalogIOBoard> aio;
  std::optional<DigitalIOBoard> dio;
  std::optional<DanceStageBoards> stage;
  std::optional<PunchPads> punch;
  std::optional<FishingIOBoard> fishing;
  std::optional<GunManiaIOBoard> gunmania;
  // GunMania's flash and card were recognized as the set's at start-up.
  bool gunmania_set = false;
  u64 pad_sample_tick = 0;
  u8 lamp_latch = 0;
  std::array<PunchMatrixPixels, 2> punch_matrix{};
  std::array<u8, 64> punch_matrix_shift{};
  u8 punch_matrix_count = 0;
  u8 punch_matrix_bank = 0;
  // Last published value of each cabinet output, -1 before the first.
  std::array<s8, MAX_CABINET_OUTPUTS> output_values{};
  // Last published Punch Mania pad positions, -1 before the first.
  std::array<s16, PunchPads::NUM_PADS> pad_output_values{};
  std::optional<MultisessionUnit> msu;
  std::optional<CabinetLink> link;
  std::optional<MartialBeatIO> martial;
  JVSBus jvs;
  u64 input_sample_tick = 0;
  bool test_pressed = false;
  bool service_pressed = false;
  const CabinetInputs* cabinet_inputs = nullptr;
  // Pressed player inputs per base I/O register, indexed by (offset - BASE_IO_MISC) / 2.
  std::array<u16, 5> player_pressed = {};
  // Host cabinet I/O through a Bemanitools ddrio library. These are host settings, not machine state.
  bool cabinet_io = false;
  bool cabinet_io_lights = false;
  bool cabinet_io_standard_inputs = false;
  Arcade::Bemanitools::DDROutputs cabinet_io_outputs;
  SerialADC main_adc{SerialADC::Type::ADC0834};
  u32 inserted_cassette = CASSETTE_GAME;
  bool startup_from_cdrom = false;
  u16 security_latch = 0;
  M48T58 timekeeper;
  FlashMemory internal_flash;
  std::array<std::optional<FlashMemory>, PCCARD_SLOT_COUNT> pccard;
  std::vector<std::string> flash_paths;
  std::string timekeeper_path;
  std::array<std::vector<std::string>, PCCARD_SLOT_COUNT> pccard_paths;
  std::unique_ptr<TimingEvent> flush_event;
  bool flush_pending = false;
  // The bytes each persistence file held when last read or written, for the save-state NVRAM check.
  Arcade::SaveState::PersistentFile flash_file;
  std::array<Arcade::SaveState::PersistentFile, PCCARD_SLOT_COUNT> pccard_files;
  Arcade::SaveState::PersistentFile timekeeper_file;
  std::array<Arcade::SaveState::PersistentFile, CASSETTE_SLOT_COUNT> cassette_files;
  // Memory card images in the reader's ports: the files of the inserted cards.
  bool memory_card_reader = false;
  std::array<std::string, JVSBus::MEMORY_CARD_SLOTS> memory_card_paths;
  std::array<Arcade::SaveState::PersistentFile, JVSBus::MEMORY_CARD_SLOTS> memory_card_files;
  // A card whose file could not be written stays dirty and is tried again after the game's next write to it: the
  // write count at the failure is kept. The failure is shown on screen once.
  std::array<std::optional<u32>, JVSBus::MEMORY_CARD_SLOTS> memory_card_failed_write_count;
  // The write count of the contents last written to a recovery copy, so repeated failures make one copy per change.
  std::array<std::optional<u32>, JVSBus::MEMORY_CARD_SLOTS> memory_card_recovery_write_count;
  // The last failed save of each card, cleared when a save succeeds or the card is inserted or ejected.
  std::array<std::optional<MemoryCardSaveFailure>, JVSBus::MEMORY_CARD_SLOTS> memory_card_save_failures;
  bool install_session = false;
  LoadedStorage storage;
  SetPeripherals peripherals;
  u16 bank_control = 0;
};

std::optional<RuntimeState> s_runtime;
std::mutex s_punch_matrix_mutex;
std::optional<PunchMatrixPixels> s_punch_matrix_snapshot;

static void PublishPunchMatrix(const RuntimeState& runtime)
{
  const std::lock_guard lock(s_punch_matrix_mutex);
  s_punch_matrix_snapshot = runtime.punch_matrix[runtime.punch_matrix_bank];
}

// Publishes the pad positions that changed. MAME's outputs carry the position truncated to an integer.
static void PublishPadPositions(RuntimeState& runtime)
{
  for (u32 pad = 0; pad < PunchPads::NUM_PADS; pad++)
  {
    const s16 value = static_cast<s16>(runtime.punch->GetPosition(pad));
    if (runtime.pad_output_values[pad] == value)
      continue;

    runtime.pad_output_values[pad] = value;
    Arcade::Output::SetValue(PUNCH_PAD_OUTPUTS[pad], value, "Konami System 573");
  }
}

static void WritePunchMatrix(RuntimeState& runtime, u8 value)
{
  const u8 rising = value & ~runtime.lamp_latch;
  if ((rising & 0x04) && !(value & 0x01))
  {
    if (runtime.punch_matrix_count < runtime.punch_matrix_shift.size())
      runtime.punch_matrix_shift[runtime.punch_matrix_count++] = (value >> 3) & 3;
    else
      runtime.punch_matrix_count = 65;
  }
  if ((rising & 0x02) && (value & 0x01))
  {
    if (runtime.punch_matrix_count == runtime.punch_matrix_shift.size())
    {
      const u8 address = value >> 3;
      const u8 bank = address >> 4;
      const u8 row = address & 15;
      std::copy(runtime.punch_matrix_shift.begin(), runtime.punch_matrix_shift.end(),
                runtime.punch_matrix[bank].begin() + row * 64);
      // The guest writes both screen memories. Present the most recently completed bank until
      // the cabinet's display-select wiring is verified.
      if (row == 15)
        runtime.punch_matrix_bank = bank;
    }
    runtime.punch_matrix_count = 0;
  }
}
u32 s_atapi_trace_count = 0;
u32 s_storage_trace_count = 0;
u32 s_timekeeper_trace_count = 0;

[[nodiscard]] bool IsValidBusWidth(u32 width)
{
  return width == 1 || width == 2 || width == 4;
}

const Arcade::Database::ROMDefinition* FindFirmwareROM(const Arcade::Database::FirmwareDefinition& firmware,
                                                        std::string_view region, std::string_view bios_variant)
{
  for (const Arcade::Database::ROMDefinition& rom : firmware.roms)
  {
    if (rom.region != region)
      continue;
    if (!bios_variant.empty() && !StringUtil::EqualNoCase(rom.bios_variant, bios_variant))
      continue;
    return &rom;
  }

  return nullptr;
}

enum class StorageDevice : u8
{
  InternalFlash,
  PCCard1,
  PCCard2,
};

struct StorageROMTarget
{
  StorageDevice device;
  u32 capacity_mb;
  u8 bank;
  bool upper;
};

// The main board flash chips by bank, as MAME names them: 31x on D0-D7, 27x on D8-D15.
constexpr std::array<std::string_view, 4> INTERNAL_LOWER = {"29f016a.31m", "29f016a.31l", "29f016a.31j", "29f016a.31h"};
constexpr std::array<std::string_view, 4> INTERNAL_UPPER = {"29f016a.27m", "29f016a.27l", "29f016a.27j", "29f016a.27h"};

[[nodiscard]] std::optional<StorageROMTarget> DecodeStorageROMRegion(std::string_view region)
{
  for (u8 bank = 0; bank < 4; bank++)
  {
    if (region == INTERNAL_LOWER[bank])
      return StorageROMTarget{StorageDevice::InternalFlash, 16, bank, false};
    if (region == INTERNAL_UPPER[bank])
      return StorageROMTarget{StorageDevice::InternalFlash, 16, bank, true};
  }

  // PCMCIA flash card chips are named pccard<slot>:<capacity>mb:<bank><l|u>, with banks counted from 1.
  const std::vector<std::string_view> fields = StringUtil::SplitString(region, ':', false);
  if (fields.size() != 3 || (fields[0] != "pccard1" && fields[0] != "pccard2") || !fields[1].ends_with("mb") ||
      fields[2].size() != 2)
  {
    return std::nullopt;
  }

  const std::optional<u32> capacity_mb = StringUtil::FromChars<u32>(fields[1].substr(0, fields[1].size() - 2));
  const char bank_digit = fields[2][0];
  const char lane = fields[2][1];
  if (!capacity_mb.has_value() || (*capacity_mb != 16 && *capacity_mb != 32) || bank_digit < '1' ||
      static_cast<u32>(bank_digit - '0') > (*capacity_mb / 4) || (lane != 'l' && lane != 'u'))
  {
    return std::nullopt;
  }

  return StorageROMTarget{(fields[0] == "pccard1") ? StorageDevice::PCCard1 : StorageDevice::PCCard2, *capacity_mb,
                          static_cast<u8>(bank_digit - '1'), lane == 'u'};
}

[[nodiscard]] SecurityCassette* DecodeCassetteRegion(LoadedStorage& storage, std::string_view region, bool* serial)
{
  *serial = region.ends_with(":id");
  if (region == "cassette:game:eeprom" || region == "cassette:game:id")
    return &storage.game_cassette;
  if (region == "cassette:install:eeprom" || region == "cassette:install:id")
    return &storage.install_cassette;
  return nullptr;
}

[[nodiscard]] const std::string* FindGameProperty(const Arcade::Database::GameDefinition& game, std::string_view name)
{
  for (const Arcade::Database::Property& property : game.properties)
  {
    if (property.name == name)
      return &property.value;
  }
  return nullptr;
}

[[nodiscard]] std::optional<SecurityDeviceType> ParseSecurityDeviceType(std::string_view value)
{
  if (StringUtil::EqualNoCase(value, "none"))
    return SecurityDeviceType::None;
  if (StringUtil::EqualNoCase(value, "x76f041"))
    return SecurityDeviceType::X76F041;
  if (StringUtil::EqualNoCase(value, "x76f100"))
    return SecurityDeviceType::X76F100;
  if (StringUtil::EqualNoCase(value, "zs01"))
    return SecurityDeviceType::ZS01;
  return std::nullopt;
}

[[nodiscard]] const char* GetSecurityDeviceTypeName(SecurityDeviceType type)
{
  switch (type)
  {
    case SecurityDeviceType::X76F041:
      return "X76F041";
    case SecurityDeviceType::X76F100:
      return "X76F100";
    case SecurityDeviceType::ZS01:
      return "ZS01";
    default:
      return "none";
  }
}

[[nodiscard]] std::optional<PCCardType> ParsePCCardType(std::string_view value)
{
  if (StringUtil::EqualNoCase(value, "none"))
    return PCCardType::None;
  if (StringUtil::EqualNoCase(value, "flash16"))
    return PCCardType::Flash16MB;
  if (StringUtil::EqualNoCase(value, "flash32"))
    return PCCardType::Flash32MB;
  if (StringUtil::EqualNoCase(value, "dual64"))
    return PCCardType::KonamiDual64MB;
  return std::nullopt;
}

[[nodiscard]] const char* GetPCCardTypeName(PCCardType type)
{
  switch (type)
  {
    case PCCardType::Flash16MB:
      return "flash16";
    case PCCardType::Flash32MB:
      return "flash32";
    case PCCardType::KonamiDual64MB:
      return "dual64";
    default:
      return "none";
  }
}

[[nodiscard]] u32 GetPCCardCapacityMB(PCCardType type)
{
  switch (type)
  {
    case PCCardType::Flash16MB:
      return 16;
    case PCCardType::Flash32MB:
      return 32;
    case PCCardType::KonamiDual64MB:
      return 64;
    default:
      return 0;
  }
}

// MAME's NVRAM files for the chips of a flash array, in bank order with the lower byte lane first. Each is the chip's
// device tag with ':' replaced by '_'. The Konami dual adapter holds two 32 MiB cards, in its slots 3 and 4.
[[nodiscard]] std::vector<std::string> GetInternalFlashChipPaths(std::string_view directory)
{
  std::vector<std::string> paths;
  for (u32 bank = 0; bank < INTERNAL_LOWER.size(); bank++)
  {
    paths.push_back(Path::Combine(directory, INTERNAL_LOWER[bank]));
    paths.push_back(Path::Combine(directory, INTERNAL_UPPER[bank]));
  }
  return paths;
}

[[nodiscard]] std::vector<std::string> GetPCCardChipPaths(std::string_view directory, u32 slot, PCCardType type)
{
  std::vector<std::string> cards;
  if (type == PCCardType::KonamiDual64MB)
  {
    cards.push_back(fmt::format("pccard{}_konami_dual_slot3_32mb", slot + 1));
    cards.push_back(fmt::format("pccard{}_konami_dual_slot4_32mb", slot + 1));
  }
  else
  {
    cards.push_back(fmt::format("pccard{}_{}mb", slot + 1, GetPCCardCapacityMB(type)));
  }

  const u32 banks = (GetPCCardCapacityMB(type) / static_cast<u32>(cards.size())) / 4;
  std::vector<std::string> paths;
  for (const std::string& card : cards)
  {
    for (u32 bank = 1; bank <= banks; bank++)
    {
      paths.push_back(Path::Combine(directory, fmt::format("{}_{}l", card, bank)));
      paths.push_back(Path::Combine(directory, fmt::format("{}_{}u", card, bank)));
    }
  }
  return paths;
}

bool ReadSecurityProperty(const Arcade::Database::GameDefinition& game, std::string_view name, bool required,
                          SecurityDeviceType* type, Error* error)
{
  const std::string* value = FindGameProperty(game, name);
  if (!value)
  {
    if (!required)
      return true;

    Error::SetStringFmt(error, "Konami System 573 set '{}' does not define the '{}' property.", game.id, name);
    return false;
  }

  const std::optional<SecurityDeviceType> parsed = ParseSecurityDeviceType(*value);
  if (!parsed.has_value())
  {
    Error::SetStringFmt(error, "Konami System 573 set '{}' has unknown {} '{}'.", game.id, name, *value);
    return false;
  }

  *type = *parsed;
  return true;
}

bool ReadPCCardProperty(const Arcade::Database::GameDefinition& game, std::string_view name, PCCardType* type,
                        Error* error)
{
  const std::string* value = FindGameProperty(game, name);
  if (!value)
    return true;

  const std::optional<PCCardType> parsed = ParsePCCardType(*value);
  if (!parsed.has_value())
  {
    Error::SetStringFmt(error, "Konami System 573 set '{}' has unknown {} '{}'.", game.id, name, *value);
    return false;
  }

  *type = *parsed;
  return true;
}

struct SubBoardDescriptor
{
  std::string_view token;
  SubBoard board;
  bool has_firmware;
};

// The token is also the firmware id of the board's archive in the system definition.
constexpr std::array<SubBoardDescriptor, 9> SUB_BOARDS = {{
  {"analog_io", SubBoard::AnalogIO, false},
  {"ge765_io", SubBoard::FishingIO, false},
  {"gunmania_io", SubBoard::GunManiaIO, false},
  {"martial_io", SubBoard::MartialBeatIO, false},
  {"k573_dio", SubBoard::DigitalIO, true},
  {"k573_kara", SubBoard::Karaoke, true},
  {"k573_mcr", SubBoard::MemoryCardReader, true},
  {"k573_msu", SubBoard::MultiSessionUnit, true},
  {"k573_npu", SubBoard::NetworkUnit, true},
}};

[[nodiscard]] const SubBoardDescriptor* FindSubBoard(std::string_view token)
{
  for (const SubBoardDescriptor& descriptor : SUB_BOARDS)
  {
    if (descriptor.token == token)
      return &descriptor;
  }
  return nullptr;
}

bool PlaceStorageROM(const Arcade::Database::ROMDefinition& rom, std::span<const u8> source,
                     std::span<u8> destination, Error* error)
{
  const auto place_range = [&](u32 source_offset, u32 length, u32 destination_offset, u32 group_size, u32 skip,
                               bool reverse) -> bool {
    const size_t source_start = static_cast<size_t>(source_offset);
    const size_t source_length = static_cast<size_t>(length);
    if (source_start > source.size() || source_length > (source.size() - source_start))
    {
      Error::SetStringFmt(error, "Konami System 573 ROM '{}' segment exceeds its source data.", rom.name);
      return false;
    }
    if (group_size == 0)
    {
      Error::SetStringFmt(error, "Konami System 573 ROM '{}' has an invalid group size of zero.", rom.name);
      return false;
    }

    const size_t group_length = static_cast<size_t>(group_size);
    const size_t stride = group_length + static_cast<size_t>(skip);
    size_t source_position = source_start;
    size_t destination_position = static_cast<size_t>(destination_offset);
    const size_t source_end = source_start + source_length;

    while (source_position < source_end)
    {
      const size_t bytes_this_group = std::min(group_length, source_end - source_position);
      if (destination_position > destination.size() || bytes_this_group > (destination.size() - destination_position))
      {
        Error::SetStringFmt(error, "Konami System 573 ROM '{}' exceeds storage region '{}'.", rom.name, rom.region);
        return false;
      }

      if (reverse)
      {
        for (size_t i = 0; i < bytes_this_group; i++)
          destination[destination_position + i] = source[source_position + (bytes_this_group - 1 - i)];
      }
      else
      {
        std::memcpy(destination.data() + destination_position, source.data() + source_position, bytes_this_group);
      }

      source_position += bytes_this_group;
      destination_position += stride;
    }

    return true;
  };

  if (!rom.segments.empty())
  {
    for (const Arcade::Database::ROMSegmentDefinition& segment : rom.segments)
    {
      if (segment.operation != "load" && segment.operation != "continue" && segment.operation != "reload")
      {
        Error::SetStringFmt(error, "Konami System 573 ROM '{}' uses unsupported segment operation '{}'.", rom.name,
                            segment.operation);
        return false;
      }

      if (!place_range(segment.source_offset, segment.length, segment.offset, segment.group_size, segment.skip,
                       segment.reverse))
      {
        return false;
      }
    }
    return true;
  }

  if (rom.group_size != 1 || rom.word_swap || rom.interleave == 0 || rom.interleave != (rom.group_size + rom.skip))
  {
    Error::SetStringFmt(error, "Konami System 573 ROM '{}' uses an unsupported storage load layout.", rom.name);
    return false;
  }

  return place_range(0, static_cast<u32>(source.size()), rom.offset, rom.group_size, rom.skip, false);
}

void InterleaveStorageChip(std::span<u8> storage, u8 bank, bool upper, std::span<const u8> chip)
{
  const size_t bank_base = static_cast<size_t>(bank) * FLASH_WINDOW_SIZE;
  const size_t lane = upper ? 1 : 0;
  for (size_t i = 0; i < chip.size(); i++)
    storage[bank_base + (i * 2) + lane] = chip[i];
}

[[nodiscard]] const char* GetStorageBankName(u8 bank)
{
  if (bank < 4)
    return "internal";
  if (bank >= 16 && bank < 32)
    return "pccard1";
  if (bank >= 32 && bank < 48)
    return "pccard2";
  return "absent";
}

// The bank register selects what appears in the 4 MiB flash window: internal flash banks 0-3, then
// PCMCIA slot 1 at banks 16-31 and slot 2 at banks 32-47. Card capacity is a power of two, so a
// smaller card repeats through its slot's bank range.
[[nodiscard]] FlashMemory* DecodeStorageBank(RuntimeState& runtime, u32* bank)
{
  const u32 selected = runtime.bank_control & UINT16_C(0x003f);
  if (selected < 4)
  {
    *bank = selected;
    return &runtime.internal_flash;
  }

  if (selected >= 16 && selected < 48)
  {
    const u32 slot = (selected - 16) / 16;
    std::optional<FlashMemory>& card = runtime.pccard[slot];
    if (!card.has_value())
      return nullptr;

    *bank = (selected & 15) & (card->GetBankCount() - 1);
    return &*card;
  }

  return nullptr;
}

[[nodiscard]] u32 ReadStorageWindow(u32 width, u32 window_offset)
{
  if (!s_runtime.has_value() || window_offset >= FLASH_WINDOW_SIZE || width > (FLASH_WINDOW_SIZE - window_offset))
    return UINT32_C(0xffffffff);

  u32 bank = 0;
  const FlashMemory* const memory = DecodeStorageBank(*s_runtime, &bank);
  const u32 value = memory ? memory->Read(bank, window_offset, width) : UINT32_C(0xffffffff) >> ((4 - width) * 8);

  if (s_storage_trace_count < STORAGE_TRACE_LIMIT)
  {
    const u8 selected = static_cast<u8>(s_runtime->bank_control & UINT16_C(0x003f));
    DEV_LOG("[S573FLASH] #{} R addr=0x{:08X} bank=0x{:02X} source={} width={} -> 0x{:08X}", s_storage_trace_count,
            UINT32_C(0x1F000000) + window_offset, selected, GetStorageBankName(selected), width, value);
  }
  s_storage_trace_count++;
  return value;
}

bool WriteStorageWindow(u32 width, u32 window_offset, u32 value)
{
  if (!s_runtime.has_value() || window_offset >= FLASH_WINDOW_SIZE || width > (FLASH_WINDOW_SIZE - window_offset))
    return false;

  u32 bank = 0;
  FlashMemory* const memory = DecodeStorageBank(*s_runtime, &bank);
  if (memory)
  {
    memory->Write(bank, window_offset, width, value);
    s_runtime->NotifyStorageWrite();
  }

  if (s_storage_trace_count < STORAGE_TRACE_LIMIT)
  {
    const u8 selected = static_cast<u8>(s_runtime->bank_control & UINT16_C(0x003f));
    DEV_LOG("[S573FLASH] #{} W addr=0x{:08X} bank=0x{:02X} source={} width={} value=0x{:08X} -> {}",
            s_storage_trace_count, UINT32_C(0x1F000000) + window_offset, selected, GetStorageBankName(selected), width,
            value, memory ? "FLASH" : "NO DEVICE");
  }
  s_storage_trace_count++;
  return memory != nullptr;
}

[[nodiscard]] u32 ReadBankControl(u32 width, u32 byte_offset)
{
  if (!s_runtime.has_value() || byte_offset >= 2 || width > (2 - byte_offset))
    return UINT32_C(0xffffffff);

  const u16 value = s_runtime->bank_control;
  if (width == 1)
    return static_cast<u32>((value >> (byte_offset * 8)) & UINT16_C(0x00ff));
  if (width == 2 && byte_offset == 0)
    return value;
  return UINT32_C(0xffffffff);
}

bool WriteBankControl(u32 width, u32 byte_offset, u32 value)
{
  if (!s_runtime.has_value() || byte_offset >= 2 || width > (2 - byte_offset))
    return false;

  u16 control = s_runtime->bank_control;
  if (width == 1)
  {
    const u32 shift = byte_offset * 8;
    control = static_cast<u16>((control & ~(UINT16_C(0x00ff) << shift)) |
                               ((value & UINT32_C(0x000000ff)) << shift));
  }
  else if (width == 2 && byte_offset == 0)
  {
    control = static_cast<u16>(value);
  }
  else
  {
    return false;
  }

  s_runtime->bank_control = control;
  s_runtime->GetInsertedCassette().WriteZS01Data((control & BANK_CONTROL_ZS01_SDA) == 0);
  if (s_storage_trace_count < STORAGE_TRACE_LIMIT)
  {
    const u8 bank = static_cast<u8>(control & UINT16_C(0x003f));
    DEV_LOG("[S573FLASH] #{} BANK value=0x{:04X} bank=0x{:02X} source={}", s_storage_trace_count, control, bank,
            GetStorageBankName(bank));
  }
  s_storage_trace_count++;
  return true;
}

[[nodiscard]] u32 ReadTimekeeper(u32 width, u32 byte_offset)
{
  if (!s_runtime.has_value() || byte_offset >= TIMEKEEPER_WINDOW_SIZE ||
      width > (TIMEKEEPER_WINDOW_SIZE - byte_offset))
  {
    return UINT32_C(0xffffffff);
  }

  u32 value = 0;
  bool has_device_lane = false;
  for (u32 i = 0; i < width; i++)
  {
    const u32 physical_offset = byte_offset + i;
    u8 byte = UINT8_C(0xff);

    // The System 573 exposes the 8-bit M48T58 on byte lanes 0 and 2 of
    // the 32-bit EXP1 bus. Consecutive timekeeper bytes therefore appear
    // at consecutive even CPU addresses across the 0x4000-byte window.
    if ((physical_offset & 1) == 0)
    {
      byte = s_runtime->timekeeper.Read(physical_offset >> 1);
      has_device_lane = true;
    }

    value |= static_cast<u32>(byte) << (i * 8);
  }

  if (s_timekeeper_trace_count < TIMEKEEPER_TRACE_LIMIT)
  {
    DEV_LOG("[S573TK] #{} R addr=0x{:08X} index=0x{:04X} width={} -> 0x{:08X}{}", s_timekeeper_trace_count,
            UINT32_C(0x1F000000) + TIMEKEEPER_OFFSET + byte_offset, byte_offset >> 1, width, value,
            has_device_lane ? "" : " OPEN_BUS");
  }
  s_timekeeper_trace_count++;
  return value;
}

bool WriteTimekeeper(u32 width, u32 byte_offset, u32 value)
{
  if (!s_runtime.has_value() || byte_offset >= TIMEKEEPER_WINDOW_SIZE ||
      width > (TIMEKEEPER_WINDOW_SIZE - byte_offset))
  {
    return false;
  }

  bool handled = false;
  for (u32 i = 0; i < width; i++)
  {
    const u32 physical_offset = byte_offset + i;
    if ((physical_offset & 1) != 0)
      continue;

    s_runtime->timekeeper.Write(physical_offset >> 1, static_cast<u8>((value >> (i * 8)) & UINT32_C(0xff)));
    handled = true;
  }

  if (handled)
    s_runtime->NotifyStorageWrite();

  if (s_timekeeper_trace_count < TIMEKEEPER_TRACE_LIMIT)
  {
    DEV_LOG("[S573TK] #{} W addr=0x{:08X} index=0x{:04X} width={} value=0x{:08X} -> {}", s_timekeeper_trace_count,
            UINT32_C(0x1F000000) + TIMEKEEPER_OFFSET + byte_offset, byte_offset >> 1, width, value,
            handled ? "STORED" : "OPEN_BUS");
  }
  s_timekeeper_trace_count++;
  return handled;
}

[[nodiscard]] u32 ReadSecurityLatch(u32 width, u32 byte_offset)
{
  if (!s_runtime.has_value() || byte_offset >= 2 || width > (2 - byte_offset))
    return UINT32_C(0xffffffff);

  const u16 latch = s_runtime->security_latch;
  if (width == 1)
    return static_cast<u32>((latch >> (byte_offset * 8)) & UINT16_C(0x00ff));
  if (width == 2 && byte_offset == 0)
    return latch;
  return UINT32_C(0xffffffff);
}

bool WriteSecurityLatch(u32 width, u32 byte_offset, u32 value)
{
  if (!s_runtime.has_value() || byte_offset >= 2 || width > (2 - byte_offset))
    return false;

  u16 latch = s_runtime->security_latch;
  if (width == 1)
  {
    const u32 shift = byte_offset * 8;
    latch = static_cast<u16>((latch & ~(UINT16_C(0x00ff) << shift)) |
                             ((value & UINT32_C(0x000000ff)) << shift));
  }
  else if (width == 2 && byte_offset == 0)
  {
    latch = static_cast<u16>(value);
  }
  else
  {
    return false;
  }

  if (s_security_latch_trace_count < SECURITY_LATCH_TRACE_LIMIT)
  {
    DEV_LOG("[S573SEC-LATCH] #{} value=0x{:04X} sda={} scl={} cs={} rst={}", s_security_latch_trace_count, latch,
            (latch & UINT16_C(0x0001)) != 0, (latch & UINT16_C(0x0002)) != 0, (latch & UINT16_C(0x0004)) != 0,
            (latch & UINT16_C(0x0008)) != 0);
  }
  s_security_latch_trace_count++;

  s_runtime->security_latch = latch;
  const u64 now = static_cast<u64>(System::GetGlobalTickCounter());
  Cassette& cassette = s_runtime->GetInsertedCassette();
  cassette.WriteLatch(latch, now);
  if (cassette.IsDirty())
    s_runtime->NotifyStorageWrite();

  // The Punch Mania cassette's ADC0838 shares D0 (CS) and D1 (CLK) with the security chip; DI is D5.
  if (s_runtime->punch.has_value())
  {
    if ((now - s_runtime->pad_sample_tick) >= INPUT_SAMPLE_INTERVAL)
    {
      s_runtime->pad_sample_tick = now;
      std::array<bool, PunchPads::NUM_PADS> punched;
      for (u32 pad = 0; pad < PunchPads::NUM_PADS; pad++)
        punched[pad] = ArcadeInput::IsDigitalPressed(0, PUNCH_PAD_KEYS[pad]);
      s_runtime->punch->Update(punched, now);
      PublishPadPositions(*s_runtime);
    }
    s_runtime->punch->GetADC().SetLines((latch & LATCH_ADC_CS) != 0, (latch & LATCH_ADC_CLK) != 0,
                                        (latch & LATCH_ADC_DI) != 0);
  }
  return true;
}

// The ddrio pad bits on the DDR cabinet's lines: each panel on its stage nibble of IN2 (left, right, up, down; the
// stage boards pass the panels through), Start and the menu buttons on the player's button lines, the coin on coin 1.
// The cabinet has no menu up and down buttons. Test and Service add to the operator switches.
static void SampleCabinetIOInputs(RuntimeState& runtime)
{
  using namespace Arcade::Bemanitools;
  struct PadBit
  {
    u32 pad;
    u8 reg;
    u8 bit;
  };
  static constexpr std::array<PadBit, 15> PAD_BITS = {{
    {DDRPad::COIN, BASE_IO_MISC, 8},
    {DDRPad::P1_LEFT, BASE_IO_JAMMA, 8},
    {DDRPad::P1_RIGHT, BASE_IO_JAMMA, 9},
    {DDRPad::P1_UP, BASE_IO_JAMMA, 10},
    {DDRPad::P1_DOWN, BASE_IO_JAMMA, 11},
    {DDRPad::P1_MENU_LEFT, BASE_IO_JAMMA, 13},
    {DDRPad::P1_MENU_RIGHT, BASE_IO_JAMMA, 14},
    {DDRPad::P1_START, BASE_IO_JAMMA, 15},
    {DDRPad::P2_LEFT, BASE_IO_JAMMA, 0},
    {DDRPad::P2_RIGHT, BASE_IO_JAMMA, 1},
    {DDRPad::P2_UP, BASE_IO_JAMMA, 2},
    {DDRPad::P2_DOWN, BASE_IO_JAMMA, 3},
    {DDRPad::P2_MENU_LEFT, BASE_IO_JAMMA, 5},
    {DDRPad::P2_MENU_RIGHT, BASE_IO_JAMMA, 6},
    {DDRPad::P2_START, BASE_IO_JAMMA, 7},
  }};

  const u32 pad = GetDDRPad();
  for (const PadBit& bit : PAD_BITS)
  {
    if (pad & bit.pad)
      runtime.player_pressed[(bit.reg - BASE_IO_MISC) / 2] |= static_cast<u16>(1u << bit.bit);
  }
  runtime.test_pressed |= (pad & DDRPad::TEST) != 0;
  runtime.service_pressed |= (pad & DDRPad::SERVICE) != 0;
}

// The operator switches and player controls are active low inputs. They are sampled at most once per millisecond
// because the registers are read in tight polling loops.
static void SampleCabinetInputs(RuntimeState& runtime)
{
  const u64 now = static_cast<u64>(System::GetGlobalTickCounter());
  if ((now - runtime.input_sample_tick) < INPUT_SAMPLE_INTERVAL)
    return;

  runtime.input_sample_tick = now;
  runtime.test_pressed = ArcadeInput::IsOperatorPressed("Test");
  runtime.service_pressed = ArcadeInput::IsOperatorPressed("Service");

  runtime.player_pressed = {};
  if (runtime.cabinet_io)
    SampleCabinetIOInputs(runtime);
  if (!runtime.cabinet_inputs)
    return;

  if (!runtime.cabinet_io || runtime.cabinet_io_standard_inputs)
  {
    for (const InputBit& input : runtime.cabinet_inputs->bits)
    {
      const bool pressed =
        input.key.empty() || ((input.port == OPERATOR_PORT) ? ArcadeInput::IsOperatorPressed(input.key) :
                                                              ArcadeInput::IsDigitalPressed(input.port, input.key));
      if (pressed)
        runtime.player_pressed[(input.reg - BASE_IO_MISC) / 2] |= static_cast<u16>(1u << input.bit);
    }
  }

  for (const AnalogInput& input : runtime.cabinet_inputs->analog)
  {
    const float position = std::clamp(ArcadeInput::GetAnalogValue(input.port, input.key), 0.0f, 1.0f);
    runtime.main_adc.SetChannel(
      input.channel, static_cast<u8>(input.minimum + position * static_cast<float>(input.maximum - input.minimum)));
  }

  for (const DialInput& dial : runtime.cabinet_inputs->dials)
  {
    // The lines carry the position itself, so the bits that are 0 in it read as pressed.
    const u32 position = (0u - (ArcadeInput::GetRotaryCounter(dial.port) >> DIAL_STEP_SHIFT)) & 3;
    runtime.player_pressed[(dial.reg - BASE_IO_MISC) / 2] |= static_cast<u16>((~position & 3) << dial.bit);
  }

  if (runtime.gunmania.has_value())
    runtime.gunmania->ApplySensorLines(runtime.player_pressed, now);
}

// The main board's ADC0834 is driven from OUT0: DI on bit 0, CS on bit 1, CLK on bit 2. DO is IN1 bit 16.
static void DriveMainADC(RuntimeState& runtime)
{
  const BaseIOASIC& io = runtime.base_io;
  runtime.main_adc.SetLines(io.GetADCCS(), io.GetADCClock(), io.GetADCDI());
}

[[nodiscard]] u32 ReadBaseIO(u32 width, u32 byte_offset)
{
  if (!s_runtime.has_value() || !IsValidBusWidth(width) || byte_offset >= BASE_IO_SIZE ||
      width > (BASE_IO_SIZE - byte_offset))
  {
    return UINT32_C(0xFFFFFFFF);
  }

  const BaseIOASIC& io = s_runtime->base_io;
  const auto read_register = [&](u32 register_offset) -> u16 {
    u16 value = io.ReadRegister16(register_offset);
    Cassette& cassette = s_runtime->GetInsertedCassette();
    if (register_offset == 0x04)
    {
      // Punch Mania 2 checks the active-low network input independently of SIO1.
      if (s_runtime->peripherals.link_session == "punchmania2" && s_runtime->link.has_value() &&
          s_runtime->link->HasPeer())
      {
        value = static_cast<u16>(value & ~BASE_IO_STATUS_NETWORK_OFF);
      }
      value = static_cast<u16>(value & ~BASE_IO_STATUS_SERIAL_LINE);
      if (cassette.ReadSerialLine(static_cast<u64>(System::GetGlobalTickCounter())))
        value = static_cast<u16>(value | BASE_IO_STATUS_SERIAL_LINE);
      if (s_runtime->punch.has_value())
      {
        SerialADC& adc = s_runtime->punch->GetADC();
        value = static_cast<u16>(value & ~(BASE_IO_STATUS_ADC_DO | BASE_IO_STATUS_ADC_SARS));
        if (adc.GetData())
          value = static_cast<u16>(value | BASE_IO_STATUS_ADC_DO);
        if (adc.GetSARS())
          value = static_cast<u16>(value | BASE_IO_STATUS_ADC_SARS);
      }
    }
    else if (register_offset == 0x06)
    {
      value = static_cast<u16>(value & ~(BASE_IO_MISC_ADC_DO | BASE_IO_MISC_SECURITY_SDA | BASE_IO_MISC_JVS_SENSE |
                                         BASE_IO_MISC_JVS_READY));
      if (s_runtime->main_adc.GetData())
        value = static_cast<u16>(value | BASE_IO_MISC_ADC_DO);
      if (cassette.ReadData())
        value = static_cast<u16>(value | BASE_IO_MISC_SECURITY_SDA);
      if (s_runtime->jvs.GetSense())
        value = static_cast<u16>(value | BASE_IO_MISC_JVS_SENSE);
      if (s_runtime->jvs.IsReplyReady())
        value = static_cast<u16>(value | BASE_IO_MISC_JVS_READY);
      SampleCabinetInputs(*s_runtime);
      if (s_runtime->service_pressed)
        value = static_cast<u16>(value & ~BASE_IO_MISC_SERVICE);
    }
    else if (register_offset == 0x0c)
    {
      SampleCabinetInputs(*s_runtime);
      if (s_runtime->test_pressed)
        value = static_cast<u16>(value & ~BASE_IO_EXTRA_TEST);
    }
    else if (register_offset == BASE_IO_JAMMA || register_offset == BASE_IO_EXTRA_P2)
    {
      SampleCabinetInputs(*s_runtime);
    }
    else if (register_offset == BASE_IO_JVS_RECEIVE)
    {
      // Each 16-bit read takes the next word of the reply.
      value = (width == 1) ? UINT16_C(0) : s_runtime->jvs.ReadWord();
      return value;
    }

    if (register_offset >= BASE_IO_MISC && register_offset <= BASE_IO_EXTRA_P2)
    {
      const u32 index = (register_offset - BASE_IO_MISC) / 2;
      value = static_cast<u16>(value & ~s_runtime->player_pressed[index]);
      if (s_runtime->cabinet_inputs)
        value = static_cast<u16>(value ^ s_runtime->cabinet_inputs->active_high[index]);
    }
    if (register_offset == BASE_IO_JAMMA && s_runtime->stage.has_value())
      value = s_runtime->stage->ReadPanels(value);
    return value;
  };

  if (width == 1)
  {
    const u32 aligned_offset = byte_offset & ~UINT32_C(1);
    const u16 value = read_register(aligned_offset);
    return static_cast<u32>((value >> ((byte_offset & 1) * 8)) & 0xff);
  }

  if ((byte_offset & 1) != 0)
    return UINT32_C(0xFFFFFFFF);

  if (width == 2)
    return read_register(byte_offset);

  if ((byte_offset & 3) != 0)
    return UINT32_C(0xFFFFFFFF);

  const u32 low = read_register(byte_offset);
  const u32 high = read_register(byte_offset + 2);
  return low | (high << 16);
}

bool WriteBaseIO(u32 width, u32 byte_offset, u32 value)
{
  if (!s_runtime.has_value() || !IsValidBusWidth(width) || byte_offset >= BASE_IO_SIZE ||
      width > (BASE_IO_SIZE - byte_offset))
  {
    return false;
  }

  BaseIOASIC& io = s_runtime->base_io;

  if (width == 1)
  {
    if (byte_offset > 1)
      return false;

    u16 control = io.GetControl();
    const u32 shift = byte_offset * 8;
    control = static_cast<u16>((control & ~(UINT16_C(0xff) << shift)) |
                               ((value & UINT32_C(0xff)) << shift));
    if (!io.WriteRegister16(0, control))
      return false;
    DriveMainADC(*s_runtime);
    return true;
  }

  if ((byte_offset & 1) != 0)
    return false;

  if (width == 2)
  {
    if (!io.WriteRegister16(byte_offset, static_cast<u16>(value)))
      return false;
    DriveMainADC(*s_runtime);
    return true;
  }

  if ((byte_offset & 3) != 0 || byte_offset != 0)
    return false;

  // OUT0's verified control signals all live in the low 16 bits. Consume a
  // naturally aligned 32-bit write while applying only that verified halfword.
  if (!io.WriteRegister16(0, static_cast<u16>(value)))
    return false;
  DriveMainADC(*s_runtime);
  return true;
}

[[nodiscard]] const char* GetSubBoardToken(SubBoard board)
{
  for (const SubBoardDescriptor& descriptor : SUB_BOARDS)
  {
    if (descriptor.board == board)
      return descriptor.token.data();
  }
  return "unknown";
}

} // namespace

static_assert(DecodeEXP1Offset(0x000000) == EXP1Target::Flash);
static_assert(DecodeEXP1Offset(0x3fffff) == EXP1Target::Flash);
static_assert(DecodeEXP1Offset(0x400000) == EXP1Target::BaseIO);
static_assert(DecodeEXP1Offset(0x480000) == EXP1Target::ATAPICommand);
static_assert(DecodeEXP1Offset(0x4c0000) == EXP1Target::ATAPIControl);
static_assert(DecodeEXP1Offset(0x500000) == EXP1Target::BankControl);
static_assert(DecodeEXP1Offset(0x520000) == EXP1Target::JVSReadyClear);
static_assert(DecodeEXP1Offset(0x560000) == EXP1Target::ATAPIReset);
static_assert(DecodeEXP1Offset(0x5c0000) == EXP1Target::Watchdog);
static_assert(DecodeEXP1Offset(0x600000) == EXP1Target::DigitalOutput);
static_assert(DecodeEXP1Offset(0x620000) == EXP1Target::Timekeeper);
static_assert(DecodeEXP1Offset(0x640000) == EXP1Target::Expansion);
static_assert(DecodeEXP1Offset(0x680000) == EXP1Target::JVSData);
static_assert(DecodeEXP1Offset(0x6a0000) == EXP1Target::SecurityLatch);
static_assert(DecodeEXP1Offset(0x700000) == EXP1Target::Unmapped);
static_assert(DecodeEXP1Offset(EXP1_WINDOW_SIZE) == EXP1Target::Unmapped);

void BaseIOASIC::Reset()
{
  m_control = 0;
  m_inputs = {};
  m_h8_response_index = 0;
}

u16 BaseIOASIC::ReadRegister16(u32 byte_offset) const
{
  switch (byte_offset)
  {
    case 0x04:
      return static_cast<u16>((m_inputs.status & ~UINT16_C(0x00f0)) |
                              ((m_h8_response[m_h8_response_index] & UINT8_C(0x0f)) << 4));

    case 0x06:
      return m_inputs.misc;

    case 0x08:
      return m_inputs.jamma;

    case 0x0c:
      return m_inputs.extra_player1;

    case 0x0e:
      return m_inputs.extra_player2;

    default:
      return 0;
  }
}

bool BaseIOASIC::DoState(StateWrapper& sw)
{
  sw.Do(&m_control);
  sw.Do(&m_h8_response_index);
  return !sw.HasError() && (!sw.IsReading() || m_h8_response_index <= m_h8_response.size());
}

bool BaseIOASIC::WriteRegister16(u32 byte_offset, u16 value)
{
  if (byte_offset != 0x00)
    return false;

  const bool old_h8_clock = GetH8Clock();
  const bool new_h8_clock = (value & CONTROL_H8_CLK) != 0;
  if (!old_h8_clock && new_h8_clock && (m_h8_response_index + 1) < m_h8_response.size())
    m_h8_response_index++;

  m_control = value;
  return true;
}

std::optional<BIOS::Image> LoadFirmwareBIOS(std::span<const std::string> firmware_paths,
                                            const Arcade::Database::FirmwareDefinition& firmware,
                                            std::string_view bios_variant, Error* error)
{
  const Arcade::Database::ROMDefinition* bios_rom = FindFirmwareROM(firmware, "maincpu:rom", bios_variant);
  if (!bios_rom || bios_rom->size != BIOS::BIOS_SIZE)
  {
    Error::SetStringFmt(error, "Konami System 573 firmware '{}' has no valid '{}' 512 KiB BIOS definition.",
                        firmware.id, bios_variant);
    return std::nullopt;
  }

  std::vector<u8> data;
  if (!Arcade::LoadROMFromArchives(firmware_paths, *bios_rom, &data, error))
    return std::nullopt;

  BIOS::Image image{};
  image.info = nullptr;
  image.data.resize(BIOS::BIOS_SIZE);
  std::memcpy(image.data.data(), data.data(), BIOS::BIOS_SIZE);
  image.hash = MD5Digest::HashData(image.data);

  INFO_LOG("Loaded validated System 573 BIOS member='{}' variant='{}'.", bios_rom->name, bios_variant);
  return image;
}

std::optional<H8Response> LoadH8Response(std::span<const std::string> firmware_paths,
                                         const Arcade::Database::FirmwareDefinition& firmware,
                                         std::string_view bios_variant, Error* error)
{
  const Arcade::Database::ROMDefinition* h8_rom = FindFirmwareROM(firmware, "h8_response", bios_variant);
  if (!h8_rom || h8_rom->size != H8_RESPONSE_SIZE)
  {
    Error::SetStringFmt(error, "Konami System 573 firmware '{}' has no valid '{}' 64-byte H8 response definition.",
                        firmware.id, bios_variant);
    return std::nullopt;
  }

  std::vector<u8> data;
  if (!Arcade::LoadROMFromArchives(firmware_paths, *h8_rom, &data, error))
    return std::nullopt;

  H8Response response{};
  std::memcpy(response.data(), data.data(), response.size());

  INFO_LOG("Loaded validated System 573 H8 response member='{}' variant='{}'.", h8_rom->name, bios_variant);
  return response;
}

std::optional<LoadedStorage> LoadStorageContent(const char* archive_path,
                                                const Arcade::Database::GameDefinition& game, Error* error)
{
  LoadedStorage storage;
  std::array<u8, 4> internal_lane_mask{};
  std::array<std::array<u8, PCCARD_MAX_BANKS>, PCCARD_SLOT_COUNT> pccard_lane_mask{};
  std::array<u32, PCCARD_SLOT_COUNT> pccard_image_capacity_mb{};
  u32 recognized_rom_count = 0;

  if (!ReadSecurityProperty(game, "gameCassette", true, &storage.game_cassette.type, error) ||
      !ReadSecurityProperty(game, "installCassette", false, &storage.install_cassette.type, error) ||
      !ReadPCCardProperty(game, "pcCard1", &storage.pccard1_type, error) ||
      !ReadPCCardProperty(game, "pcCard2", &storage.pccard2_type, error))
  {
    return std::nullopt;
  }

  for (const Arcade::Database::ROMDefinition& rom : game.roms)
  {
    const std::string_view region = rom.region;

    // These entries select the BIOS and H8 response, which are loaded from the system archive.
    if (region == "maincpu:rom" || region == "h8_response")
      continue;

    bool is_serial = false;
    if (SecurityCassette* cassette = DecodeCassetteRegion(storage, region, &is_serial))
    {
      if (is_serial ? (rom.size != DS2401_SERIAL_SIZE || cassette->serial.has_value()) : !cassette->image.empty())
      {
        Error::SetStringFmt(error, "Konami System 573 set '{}' region '{}' is invalid or defined more than once.",
                            game.id, region);
        return std::nullopt;
      }

      std::vector<u8> data;
      if (!Arcade::LoadGameROM(archive_path, game, rom, &data, error))
        return std::nullopt;

      if (is_serial)
      {
        DS2401Serial serial;
        std::copy_n(data.begin(), serial.size(), serial.begin());
        cassette->serial = serial;
      }
      else
      {
        cassette->image = std::move(data);
      }
      continue;
    }

    if (region == "ds2401_id" || region == "m48t58")
    {
      const bool is_timekeeper = (region == "m48t58");
      const u32 expected_size = is_timekeeper ? M48T58_DATA_SIZE : DS2401_SERIAL_SIZE;
      if (rom.size != expected_size || (is_timekeeper ? !storage.timekeeper_image.empty() :
                                                        storage.digital_board_id.has_value()))
      {
        Error::SetStringFmt(error, "Konami System 573 set '{}' region '{}' is invalid or defined more than once.",
                            game.id, region);
        return std::nullopt;
      }

      std::vector<u8> data;
      if (!Arcade::LoadGameROM(archive_path, game, rom, &data, error))
        return std::nullopt;

      if (is_timekeeper)
      {
        storage.timekeeper_image = std::move(data);
      }
      else
      {
        DS2401Serial serial;
        std::copy_n(data.begin(), serial.size(), serial.begin());
        storage.digital_board_id = serial;
      }
      continue;
    }

    const std::optional<StorageROMTarget> target = DecodeStorageROMRegion(region);
    if (!target.has_value())
    {
      Error::SetStringFmt(error, "Konami System 573 set '{}' ROM '{}' uses unrecognised storage region '{}'.",
                          game.id, rom.name, region);
      return std::nullopt;
    }

    if (rom.size != STORAGE_CHIP_SIZE)
    {
      Error::SetStringFmt(error, "Konami System 573 storage ROM '{}' has size {}, expected {} bytes.", rom.name,
                          rom.size, STORAGE_CHIP_SIZE);
      return std::nullopt;
    }

    std::vector<u8> source;
    if (!Arcade::LoadGameROM(archive_path, game, rom, &source, error))
      return std::nullopt;

    std::vector<u8> chip(STORAGE_CHIP_SIZE, UINT8_C(0xff));
    if (!PlaceStorageROM(rom, std::span<const u8>(source), std::span<u8>(chip), error))
      return std::nullopt;

    std::vector<u8>* destination = nullptr;
    u8* lane_mask = nullptr;
    if (target->device == StorageDevice::InternalFlash)
    {
      if (storage.internal_flash.empty())
        storage.internal_flash.resize(INTERNAL_FLASH_SIZE, UINT8_C(0xff));
      destination = &storage.internal_flash;
      lane_mask = &internal_lane_mask[target->bank];
    }
    else
    {
      const u32 slot = (target->device == StorageDevice::PCCard1) ? 0 : 1;
      std::vector<u8>& card = (slot == 0) ? storage.pccard1 : storage.pccard2;
      if (card.empty())
      {
        pccard_image_capacity_mb[slot] = target->capacity_mb;
        card.resize(static_cast<size_t>(target->capacity_mb) * 1024 * 1024, UINT8_C(0xff));
      }
      else if (pccard_image_capacity_mb[slot] != target->capacity_mb)
      {
        Error::SetStringFmt(error, "Konami System 573 set '{}' mixes PCMCIA slot {} capacities.", game.id, slot + 1);
        return std::nullopt;
      }
      destination = &card;
      lane_mask = &pccard_lane_mask[slot][target->bank];
    }

    const u8 lane_bit = target->upper ? UINT8_C(0x02) : UINT8_C(0x01);
    if ((*lane_mask & lane_bit) != 0)
    {
      Error::SetStringFmt(error, "Konami System 573 storage region '{}' is defined more than once.", region);
      return std::nullopt;
    }

    InterleaveStorageChip(std::span<u8>(*destination), target->bank, target->upper, std::span<const u8>(chip));
    *lane_mask |= lane_bit;
    recognized_rom_count++;
  }

  const auto validate_lane_masks = [&](std::span<const u8> masks, std::string_view device_name) -> bool {
    for (size_t bank = 0; bank < masks.size(); bank++)
    {
      if (masks[bank] != 0 && masks[bank] != UINT8_C(0x03))
      {
        Error::SetStringFmt(error, "Konami System 573 {} bank {} is missing one x8 ROM lane.", device_name, bank);
        return false;
      }
    }
    return true;
  };

  if (!validate_lane_masks(internal_lane_mask, "internal flash") ||
      !validate_lane_masks(pccard_lane_mask[0], "PCMCIA slot 1") ||
      !validate_lane_masks(pccard_lane_mask[1], "PCMCIA slot 2"))
  {
    return std::nullopt;
  }

  // The cassette type comes from the set definition, so a mismatching image is a data error
  // rather than something to infer a different device from.
  const auto validate_cassette = [&](const SecurityCassette& cassette, std::string_view name) -> bool {
    if (cassette.type == SecurityDeviceType::None)
    {
      if (!cassette.image.empty() || cassette.serial.has_value())
      {
        Error::SetStringFmt(error, "Konami System 573 set '{}' provides {} cassette content but no cassette device.",
                            game.id, name);
        return false;
      }
      return true;
    }

    if (!cassette.image.empty() && cassette.image.size() != GetSecurityImageSize(cassette.type))
    {
      Error::SetStringFmt(error, "Konami System 573 set '{}' {} cassette image is {} bytes, expected {} for {}.",
                          game.id, name, cassette.image.size(), GetSecurityImageSize(cassette.type),
                          GetSecurityDeviceTypeName(cassette.type));
      return false;
    }
    return true;
  };

  if (!validate_cassette(storage.game_cassette, "game") || !validate_cassette(storage.install_cassette, "install"))
    return std::nullopt;

  const std::array<PCCardType, PCCARD_SLOT_COUNT> pccard_types = {storage.pccard1_type, storage.pccard2_type};
  for (u32 slot = 0; slot < PCCARD_SLOT_COUNT; slot++)
  {
    if (pccard_image_capacity_mb[slot] != 0 && pccard_image_capacity_mb[slot] != GetPCCardCapacityMB(pccard_types[slot]))
    {
      Error::SetStringFmt(error, "Konami System 573 set '{}' provides a {} MB image for PCMCIA slot {} defined as {}.",
                          game.id, pccard_image_capacity_mb[slot], slot + 1, GetPCCardTypeName(pccard_types[slot]));
      return std::nullopt;
    }
  }

  if (recognized_rom_count == 0)
  {
    // The System 573 main board has an onboard 16 MiB 29F016 flash device even
    // for titles whose game content is installed from CD or otherwise lives on
    // an expansion card. Start with an erased device instead of making the
    // absence of flash images a launch blocker.
    storage.internal_flash.resize(INTERNAL_FLASH_SIZE, UINT8_C(0xff));
    WARNING_LOG("System 573 set '{}' defines no dumped flash or PCMCIA images; using a blank 16 MiB onboard flash.",
                game.id);
  }

  VERBOSE_LOG("Loaded System 573 set content from '{}': internal_flash={} bytes pccard1={} bytes pccard2={} bytes.",
              archive_path, storage.internal_flash.size(), storage.pccard1.size(), storage.pccard2.size());
  return storage;
}

std::optional<SetPeripherals> LoadPeripherals(std::string_view archive_path, std::string_view bios_directory,
                                              const Arcade::Database::GameDefinition& game,
                                              const Arcade::Database::SystemDefinition& system, Error* error)
{
  SetPeripherals peripherals;
  if (const std::string* input_profile = FindGameProperty(game, "inputProfile"))
    peripherals.input_profile = *input_profile;
  peripherals.chart_timing_offset = GameSupportsChartTimingOffset(game);

  // The plate contents are undumped; "synthetic" is the only plate the reader can be given.
  if (const std::string* plate = FindGameProperty(game, "readerSecurityPlate"))
  {
    if (*plate != "synthetic")
    {
      Error::SetStringFmt(error, "Konami System 573 set '{}' has unknown readerSecurityPlate '{}'.", game.id, *plate);
      return std::nullopt;
    }
    peripherals.reader_security_plate = true;
  }

  if (const std::string* club = FindGameProperty(game, "clubLinkVersion"))
  {
    if (*club != "1" && *club != "2")
    {
      Error::SetStringFmt(error, "Konami System 573 set '{}' has unsupported clubLinkVersion '{}'.", game.id, *club);
      return std::nullopt;
    }
    peripherals.link_session =
      (*club == "1") ? KonamiTwinkleLink::CLUB_1_SESSION : KonamiTwinkleLink::CLUB_2_SESSION;
  }

  // Guitar Freaks and DrumMania of the same generation play sessions over a cable between their cabinets.
  if (const std::string* session = FindGameProperty(game, "sessionLink"))
  {
    if (session->empty() || !peripherals.link_session.empty())
    {
      Error::SetStringFmt(error, "Konami System 573 set '{}' has an unusable sessionLink '{}'.", game.id, *session);
      return std::nullopt;
    }
    peripherals.link_session = "gfdm-" + *session;
  }

  // Cabinets of one game linked by a cable on the main board's SIO1 (Hyper Bishi Bashi Champ's network ID 1 and 2).
  if (const std::string* link = FindGameProperty(game, "cabinetLink"))
  {
    if (link->empty() || !peripherals.link_session.empty())
    {
      Error::SetStringFmt(error, "Konami System 573 set '{}' has an unusable cabinetLink '{}'.", game.id, *link);
      return std::nullopt;
    }
    peripherals.link_session = *link;
  }

  if (game.id == "pnchmn2")
    peripherals.link_session = "punchmania2";

  if (const std::string* speakers = FindGameProperty(game, "cabinetSpeakers"))
  {
    if (*speakers != "left_mono")
    {
      Error::SetStringFmt(error, "Konami System 573 set '{}' has unknown cabinetSpeakers '{}'.", game.id, *speakers);
      return std::nullopt;
    }
    peripherals.left_mono_speakers = true;
  }

  const auto locate_disc = [&](std::string_view role) {
    DiscImage disc;
    if (const Arcade::Database::MediaDefinition* media = Arcade::Database::GetMediaByRole(game, role))
    {
      disc.name = media->name;
      disc.path = Arcade::Database::GetCompanionMediaPath(archive_path, game, *media);
      disc.sha1 = media->sha1;
      disc.required = media->required;
      disc.bad_dump = media->bad_dump;
      disc.present = FileSystem::FileExists(disc.path.c_str());
    }
    else if (const Arcade::Database::MediaDefinition* undumped = Arcade::Database::GetUndumpedMediaByRole(game, role))
    {
      disc.name = undumped->name;
      disc.required = undumped->required;
      disc.undumped = true;
    }
    return disc;
  };
  peripherals.install_disc = locate_disc("install");
  peripherals.multisession_disc = locate_disc("multisession");

  // Percussion Freaks only checks at boot that this file is on the unit's disc, which was never dumped.
  if (const std::string* files = FindGameProperty(game, "multisessionUndumpedFiles"))
  {
    for (const std::string_view name : StringUtil::SplitString(*files, ',', true))
      peripherals.multisession_undumped_files.emplace_back(name);
  }

  const std::string* sub_boards = FindGameProperty(game, "subBoards");
  if (!sub_boards)
    return peripherals;

  for (const std::string_view token : StringUtil::SplitString(*sub_boards, ',', true))
  {
    const SubBoardDescriptor* descriptor = FindSubBoard(token);
    if (!descriptor)
    {
      Error::SetStringFmt(error, "Konami System 573 set '{}' lists unknown sub-board '{}'.", game.id, token);
      return std::nullopt;
    }

    SubBoardContent& board = peripherals.sub_boards.emplace_back();
    board.board = descriptor->board;
    if (!descriptor->has_firmware)
      continue;

    board.firmware_id = std::string(descriptor->token);
    const Arcade::Database::FirmwareDefinition* firmware =
      Arcade::Database::GetFirmwareDefinition(system, descriptor->token);
    if (!firmware)
    {
      Error::SetStringFmt(error, "Konami System 573 has no firmware definition for sub-board '{}' required by '{}'.",
                          descriptor->token, game.id);
      return std::nullopt;
    }

    // Missing optional firmware does not prevent the set from launching.
    const std::vector<std::string> firmware_paths =
      Arcade::GetFirmwareArchiveSearchPaths(archive_path, game, bios_directory, firmware->archive_name, true);

    Error archive_error;
    bool loaded = true;
    for (const Arcade::Database::ROMDefinition& rom : firmware->roms)
    {
      FirmwareImage image;
      image.name = rom.name;
      if (!Arcade::LoadROMFromArchives(firmware_paths, rom, &image.data, &archive_error))
      {
        WARNING_LOG("System 573 sub-board firmware '{}' ('{}', BIOS folder '{}') is unusable: {}", firmware->id,
                    firmware->archive_name, bios_directory, archive_error.GetDescription());
        loaded = false;
        break;
      }
      board.firmware.push_back(std::move(image));
    }

    board.firmware_available = loaded;
    if (!loaded)
      board.firmware.clear();
  }

  return peripherals;
}

// Installers write a header at the start of the onboard flash once the rest of it is written: the product code in 8
// bytes ("GE949"), the BCD year and the version in 4 bytes ("JAC"). The second letter of the product code is the kit
// letter, which differs between installation media and set (GC892 media install GE892), so it is not compared. The DDR
// 3rdMIX installers write their PC card after the header.
constexpr u32 INSTALL_HEADER_PRODUCT_SIZE = 8;
constexpr u32 INSTALL_HEADER_VERSION_OFFSET = 10;
constexpr u32 INSTALL_HEADER_VERSION_SIZE = 4;

// Earlier releases kept each flash array as one interleaved image ('flash', 'pccard1', 'pccard2'), the timekeeper with
// its save time appended, and the cassettes as 'cassette_game' and 'cassette_install'. Such a directory is converted to
// MAME's files once. The timekeeper is written last, in MAME's size, so until then the conversion has not happened and
// is made again from the earlier files, which are then moved to the legacy backup folder. Files of MAME's names that
// do not hold exactly the converted data belong to another installation; the directory is then left as it is.
static bool ConvertLegacyStorage(const LoadedStorage& storage, std::string_view directory, Error* error)
{
  const std::string timekeeper_path = Path::Combine(directory, "m48t58");
  FILESYSTEM_STAT_DATA timekeeper_stat;
  const bool has_timekeeper = FileSystem::StatFile(timekeeper_path.c_str(), &timekeeper_stat);
  const bool legacy_timekeeper = has_timekeeper && timekeeper_stat.Size == M48T58::LEGACY_PERSISTENT_SIZE;

  // The timekeeper's size tells whether the directory was converted, so any other size leaves it untouched.
  if (has_timekeeper && !legacy_timekeeper && timekeeper_stat.Size != M48T58::DATA_SIZE)
  {
    Error::SetStringFmt(error, "System 573 timekeeper image '{}' has size {}; expected {} bytes.", timekeeper_path,
                        timekeeper_stat.Size, M48T58::DATA_SIZE);
    return false;
  }

  struct Target
  {
    std::string legacy_path;
    std::vector<std::string> paths;
    size_t size;
  };
  std::vector<Target> targets;
  targets.push_back({Path::Combine(directory, "flash"), GetInternalFlashChipPaths(directory), INTERNAL_FLASH_SIZE});
  const std::array<PCCardType, PCCARD_SLOT_COUNT> card_types = {storage.pccard1_type, storage.pccard2_type};
  for (u32 slot = 0; slot < PCCARD_SLOT_COUNT; slot++)
  {
    std::string legacy_path = Path::Combine(directory, slot == 0 ? "pccard1" : "pccard2");
    if (card_types[slot] == PCCardType::None)
      targets.push_back({std::move(legacy_path), {}, 0});
    else
      targets.push_back({std::move(legacy_path), GetPCCardChipPaths(directory, slot, card_types[slot]),
                         static_cast<size_t>(GetPCCardCapacityMB(card_types[slot])) << 20});
  }
  const std::array<const SecurityCassette*, CASSETTE_SLOT_COUNT> cassettes = {&storage.game_cassette,
                                                                              &storage.install_cassette};
  for (u32 slot = 0; slot < CASSETTE_SLOT_COUNT; slot++)
  {
    const std::string_view name = (slot == CASSETTE_GAME) ? "cassette_game" : "cassette_install";
    if (cassettes[slot]->type == SecurityDeviceType::None)
      targets.push_back({Path::Combine(directory, name), {}, 0});
    else
      targets.push_back({Path::Combine(directory, name),
                         {Path::Combine(directory, fmt::format("{}_eeprom", name))},
                         GetSecurityImageSize(cassettes[slot]->type)});
  }

  const auto exists = [](const std::string& path) { return FileSystem::FileExists(path.c_str()); };
  const auto conflict = [&](const std::string& path) {
    Error::SetStringFmt(error,
                        "'{}' holds files of an earlier ArcadeDuck release and of MAME that do not match ('{}'). Move "
                        "one set out of the folder.",
                        directory, Path::GetFileName(path));
    return false;
  };
  const auto move_legacy_files = [&]() {
    for (const Target& target : targets)
    {
      Error backup_error;
      if (exists(target.legacy_path) && !Arcade::SaveState::BackupLegacyFile(target.legacy_path, false, &backup_error))
      {
        WARNING_LOG("Could not move earlier System 573 storage '{}' aside: {}", target.legacy_path,
                    backup_error.GetDescription());
      }
    }
  };

  if (!legacy_timekeeper &&
      std::none_of(targets.begin(), targets.end(), [&](const Target& t) { return exists(t.legacy_path); }))
  {
    return true;
  }

  if (has_timekeeper && !legacy_timekeeper)
  {
    // Converted, but the earlier files were not all moved aside. Each must have been converted.
    for (const Target& target : targets)
    {
      if (!exists(target.legacy_path))
        continue;
      if (const auto missing = std::find_if_not(target.paths.begin(), target.paths.end(), exists);
          missing != target.paths.end())
      {
        return conflict(target.legacy_path);
      }
      WARNING_LOG("Moving converted System 573 storage '{}' aside.", target.legacy_path);
    }
    move_legacy_files();
    return true;
  }

  // Everything is read and checked before anything is written.
  std::vector<std::optional<DynamicHeapArray<u8>>> images(targets.size());
  for (size_t i = 0; i < targets.size(); i++)
  {
    const Target& target = targets[i];
    if (!exists(target.legacy_path))
    {
      const auto found = std::find_if(target.paths.begin(), target.paths.end(), exists);
      if (found != target.paths.end())
        return conflict(*found);
      continue;
    }
    if (target.paths.empty())
      continue;

    images[i] = FileSystem::ReadBinaryFile(target.legacy_path.c_str(), error);
    if (!images[i].has_value())
      return false;
    if (images[i]->size() != target.size)
    {
      Error::SetStringFmt(error, "System 573 storage '{}' has size {}; expected {} bytes.", target.legacy_path,
                          images[i]->size(), target.size);
      return false;
    }

    // Files from a conversion that was interrupted hold the same data, and are kept.
    std::vector<u8> expected(target.paths.size() == 1 ? target.size : FlashMemory::CHIP_SIZE);
    for (size_t chip = 0; chip < target.paths.size(); chip++)
    {
      if (!exists(target.paths[chip]))
        continue;

      if (target.paths.size() == 1)
        std::copy_n(images[i]->data(), expected.size(), expected.begin());
      else
        ExtractFlashChip(images[i]->cspan(), chip, expected);
      const std::optional<DynamicHeapArray<u8>> current = FileSystem::ReadBinaryFile(target.paths[chip].c_str(), error);
      if (!current.has_value())
        return false;
      if (current->size() != expected.size() || !std::equal(expected.begin(), expected.end(), current->data()))
        return conflict(target.paths[chip]);
    }
  }

  M48T58 timekeeper;
  std::optional<DynamicHeapArray<u8>> legacy_timekeeper_image;
  if (legacy_timekeeper)
  {
    legacy_timekeeper_image = FileSystem::ReadBinaryFile(timekeeper_path.c_str(), error);
    if (!legacy_timekeeper_image.has_value())
      return false;
  }
  if (!timekeeper.Initialize(legacy_timekeeper ? legacy_timekeeper_image->cspan() : std::span<const u8>(),
                             storage.timekeeper_image))
  {
    Error::SetStringFmt(error, "System 573 timekeeper image '{}' is not valid.", timekeeper_path);
    return false;
  }

  for (size_t i = 0; i < targets.size(); i++)
  {
    if (!images[i].has_value())
      continue;

    const std::span<const u8> image = images[i]->cspan();
    if (targets[i].paths.size() == 1 ? !SavePersistentImage(targets[i].paths.front(), image, error) :
                                       !SaveFlashChips(targets[i].paths, image, UINT32_MAX, nullptr, error))
    {
      return false;
    }
  }

  if ((legacy_timekeeper && !Arcade::SaveState::BackupLegacyFile(timekeeper_path, true, error)) ||
      !SavePersistentImage(timekeeper_path, timekeeper.Serialize(), error))
  {
    return false;
  }

  move_legacy_files();
  INFO_LOG("System 573 storage in '{}' converted to MAME's NVRAM files; the earlier files are in '{}'.", directory,
           Path::Combine(directory, "arcadeduck-legacy"));
  return true;
}

// Database "installKit" and "installConversion" name onboard flash bytes as a hexadecimal offset and byte string
// ("fe6000:0000ff00"). Whether the flash holds them; empty, with the error set, if the value is unusable.
static std::optional<bool> FlashHoldsBytes(const Arcade::Database::GameDefinition& game, std::string_view property,
                                           std::string_view value, std::span<const u8> image, Error* error)
{
  const std::vector<std::string_view> fields = StringUtil::SplitString(value, ':', false);
  const std::optional<u32> offset = (fields.size() == 2) ? StringUtil::FromChars<u32>(fields[0], 16) : std::nullopt;
  const std::optional<std::vector<u8>> bytes = (fields.size() == 2) ? StringUtil::DecodeHex(fields[1]) : std::nullopt;
  if (!offset.has_value() || !bytes.has_value() || bytes->empty() || *offset > image.size() ||
      bytes->size() > (image.size() - *offset))
  {
    Error::SetStringFmt(error, "Konami System 573 set '{}' has an unusable {} '{}'.", game.id, property, value);
    return std::nullopt;
  }

  return std::equal(bytes->begin(), bytes->end(), image.begin() + *offset);
}

// Whether the image starts with all of the file 'name' in the root directory of the disc's ISO 9660 file system; empty,
// with the error set, if the file cannot be read. The erased (0xFF) tail after the file's last data byte is not
// compared: the installer leaves it as it is, and the game may keep its own data there (DDR 4thMIX can store edit data
// on the card). Everything up to that byte, erased bytes included, must match.
static std::optional<bool> ImageHoldsDiscFile(std::span<const u8> image, std::string_view disc_path,
                                              std::string_view name, Error* error)
{
  const std::unique_ptr<CDImage> disc =
    disc_path.empty() ? nullptr : CDImage::Open(std::string(disc_path).c_str(), false, error);
  if (!disc || disc->GetTrackCount() == 0)
  {
    Error::SetStringFmt(error, "System 573 installer disc '{}' could not be opened to check its file '{}'.", disc_path,
                        name);
    return std::nullopt;
  }

  const u32 user_lba_offset = disc->GetTrackStartPosition(1);
  std::array<u8, ATAPI_SECTOR_SIZE> sector;
  const auto read = [&](u32 lba) { return ReadDiscUserSector(*disc, user_lba_offset + lba, sector); };
  const auto le32 = [&sector](u32 offset) {
    return static_cast<u32>(sector[offset]) | (static_cast<u32>(sector[offset + 1]) << 8) |
           (static_cast<u32>(sector[offset + 2]) << 16) | (static_cast<u32>(sector[offset + 3]) << 24);
  };
  const auto fail = [&](std::string_view reason) {
    Error::SetStringFmt(error, "System 573 installer disc file '{}' could not be read from '{}': {}.", name, disc_path,
                        reason);
    return std::nullopt;
  };
  const auto on_disc = [&](u32 lba, u32 size) {
    return (static_cast<u64>(user_lba_offset) + lba +
            (static_cast<u64>(size) + ATAPI_SECTOR_SIZE - 1) / ATAPI_SECTOR_SIZE) <= disc->GetLBACount();
  };

  // The primary volume descriptor is sector 16; its root directory record is at offset 156.
  constexpr u32 PVD_LBA = 16;
  constexpr u32 PVD_ROOT_RECORD = 156;
  constexpr u32 RECORD_LBA = 2;
  constexpr u32 RECORD_SIZE = 10;
  constexpr u32 RECORD_FLAGS = 25;
  constexpr u32 RECORD_NAME_LENGTH = 32;
  constexpr u32 RECORD_NAME = 33;
  constexpr u8 RECORD_FLAG_DIRECTORY = 0x02;
  if (!read(PVD_LBA) || sector[0] != 1 || std::memcmp(&sector[1], "CD001", 5) != 0)
    return fail("no ISO 9660 volume descriptor");

  const u32 root_lba = le32(PVD_ROOT_RECORD + RECORD_LBA);
  const u32 root_size = le32(PVD_ROOT_RECORD + RECORD_SIZE);
  if (!on_disc(root_lba, root_size))
    return fail("its root directory lies outside the disc");

  std::optional<std::pair<u32, u32>> file;
  for (u32 lba = root_lba; lba < root_lba + (root_size + ATAPI_SECTOR_SIZE - 1) / ATAPI_SECTOR_SIZE && !file; lba++)
  {
    if (!read(lba))
      return fail("its root directory could not be read");

    for (u32 offset = 0; offset < ATAPI_SECTOR_SIZE && sector[offset] != 0; offset += sector[offset])
    {
      const u32 record_length = sector[offset];
      const u32 name_length = (offset + RECORD_NAME < ATAPI_SECTOR_SIZE) ? sector[offset + RECORD_NAME_LENGTH] : 0;
      if (record_length < RECORD_NAME || offset + record_length > ATAPI_SECTOR_SIZE ||
          RECORD_NAME + name_length > record_length)
      {
        return fail("its root directory is damaged");
      }

      std::string_view entry(reinterpret_cast<const char*>(&sector[offset + RECORD_NAME]), name_length);
      entry = entry.substr(0, entry.find(';'));
      if ((sector[offset + RECORD_FLAGS] & RECORD_FLAG_DIRECTORY) == 0 && StringUtil::EqualNoCase(entry, name))
      {
        file.emplace(le32(offset + RECORD_LBA), le32(offset + RECORD_SIZE));
        break;
      }
    }
  }
  if (!file.has_value())
    return fail("it is not in the root directory");

  const auto [file_lba, file_size] = *file;
  if (file_size > image.size())
    return fail(fmt::format("it is larger than the card ({} bytes)", image.size()));
  if (!on_disc(file_lba, file_size))
    return fail("it lies outside the disc");

  // A difference under an erased file byte only counts once a data byte follows it.
  bool erased_byte_differs = false;
  for (u32 position = 0; position < file_size; position += ATAPI_SECTOR_SIZE)
  {
    if (!read(file_lba + position / ATAPI_SECTOR_SIZE))
      return fail("a sector could not be read");

    const u32 count = std::min<u32>(ATAPI_SECTOR_SIZE, file_size - position);
    for (u32 i = 0; i < count; i++)
    {
      const u8 card_byte = image[position + i];
      if (sector[i] == UINT8_C(0xff))
        erased_byte_differs |= (card_byte != UINT8_C(0xff));
      else if (erased_byte_differs || card_byte != sector[i])
        return false;
    }
  }

  return true;
}

static std::string GetIncompleteCardDirectory(std::span<const std::string> paths)
{
  return Path::Combine(Path::GetDirectory(paths.front()), "arcadeduck-incomplete-install");
}

// Moves the chips of a PC card that holds part of its installation into the "arcadeduck-incomplete-install" folder
// beside them, replacing an earlier such copy, which held install data from the disc as well: the card then starts
// erased, which the installer writes again. Each chip moves by renaming in the same folder, which needs no free space.
static bool SetAsideIncompleteCard(std::span<const std::string> paths, Error* error)
{
  const std::string directory = GetIncompleteCardDirectory(paths);
  if (!FileSystem::CreateDirectory(directory.c_str(), false, error))
    return false;

  for (const std::string& path : paths)
  {
    if (FileSystem::FileExists(path.c_str()) &&
        !FileSystem::RenamePath(path.c_str(), Path::Combine(directory, Path::GetFileName(path)).c_str(), error))
    {
      return false;
    }
  }

  return true;
}

// Whether a set-aside of the card stopped part way (the program was closed, or a chip could not be moved): some chips
// are in the folder and missing from the card, the others are still on the card.
static bool IsCardPartlySetAside(std::span<const std::string> paths)
{
  const std::string directory = GetIncompleteCardDirectory(paths);
  bool moved = false;
  bool remaining = false;
  for (const std::string& path : paths)
  {
    if (FileSystem::FileExists(path.c_str()))
      remaining = true;
    else if (FileSystem::FileExists(Path::Combine(directory, Path::GetFileName(path)).c_str()))
      moved = true;
    else
      return false;
  }

  return moved && remaining;
}

std::optional<PendingInstall> GetPendingInstall(const Arcade::Database::GameDefinition& game,
                                                const LoadedStorage& storage, std::string_view persistence_directory,
                                                std::string_view installer_disc_path, Error* error)
{
  constexpr std::string_view VERSION_SEPARATOR = " VER. ";
  const std::string_view revision = game.revision;
  const size_t separator = revision.find(VERSION_SEPARATOR);
  std::string_view product;
  std::string_view version;
  if (separator != std::string_view::npos && separator > 0 && separator <= INSTALL_HEADER_PRODUCT_SIZE &&
      revision.size() >= separator + VERSION_SEPARATOR.size() + 3)
  {
    product = revision.substr(0, separator);
    version = revision.substr(separator + VERSION_SEPARATOR.size(), 3);
  }
  else if (separator == std::string_view::npos && revision.size() == 8 && revision.front() == 'G')
  {
    // Compact board revisions such as GCA37JAA contain a five-character product and a three-character version.
    product = revision.substr(0, 5);
    version = revision.substr(5, 3);
  }
  else
  {
    Error::SetStringFmt(error, "Konami System 573 set '{}' has no revision to check its installation against.",
                        game.id);
    return std::nullopt;
  }

  // Database "installVersion" is the version the installer writes where it is not the revision's: the Korean DDR 3rdMIX
  // installers write the version of the cassette, and the only dumps of those cassettes hold the Asian ones (AAA).
  if (const std::string* install_version = FindGameProperty(game, "installVersion"))
  {
    if (install_version->empty() || install_version->size() > INSTALL_HEADER_VERSION_SIZE)
    {
      Error::SetStringFmt(error, "Konami System 573 set '{}' has an unusable installVersion '{}'.", game.id,
                          *install_version);
      return std::nullopt;
    }
    version = *install_version;
  }

  std::vector<u8> image;
  if (!ConvertLegacyStorage(storage, persistence_directory, error) ||
      !ReadFlashChips(GetInternalFlashChipPaths(persistence_directory), storage.internal_flash, &image, error))
  {
    return std::nullopt;
  }

  bool installed = true;
  for (u32 i = 0; i < INSTALL_HEADER_PRODUCT_SIZE; i++)
  {
    const u8 expected = (i < product.size()) ? static_cast<u8>(product[i]) : 0;
    installed &= (i == 1 || image[i] == expected);
  }
  for (u32 i = 0; i < INSTALL_HEADER_VERSION_SIZE; i++)
  {
    const u8 expected = (i < version.size()) ? static_cast<u8>(version[i]) : 0;
    installed &= (image[INSTALL_HEADER_VERSION_OFFSET + i] == expected);
  }

  const auto printable = [](std::span<const u8> bytes) {
    std::string text;
    for (const u8 value : bytes)
      text += (value >= 0x20 && value < 0x7f) ? static_cast<char>(value) : '.';
    return text;
  };
  INFO_LOG("System 573 set '{}' expects {} {}; the flash holds '{}' version '{}'.", game.id, product, version,
           printable(std::span<const u8>(image.data(), INSTALL_HEADER_PRODUCT_SIZE)),
           printable(std::span<const u8>(image.data() + INSTALL_HEADER_VERSION_OFFSET, INSTALL_HEADER_VERSION_SIZE)));

  // A conversion kit installs with its own cassette, then asks to be started from the flash with the cassette of the
  // game it converts (the install cassette), and records that check in the flash. Database "installConversion" holds
  // the flash bytes the installer leaves until the check has passed.
  const std::string* conversion = FindGameProperty(game, "installConversion");
  if (conversion)
  {
    const std::optional<bool> unchecked = FlashHoldsBytes(game, "installConversion", *conversion, image, error);
    if (!unchecked.has_value())
      return std::nullopt;
    if (!installed)
      return PendingInstall::Conversion;

    INFO_LOG("System 573 set '{}': the conversion is {}.", game.id, *unchecked ? "not verified yet" : "verified");
    return *unchecked ? PendingInstall::ConversionCheck : PendingInstall::None;
  }

  // An install disc that is an upgrade kit goes on the base software, installed from the runtime disc. Database
  // "installKit" holds the onboard flash offset and the bytes the runtime checks for the kit ("fe6000:0000ff00").
  const std::string* kit = FindGameProperty(game, "installKit");
  if (!installed)
    return kit ? PendingInstall::BaseSoftware : PendingInstall::Software;

  bool kit_installed = true;
  if (kit)
  {
    const std::optional<bool> holds_kit = FlashHoldsBytes(game, "installKit", *kit, image, error);
    if (!holds_kit.has_value())
      return std::nullopt;

    kit_installed = *holds_kit;
    INFO_LOG("System 573 set '{}': the install kit is {}.", game.id, kit_installed ? "installed" : "not installed");
  }

  // PC cards the installer writes as well (database "installTargets") must not be left erased. A card listed with the
  // disc file the installer copies to it ("pccard2:CARD.DAT") must hold all of it: the header can be written before the
  // card, and DDR 3rdMIX stops at boot with a checksum error on an incomplete card.
  const std::string* targets = FindGameProperty(game, "installTargets");
  if (!targets)
    return kit_installed ? PendingInstall::None : PendingInstall::Kit;

  for (const std::string_view entry : StringUtil::SplitString(*targets, ',', true))
  {
    const std::vector<std::string_view> fields = StringUtil::SplitString(entry, ':', false);
    const std::string_view target = fields.front();
    const std::string_view file = (fields.size() == 2) ? fields[1] : std::string_view();
    if (target == "flash" && fields.size() == 1)
      continue;

    const u32 slot = (target == "pccard1") ? 0 : 1;
    const PCCardType type = (slot == 0) ? storage.pccard1_type : storage.pccard2_type;
    if ((target != "pccard1" && target != "pccard2") || type == PCCardType::None || fields.size() > 2 ||
        (fields.size() == 2 && file.empty()))
    {
      Error::SetStringFmt(error, "Konami System 573 set '{}' has an unusable install target '{}'.", game.id, entry);
      return std::nullopt;
    }

    const std::vector<std::string> card_paths = GetPCCardChipPaths(persistence_directory, slot, type);
    if (!file.empty() && IsCardPartlySetAside(card_paths))
    {
      if (!SetAsideIncompleteCard(card_paths, error))
        return std::nullopt;

      INFO_LOG("System 573 set '{}': the rest of the incomplete {} was moved to 'arcadeduck-incomplete-install'.",
               game.id, target);
      return kit ? PendingInstall::BaseSoftware : PendingInstall::Software;
    }

    if (!ReadFlashChips(card_paths, (slot == 0) ? storage.pccard1 : storage.pccard2, &image, error))
      return std::nullopt;

    if (std::all_of(image.begin(), image.end(), [](u8 value) { return value == UINT8_C(0xff); }))
    {
      INFO_LOG("System 573 set '{}': {} is erased.", game.id, target);
      return kit ? PendingInstall::BaseSoftware : PendingInstall::Software;
    }

    if (!file.empty())
    {
      // A card that cannot be compared (the disc is missing or cannot be read) is left as it is: only a difference
      // from the disc shows it incomplete.
      Error check_error;
      const std::optional<bool> complete = ImageHoldsDiscFile(image, installer_disc_path, file, &check_error);
      if (!complete.has_value())
      {
        WARNING_LOG("System 573 set '{}': {} was not checked against the disc and is used as it is: {}", game.id,
                    target, check_error.GetDescription());
        continue;
      }

      INFO_LOG("System 573 set '{}': {} {} the disc's {}.", game.id, target,
               *complete ? "holds" : "does not hold all of", file);
      if (!*complete)
      {
        // The DDR 3rdMIX installer takes a card that holds most of its data for an installed one, and leaves it.
        if (!SetAsideIncompleteCard(card_paths, error))
          return std::nullopt;

        INFO_LOG("System 573 set '{}': the incomplete {} was moved to 'arcadeduck-incomplete-install' to be "
                 "installed again.",
                 game.id, target);
        return kit ? PendingInstall::BaseSoftware : PendingInstall::Software;
      }
    }
  }

  return kit_installed ? PendingInstall::None : PendingInstall::Kit;
}

void LogSetContent(const LoadedStorage& storage, const SetPeripherals& peripherals)
{
  const auto describe_cassette = [](const SecurityCassette& cassette) {
    return fmt::format("{} image={}B ds2401={}", GetSecurityDeviceTypeName(cassette.type), cassette.image.size(),
                       cassette.serial.has_value() ? "yes" : "no");
  };
  const auto describe_disc = [](const DiscImage& disc) {
    if (disc.name.empty())
      return std::string("none");

    return fmt::format("{}({}){}{}", disc.name, disc.undumped ? "undumped" : (disc.present ? "present" : "missing"),
                       disc.required ? ",required" : "", disc.bad_dump ? ",baddump" : "");
  };

  std::string boards;
  for (const SubBoardContent& board : peripherals.sub_boards)
  {
    if (!boards.empty())
      boards += ' ';
    boards += GetSubBoardToken(board.board);
    if (!board.firmware_id.empty())
      boards += board.firmware_available ? "(firmware)" : "(no firmware)";
    if (board.board == SubBoard::MemoryCardReader && peripherals.reader_security_plate)
      boards += "(synthetic plate)";
  }

  INFO_LOG("System 573 set content: game_cassette=[{}] install_cassette=[{}] pccard1={}/{}B pccard2={}/{}B "
           "digital_board_id={} m48t58={}B install_disc={} multisession_disc={} sub_boards=[{}]",
           describe_cassette(storage.game_cassette), describe_cassette(storage.install_cassette),
           GetPCCardTypeName(storage.pccard1_type), storage.pccard1.size(), GetPCCardTypeName(storage.pccard2_type),
           storage.pccard2.size(), storage.digital_board_id.has_value() ? "yes" : "no",
           storage.timekeeper_image.size(), describe_disc(peripherals.install_disc),
           describe_disc(peripherals.multisession_disc), boards);
}

void DMARead(u32* words, u32 word_count)
{
  if (!s_runtime.has_value())
  {
    std::fill_n(words, word_count, UINT32_C(0xffffffff));
    return;
  }

  s_runtime->atapi.DMARead(words, word_count);
}

// Creates or loads the writable storage under the set's persistence directory. The images defined by the
// set are only seeds for the first run.
static bool InitializeStorage(RuntimeState& runtime, std::string_view persistence_directory, Error* error)
{
  LoadedStorage& storage = runtime.storage;
  if (!ConvertLegacyStorage(storage, persistence_directory, error))
    return false;

  runtime.flash_paths = GetInternalFlashChipPaths(persistence_directory);
  const bool flash_existed = std::any_of(runtime.flash_paths.begin(), runtime.flash_paths.end(),
                                         [](const std::string& path) { return FileSystem::FileExists(path.c_str()); });
  std::vector<u8> contents;
  if (!LoadFlashChips(runtime.flash_paths, storage.internal_flash, &contents, &runtime.flash_file, error))
    return false;
  runtime.internal_flash.Assign(std::move(contents));

  std::array<bool, PCCARD_SLOT_COUNT> card_existed{};
  const std::array<PCCardType, PCCARD_SLOT_COUNT> types = {storage.pccard1_type, storage.pccard2_type};
  const std::array<const std::vector<u8>*, PCCARD_SLOT_COUNT> seeds = {&storage.pccard1, &storage.pccard2};
  for (u32 slot = 0; slot < PCCARD_SLOT_COUNT; slot++)
  {
    if (types[slot] == PCCardType::None)
      continue;

    runtime.pccard_paths[slot] = GetPCCardChipPaths(persistence_directory, slot, types[slot]);
    card_existed[slot] = std::any_of(runtime.pccard_paths[slot].begin(), runtime.pccard_paths[slot].end(),
                                     [](const std::string& path) { return FileSystem::FileExists(path.c_str()); });
    if (!LoadFlashChips(runtime.pccard_paths[slot], *seeds[slot], &contents, &runtime.pccard_files[slot], error))
      return false;
    runtime.pccard[slot].emplace().Assign(std::move(contents));
  }

  runtime.timekeeper_path = Path::Combine(persistence_directory, "m48t58");
  const bool timekeeper_existed = FileSystem::FileExists(runtime.timekeeper_path.c_str());
  runtime.timekeeper.Initialize({}, storage.timekeeper_image);
  if (!LoadPersistentImage(runtime.timekeeper_path, M48T58::DATA_SIZE, runtime.timekeeper.Serialize(), &contents,
                           error))
  {
    return false;
  }
  runtime.timekeeper_file.SetPath(runtime.timekeeper_path);
  runtime.timekeeper_file.RecordDiskContents(contents);
  if (!runtime.timekeeper.Initialize(contents, {}))
  {
    Error::SetStringFmt(error, "System 573 timekeeper image '{}' is not valid.", runtime.timekeeper_path);
    return false;
  }

  // A cassette is only present when the set provides its device image; there is no stand-in for a dump that
  // does not exist.
  std::array<const char*, CASSETTE_SLOT_COUNT> cassette_state{"none", "none"};
  const std::array<const SecurityCassette*, CASSETTE_SLOT_COUNT> cassette_sources = {&storage.game_cassette,
                                                                                    &storage.install_cassette};
  for (u32 slot = 0; slot < CASSETTE_SLOT_COUNT; slot++)
  {
    const SecurityCassette& source = *cassette_sources[slot];
    if (source.type == SecurityDeviceType::None || source.image.empty())
      continue;

    runtime.cassette_paths[slot] = Path::Combine(
      persistence_directory, slot == CASSETTE_GAME ? "cassette_game_eeprom" : "cassette_install_eeprom");
    const bool existed = FileSystem::FileExists(runtime.cassette_paths[slot].c_str());
    if (!LoadPersistentImage(runtime.cassette_paths[slot], GetSecurityImageSize(source.type), source.image,
                             &contents, error))
    {
      return false;
    }

    runtime.cassette_files[slot].SetPath(runtime.cassette_paths[slot]);
    runtime.cassette_files[slot].RecordDiskContents(contents);
    if (!IsSameCassetteIdentity(source.type, contents, source.image))
    {
      Error::SetStringFmt(error, "System 573 security cassette image '{}' does not belong to this set's cassette.",
                          runtime.cassette_paths[slot]);
      return false;
    }

    if (!runtime.cassettes[slot].Initialize(source.type, contents, source.serial,
                                            static_cast<u64>(System::GetTicksPerSecond()), error,
                                            slot == CASSETTE_GAME ? "game cassette" : "install cassette"))
    {
      return false;
    }
    cassette_state[slot] = existed ? "loaded" : "seeded";
  }

  const M48T58& tk = runtime.timekeeper;
  INFO_LOG("System 573 storage in '{}': flash={} pccard1={} pccard2={} m48t58={} game_cassette={} install_cassette={} "
           "clock=20{:02X}-{:02X}-{:02X} {:02X}:{:02X}:{:02X}",
           persistence_directory, flash_existed ? "loaded" : "seeded",
           (types[0] == PCCardType::None) ? "none" : (card_existed[0] ? "loaded" : "seeded"),
           (types[1] == PCCardType::None) ? "none" : (card_existed[1] ? "loaded" : "seeded"),
           timekeeper_existed ? "loaded" : (storage.timekeeper_image.empty() ? "blank" : "seeded"),
           cassette_state[CASSETTE_GAME], cassette_state[CASSETTE_INSTALL], tk.Read(0x1fff),
           tk.Read(0x1ffe), tk.Read(0x1ffd), tk.Read(0x1ffb), tk.Read(0x1ffa), tk.Read(0x1ff9) & 0x7f);
  return true;
}

// The seed images are no longer needed once the persistent copies are loaded and the boards that compare against
// them are initialized.
static void ReleaseStorageSeeds(RuntimeState& runtime)
{
  LoadedStorage& storage = runtime.storage;
  storage.internal_flash = {};
  storage.pccard1 = {};
  storage.pccard2 = {};
  storage.timekeeper_image = {};
  storage.game_cassette.image = {};
  storage.install_cassette.image = {};
}

// The memory card reader board is the node on the JVS bus.
static void InitializeJVS(RuntimeState& runtime)
{
  for (const SubBoardContent& board : runtime.peripherals.sub_boards)
  {
    if (board.board == SubBoard::MemoryCardReader)
      runtime.jvs.AddDevice(JVSDeviceType::MemoryCardReader, runtime.peripherals.reader_security_plate);
  }

  // The Master Calendar is an operator/factory tool attached only for initialization: while it is on the bus the
  // game boots into its initialization code instead of the game.
  if (Host::GetBoolSettingValue("ArcadeSystem573", "MasterCalendar", false))
  {
    runtime.jvs.AddMasterCalendar(
      static_cast<u8>(std::clamp(Host::GetIntSettingValue("ArcadeSystem573", "MasterCalendarArea", 0), 0, 15)));
    WARNING_LOG("Konami System 573 Master Calendar attached: the game will run its initialization code.");
  }
}

// Relative card paths are relative to the data folder. The canonical spelling is kept, so the same file given with
// other separators or ".." components is recognized.
static std::string ResolveMemoryCardPath(std::string_view setting_path)
{
  return Path::Canonicalize(Path::IsAbsolute(setting_path) ? std::string(setting_path) :
                                                             Path::Combine(EmuFolders::DataRoot, setting_path));
}

// The file a path names, following links and junctions: volume serial number and file index on Windows, device and
// inode elsewhere. NOTE: ReFS file IDs are 128 bits wide, and the 64-bit index may not tell all of its files apart.
static std::optional<std::pair<u64, u64>> GetFileIdentity(const std::string& path)
{
#ifdef _WIN32
  const HANDLE file = CreateFileW(FileSystem::GetWin32Path(path).c_str(), FILE_READ_ATTRIBUTES,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                  FILE_FLAG_BACKUP_SEMANTICS, nullptr);
  if (file == INVALID_HANDLE_VALUE)
    return std::nullopt;

  BY_HANDLE_FILE_INFORMATION info;
  const BOOL valid = GetFileInformationByHandle(file, &info);
  CloseHandle(file);
  if (!valid)
    return std::nullopt;
  return std::make_pair(static_cast<u64>(info.dwVolumeSerialNumber),
                        (static_cast<u64>(info.nFileIndexHigh) << 32) | info.nFileIndexLow);
#else
  struct stat st;
  if (!FileSystem::StatFile(path.c_str(), &st))
    return std::nullopt;
  return std::make_pair(static_cast<u64>(st.st_dev), static_cast<u64>(st.st_ino));
#endif
}

// Whether two resolved card paths name the same file: the same spelling (ignoring letter case on Windows), or, for
// files that exist, the same file through a hard link, symbolic link or junction.
static bool IsSameMemoryCardFile(const std::string& a, const std::string& b)
{
#ifdef _WIN32
  if (StringUtil::EqualNoCase(a, b))
    return true;
#else
  if (a == b)
    return true;
#endif

  const std::optional<std::pair<u64, u64>> a_identity = GetFileIdentity(a);
  return a_identity.has_value() && a_identity == GetFileIdentity(b);
}

// Inserts a card image into a reader port. A relative path is taken from the data directory. A file that is missing,
// not a raw 128 KiB card or already in the other port is refused with the reason shown.
static bool LoadMemoryCard(RuntimeState& runtime, u32 slot, std::string_view setting_path)
{
  const std::string path = ResolveMemoryCardPath(setting_path);
  const u32 other = slot ^ 1;
  Error error;
  std::optional<DynamicHeapArray<u8>> image;
  if (runtime.jvs.HasMemoryCard(other) && IsSameMemoryCardFile(path, runtime.memory_card_paths[other]))
  {
    Error::SetStringView(&error, fmt::format(TRANSLATE_FS("KonamiSystem573", "it is already inserted as the {}"),
                                             GetMemoryCardName(other)));
  }
  else if ((image = FileSystem::ReadBinaryFile(path.c_str(), &error)).has_value() &&
           image->size() != JVSBus::MEMORY_CARD_SIZE)
  {
    Error::SetStringView(&error,
                         fmt::format(TRANSLATE_FS("KonamiSystem573", "it is {} bytes; a memory card image is {} bytes"),
                                     image->size(), JVSBus::MEMORY_CARD_SIZE));
    image.reset();
  }

  if (!image.has_value())
  {
    ERROR_LOG("Memory card {} '{}' is not inserted: {}", slot + 1, path, error.GetDescription());
    Host::AddOSDMessage(fmt::format(TRANSLATE_FS("KonamiSystem573", "The {} was not inserted: {}: {}"),
                                    GetMemoryCardName(slot), Path::GetFileName(path), error.GetDescription()),
                        Host::OSD_ERROR_DURATION);
    return false;
  }

  std::vector<u8> data(image->begin(), image->end());
  runtime.memory_card_paths[slot] = path;
  runtime.memory_card_files[slot] = {};
  runtime.memory_card_files[slot].SetPath(path);
  runtime.memory_card_files[slot].RecordDiskContents(data);
  runtime.memory_card_failed_write_count[slot].reset();
  runtime.memory_card_recovery_write_count[slot].reset();
  runtime.memory_card_save_failures[slot].reset();
  runtime.jvs.SetMemoryCard(slot, std::move(data));
  INFO_LOG("Memory card {} inserted: '{}'", slot + 1, path);
  Host::AddOSDMessage(
    fmt::format(TRANSLATE_FS("KonamiSystem573", "{} inserted: {}"), GetMemoryCardName(slot), Path::GetFileName(path)),
    Host::OSD_INFO_DURATION);
  return true;
}

// Inserts the cards the game's settings name into the reader's ports at power-on.
static void InitializeMemoryCards(RuntimeState& runtime)
{
  runtime.memory_card_reader =
    std::any_of(runtime.peripherals.sub_boards.begin(), runtime.peripherals.sub_boards.end(),
                [](const SubBoardContent& board) { return board.board == SubBoard::MemoryCardReader; });
  if (!runtime.memory_card_reader)
    return;

  for (u32 slot = 0; slot < JVSBus::MEMORY_CARD_SLOTS; slot++)
  {
    const std::string path = Host::GetStringSettingValue("ArcadeSystem573", MEMORY_CARD_SETTING_KEYS[slot], "");
    if (!path.empty())
      LoadMemoryCard(runtime, slot, path);
  }
}

// GunMania's factory initialization, done by the game itself with a Master Calendar attached (GL906 JAA program).
// The Master Calendar boot writes the sales-area record into the first 16 bytes of flash bank 0 (0x80032148,
// 0x8005f0dc, 0x800328a8), and with DIP switch 1 on and TEST held the game erases the checksum table at the end of
// bank 3 (0x800321c4) and stores the complement of every sum the FLASH ROM CHECK computes (0x80061a70). The
// distributed PC card dump does not match the table the set's flash holds, so the check fails until the table is
// regenerated for it. This repeats that procedure on the writable flash at power-on, when the check would fail and
// the flash and card hold exactly the set's data apart from the record and the table; anything else is left for the
// game to report.
namespace GunManiaFactory {

constexpr u32 BANK_SIZE = FlashMemory::BANK_SIZE;
// The check sums each bank from 0x20 to its end, in 16-bit arithmetic.
constexpr u32 SUM_START = 0x20;
// 0x16 words at the end of bank 3: card 2, card 1, the eight onboard chips and 31H's balancing word.
constexpr u32 TABLE_SIZE = 0x16 * 2;
constexpr u32 TABLE_OFFSET = 4 * BANK_SIZE - TABLE_SIZE;
constexpr u32 RECORD_SIZE = 16;
constexpr u32 ONBOARD_BANKS = 4;

[[nodiscard]] u16 SumLane(std::span<const u8> image, u32 bank, u32 lane)
{
  u32 sum = 0;
  for (u32 offset = bank * BANK_SIZE + SUM_START + lane; offset < (bank + 1) * BANK_SIZE; offset += 2)
    sum += image[offset];
  return static_cast<u16>(sum);
}

[[nodiscard]] u16 SumCard(std::span<const u8> card)
{
  u32 sum = 0;
  for (u32 bank = 0; bank < card.size() / BANK_SIZE; bank++)
  {
    for (u32 offset = bank * BANK_SIZE + SUM_START; offset < (bank + 1) * BANK_SIZE; offset++)
      sum += card[offset];
  }
  return static_cast<u16>(sum);
}

// The stored values are read backwards from the end of bank 3, low byte lane only, high byte first: card 2, card 1,
// then 27H, 31H, 27J, 31J, 27L, 31L, 27M, 31M (0x8005b370).
[[nodiscard]] u16 StoredValue(std::span<const u8> image, u32 index)
{
  const u32 offset = 4 * BANK_SIZE - 4 * (index + 1);
  return static_cast<u16>((image[offset + 2] << 8) | image[offset]);
}

[[nodiscard]] bool ChecksPass(std::span<const u8> image, std::span<const u8> card)
{
  if (static_cast<u16>(SumCard(card) + StoredValue(image, 0)) != 0xffff || StoredValue(image, 1) != 0xffff)
    return false;
  for (u32 index = 0; index < 2 * ONBOARD_BANKS; index++)
  {
    const u32 bank = (ONBOARD_BANKS - 1) - index / 2;
    const u32 lane = (index & 1) ? 0 : 1;
    if (static_cast<u16>(SumLane(image, bank, lane) + StoredValue(image, index + 2)) != 0xffff)
      return false;
  }
  return true;
}

// 0x80061a70 after the table has been erased: values are programmed downwards from the end of bank 3, each as high
// then low byte; 31H's slot is filled last, and the complement of its value follows the other chips so that writing
// the table leaves 31H's own sum as it was computed.
void RegenerateTable(std::vector<u8>& image, std::span<const u8> card)
{
  std::fill(image.begin() + TABLE_OFFSET, image.begin() + 4 * BANK_SIZE, UINT8_C(0xff));

  std::array<std::array<u16, 2>, ONBOARD_BANKS> sums;
  for (u32 bank = 0; bank < ONBOARD_BANKS; bank++)
    sums[bank] = {SumLane(image, bank, 0), SumLane(image, bank, 1)};
  u16& sum_31h = sums[3][0];

  u32 position = 4 * BANK_SIZE;
  const auto write_pair = [&](u16 value) {
    const u8 high = static_cast<u8>(value >> 8);
    const u8 low = static_cast<u8>(value);
    image[position -= 2] &= high;
    image[position -= 2] &= low;
    sum_31h = static_cast<u16>(sum_31h + high + low - 0x1fe);
  };

  write_pair(static_cast<u16>(~SumCard(card)));
  write_pair(static_cast<u16>(~0u)); // card slot 1 is empty: its sum stays 0
  for (s32 chip = 7; chip >= 0; chip--)
  {
    if (chip == 6)
    {
      position -= 4;
      continue;
    }
    write_pair(static_cast<u16>(~sums[chip >> 1][chip & 1]));
  }

  const u16 value_31h = static_cast<u16>(~static_cast<u16>(sum_31h - 0x1fe));
  image[position - 2] &= static_cast<u8>(~(value_31h >> 8));
  image[position - 4] &= static_cast<u8>(~value_31h);
  image[4 * BANK_SIZE - 0xe] &= static_cast<u8>(value_31h >> 8);
  image[4 * BANK_SIZE - 0x10] &= static_cast<u8>(value_31h);
}

// The record written by every Master Calendar boot: the set's sales-area entry with the complement of the sum of its
// first seven words at offset 0x0e.
[[nodiscard]] std::array<u8, RECORD_SIZE> MakeRecord(std::span<const u8> entry)
{
  std::array<u8, RECORD_SIZE> record;
  std::copy_n(entry.begin(), RECORD_SIZE, record.begin());
  u32 sum = 0;
  for (u32 i = 0; i < 14; i += 2)
    sum += static_cast<u32>(record[i] | (record[i + 1] << 8));
  record[14] = static_cast<u8>(~sum);
  record[15] = static_cast<u8>(~sum >> 8);
  return record;
}

enum class Outcome : u8
{
  AlreadyInitialized,
  Initialized,
  NotTheSet,
};

// 'flash_seed' and 'card_seed' are the set's own data; 'result' receives the initialized flash.
[[nodiscard]] Outcome Initialize(std::span<const u8> flash, std::span<const u8> flash_seed, std::span<const u8> card,
                                 std::span<const u8> card_seed, std::vector<u8>* result)
{
  if (flash.size() != 4 * BANK_SIZE || flash_seed.size() != flash.size() || card.empty() ||
      card.size() % BANK_SIZE != 0)
  {
    return Outcome::NotTheSet;
  }
  // Initialized flash holds the sales-area record and a table that passes; the record is not part of the sums.
  const std::array<u8, RECORD_SIZE> record = MakeRecord(flash_seed);
  if (std::equal(record.begin(), record.end(), flash.begin()) && ChecksPass(flash, card))
    return Outcome::AlreadyInitialized;

  // Only the distributed set: the card as loaded, the flash as loaded outside the record and the table, and a record
  // that is intact or erased by an interrupted update. The set's own record must be consistent.
  const bool record_known =
    std::equal(record.begin(), record.end(), flash.begin()) ||
    (std::equal(record.begin(), record.begin() + 8, flash.begin()) &&
     std::all_of(flash.begin() + 8, flash.begin() + RECORD_SIZE, [](u8 b) { return b == 0xff; }));
  if (!record_known || !std::equal(record.begin(), record.end(), flash_seed.begin()) ||
      !std::equal(flash.begin() + RECORD_SIZE, flash.begin() + TABLE_OFFSET, flash_seed.begin() + RECORD_SIZE) ||
      !std::equal(card.begin(), card.end(), card_seed.begin(), card_seed.end()))
  {
    return Outcome::NotTheSet;
  }

  result->assign(flash.begin(), flash.end());
  std::copy(record.begin(), record.end(), result->begin());
  RegenerateTable(*result, card);
  return ChecksPass(*result, card) ? Outcome::Initialized : Outcome::NotTheSet;
}

} // namespace GunManiaFactory

// GunMania asks the operator, at every boot, to set the bookkeeping timer until BOOKKEEPING > CLOCK SETUP has been
// committed once (the boot state machine at 0x800c5d6c tests the record's first word). This performs that commit
// (0x80049018) on the timekeeper image, keeping the record's clock offset and taking the date from the clock, so
// the operator step is not needed.
namespace GunManiaClockSetup {

// The boot compares the first 14 bytes of the timekeeper with the set's sales-area record (0x8005f188); a mismatch
// makes the game initialize the timekeeper itself.
constexpr u32 SALES_RECORD_COMPARE = 14;
// The bookkeeping record (RAM 0x801d08ec), its checksum (low byte first) and the clock registers.
constexpr u32 RECORD_OFFSET = 0x6c;
constexpr u32 RECORD_SIZE = 0x308;
constexpr u32 CHECKSUM_OFFSET = RECORD_OFFSET + 0x304;
constexpr u32 CLOCK_OFFSET_FIELD = RECORD_OFFSET + 0x0c;
constexpr u32 CLOCK_REGISTERS = 0x1ff8;
constexpr u32 IMAGE_SIZE = 0x2000;
constexpr u8 CLOCK_STOPPED = 0x80;

enum class Outcome
{
  AlreadySet,
  Set,
  NotApplicable,
};

// The game's broken-down time (0x8009e2a4 and 0x80047f2c): month from 0, four-digit year.
struct Date
{
  s32 sec;
  s32 min;
  s32 hour;
  s32 mday;
  s32 mon;
  s32 year;
  s32 wday;
};

[[nodiscard]] u32 ReadLE32(std::span<const u8> image, u32 offset)
{
  return image[offset] | (image[offset + 1] << 8) | (image[offset + 2] << 16) |
         (static_cast<u32>(image[offset + 3]) << 24);
}

// 0x8004840c
[[nodiscard]] s32 DaysInMonth(s32 mon, s32 year)
{
  static constexpr std::array<s32, 12> DAYS = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  const bool leap = (year % 400 == 0) || (year % 4 == 0 && year % 100 != 0);
  return DAYS[mon] + ((mon == 1 && leap) ? 1 : 0);
}

// 0x80047de4 (day number) and 0x80048338 (weekday) count from March, so January and February belong to the
// previous year.
[[nodiscard]] s32 DayCount(s32 mon, s32 mday, s32 year, s32 days_per_year, s32 month_factor)
{
  if (mon < 2)
  {
    year--;
    mon += 12;
  }
  return days_per_year * year + year / 4 - year / 100 + year / 400 + (month_factor * (mon + 1) + 8) / 5 + mday;
}

[[nodiscard]] s32 DayNumber(s32 mon, s32 mday, s32 year)
{
  return DayCount(mon, mday, year, 365, 153);
}

[[nodiscard]] s32 Weekday(s32 mon, s32 mday, s32 year)
{
  return DayCount(mon, mday, year, 1, 13) % 7;
}

[[nodiscard]] bool DecodeBCD(u8 value, s32 low, s32 high, s32* out)
{
  if ((value & 0x0f) > 9 || (value >> 4) > 9)
    return false;
  *out = (value >> 4) * 10 + (value & 0x0f);
  return *out >= low && *out <= high;
}

// 0x8009e2a4, with the year made four-digit as 0x80047f2c does.
[[nodiscard]] bool ReadClock(std::span<const u8> image, Date* date)
{
  const u8* reg = image.data() + CLOCK_REGISTERS;
  if ((reg[1] & CLOCK_STOPPED) != 0 || !DecodeBCD(reg[1], 0, 59, &date->sec) || !DecodeBCD(reg[2], 0, 59, &date->min) ||
      !DecodeBCD(reg[3], 0, 23, &date->hour) || !DecodeBCD(reg[5], 1, 31, &date->mday) ||
      !DecodeBCD(reg[6], 1, 12, &date->mon) || !DecodeBCD(reg[7], 0, 99, &date->year))
  {
    return false;
  }
  date->mon--;
  date->year += (date->year < 70 ? 100 : 0) + 1900;
  return date->mday <= DaysInMonth(date->mon, date->year);
}

// 0x80047f2c adds the record's clock offset; 0x80047ff4 carries it forward. A negative offset is never stored for this
// set, so it is not handled.
[[nodiscard]] bool AddSeconds(Date* date, s32 seconds)
{
  date->sec += seconds;
  if (date->sec >= 60)
  {
    s32 days = date->sec / 86400;
    date->sec %= 86400;
    date->hour += date->sec / 3600;
    date->sec %= 3600;
    date->min += date->sec / 60;
    date->sec %= 60;
    date->hour += date->min / 60;
    date->min %= 60;
    days += date->hour / 24;
    date->hour %= 24;
    for (; days > 0; days--)
    {
      if (++date->mday > DaysInMonth(date->mon, date->year))
      {
        date->mday = 1;
        if (++date->mon >= 12)
        {
          date->mon = 0;
          if (++date->year >= 2070)
            return false;
        }
      }
    }
  }
  date->wday = Weekday(date->mon, date->mday, date->year);
  return true;
}

// 0x8004f8c4: the complement of the sum of the record's bytes other than the checksum.
[[nodiscard]] u16 RecordChecksum(std::span<const u8> image)
{
  u32 sum = 0;
  for (u32 offset = RECORD_OFFSET; offset < RECORD_OFFSET + RECORD_SIZE; offset++)
    sum += image[offset];
  sum -= image[CHECKSUM_OFFSET] + image[CHECKSUM_OFFSET + 1];
  return static_cast<u16>(~sum);
}

// 'image' is the timekeeper as the game sees it (RAM and the current clock registers). Only the record is changed.
[[nodiscard]] Outcome Apply(std::span<const u8> image, std::span<const u8> sales_record, std::vector<u8>* result,
                            Date* set_date)
{
  if (image.size() != IMAGE_SIZE || sales_record.size() < SALES_RECORD_COMPARE ||
      !std::equal(sales_record.begin(), sales_record.begin() + SALES_RECORD_COMPARE, image.begin()) ||
      RecordChecksum(image) != (image[CHECKSUM_OFFSET] | (image[CHECKSUM_OFFSET + 1] << 8)))
  {
    return Outcome::NotApplicable;
  }
  if (ReadLE32(image, RECORD_OFFSET) != 0)
    return Outcome::AlreadySet;

  const u32 clock_offset = ReadLE32(image, CLOCK_OFFSET_FIELD);
  Date date;
  if (clock_offset >= 86400 || !ReadClock(image, &date) || !AddSeconds(&date, static_cast<s32>(clock_offset)))
    return Outcome::NotApplicable;

  result->assign(image.begin(), image.end());
  u8* record = result->data() + RECORD_OFFSET;
  const u32 day = static_cast<u32>(DayNumber(date.mon, date.mday, date.year));
  for (u32 i = 0; i < 4; i++)
    record[i] = static_cast<u8>(day >> (i * 8));
  record[4] = static_cast<u8>(date.hour);
  record[5] = static_cast<u8>(date.min);
  record[6] = static_cast<u8>(date.sec);
  record[7] = static_cast<u8>(date.wday);
  record[8] = static_cast<u8>(date.mon);
  record[9] = static_cast<u8>(date.mday);
  record[10] = static_cast<u8>(date.year);
  record[11] = static_cast<u8>(date.year >> 8);
  const u16 checksum = RecordChecksum(*result);
  (*result)[CHECKSUM_OFFSET] = static_cast<u8>(checksum);
  (*result)[CHECKSUM_OFFSET + 1] = static_cast<u8>(checksum >> 8);
  *set_date = date;
  return Outcome::Set;
}

} // namespace GunManiaClockSetup

static bool InitializeGunManiaFlash(RuntimeState& runtime)
{
  if (!runtime.pccard[1].has_value())
    return false;

  std::vector<u8> image;
  const std::span<const u8> flash = runtime.internal_flash.GetData();
  switch (GunManiaFactory::Initialize(flash, runtime.storage.internal_flash, runtime.pccard[1]->GetData(),
                                      runtime.storage.pccard2, &image))
  {
    case GunManiaFactory::Outcome::AlreadyInitialized:
      return true;

    case GunManiaFactory::Outcome::Initialized:
      INFO_LOG(
        "GunMania factory initialization: checksum table regenerated for the card ({} bytes changed).",
        std::inner_product(image.begin(), image.end(), flash.begin(), size_t{0}, std::plus<>(), std::not_equal_to<>()));
      runtime.internal_flash.Replace(std::move(image));
      return true;

    case GunManiaFactory::Outcome::NotTheSet:
      WARNING_LOG("GunMania flash or card differs from the set; factory initialization was not applied.");
      break;
  }
  return false;
}

// Runs at power-on and at every reset once the flash is known to be the set's (its header then holds the sales-area
// record the boot compares), so a record the game created during the previous boot is completed before the next.
static void InitializeGunManiaBookkeeping(RuntimeState& runtime)
{
  if (!runtime.gunmania_set)
    return;

  std::vector<u8> image(GunManiaClockSetup::IMAGE_SIZE);
  for (u32 address = 0; address < image.size(); address++)
    image[address] = runtime.timekeeper.Read(address);

  std::vector<u8> result;
  GunManiaClockSetup::Date date;
  if (GunManiaClockSetup::Apply(image, runtime.internal_flash.GetData(), &result, &date) !=
      GunManiaClockSetup::Outcome::Set)
  {
    return;
  }

  for (u32 address = 0; address < GunManiaClockSetup::CLOCK_REGISTERS; address++)
  {
    if (result[address] != image[address])
      runtime.timekeeper.Write(address, result[address]);
  }
  INFO_LOG("GunMania bookkeeping clock setup applied: {:04}-{:02}-{:02} {:02}:{:02}.", date.year, date.mon + 1,
           date.mday, date.hour, date.min);
}

// The board in the expansion window is selected by the set. Only the digital I/O board is modelled so far; for the
// others the window reads as open bus and ignores writes. The multisession unit is not in the window: it is a serial
// device.
static void InitializeExpansionBoards(RuntimeState& runtime)
{
  for (const SubBoardContent& board : runtime.peripherals.sub_boards)
  {
    if (board.board == SubBoard::MultiSessionUnit)
    {
      runtime.msu.emplace();
      const DiscImage& disc = runtime.peripherals.multisession_disc;
      if (disc.present && !disc.path.empty())
      {
        Error error;
        std::unique_ptr<CDImage> media = CDImage::Open(disc.path.c_str(), false, &error);
        if (media)
          runtime.msu->SetDisc(std::move(media));
        else
          WARNING_LOG("System 573 multisession disc '{}' cannot be opened: {}", disc.name, error.GetDescription());
      }
      else if (!runtime.peripherals.multisession_undumped_files.empty())
      {
        WARNING_LOG("System 573 multisession unit has no disc; opens of {} complete without it",
                    fmt::join(runtime.peripherals.multisession_undumped_files, ", "));
        runtime.msu->SetUndumpedDiscFiles(runtime.peripherals.multisession_undumped_files);
      }
      // NOTE: How the unit drives CTS and DSR is unknown; keep them asserted as on an open port.
      SIO::AttachDevice(&*runtime.msu);
      SIO::SetModemInputs(true, true);
      continue;
    }

    if (board.board == SubBoard::AnalogIO)
    {
      runtime.aio.emplace();
      continue;
    }

    if (board.board == SubBoard::FishingIO)
    {
      runtime.fishing.emplace();
      continue;
    }

    if (board.board == SubBoard::GunManiaIO)
    {
      runtime.gunmania.emplace().Initialize(runtime.storage.digital_board_id,
                                            static_cast<u64>(System::GetTicksPerSecond()));
      runtime.gunmania_set = InitializeGunManiaFlash(runtime);
      InitializeGunManiaBookkeeping(runtime);
      continue;
    }

    if (board.board == SubBoard::MartialBeatIO)
    {
      runtime.martial.emplace();
      SIO::AttachDevice(&*runtime.martial);
      SIO::SetModemInputs(true, true);
      continue;
    }

    if (board.board != SubBoard::DigitalIO)
      continue;

    // The board's DS2401 is the only content of its firmware archive.
    std::optional<DS2401Serial> identity;
    if (board.firmware_available && !board.firmware.empty())
    {
      DS2401Serial serial;
      if (board.firmware.front().data.size() == serial.size())
      {
        std::copy_n(board.firmware.front().data.begin(), serial.size(), serial.begin());
        identity = serial;
      }
    }

    runtime.dio.emplace().Initialize(identity, static_cast<u64>(System::GetTicksPerSecond()),
                                     runtime.peripherals.chart_timing_offset);
  }

  // Dance Dance Revolution cabinets carry a stage board per player on the I/O board's outputs.
  if (runtime.peripherals.input_profile == "ddr" && (runtime.aio.has_value() || runtime.dio.has_value()))
    runtime.stage.emplace();

  // Punch Mania cabinets read their pads through the cassette ADC; the pad motors hang on the analog I/O board.
  if (runtime.peripherals.input_profile == "pnchmn" && runtime.aio.has_value())
    runtime.punch.emplace(static_cast<u64>(System::GetTicksPerSecond()));
}

bool Initialize(const BIOS::Image& bios, const H8Response& h8_response, LoadedStorage&& storage,
                SetPeripherals&& peripherals, std::unique_ptr<CDImage> media, std::string_view persistence_directory,
                InsertedCassette inserted_cassette, StartupDevice startup_device, Error* error)
{
  Shutdown();

  if (bios.data.size() != BIOS::BIOS_SIZE)
  {
    Error::SetStringFmt(error, "Konami System 573 BIOS image is {} bytes; expected {}.", bios.data.size(),
                        static_cast<u32>(BIOS::BIOS_SIZE));
    return false;
  }

  s_runtime.emplace();
  s_runtime->storage = std::move(storage);
  s_runtime->inserted_cassette = (inserted_cassette == InsertedCassette::Install) ? CASSETTE_INSTALL : CASSETTE_GAME;
  s_runtime->startup_from_cdrom = (startup_device == StartupDevice::CDROM);
  if (!InitializeStorage(*s_runtime, persistence_directory, error))
  {
    s_runtime.reset();
    return false;
  }

  std::memcpy(Bus::g_bios, bios.data.data(), BIOS::BIOS_SIZE);

  s_runtime->base_io.SetH8Response(h8_response);
  s_runtime->peripherals = std::move(peripherals);
  s_runtime->cabinet_inputs = FindCabinetInputs(s_runtime->peripherals.input_profile);
  InitializeExpansionBoards(*s_runtime);
  ReleaseStorageSeeds(*s_runtime);
  InitializeJVS(*s_runtime);
  InitializeMemoryCards(*s_runtime);
  if (!s_runtime->peripherals.link_session.empty() && !s_runtime->msu.has_value() &&
      !s_runtime->link.emplace().Open(s_runtime->peripherals.link_session))
  {
    s_runtime->link.reset();
  }
  s_runtime->atapi.SetMedia(std::move(media));
  s_atapi_trace_count = 0;
  s_storage_trace_count = 0;
  s_timekeeper_trace_count = 0;
  s_security_latch_trace_count = 0;
  Reset();

  // Only the two-player DDR stage cabinets offer BT5 I/O. Those sets all have an I/O board, whose lamps it drives.
  if (s_runtime->peripherals.input_profile == "ddr" && (s_runtime->aio.has_value() || s_runtime->dio.has_value()))
  {
    if (const Arcade::Bemanitools::GameSettings io = Arcade::Bemanitools::GetGameSettings(); io.enabled)
    {
      Error io_error;
      if (!Arcade::Bemanitools::OpenDDR(io.library, io.poll_interval_ms, &io_error))
      {
        Error::SetStringFmt(error,
                            TRANSLATE_FS("KonamiSystem573",
                                         "Cabinet I/O is enabled for this game but could not be started.\n{}\n\nTo "
                                         "play without the cabinet, turn off Bemanitools 5 (BT5) I/O in the game's "
                                         "Controls settings."),
                            io_error.GetDescription());
        Shutdown();
        return false;
      }

      s_runtime->cabinet_io = true;
      s_runtime->cabinet_io_lights = io.lights;
      s_runtime->cabinet_io_standard_inputs = io.standard_inputs;
    }
  }

  INFO_LOG(
    "System 573 base runtime activated with BIOS/H8 response, storage and security cassette: "
    "internal_flash={} pccard1={} pccard2={} inserted_cassette={} ({}).",
    s_runtime->internal_flash.GetData().size(),
    s_runtime->pccard[0].has_value() ? s_runtime->pccard[0]->GetData().size() : 0,
    s_runtime->pccard[1].has_value() ? s_runtime->pccard[1]->GetData().size() : 0,
    s_runtime->inserted_cassette == CASSETTE_INSTALL ? "install" : "game",
    s_runtime->GetInsertedCassette().HasMemory() ? GetSecurityDeviceTypeName(s_runtime->GetInsertedCassette().GetType()) :
                                                   "empty");
  return true;
}

void Reset()
{
  if (!s_runtime.has_value())
    return;

  s_runtime->base_io.Reset();

  // System 573 cabinet inputs are electrically active-low. These are the
  // released levels; pressed controls clear their bits when the registers are
  // read. Zeroing them makes TEST, START, coins and JAMMA controls appear held.
  BaseIOInputs inputs{};
  inputs.status = UINT16_C(0x1007);        // DIP1/2/3 off, startup device=flash, network off.
  // DIP switch 1 (active low) selects maintenance functions, such as the checksum update in Master Calendar mode.
  if (Host::GetBoolSettingValue("ArcadeSystem573", "DIPSwitch1", false))
    inputs.status &= static_cast<u16>(~UINT16_C(0x0001));
  if (s_runtime->startup_from_cdrom)
    inputs.status |= BASE_IO_STATUS_STARTUP_CDROM;
  inputs.misc = UINT16_C(0x1300);          // Coin 1, Coin 2 and service inactive.
  inputs.jamma = UINT16_C(0xFFFF);         // P1/P2 directions, buttons and starts inactive.
  inputs.extra_player1 = UINT16_C(0x0F00); // P1 buttons 4/5/6 and TEST inactive.
  inputs.extra_player2 = UINT16_C(0x0F00); // P2 buttons 4/5/6 plus active-low spare inactive.

  // The card-detect lines read high when the slot is empty.
  if (!s_runtime->pccard[0].has_value())
    inputs.misc |= UINT16_C(0x0400);
  if (!s_runtime->pccard[1].has_value())
    inputs.misc |= UINT16_C(0x0800);
  s_runtime->base_io.SetInputs(inputs);

  s_runtime->internal_flash.Reset();
  for (std::optional<FlashMemory>& card : s_runtime->pccard)
  {
    if (card.has_value())
      card->Reset();
  }
  s_runtime->timekeeper.Reset();
  s_runtime->bank_control = 0;
  s_runtime->security_latch = 0;
  for (Cassette& cassette : s_runtime->cassettes)
    cassette.Reset();
  if (s_runtime->aio.has_value())
    s_runtime->aio->Reset();
  if (s_runtime->dio.has_value())
    s_runtime->dio->Reset();
  if (s_runtime->stage.has_value())
    s_runtime->stage->Reset();
  if (s_runtime->punch.has_value())
    s_runtime->punch->Reset(static_cast<u64>(System::GetGlobalTickCounter()));
  if (s_runtime->fishing.has_value())
    s_runtime->fishing->Reset(ArcadeInput::GetRotaryCounter(0));
  if (s_runtime->gunmania.has_value())
  {
    s_runtime->gunmania->Reset(static_cast<u64>(System::GetGlobalTickCounter()));
    InitializeGunManiaBookkeeping(*s_runtime);
  }
  s_runtime->pad_sample_tick = 0;
  s_runtime->lamp_latch = 0;
  s_runtime->punch_matrix = {};
  s_runtime->punch_matrix_shift = {};
  s_runtime->punch_matrix_count = 0;
  s_runtime->punch_matrix_bank = 0;
  s_runtime->output_values.fill(-1);
  s_runtime->pad_output_values.fill(-1);

  // The host outputs are published again once the game writes the latches; the cabinet stays dark until then.
  if (s_runtime->cabinet_io)
  {
    s_runtime->cabinet_io_outputs = {};
    Arcade::Bemanitools::SetDDROutputs({});
  }
  if (s_runtime->punch.has_value())
  {
    PublishPunchMatrix(*s_runtime);
    PublishPadPositions(*s_runtime);
  }
  if (s_runtime->msu.has_value())
    s_runtime->msu->Reset();
  if (s_runtime->link.has_value())
    s_runtime->link->Reset();
  if (s_runtime->martial.has_value())
    s_runtime->martial->Reset();
  s_runtime->jvs.Reset();
  s_runtime->input_sample_tick = 0;
  s_runtime->test_pressed = false;
  s_runtime->service_pressed = false;
  s_runtime->player_pressed = {};
  s_runtime->main_adc.Reset();
  s_runtime->atapi.Reset();
}

void Shutdown()
{
  if (s_runtime.has_value())
  {
    DMA::SetRequest(DMA::Channel::PIO, false);
    s_runtime->atapi.ClearIRQ();
    s_runtime->FlushStorage();

    // On-screen messages are not drawn once the game stops, so what could not be saved is reported in one dialog.
    std::vector<std::string> unsaved;
    s_runtime->SaveUnsavedStorage(&unsaved);
    for (u32 slot = 0; slot < JVSBus::MEMORY_CARD_SLOTS; slot++)
    {
      if (s_runtime->jvs.IsMemoryCardDirty(slot) && !s_runtime->StoreMemoryCard(slot))
      {
        s_runtime->SaveMemoryCardRecoveryCopy(slot);
        unsaved.push_back(RuntimeState::GetUnsavedMessage(s_runtime->memory_card_paths[slot],
                                                          s_runtime->memory_card_save_failures[slot]->recovery_path));
      }
    }
    if (!unsaved.empty())
      Host::ReportErrorAsync("Konami System 573", StringUtil::JoinString(unsaved.begin(), unsaved.end(), '\n'));

    // The multisession unit and the Martial Beat I/O are attached to SIO by this board; the cabinet link detaches
    // itself when it is destroyed.
    if (s_runtime->link.has_value() && s_runtime->peripherals.link_session == "punchmania2")
      s_runtime->link->Close();
    if (s_runtime->msu.has_value() || s_runtime->martial.has_value())
      SIO::AttachDevice(nullptr);

    if (s_runtime->cabinet_io)
      Arcade::Bemanitools::CloseDDR();
  }
  s_runtime.reset();
  const std::lock_guard lock(s_punch_matrix_mutex);
  s_punch_matrix_snapshot.reset();
}

bool IsActive()
{
  return s_runtime.has_value();
}

bool IsSecurityOneWireActive()
{
  return s_runtime.has_value() &&
         s_runtime->GetInsertedCassette().IsSerialTransactionActive(static_cast<u64>(System::GetGlobalTickCounter()));
}

static bool GameHasSubBoard(const Arcade::Database::GameDefinition& game, SubBoard board)
{
  const std::string* sub_boards = FindGameProperty(game, "subBoards");
  if (!sub_boards)
    return false;

  for (const std::string_view token : StringUtil::SplitString(*sub_boards, ',', true))
  {
    const SubBoardDescriptor* descriptor = FindSubBoard(token);
    if (descriptor && descriptor->board == board)
      return true;
  }
  return false;
}

bool GameHasMemoryCardReader(const Arcade::Database::GameDefinition& game)
{
  return GameHasSubBoard(game, SubBoard::MemoryCardReader);
}

bool GameSupportsChartTimingOffset(const Arcade::Database::GameDefinition& game)
{
  const std::string* input_profile = FindGameProperty(game, "inputProfile");
  if (!input_profile || !GameHasSubBoard(game, SubBoard::DigitalIO))
    return false;

  // DDR Solo counts per board: Bass Mix (GQ894) reads differences between counter values, so a shift has no effect.
  if (*input_profile == "ddrsolo")
    return game.board_code == "GC905" || game.board_code == "G*A33" || game.board_code == "G*A34";

  // Mambo A Go-Go ("mamboagg") is left out: it only creeps toward a counter that is behind.
  return *input_profile == "ddr" || *input_profile == "drmn" || *input_profile == "dmx" ||
         *input_profile == "gtrfrks" || *input_profile == "mrtlbeat";
}

bool HasMemoryCardReader()
{
  return s_runtime.has_value() && s_runtime->memory_card_reader;
}

std::optional<std::string> GetInsertedMemoryCard(u32 slot)
{
  if (!HasMemoryCardReader() || !s_runtime->jvs.HasMemoryCard(slot))
    return std::nullopt;
  return s_runtime->memory_card_paths[slot];
}

bool InsertMemoryCard(u32 slot, std::string_view path)
{
  if (!HasMemoryCardReader())
    return false;

  if (s_runtime->jvs.HasMemoryCard(slot))
  {
    Host::AddOSDMessage(fmt::format(TRANSLATE_FS("KonamiSystem573", "Eject the {} before inserting another card."),
                                    GetMemoryCardName(slot)),
                        Host::OSD_WARNING_DURATION);
    return false;
  }

  if (path.empty())
  {
    Host::AddOSDMessage(fmt::format(TRANSLATE_FS("KonamiSystem573", "No card file is selected for the {} in this "
                                                                    "game's Memory Cards settings."),
                                    GetMemoryCardName(slot)),
                        Host::OSD_WARNING_DURATION);
    return false;
  }

  return LoadMemoryCard(*s_runtime, slot, path);
}

bool EjectMemoryCard(u32 slot)
{
  if (!HasMemoryCardReader() || !s_runtime->jvs.HasMemoryCard(slot))
    return false;

  // The card's writes are stored first. A card that cannot be stored stays in its port, and its unsaved contents are
  // also written beside its file.
  if (!s_runtime->StoreMemoryCard(slot))
  {
    s_runtime->SaveMemoryCardRecoveryCopy(slot);
    const MemoryCardSaveFailure& failure = s_runtime->memory_card_save_failures[slot].value();
    const std::string saved_to =
      failure.recovery_path.empty() ?
        std::string(TRANSLATE_SV("KonamiSystem573", "The game's data could not be written to a recovery file either; "
                                                    "it is kept on the inserted card.")) :
        fmt::format(TRANSLATE_FS("KonamiSystem573", "The game's data was written to {}."),
                    Path::GetFileName(failure.recovery_path));
    const std::string_view next_step =
      failure.changed_externally ?
        TRANSLATE_SV("KonamiSystem573", "Restore the file, or use Replace File on the game's Memory Cards page, then "
                                        "eject again.") :
        TRANSLATE_SV("KonamiSystem573", "Fix the problem, then eject again.");
    Host::AddOSDMessage(fmt::format(TRANSLATE_FS("KonamiSystem573", "The {} stays inserted because it could not be "
                                                                    "saved: {}. {} {}"),
                                    GetMemoryCardName(slot), failure.reason, saved_to, next_step),
                        Host::OSD_ERROR_DURATION);
    return false;
  }

  INFO_LOG("Memory card {} ejected: '{}'", slot + 1, s_runtime->memory_card_paths[slot]);
  s_runtime->jvs.SetMemoryCard(slot, {});
  s_runtime->memory_card_paths[slot].clear();
  s_runtime->memory_card_files[slot] = {};
  s_runtime->memory_card_failed_write_count[slot].reset();
  s_runtime->memory_card_recovery_write_count[slot].reset();
  s_runtime->memory_card_save_failures[slot].reset();
  Host::AddOSDMessage(fmt::format(TRANSLATE_FS("KonamiSystem573", "{} ejected."), GetMemoryCardName(slot)),
                      Host::OSD_INFO_DURATION);
  return true;
}

void ToggleMemoryCard(u32 slot)
{
  if (!HasMemoryCardReader())
    return;

  if (s_runtime->jvs.HasMemoryCard(slot))
    EjectMemoryCard(slot);
  else
    InsertMemoryCard(slot, Host::GetStringSettingValue("ArcadeSystem573", MEMORY_CARD_SETTING_KEYS[slot], ""));
}

std::optional<MemoryCardSaveFailure> GetMemoryCardSaveFailure(u32 slot)
{
  if (!HasMemoryCardReader() || !s_runtime->jvs.HasMemoryCard(slot))
    return std::nullopt;
  return s_runtime->memory_card_save_failures[slot];
}

bool ReplaceMemoryCardFile(u32 slot, Error* error)
{
  if (!HasMemoryCardReader() || !s_runtime->jvs.HasMemoryCard(slot) ||
      !s_runtime->memory_card_save_failures[slot].has_value() ||
      !s_runtime->memory_card_save_failures[slot]->changed_externally)
  {
    Error::SetStringView(error, TRANSLATE_SV("KonamiSystem573", "The card file was not changed by another program."));
    return false;
  }

  // The other program's file is kept before it is overwritten. A file that is gone has nothing to keep.
  const std::string& path = s_runtime->memory_card_paths[slot];
  const std::string_view base = Path::StripExtension(path);
  std::string kept_path;
  if (FileSystem::FileExists(path.c_str()))
  {
    kept_path = fmt::format("{}.external.mcd", base);
    for (u32 n = 2; FileSystem::FileExists(kept_path.c_str()); n++)
      kept_path = fmt::format("{}.external-{}.mcd", base, n);
    if (!FileSystem::CopyFilePath(path.c_str(), kept_path.c_str(), false))
    {
      Error::SetStringFmt(error, TRANSLATE_FS("KonamiSystem573", "The other program's file could not be kept as {}."),
                          Path::GetFileName(kept_path));
      return false;
    }
  }

  const std::span<const u8> image = s_runtime->jvs.GetMemoryCardData(slot);
  if (!SavePersistentImage(path, image, error))
    return false;

  INFO_LOG("Memory card {} file '{}' replaced; the other program's file was kept as '{}'", slot + 1, path, kept_path);
  s_runtime->jvs.ClearMemoryCardDirty(slot);
  s_runtime->memory_card_files[slot].RecordDiskContents(image);
  s_runtime->memory_card_failed_write_count[slot].reset();
  s_runtime->memory_card_save_failures[slot].reset();
  Host::AddOSDMessage(
    kept_path.empty() ?
      fmt::format(TRANSLATE_FS("KonamiSystem573", "The {} was saved to {}."), GetMemoryCardName(slot),
                  Path::GetFileName(path)) :
      fmt::format(TRANSLATE_FS("KonamiSystem573", "The {} was saved to {}. The other program's file was kept as {}."),
                  GetMemoryCardName(slot), Path::GetFileName(path), Path::GetFileName(kept_path)),
    Host::OSD_INFO_DURATION);
  return true;
}

std::string GetMemoryCardName(std::string_view nvram_id)
{
  for (u32 slot = 0; slot < JVSBus::MEMORY_CARD_SLOTS; slot++)
  {
    if (nvram_id == MEMORY_CARD_IDS[slot])
      return GetMemoryCardName(slot);
  }
  return {};
}

bool CreateBlankMemoryCard(std::string_view path, Error* error)
{
  // Formatting the file of an inserted card would replace the game's data under it.
  if (HasMemoryCardReader())
  {
    const std::string resolved = ResolveMemoryCardPath(path);
    for (u32 slot = 0; slot < JVSBus::MEMORY_CARD_SLOTS; slot++)
    {
      if (s_runtime->jvs.HasMemoryCard(slot) && IsSameMemoryCardFile(resolved, s_runtime->memory_card_paths[slot]))
      {
        Error::SetStringFmt(error, TRANSLATE_FS("KonamiSystem573", "{} is inserted as the {}. Eject it first."),
                            Path::GetFileName(resolved), GetMemoryCardName(slot));
        return false;
      }
    }
  }

  std::vector<u8> image(JVSBus::MEMORY_CARD_SIZE);
  FormatMemoryCardImage(image);
  return SavePersistentImage(path, image, error);
}

std::optional<PunchMatrixPixels> GetPunchMatrixSnapshot()
{
  const std::lock_guard lock(s_punch_matrix_mutex);
  return s_punch_matrix_snapshot;
}

void ProcessFrame()
{
  if (!s_runtime.has_value())
    return;

  if (s_runtime->punch.has_value())
    PublishPunchMatrix(*s_runtime);
  if (s_runtime->link.has_value())
    s_runtime->link->ProcessFrame();
  if (s_runtime->martial.has_value())
    s_runtime->martial->ProcessFrame();
}

void MixCDAudioFrame(s16 left, s16 right, s32* output_left, s32* output_right)
{
  if (!s_runtime.has_value())
  {
    *output_left = 0;
    *output_right = 0;
    return;
  }

  s_runtime->atapi.cdda.MixFrame(left, right, output_left, output_right);
}

void GenerateAudioFrame(s32* left, s32* right)
{
  if (!s_runtime.has_value() || !s_runtime->dio.has_value())
  {
    *left = 0;
    *right = 0;
    return;
  }

  s_runtime->dio->GenerateAudioFrame(left, right, System::GetGlobalTickCounter());
}

void ApplyAmplifierEnable(s32* left, s32* right)
{
  // The sources keep running (CD audio, the decoder and its play counter) while the amplifier is off. The digital I/O
  // board receives the SPU over the main board's DIGITAL-AUDIO connector, after which ~AMP-MUTE has no effect.
  if (s_runtime.has_value() && !s_runtime->dio.has_value() && !s_runtime->base_io.IsAmplifierEnabled())
  {
    *left = 0;
    *right = 0;
  }

  // NOTE: The cabinet wiring is undocumented. Anime Champ initialises its sound driver in mono mode, which pans every
  // voice fully left, so a cabinet built for it must feed both speakers from the left output.
  if (s_runtime.has_value() && s_runtime->peripherals.left_mono_speakers)
    *right = *left;
}

[[nodiscard]] static u32 ReadExpansionWindow(u32 width, u32 byte_offset)
{
  if (s_runtime->gunmania.has_value())
  {
    if (byte_offset >= GunManiaIOBoard::WINDOW_SIZE || width > (GunManiaIOBoard::WINDOW_SIZE - byte_offset) ||
        (width == 2 && (byte_offset & 1) != 0) || (width == 4 && (byte_offset & 3) != 0))
    {
      return UINT32_C(0xFFFFFFFF);
    }

    GunManiaIOBoard& board = *s_runtime->gunmania;
    const u64 now = static_cast<u64>(System::GetGlobalTickCounter());
    const u32 low = board.ReadRegister(byte_offset & ~UINT32_C(1), now);
    if (width == 1)
      return (low >> ((byte_offset & 1) * 8)) & 0xff;
    if (width == 2)
      return low;
    return low | (static_cast<u32>(board.ReadRegister(byte_offset + 2, now)) << 16);
  }

  if (s_runtime->fishing.has_value())
  {
    if (byte_offset >= FishingIOBoard::WINDOW_SIZE || width > (FishingIOBoard::WINDOW_SIZE - byte_offset))
      return UINT32_C(0xFFFFFFFF);

    const FishingIOBoard& board = *s_runtime->fishing;
    const u32 position = ArcadeInput::GetRotaryCounter(0);
    const bool reel_button = ArcadeInput::IsDigitalPressed(0, "Button7");
    switch (width)
    {
      case 1:
        return (board.ReadRegister(byte_offset & ~UINT32_C(1), position, reel_button) >> ((byte_offset & 1) * 8)) &
               0xff;

      case 2:
        return (byte_offset & 1) ? UINT32_C(0xFFFFFFFF) : board.ReadRegister(byte_offset, position, reel_button);

      default:
        if ((byte_offset & 3) != 0)
          return UINT32_C(0xFFFFFFFF);
        return board.ReadRegister(byte_offset, position, reel_button) |
               (static_cast<u32>(board.ReadRegister(byte_offset + 2, position, reel_button)) << 16);
    }
  }

  if (s_runtime->aio.has_value())
    return (byte_offset < AnalogIOBoard::WINDOW_SIZE) ? 0 : UINT32_C(0xFFFFFFFF);

  if (!s_runtime->dio.has_value() || byte_offset >= DigitalIOBoard::WINDOW_SIZE ||
      width > (DigitalIOBoard::WINDOW_SIZE - byte_offset))
  {
    return UINT32_C(0xFFFFFFFF);
  }

  DigitalIOBoard& board = *s_runtime->dio;
  const u64 now = static_cast<u64>(System::GetGlobalTickCounter());
  switch (width)
  {
    case 1:
      return (board.ReadRegister(byte_offset & ~UINT32_C(1), now) >> ((byte_offset & 1) * 8)) & 0xff;

    case 2:
      return (byte_offset & 1) ? UINT32_C(0xFFFFFFFF) : board.ReadRegister(byte_offset, now);

    default:
      if ((byte_offset & 3) != 0)
        return UINT32_C(0xFFFFFFFF);
      return board.ReadRegister(byte_offset, now) | (static_cast<u32>(board.ReadRegister(byte_offset + 2, now)) << 16);
  }
}

// Publishes the cabinet outputs whose state changed.
static void PublishCabinetOutputs(RuntimeState& runtime)
{
  if (!runtime.cabinet_inputs)
    return;

  const std::span<const OutputLine> outputs = runtime.cabinet_inputs->outputs;
  for (u32 index = 0; index < outputs.size() && index < MAX_CABINET_OUTPUTS; index++)
  {
    const OutputLine& output = outputs[index];
    bool level;
    if (output.source == OutputSource::LampLatch)
      level = ((runtime.lamp_latch >> output.line) & 1) != 0;
    else if (runtime.aio.has_value())
      level = runtime.aio->GetOutputLine(output.line);
    else if (runtime.dio.has_value())
      level = runtime.dio->GetOutputLine(output.line);
    else
      continue;

    const s8 value = static_cast<s8>(level != output.inverted);
    if (runtime.output_values[index] == value)
      continue;

    runtime.output_values[index] = value;
    Arcade::Output::SetValue(output.name, value, "Konami System 573");
  }
}

// Queues the DDR lamps for the cabinet I/O library when they change.
static void UpdateCabinetIOOutputs(RuntimeState& runtime)
{
  if (!runtime.cabinet_io)
    return;

  Arcade::Bemanitools::DDROutputs outputs;
  if (runtime.cabinet_io_lights && (runtime.aio.has_value() || runtime.dio.has_value()))
  {
    const auto lit = [&](u32 line) {
      return !(runtime.aio.has_value() ? runtime.aio->GetOutputLine(line) : runtime.dio->GetOutputLine(line));
    };
    for (const CabinetIOLight& light : DDR_CABINET_IO_LIGHTS)
    {
      if (lit(light.line))
      {
        outputs.extio_lights |= light.extio;
        outputs.p3io_lights |= light.p3io;
      }
    }
    if (lit(runtime.aio.has_value() ? DDR_NEON_LINE_ANALOG : DDR_NEON_LINE_DIGITAL))
      outputs.extio_lights |= Arcade::Bemanitools::DDRLight::EXTIO_NEONS;
  }

  if (outputs == runtime.cabinet_io_outputs)
    return;

  runtime.cabinet_io_outputs = outputs;
  Arcade::Bemanitools::SetDDROutputs(outputs);
}

// Passes the I/O board output lines to the cabinet devices on them. The first stage board is on lines 4 (data) and 7
// (clock), the second on 12 and 15.
static void UpdateOutputDevices(RuntimeState& runtime)
{
  const auto line = [&](u32 index) {
    return runtime.aio.has_value() ? runtime.aio->GetOutputLine(index) : runtime.dio->GetOutputLine(index);
  };

  if (runtime.stage.has_value())
  {
    runtime.stage->SetLines(0, line(4), line(7));
    runtime.stage->SetLines(1, line(12), line(15));
  }

  if (runtime.punch.has_value())
  {
    const u64 now = static_cast<u64>(System::GetGlobalTickCounter());
    for (u32 pad = 0; pad < PunchPads::NUM_PADS; pad++)
    {
      const PadMotorLines& motor = PUNCH_PAD_MOTOR_LINES[pad];
      runtime.punch->SetMotor(pad, static_cast<s32>(line(motor.out)) - static_cast<s32>(line(motor.in)), now);
    }
    PublishPadPositions(runtime);
  }

  PublishCabinetOutputs(runtime);
  UpdateCabinetIOOutputs(runtime);
}

static bool WriteExpansionWindow(u32 width, u32 byte_offset, u32 value)
{
  if (s_runtime->gunmania.has_value())
  {
    if (byte_offset >= GunManiaIOBoard::WINDOW_SIZE || width > (GunManiaIOBoard::WINDOW_SIZE - byte_offset) ||
        width == 1 || (byte_offset & (width - 1)) != 0)
    {
      return false;
    }

    const u64 now = static_cast<u64>(System::GetGlobalTickCounter());
    s_runtime->gunmania->WriteRegister(byte_offset, static_cast<u16>(value), now);
    if (width == 4)
      s_runtime->gunmania->WriteRegister(byte_offset + 2, static_cast<u16>(value >> 16), now);
    return true;
  }

  // The fishing board's registers also take byte writes: the game clears the reel count with one.
  if (s_runtime->fishing.has_value())
  {
    if (byte_offset >= FishingIOBoard::WINDOW_SIZE || width > (FishingIOBoard::WINDOW_SIZE - byte_offset) ||
        (width == 2 && (byte_offset & 1) != 0) || (width == 4 && (byte_offset & 3) != 0))
    {
      return false;
    }

    FishingIOBoard& board = *s_runtime->fishing;
    const u8 motor = board.GetMotor();
    const u8 brake = board.GetBrake();
    const u32 position = ArcadeInput::GetRotaryCounter(0);
    const u32 register_offset = byte_offset & ~UINT32_C(1);
    board.WriteRegister(register_offset, static_cast<u16>(value << ((byte_offset & 1) * 8)), position);
    if (width == 4)
      board.WriteRegister(byte_offset + 2, static_cast<u16>(value >> 16), position);
    if (board.GetMotor() != motor)
      Arcade::Output::SetValue("motor", board.GetMotor(), "Konami System 573");
    if (board.GetBrake() != brake)
      Arcade::Output::SetValue("brake", board.GetBrake(), "Konami System 573");
    return true;
  }

  if ((byte_offset & 1) != 0 || width == 1)
    return false;

  if (s_runtime->aio.has_value())
  {
    if (byte_offset >= AnalogIOBoard::WINDOW_SIZE)
      return false;

    s_runtime->aio->WriteRegister(byte_offset, static_cast<u16>(value));
    if (width == 4)
      s_runtime->aio->WriteRegister(byte_offset + 2, static_cast<u16>(value >> 16));
    UpdateOutputDevices(*s_runtime);
    return true;
  }

  if (!s_runtime->dio.has_value() || byte_offset >= DigitalIOBoard::WINDOW_SIZE ||
      width > (DigitalIOBoard::WINDOW_SIZE - byte_offset))
  {
    return false;
  }

  DigitalIOBoard& board = *s_runtime->dio;
  const u64 now = static_cast<u64>(System::GetGlobalTickCounter());
  board.WriteRegister(byte_offset, static_cast<u16>(value), now);
  if (width == 4)
    board.WriteRegister(byte_offset + 2, static_cast<u16>(value >> 16), now);
  UpdateOutputDevices(*s_runtime);
  return true;
}

u32 ReadEXP1(u32 width, u32 offset)
{
  if (!s_runtime.has_value() || !IsValidBusWidth(width))
    return UINT32_C(0xFFFFFFFF);

  const EXP1Target target = DecodeEXP1Offset(offset);
  switch (target)
  {
    case EXP1Target::Flash:
      return ReadStorageWindow(width, offset - FLASH_WINDOW_OFFSET);

    case EXP1Target::BaseIO:
      return ReadBaseIO(width, offset - BASE_IO_OFFSET);

    case EXP1Target::BankControl:
      return ReadBankControl(width, offset - BANK_CONTROL_OFFSET);

    case EXP1Target::ATAPICommand:
    {
      const u32 byte_offset = offset - ATAPI_COMMAND_OFFSET;
      const u32 value = s_runtime->atapi.ReadCS0(width, byte_offset);
      if (s_atapi_trace_count < ATAPI_TRACE_LIMIT)
      {
        DEV_LOG("[S573ATAPI] #{} R CS0 addr=0x{:08X} reg=0x{:02X} width={} -> 0x{:08X}", s_atapi_trace_count,
                UINT32_C(0x1F000000) + offset, byte_offset, width, value);
      }
      s_atapi_trace_count++;
      return value;
    }

    case EXP1Target::ATAPIControl:
    {
      const u32 byte_offset = offset - ATAPI_CONTROL_OFFSET;
      const u32 value = s_runtime->atapi.ReadCS1(width, byte_offset);
      if (s_atapi_trace_count < ATAPI_TRACE_LIMIT)
      {
        DEV_LOG("[S573ATAPI] #{} R CS1 addr=0x{:08X} reg=0x{:02X} width={} -> 0x{:08X}", s_atapi_trace_count,
                UINT32_C(0x1F000000) + offset, byte_offset, width, value);
      }
      s_atapi_trace_count++;
      return value;
    }

    case EXP1Target::ATAPIReset:
      if (s_atapi_trace_count < ATAPI_TRACE_LIMIT)
      {
        WARNING_LOG("[S573ATAPI] #{} R RESET addr=0x{:08X} reg=0x{:02X} width={} -> OPEN_BUS",
                    s_atapi_trace_count, UINT32_C(0x1F000000) + offset, offset - ATAPI_RESET_OFFSET, width);
      }
      s_atapi_trace_count++;
      return UINT32_C(0xFFFFFFFF);

    case EXP1Target::Timekeeper:
      return ReadTimekeeper(width, offset - TIMEKEEPER_OFFSET);

    case EXP1Target::SecurityLatch:
      return ReadSecurityLatch(width, offset - SECURITY_LATCH_OFFSET);

    case EXP1Target::Expansion:
      return ReadExpansionWindow(width, offset - EXPANSION_OFFSET);

    default:
      // Remaining System 573 windows belong to later individually tested
      // devices and read as open bus until those devices are installed.
      return UINT32_C(0xFFFFFFFF);
  }
}

bool WriteEXP1(u32 width, u32 offset, u32 value)
{
  if (!s_runtime.has_value() || !IsValidBusWidth(width))
    return false;

  const EXP1Target target = DecodeEXP1Offset(offset);
  switch (target)
  {
    case EXP1Target::Flash:
      return WriteStorageWindow(width, offset - FLASH_WINDOW_OFFSET, value);

    case EXP1Target::BaseIO:
      return WriteBaseIO(width, offset - BASE_IO_OFFSET, value);

    case EXP1Target::BankControl:
      return WriteBankControl(width, offset - BANK_CONTROL_OFFSET, value);

    case EXP1Target::ATAPICommand:
    {
      const u32 byte_offset = offset - ATAPI_COMMAND_OFFSET;
      const bool handled = s_runtime->atapi.WriteCS0(width, byte_offset, value);
      if (s_atapi_trace_count < ATAPI_TRACE_LIMIT)
      {
        DEV_LOG("[S573ATAPI] #{} W CS0 addr=0x{:08X} reg=0x{:02X} width={} value=0x{:08X} -> {}", s_atapi_trace_count,
                UINT32_C(0x1F000000) + offset, byte_offset, width, value, handled ? "LATCHED" : "UNIMPLEMENTED");
      }
      s_atapi_trace_count++;
      return handled;
    }

    case EXP1Target::ATAPIControl:
    {
      const u32 byte_offset = offset - ATAPI_CONTROL_OFFSET;
      const bool handled = s_runtime->atapi.WriteCS1(width, byte_offset, value);
      if (s_atapi_trace_count < ATAPI_TRACE_LIMIT)
      {
        DEV_LOG("[S573ATAPI] #{} W CS1 addr=0x{:08X} reg=0x{:02X} width={} value=0x{:08X} -> {}", s_atapi_trace_count,
                UINT32_C(0x1F000000) + offset, byte_offset, width, value, handled ? "LATCHED" : "UNIMPLEMENTED");
      }
      s_atapi_trace_count++;
      return handled;
    }

    case EXP1Target::ATAPIReset:
    {
      if (width != 2 || offset != ATAPI_RESET_OFFSET)
      {
        if (s_atapi_trace_count < ATAPI_TRACE_LIMIT)
        {
          WARNING_LOG("[S573ATAPI] #{} W RESET addr=0x{:08X} reg=0x{:02X} width={} value=0x{:08X} -> UNIMPLEMENTED",
                      s_atapi_trace_count, UINT32_C(0x1F000000) + offset, offset - ATAPI_RESET_OFFSET, width, value);
        }
        s_atapi_trace_count++;
        return false;
      }

      const bool asserted = (value & UINT32_C(1)) == 0;
      s_runtime->atapi.SetDedicatedReset(asserted);
      if (s_atapi_trace_count < ATAPI_TRACE_LIMIT)
      {
        DEV_LOG("[S573ATAPI] #{} W RESET addr=0x{:08X} width={} value=0x{:08X} -> {} status=0x{:02X}",
                s_atapi_trace_count, UINT32_C(0x1F000000) + offset, width, value, asserted ? "ASSERT" : "RELEASE",
                s_runtime->atapi.status);
      }
      s_atapi_trace_count++;
      return true;
    }

    case EXP1Target::Timekeeper:
      return WriteTimekeeper(width, offset - TIMEKEEPER_OFFSET, value);

    case EXP1Target::SecurityLatch:
      return WriteSecurityLatch(width, offset - SECURITY_LATCH_OFFSET, value);

    case EXP1Target::JVSReadyClear:
      // The game writes here after reading each word of a reply; the read has already taken the word.
      return true;

    case EXP1Target::JVSData:
      if (width != 2)
        return false;

      s_runtime->jvs.WriteWord(static_cast<u16>(value));
      if (s_runtime->jvs.IsMemoryCardDirty(0) || s_runtime->jvs.IsMemoryCardDirty(1))
        s_runtime->NotifyStorageWrite();
      return true;

    case EXP1Target::Expansion:
      return WriteExpansionWindow(width, offset - EXPANSION_OFFSET, value);

    case EXP1Target::DigitalOutput:
      // The main board's lamp latch: the low 8 bits drive cabinet lamps.
      if (s_runtime->punch.has_value())
        WritePunchMatrix(*s_runtime, static_cast<u8>(value));
      s_runtime->lamp_latch = static_cast<u8>(value);
      PublishCabinetOutputs(*s_runtime);
      return true;

    case EXP1Target::Watchdog:
      // Writes refresh the watchdog, whose timeout is not modelled.
      return true;

    default:
      return false;
  }
}

void GetNVRAMComponents(std::vector<Arcade::SaveState::NVRAMComponent>* components)
{
  if (!s_runtime.has_value())
    return;

  const RuntimeState& r = *s_runtime;
  components->push_back({"flash", r.internal_flash.GetData(), &r.flash_file});
  static constexpr std::array<std::string_view, PCCARD_SLOT_COUNT> PCCARD_IDS = {"pccard1", "pccard2"};
  for (u32 slot = 0; slot < PCCARD_SLOT_COUNT; slot++)
  {
    if (r.pccard[slot].has_value())
      components->push_back({PCCARD_IDS[slot], r.pccard[slot]->GetData(), &r.pccard_files[slot]});
  }
  components->push_back({"m48t58", r.timekeeper.GetNVRAM(), &r.timekeeper_file});
  static constexpr std::array<std::string_view, CASSETTE_SLOT_COUNT> CASSETTE_IDS = {"cassette_game",
                                                                                     "cassette_install"};
  for (u32 slot = 0; slot < CASSETTE_SLOT_COUNT; slot++)
  {
    if (!r.cassette_paths[slot].empty() && r.cassettes[slot].HasMemory())
      components->push_back({CASSETTE_IDS[slot], r.cassettes[slot].GetImage(), &r.cassette_files[slot]});
  }
  for (u32 slot = 0; slot < JVSBus::MEMORY_CARD_SLOTS; slot++)
  {
    if (r.jvs.HasMemoryCard(slot))
      components->push_back({MEMORY_CARD_IDS[slot], r.jvs.GetMemoryCardData(slot), &r.memory_card_files[slot]});
  }
}

void SetInstallSession(bool installing)
{
  if (s_runtime.has_value())
    s_runtime->install_session = installing;
}

bool CanLoadState(Error* error)
{
  if (!s_runtime.has_value())
    return false;

  const RuntimeState& r = *s_runtime;
  if (r.install_session)
  {
    Error::SetStringView(error, TRANSLATE_SV("System", "Save states are not available while the game is being "
                                                       "installed. Once the installation has finished, start the game "
                                                       "again to save or load."));
    return false;
  }
  if (r.link.has_value())
  {
    Error::SetStringView(error, TRANSLATE_SV("System", "Save states are not available while System Link is enabled "
                                                       "for this game. Turn System Link off in the game's properties "
                                                       "to save or load."));
    return false;
  }
  if (r.msu.has_value())
  {
    Error::SetStringView(error, TRANSLATE_SV("System", "Save states are not available for games that use the "
                                                       "multisession unit."));
    return false;
  }
  return true;
}

bool IsSaveReadinessPending(std::string* message)
{
  if (!s_runtime.has_value() || !CanLoadState(nullptr))
    return false;

  const RuntimeState& r = *s_runtime;
  bool busy = !r.internal_flash.IsIdle();
  for (const std::optional<FlashMemory>& card : r.pccard)
    busy |= (card.has_value() && !card->IsIdle());
  if (!busy)
    return false;

  *message = TRANSLATE_STR("System", "The game is writing to its flash memory. The state will be saved as soon as "
                                     "it finishes.");
  return true;
}

bool CanSaveState(Error* error)
{
  if (!CanLoadState(error))
    return false;

  std::string message;
  if (IsSaveReadinessPending(&message))
  {
    Error::SetStringView(error, message);
    return false;
  }
  return true;
}

size_t GetExtraStateSize()
{
  if (!s_runtime.has_value())
    return 0;

  // The digital I/O board's DRAM and configuration upload, plus room for the other devices and buffers.
  size_t size = 1u << 20;
  if (s_runtime->dio.has_value())
    size += 2 * DigitalIOBoard::RAM_SIZE;
  return size;
}

bool DoState(StateWrapper& sw)
{
  if (!s_runtime.has_value())
    return false;

  RuntimeState& r = *s_runtime;
  u32 inserted_cassette = r.inserted_cassette;
  bool startup_from_cdrom = r.startup_from_cdrom;
  sw.Do(&inserted_cassette);
  sw.Do(&startup_from_cdrom);
  if (sw.HasError() || inserted_cassette != r.inserted_cassette || startup_from_cdrom != r.startup_from_cdrom)
    return false;

  sw.Do(&r.bank_control);
  sw.Do(&r.security_latch);
  sw.Do(&r.pad_sample_tick);
  sw.Do(&r.lamp_latch);
  sw.Do(&r.input_sample_tick);
  bool flush_active = r.flush_event->IsActive();
  sw.Do(&flush_active);
  if (sw.HasError())
    return false;

  if (!sw.DoMarker("S573BaseIO") || !r.base_io.DoState(sw) || !r.main_adc.DoState(sw))
    return false;
  if (!sw.DoMarker("S573Storage") || !r.timekeeper.DoState(sw) || !r.internal_flash.DoState(sw))
    return false;
  for (std::optional<FlashMemory>& card : r.pccard)
  {
    bool present = card.has_value();
    sw.Do(&present);
    if (sw.HasError() || present != card.has_value() || (present && !card->DoState(sw)))
      return false;
  }
  if (!sw.DoMarker("S573Cassettes"))
    return false;
  for (Cassette& cassette : r.cassettes)
  {
    if (!cassette.DoState(sw))
      return false;
  }
  if (!sw.DoMarker("S573ATAPI") || !r.atapi.DoState(sw))
    return false;

  // Boards fitted to the set. Each one's presence comes from the set and must match.
  const auto do_board = [&sw](auto& board, const char* marker) {
    bool present = board.has_value();
    sw.Do(&present);
    if (sw.HasError() || present != board.has_value())
      return false;
    return !present || (sw.DoMarker(marker) && board->DoState(sw));
  };
  if (!do_board(r.aio, "S573AnalogIO") || !do_board(r.dio, "S573DigitalIO") || !do_board(r.stage, "S573Stage") ||
      !do_board(r.punch, "S573Punch") || !do_board(r.fishing, "S573Fishing") || !do_board(r.martial, "S573Martial"))
  {
    return false;
  }

  // The GunMania board's presence is fixed by the set, so its section needs no flag of its own.
  if (r.gunmania.has_value() && (!sw.DoMarker("S573GunMania") || !r.gunmania->DoState(sw)))
    return false;

  if (r.punch.has_value())
  {
    if (sw.GetVersion() >= 77)
    {
      if (!sw.DoMarker("S573PunchMatrix"))
        return false;
      for (PunchMatrixPixels& bank : r.punch_matrix)
        sw.DoArray(bank.data(), bank.size());
      sw.DoArray(r.punch_matrix_shift.data(), r.punch_matrix_shift.size());
      sw.Do(&r.punch_matrix_count);
      sw.Do(&r.punch_matrix_bank);
      if (sw.HasError() || r.punch_matrix_bank >= 2 || r.punch_matrix_count > 65)
        return false;
    }
    else if (sw.IsReading())
    {
      r.punch_matrix = {};
      r.punch_matrix_shift = {};
      r.punch_matrix_count = 0;
      r.punch_matrix_bank = 0;
    }
  }

  if (!sw.DoMarker("S573JVS") || !r.jvs.DoState(sw))
    return false;
  if (!sw.DoMarker("S573SIOLine") || !SIO::DoLineState(sw))
    return false;

  if (sw.IsReading())
  {
    // Storage that is ahead of its files stays queued for writing; a write still pending is picked up again by the
    // next change or at shutdown.
    r.flush_pending = false;
    if (flush_active)
      r.flush_event->Schedule(ATAPI_IDLE_EVENT_DELAY);
    else
      r.flush_event->Deactivate();

    // Outputs are published again from their restored values, and inputs are sampled from the host again.
    r.output_values.fill(-1);
    r.pad_output_values.fill(-1);
    if (r.punch.has_value())
    {
      PublishPunchMatrix(r);
      PublishPadPositions(r);
    }
    r.test_pressed = false;
    r.service_pressed = false;
    r.player_pressed = {};
    UpdateCabinetIOOutputs(r);
  }
  return !sw.HasError();
}

} // namespace KonamiSystem573
