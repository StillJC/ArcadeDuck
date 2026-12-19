// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/types.h"

#include <array>
#include <span>
#include <string_view>

namespace Arcade {

constexpr u32 NUM_ARCADE_CONTROLLER_PORTS = 4;

enum class ArcadeControllerType : u8
{
  None,
  Arcade,
  Trackball,
  Lightgun,
  Driving,
  Tokimeki,
  Mahjong,
  Turntable,
};

enum class ArcadeJoystickMode : u8
{
  None,
  FourWay,
  EightWay,
};

struct ArcadeControllerTypeInfo
{
  ArcadeControllerType type;
  std::string_view name;
  std::string_view display_name;
  std::string_view artwork_key;
};

enum class ArcadeControlBindingKind : u8
{
  Button,
  Axis,
  Slider, // Persistent position moved by <key>Decrease / <key>Increase buttons
};

struct ArcadeControlLayoutBindingInfo
{
  std::string_view binding_key;
  std::string_view display_name;
  ArcadeControlBindingKind kind;
};

struct ArcadeControlLayoutInfo
{
  std::string_view layout_key;
  std::string_view display_name;
  ArcadeControllerType controller_type;
  ArcadeJoystickMode joystick_mode;
  std::span<const ArcadeControlLayoutBindingInfo> bindings;
};

struct ArcadeStickAxisInfo
{
  const char* key;
  const char* negative;
  const char* positive;
  bool x_axis;
};

inline constexpr std::array<ArcadeStickAxisInfo, 4> ARCADE_STICK_AXES = {{
  {"LeftStickX", "LeftStickLeft", "LeftStickRight", true},
  {"LeftStickY", "LeftStickUp", "LeftStickDown", false},
  {"RightStickX", "RightStickLeft", "RightStickRight", true},
  {"RightStickY", "RightStickUp", "RightStickDown", false},
}};

inline const ArcadeStickAxisInfo* GetArcadeStickAxisInfo(std::string_view key)
{
  for (const ArcadeStickAxisInfo& axis : ARCADE_STICK_AXES)
  {
    if (key == axis.key)
      return &axis;
  }
  return nullptr;
}

inline bool HasArcadeStickAxes(const ArcadeControlLayoutInfo* layout)
{
  if (layout && layout->controller_type == ArcadeControllerType::Arcade)
  {
    for (const ArcadeControlLayoutBindingInfo& binding : layout->bindings)
    {
      if (binding.kind == ArcadeControlBindingKind::Axis && GetArcadeStickAxisInfo(binding.binding_key))
        return true;
    }
  }
  return false;
}

inline bool HasArcadeDial(const ArcadeControlLayoutInfo* layout)
{
  if (layout && layout->controller_type == ArcadeControllerType::Arcade)
  {
    for (const ArcadeControlLayoutBindingInfo& binding : layout->bindings)
    {
      if (binding.kind == ArcadeControlBindingKind::Axis && binding.binding_key == "TrackballX")
        return true;
    }
  }
  return false;
}

inline const char* GetArcadePedalButtonKey(std::string_view layout, std::string_view key)
{
  // The AplaRail master controller is a position lever, not a pedal.
  if (layout == "aplarail")
    return nullptr;
  if (key == "Accelerator")
    return "AcceleratorButton";
  if (key == "Brake")
    return "BrakeButton";
  if (key == "Clutch")
    return "ClutchButton";
  return nullptr;
}

struct ArcadePortProfile
{
  ArcadeControllerType controller_type;
  ArcadeJoystickMode joystick_mode;
  std::string_view game_layout_key;
};

struct ArcadeGameControlProfile
{
  std::string_view game_id;
  std::array<ArcadePortProfile, NUM_ARCADE_CONTROLLER_PORTS> ports;
};

std::span<const ArcadeControllerTypeInfo> GetArcadeControllerTypeInfos();
const ArcadeControllerTypeInfo* GetArcadeControllerTypeInfo(ArcadeControllerType type);

std::span<const ArcadeControlLayoutInfo> GetArcadeControlLayoutInfos();
const ArcadeControlLayoutInfo* GetArcadeControlLayoutInfo(std::string_view layout_key);

const ArcadeGameControlProfile* GetArcadeGameControlProfile(std::string_view game_id);

} // namespace Arcade
