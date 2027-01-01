// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/arcade/devices/audio/mas3507d.h"
#include "core/arcade/systems/konami/system573/konami_system573_security.h"
#include "core/types.h"

#include <array>
#include <optional>
#include <vector>

class StateWrapper;

namespace KonamiSystem573 {

// The control port of the MAS3507D MPEG decoder: an I2C slave on two open-drain lines. Data writes carry the
// decoder's commands; register and memory writes are passed to the decoder, which applies the volume matrix and the
// mute bit. Reads return zero (the decoder's frame counter is not modelled).
class MPEGDecoderControl
{
public:
  static constexpr u8 ADDRESS_WRITE = 0x3a;
  static constexpr u8 ADDRESS_READ = 0x3b;

  void Attach(Arcade::MAS3507D* decoder) { m_decoder = decoder; }
  void Reset();
  void SetLines(bool scl, bool sda);
  [[nodiscard]] bool GetSCL() const { return m_scl; }
  [[nodiscard]] bool GetSDA() const { return m_sda_host && m_sda_device; }

  bool DoState(StateWrapper& sw);

private:
  enum class Phase : u8
  {
    Idle,
    Receive,
    AckPrepare,
    Ack,
    Transmit,
    MasterAck,
  };

  // First byte after the address: the subaddress selecting data write, data read or control write.
  static constexpr u8 SUBADDRESS_DATA_WRITE = 0x68;

  // Command selected by the high nibble of a data write's first byte.
  enum class Command : u8
  {
    None,
    WriteRegister, // 9: register address in the low nibble and the next byte's high nibble, then a 20-bit value
    WriteMemory,   // A/B: bank 0/1, word count, start address, then 4 bytes per 20-bit word
  };

  void Start();
  void Stop();
  void ClockRising();
  void ClockFalling();
  void ReceiveDataByte(u8 value);

  bool m_scl = true;
  bool m_sda_host = true;
  bool m_sda_device = true;
  Phase m_phase = Phase::Idle;
  bool m_address_valid = false;
  bool m_reading = false;
  bool m_ack_pending = false;
  u8 m_shift = 0;
  u8 m_bit_count = 0;
  u8 m_byte_count = 0;

  Arcade::MAS3507D* m_decoder = nullptr;
  u8 m_subaddress = 0;
  Command m_command = Command::None;
  u32 m_command_bytes = 0; // bytes of the current data write received so far
  u32 m_io_address = 0;
  u32 m_io_value = 0;
  u32 m_io_count = 0;
  u32 m_io_bank = 0;
};

// The play counter as the game reads it with the user's timing calibration, in samples. A positive offset reports it
// later, holding it at zero until the offset has passed. A stopped counter still reads zero.
[[nodiscard]] constexpr u32 ApplyPlayCounterOffset(u32 counter, s32 offset)
{
  if (counter == 0)
    return 0;

  const s64 value = static_cast<s64>(counter) - offset;
  return (value > 0) ? static_cast<u32>(value) : 0u;
}

// GX894 digital I/O board, behind the 0x1F640000 expansion window of the main board.
//
// The board carries a Spartan-XL FPGA with 24 MiB of DRAM, a MAS3507D MPEG decoder, a DS2401 and the digital
// outputs. The game uploads the FPGA configuration bit by bit through the registers below and then talks to the
// configured FPGA. The model consumes the upload instead of executing it and reproduces the host-visible
// behaviour of the configured board.
//
// The game stores the encrypted MP3 stream of a song in the DRAM and gives the FPGA its start and end addresses and
// three keys. While streaming is enabled the FPGA decrypts the stream into the decoder as the decoder asks for data.
// From the decoder's first frame sync a play counter runs at 44.1 kHz; the game times the chart from it.
// DDR Solo Bass Mix uploads an earlier FPGA program: it decrypts with key 1 alone, and its play counter runs from its
// last reset (stream restart, counter write or first frame sync) instead of waiting for the frame sync.
//
// All registers are 16 bits wide and sit on even offsets of the 256-byte window.
class DigitalIOBoard
{
public:
  static constexpr u32 WINDOW_SIZE = 0x100;
  static constexpr u32 RAM_SIZE = 24 * 1024 * 1024;
  static constexpr u32 OUTPUT_COUNT = 8;

  // 'identity' is the board's DS2401 as stored in its firmware archive; without it the 1-Wire line has no device.
  // Without 'timing_offset_supported' the user's chart timing offset is ignored.
  void Initialize(const std::optional<DS2401Serial>& identity, u64 ticks_per_second, bool timing_offset_supported);
  void Reset();

  [[nodiscard]] u16 ReadRegister(u32 offset, u64 now);
  void WriteRegister(u32 offset, u16 value, u64 now);

  // One output frame of the decoder at 44.1 kHz.
  void GenerateAudioFrame(s32* left, s32* right, u64 now);

  // Output line n is a bit of output register n / 4, in the cabinet wiring order of its bits 12-15.
  [[nodiscard]] bool GetOutputLine(u32 line) const;

  [[nodiscard]] bool IsConfigured() const { return m_state == ConfigState::Configured; }
  // CRC-32 of the configuration stream received so far, for diagnostics.
  [[nodiscard]] u32 GetUploadCRC() const;
  [[nodiscard]] u32 GetUploadSize() const { return static_cast<u32>(m_stream.size()); }

  // Registers, the configuration upload, the DRAM, the stream being decoded and the play counter.
  bool DoState(StateWrapper& sw);

private:
  // Status read back from the configuration port.
  static constexpr u16 STATUS_PRESENT = 0x8000;
  static constexpr u16 STATUS_ERROR = 0x4000;
  static constexpr u16 STATUS_DONE = 0x2000;
  static constexpr u16 STATUS_INIT = 0x1000;

  enum class ConfigState : u8
  {
    Unconfigured, // configuration memory cleared
    Receiving,    // released and ready for the configuration stream
    Configured,
  };

  void BeginReceiving();
  void ReceiveConfigurationBit(bool bit, u64 now);
  void ParseStreamHeader();
  void LogUnsupported(bool write, u32 offset, u16 value) const;

  [[nodiscard]] u16 ReadRAM();
  void WriteRAM(u16 value);

  void RestartStream(u64 now);
  void SetStreamControl(u16 value);
  void FeedDecoder();
  [[nodiscard]] u16 DecryptStreamWord(u16 data);
  [[nodiscard]] bool IsStreaming() const;
  void UpdatePlayCounter(u64 now);
  void LatchPlayCounterOffset();
  [[nodiscard]] u32 GetPlayCounter(u64 now);

  MPEGDecoderControl m_mpeg_control;
  DS2401 m_identity;
  bool m_has_identity = false;
  bool m_identity_pulled_low = false;
  ConfigState m_state = ConfigState::Unconfigured;
  bool m_solo_bass_mix_program = false; // derived from the configuration stream

  // Configuration stream, bytes assembled from the bits as they are clocked in (least significant bit first).
  std::vector<u8> m_stream;
  u8 m_stream_byte = 0;
  u32 m_stream_bits = 0;
  u64 m_declared_bits = 0; // total bits to expect, from the length count of the stream header
  bool m_header_valid = false;

  u16 m_config_port = 0;
  u16 m_config_control = 0;
  u16 m_reset_latch = 0;
  std::array<u16, OUTPUT_COUNT> m_outputs{};
  u16 m_network_id = 0;
  u16 m_mpeg_keys[3]{};
  u32 m_mpeg_start = 0;
  u32 m_mpeg_end = 0;
  u16 m_fpga_control = 0;

  // Stream being decrypted into the decoder: its addresses and the keys as they advance per 16-bit word.
  Arcade::MAS3507D m_decoder;
  u32 m_stream_address = 0;
  u32 m_stream_start = 0;
  u32 m_stream_end = 0;
  u16 m_stream_key1 = 0;
  u16 m_stream_key2 = 0;
  u8 m_stream_key3 = 0;
  u16 m_stream_word = 0;
  u32 m_stream_word_bytes = 0;
  u16 m_mpeg_status = 0;
  u32 m_frame_counter = 0;

  // Play counter: emulated ticks played since the decoder's first frame sync, latched when its low half is read.
  u64 m_ticks_per_second = 1;
  bool m_counter_synced = false;
  u64 m_counter_ticks = 0;
  u64 m_counter_updated = 0;
  u32 m_counter_latch = 0;
  // Latched at start-up and when the counter restarts, so that a changed setting never moves it while it runs. Not in
  // save states: loading one keeps the current value.
  s32 m_counter_offset = 0;
  bool m_timing_offset_supported = false;

  u32 m_ram_write_address = 0;
  u32 m_ram_read_address = 0;
  std::vector<u8> m_ram;
};

} // namespace KonamiSystem573
