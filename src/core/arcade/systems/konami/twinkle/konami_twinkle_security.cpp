// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/systems/konami/twinkle/konami_twinkle_security.h"

#include "core/arcade/devices/security/x76f041.h"

#include "util/state_wrapper.h"

#include "common/log.h"

#include <array>
#include <cstring>

Log_SetChannel(KonamiTwinkleSecurity);

namespace KonamiTwinkleSecurity {
namespace {

constexpr u32 OUTPUT_SCL = 0x10;
constexpr u32 OUTPUT_SDA = 0x08;
constexpr u32 OUTPUT_CS = 0x04; // X76F041 only
constexpr u32 INPUT_SDA = 0x1000;

// Device type 1010 followed by the chip enable pins, which are tied low.
constexpr u8 DEVICE_ADDRESS = 0x50;

enum class State
{
  Idle,
  DeviceAddress,
  MemoryAddress,
  ReadData,
};

Chip s_chip = Chip::M24C02;
bool s_present = false;
std::array<u8, EEPROM_SIZE> s_memory = {};
X76F041::Chip s_x76f041;

// Lines as driven by the guest. SDA is open drain, so the bus sees the EEPROM's SDA ANDed with the guest's.
bool s_scl = true;
bool s_sda = true;
bool s_eeprom_sda = true;

State s_state = State::Idle;
State s_next_state = State::Idle;
u32 s_bit_count = 0;
u8 s_shift = 0;
u8 s_address = 0;
bool s_master_ack = false;

void LoadReadByte()
{
  s_shift = s_memory[s_address];
  s_eeprom_sda = (s_shift & 0x80) != 0;
  DEV_LOG("[TWINKLE] M24C02 read 0x{:02X} = 0x{:02X}", s_address, s_shift);
}

// Called once the eighth bit of a byte from the guest has been clocked in; the ACK goes out on the ninth clock.
void ByteReceived()
{
  bool ack = false;
  if (s_state == State::DeviceAddress)
  {
    ack = (s_shift >> 1) == DEVICE_ADDRESS;
    DEV_LOG("[TWINKLE] M24C02 device address 0x{:02X} {}", s_shift, ack ? "ACK" : "NACK");
    s_next_state = !ack ? State::Idle : ((s_shift & 1) ? State::ReadData : State::MemoryAddress);
  }
  else
  {
    // A write cycle is not emulated, so nothing follows the memory address except a repeated START.
    ack = true;
    s_address = s_shift;
    DEV_LOG("[TWINKLE] M24C02 memory address 0x{:02X}", s_address);
    s_next_state = State::Idle;
  }

  s_eeprom_sda = !ack;
}

void ClockRising()
{
  if (s_state == State::Idle)
    return;

  const bool receiving = s_state == State::DeviceAddress || s_state == State::MemoryAddress;
  if (receiving && s_bit_count < 8)
    s_shift = static_cast<u8>((s_shift << 1) | (s_sda ? 1 : 0));
  else if (s_state == State::ReadData && s_bit_count == 8)
    s_master_ack = !s_sda;

  s_bit_count++;
}

void ClockFalling()
{
  if (s_state == State::Idle)
    return;

  if (s_bit_count == 8)
  {
    // Eight bits are done: a byte from the guest is ACKed here, while the guest ACKs the byte we sent.
    if (s_state == State::ReadData)
      s_eeprom_sda = true;
    else
      ByteReceived();
  }
  else if (s_bit_count == 9)
  {
    s_bit_count = 0;
    s_eeprom_sda = true;

    if (s_state == State::ReadData)
    {
      // The guest sets up its next move after the ninth clock; a NACK ends the read.
      if (s_master_ack)
      {
        s_address++;
        LoadReadByte();
      }
      else
      {
        s_state = State::Idle;
      }
    }
    else
    {
      s_state = s_next_state;
      if (s_state == State::ReadData)
        LoadReadByte();
    }
  }
  else if (s_state == State::ReadData && s_bit_count > 0)
  {
    s_eeprom_sda = (s_shift & (0x80 >> s_bit_count)) != 0;
  }
}

void Start()
{
  DEV_LOG("[TWINKLE] M24C02 START");
  s_state = State::DeviceAddress;
  s_bit_count = 0;
  s_shift = 0;
  s_eeprom_sda = true;
}

void Stop()
{
  DEV_LOG("[TWINKLE] M24C02 STOP");
  s_state = State::Idle;
  s_eeprom_sda = true;
}

} // namespace

void Initialize(Chip chip, const std::vector<u8>& image)
{
  s_chip = chip;
  s_memory.fill(0xFF);
  if (chip == Chip::X76F041)
  {
    s_present = s_x76f041.Initialize(image.data(), image.size());
  }
  else
  {
    s_present = image.size() == EEPROM_SIZE;
    if (s_present)
      std::memcpy(s_memory.data(), image.data(), EEPROM_SIZE);
  }

  Reset();
}

void Reset()
{
  if (s_chip == Chip::X76F041)
    s_x76f041.Reset();

  s_scl = true;
  s_sda = true;
  s_eeprom_sda = true;
  s_state = State::Idle;
  s_next_state = State::Idle;
  s_bit_count = 0;
  s_shift = 0;
  s_address = 0;
  s_master_ack = false;
}

void WriteOutput(u32 value)
{
  const bool scl = (value & OUTPUT_SCL) != 0;
  const bool sda = (value & OUTPUT_SDA) != 0;
  if (s_chip == Chip::X76F041)
  {
    if (s_present)
    {
      // The lines are applied in clock, data, select order; the START and STOP conditions depend on that order when
      // the guest changes several of them in one write.
      s_x76f041.SetClockLine(scl);
      s_x76f041.SetDataInLine(sda);
      s_x76f041.SetChipSelectLine((value & OUTPUT_CS) != 0);
    }
    return;
  }

  if (!s_present)
  {
    s_sda = sda;
    return;
  }

  // The guest changes one line at a time. If both change together, the clock edge is seen first.
  if (scl != s_scl)
  {
    s_scl = scl;
    if (scl)
      ClockRising();
    else
      ClockFalling();
  }

  if (sda != s_sda)
  {
    s_sda = sda;
    if (s_scl)
    {
      if (sda)
        Stop();
      else
        Start();
    }
  }
}

u32 ReadInput()
{
  if (s_chip == Chip::X76F041)
    return (!s_present || s_x76f041.GetDataOutLine()) ? INPUT_SDA : 0;

  return (s_sda && s_eeprom_sda) ? INPUT_SDA : 0;
}

bool DoState(StateWrapper& sw)
{
  sw.DoArray(s_memory.data(), s_memory.size());
  sw.Do(&s_scl);
  sw.Do(&s_sda);
  sw.Do(&s_eeprom_sda);
  u8 state = static_cast<u8>(s_state);
  u8 next_state = static_cast<u8>(s_next_state);
  sw.Do(&state);
  sw.Do(&next_state);
  sw.Do(&s_bit_count);
  sw.Do(&s_shift);
  sw.Do(&s_address);
  sw.Do(&s_master_ack);
  if (sw.IsReading())
  {
    // A byte takes nine clocks; the count returns to zero on the falling edge of the ninth.
    if (sw.HasError() || state > static_cast<u8>(State::ReadData) || next_state > static_cast<u8>(State::ReadData) ||
        s_bit_count > 9)
    {
      return false;
    }
    s_state = static_cast<State>(state);
    s_next_state = static_cast<State>(next_state);
  }

  if (s_present && s_chip == Chip::X76F041 && !s_x76f041.DoState(sw))
    return false;
  return !sw.HasError();
}

} // namespace KonamiTwinkleSecurity
