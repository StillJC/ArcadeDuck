// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/types.h"

#include <array>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

class Error;
class StateWrapper;

namespace KonamiSystem573 {

enum class SecurityDeviceType : u8
{
  None = 0,
  X76F041,
  X76F100,
  ZS01,
};

// A DS2401 serial number as stored in the set: the byte the device transmits last (its CRC) comes first and
// the family code comes last.
using DS2401Serial = std::array<u8, 8>;

inline constexpr u32 X76F041_IMAGE_SIZE = 0x224;
inline constexpr u32 X76F100_IMAGE_SIZE = 0x84;
inline constexpr u32 ZS01_IMAGE_SIZE = 0x8c;

// Persistence stores each cassette's complete device image in the raw layout of the set's dump, so a saved file
// is the dump with its writable parts changed: X76F041 0x224 bytes (response to reset 4, three passwords of 8,
// configuration registers 8, array 512), X76F100 0x84 (response 4, two passwords of 8, array 112) and ZS01 0x8c
// (response 4, command key 8, data key 8, configuration registers 8, array 112). The response to reset (and the
// ZS01 command key) never change and identify the cassette. Transient protocol state is not stored, nor is the
// X76F100 failed-attempt counter, which the dump has no field for.
[[nodiscard]] constexpr u32 GetSecurityImageSize(SecurityDeviceType type)
{
  switch (type)
  {
    case SecurityDeviceType::X76F041:
      return X76F041_IMAGE_SIZE;
    case SecurityDeviceType::X76F100:
      return X76F100_IMAGE_SIZE;
    case SecurityDeviceType::ZS01:
      return ZS01_IMAGE_SIZE;
    default:
      return 0;
  }
}

// Dallas/Maxim 1-Wire CRC (x^8 + x^5 + x^4 + 1, LSB first) as used by the DS2401 ROM.
[[nodiscard]] u8 ComputeOneWireCRC(std::span<const u8> data);

// Whether the serial has the DS2401 family code and a matching ROM CRC.
[[nodiscard]] bool IsValidDS2401Serial(const DS2401Serial& serial);

// DS2401 silicon serial number on a single open-drain 1-Wire line.
//
// The device is timed by the emulated clock. The host presents its drive of the line together with the time of
// the change, and the line is evaluated lazily: a low period of at least RESET_LOW_US is a reset pulse, shorter
// lows are write slots (a low that ends before WRITE_ONE_MAX_US is a 1), and in the data phase every falling
// edge starts a read slot in which a 0 bit holds the line low for READ_LOW_US.
class DS2401
{
public:
  static constexpr u32 RESET_LOW_US = 300;
  static constexpr u32 WRITE_ONE_MAX_US = 30;
  static constexpr u32 PRESENCE_DELAY_US = 30;
  static constexpr u32 PRESENCE_LOW_US = 120;
  static constexpr u32 READ_LOW_US = 30;
  // Longest host gap between falling edges inside a transaction is the reset pulse plus the presence wait (~1.3 ms).
  static constexpr u32 LINE_BUSY_US = 2000;
  static constexpr u8 COMMAND_READ_ROM = 0x33;
  static constexpr u8 COMMAND_READ_ROM_LEGACY = 0x0f;

  // 'name' identifies the device in log messages (the console has several).
  void Initialize(const DS2401Serial& serial, u64 ticks_per_second, std::string_view name = "DS2401");
  void Reset();

  // 'pull_low' is the host's drive of the line.
  void SetHostDrive(bool pull_low, u64 now);

  // Level of the line, true when high.
  [[nodiscard]] bool ReadLine(u64 now);

  // Whether the host may be in the middle of a transaction: it is driving the line low, or its last falling edge was
  // less than LINE_BUSY_US ago. The host times its slots with CPU polling loops, so the emulator must not stall the
  // CPU for long while this is true.
  [[nodiscard]] bool IsTransactionActive(u64 now) const
  {
    return m_host_low || (now - m_fall_time) < MicrosecondsToTicks(LINE_BUSY_US);
  }

  bool DoState(StateWrapper& sw);

private:
  enum class Phase : u8
  {
    Idle,
    Presence,
    Command,
    ReadROM,
  };

  void Settle(u64 now);

  [[nodiscard]] u64 MicrosecondsToTicks(u32 us) const { return (static_cast<u64>(us) * m_ticks_per_second) / 1000000; }

  std::array<u8, 8> m_rom{}; // transmission order: family code first
  std::string m_name;
  u64 m_ticks_per_second = 1;
  Phase m_phase = Phase::Idle;
  bool m_host_low = false;
  u64 m_fall_time = 0;
  u64 m_presence_start = 0;
  u64 m_presence_end = 0;
  u8 m_command = 0;
  u8 m_bit_count = 0;
  u8 m_rom_bit = 0;
  bool m_slot_low = false;
  u64 m_slot_end = 0;
};

// Pin-level front end shared by the serial secure memories (X76F041, X76F100 and ZS01).
//
// All of them are selected by an active-low CS, answer a rising RST with a four byte response, and exchange
// bytes MSB first with an acknowledge bit like an I2C device. A START (SDA falling while SCL is high) begins
// a transaction and a STOP ends it. The device is open-drain: GetData() is the level the device presents, which
// is high whenever it is not driving the line low.
//
// Bytes are received on SCL rising edges. The device drives its acknowledge and presents each outgoing bit on
// SCL falling edges, so the host can sample the line while SCL is high.
//
// The concrete devices supply the byte-level behaviour through the protected hooks.
class SecureSerialDevice
{
public:
  virtual ~SecureSerialDevice() = default;

  // Pin levels (true = high). CS is active low.
  void SetChipSelect(bool level);
  void SetReset(bool level);
  void SetClock(bool level);
  void SetData(bool level);

  [[nodiscard]] bool GetData() const { return !m_selected || !m_pulled_low; }

  // Returns the pins and any transaction in progress to their power-on state.
  void ResetBus();

  // The complete device image in the raw layout of the set's cassette dump.
  [[nodiscard]] virtual std::span<const u8> GetImage() const = 0;
  [[nodiscard]] bool IsDirty() const { return m_dirty; }
  void ClearDirty() { m_dirty = false; }

  // Bus and command state. The memory image is persistent and matched by fingerprint instead.
  bool DoState(StateWrapper& sw);

protected:
  enum class Direction : u8
  {
    Receive,  // the device expects more bytes from the host
    Transmit, // the device sends bytes to the host
    Hold,     // nothing more is exchanged until the next START or STOP
  };

  enum class ResponseOrder : u8
  {
    LSBFirstRepeating, // X76F041/X76F100: bits are sent LSB first and the response repeats
    MSBFirstOnce,      // ZS01: bits are sent MSB first, once
  };

  explicit SecureSerialDevice(ResponseOrder order) : m_response_order(order) {}

  [[nodiscard]] virtual std::span<const u8, 4> GetResponseToReset() const = 0;

  // A START condition. The returned direction applies to the next byte.
  virtual Direction OnStart() = 0;
  // Whether a STOP condition ends the transaction. Deselection and reset always do.
  [[nodiscard]] virtual bool StopEndsTransaction() const { return true; }
  // The transaction ends: abandon it and forget authorisation.
  virtual void OnStop() = 0;
  // A byte has been received; returns whether the device acknowledges it.
  virtual bool OnReceivedByte(u8 value) = 0;
  // The direction after a received byte has been acknowledged (or refused).
  [[nodiscard]] virtual Direction GetDirection() const = 0;
  // The next byte to send.
  virtual u8 GetTransmitByte() = 0;
  // The host has answered a sent byte; returns what follows.
  virtual Direction OnTransmitAcknowledge(bool acknowledged) = 0;

  void MarkDirty() { m_dirty = true; }

  // The command state of the device behind the bus.
  virtual bool DoDeviceState(StateWrapper& sw) = 0;

private:
  enum class Phase : u8
  {
    Idle,
    Receive,
    AckPrepare,
    Ack,
    PrimeTransmit,
    Transmit,
    MasterAck,
    Hold,
    ResponseToReset,
    ResponseDone,
  };

  void ClockRising();
  void ClockFalling();
  void EnterDirection(Direction direction);
  void BeginTransmitByte();
  void Start();
  void EndTransaction();

  ResponseOrder m_response_order;
  bool m_selected = false;
  bool m_reset_line = false;
  bool m_clock = false;
  bool m_data_in = false;
  bool m_pulled_low = false;
  bool m_dirty = false;
  Phase m_phase = Phase::Idle;
  u8 m_shift = 0;
  u8 m_bit_count = 0;
  bool m_pending_ack = false;
  u8 m_transmit_byte = 0;
  u8 m_transmit_bit = 0;
  Direction m_after_master_ack = Direction::Hold;
  u8 m_response_byte = 0;
  u8 m_response_bit = 0;
};

// Xicor X76F041: 4 Kbit secure serial flash.
//
// Image layout (0x224 bytes): response to reset (4), write password (8), read password (8), configuration
// password (8), configuration registers (8: BCR1, BCR2, CR, RR, RC and three unused), array (512).
class X76F041 final : public SecureSerialDevice
{
public:
  X76F041();

  // 'image' must be X76F041_IMAGE_SIZE bytes.
  void LoadImage(std::span<const u8> image);

  [[nodiscard]] std::span<const u8> GetImage() const override { return m_image; }

  static constexpr u32 RESPONSE_OFFSET = 0;
  static constexpr u32 WRITE_PASSWORD_OFFSET = 4;
  static constexpr u32 READ_PASSWORD_OFFSET = 12;
  static constexpr u32 CONFIG_PASSWORD_OFFSET = 20;
  static constexpr u32 REGISTERS_OFFSET = 28;
  static constexpr u32 ARRAY_OFFSET = 36;
  static constexpr u32 ARRAY_SIZE = 512;
  static constexpr u32 PASSWORD_SIZE = 8;
  static constexpr u32 PAGE_SIZE = 8;

  static constexpr u8 REG_BCR1 = 0;
  static constexpr u8 REG_BCR2 = 1;
  static constexpr u8 REG_CR = 2;
  static constexpr u8 REG_RR = 3;
  static constexpr u8 REG_RC = 4;

protected:
  std::span<const u8, 4> GetResponseToReset() const override { return std::span<const u8, 4>(m_image.data(), 4); }
  Direction OnStart() override;
  void OnStop() override;
  bool OnReceivedByte(u8 value) override;
  Direction GetDirection() const override;
  u8 GetTransmitByte() override;
  Direction OnTransmitAcknowledge(bool acknowledged) override;
  bool DoDeviceState(StateWrapper& sw) override;

private:
  enum class Phase : u8
  {
    Idle,
    Command,
    Address,
    Password,
    VerifyPassword,
    ReadArray,
    ReadRegisters,
    WritePage,
    WriteStream,
    WriteRegisters,
    ProgramPassword,
    ClearPassword,
    MassFill,
  };

  [[nodiscard]] u8& Reg(u8 index) { return m_image[REGISTERS_OFFSET + index]; }
  [[nodiscard]] u8 Reg(u8 index) const { return m_image[REGISTERS_OFFSET + index]; }
  [[nodiscard]] std::span<u8, 8> PasswordSlot(u32 offset) { return std::span<u8, 8>(&m_image[offset], 8); }
  [[nodiscard]] u32 PasswordOffsetForAccess() const;
  [[nodiscard]] u32 ArrayIndex(u32 running) const;
  [[nodiscard]] u8 SectorControl() const;
  [[nodiscard]] bool RetryLimitReached() const;
  bool AcceptAddress(u8 address);
  void BeginAuthorised();
  void ProcessPasswordFinished();
  bool CommitPage();

  std::array<u8, X76F041_IMAGE_SIZE> m_image{};
  Phase m_phase = Phase::Idle;
  u8 m_command = 0;
  u8 m_address = 0;
  u32 m_index = 0;
  bool m_password_accepted = false;
  std::array<u8, 16> m_buffer{};
};

// Xicor X76F100: 1 Kbit secure serial flash with separate read and write passwords.
//
// Image layout (0x84 bytes): response to reset (4), write password (8), read password (8), array (112).
class X76F100 final : public SecureSerialDevice
{
public:
  X76F100();

  // 'image' must be X76F100_IMAGE_SIZE bytes.
  void LoadImage(std::span<const u8> image);

  [[nodiscard]] std::span<const u8> GetImage() const override { return m_image; }

  static constexpr u32 WRITE_PASSWORD_OFFSET = 4;
  static constexpr u32 READ_PASSWORD_OFFSET = 12;
  static constexpr u32 ARRAY_OFFSET = 20;
  static constexpr u32 ARRAY_SIZE = 112;
  static constexpr u32 BLOCK_SIZE = 8;

protected:
  std::span<const u8, 4> GetResponseToReset() const override { return std::span<const u8, 4>(m_image.data(), 4); }
  Direction OnStart() override;
  void OnStop() override;
  bool OnReceivedByte(u8 value) override;
  Direction GetDirection() const override;
  u8 GetTransmitByte() override;
  Direction OnTransmitAcknowledge(bool acknowledged) override;
  bool DoDeviceState(StateWrapper& sw) override;

private:
  enum class Phase : u8
  {
    Idle,
    Command,
    Password,
    VerifyPassword,
    ReadArray,
    WriteBlock,
  };

  [[nodiscard]] bool IsReadCommand() const;
  [[nodiscard]] std::span<const u8> SelectedPassword() const;

  std::array<u8, X76F100_IMAGE_SIZE> m_image{};
  Phase m_phase = Phase::Idle;
  u8 m_command = 0;
  u32 m_index = 0;
  bool m_password_accepted = false;
  u8 m_failed_attempts = 0;
  std::array<u8, 8> m_buffer{};
};

// Konami ZS01 ("NS2K001"): a microcontroller that emulates a secure memory. Every transaction is one 12-byte
// command frame from the host followed by one 12-byte response frame. Frames are scrambled with 8-byte keys
// and protected by a CRC-16, so the exchange is only meaningful to a host that knows the keys.
//
// Image layout (0x8c bytes): response to reset (4), command key (8), data key (8), configuration registers (8:
// four general purpose, RR, RC and two unused), array (112).
//
// Unlike the X76F parts the host's data line is a separate wire (control register bit 6) from the device's
// data output (the security SDA input), so SetData() carries the host-to-device line only.
class ZS01 final : public SecureSerialDevice
{
public:
  ZS01();

  // 'image' must be ZS01_IMAGE_SIZE bytes. 'serial' is the DS2401 on the same cassette, which the device can
  // report to the host.
  void LoadImage(std::span<const u8> image, const std::optional<DS2401Serial>& serial);

  [[nodiscard]] std::span<const u8> GetImage() const override { return m_image; }

  static constexpr u32 COMMAND_KEY_OFFSET = 4;
  static constexpr u32 DATA_KEY_OFFSET = 12;
  static constexpr u32 REGISTERS_OFFSET = 20;
  static constexpr u32 ARRAY_OFFSET = 28;
  static constexpr u32 ARRAY_SIZE = 112;
  static constexpr u32 FRAME_SIZE = 12;
  static constexpr u32 BLOCK_SIZE = 8;

  static constexpr u8 REG_RR = 4;
  static constexpr u8 REG_RC = 5;

  static constexpr u8 STATUS_OK = 0x00;
  static constexpr u8 STATUS_ERROR = 0x02;

  // Special block numbers of the command frame.
  static constexpr u8 BLOCK_SERIAL_ALT = 0xfc;
  static constexpr u8 BLOCK_SERIAL_OR_ERASE = 0xfd;
  static constexpr u8 BLOCK_REGISTERS = 0xfe;
  static constexpr u8 BLOCK_DATA_KEY = 0xff;

  // Frame transforms, exposed for the protocol tests.
  static u16 ComputeCRC(std::span<const u8> data);
  static void EncryptFrame(std::span<u8> frame, std::span<const u8, 8> key);
  static void DecryptFrame(std::span<u8> frame, std::span<const u8, 8> key);
  static void DecryptPayload(std::span<u8> payload, std::span<const u8, 8> key, u8 seed);

protected:
  std::span<const u8, 4> GetResponseToReset() const override { return std::span<const u8, 4>(m_image.data(), 4); }
  Direction OnStart() override;
  // The device has no STOP condition: the host ends a response by acknowledging its last byte.
  bool StopEndsTransaction() const override { return false; }
  void OnStop() override;
  bool OnReceivedByte(u8 value) override;
  Direction GetDirection() const override;
  u8 GetTransmitByte() override;
  Direction OnTransmitAcknowledge(bool acknowledged) override;
  bool DoDeviceState(StateWrapper& sw) override;

private:
  enum class Phase : u8
  {
    Idle,
    Command,
    Response,
  };

  void ProcessFrame();

  std::array<u8, ZS01_IMAGE_SIZE> m_image{};
  std::optional<DS2401Serial> m_serial;
  Phase m_phase = Phase::Idle;
  u32 m_index = 0;
  std::array<u8, FRAME_SIZE> m_command{};
  std::array<u8, FRAME_SIZE> m_response{};
  std::array<u8, 8> m_response_key{};
  u8 m_payload_seed = 0;
};

// The cassette plugged into the security connector: one secure serial memory and, on cassettes that have
// one, a DS2401. Only the lines the cassette type uses are routed to the devices.
//
// Security latch (EXP1 + 0x6a0000): D0 SDA, D1 SCL, D2 CS, D3 RST, D4 DS2401 pull-down. Cassettes with a ZS01
// take the host's SDA from bit 6 of the control register (active low) instead of D0.
class Cassette
{
public:
  static constexpr u16 LATCH_SDA = 0x0001;
  static constexpr u16 LATCH_SCL = 0x0002;
  static constexpr u16 LATCH_CS = 0x0004;
  static constexpr u16 LATCH_RST = 0x0008;
  static constexpr u16 LATCH_ONE_WIRE = 0x0010;

  Cassette();
  ~Cassette();
  Cassette(Cassette&&) noexcept;
  Cassette& operator=(Cassette&&) noexcept;

  // 'image' is the device image (it must be GetSecurityImageSize(type) bytes) and 'serial' the DS2401 of the
  // cassette if it has one. An empty cassette (type None) has no devices.
  // 'name' identifies the cassette in log messages.
  [[nodiscard]] bool Initialize(SecurityDeviceType type, std::span<const u8> image,
                                const std::optional<DS2401Serial>& serial, u64 ticks_per_second, Error* error,
                                std::string_view name = "cassette");

  [[nodiscard]] SecurityDeviceType GetType() const { return m_type; }
  [[nodiscard]] bool HasMemory() const { return m_memory != nullptr; }
  [[nodiscard]] bool HasSerialNumber() const { return m_serial != nullptr; }

  void Reset();

  // Security latch write; 'value' is the whole 16-bit latch.
  void WriteLatch(u16 value, u64 now);
  // Level of the host's SDA wire for a ZS01 (control register bit 6, inverted).
  void WriteZS01Data(bool level);

  // The SDA level the cassette presents (security SDA input).
  [[nodiscard]] bool ReadData() const;
  // The 1-Wire line level seen by the host (true = high).
  [[nodiscard]] bool ReadSerialLine(u64 now);
  // Whether the host is in the middle of a DS2401 transaction (see DS2401::IsTransactionActive()).
  [[nodiscard]] bool IsSerialTransactionActive(u64 now) const { return m_serial && m_serial->IsTransactionActive(now); }

  [[nodiscard]] std::span<const u8> GetImage() const;
  [[nodiscard]] bool IsDirty() const;
  void ClearDirty();

  bool DoState(StateWrapper& sw);

private:
  [[nodiscard]] static bool IsCompatibleImage(SecurityDeviceType type, std::span<const u8> image);

  SecurityDeviceType m_type = SecurityDeviceType::None;
  std::unique_ptr<SecureSerialDevice> m_memory;
  std::unique_ptr<DS2401> m_serial;
  u16 m_latch = 0;
};

// Checks that a saved cassette image belongs to the same cassette as the image the set provides: the
// response to reset (and, for a ZS01, the fixed command key) never change.
[[nodiscard]] bool IsSameCassetteIdentity(SecurityDeviceType type, std::span<const u8> saved,
                                          std::span<const u8> original);

} // namespace KonamiSystem573
