// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/systems/konami/twinkle/konami_twinkle_sound.h"

#include "core/arcade/arcade_output.h"
#include "core/arcade/devices/audio/m65851.h"
#include "core/arcade/devices/audio/rf5c400.h"
#include "core/arcade/systems/konami/twinkle/konami_twinkle_ata.h"
#include "core/arcade/third_party/musashi/m68k.h"
#include "core/arcade/third_party/musashi/m68k_bus.h"
#include "core/system.h"
#include "core/timing_event.h"

#include "util/state_wrapper.h"

#include "common/error.h"
#include "common/log.h"

#include <algorithm>
#include <array>
#include <memory>

Log_SetChannel(KonamiTwinkleSound);

namespace KonamiTwinkleSound {
namespace {

constexpr u32 ADDRESS_MASK = 0xFFFFFF;
constexpr u32 ROM_SIZE = 0x80000;
constexpr u32 RAM_BASE = 0x100000;
constexpr u32 RAM_SIZE = 0x40000;
constexpr u32 DSW_ADDRESS = 0x200000;
constexpr u32 LED_ADDRESS = 0x220000;
constexpr u32 CONTROL_ADDRESS = 0x230000;
constexpr u32 ATA_DMA_LOW_ADDRESS = 0x240000;
constexpr u32 ATA_DMA_HIGH_ADDRESS = 0x250000;
constexpr u32 WAVE_BANK_ADDRESS = 0x260000;
constexpr u32 DPRAM_BASE = 0x280000;
constexpr u32 DPRAM_END = 0x2807FF;
constexpr u32 ATA_CS0_BASE = 0x300000;
constexpr u32 ATA_CS0_END = 0x30000F;
constexpr u32 ATA_CS1_BASE = 0x340000;
constexpr u32 ATA_CS1_END = 0x34000F;
constexpr u32 RF5C400_BASE = 0x400000;
constexpr u32 RF5C400_END = 0x400FFF;
constexpr u32 WAVE_RAM_BASE = 0x800000;

constexpr u32 DSW_DEFAULT = 0x00FF;

// The main CPU's dual-port RAM is 1 KB with one byte on every second address on both sides.
constexpr u32 DPRAM_SIZE = 0x400;
constexpr u32 DPRAM_LEFT_INTERRUPT_INDEX = 0x3FE;

// The wave RAM is 24 MB, 16 bits wide, and sits at word addresses 0x400000-0xFFFFFF. The 68000 sees it
// through an 8 MB window at 0x800000 that is moved with the bank register.
constexpr u32 WAVE_RAM_FIRST_WORD = 0x400000;
constexpr u32 WAVE_RAM_WORDS = 0xC00000;
constexpr u32 WAVE_BANK_WORDS = 0x400000;

// Below the wave RAM the RF5C400 also has RAM that the 68000 fills through the chip's external memory port at boot:
// 1st Style uploads words 0x000000-0x01FFFF there, among them the coin voice its firmware plays from address 0. The
// 68000's window and the ATA DMA never reach it.
constexpr u32 LOW_RAM_WORDS = 0x20000;

constexpr u32 CONTROL_IRQ1 = 0x0080;
constexpr u32 CONTROL_IRQ4 = 0x0200;
constexpr u32 CONTROL_IRQ6 = 0x0400;

// 32 MHz board clock divided by 2 for the 68000.
constexpr u32 CPU_CLOCK_HZ = 16'000'000;

// The periodic interrupt is 32 MHz / 2^19 = 61.03515625 Hz, which is how long the game's authored sample
// durations assume a tick lasts. The divider that produces it on the board has not been identified.
constexpr s32 IRQ1_PERIOD_CYCLES = 1 << 18;

constexpr TickCount SCHEDULER_INTERVAL_TICKS = System::MASTER_CLOCK / 1000;

// The board's status LEDs, active low, named as in MAME's twinkle.cpp. The upper byte is ignored.
constexpr std::array<const char*, 8> LED_NAMES = {"spu_led0", "spu_led1", "spu_led2", "spu_led3",
                                                  "spu_led4", "spu_led5", "spu_led6", "spu_led7"};
constexpr u8 LEDS_OFF = 0xFF;

std::array<u8, ROM_SIZE> s_rom = {};
std::array<u8, RAM_SIZE> s_ram = {};
std::array<u8, DPRAM_SIZE> s_dpram = {};
std::vector<u16> s_wave_ram;
std::vector<u16> s_low_ram;
u32 s_wave_bank = 0;
u32 s_ata_dma_address = 0;

u16 s_control = 0;
bool s_irq1_pending = false;
bool s_irq4_pending = false;
bool s_irq6_pending = false;

RF5C400::Chip s_rf5c400;
M65851::Chip s_m65851;

std::unique_ptr<TimingEvent> s_timing_event;
bool s_active = false;
bool s_executing = false;
u64 s_cycle_fraction = 0;
s64 s_cycle_balance = 0;
s32 s_irq1_countdown = IRQ1_PERIOD_CYCLES;
u8 s_leds = LEDS_OFF;
bool s_leds_published = false;

u32 ReadByte(u32 address);
u32 ReadWord(u32 address);
void WriteByte(u32 address, u32 value);
void WriteWord(u32 address, u32 value);

u32 GetIRQLevel()
{
  if (s_irq6_pending)
    return 6;
  if (s_irq4_pending)
    return 4;
  return s_irq1_pending ? 1 : 0;
}

void UpdateIRQLevel()
{
  m68k_set_irq(GetIRQLevel());
}

u16 ReadWaveRam(u32 word_address)
{
  if (word_address < WAVE_RAM_FIRST_WORD || word_address >= (WAVE_RAM_FIRST_WORD + WAVE_RAM_WORDS))
    return 0;

  return s_wave_ram[word_address - WAVE_RAM_FIRST_WORD];
}

void WriteWaveRam(u32 word_address, u16 value)
{
  if (word_address >= WAVE_RAM_FIRST_WORD && word_address < (WAVE_RAM_FIRST_WORD + WAVE_RAM_WORDS))
    s_wave_ram[word_address - WAVE_RAM_FIRST_WORD] = value;
}

u16 ReadSoundMemory(u32 word_address)
{
  return (word_address < LOW_RAM_WORDS) ? s_low_ram[word_address] : ReadWaveRam(word_address);
}

void WriteSoundMemory(u32 word_address, u16 value)
{
  if (word_address < LOW_RAM_WORDS)
    s_low_ram[word_address] = value;
  else
    WriteWaveRam(word_address, value);
}

u32 ReadDPRAM68k(u32 index)
{
  if (index == DPRAM_LEFT_INTERRUPT_INDEX)
  {
    s_irq4_pending = false;
    UpdateIRQLevel();
  }

  return s_dpram[index];
}

void WriteDPRAM68k(u32 index, u32 value)
{
  s_dpram[index] = static_cast<u8>(value);
}

void PublishLEDs()
{
  for (size_t bit = 0; bit < LED_NAMES.size(); bit++)
    Arcade::Output::SetValue(LED_NAMES[bit], static_cast<s32>((~s_leds >> bit) & 1), "Konami Twinkle");
  s_leds_published = true;
}

void WriteLEDs(u32 value)
{
  const u8 leds = static_cast<u8>(value);
  if (leds == s_leds && s_leds_published)
    return;

  s_leds = leds;
  PublishLEDs();
}

void WriteControl(u32 value)
{
  // Writing 0 to an interrupt bit acknowledges that interrupt, writing 1 enables it.
  const u32 acknowledged = s_control & ~value;
  if (acknowledged & CONTROL_IRQ1)
    s_irq1_pending = false;
  if (acknowledged & CONTROL_IRQ4)
    s_irq4_pending = false;
  if (acknowledged & CONTROL_IRQ6)
    s_irq6_pending = false;

  s_control = static_cast<u16>(value);
  s_m65851.WriteControl(s_control);
  UpdateIRQLevel();
}

// This Musashi build does not raise address errors, so an odd word address reaches the bus; the ROM and RAM ranges
// keep both bytes of the word inside the array.
u32 ReadWord(u32 address)
{
  address &= ADDRESS_MASK;

  if (address < ROM_SIZE - 1)
    return (s_rom[address] << 8) | s_rom[address + 1];

  if (address >= RAM_BASE && address < (RAM_BASE + RAM_SIZE - 1))
    return (s_ram[address - RAM_BASE] << 8) | s_ram[address - RAM_BASE + 1];

  // The dual-port RAM is on the low byte of each word.
  if (address >= DPRAM_BASE && address <= DPRAM_END)
    return ReadDPRAM68k((address - DPRAM_BASE) >> 1);

  if (address >= WAVE_RAM_BASE)
    return ReadWaveRam(s_wave_bank + ((address - WAVE_RAM_BASE) >> 1));

  if (address == DSW_ADDRESS)
    return DSW_DEFAULT;

  if (address >= ATA_CS0_BASE && address <= ATA_CS0_END)
    return KonamiTwinkleATA::ReadRegister((address - ATA_CS0_BASE) >> 1);

  // The firmware does not depend on anything read from chip select 1.
  if (address >= ATA_CS1_BASE && address <= ATA_CS1_END)
    return 0;

  if (address >= RF5C400_BASE && address <= RF5C400_END)
    return s_rf5c400.ReadRegister((address - RF5C400_BASE) >> 1);

  DEV_LOG("[TWINKLE] sound unmapped read 0x{:06X}", address);
  return 0;
}

u32 ReadByte(u32 address)
{
  address &= ADDRESS_MASK;

  if (address < ROM_SIZE)
    return s_rom[address];

  if (address >= RAM_BASE && address < (RAM_BASE + RAM_SIZE))
    return s_ram[address - RAM_BASE];

  const u32 word = ReadWord(address & ~1u);
  return (address & 1) ? (word & 0xFF) : (word >> 8);
}

u32 ReadLong(u32 address)
{
  return (ReadWord(address) << 16) | ReadWord(address + 2);
}

void WriteByte(u32 address, u32 value)
{
  address &= ADDRESS_MASK;

  if (address >= RAM_BASE && address < (RAM_BASE + RAM_SIZE))
  {
    s_ram[address - RAM_BASE] = static_cast<u8>(value);
  }
  else if (address >= DPRAM_BASE && address <= DPRAM_END)
  {
    if (address & 1)
      WriteDPRAM68k((address - DPRAM_BASE) >> 1, value);
  }
  else if (address >= WAVE_RAM_BASE)
  {
    const u32 word_address = s_wave_bank + ((address - WAVE_RAM_BASE) >> 1);
    const u32 word = ReadWaveRam(word_address);
    WriteWaveRam(word_address, static_cast<u16>((address & 1) ? ((word & 0xFF00) | (value & 0xFF)) :
                                                                ((word & 0x00FF) | ((value & 0xFF) << 8))));
  }
  else
  {
    DEV_LOG("[TWINKLE] sound byte write 0x{:06X} = 0x{:02X}", address, value);
  }
}

void WriteWord(u32 address, u32 value)
{
  address &= ADDRESS_MASK;

  if (address >= RAM_BASE && address < (RAM_BASE + RAM_SIZE - 1))
  {
    s_ram[address - RAM_BASE] = static_cast<u8>(value >> 8);
    s_ram[address - RAM_BASE + 1] = static_cast<u8>(value);
    return;
  }

  if (address >= DPRAM_BASE && address <= DPRAM_END)
  {
    WriteDPRAM68k((address - DPRAM_BASE) >> 1, value);
    return;
  }

  if (address >= WAVE_RAM_BASE)
  {
    WriteWaveRam(s_wave_bank + ((address - WAVE_RAM_BASE) >> 1), static_cast<u16>(value));
    return;
  }

  switch (address)
  {
    case LED_ADDRESS:
      WriteLEDs(value);
      return;

    case CONTROL_ADDRESS:
      WriteControl(value);
      return;

    case ATA_DMA_LOW_ADDRESS:
      s_ata_dma_address = (s_ata_dma_address & 0xFFFF0000) | (value & 0xFFFF);
      return;

    case ATA_DMA_HIGH_ADDRESS:
      s_ata_dma_address = (s_ata_dma_address & 0x0000FFFF) | ((value & 0xFFFF) << 16);
      return;

    case WAVE_BANK_ADDRESS:
      s_wave_bank = (value & 0xFFFF) * WAVE_BANK_WORDS;
      return;

    default:
      break;
  }

  if (address >= ATA_CS0_BASE && address <= ATA_CS0_END)
  {
    KonamiTwinkleATA::WriteRegister((address - ATA_CS0_BASE) >> 1, value);
    return;
  }

  // The only chip select 1 access the firmware makes is a write of 0x0C and then 0x08 to 0x34000E.
  if (address >= ATA_CS1_BASE && address <= ATA_CS1_END)
    return;

  if (address >= RF5C400_BASE && address <= RF5C400_END)
  {
    s_rf5c400.WriteRegister((address - RF5C400_BASE) >> 1, static_cast<u16>(value));
    return;
  }

  DEV_LOG("[TWINKLE] sound unmapped write 0x{:06X} = 0x{:04X}", address, value);
}

void WriteLong(u32 address, u32 value)
{
  WriteWord(address, value >> 16);
  WriteWord(address + 2, value);
}

void RunPendingCycles()
{
  if (s_executing)
    return;

  while (s_cycle_balance > 0)
  {
    const int requested_cycles = static_cast<int>(std::min<s64>(s_cycle_balance, s_irq1_countdown));
    UpdateIRQLevel();

    s_executing = true;
    const int executed_cycles = m68k_execute(requested_cycles);
    s_executing = false;
    if (executed_cycles <= 0)
      break;

    s_cycle_balance -= executed_cycles;
    s_irq1_countdown -= executed_cycles;
    if (s_irq1_countdown <= 0)
    {
      s_irq1_pending = true;
      s_irq1_countdown += IRQ1_PERIOD_CYCLES;
    }
  }
}

void SchedulerCallback(void*, TickCount ticks, TickCount)
{
  const u64 ticks_per_second = static_cast<u64>(System::GetTicksPerSecond());
  const u64 numerator = (static_cast<u64>(ticks) * CPU_CLOCK_HZ) + s_cycle_fraction;
  s_cycle_balance += static_cast<s64>(numerator / ticks_per_second);
  s_cycle_fraction = numerator % ticks_per_second;
  RunPendingCycles();
}

// Brings the 68000 up to date before the main CPU looks at the mailbox or after it writes to it.
void Synchronize()
{
  if (s_active && !s_executing)
    s_timing_event->InvokeEarly(true);
}

} // namespace

bool Initialize(const std::vector<u8>& program, const char* hdd_path, Error* error)
{
  Shutdown();

  if (program.size() != ROM_SIZE)
  {
    Error::SetStringFmt(error, "Konami Twinkle sound program is {} bytes, expected {}.", program.size(), ROM_SIZE);
    return false;
  }

  if (!KonamiTwinkleATA::Initialize(hdd_path, error))
    return false;

  std::copy(program.begin(), program.end(), s_rom.begin());
  s_rf5c400.Initialize(ReadSoundMemory, WriteSoundMemory);

  MusashiBus::Callbacks callbacks;
  callbacks.read8 = ReadByte;
  callbacks.read16 = ReadWord;
  callbacks.read32 = ReadLong;
  callbacks.write8 = WriteByte;
  callbacks.write16 = WriteWord;
  callbacks.write32 = WriteLong;
  MusashiBus::SetCallbacks(callbacks);

  m68k_init();
  m68k_set_cpu_type(M68K_CPU_TYPE_68000);
  s_timing_event = std::make_unique<TimingEvent>("Konami Twinkle Sound CPU", SCHEDULER_INTERVAL_TICKS,
                                                 SCHEDULER_INTERVAL_TICKS, SchedulerCallback, nullptr);
  s_active = true;
  Reset();
  return true;
}

void Reset()
{
  if (!s_active)
    return;

  s_ram.fill(0);
  s_dpram.fill(0);
  s_wave_ram.assign(WAVE_RAM_WORDS, 0);
  s_low_ram.assign(LOW_RAM_WORDS, 0);
  s_wave_bank = 0;
  s_ata_dma_address = 0;
  s_control = 0;
  s_irq1_pending = false;
  s_irq4_pending = false;
  s_irq6_pending = false;
  s_rf5c400.Reset();
  s_m65851.Reset();
  s_cycle_fraction = 0;
  s_cycle_balance = 0;
  s_irq1_countdown = IRQ1_PERIOD_CYCLES;
  s_leds = LEDS_OFF;
  s_leds_published = false;

  KonamiTwinkleATA::Reset();
  m68k_set_irq(0);
  m68k_pulse_reset();
  // Scheduling an event that is still active keeps its time of last run, which belongs to the epoch before a reset.
  s_timing_event->Deactivate();
  s_timing_event->SetPeriodAndSchedule(SCHEDULER_INTERVAL_TICKS);
  DEV_LOG("[TWINKLE] sound 68000 reset sp=0x{:06X} pc=0x{:06X}", m68k_get_reg(nullptr, M68K_REG_SP),
          m68k_get_reg(nullptr, M68K_REG_PC));
}

void Shutdown()
{
  if (!s_active)
    return;

  s_active = false;
  s_timing_event->Deactivate();
  s_timing_event.reset();
  MusashiBus::ClearCallbacks();
  KonamiTwinkleATA::Shutdown();

  // Reset() allocates the sound RAM again when a board starts.
  std::vector<u16>().swap(s_wave_ram);
  std::vector<u16>().swap(s_low_ram);
}

u32 ReadDPRAM(u32 offset)
{
  Synchronize();
  return (offset & 1) ? 0 : s_dpram[offset >> 1];
}

void WriteDPRAM(u32 offset, u32 value)
{
  if (offset & 1)
    return;

  const u32 index = offset >> 1;
  s_dpram[index] = static_cast<u8>(value);

  // Writing the last-but-one byte interrupts the 68000. The command is in the second byte.
  if (index == DPRAM_LEFT_INTERRUPT_INDEX)
  {
    DEV_LOG("[TWINKLE] sound command 0x{:02X}", s_dpram[1]);
    s_irq4_pending = true;
  }

  Synchronize();
}

void GenerateAudioFrame(s32* left, s32* right)
{
  *left = 0;
  *right = 0;
  if (!s_active)
    return;

  Synchronize();
  s_rf5c400.GenerateFrame(left, right);

  // The RF5C400's output goes through the M65851. The games never use the RF5C400's effect send outputs.
  s_m65851.Process(left, right);
}

void RaiseATAInterrupt()
{
  // The interrupt is latched until the 68000 acknowledges it, and only if it has enabled it.
  if (!(s_control & CONTROL_IRQ6))
    return;

  s_irq6_pending = true;
  if (s_executing)
    m68k_end_timeslice();
}

void WriteATADMAWord(u16 word)
{
  WriteWaveRam(s_wave_bank + s_ata_dma_address, word);
  s_ata_dma_address++;
}

bool DoState(StateWrapper& sw)
{
  if (!s_active || s_executing)
    return false;

  sw.DoArray(s_ram.data(), s_ram.size());
  sw.DoArray(s_dpram.data(), s_dpram.size());
  if (sw.IsReading())
    s_wave_ram.resize(WAVE_RAM_WORDS);
  sw.DoArray(s_wave_ram.data(), WAVE_RAM_WORDS);
  if (sw.IsReading())
    s_low_ram.assign(LOW_RAM_WORDS, 0);
  if (sw.GetVersion() >= 74)
    sw.DoArray(s_low_ram.data(), LOW_RAM_WORDS);
  sw.Do(&s_wave_bank);
  sw.Do(&s_ata_dma_address);
  sw.Do(&s_control);
  sw.Do(&s_irq1_pending);
  sw.Do(&s_irq4_pending);
  sw.Do(&s_irq6_pending);
  sw.Do(&s_cycle_fraction);
  sw.Do(&s_cycle_balance);
  sw.Do(&s_irq1_countdown);
  if (sw.GetVersion() >= 78)
    sw.Do(&s_leds);
  else if (sw.IsReading())
    s_leds = LEDS_OFF;

  bool event_active = s_timing_event->IsActive();
  sw.Do(&event_active);

  if (!sw.DoMarker("TwinkleRF5C400") || !s_rf5c400.DoState(sw) || !s_m65851.DoState(sw))
    return false;
  if (!sw.DoMarker("TwinkleATA") || !KonamiTwinkleATA::DoState(sw))
    return false;
  if (!sw.DoMarker("Twinkle68000") || !MusashiBus::DoCPUState(sw))
    return false;

  if (sw.IsReading())
  {
    // The scheduler event runs for as long as the board is active. Each run adds about 16,000 cycles and executes
    // them, overshooting by at most one instruction, so the balance stays far inside one IRQ1 period either way.
    if (sw.HasError() || !event_active || s_irq1_countdown <= 0 || s_irq1_countdown > IRQ1_PERIOD_CYCLES ||
        s_cycle_fraction >= static_cast<u64>(System::GetTicksPerSecond()) || s_cycle_balance < -IRQ1_PERIOD_CYCLES ||
        s_cycle_balance > IRQ1_PERIOD_CYCLES)
    {
      return false;
    }

    s_timing_event->Schedule(SCHEDULER_INTERVAL_TICKS);
    PublishLEDs();
  }
  return !sw.HasError();
}

size_t GetStateSize()
{
  return ROM_SIZE + RAM_SIZE + DPRAM_SIZE + static_cast<size_t>(WAVE_RAM_WORDS + LOW_RAM_WORDS) * sizeof(u16) + 0x10000;
}

} // namespace KonamiTwinkleSound
