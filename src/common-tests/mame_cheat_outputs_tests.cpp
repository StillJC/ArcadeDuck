// SPDX-FileCopyrightText: 2026 ArcadeDuck contributors
// SPDX-License-Identifier: GPL-3.0-only

#include "core/mame_cheats.h"

#include "common/error.h"

#include <gtest/gtest.h>

#include <string>
#include <string_view>

namespace {

bool Parse(std::string_view xml, MAMECheats::List* list, Error* error)
{
  return MAMECheats::ParseXML("mame-cheat-outputs-test.xml", xml, list, error);
}

TEST(MAMECheats, NamedCabinetOutputParsesOneArgument)
{
  constexpr std::string_view xml = R"xml(
<mamecheat version="1">
  <cheat desc="Cabinet output">
    <script state="run">
      <output name="p1_recoil"><argument>1</argument></output>
    </script>
  </cheat>
</mamecheat>
)xml";
  MAMECheats::List list;
  Error error;
  ASSERT_TRUE(Parse(xml, &list, &error)) << error.GetDescription();
  ASSERT_EQ(list.GetEntryCount(), 1u);
  const MAMECheats::Script* script = list.GetEntry(0).GetScript(MAMECheats::ScriptState::Run);
  ASSERT_NE(script, nullptr);
  ASSERT_EQ(script->entries.size(), 1u);
  EXPECT_EQ(script->entries[0].output_name, "p1_recoil");
  EXPECT_TRUE(script->entries[0].format.empty());
}

TEST(MAMECheats, NamedOutputRejectsMissingOrMultipleArguments)
{
  for (const std::string_view arguments : {"", "<argument>1</argument><argument>0</argument>"})
  {
    const std::string xml = std::string(R"xml(
<mamecheat version="1">
  <cheat desc="Bad cabinet output">
    <script state="run"><output name="p1_recoil">)xml") +
      std::string(arguments) + R"xml(</output></script>
  </cheat>
</mamecheat>
)xml";
    MAMECheats::List list;
    Error error;
    EXPECT_FALSE(Parse(xml, &list, &error));
  }
}

TEST(MAMECheats, NamedOutputRejectsInvalidName)
{
  constexpr std::string_view xml = R"xml(
<mamecheat version="1">
  <cheat desc="Bad cabinet output">
    <script state="run">
      <output name="p1 recoil"><argument>1</argument></output>
    </script>
  </cheat>
</mamecheat>
)xml";
  MAMECheats::List list;
  Error error;
  EXPECT_FALSE(Parse(xml, &list, &error));
}

TEST(MAMECheats, NamedOutputValidatesOptionalMAMEFormat)
{
  constexpr std::string_view xml = R"xml(
<mamecheat version="1">
  <cheat desc="Bad formatted cabinet output">
    <script state="run">
      <output name="p1_recoil" format="%q"><argument>1</argument></output>
    </script>
  </cheat>
</mamecheat>
)xml";
  MAMECheats::List list;
  Error error;
  EXPECT_FALSE(Parse(xml, &list, &error));
}

TEST(MAMECheats, LegacyFormattedOutputRemainsSupported)
{
  constexpr std::string_view xml = R"xml(
<mamecheat version="1">
  <cheat desc="Legacy formatted output">
    <script state="run">
      <output format="%d"><argument>1</argument></output>
    </script>
  </cheat>
</mamecheat>
)xml";
  MAMECheats::List list;
  Error error;
  ASSERT_TRUE(Parse(xml, &list, &error)) << error.GetDescription();
  ASSERT_EQ(list.GetEntryCount(), 1u);
  const MAMECheats::Script* script = list.GetEntry(0).GetScript(MAMECheats::ScriptState::Run);
  ASSERT_NE(script, nullptr);
  ASSERT_EQ(script->entries.size(), 1u);
  EXPECT_TRUE(script->entries[0].output_name.empty());
  EXPECT_EQ(script->entries[0].format, "%d");
}

} // namespace
