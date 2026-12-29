// SPDX-FileCopyrightText: 2026 ArcadeDuck contributors
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/arcade_output.h"

#include <gtest/gtest.h>

#include <array>
#include <string_view>

namespace {

std::array<s32, 1> ReadOutput(std::string_view name)
{
  std::array<std::string_view, 1> names{name};
  std::array<s32, 1> values{};
  Arcade::Output::GetValues(names, values);
  return values;
}

TEST(ArcadeOutput, NativeOutputTakesPrecedenceOverCheatFallback)
{
  Arcade::Output::Reset();
  int owner = 0;
  Arcade::Output::SetValue("p1_recoil", 1, "Namco System 12 GUN I/F");
  Arcade::Output::SetCheatValue("p1_recoil", 0, &owner);
  EXPECT_EQ(ReadOutput("p1_recoil")[0], 1);
  Arcade::Output::Reset();
}

TEST(ArcadeOutput, NativeOutputCanClaimNameAfterCheatFallback)
{
  Arcade::Output::Reset();
  int owner = 0;
  Arcade::Output::SetCheatValue("p1_recoil", 1, &owner);
  Arcade::Output::SetValue("p1_recoil", 0, "Namco System 12 GUN I/F");
  Arcade::Output::SetCheatValue("p1_recoil", 1, &owner);
  Arcade::Output::ClearCheatValues(&owner);
  EXPECT_EQ(ReadOutput("p1_recoil")[0], 0);
  Arcade::Output::Reset();
}

TEST(ArcadeOutput, NativeOutputClaimsNameEvenWhenValueIsUnchanged)
{
  Arcade::Output::Reset();
  int owner = 0;
  Arcade::Output::SetCheatValue("p1_recoil", 0, &owner);
  Arcade::Output::SetValue("p1_recoil", 0, "Native board");
  Arcade::Output::SetCheatValue("p1_recoil", 1, &owner);
  EXPECT_EQ(ReadOutput("p1_recoil")[0], 0);
  Arcade::Output::Reset();
}

TEST(ArcadeOutput, CheatCleanupOnlyClearsValuesOwnedByThatCheat)
{
  Arcade::Output::Reset();
  int owner = 0;
  Arcade::Output::SetValue("native_lamp", 1, "Native board");
  Arcade::Output::SetCheatValue("fallback_recoil", 1, &owner);
  Arcade::Output::ClearCheatValues(&owner);
  EXPECT_EQ(ReadOutput("native_lamp")[0], 1);
  EXPECT_EQ(ReadOutput("fallback_recoil")[0], 0);
  Arcade::Output::Reset();
}

} // namespace
