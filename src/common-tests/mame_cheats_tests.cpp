// SPDX-FileCopyrightText: 2026 ArcadeDuck contributors
// SPDX-License-Identifier: GPL-3.0-only

#include "core/mame_cheats.h"

#include "common/error.h"

#include <gtest/gtest.h>

#include <string_view>

#include <string>
#include <string_view>

namespace {

constexpr std::string_view kRunCheat = R"xml(
<mamecheat version="1">
  <cheat desc="Test cheat" AUTOSTART_PLACEHOLDER>
    <script state="run">
      <action>0</action>
    </script>
  </cheat>
</mamecheat>
)xml";

bool Parse(std::string_view xml, MAMECheats::List* list, Error* error)
{
  return MAMECheats::ParseXML("mamecheats-test.xml", xml, list, error);
}

TEST(MAMECheats, AutostartTrueIsAcceptedForPersistentRunCheat)
{
  MAMECheats::List list;
  Error error;
  const std::string xml = std::string(kRunCheat);
  const std::string valid = xml.substr(0, xml.find("AUTOSTART_PLACEHOLDER")) +
                            "autostart=\"true\"" +
                            xml.substr(xml.find("AUTOSTART_PLACEHOLDER") + std::string("AUTOSTART_PLACEHOLDER").size());

  ASSERT_TRUE(Parse(valid, &list, &error)) << error.GetDescription();
  ASSERT_EQ(list.GetEntryCount(), 1u);
  EXPECT_TRUE(list.GetEntry(0).auto_start);
  EXPECT_TRUE(list.GetEntry(0).HasScript(MAMECheats::ScriptState::Run));
}

TEST(MAMECheats, MissingAutostartPreservesMAMEManualActivation)
{
  MAMECheats::List list;
  Error error;
  const std::string xml = std::string(kRunCheat);
  const std::string valid = xml.substr(0, xml.find(" AUTOSTART_PLACEHOLDER")) +
                            xml.substr(xml.find(" AUTOSTART_PLACEHOLDER") + std::string(" AUTOSTART_PLACEHOLDER").size());

  ASSERT_TRUE(Parse(valid, &list, &error)) << error.GetDescription();
  ASSERT_EQ(list.GetEntryCount(), 1u);
  EXPECT_FALSE(list.GetEntry(0).auto_start);
}

TEST(MAMECheats, AutostartFalseAndNumericAliasesAreAccepted)
{
  for (const std::string_view value : {"false", "0", "1"})
  {
    MAMECheats::List list;
    Error error;
    const std::string xml = std::string(kRunCheat);
    const std::string attribute = "autostart=\"" + std::string(value) + "\"";
    const std::string valid = xml.substr(0, xml.find("AUTOSTART_PLACEHOLDER")) + attribute +
                              xml.substr(xml.find("AUTOSTART_PLACEHOLDER") + std::string("AUTOSTART_PLACEHOLDER").size());
    ASSERT_TRUE(Parse(valid, &list, &error)) << error.GetDescription();
    ASSERT_EQ(list.GetEntryCount(), 1u);
    EXPECT_EQ(list.GetEntry(0).auto_start, value == "1");
  }
}

TEST(MAMECheats, InvalidAutostartValueIsRejected)
{
  MAMECheats::List list;
  Error error;
  const std::string xml = std::string(kRunCheat);
  const std::string invalid = xml.substr(0, xml.find("AUTOSTART_PLACEHOLDER")) +
                              "autostart=\"sometimes\"" +
                              xml.substr(xml.find("AUTOSTART_PLACEHOLDER") + std::string("AUTOSTART_PLACEHOLDER").size());
  EXPECT_FALSE(Parse(invalid, &list, &error));
  EXPECT_NE(error.GetDescription().find("invalid 'autostart' value"), std::string::npos);
}

TEST(MAMECheats, AutostartRequiresRunScript)
{
  constexpr std::string_view xml = R"xml(
<mamecheat version="1">
  <cheat desc="Invalid one-shot" autostart="true">
    <script state="on"><action>0</action></script>
  </cheat>
</mamecheat>
)xml";
  MAMECheats::List list;
  Error error;
  EXPECT_FALSE(Parse(xml, &list, &error));
  EXPECT_NE(error.GetDescription().find("requires a script with state='run'"), std::string::npos);
}

TEST(MAMECheats, ExistingFormattedMAMEOutputRemainsValid)
{
  constexpr std::string_view xml = R"xml(
<mamecheat version="1">
  <cheat desc="Existing MAME output">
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
  EXPECT_FALSE(list.GetEntry(0).auto_start);
  EXPECT_TRUE(list.GetEntry(0).HasScript(MAMECheats::ScriptState::Run));
}

} // namespace
