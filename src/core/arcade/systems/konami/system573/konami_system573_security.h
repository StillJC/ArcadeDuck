// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/types.h"

#include <array>
#include <optional>
#include <span>

class Error;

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

} // namespace KonamiSystem573
