// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/systems/konami/system573/konami_system573_dio.h"
#include "core/host.h"

#include "util/state_wrapper.h"

#include "common/log.h"
#include "common/settings_interface.h"

#include "fmt/format.h"

#include <algorithm>

Log_SetChannel(KonamiSystem573DIO);

namespace KonamiSystem573 {
namespace {

// Registers of the configuration port and the board-level latches (always present).
constexpr u32 REG_CONFIG_PORT = 0xf4;    // written 0 around the configuration
constexpr u32 REG_CONFIG_CONTROL = 0xf6; // write: control lines, read: status
constexpr u32 REG_CONFIG_DATA = 0xf8;    // write: configuration bit in bit 15
constexpr u32 REG_RESET_LATCH = 0xe8;    // written F000, 0, F000 around the configuration

// Registers of the configured FPGA.
constexpr u32 REG_ID0 = 0x00;
constexpr u32 REG_ID1 = 0x02;
constexpr u32 REG_ID2 = 0x04;
constexpr u32 REG_ID3 = 0x06;
constexpr u32 REG_ID4 = 0x0a;
constexpr u32 REG_UNKNOWN_WRITE = 0x10;
constexpr u32 REG_MAGIC = 0x80; // the game checks that this reads 0x1234
constexpr u32 REG_NETWORK_ID = 0x90;
constexpr u32 REG_MPEG_START_HIGH = 0xa0;
constexpr u32 REG_MPEG_START_LOW = 0xa2;
constexpr u32 REG_MPEG_END_HIGH = 0xa4;
constexpr u32 REG_MPEG_END_LOW = 0xa6;
constexpr u32 REG_MPEG_FRAMES_OR_KEY1 = 0xa8;
constexpr u32 REG_MPEG_STATUS = 0xaa;
constexpr u32 REG_MPEG_I2C = 0xac;
constexpr u32 REG_STREAM_CONTROL = 0xae;
constexpr u32 REG_RAM_WRITE_ADDRESS_HIGH = 0xb0;
constexpr u32 REG_RAM_WRITE_ADDRESS_LOW = 0xb2;
constexpr u32 REG_RAM_DATA = 0xb4;
constexpr u32 REG_RAM_READ_ADDRESS_HIGH = 0xb6;
constexpr u32 REG_RAM_READ_ADDRESS_LOW = 0xb8;
constexpr u32 REG_NETWORK_DATA = 0xc0;
constexpr u32 REG_NETWORK_OUT_SIZE = 0xc2;
constexpr u32 REG_NETWORK_IN_SIZE = 0xc4;
constexpr u32 REG_PLAY_COUNTER_HIGH = 0xca;
constexpr u32 REG_PLAY_COUNTER_LOW = 0xcc;
constexpr u32 REG_PLAY_COUNTER_DELTA = 0xce;
constexpr u32 REG_MPEG_KEY2 = 0xea;
constexpr u32 REG_MPEG_KEY3 = 0xec;
constexpr u32 REG_DS2401 = 0xee;

// The digital outputs are latched in bits 15-12 of these registers; the number is the output's index.
constexpr u32 REG_OUTPUT_0 = 0xe2;
constexpr u32 REG_OUTPUT_1 = 0xe0;
constexpr u32 REG_OUTPUT_2 = 0xfe;
constexpr u32 REG_OUTPUT_3 = 0xe4;
constexpr u32 REG_OUTPUT_4 = 0xfa;
constexpr u32 REG_OUTPUT_5 = 0xfc;
constexpr u32 REG_OUTPUT_7 = 0xe6;

// Bit of the latched nibble behind each output line within its register, as MAME's k573dio output numbering.
constexpr std::array<u8, 4> OUTPUT_LINE_BITS = {{0, 2, 3, 1}};

// FPGA stream control (0xAE) and decoder status (0xAA) bits.
constexpr u16 CONTROL_MP3_ENABLE = 0x2000;
constexpr u16 CONTROL_STREAMING_ENABLE = 0x4000;
constexpr u16 CONTROL_FRAME_COUNTER_ENABLE = 0x8000;
constexpr u16 CONTROL_STREAMING = 0x1000; // read: data is being streamed
constexpr u16 STATUS_DEMAND = 0x1000;
constexpr u16 STATUS_IDLE = 0x2000;
constexpr u16 STATUS_PLAYING = 0x4000;

constexpr u16 DS2401_BIT = 0x1000;
constexpr u32 RAM_ADDRESS_MASK = 0x01ffffff;
constexpr u32 UNSUPPORTED_LOG_LIMIT = 64;

// The configuration stream starts with a fill byte, the preamble 1111 0010 and a 24-bit length count. The three
// known streams all end 7 bits after the declared count has been consumed, which is where the FPGA reports DONE.
constexpr u32 STREAM_HEADER_BYTES = 5;
constexpr u32 STREAM_PREAMBLE_BITS = 12; // fill byte plus the preamble's first four bits
constexpr u64 STREAM_TRAILING_BITS = 7;
// The header's 24-bit length count limits the size of a configuration stream.
constexpr u32 MAX_STREAM_BYTES = static_cast<u32>((0xffffffu + STREAM_TRAILING_BITS + 7) / 8);
// CRC-32 of the configuration stream DDR Solo Bass Mix (GQ894) uploads.
constexpr u32 SOLO_BASS_MIX_PROGRAM_CRC = 0xC0D58BCA;

u8 ReverseBits(u8 value)
{
  value = static_cast<u8>(((value & 0xf0) >> 4) | ((value & 0x0f) << 4));
  value = static_cast<u8>(((value & 0xcc) >> 2) | ((value & 0x33) << 2));
  value = static_cast<u8>(((value & 0xaa) >> 1) | ((value & 0x55) << 1));
  return value;
}

u32 s_unsupported_count = 0;

// The bit pairs of 'data' selected by the odd bits of 'key' are swapped, then the data bits selected by its even
// bits are inverted.
u16 DecryptCommon(u16 data, u16 key)
{
  for (u32 pair = 0; pair < 16; pair += 2)
  {
    if ((key >> (pair + 1)) & 1)
    {
      const u16 low = (data >> pair) & 1;
      const u16 high = (data >> (pair + 1)) & 1;
      data = static_cast<u16>((data & ~(3u << pair)) | (low << (pair + 1)) | (high << pair));
    }
  }
  return static_cast<u16>(data ^ (key & 0x5555));
}

// Bit i of the result is bit order[15 - i] of 'value'.
u16 SwapBits(u16 value, const std::array<u8, 16>& order)
{
  u16 result = 0;
  for (u32 i = 0; i < 16; i++)
    result |= static_cast<u16>(((value >> order[15 - i]) & 1) << i);
  return result;
}

} // namespace

void MPEGDecoderControl::Reset()
{
  m_scl = true;
  m_sda_host = true;
  m_sda_device = true;
  m_phase = Phase::Idle;
  m_address_valid = false;
  m_reading = false;
  m_ack_pending = false;
  m_shift = 0;
  m_bit_count = 0;
  m_byte_count = 0;
  m_subaddress = 0;
  m_command = Command::None;
  m_command_bytes = 0;
  m_io_address = 0;
  m_io_value = 0;
  m_io_count = 0;
  m_io_bank = 0;
  if (m_decoder)
    m_decoder->ResetControl();
}

void MPEGDecoderControl::SetLines(bool scl, bool sda)
{
  const bool scl_changed = scl != m_scl;
  const bool sda_changed = sda != m_sda_host;
  m_sda_host = sda;
  m_scl = scl;

  // SDA changing while SCL stays high is a START or a STOP; otherwise SDA only changes while SCL is low.
  if (sda_changed && !scl_changed && scl)
  {
    if (!sda)
      Start();
    else
      Stop();
    return;
  }

  if (scl_changed)
  {
    if (scl)
      ClockRising();
    else
      ClockFalling();
  }
}

void MPEGDecoderControl::Start()
{
  m_phase = Phase::Receive;
  m_address_valid = false;
  m_reading = false;
  m_shift = 0;
  m_bit_count = 0;
  m_byte_count = 0;
  m_sda_device = true;
  m_command = Command::None;
  m_command_bytes = 0;
}

void MPEGDecoderControl::Stop()
{
  m_phase = Phase::Idle;
  m_sda_device = true;
}

void MPEGDecoderControl::ClockRising()
{
  switch (m_phase)
  {
    case Phase::Receive:
      m_shift = static_cast<u8>((m_shift << 1) | (m_sda_host ? 1 : 0));
      if (++m_bit_count == 8)
      {
        if (!m_address_valid)
        {
          m_address_valid = (m_shift & 0xfe) == ADDRESS_WRITE;
          m_reading = m_address_valid && m_shift == ADDRESS_READ;
          m_ack_pending = m_address_valid;
        }
        else
        {
          m_ack_pending = true; // every command and data byte after a valid address is accepted
          m_byte_count++;
          ReceiveDataByte(m_shift);
        }
        m_phase = Phase::AckPrepare;
      }
      break;

    case Phase::MasterAck:
      // The host acknowledges a byte it has read by pulling SDA low; anything else ends the read.
      m_phase = m_sda_host ? Phase::Idle : Phase::Transmit;
      break;

    default:
      break;
  }
}

// Command layout as MAME's mas3507d.cpp decodes it.
void MPEGDecoderControl::ReceiveDataByte(u8 value)
{
  if (m_byte_count == 1)
  {
    m_subaddress = value;
    m_command = Command::None;
    m_command_bytes = 0;
    return;
  }
  if (m_subaddress != SUBADDRESS_DATA_WRITE)
    return;

  const u32 index = m_command_bytes++;
  if (index == 0)
  {
    switch (value >> 4)
    {
      case 0x9:
        m_command = Command::WriteRegister;
        m_io_address = static_cast<u32>(value & 0x0f) << 4;
        break;
      case 0xa:
      case 0xb:
        m_command = Command::WriteMemory;
        m_io_bank = (value >> 4) & 1;
        break;
      default:
        m_command = Command::None;
        break;
    }
    return;
  }

  switch (m_command)
  {
    case Command::WriteRegister:
      if (index == 1)
      {
        m_io_address |= value >> 4;
        m_io_value = value & 0x0f;
      }
      else if (index == 2)
      {
        m_io_value |= static_cast<u32>(value) << 12;
      }
      else if (index == 3)
      {
        m_io_value |= static_cast<u32>(value) << 4;
        if (m_decoder)
          m_decoder->WriteRegister(m_io_address, m_io_value);
      }
      break;

    case Command::WriteMemory:
    {
      if (index == 2)
        m_io_count = static_cast<u32>(value) << 8;
      else if (index == 3)
        m_io_count |= value;
      else if (index == 4)
        m_io_address = static_cast<u32>(value) << 8;
      else if (index == 5)
        m_io_address |= value;
      if (index < 6)
        break;

      // Each 20-bit word arrives as bits 15-8, bits 7-0, a padding byte and bits 19-16.
      const u32 word = (index - 6) / 4;
      if (word >= m_io_count)
        break;
      switch ((index - 6) % 4)
      {
        case 0:
          m_io_value = static_cast<u32>(value) << 8;
          break;
        case 1:
          m_io_value |= value;
          break;
        case 3:
          m_io_value |= static_cast<u32>(value & 0x0f) << 16;
          if (m_decoder)
            m_decoder->WriteMemory(m_io_bank, m_io_address + word, m_io_value);
          break;
        default:
          break;
      }
      break;
    }

    default:
      break;
  }
}

void MPEGDecoderControl::ClockFalling()
{
  switch (m_phase)
  {
    case Phase::AckPrepare:
      m_sda_device = !m_ack_pending;
      m_phase = Phase::Ack;
      break;

    case Phase::Ack:
      m_shift = 0;
      m_bit_count = 0;
      if (m_reading)
      {
        // No audio is decoded, so every byte the decoder could report (its frame counter) reads as zero.
        m_phase = Phase::Transmit;
        m_sda_device = false;
        m_bit_count = 1;
      }
      else
      {
        m_sda_device = true;
        m_phase = m_address_valid ? Phase::Receive : Phase::Idle;
      }
      break;

    case Phase::Transmit:
      if (m_bit_count == 8)
      {
        m_sda_device = true; // released for the host's acknowledge
        m_bit_count = 0;
        m_phase = Phase::MasterAck;
      }
      else
      {
        m_sda_device = false;
        m_bit_count++;
      }
      break;

    default:
      break;
  }
}

// A per-game calibration: only the set's own settings are read, never a global value.
static s32 ReadTimingOffsetSetting()
{
  const auto lock = Host::GetSettingsLock();
  const SettingsInterface* const game_settings = Host::Internal::GetGameSettingsLayer();
  return game_settings ? game_settings->GetIntValue("ArcadeSystem573", "DigitalAudioOffsetMs", 0) : 0;
}

void DigitalIOBoard::Initialize(const std::optional<DS2401Serial>& identity, u64 ticks_per_second,
                                bool timing_offset_supported)
{
  m_ticks_per_second = std::max<u64>(ticks_per_second, 1);
  m_mpeg_control.Attach(&m_decoder);
  m_has_identity = identity.has_value();
  if (identity.has_value())
  {
    if (!IsValidDS2401Serial(*identity))
      WARNING_LOG("[S573DIO] the digital board identity is not a valid DS2401 serial number");
    m_identity.Initialize(*identity, ticks_per_second, "digital board DS2401");
  }
  m_ram.assign(RAM_SIZE, 0);
  Reset();

  m_timing_offset_supported = timing_offset_supported;
  m_counter_offset = 0;
  if (timing_offset_supported)
    LatchPlayCounterOffset();
  else if (const s32 milliseconds = ReadTimingOffsetSetting(); milliseconds != 0)
    WARNING_LOG("[S573DIO] chart timing offset of {} ms ignored: not supported for this game", milliseconds);
}

void DigitalIOBoard::Reset()
{
  if (m_has_identity)
    m_identity.Reset();
  m_identity_pulled_low = false;
  m_state = ConfigState::Unconfigured;
  m_solo_bass_mix_program = false;
  m_stream.clear();
  m_stream_byte = 0;
  m_stream_bits = 0;
  m_declared_bits = 0;
  m_header_valid = false;
  m_config_control = 0;
  m_reset_latch = 0;
  m_outputs.fill(0);
  m_network_id = 0;
  std::fill(std::begin(m_mpeg_keys), std::end(m_mpeg_keys), 0);
  m_mpeg_start = 0;
  m_mpeg_end = 0;
  m_fpga_control = 0;
  m_mpeg_control.Reset();
  RestartStream(0);
  m_mpeg_status = 0;
  m_ram_write_address = 0;
  m_ram_read_address = 0;
  std::fill(m_ram.begin(), m_ram.end(), 0);
  s_unsupported_count = 0;
}

bool DigitalIOBoard::GetOutputLine(u32 line) const
{
  return ((m_outputs[(line / 4) % OUTPUT_COUNT] >> OUTPUT_LINE_BITS[line % 4]) & 1) != 0;
}

u32 DigitalIOBoard::GetUploadCRC() const
{
  u32 crc = 0xffffffff;
  for (const u8 byte : m_stream)
  {
    crc ^= byte;
    for (u32 bit = 0; bit < 8; bit++)
      crc = (crc >> 1) ^ (0xedb88320 & (0u - (crc & 1)));
  }
  return ~crc;
}

void DigitalIOBoard::LogUnsupported(bool write, u32 offset, u16 value) const
{
  if (s_unsupported_count++ < UNSUPPORTED_LOG_LIMIT)
  {
    WARNING_LOG("[S573DIO] unsupported {} of register 0x{:02X}{} (configured={})", write ? "write" : "read", offset,
                write ? fmt::format(" value=0x{:04X}", value) : std::string(), IsConfigured());
  }
}

void DigitalIOBoard::BeginReceiving()
{
  m_state = ConfigState::Receiving;
  m_solo_bass_mix_program = false;
  m_stream.clear();
  m_stream_byte = 0;
  m_stream_bits = 0;
  m_declared_bits = 0;
  m_header_valid = false;
}

void DigitalIOBoard::ParseStreamHeader()
{
  // The wire order of the stream is the reverse of the order in which the FPGA shifts its bits.
  std::array<u8, STREAM_HEADER_BYTES> header;
  for (u32 i = 0; i < header.size(); i++)
    header[i] = ReverseBits(m_stream[i]);

  const u32 first = (static_cast<u32>(header[0]) << 24) | (static_cast<u32>(header[1]) << 16) |
                    (static_cast<u32>(header[2]) << 8) | header[3];
  const u32 preamble = (first >> 20) & 0xff; // bits 4-11
  if (header[0] != 0xff || preamble != 0xf2)
  {
    WARNING_LOG("[S573DIO] configuration stream has no recognised preamble");
    return;
  }

  const u64 bits = (static_cast<u64>(first) << 8) | header[4];
  const u32 length_count = static_cast<u32>((bits >> 4) & 0xffffff); // 24 bits following the preamble
  m_declared_bits = static_cast<u64>(length_count) + STREAM_TRAILING_BITS;
  m_header_valid = true;
  DEV_LOG("[S573DIO] configuration stream declares {} bits (header {} bits)", length_count, STREAM_PREAMBLE_BITS);
}

void DigitalIOBoard::ReceiveConfigurationBit(bool bit, u64 now)
{
  m_stream_byte = static_cast<u8>((m_stream_byte >> 1) | (bit ? 0x80 : 0x00));
  if (++m_stream_bits < 8)
    return;

  m_stream_bits = 0;

  // Without a recognised preamble the FPGA never loads the stream, so nothing past the header is kept.
  if (m_stream.size() >= STREAM_HEADER_BYTES && !m_header_valid)
    return;

  m_stream.push_back(m_stream_byte);
  if (m_stream.size() == STREAM_HEADER_BYTES)
    ParseStreamHeader();

  if (m_header_valid && m_stream.size() * 8 >= m_declared_bits)
  {
    m_state = ConfigState::Configured;
    const u32 crc = GetUploadCRC();
    m_solo_bass_mix_program = (crc == SOLO_BASS_MIX_PROGRAM_CRC);
    m_counter_updated = now;
    INFO_LOG("[S573DIO] FPGA configured: {} bytes, crc32 0x{:08X}{}", m_stream.size(), crc,
             m_solo_bass_mix_program ? " (Solo Bass Mix program)" : "");
  }
}

u16 DigitalIOBoard::ReadRAM()
{
  u16 value = 0;
  if (m_ram_read_address < RAM_SIZE - 1)
    value = static_cast<u16>(m_ram[m_ram_read_address] | (m_ram[m_ram_read_address + 1] << 8));
  else
    LogUnsupported(false, REG_RAM_DATA, 0);

  m_ram_read_address = (m_ram_read_address + 2) & RAM_ADDRESS_MASK;
  return value;
}

void DigitalIOBoard::WriteRAM(u16 value)
{
  if (m_ram_write_address < RAM_SIZE - 1)
  {
    m_ram[m_ram_write_address] = static_cast<u8>(value);
    m_ram[m_ram_write_address + 1] = static_cast<u8>(value >> 8);
  }
  else
  {
    LogUnsupported(true, REG_RAM_DATA, value);
  }

  m_ram_write_address = (m_ram_write_address + 2) & RAM_ADDRESS_MASK;
}

void DigitalIOBoard::RestartStream(u64 now)
{
  m_stream_address = m_mpeg_start;
  m_stream_start = m_mpeg_start;
  m_stream_end = m_mpeg_end;
  m_stream_key1 = m_mpeg_keys[0];
  m_stream_key2 = m_mpeg_keys[1];
  m_stream_key3 = static_cast<u8>(m_mpeg_keys[2]);
  m_stream_word_bytes = 0;
  m_frame_counter = 0;
  m_counter_synced = false;
  m_counter_ticks = 0;
  m_counter_updated = now;
  LatchPlayCounterOffset();
  m_decoder.ResetPlayback();
}

bool DigitalIOBoard::IsStreaming() const
{
  return (m_fpga_control & CONTROL_STREAMING_ENABLE) != 0 && m_stream_address >= m_stream_start &&
         m_stream_address < m_stream_end;
}

void DigitalIOBoard::SetStreamControl(u16 value)
{
  if ((m_fpga_control & CONTROL_FRAME_COUNTER_ENABLE) && !(value & CONTROL_FRAME_COUNTER_ENABLE))
    m_frame_counter = 0;
  if (((m_fpga_control ^ value) & (CONTROL_MP3_ENABLE | CONTROL_STREAMING_ENABLE)) != 0)
    m_decoder.ResetPlayback();
  m_fpga_control = value;
  FeedDecoder();
}

u16 DigitalIOBoard::DecryptStreamWord(u16 data)
{
  static constexpr std::array<u8, 16> KEY_ORDER = {{15, 13, 14, 12, 11, 10, 9, 7, 8, 6, 5, 4, 3, 1, 2, 0}};
  static constexpr std::array<u8, 16> KEY3_ORDER = {{7, 0, 6, 1, 5, 2, 4, 3, 3, 4, 2, 5, 1, 6, 0, 7}};

  // The Solo Bass Mix program uses key 1 directly and rotates it left once per word.
  if (m_solo_bass_mix_program)
  {
    data = DecryptCommon(data, m_stream_key1);
    m_stream_key1 = static_cast<u16>((m_stream_key1 << 1) | (m_stream_key1 >> 15));
    return data;
  }

  data = DecryptCommon(data, SwapBits(m_stream_key1 ^ m_stream_key2, KEY_ORDER));
  data ^= SwapBits(m_stream_key3, KEY3_ORDER);

  if (((m_stream_key1 >> 14) ^ (m_stream_key1 >> 15)) & 1)
    m_stream_key2 = static_cast<u16>((m_stream_key2 << 1) | (m_stream_key2 >> 15));
  m_stream_key1 =
    static_cast<u16>((m_stream_key1 & 0x8000) | ((m_stream_key1 << 1) & 0x7ffe) | ((m_stream_key1 >> 14) & 1));
  m_stream_key3++;
  return data;
}

// The FPGA hands the decoder the decrypted stream, high byte of each word first, while the decoder asks for data.
void DigitalIOBoard::FeedDecoder()
{
  if (!(m_fpga_control & CONTROL_MP3_ENABLE))
    return;

  while (m_decoder.GetDemand() && (m_stream_word_bytes != 0 || IsStreaming()))
  {
    if (m_stream_word_bytes == 0)
    {
      const u16 word = (m_stream_address < RAM_SIZE - 1) ?
                         static_cast<u16>(m_ram[m_stream_address] | (m_ram[m_stream_address + 1] << 8)) :
                         0;
      const u16 data = DecryptStreamWord(word);
      m_stream_word = static_cast<u16>((data >> 8) | (data << 8));
      m_stream_address += 2;
      m_stream_word_bytes = 2;
    }
    m_decoder.WriteData(static_cast<u8>(m_stream_word));
    m_stream_word >>= 8;
    m_stream_word_bytes--;
  }
}

void DigitalIOBoard::GenerateAudioFrame(s32* left, s32* right, u64 now)
{
  if (m_state != ConfigState::Configured)
  {
    *left = 0;
    *right = 0;
    return;
  }

  FeedDecoder();

  // Once the last word of the stream has gone out, the FPGA drops streaming enable itself. An address or key written
  // afterwards only sets up the next stream, which does not play until the program enables streaming again.
  if ((m_fpga_control & CONTROL_STREAMING_ENABLE) && m_stream_word_bytes == 0 && m_stream_address >= m_stream_end)
    m_fpga_control &= ~CONTROL_STREAMING_ENABLE;

  switch (m_decoder.GenerateFrame(left, right))
  {
    case Arcade::MAS3507D::FrameEvent::Decoded:
      m_mpeg_status = static_cast<u16>((m_mpeg_status & ~STATUS_IDLE) | STATUS_PLAYING);
      if (!m_counter_synced)
      {
        m_counter_synced = true;
        m_counter_ticks = 0;
        m_counter_updated = now;
      }
      if (m_fpga_control & CONTROL_FRAME_COUNTER_ENABLE)
        m_frame_counter++;
      break;

    case Arcade::MAS3507D::FrameEvent::Starved:
      m_mpeg_status = static_cast<u16>((m_mpeg_status & ~STATUS_PLAYING) | STATUS_IDLE);
      break;

    default:
      break;
  }
}

void DigitalIOBoard::LatchPlayCounterOffset()
{
  if (!m_timing_offset_supported)
    return;

  const s32 milliseconds = std::clamp(ReadTimingOffsetSetting(), -500, 500);
  const s32 offset = milliseconds * static_cast<s32>(Arcade::MAS3507D::OUTPUT_RATE) / 1000;
  if (offset != m_counter_offset)
    INFO_LOG("[S573DIO] chart timing offset: {} ms", milliseconds);

  m_counter_offset = offset;
}

void DigitalIOBoard::UpdatePlayCounter(u64 now)
{
  // Only the Solo Bass Mix program's counter runs before the decoder's first frame sync.
  if (!m_counter_synced && !m_solo_bass_mix_program)
    return;
  m_counter_ticks += now - m_counter_updated;
  m_counter_updated = now;
}

u32 DigitalIOBoard::GetPlayCounter(u64 now)
{
  UpdatePlayCounter(now);
  return static_cast<u32>(m_counter_ticks * Arcade::MAS3507D::OUTPUT_RATE / m_ticks_per_second);
}

u16 DigitalIOBoard::ReadRegister(u32 offset, u64 now)
{
  switch (offset)
  {
    case REG_CONFIG_CONTROL:
    {
      u16 status = STATUS_PRESENT;
      if (m_state != ConfigState::Unconfigured)
        status |= STATUS_INIT;
      if (m_state == ConfigState::Configured)
        status |= STATUS_DONE;
      return status;
    }

    case REG_DS2401:
      if (m_has_identity)
        return m_identity.ReadLine(now) ? DS2401_BIT : 0;
      return m_identity_pulled_low ? 0 : DS2401_BIT; // nothing on the line but its pull-up

    default:
      break;
  }

  // Everything else is implemented by the configured FPGA.
  if (m_state != ConfigState::Configured)
  {
    LogUnsupported(false, offset, 0);
    return 0xffff;
  }

  switch (offset)
  {
    case REG_ID0:
      return 0x0000;
    case REG_ID1:
      return 0x0001;
    case REG_ID2:
    case REG_ID3:
    case REG_ID4:
      return 0x0000;
    case REG_MAGIC:
      return 0x1234;
    case REG_MPEG_START_HIGH:
      return static_cast<u16>(m_mpeg_start >> 16);
    case REG_MPEG_START_LOW:
      return static_cast<u16>(m_mpeg_start);
    case REG_MPEG_END_HIGH:
      return static_cast<u16>(m_mpeg_end >> 16);
    case REG_MPEG_END_LOW:
      return static_cast<u16>(m_mpeg_end);
    case REG_MPEG_FRAMES_OR_KEY1:
      return static_cast<u16>(m_frame_counter);
    case REG_MPEG_STATUS:
      return static_cast<u16>(m_mpeg_status | (m_decoder.GetDemand() ? STATUS_DEMAND : 0));
    case REG_STREAM_CONTROL:
      return IsStreaming() ? CONTROL_STREAMING : 0;
    case REG_PLAY_COUNTER_HIGH:
      return static_cast<u16>(m_counter_latch >> 16);
    case REG_PLAY_COUNTER_LOW:
      m_counter_latch = ApplyPlayCounterOffset(GetPlayCounter(now), m_counter_offset);
      return static_cast<u16>(m_counter_latch);
    case REG_PLAY_COUNTER_DELTA:
    {
      // The time played since the last update; the counter itself keeps its previous value.
      const u64 previous = m_counter_ticks;
      UpdatePlayCounter(now);
      const u64 updated = m_counter_ticks;
      m_counter_ticks = previous;
      const auto samples = [this](u64 ticks) {
        return static_cast<u32>(ticks * Arcade::MAS3507D::OUTPUT_RATE / m_ticks_per_second);
      };
      if (m_counter_offset == 0)
        return static_cast<u16>(samples(updated - previous));

      // The difference of the values the counter register reports.
      return static_cast<u16>(ApplyPlayCounterOffset(samples(updated), m_counter_offset) -
                              ApplyPlayCounterOffset(samples(previous), m_counter_offset));
    }
    case REG_NETWORK_DATA:
    case REG_NETWORK_OUT_SIZE:
    case REG_NETWORK_IN_SIZE:
      return 0x0000;
    case REG_MPEG_I2C:
      return static_cast<u16>((m_mpeg_control.GetSCL() ? 0x2000 : 0) | (m_mpeg_control.GetSDA() ? 0x1000 : 0));
    case REG_RAM_DATA:
      return ReadRAM();

    default:
      LogUnsupported(false, offset, 0);
      return 0xffff;
  }
}

void DigitalIOBoard::WriteRegister(u32 offset, u16 value, u64 now)
{
  switch (offset)
  {
    case REG_CONFIG_PORT:
      // Written with 0 around the configuration; no effect on the configuration state has been observed.
      DEV_LOG("[S573DIO] config port <- 0x{:04X}", value);
      m_config_port = value;
      return;

    case REG_CONFIG_CONTROL:
      // The game starts a configuration with 0x8000, 0xC000 and 0xF000. Taking bits 13 and 12 low clears the
      // FPGA (the program line) and raising all four lines releases it to receive the configuration stream.
      DEV_LOG("[S573DIO] config control <- 0x{:04X} (state {})", value, static_cast<u32>(m_state));
      m_config_control = value;
      if ((value & 0x3000) != 0x3000)
      {
        m_state = ConfigState::Unconfigured;
        m_solo_bass_mix_program = false;
        m_stream.clear();
        m_stream_bits = 0;
      }
      else if ((value & 0xf000) == 0xf000 && m_state == ConfigState::Unconfigured)
      {
        BeginReceiving();
      }
      return;

    case REG_CONFIG_DATA:
      if (m_state == ConfigState::Receiving)
        ReceiveConfigurationBit((value & 0x8000) != 0, now);
      return;

    case REG_RESET_LATCH:
      DEV_LOG("[S573DIO] reset latch <- 0x{:04X}", value);
      m_reset_latch = value;
      return;

    case REG_UNKNOWN_WRITE:
      return; // written by the boot loader whether or not a board is present

    case REG_OUTPUT_0:
      m_outputs[0] = static_cast<u16>((value >> 12) & 0x0f);
      return;
    case REG_OUTPUT_1:
      m_outputs[1] = static_cast<u16>((value >> 12) & 0x0f);
      return;
    case REG_OUTPUT_2:
      m_outputs[2] = static_cast<u16>((value >> 12) & 0x0f);
      return;
    case REG_OUTPUT_3:
      m_outputs[3] = static_cast<u16>((value >> 12) & 0x0f);
      return;
    case REG_OUTPUT_4:
      m_outputs[4] = static_cast<u16>((value >> 12) & 0x0f);
      return;
    case REG_OUTPUT_5:
      m_outputs[5] = static_cast<u16>((value >> 12) & 0x0f);
      return;
    case REG_OUTPUT_7:
      m_outputs[7] = static_cast<u16>((value >> 12) & 0x0f);
      return;

    case REG_DS2401:
      m_identity_pulled_low = (value & DS2401_BIT) != 0;
      if (m_has_identity)
        m_identity.SetHostDrive(m_identity_pulled_low, now);
      return;

    default:
      break;
  }

  if (m_state != ConfigState::Configured)
  {
    LogUnsupported(true, offset, value);
    return;
  }

  switch (offset)
  {
    case REG_NETWORK_ID:
      m_network_id = value;
      return;
    // Changing a stream address or key restarts the stream from its start with the new keys.
    case REG_MPEG_START_HIGH:
      m_mpeg_start = (m_mpeg_start & 0x0000ffff) | (static_cast<u32>(value) << 16);
      RestartStream(now);
      return;
    case REG_MPEG_START_LOW:
      m_mpeg_start = (m_mpeg_start & 0xffff0000) | value;
      RestartStream(now);
      return;
    case REG_MPEG_END_HIGH:
      m_mpeg_end = (m_mpeg_end & 0x0000ffff) | (static_cast<u32>(value) << 16);
      RestartStream(now);
      return;
    case REG_MPEG_END_LOW:
      m_mpeg_end = (m_mpeg_end & 0xffff0000) | value;
      RestartStream(now);
      return;
    case REG_MPEG_FRAMES_OR_KEY1:
      m_mpeg_keys[0] = value;
      RestartStream(now);
      return;
    case REG_MPEG_KEY2:
      m_mpeg_keys[1] = value;
      RestartStream(now);
      return;
    case REG_MPEG_KEY3:
      m_mpeg_keys[2] = static_cast<u8>(value);
      RestartStream(now);
      return;
    case REG_MPEG_I2C:
      m_mpeg_control.SetLines((value & 0x2000) != 0, (value & 0x1000) != 0);
      return;
    case REG_MPEG_STATUS:
      // Written 0x1000, 0, 0x1000 before the decoder's control port is used: its reset line.
      if ((value & 0x1000) == 0)
        m_mpeg_control.Reset();
      return;
    case REG_STREAM_CONTROL:
      SetStreamControl(value);
      return;
    case REG_PLAY_COUNTER_LOW:
      // Restarts the counter at zero. The standard program then holds it until the decoder's next frame sync.
      m_counter_synced = false;
      m_counter_ticks = 0;
      m_counter_updated = now;
      LatchPlayCounterOffset();
      return;
    case REG_RAM_WRITE_ADDRESS_HIGH:
      m_ram_write_address = (m_ram_write_address & 0x0000ffff) | ((static_cast<u32>(value) << 16) & RAM_ADDRESS_MASK);
      return;
    case REG_RAM_WRITE_ADDRESS_LOW:
      m_ram_write_address = (m_ram_write_address & 0xffff0000) | value;
      return;
    case REG_RAM_READ_ADDRESS_HIGH:
      m_ram_read_address = (m_ram_read_address & 0x0000ffff) | ((static_cast<u32>(value) << 16) & RAM_ADDRESS_MASK);
      return;
    case REG_RAM_READ_ADDRESS_LOW:
      m_ram_read_address = (m_ram_read_address & 0xffff0000) | value;
      return;
    case REG_RAM_DATA:
      WriteRAM(value);
      return;
    case REG_NETWORK_DATA:
      return; // no network is attached

    default:
      LogUnsupported(true, offset, value);
      return;
  }
}

bool MPEGDecoderControl::DoState(StateWrapper& sw)
{
  sw.Do(&m_scl);
  sw.Do(&m_sda_host);
  sw.Do(&m_sda_device);
  u8 phase = static_cast<u8>(m_phase);
  sw.Do(&phase);
  sw.Do(&m_address_valid);
  sw.Do(&m_reading);
  sw.Do(&m_ack_pending);
  sw.Do(&m_shift);
  sw.Do(&m_bit_count);
  sw.Do(&m_byte_count);
  u8 command = static_cast<u8>(m_command);
  if (sw.GetVersion() >= 75)
  {
    sw.Do(&m_subaddress);
    sw.Do(&command);
    sw.Do(&m_command_bytes);
    sw.Do(&m_io_address);
    sw.Do(&m_io_value);
    sw.Do(&m_io_count);
    sw.Do(&m_io_bank);
  }
  else if (sw.IsReading())
  {
    // An older state has no command in progress; the next START begins a new one.
    m_subaddress = 0;
    command = static_cast<u8>(Command::None);
    m_command_bytes = 0;
  }
  if (sw.IsReading())
  {
    if (phase > static_cast<u8>(Phase::MasterAck) || m_bit_count > 8 ||
        command > static_cast<u8>(Command::WriteMemory))
    {
      return false;
    }
    m_phase = static_cast<Phase>(phase);
    m_command = static_cast<Command>(command);
  }
  return !sw.HasError();
}

bool DigitalIOBoard::DoState(StateWrapper& sw)
{
  if (!m_mpeg_control.DoState(sw))
    return false;

  bool has_identity = m_has_identity;
  sw.Do(&has_identity);
  if (sw.HasError() || has_identity != m_has_identity || (m_has_identity && !m_identity.DoState(sw)))
    return false;
  sw.Do(&m_identity_pulled_low);

  u8 state = static_cast<u8>(m_state);
  sw.Do(&state);
  u32 stream_size = static_cast<u32>(m_stream.size());
  sw.Do(&stream_size);
  if (sw.IsReading())
  {
    if (sw.HasError() || state > static_cast<u8>(ConfigState::Configured) || stream_size > MAX_STREAM_BYTES)
      return false;
    m_state = static_cast<ConfigState>(state);
    m_stream.resize(stream_size);
  }
  sw.DoBytes(m_stream.data(), m_stream.size());
  if (sw.IsReading())
    m_solo_bass_mix_program = (m_state == ConfigState::Configured && GetUploadCRC() == SOLO_BASS_MIX_PROGRAM_CRC);
  sw.Do(&m_stream_byte);
  sw.Do(&m_stream_bits);
  sw.Do(&m_declared_bits);
  sw.Do(&m_header_valid);

  sw.Do(&m_config_port);
  sw.Do(&m_config_control);
  sw.Do(&m_reset_latch);
  sw.DoArray(m_outputs.data(), m_outputs.size());
  sw.Do(&m_network_id);
  sw.DoArray(m_mpeg_keys, std::size(m_mpeg_keys));
  sw.Do(&m_mpeg_start);
  sw.Do(&m_mpeg_end);
  sw.Do(&m_fpga_control);

  if (!m_decoder.DoState(sw))
    return false;
  sw.Do(&m_stream_address);
  sw.Do(&m_stream_start);
  sw.Do(&m_stream_end);
  sw.Do(&m_stream_key1);
  sw.Do(&m_stream_key2);
  sw.Do(&m_stream_key3);
  sw.Do(&m_stream_word);
  sw.Do(&m_stream_word_bytes);
  sw.Do(&m_mpeg_status);
  sw.Do(&m_frame_counter);

  sw.Do(&m_counter_synced);
  sw.Do(&m_counter_ticks);
  sw.Do(&m_counter_updated);
  sw.Do(&m_counter_latch);

  sw.Do(&m_ram_write_address);
  sw.Do(&m_ram_read_address);
  if (sw.IsReading())
    m_ram.resize(RAM_SIZE);
  sw.DoBytes(m_ram.data(), RAM_SIZE);
  // RAM addresses are kept within the address mask.
  if (sw.IsReading() &&
      (m_stream_bits >= 8 || m_stream_word_bytes > 2 || (m_ram_write_address & ~RAM_ADDRESS_MASK) != 0 ||
       (m_ram_read_address & ~RAM_ADDRESS_MASK) != 0))
  {
    return false;
  }
  return !sw.HasError();
}

} // namespace KonamiSystem573
