// SPDX-FileCopyrightText: 2026 Batocera
// SPDX-License-Identifier: GPL-3.0-only

#pragma once
#include "input_source.h"
#include <optional>
#include <string>
#include <vector>

struct udev;
struct udev_monitor;

class SettingsInterface;

class EvdevRawInputSource final : public InputSource
{
public:
  EvdevRawInputSource();
  ~EvdevRawInputSource() override;

  bool Initialize(SettingsInterface& si, std::unique_lock<std::mutex>& settings_lock) override;
  void UpdateSettings(SettingsInterface& si, std::unique_lock<std::mutex>& settings_lock) override;
  bool ReloadDevices() override;
  void Shutdown() override;

  void PollEvents() override;
  std::vector<std::pair<std::string, std::string>> EnumerateDevices() override;
  std::vector<PointerDeviceInfo> EnumeratePointerDevices() override;
  bool SetPointerAbsolutePosition(std::string_view device, float x, float y) override;
  std::vector<InputBindingKey> EnumerateMotors() override;
  bool GetGenericBindingMapping(std::string_view device, GenericInputBindingMapping* mapping) override;
  void UpdateMotorState(InputBindingKey key, float intensity) override;
  void UpdateMotorState(InputBindingKey large_key, InputBindingKey small_key, float large_intensity,
                        float small_intensity) override;

  std::optional<InputBindingKey> ParseKeyString(std::string_view device, std::string_view binding) override;
  TinyString ConvertKeyToString(InputBindingKey key) override;
  TinyString ConvertKeyToIcon(InputBindingKey key) override;

private:
  struct DeviceInfo
  {
    std::string identifier;
    std::string devnode;
    std::string display_name;
  };

  struct MouseState
  {
    int fd = -1;
    std::string identifier;
    std::string display_name;
    u32 raw_mouse_slot = 0;
    u32 button_device_index = 0;
    bool absolute = false;
    s32 min_x = 0;
    s32 max_x = 1;
    s32 min_y = 0;
    s32 max_y = 1;
    s32 abs_x = 0;
    s32 abs_y = 0;
    bool abs_changed = false;
    s32 rel_x = 0;
    s32 rel_y = 0;
  };

  static std::vector<DeviceInfo> EnumerateEvdevMice(struct udev* udev);
  static bool OpenMouse(MouseState& mouse, const std::string& devnode);

  std::optional<u32> GetButtonDeviceIndex(std::string_view identifier);
  std::string GetButtonDeviceName(u32 index) const;
  bool OpenDevices();
  void CloseDevices();
  bool ProcessDeviceEvents(MouseState& mouse);
  void FlushMotion(MouseState& mouse);

  struct udev* m_udev = nullptr;
  struct udev_monitor* m_monitor = nullptr;

  // Retain disconnected identities so their bindings cannot move to another mouse.
  std::vector<std::string> m_button_devices;
  std::vector<MouseState> m_mice;
};
