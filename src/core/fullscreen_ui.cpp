// SPDX-FileCopyrightText: 2019-2024 Connor McLaughlin <stenzek@gmail.com>
// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only
//
// Modified for ArcadeDuck by StillJC, 2026.

#include "fullscreen_ui.h"
#include "achievements.h"
#include "arcade/arcade_control_registry.h"
#include "arcade/arcade_bemanitools.h"
#include "arcade/arcade_database.h"
#include "arcade/arcade_machine_handler.h"
#include "arcade/arcade_save_state.h"
#include "arcade/devices/jvs/namco_cyberlead.h"
#include "arcade/systems/konami/system573/konami_system573.h"
#include "game_list.h"
#include "gpu.h"
#include "host.h"
#include "settings.h"
#include "system.h"

#include "scmversion/arcadeduck_version.h"
#include "scmversion/scmversion.h"

#include "util/gpu_device.h"
#include "util/imgui_fullscreen.h"
#include "util/imgui_manager.h"
#include "util/ini_settings_interface.h"
#include "util/input_manager.h"
#include "util/postprocessing.h"

#include "common/error.h"
#include "common/file_system.h"
#include "common/log.h"
#include "common/path.h"
#include "common/small_string.h"
#include "common/string_util.h"
#include "common/timer.h"

#include "IconsFontAwesome5.h"
#include "IconsPromptFont.h"
#include "fmt/chrono.h"
#include "imgui.h"
#include "imgui_internal.h"

#include <algorithm>
#include <atomic>
#include <bitset>
#include <cctype>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

Log_SetChannel(FullscreenUI);

#define TR_CONTEXT "FullscreenUI"

namespace {
template<size_t L>
class IconStackString : public SmallStackString<L>
{
public:
  ALWAYS_INLINE IconStackString(const char* icon, const char* str)
  {
    SmallStackString<L>::format("{} {}", icon, Host::TranslateToStringView(TR_CONTEXT, str));
  }
  ALWAYS_INLINE IconStackString(const char* icon, const char* str, const char* suffix)
  {
    SmallStackString<L>::format("{} {}##{}", icon, Host::TranslateToStringView(TR_CONTEXT, str), suffix);
  }
};
} // namespace

#define FSUI_ICONSTR(icon, str) IconStackString<128>(icon, str).c_str()
#define FSUI_STR(str) Host::TranslateToString(TR_CONTEXT, str)
#define FSUI_CSTR(str) Host::TranslateToCString(TR_CONTEXT, str)
#define FSUI_VSTR(str) Host::TranslateToStringView(TR_CONTEXT, str)
#define FSUI_FSTR(str) fmt::runtime(Host::TranslateToStringView(TR_CONTEXT, str))
#define FSUI_NSTR(str) str

using ImGuiFullscreen::FocusResetType;
using ImGuiFullscreen::g_large_font;
using ImGuiFullscreen::g_layout_padding_left;
using ImGuiFullscreen::g_layout_padding_top;
using ImGuiFullscreen::g_medium_font;
using ImGuiFullscreen::LAYOUT_FOOTER_HEIGHT;
using ImGuiFullscreen::LAYOUT_LARGE_FONT_SIZE;
using ImGuiFullscreen::LAYOUT_MEDIUM_FONT_SIZE;
using ImGuiFullscreen::LAYOUT_MENU_BUTTON_HEIGHT;
using ImGuiFullscreen::LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY;
using ImGuiFullscreen::LAYOUT_MENU_BUTTON_X_PADDING;
using ImGuiFullscreen::LAYOUT_MENU_BUTTON_Y_PADDING;
using ImGuiFullscreen::LAYOUT_SCREEN_HEIGHT;
using ImGuiFullscreen::LAYOUT_SCREEN_WIDTH;
using ImGuiFullscreen::UIBackgroundColor;
using ImGuiFullscreen::UIBackgroundHighlightColor;
using ImGuiFullscreen::UIBackgroundLineColor;
using ImGuiFullscreen::UIBackgroundTextColor;
using ImGuiFullscreen::UIDisabledColor;
using ImGuiFullscreen::UIPrimaryColor;
using ImGuiFullscreen::UIPrimaryDarkColor;
using ImGuiFullscreen::UIPrimaryLightColor;
using ImGuiFullscreen::UIPrimaryLineColor;
using ImGuiFullscreen::UIPrimaryTextColor;
using ImGuiFullscreen::UISecondaryColor;
using ImGuiFullscreen::UISecondaryStrongColor;
using ImGuiFullscreen::UISecondaryTextColor;
using ImGuiFullscreen::UISecondaryWeakColor;
using ImGuiFullscreen::UITextHighlightColor;

using ImGuiFullscreen::ActiveButton;
using ImGuiFullscreen::AddNotification;
using ImGuiFullscreen::BeginFullscreenColumns;
using ImGuiFullscreen::BeginFullscreenColumnWindow;
using ImGuiFullscreen::BeginFullscreenWindow;
using ImGuiFullscreen::BeginHorizontalMenu;
using ImGuiFullscreen::BeginMenuButtons;
using ImGuiFullscreen::BeginNavBar;
using ImGuiFullscreen::CenterImage;
using ImGuiFullscreen::CloseChoiceDialog;
using ImGuiFullscreen::CloseFileSelector;
using ImGuiFullscreen::CreateTextureFromImage;
using ImGuiFullscreen::DefaultActiveButton;
using ImGuiFullscreen::DrawShadowedText;
using ImGuiFullscreen::EndFullscreenColumns;
using ImGuiFullscreen::EndFullscreenColumnWindow;
using ImGuiFullscreen::EndFullscreenWindow;
using ImGuiFullscreen::EndHorizontalMenu;
using ImGuiFullscreen::EndMenuButtons;
using ImGuiFullscreen::EndNavBar;
using ImGuiFullscreen::EnumChoiceButton;
using ImGuiFullscreen::FloatingButton;
using ImGuiFullscreen::ForceKeyNavEnabled;
using ImGuiFullscreen::GetCachedTexture;
using ImGuiFullscreen::GetCachedTextureAsync;
using ImGuiFullscreen::GetPlaceholderTexture;
using ImGuiFullscreen::HorizontalMenuItem;
using ImGuiFullscreen::IsFocusResetFromWindowChange;
using ImGuiFullscreen::IsFocusResetQueued;
using ImGuiFullscreen::IsGamepadInputSource;
using ImGuiFullscreen::LayoutScale;
using ImGuiFullscreen::LoadTexture;
using ImGuiFullscreen::MenuButton;
using ImGuiFullscreen::MenuButtonFrame;
using ImGuiFullscreen::MenuButtonWithoutSummary;
using ImGuiFullscreen::MenuButtonWithValue;
using ImGuiFullscreen::MenuHeading;
using ImGuiFullscreen::MenuHeadingButton;
using ImGuiFullscreen::MenuImageButton;
using ImGuiFullscreen::ModAlpha;
using ImGuiFullscreen::MulAlpha;
using ImGuiFullscreen::NavButton;
using ImGuiFullscreen::NavImageButton;
using ImGuiFullscreen::NavTab;
using ImGuiFullscreen::NavTitle;
using ImGuiFullscreen::OpenChoiceDialog;
using ImGuiFullscreen::OpenConfirmMessageDialog;
using ImGuiFullscreen::OpenFileSelector;
using ImGuiFullscreen::OpenInputStringDialog;
using ImGuiFullscreen::PopPrimaryColor;
using ImGuiFullscreen::PushPrimaryColor;
using ImGuiFullscreen::QueueResetFocus;
using ImGuiFullscreen::RangeButton;
using ImGuiFullscreen::ResetFocusHere;
using ImGuiFullscreen::RightAlignNavButtons;
using ImGuiFullscreen::SetFullscreenFooterText;
using ImGuiFullscreen::ShowToast;
using ImGuiFullscreen::ThreeWayToggleButton;
using ImGuiFullscreen::ToggleButton;
using ImGuiFullscreen::WantsToCloseMenu;

namespace FullscreenUI {
enum class MainWindowType
{
  None,
  Landing,
  Exit,
  GameList,
  Settings,
  PauseMenu,
  Cheats,
  Achievements,
  Leaderboards,
};

enum class PauseSubMenu
{
  None,
  Exit,
  Achievements,
};

enum class SettingsPage
{
  Summary,
  Interface,
  GameList,
  Folders,
  Machine,
  Emulation,
  Controls,
  Operator,
  MemoryCards,
  SystemLink,
  Hotkey,
  Graphics,
  PostProcessing,
  Audio,
  Achievements,
  Advanced,
  Count
};

enum class GameListView
{
  Grid,
  List,
  Count
};

struct PostProcessingStageInfo
{
  std::string name;
  std::vector<PostProcessing::ShaderOption> options;
};

//////////////////////////////////////////////////////////////////////////
// Main
//////////////////////////////////////////////////////////////////////////
static void PauseForMenuOpen(bool set_pause_menu_open);
static bool AreAnyDialogsOpen();
static void ClosePauseMenu();
static void OpenPauseSubMenu(PauseSubMenu submenu);
static void DrawLandingTemplate(ImVec2* menu_pos, ImVec2* menu_size);
static void DrawLandingWindow();
static void DrawExitWindow();
static void DrawPauseMenu();
static void DrawCheatsWindow();
static void ExitFullscreenAndOpenURL(std::string_view url);
static void CopyTextToClipboard(std::string title, std::string_view text);
static void DrawAboutWindow();
static void OpenAboutWindow();
static void FixStateIfPaused();
static void GetStandardSelectionFooterText(SmallStringBase& dest, bool back_instead_of_cancel);

static MainWindowType s_current_main_window = MainWindowType::None;
static MainWindowType s_settings_return_window = MainWindowType::Landing;
static PauseSubMenu s_current_pause_submenu = PauseSubMenu::None;
static std::string s_current_game_subtitle;
static bool s_initialized = false;
static bool s_tried_to_initialize = false;
static bool s_pause_menu_was_open = false;
static bool s_was_paused_on_quick_menu_open = false;
static bool s_about_window_open = false;

//////////////////////////////////////////////////////////////////////////
// Resources
//////////////////////////////////////////////////////////////////////////
static bool LoadResources();
static void DestroyResources();

static std::shared_ptr<GPUTexture> s_app_icon_texture;
static std::shared_ptr<GPUTexture> s_fallback_arcade_texture;

//////////////////////////////////////////////////////////////////////////
// Landing
//////////////////////////////////////////////////////////////////////////
static void SwitchToLanding();
static void DoStartPath(std::string path, std::string state = std::string(),
                        std::string arcade_game_id = std::string());
static void DoResume();
static void DoToggleFastForward();
static void RequestShutdown(bool save_state);
static void RequestReset();
static void DoRequestExit();
static void DoDesktopMode();
static void DoToggleFullscreen();
static void DoCheatsMenu();

//////////////////////////////////////////////////////////////////////////
// Settings
//////////////////////////////////////////////////////////////////////////

static constexpr double INPUT_BINDING_TIMEOUT_SECONDS = 5.0;

static bool SaveGameSettings(bool retry, std::string* saved_serial);
static void ReloadSavedGameSettings(std::string serial);
static void SwitchToSettings();
static void SwitchToGameSettings();
static void SwitchToGameSettings(const GameList::Entry* entry);
static void SwitchToGameSettingsForPath(const std::string& path);
static bool SwitchToGameSettingsForSet(std::string_view serial, std::string_view path);
static void DrawSettingsWindow();
static void DrawSummarySettingsPage();
static void DrawInterfaceSettingsPage();
static void DrawOSDSettings(SettingsInterface* bsi);
static void DrawGameListSettingsPage();
static void DrawFoldersSettingsPage();
static void DrawMachineSettingsPage();
static void DrawEmulationSettingsPage();
static void DrawGraphicsSettingsPage();
static void DrawPostProcessingSettingsPage();
static void DrawAudioSettingsPage();
static void DrawControlsSettingsPage();
static void DrawOperatorSettingsPage();
static void DrawMemoryCardSettingsPage();
static SettingsInterface* GetMemoryCardSettingsInterface(std::string_view serial);
static void DrawCabinetLEDSettings(SettingsInterface* bsi, const Arcade::Database::GameDefinition& game, bool punch);
static void DrawCabinetIOSettings(SettingsInterface* bsi, const Arcade::Database::GameDefinition& game);
static void DrawSystemLinkSettingsPage();
static void DrawHotkeySettingsPage();
static void DrawAchievementsSettingsPage();
static void DrawAdvancedSettingsPage();
static void DrawModifiedGameFilesSetting(SettingsInterface* bsi);
static void SetModifiedGameFilesValue(bool game_settings, const std::string& serial, std::optional<bool> value);
static void ConfirmAllowModifiedGameFiles(bool game_settings, std::string serial);

static bool IsEditingGameSettings(SettingsInterface* bsi);
static SettingsInterface* GetEditingSettingsInterface();
static SettingsInterface* GetEditingSettingsInterface(bool game_settings);
static void SetSettingsChanged(SettingsInterface* bsi);
static bool GetEffectiveBoolSetting(SettingsInterface* bsi, const char* section, const char* key, bool default_value);
static s32 GetEffectiveIntSetting(SettingsInterface* bsi, const char* section, const char* key, s32 default_value);
static u32 GetEffectiveUIntSetting(SettingsInterface* bsi, const char* section, const char* key, u32 default_value);
static float GetEffectiveFloatSetting(SettingsInterface* bsi, const char* section, const char* key,
                                      float default_value);
static TinyString GetEffectiveTinyStringSetting(SettingsInterface* bsi, const char* section, const char* key,
                                                const char* default_value);
static void DoCopyGameSettings();
static void DoClearGameSettings();
static void ResetControllerSettings();
static void DoLoadInputProfile();
static void DoSaveInputProfile();
static void DoSaveNewInputProfile();
static void DoSaveInputProfile(const std::string& name);
static void CopyArcadeInputConfiguration(SettingsInterface* dest_si, const SettingsInterface& src_si);

static bool DrawToggleSetting(SettingsInterface* bsi, const char* title, const char* summary, const char* section,
                              const char* key, bool default_value, bool enabled = true, bool allow_tristate = true,
                              float height = ImGuiFullscreen::LAYOUT_MENU_BUTTON_HEIGHT, ImFont* font = g_large_font,
                              ImFont* summary_font = g_medium_font);
static void DrawIntListSetting(SettingsInterface* bsi, const char* title, const char* summary, const char* section,
                               const char* key, int default_value, const char* const* options, size_t option_count,
                               bool translate_options, int option_offset = 0, bool enabled = true,
                               float height = ImGuiFullscreen::LAYOUT_MENU_BUTTON_HEIGHT, ImFont* font = g_large_font,
                               ImFont* summary_font = g_medium_font, const char* tr_context = TR_CONTEXT);
static void DrawIntRangeSetting(SettingsInterface* bsi, const char* title, const char* summary, const char* section,
                                const char* key, int default_value, int min_value, int max_value,
                                const char* format = "%d", bool enabled = true,
                                float height = ImGuiFullscreen::LAYOUT_MENU_BUTTON_HEIGHT, ImFont* font = g_large_font,
                                ImFont* summary_font = g_medium_font);
static void DrawIntSpinBoxSetting(SettingsInterface* bsi, const char* title, const char* summary, const char* section,
                                  const char* key, int default_value, int min_value, int max_value, int step_value,
                                  const char* format = "%d", bool enabled = true,
                                  float height = ImGuiFullscreen::LAYOUT_MENU_BUTTON_HEIGHT,
                                  ImFont* font = g_large_font, ImFont* summary_font = g_medium_font,
                                  bool arcade_db_default = false);
static void DrawFloatRangeSetting(SettingsInterface* bsi, const char* title, const char* summary, const char* section,
                                  const char* key, float default_value, float min_value, float max_value,
                                  const char* format = "%f", float multiplier = 1.0f, bool enabled = true,
                                  float height = ImGuiFullscreen::LAYOUT_MENU_BUTTON_HEIGHT,
                                  ImFont* font = g_large_font, ImFont* summary_font = g_medium_font);
#if 0
static void DrawIntRectSetting(SettingsInterface* bsi, const char* title, const char* summary, const char* section,
                               const char* left_key, int default_left, const char* top_key, int default_top,
                               const char* right_key, int default_right, const char* bottom_key, int default_bottom,
                               int min_value, int max_value, const char* format = "%d", bool enabled = true,
                               float height = ImGuiFullscreen::LAYOUT_MENU_BUTTON_HEIGHT, ImFont* font = g_large_font,
                               ImFont* summary_font = g_medium_font);
static void DrawStringListSetting(SettingsInterface* bsi, const char* title, const char* summary, const char* section,
                                  const char* key, const char* default_value, const char* const* options,
                                  const char* const* option_values, size_t option_count, bool enabled = true,
                                  float height = ImGuiFullscreen::LAYOUT_MENU_BUTTON_HEIGHT,
                                  ImFont* font = g_large_font, ImFont* summary_font = g_medium_font);
#endif
template<typename DataType, typename SizeType>
static void DrawEnumSetting(SettingsInterface* bsi, const char* title, const char* summary, const char* section,
                            const char* key, DataType default_value,
                            std::optional<DataType> (*from_string_function)(const char* str),
                            const char* (*to_string_function)(DataType value),
                            const char* (*to_display_string_function)(DataType value), SizeType option_count,
                            bool enabled = true, float height = ImGuiFullscreen::LAYOUT_MENU_BUTTON_HEIGHT,
                            ImFont* font = g_large_font, ImFont* summary_font = g_medium_font,
                            const char* inherit_label = nullptr);
static void DrawFloatListSetting(SettingsInterface* bsi, const char* title, const char* summary, const char* section,
                                 const char* key, float default_value, const char* const* options,
                                 const float* option_values, size_t option_count, bool translate_options,
                                 bool enabled = true, float height = ImGuiFullscreen::LAYOUT_MENU_BUTTON_HEIGHT,
                                 ImFont* font = g_large_font, ImFont* summary_font = g_medium_font);
static void DrawFolderSetting(SettingsInterface* bsi, const char* title, const char* section, const char* key,
                              const std::string& runtime_var, float height = ImGuiFullscreen::LAYOUT_MENU_BUTTON_HEIGHT,
                              ImFont* font = g_large_font, ImFont* summary_font = g_medium_font);

static void PopulateGraphicsAdapterList(RenderAPI api);
static void PopulateGameListDirectoryCache(SettingsInterface* si);
static void ResetPostProcessingChain();
static void PopulatePostProcessingChain(SettingsInterface* si, const char* section);
static SettingsInterface* GetPostProcessingSettingsInterface(bool game_settings, const std::string& serial,
                                                              const char* section);
static void BeginInputBinding(SettingsInterface* bsi, InputBindingInfo::Type type, std::string_view section,
                              std::string_view key, std::string_view display_name);
static void DrawInputBindingWindow();
static void DrawInputBindingButton(SettingsInterface* bsi, InputBindingInfo::Type type, const char* section,
                                   const char* name, const char* display_name, const char* icon_name,
                                   bool show_type = true, bool enabled = true);
static void ClearInputBindingVariables();

static SettingsPage s_settings_page = SettingsPage::Interface;
static std::unique_ptr<INISettingsInterface> s_game_settings_interface;
static std::unique_ptr<GameList::Entry> s_game_settings_entry;
static std::vector<std::pair<std::string, bool>> s_game_list_directories_cache;
static GPUDevice::AdapterInfoList s_graphics_adapter_list_cache;
static std::optional<RenderAPI> s_graphics_adapter_list_api;
static std::vector<std::string> s_fullscreen_mode_list_cache;
static std::vector<PostProcessingStageInfo> s_postprocessing_stages;
static const char* s_postprocessing_chain_section = PostProcessing::Config::DISPLAY_CHAIN_SECTION;
static bool s_postprocessing_stages_dirty = true;
static std::optional<std::string> s_postprocessing_reload_serial;
static std::vector<const HotkeyInfo*> s_hotkey_list_cache;
static std::atomic_bool s_settings_changed{false};
static std::atomic_bool s_game_settings_changed{false};
static bool s_game_settings_save_failed = false;
static InputBindingInfo::Type s_input_binding_type = InputBindingInfo::Type::Unknown;
static std::string s_input_binding_section;
static std::string s_input_binding_key;
static std::string s_input_binding_display_name;
static std::vector<InputBindingKey> s_input_binding_new_bindings;
static std::vector<std::pair<InputBindingKey, std::pair<float, float>>> s_input_binding_value_ranges;
static Common::Timer s_input_binding_timer;

//////////////////////////////////////////////////////////////////////////
// Save State List
//////////////////////////////////////////////////////////////////////////
struct SaveStateListEntry
{
  std::string title;
  std::string summary;
  std::string path;
  std::unique_ptr<GPUTexture> preview_texture;
  time_t timestamp;
  s32 slot;
  bool global;
  bool duplicate = false;
};

// Arcade-only entry that opens Save As instead of writing a slot.
static constexpr s32 SAVE_AS_ENTRY_SLOT = -2;

static void InitializePlaceholderSaveStateListEntry(SaveStateListEntry* li, const std::string& serial, s32 slot,
                                                    bool global);
static bool InitializeSaveStateListEntryFromSerial(SaveStateListEntry* li, const std::string& serial, s32 slot,
                                                   bool global);
static bool InitializeSaveStateListEntryFromPath(SaveStateListEntry* li, std::string path, s32 slot, bool global);
static void ClearSaveStateEntryList();
static u32 PopulateSaveStateListEntries(const std::string& title, const std::string& serial);
static bool OpenLoadStateSelectorForGame(const GameList::Entry* entry);
static bool OpenSaveStateSelector(bool is_loading);
static void CloseSaveStateSelector();
static void DrawSaveStateSelector(bool is_loading);
static bool OpenLoadStateSelectorForGameResume(const GameList::Entry* entry);
static void DrawResumeStateSelector();
static void DoLoadState(std::string path);
static void DoSaveState(s32 slot, bool global);
static void DoSaveNamedState();
static void PopulateArcadeSaveStateListEntries(const std::string& serial);

static std::vector<SaveStateListEntry> s_save_state_selector_slots;
static std::string s_save_state_selector_game_path;
static std::string s_save_state_selector_game_id;
static s32 s_save_state_selector_submenu_index = -1;
static bool s_save_state_selector_open = false;
static bool s_save_state_selector_loading = true;
static bool s_save_state_selector_resuming = false;

//////////////////////////////////////////////////////////////////////////
// Game List
//////////////////////////////////////////////////////////////////////////
static void DrawGameListWindow();
static void DrawGameList(const ImVec2& heading_size);
static void DrawGameGrid(const ImVec2& heading_size);
static void HandleGameListActivate(const GameList::Entry* entry);
static void HandleGameListOptions(const GameList::Entry* entry);
static void SwitchToGameList();
static void PopulateGameListEntryList();
static GPUTexture* GetGameListCover(const GameList::Entry* entry);
static GPUTexture* GetCoverForCurrentGame();
static void OpenGameListSearch();

// Lazily populated cover images.
static std::unordered_map<std::string, std::string> s_cover_image_map;
static std::vector<const GameList::Entry*> s_game_list_sorted_entries;
static std::string s_game_list_search;
static GameListView s_game_list_view = GameListView::Grid;
} // namespace FullscreenUI

//////////////////////////////////////////////////////////////////////////
// Utility
//////////////////////////////////////////////////////////////////////////

static struct tm GetLocalTime(time_t t)
{
  struct tm lt = {};
#ifdef _MSC_VER
  localtime_s(&lt, &t);
#else
  localtime_r(&t, &lt);
#endif
  return lt;
}

void FullscreenUI::TimeToPrintableString(SmallStringBase* str, time_t t)
{
  struct tm lt = {};
#ifdef _MSC_VER
  localtime_s(&lt, &t);
#else
  localtime_r(&t, &lt);
#endif

  char buf[256];
  std::strftime(buf, sizeof(buf), "%c", &lt);
  str->assign(buf);
}

void FullscreenUI::GetStandardSelectionFooterText(SmallStringBase& dest, bool back_instead_of_cancel)
{
  if (IsGamepadInputSource())
  {
    ImGuiFullscreen::CreateFooterTextString(
      dest,
      std::array{std::make_pair(ICON_PF_XBOX_DPAD_UP_DOWN, FSUI_VSTR("Change Selection")),
                 std::make_pair(ICON_PF_BUTTON_A, FSUI_VSTR("Select")),
                 std::make_pair(ICON_PF_BUTTON_B, back_instead_of_cancel ? FSUI_VSTR("Back") : FSUI_VSTR("Cancel"))});
  }
  else
  {
    ImGuiFullscreen::CreateFooterTextString(
      dest, std::array{std::make_pair(ICON_PF_ARROW_UP ICON_PF_ARROW_DOWN, FSUI_VSTR("Change Selection")),
                       std::make_pair(ICON_PF_ENTER, FSUI_VSTR("Select")),
                       std::make_pair(ICON_PF_ESC, back_instead_of_cancel ? FSUI_VSTR("Back") : FSUI_VSTR("Cancel"))});
  }
}

void FullscreenUI::SetStandardSelectionFooterText(bool back_instead_of_cancel)
{
  SmallString text;
  GetStandardSelectionFooterText(text, back_instead_of_cancel);
  ImGuiFullscreen::SetFullscreenFooterText(text);
}

void ImGuiFullscreen::GetChoiceDialogHelpText(SmallStringBase& dest)
{
  FullscreenUI::GetStandardSelectionFooterText(dest, false);
}

void ImGuiFullscreen::GetButtonDialogHelpText(SmallStringBase& dest)
{
  if (IsGamepadInputSource())
  {
    ImGuiFullscreen::CreateFooterTextString(
      dest, std::array{std::make_pair(ICON_PF_XBOX_DPAD_UP_DOWN, FSUI_VSTR("Change Selection")),
                       std::make_pair(ICON_PF_BUTTON_A, FSUI_VSTR("Select"))});
  }
  else
  {
    ImGuiFullscreen::CreateFooterTextString(
      dest, std::array{std::make_pair(ICON_PF_ARROW_UP ICON_PF_ARROW_DOWN, FSUI_VSTR("Change Selection")),
                       std::make_pair(ICON_PF_ENTER, FSUI_VSTR("Select"))});
  }
}

void ImGuiFullscreen::GetFileSelectorHelpText(SmallStringBase& dest)
{
  if (IsGamepadInputSource())
  {
    ImGuiFullscreen::CreateFooterTextString(
      dest, std::array{std::make_pair(ICON_PF_XBOX_DPAD_UP_DOWN, FSUI_VSTR("Change Selection")),
                       std::make_pair(ICON_PF_BUTTON_Y, FSUI_VSTR("Parent Directory")),
                       std::make_pair(ICON_PF_BUTTON_A, FSUI_VSTR("Select")),
                       std::make_pair(ICON_PF_BUTTON_B, FSUI_VSTR("Cancel"))});
  }
  else
  {
    ImGuiFullscreen::CreateFooterTextString(
      dest,
      std::array{std::make_pair(ICON_PF_ARROW_UP ICON_PF_ARROW_DOWN, FSUI_VSTR("Change Selection")),
                 std::make_pair(ICON_PF_BACKSPACE, FSUI_VSTR("Parent Directory")),
                 std::make_pair(ICON_PF_ENTER, FSUI_VSTR("Select")), std::make_pair(ICON_PF_ESC, FSUI_VSTR("Cancel"))});
  }
}

void ImGuiFullscreen::GetInputDialogHelpText(SmallStringBase& dest)
{
  if (IsGamepadInputSource())
  {
    CreateFooterTextString(dest, std::array{std::make_pair(ICON_PF_KEYBOARD, FSUI_VSTR("Enter Value")),
                                            std::make_pair(ICON_PF_BUTTON_A, FSUI_VSTR("Select")),
                                            std::make_pair(ICON_PF_BUTTON_B, FSUI_VSTR("Cancel"))});
  }
  else
  {
    CreateFooterTextString(dest, std::array{std::make_pair(ICON_PF_KEYBOARD, FSUI_VSTR("Enter Value")),
                                            std::make_pair(ICON_PF_ENTER, FSUI_VSTR("Select")),
                                            std::make_pair(ICON_PF_ESC, FSUI_VSTR("Cancel"))});
  }
}

//////////////////////////////////////////////////////////////////////////
// Main
//////////////////////////////////////////////////////////////////////////

bool FullscreenUI::Initialize()
{
  if (s_initialized)
    return true;

  if (s_tried_to_initialize)
    return false;

  ImGuiFullscreen::SetTheme(Host::GetBaseBoolSettingValue("Main", "UseLightFullscreenUITheme", false));
  ImGuiFullscreen::UpdateLayoutScale();

  if (!ImGuiManager::AddFullscreenFontsIfMissing() || !ImGuiFullscreen::Initialize("images/placeholder.png") ||
      !LoadResources())
  {
    DestroyResources();
    ImGuiFullscreen::Shutdown();
    s_tried_to_initialize = true;
    return false;
  }

  s_initialized = true;
  s_current_main_window = MainWindowType::None;
  s_current_pause_submenu = PauseSubMenu::None;
  s_pause_menu_was_open = false;
  s_was_paused_on_quick_menu_open = false;
  s_about_window_open = false;
  s_hotkey_list_cache = InputManager::GetHotkeyList();

  if (!System::IsValid())
    SwitchToLanding();

  if (!System::IsRunning())
    Host::OnIdleStateChanged();

  ForceKeyNavEnabled();
  return true;
}

bool FullscreenUI::IsInitialized()
{
  return s_initialized;
}

bool FullscreenUI::HasActiveWindow()
{
  return s_initialized && (s_current_main_window != MainWindowType::None || AreAnyDialogsOpen());
}

bool FullscreenUI::AreAnyDialogsOpen()
{
  return (s_save_state_selector_open || s_about_window_open ||
          s_input_binding_type != InputBindingInfo::Type::Unknown || ImGuiFullscreen::IsChoiceDialogOpen() ||
          ImGuiFullscreen::IsFileSelectorOpen());
}

void FullscreenUI::CheckForConfigChanges(const Settings& old_settings)
{
  if (!IsInitialized())
    return;

  // If achievements got disabled, we might have the menu open...
  // That means we're going to be reading achievement state.
  if (old_settings.achievements_enabled && !g_settings.achievements_enabled)
  {
    if (s_current_main_window == MainWindowType::Achievements || s_current_main_window == MainWindowType::Leaderboards)
      ReturnToPreviousWindow();
  }
}

void FullscreenUI::OnSystemStarted()
{
  if (!IsInitialized())
    return;

  s_current_main_window = MainWindowType::None;
  QueueResetFocus(FocusResetType::ViewChanged);
}

void FullscreenUI::OnSystemPaused()
{
  // noop
}

void FullscreenUI::OnSystemResumed()
{
  // get rid of pause menu if we unpaused another way
  if (s_current_main_window == MainWindowType::PauseMenu)
    ClosePauseMenu();
}

void FullscreenUI::OnSystemDestroyed()
{
  if (!IsInitialized())
    return;

  s_pause_menu_was_open = false;
  s_was_paused_on_quick_menu_open = false;
  s_current_pause_submenu = PauseSubMenu::None;
  SwitchToLanding();
}

void FullscreenUI::OnRunningGameChanged()
{
  if (!IsInitialized())
    return;

  const std::string& path = System::GetDiscPath();
  const std::string& set_name = System::GetGameSerial();
  if (!set_name.empty())
    s_current_game_subtitle = fmt::format("{0} - {1}", set_name, Path::GetFileName(path));
  else
    s_current_game_subtitle = {};
}

void FullscreenUI::PauseForMenuOpen(bool set_pause_menu_open)
{
  s_was_paused_on_quick_menu_open = (System::GetState() == System::State::Paused);
  if (!s_was_paused_on_quick_menu_open)
    Host::RunOnCPUThread([]() { System::PauseSystem(true); });

  s_pause_menu_was_open |= set_pause_menu_open;
}

void FullscreenUI::OpenPauseMenu()
{
  if (!System::IsValid())
    return;

  if (!Initialize() || s_current_main_window != MainWindowType::None)
    return;

  PauseForMenuOpen(true);
  s_current_main_window = MainWindowType::PauseMenu;
  s_current_pause_submenu = PauseSubMenu::None;
  QueueResetFocus(FocusResetType::ViewChanged);
  ForceKeyNavEnabled();
  FixStateIfPaused();
}

void FullscreenUI::OpenCheatMenu()
{
  if (!System::IsValid() || Achievements::IsHardcoreModeActive())
    return;

  if (!Initialize() || s_current_main_window != MainWindowType::None)
    return;

  PauseForMenuOpen(false);
  s_current_main_window = MainWindowType::Cheats;
  QueueResetFocus(FocusResetType::ViewChanged);
  ForceKeyNavEnabled();
  FixStateIfPaused();
}

void FullscreenUI::FixStateIfPaused()
{
  if (!System::IsValid() || System::IsRunning())
    return;

  // When we're paused, we won't have trickled the key up event for escape yet. Do it now.
  ImGui::UpdateInputEvents(false);

  Host::OnIdleStateChanged();
  Host::RunOnCPUThread([]() {
    if (System::IsValid())
    {
      // Why twice? To clear the "wants keyboard input" flag.
      System::InvalidateDisplay();
      System::InvalidateDisplay();
    }
  });
}

void FullscreenUI::ClosePauseMenu()
{
  if (!IsInitialized() || !System::IsValid())
    return;

  if (System::GetState() == System::State::Paused && !s_was_paused_on_quick_menu_open)
    Host::RunOnCPUThread([]() { System::PauseSystem(false); });

  s_current_main_window = MainWindowType::None;
  s_current_pause_submenu = PauseSubMenu::None;
  s_pause_menu_was_open = false;
  QueueResetFocus(FocusResetType::ViewChanged);
  FixStateIfPaused();
}

void FullscreenUI::OpenPauseSubMenu(PauseSubMenu submenu)
{
  s_current_main_window = MainWindowType::PauseMenu;
  s_current_pause_submenu = submenu;
  QueueResetFocus(FocusResetType::ViewChanged);
}

void FullscreenUI::Shutdown()
{
  Achievements::ClearUIState();
  CloseSaveStateSelector();
  s_cover_image_map.clear();
  s_game_list_sorted_entries = {};
  s_game_list_directories_cache = {};
  ResetPostProcessingChain();
  s_fullscreen_mode_list_cache = {};
  s_graphics_adapter_list_cache = {};
  s_graphics_adapter_list_api.reset();
  s_hotkey_list_cache = {};
  s_current_game_subtitle = {};
  DestroyResources();
  ImGuiFullscreen::Shutdown();
  s_initialized = false;
  s_tried_to_initialize = false;
}

void FullscreenUI::Render()
{
  if (!s_initialized)
    return;

  ImGuiFullscreen::UploadAsyncTextures();

  ImGuiFullscreen::BeginLayout();

  // Primed achievements must come first, because we don't want the pause screen to be behind them.
  if (s_current_main_window == MainWindowType::None)
    Achievements::DrawGameOverlays();

  switch (s_current_main_window)
  {
    case MainWindowType::Landing:
      DrawLandingWindow();
      break;
    case MainWindowType::Exit:
      DrawExitWindow();
      break;
    case MainWindowType::GameList:
      DrawGameListWindow();
      break;
    case MainWindowType::Settings:
      DrawSettingsWindow();
      break;
    case MainWindowType::PauseMenu:
      DrawPauseMenu();
      break;
    case MainWindowType::Cheats:
      DrawCheatsWindow();
      break;
    case MainWindowType::Achievements:
      Achievements::DrawAchievementsWindow();
      break;
    case MainWindowType::Leaderboards:
      Achievements::DrawLeaderboardsWindow();
      break;
    default:
      break;
  }

  if (s_save_state_selector_open)
  {
    if (s_save_state_selector_resuming)
      DrawResumeStateSelector();
    else
      DrawSaveStateSelector(s_save_state_selector_loading);
  }

  if (s_about_window_open)
    DrawAboutWindow();

  if (s_input_binding_type != InputBindingInfo::Type::Unknown)
    DrawInputBindingWindow();

  ImGuiFullscreen::EndLayout();

  if (s_settings_changed.exchange(false, std::memory_order_acq_rel))
  {
    Host::CommitBaseSettingChanges();
    Host::RunOnCPUThread([]() { System::ApplySettings(false); });
  }
  std::string saved_serial;
  {
    auto lock = Host::GetSettingsLock();
    SaveGameSettings(false, &saved_serial);
  }
  ReloadSavedGameSettings(std::move(saved_serial));

  if (s_postprocessing_reload_serial)
  {
    Host::RunOnCPUThread([serial = std::move(*s_postprocessing_reload_serial)]() {
      if (System::IsValid() && (serial.empty() || System::GetGameSerial() == serial))
        PostProcessing::ReloadShaders();
    });
    s_postprocessing_reload_serial.reset();
  }

  ImGuiFullscreen::ResetCloseMenuIfNeeded();
}

void FullscreenUI::InvalidateCoverCache()
{
  if (!IsInitialized())
    return;

  Host::RunOnCPUThread([]() { s_cover_image_map.clear(); });
}

void FullscreenUI::ReturnToPreviousWindow()
{
  if (s_current_main_window == MainWindowType::Settings)
  {
    s_current_main_window = s_settings_return_window;
    QueueResetFocus(FocusResetType::ViewChanged);
    return;
  }

  if (System::IsValid() && s_pause_menu_was_open)
  {
    s_current_main_window = MainWindowType::PauseMenu;
    QueueResetFocus(FocusResetType::ViewChanged);
  }
  else
  {
    ReturnToMainWindow();
  }
}

void FullscreenUI::ReturnToMainWindow()
{
  ClosePauseMenu();
  s_current_main_window = System::IsValid() ? MainWindowType::None : MainWindowType::Landing;
  FixStateIfPaused();
}

bool FullscreenUI::LoadResources()
{
  s_app_icon_texture = LoadTexture("images/duck.png");
  s_fallback_arcade_texture = LoadTexture("images/duck.png");

  return true;
}

void FullscreenUI::DestroyResources()
{
  s_app_icon_texture.reset();
  s_fallback_arcade_texture.reset();
}

//////////////////////////////////////////////////////////////////////////
// Utility
//////////////////////////////////////////////////////////////////////////

void FullscreenUI::DoStartPath(std::string path, std::string state, std::string arcade_game_id)
{
  if (System::IsValid())
    return;

  if (state.empty() && !Arcade::Database::IdentifyGamePath(path))
  {
    ShowToast({}, FSUI_CSTR("The selected file is not a recognized ArcadeDuck set."));
    return;
  }

  SystemBootParameters params;
  params.filename = std::move(path);
  params.arcade_game_id = std::move(arcade_game_id);
  params.save_state = std::move(state);
  params.boot_intent = SystemBootIntent::PublicArcade;
  Host::RunOnCPUThread([params = std::move(params)]() {
    if (System::IsValid())
      return;

    Error error;
    if (!System::BootSystem(std::move(params), &error))
    {
      Host::ReportErrorAsync(TRANSLATE_SV("System", "Error"),
                             fmt::format(TRANSLATE_FS("System", "Failed to boot system: {}"), error.GetDescription()));
    }
  });
}

void FullscreenUI::DoResume()
{
  std::string path = System::GetMostRecentResumeSaveStatePath();
  if (path.empty())
  {
    ShowToast({}, FSUI_CSTR("No resume save state found."));
    return;
  }

  SaveStateListEntry slentry;
  if (!InitializeSaveStateListEntryFromPath(&slentry, std::move(path), -1, false))
    return;

  CloseSaveStateSelector();
  s_save_state_selector_slots.push_back(std::move(slentry));
  s_save_state_selector_game_path = {};
  s_save_state_selector_game_id = {};
  s_save_state_selector_loading = true;
  s_save_state_selector_open = true;
  s_save_state_selector_resuming = true;
}

void FullscreenUI::RequestShutdown(bool save_state)
{
  if (save_state && !System::SupportsSaveStates())
  {
    ShowToast({}, System::GetSaveStateUnsupportedMessage());
    return;
  }

  Host::RunOnCPUThread([save_state]() { Host::RequestSystemShutdown(false, save_state); });
}

void FullscreenUI::RequestReset()
{
  Host::RunOnCPUThread(System::ResetSystem);
}

void FullscreenUI::DoToggleFastForward()
{
  Host::RunOnCPUThread([]() {
    if (!System::IsValid())
      return;

    System::SetFastForwardEnabled(!System::IsFastForwardEnabled());
  });
}

void FullscreenUI::DoCheatsMenu()
{
  if (!System::IsValid() || Achievements::IsHardcoreModeActive())
    return;

  s_current_main_window = MainWindowType::Cheats;
  QueueResetFocus(FocusResetType::ViewChanged);
}

void FullscreenUI::DrawCheatsWindow()
{
  ImGuiIO& io = ImGui::GetIO();
  const ImVec2 heading_size =
    ImVec2(io.DisplaySize.x, LayoutScale(LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY) +
                               (LayoutScale(LAYOUT_MENU_BUTTON_Y_PADDING) * 2.0f) + LayoutScale(2.0f));

  if (BeginFullscreenWindow(ImVec2(0.0f, 0.0f), heading_size, "cheat_list_heading", UIPrimaryColor))
  {
    BeginNavBar();
    if (NavButton(ICON_FA_BACKWARD, true, true))
      ReturnToPreviousWindow();
    NavTitle(FSUI_CSTR("Cheat List"));
    EndNavBar();
  }
  EndFullscreenWindow();

  if (!BeginFullscreenWindow(
        ImVec2(0.0f, heading_size.y),
        ImVec2(io.DisplaySize.x, io.DisplaySize.y - heading_size.y - LayoutScale(LAYOUT_FOOTER_HEIGHT)), "cheat_list",
        UIBackgroundColor))
  {
    EndFullscreenWindow();
    return;
  }

  if (ImGui::IsWindowFocused() && WantsToCloseMenu())
    ReturnToPreviousWindow();

  ResetFocusHere();
  BeginMenuButtons();

  const std::vector<System::MAMECheatInfo> cheats = System::GetMAMECheatInfo();
  if (cheats.empty())
  {
    ActiveButton(FSUI_CSTR("No MAME cheats are available for this arcade set."), false, false,
                 LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY, g_large_font);
  }
  else
  {
    for (const System::MAMECheatInfo& cheat : cheats)
    {
      if (cheat.type == System::MAMECheatType::TextOnly)
      {
        // MAME uses text-only entries as menu headings and separators.
        const bool blank = std::all_of(cheat.description.begin(), cheat.description.end(),
                                       [](char ch) { return std::isspace(static_cast<unsigned char>(ch)); });
        if (blank)
          ImGui::Separator();
        else
          ActiveButton(cheat.description.c_str(), false, false, LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY, g_large_font);
        continue;
      }

      SmallString label;
      label.format("{}##mame_cheat_{}", cheat.description, cheat.index);
      const char* const summary = !cheat.error.empty() ? cheat.error.c_str() : cheat.comment.c_str();
      const bool clicked = MenuButtonWithValue(label.c_str(), summary, cheat.value.c_str(), cheat.valid);
      const bool focused = ImGui::IsItemFocused();
      const bool previous =
        focused && cheat.can_previous &&
        (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft, true) ||
         ImGui::IsKeyPressed(ImGuiKey_NavGamepadTweakSlow, true) || ImGui::IsKeyPressed(ImGuiKey_LeftArrow, true));
      const bool next =
        focused && cheat.can_next &&
        (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadRight, true) ||
         ImGui::IsKeyPressed(ImGuiKey_NavGamepadTweakFast, true) || ImGui::IsKeyPressed(ImGuiKey_RightArrow, true));

      if (previous)
      {
        Host::RunOnCPUThread([index = cheat.index]() { System::SelectPreviousMAMECheatState(index); });
      }
      else if (next)
      {
        Host::RunOnCPUThread([index = cheat.index]() { System::SelectNextMAMECheatState(index); });
      }
      else if (clicked)
      {
        switch (cheat.type)
        {
          case System::MAMECheatType::OneShot:
            Host::RunOnCPUThread([index = cheat.index]() { System::ActivateMAMECheat(index); });
            break;

          case System::MAMECheatType::OnOff:
            if (cheat.active)
              Host::RunOnCPUThread([index = cheat.index]() { System::SelectPreviousMAMECheatState(index); });
            else
              Host::RunOnCPUThread([index = cheat.index]() { System::SelectNextMAMECheatState(index); });
            break;

          case System::MAMECheatType::OneShotParameter:
            Host::RunOnCPUThread([index = cheat.index]() { System::ActivateMAMECheat(index); });
            break;

          default:
            if (cheat.can_next)
              Host::RunOnCPUThread([index = cheat.index]() { System::SelectNextMAMECheatState(index); });
            break;
        }
      }
    }
  }

  EndMenuButtons();
  EndFullscreenWindow();

  if (IsGamepadInputSource())
  {
    SetFullscreenFooterText(std::array{std::make_pair(ICON_PF_XBOX_DPAD_UP_DOWN, FSUI_VSTR("Change Selection")),
                                       std::make_pair(ICON_PF_XBOX_DPAD_LEFT_RIGHT, FSUI_VSTR("Change Value")),
                                       std::make_pair(ICON_PF_BUTTON_A, FSUI_VSTR("Select")),
                                       std::make_pair(ICON_PF_BUTTON_B, FSUI_VSTR("Back"))});
  }
  else
  {
    SetFullscreenFooterText(std::array{
      std::make_pair(ICON_PF_ARROW_UP ICON_PF_ARROW_DOWN, FSUI_VSTR("Change Selection")),
      std::make_pair(ICON_PF_ARROW_LEFT ICON_PF_ARROW_RIGHT, FSUI_VSTR("Change Value")),
      std::make_pair(ICON_PF_ENTER, FSUI_VSTR("Select")), std::make_pair(ICON_PF_ESC, FSUI_VSTR("Back"))});
  }
}

void FullscreenUI::DoRequestExit()
{
  Host::RunOnCPUThread([]() { Host::RequestExitApplication(true); });
}

void FullscreenUI::DoDesktopMode()
{
  Host::RunOnCPUThread([]() { Host::RequestExitBigPicture(); });
}

void FullscreenUI::DoToggleFullscreen()
{
  Host::RunOnCPUThread([]() { Host::SetFullscreen(!Host::IsFullscreen()); });
}

//////////////////////////////////////////////////////////////////////////
// Landing Window
//////////////////////////////////////////////////////////////////////////

void FullscreenUI::SwitchToLanding()
{
  s_current_main_window = MainWindowType::Landing;
  QueueResetFocus(FocusResetType::ViewChanged);
}

void FullscreenUI::DrawLandingTemplate(ImVec2* menu_pos, ImVec2* menu_size)
{
  const ImGuiIO& io = ImGui::GetIO();
  const ImVec2 heading_size =
    ImVec2(io.DisplaySize.x, LayoutScale(LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY) +
                               (LayoutScale(LAYOUT_MENU_BUTTON_Y_PADDING) * 2.0f) + LayoutScale(2.0f));
  *menu_pos = ImVec2(0.0f, heading_size.y);
  *menu_size = ImVec2(io.DisplaySize.x, io.DisplaySize.y - heading_size.y - LayoutScale(LAYOUT_FOOTER_HEIGHT));

  if (BeginFullscreenWindow(ImVec2(0.0f, 0.0f), heading_size, "landing_heading", UIPrimaryColor))
  {
    ImFont* const heading_font = g_large_font;
    ImFont* const branding_font = ImGuiManager::GetBrandFont();
    ImDrawList* const dl = ImGui::GetWindowDrawList();
    SmallString heading_str;

    ImGui::PushFont(heading_font);
    ImGui::PushStyleColor(ImGuiCol_Text, UIPrimaryTextColor);

    // draw branding
    {
      const ImVec2 logo_pos = LayoutScale(LAYOUT_MENU_BUTTON_X_PADDING, LAYOUT_MENU_BUTTON_Y_PADDING);
      const ImVec2 logo_size = LayoutScale(LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY, LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY);
      dl->AddImage(s_app_icon_texture.get(), logo_pos, logo_pos + logo_size);
      dl->AddText(branding_font, branding_font->FontSize,
                  ImVec2(logo_pos.x + logo_size.x + LayoutScale(LAYOUT_MENU_BUTTON_X_PADDING),
                         logo_pos.y + ((logo_size.y - branding_font->FontSize) * 0.5f)),
                  ImGui::GetColorU32(ImGuiCol_Text), "ArcadeDuck");
    }

    // draw time
    ImVec2 time_pos;
    {
      heading_str.format(FSUI_FSTR("{:%H:%M}"), GetLocalTime(std::time(nullptr)));

      const ImVec2 time_size = heading_font->CalcTextSizeA(heading_font->FontSize, FLT_MAX, 0.0f, "00:00");
      time_pos = ImVec2(heading_size.x - LayoutScale(LAYOUT_MENU_BUTTON_X_PADDING) - time_size.x,
                        LayoutScale(LAYOUT_MENU_BUTTON_Y_PADDING));
      ImGui::RenderTextClipped(time_pos, time_pos + time_size, heading_str.c_str(), heading_str.end_ptr(), &time_size);
    }

    // draw achievements info
    if (Achievements::IsActive())
    {
      const auto lock = Achievements::GetLock();
      const char* username = Achievements::GetLoggedInUserName();
      if (username)
      {
        const ImVec2 name_size = heading_font->CalcTextSizeA(heading_font->FontSize, FLT_MAX, 0.0f, username);
        const ImVec2 name_pos =
          ImVec2(time_pos.x - name_size.x - LayoutScale(LAYOUT_MENU_BUTTON_X_PADDING), time_pos.y);
        ImGui::RenderTextClipped(name_pos, name_pos + name_size, username, nullptr, &name_size);

        // TODO: should we cache this? heap allocations bad...
        std::string badge_path = Achievements::GetLoggedInUserBadgePath();
        if (!badge_path.empty()) [[likely]]
        {
          const ImVec2 badge_size =
            LayoutScale(LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY, LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY);
          const ImVec2 badge_pos =
            ImVec2(name_pos.x - badge_size.x - LayoutScale(LAYOUT_MENU_BUTTON_X_PADDING), time_pos.y);

          dl->AddImage(reinterpret_cast<ImTextureID>(GetCachedTextureAsync(badge_path)), badge_pos,
                       badge_pos + badge_size);
        }
      }
    }

    ImGui::PopStyleColor();
    ImGui::PopFont();
  }
  EndFullscreenWindow();
}

void FullscreenUI::DrawLandingWindow()
{
  ImVec2 menu_pos, menu_size;
  DrawLandingTemplate(&menu_pos, &menu_size);

  ImGui::PushStyleColor(ImGuiCol_Text, UIBackgroundTextColor);

  if (BeginHorizontalMenu("landing_window", menu_pos, menu_size, 4))
  {
    ResetFocusHere();

    if (HorizontalMenuItem(GetCachedTexture("fullscreenui/address-book-new.png"), FSUI_CSTR("Game List"),
                           FSUI_CSTR("Browse and launch recognized arcade sets from your library.")))
    {
      SwitchToGameList();
    }

    if (HorizontalMenuItem(GetCachedTexture("fullscreenui/start-file.png"), FSUI_CSTR("Resume Last Session"),
                           FSUI_CSTR("Continue the most recent arcade save state.")))
    {
      DoResume();
    }

    if (HorizontalMenuItem(GetCachedTexture("fullscreenui/applications-system.png"), FSUI_CSTR("Settings"),
                           FSUI_CSTR("Changes settings for the application.")))
    {
      SwitchToSettings();
    }

    if (HorizontalMenuItem(GetCachedTexture("fullscreenui/exit.png"), FSUI_CSTR("Exit"),
                           FSUI_CSTR("Return to desktop mode, or exit the application.")) ||
        (!AreAnyDialogsOpen() && WantsToCloseMenu()))
    {
      s_current_main_window = MainWindowType::Exit;
      QueueResetFocus(FocusResetType::ViewChanged);
    }
  }
  EndHorizontalMenu();

  ImGui::PopStyleColor();

  if (!AreAnyDialogsOpen())
  {
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadStart, false) || ImGui::IsKeyPressed(ImGuiKey_F1, false))
      OpenAboutWindow();
    else if (ImGui::IsKeyPressed(ImGuiKey_NavGamepadMenu, false) || ImGui::IsKeyPressed(ImGuiKey_F3, false))
      DoResume();
    else if (ImGui::IsKeyPressed(ImGuiKey_NavGamepadInput, false) || ImGui::IsKeyPressed(ImGuiKey_F11, false))
      DoToggleFullscreen();
  }

  if (IsGamepadInputSource())
  {
    SetFullscreenFooterText(std::array{std::make_pair(ICON_PF_BURGER_MENU, FSUI_VSTR("About")),
                                       std::make_pair(ICON_PF_BUTTON_Y, FSUI_VSTR("Resume Last Session")),
                                       std::make_pair(ICON_PF_BUTTON_X, FSUI_VSTR("Toggle Fullscreen")),
                                       std::make_pair(ICON_PF_XBOX_DPAD_LEFT_RIGHT, FSUI_VSTR("Navigate")),
                                       std::make_pair(ICON_PF_BUTTON_A, FSUI_VSTR("Select")),
                                       std::make_pair(ICON_PF_BUTTON_B, FSUI_VSTR("Exit"))});
  }
  else
  {
    SetFullscreenFooterText(std::array{
      std::make_pair(ICON_PF_F1, FSUI_VSTR("About")), std::make_pair(ICON_PF_F3, FSUI_VSTR("Resume Last Session")),
      std::make_pair(ICON_PF_F11, FSUI_VSTR("Toggle Fullscreen")),
      std::make_pair(ICON_PF_ARROW_LEFT ICON_PF_ARROW_RIGHT, FSUI_VSTR("Navigate")),
      std::make_pair(ICON_PF_ENTER, FSUI_VSTR("Select")), std::make_pair(ICON_PF_ESC, FSUI_VSTR("Exit"))});
  }
}

void FullscreenUI::DrawExitWindow()
{
  ImVec2 menu_pos, menu_size;
  DrawLandingTemplate(&menu_pos, &menu_size);

  ImGui::PushStyleColor(ImGuiCol_Text, UIBackgroundTextColor);

  if (BeginHorizontalMenu("exit_window", menu_pos, menu_size, 3))
  {
    ResetFocusHere();

    // https://www.iconpacks.net/free-icon/arrow-back-3783.html
    if (HorizontalMenuItem(GetCachedTexture("fullscreenui/back-icon.png"), FSUI_CSTR("Back"),
                           FSUI_CSTR("Return to the previous menu.")) ||
        WantsToCloseMenu())
    {
      s_current_main_window = MainWindowType::Landing;
      QueueResetFocus(FocusResetType::ViewChanged);
    }

    if (HorizontalMenuItem(GetCachedTexture("fullscreenui/exit.png"), FSUI_CSTR("Exit ArcadeDuck"),
                           FSUI_CSTR("Completely exits the application, returning you to your desktop.")))
    {
      DoRequestExit();
    }

    if (HorizontalMenuItem(GetCachedTexture("fullscreenui/desktop-mode.png"), FSUI_CSTR("Desktop Mode"),
                           FSUI_CSTR("Exits Big Picture mode, returning to the desktop interface.")))
    {
      DoDesktopMode();
    }
  }
  EndHorizontalMenu();

  ImGui::PopStyleColor();

  SetStandardSelectionFooterText(true);
}

bool FullscreenUI::IsEditingGameSettings(SettingsInterface* bsi)
{
  return (bsi == s_game_settings_interface.get());
}

SettingsInterface* FullscreenUI::GetEditingSettingsInterface()
{
  return s_game_settings_interface ? s_game_settings_interface.get() : Host::Internal::GetBaseSettingsLayer();
}

SettingsInterface* FullscreenUI::GetEditingSettingsInterface(bool game_settings)
{
  return (game_settings && s_game_settings_interface) ? s_game_settings_interface.get() :
                                                        Host::Internal::GetBaseSettingsLayer();
}

void FullscreenUI::SetSettingsChanged(SettingsInterface* bsi)
{
  if (bsi && bsi == s_game_settings_interface.get())
  {
    s_game_settings_save_failed = false;
    s_game_settings_changed.store(true, std::memory_order_release);
  }
  else
    s_settings_changed.store(true, std::memory_order_release);
}

bool FullscreenUI::GetEffectiveBoolSetting(SettingsInterface* bsi, const char* section, const char* key,
                                           bool default_value)
{
  if (IsEditingGameSettings(bsi))
  {
    std::optional<bool> value = bsi->GetOptionalBoolValue(section, key, std::nullopt);
    if (value.has_value())
      return value.value();
  }

  return Host::Internal::GetBaseSettingsLayer()->GetBoolValue(section, key, default_value);
}

s32 FullscreenUI::GetEffectiveIntSetting(SettingsInterface* bsi, const char* section, const char* key,
                                         s32 default_value)
{
  if (IsEditingGameSettings(bsi))
  {
    std::optional<s32> value = bsi->GetOptionalIntValue(section, key, std::nullopt);
    if (value.has_value())
      return value.value();
  }

  return Host::Internal::GetBaseSettingsLayer()->GetIntValue(section, key, default_value);
}

u32 FullscreenUI::GetEffectiveUIntSetting(SettingsInterface* bsi, const char* section, const char* key,
                                          u32 default_value)
{
  if (IsEditingGameSettings(bsi))
  {
    std::optional<u32> value = bsi->GetOptionalUIntValue(section, key, std::nullopt);
    if (value.has_value())
      return value.value();
  }

  return Host::Internal::GetBaseSettingsLayer()->GetUIntValue(section, key, default_value);
}

float FullscreenUI::GetEffectiveFloatSetting(SettingsInterface* bsi, const char* section, const char* key,
                                             float default_value)
{
  if (IsEditingGameSettings(bsi))
  {
    std::optional<float> value = bsi->GetOptionalFloatValue(section, key, std::nullopt);
    if (value.has_value())
      return value.value();
  }

  return Host::Internal::GetBaseSettingsLayer()->GetFloatValue(section, key, default_value);
}

TinyString FullscreenUI::GetEffectiveTinyStringSetting(SettingsInterface* bsi, const char* section, const char* key,
                                                       const char* default_value)
{
  TinyString ret;
  std::optional<TinyString> value;

  if (IsEditingGameSettings(bsi))
    value = bsi->GetOptionalTinyStringValue(section, key, std::nullopt);

  if (value.has_value())
    ret = std::move(value.value());
  else
    ret = Host::Internal::GetBaseSettingsLayer()->GetTinyStringValue(section, key, default_value);

  return ret;
}

void FullscreenUI::DrawInputBindingButton(SettingsInterface* bsi, InputBindingInfo::Type type, const char* section,
                                          const char* name, const char* display_name, const char* icon_name,
                                          bool show_type, bool enabled)
{
  if (type == InputBindingInfo::Type::Pointer)
    return;

  TinyString title;
  title.format("{}/{}", section, name);

  SmallString value = bsi->GetSmallStringValue(section, name);
  const bool oneline = value.count('&') <= 1;

  ImRect bb;
  bool visible, hovered, clicked;
  clicked = MenuButtonFrame(title, enabled,
                            oneline ? ImGuiFullscreen::LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY :
                                      ImGuiFullscreen::LAYOUT_MENU_BUTTON_HEIGHT,
                            &visible, &hovered, &bb.Min, &bb.Max);
  if (!visible)
    return;

  if (oneline)
    InputManager::PrettifyInputBinding(value);

  if (show_type)
  {
    if (icon_name)
    {
      title.format("{} {}", icon_name, display_name);
    }
    else
    {
      switch (type)
      {
        case InputBindingInfo::Type::Button:
          title.format(ICON_FA_DOT_CIRCLE " {}", display_name);
          break;
        case InputBindingInfo::Type::Axis:
        case InputBindingInfo::Type::HalfAxis:
          title.format(ICON_FA_BULLSEYE " {}", display_name);
          break;
        case InputBindingInfo::Type::Motor:
          title.format(ICON_FA_BELL " {}", display_name);
          break;
        case InputBindingInfo::Type::Macro:
          title.format(ICON_FA_PIZZA_SLICE " {}", display_name);
          break;
        default:
          title = display_name;
          break;
      }
    }
  }

  const float midpoint = bb.Min.y + g_large_font->FontSize + LayoutScale(4.0f);

  if (!enabled)
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));

  if (oneline)
  {
    ImGui::PushFont(g_large_font);

    const ImVec2 value_size(ImGui::CalcTextSize(value.empty() ? FSUI_CSTR("-") : value.c_str(), nullptr));
    const float text_end = bb.Max.x - value_size.x;
    const ImRect title_bb(bb.Min, ImVec2(text_end, midpoint));

    ImGui::RenderTextClipped(title_bb.Min, title_bb.Max, show_type ? title.c_str() : display_name, nullptr, nullptr,
                             ImVec2(0.0f, 0.0f), &title_bb);
    ImGui::RenderTextClipped(bb.Min, bb.Max, value.empty() ? FSUI_CSTR("-") : value.c_str(), nullptr, &value_size,
                             ImVec2(1.0f, 0.5f), &bb);
    ImGui::PopFont();
  }
  else
  {
    const ImRect title_bb(bb.Min, ImVec2(bb.Max.x, midpoint));
    const ImRect summary_bb(ImVec2(bb.Min.x, midpoint), bb.Max);

    ImGui::PushFont(g_large_font);
    ImGui::RenderTextClipped(title_bb.Min, title_bb.Max, show_type ? title.c_str() : display_name, nullptr, nullptr,
                             ImVec2(0.0f, 0.0f), &title_bb);
    ImGui::PopFont();

    ImGui::PushFont(g_medium_font);
    ImGui::RenderTextClipped(summary_bb.Min, summary_bb.Max, value.empty() ? FSUI_CSTR("No Binding") : value.c_str(),
                             nullptr, nullptr, ImVec2(0.0f, 0.0f), &summary_bb);
    ImGui::PopFont();
  }

  if (!enabled)
  {
    ImGui::PopStyleColor();
    return;
  }

  if (clicked)
  {
    BeginInputBinding(bsi, type, section, name, display_name);
  }
  else if (ImGui::IsItemClicked(ImGuiMouseButton_Right) || ImGui::IsKeyPressed(ImGuiKey_NavGamepadMenu, false))
  {
    bsi->DeleteValue(section, name);
    SetSettingsChanged(bsi);
  }
}

void FullscreenUI::ClearInputBindingVariables()
{
  s_input_binding_type = InputBindingInfo::Type::Unknown;
  s_input_binding_section = {};
  s_input_binding_key = {};
  s_input_binding_display_name = {};
  s_input_binding_new_bindings = {};
  s_input_binding_value_ranges = {};
}

void FullscreenUI::BeginInputBinding(SettingsInterface* bsi, InputBindingInfo::Type type, std::string_view section,
                                     std::string_view key, std::string_view display_name)
{
  if (s_input_binding_type != InputBindingInfo::Type::Unknown)
  {
    InputManager::RemoveHook();
    ClearInputBindingVariables();
  }

  s_input_binding_type = type;
  s_input_binding_section = section;
  s_input_binding_key = key;
  s_input_binding_display_name = display_name;
  s_input_binding_new_bindings = {};
  s_input_binding_value_ranges = {};
  s_input_binding_timer.Reset();

  const bool game_settings = IsEditingGameSettings(bsi);

  const std::string game_serial =
    (game_settings && s_game_settings_entry) ? s_game_settings_entry->serial : std::string();

  InputManager::SetHook([game_settings, game_serial](InputBindingKey key, float value) -> InputInterceptHook::CallbackResult {
    if (s_input_binding_type == InputBindingInfo::Type::Unknown)
      return InputInterceptHook::CallbackResult::StopProcessingEvent;

    // holding the settings lock here will protect the input binding list
    auto lock = Host::GetSettingsLock();

    if (game_settings && (!s_game_settings_interface || !s_game_settings_entry ||
                          s_game_settings_entry->serial != game_serial))
    {
      ClearInputBindingVariables();
      return InputInterceptHook::CallbackResult::RemoveHookAndStopProcessingEvent;
    }

    if (s_input_binding_section != "Hotkeys" && !s_input_binding_new_bindings.empty() &&
        s_input_binding_new_bindings.front().MaskDirection() != key.MaskDirection())
    {
      return InputInterceptHook::CallbackResult::StopProcessingEvent;
    }

    float initial_value = value;
    float min_value = value;
    auto it = std::find_if(s_input_binding_value_ranges.begin(), s_input_binding_value_ranges.end(),
                           [key](const auto& it) { return it.first.bits == key.bits; });
    if (it != s_input_binding_value_ranges.end())
    {
      initial_value = it->second.first;
      min_value = it->second.second = std::min(it->second.second, value);
    }
    else
    {
      s_input_binding_value_ranges.emplace_back(key, std::make_pair(initial_value, min_value));
    }

    const float abs_value = std::abs(value);
    const bool reverse_threshold = (key.source_subtype == InputSubclass::ControllerAxis && initial_value > 0.5f);

    for (InputBindingKey& other_key : s_input_binding_new_bindings)
    {
      // if this key is in our new binding list, it's a "release", and we're done
      if (other_key.MaskDirection() == key.MaskDirection())
      {
        // for pedals, we wait for it to go back to near its starting point to commit the binding
        if ((reverse_threshold ? ((initial_value - value) <= 0.25f) : (abs_value < 0.5f)))
        {
          // did we go the full range?
          if (reverse_threshold && initial_value > 0.5f && min_value <= -0.5f)
            other_key.modifier = InputModifier::FullAxis;

          SettingsInterface* bsi = GetEditingSettingsInterface(game_settings);
          const std::string new_binding(InputManager::ConvertInputBindingKeysToString(
            s_input_binding_type, s_input_binding_new_bindings.data(), s_input_binding_new_bindings.size()));
          bsi->SetStringValue(s_input_binding_section.c_str(), s_input_binding_key.c_str(), new_binding.c_str());
          SetSettingsChanged(bsi);
          ClearInputBindingVariables();
          return InputInterceptHook::CallbackResult::RemoveHookAndStopProcessingEvent;
        }

        // otherwise, keep waiting
        return InputInterceptHook::CallbackResult::StopProcessingEvent;
      }
    }

    // new binding, add it to the list, but wait for a decent distance first, and then wait for release
    if ((reverse_threshold ? (abs_value < 0.5f) : (abs_value >= 0.5f)))
    {
      InputBindingKey key_to_add = key;
      key_to_add.modifier = (value < 0.0f && !reverse_threshold) ? InputModifier::Negate : InputModifier::None;
      key_to_add.invert = reverse_threshold;
      s_input_binding_new_bindings.push_back(key_to_add);
    }

    return InputInterceptHook::CallbackResult::StopProcessingEvent;
  });
}

void FullscreenUI::DrawInputBindingWindow()
{
  DebugAssert(s_input_binding_type != InputBindingInfo::Type::Unknown);

  const double time_remaining = INPUT_BINDING_TIMEOUT_SECONDS - s_input_binding_timer.GetTimeSeconds();
  if (time_remaining <= 0.0)
  {
    InputManager::RemoveHook();
    ClearInputBindingVariables();
    return;
  }

  const char* title = FSUI_ICONSTR(ICON_FA_GAMEPAD, "Set Input Binding");
  ImGui::SetNextWindowSize(LayoutScale(500.0f, 0.0f));
  ImGui::SetNextWindowPos(ImGui::GetIO().DisplaySize * 0.5f, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
  ImGui::OpenPopup(title);

  ImGui::PushFont(g_large_font);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, LayoutScale(10.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, LayoutScale(ImGuiFullscreen::LAYOUT_MENU_BUTTON_X_PADDING,
                                                              ImGuiFullscreen::LAYOUT_MENU_BUTTON_Y_PADDING));
  ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, LayoutScale(20.0f, 20.0f));

  if (ImGui::BeginPopupModal(title, nullptr,
                             ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs))
  {
    ImGui::TextWrapped("%s", SmallString::from_format(FSUI_FSTR("Setting {} binding {}."), s_input_binding_section,
                                                      s_input_binding_display_name)
                               .c_str());
    ImGui::TextUnformatted(FSUI_CSTR("Push a controller button or axis now."));
    ImGui::NewLine();
    ImGui::TextUnformatted(SmallString::from_format(FSUI_FSTR("Timing out in {:.0f} seconds..."), time_remaining));
    ImGui::EndPopup();
  }

  ImGui::PopStyleVar(4);
  ImGui::PopFont();
}

bool FullscreenUI::DrawToggleSetting(SettingsInterface* bsi, const char* title, const char* summary,
                                     const char* section, const char* key, bool default_value, bool enabled,
                                     bool allow_tristate, float height, ImFont* font, ImFont* summary_font)
{
  if (!allow_tristate || !IsEditingGameSettings(bsi) || std::string_view(section).starts_with("ArcadeControllerPort"))
  {
    bool value = bsi->GetBoolValue(section, key, default_value);
    if (!ToggleButton(title, summary, &value, enabled, height, font, summary_font))
      return false;

    bsi->SetBoolValue(section, key, value);
  }
  else
  {
    std::optional<bool> value(false);
    if (!bsi->GetBoolValue(section, key, &value.value()))
      value.reset();
    if (!ThreeWayToggleButton(title, summary, &value, enabled, height, font, summary_font))
      return false;

    if (value.has_value())
      bsi->SetBoolValue(section, key, value.value());
    else
      bsi->DeleteValue(section, key);
  }

  SetSettingsChanged(bsi);
  return true;
}

void FullscreenUI::DrawIntListSetting(SettingsInterface* bsi, const char* title, const char* summary,
                                      const char* section, const char* key, int default_value,
                                      const char* const* options, size_t option_count, bool translate_options,
                                      int option_offset, bool enabled, float height, ImFont* font, ImFont* summary_font,
                                      const char* tr_context)
{
  const bool game_settings = IsEditingGameSettings(bsi);

  if (options && option_count == 0)
  {
    while (options[option_count] != nullptr)
      option_count++;
  }

  const std::optional<int> value =
    bsi->GetOptionalIntValue(section, key, game_settings ? std::nullopt : std::optional<int>(default_value));
  const int index = value.has_value() ? (value.value() - option_offset) : std::numeric_limits<int>::min();
  const char* value_text =
    (value.has_value()) ?
      ((index < 0 || static_cast<size_t>(index) >= option_count) ?
         FSUI_CSTR("Unknown") :
         (translate_options ? Host::TranslateToCString(tr_context, options[index]) : options[index])) :
      FSUI_CSTR("Use Global Setting");

  if (MenuButtonWithValue(title, summary, value_text, enabled, height, font, summary_font))
  {
    ImGuiFullscreen::ChoiceDialogOptions cd_options;
    cd_options.reserve(option_count + 1);
    if (game_settings)
      cd_options.emplace_back(FSUI_STR("Use Global Setting"), !value.has_value());
    for (size_t i = 0; i < option_count; i++)
    {
      cd_options.emplace_back(translate_options ? Host::TranslateToString(tr_context, options[i]) :
                                                  std::string(options[i]),
                              (i == static_cast<size_t>(index)));
    }
    OpenChoiceDialog(title, false, std::move(cd_options),
                     [game_settings, serial = game_settings && s_game_settings_entry ? s_game_settings_entry->serial : std::string(),
                      section = TinyString(section), key = TinyString(key),
                      option_offset](s32 index, const std::string& title, bool checked) {
                       if (index >= 0)
                       {
                         auto lock = Host::GetSettingsLock();
                         if (s_current_main_window != MainWindowType::Settings ||
                             (game_settings && (!s_game_settings_entry || !s_game_settings_interface ||
                                                s_game_settings_entry->serial != serial)) ||
                             (!game_settings && s_game_settings_interface))
                         {
                           CloseChoiceDialog();
                           return;
                         }
                         SettingsInterface* bsi = GetEditingSettingsInterface(game_settings);
                         if (game_settings)
                         {
                           if (index == 0)
                             bsi->DeleteValue(section, key);
                           else
                             bsi->SetIntValue(section, key, index - 1 + option_offset);
                         }
                         else
                         {
                           bsi->SetIntValue(section, key, index + option_offset);
                         }

                         SetSettingsChanged(bsi);
                       }

                       CloseChoiceDialog();
                     });
  }
}

void FullscreenUI::DrawIntRangeSetting(SettingsInterface* bsi, const char* title, const char* summary,
                                       const char* section, const char* key, int default_value, int min_value,
                                       int max_value, const char* format, bool enabled, float height, ImFont* font,
                                       ImFont* summary_font)
{
  // Controller port settings and per-game calibrations have no global value to fall back on.
  const bool game_settings = IsEditingGameSettings(bsi) &&
                             !std::string_view(section).starts_with("ArcadeControllerPort") &&
                             std::string_view(key) != "DigitalAudioOffsetMs";
  const std::optional<int> value =
    bsi->GetOptionalIntValue(section, key, game_settings ? std::nullopt : std::optional<int>(default_value));
  const SmallString value_text =
    value.has_value() ? SmallString::from_sprintf(format, value.value()) : SmallString(FSUI_VSTR("Use Global Setting"));

  if (MenuButtonWithValue(title, summary, value_text.c_str(), enabled, height, font, summary_font))
    ImGui::OpenPopup(title);

  ImGui::SetNextWindowSize(LayoutScale(500.0f, game_settings ? 256.0f : 192.0f));
  ImGui::SetNextWindowPos(ImGui::GetIO().DisplaySize * 0.5f, ImGuiCond_Always, ImVec2(0.5f, 0.5f));

  ImGui::PushFont(g_large_font);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, LayoutScale(10.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, LayoutScale(ImGuiFullscreen::LAYOUT_MENU_BUTTON_X_PADDING,
                                                              ImGuiFullscreen::LAYOUT_MENU_BUTTON_Y_PADDING));
  ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, LayoutScale(20.0f, 20.0f));

  bool is_open = true;
  if (ImGui::BeginPopupModal(title, &is_open,
                             ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove))
  {
    BeginMenuButtons();

    const float end = ImGui::GetCurrentWindow()->WorkRect.GetWidth();
    ImGui::SetNextItemWidth(end);
    s32 dlg_value = value.has_value() ? value.value() : GetEffectiveIntSetting(bsi, section, key, default_value);
    if (ImGui::SliderInt("##value", &dlg_value, min_value, max_value, format, ImGuiSliderFlags_NoInput))
    {
      bsi->SetIntValue(section, key, dlg_value);

      SetSettingsChanged(bsi);
    }

    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + LayoutScale(10.0f));
    if (game_settings &&
        MenuButtonWithoutSummary(FSUI_CSTR("Use Global Setting"), value.has_value(), LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY,
                                 g_large_font, ImVec2(0.5f, 0.0f)))
    {
      bsi->DeleteValue(section, key);
      SetSettingsChanged(bsi);
      ImGui::CloseCurrentPopup();
    }
    if (MenuButtonWithoutSummary(FSUI_CSTR("OK"), true, LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY, g_large_font,
                                 ImVec2(0.5f, 0.0f)))
    {
      ImGui::CloseCurrentPopup();
    }
    EndMenuButtons();

    ImGui::EndPopup();
  }

  ImGui::PopStyleVar(4);
  ImGui::PopFont();
}

void FullscreenUI::DrawFloatRangeSetting(SettingsInterface* bsi, const char* title, const char* summary,
                                         const char* section, const char* key, float default_value, float min_value,
                                         float max_value, const char* format, float multiplier, bool enabled,
                                         float height, ImFont* font, ImFont* summary_font)
{
  const bool game_settings =
    IsEditingGameSettings(bsi) && !std::string_view(section).starts_with("ArcadeControllerPort");
  const std::optional<float> value =
    bsi->GetOptionalFloatValue(section, key, game_settings ? std::nullopt : std::optional<float>(default_value));
  const SmallString value_text = value.has_value() ? SmallString::from_sprintf(format, value.value() * multiplier) :
                                                     SmallString(FSUI_VSTR("Use Global Setting"));

  if (MenuButtonWithValue(title, summary, value_text.c_str(), enabled, height, font, summary_font))
    ImGui::OpenPopup(title);

  ImGui::SetNextWindowSize(LayoutScale(500.0f, game_settings ? 256.0f : 192.0f));
  ImGui::SetNextWindowPos(ImGui::GetIO().DisplaySize * 0.5f, ImGuiCond_Always, ImVec2(0.5f, 0.5f));

  ImGui::PushFont(g_large_font);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, LayoutScale(10.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, LayoutScale(ImGuiFullscreen::LAYOUT_MENU_BUTTON_X_PADDING,
                                                              ImGuiFullscreen::LAYOUT_MENU_BUTTON_Y_PADDING));
  ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, LayoutScale(20.0f, 20.0f));

  bool is_open = true;
  if (ImGui::BeginPopupModal(title, &is_open,
                             ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove))
  {
    BeginMenuButtons();

    const float end = ImGui::GetCurrentWindow()->WorkRect.GetWidth();
    ImGui::SetNextItemWidth(end);
    float dlg_value =
      (value.has_value() ? value.value() : GetEffectiveFloatSetting(bsi, section, key, default_value)) * multiplier;
    if (ImGui::SliderFloat("##value", &dlg_value, min_value * multiplier, max_value * multiplier, format,
                           ImGuiSliderFlags_NoInput))
    {
      dlg_value /= multiplier;

      bsi->SetFloatValue(section, key, dlg_value);

      SetSettingsChanged(bsi);
    }

    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + LayoutScale(10.0f));
    if (game_settings &&
        MenuButtonWithoutSummary(FSUI_CSTR("Use Global Setting"), value.has_value(), LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY,
                                 g_large_font, ImVec2(0.5f, 0.0f)))
    {
      bsi->DeleteValue(section, key);
      SetSettingsChanged(bsi);
      ImGui::CloseCurrentPopup();
    }
    if (MenuButtonWithoutSummary(FSUI_CSTR("OK"), true, LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY, g_large_font,
                                 ImVec2(0.5f, 0.0f)))
    {
      ImGui::CloseCurrentPopup();
    }
    EndMenuButtons();

    ImGui::EndPopup();
  }

  ImGui::PopStyleVar(4);
  ImGui::PopFont();
}

#if 0
void FullscreenUI::DrawIntRectSetting(SettingsInterface* bsi, const char* title, const char* summary,
                                      const char* section, const char* left_key, int default_left, const char* top_key,
                                      int default_top, const char* right_key, int default_right, const char* bottom_key,
                                      int default_bottom, int min_value, int max_value, const char* format,
                                      bool enabled, float height, ImFont* font, ImFont* summary_font)
{
  const bool game_settings = IsEditingGameSettings(bsi);
  const std::optional<int> left_value =
    bsi->GetOptionalIntValue(section, left_key, game_settings ? std::nullopt : std::optional<int>(default_left));
  const std::optional<int> top_value =
    bsi->GetOptionalIntValue(section, top_key, game_settings ? std::nullopt : std::optional<int>(default_top));
  const std::optional<int> right_value =
    bsi->GetOptionalIntValue(section, right_key, game_settings ? std::nullopt : std::optional<int>(default_right));
  const std::optional<int> bottom_value =
    bsi->GetOptionalIntValue(section, bottom_key, game_settings ? std::nullopt : std::optional<int>(default_bottom));
  const SmallString value_text = SmallString::from_format(
    "{}/{}/{}/{}",
    left_value.has_value() ? TinyString::from_sprintf(format, left_value.value()) : TinyString(FSUI_VSTR("Default")),
    top_value.has_value() ? TinyString::from_sprintf(format, top_value.value()) : TinyString(FSUI_VSTR("Default")),
    right_value.has_value() ? TinyString::from_sprintf(format, right_value.value()) : TinyString(FSUI_VSTR("Default")),
    bottom_value.has_value() ? TinyString::from_sprintf(format, bottom_value.value()) : TinyString(FSUI_VSTR("Default")));

  if (MenuButtonWithValue(title, summary, value_text.c_str(), enabled, height, font, summary_font))
    ImGui::OpenPopup(title);

  ImGui::SetNextWindowSize(LayoutScale(500.0f, 370.0f));
  ImGui::SetNextWindowPos(ImGui::GetIO().DisplaySize * 0.5f, ImGuiCond_Always, ImVec2(0.5f, 0.5f));

  ImGui::PushFont(g_large_font);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, LayoutScale(10.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, LayoutScale(ImGuiFullscreen::LAYOUT_MENU_BUTTON_X_PADDING,
                                                              ImGuiFullscreen::LAYOUT_MENU_BUTTON_Y_PADDING));
  ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, LayoutScale(20.0f, 20.0f));

  bool is_open = true;
  if (ImGui::BeginPopupModal(title, &is_open,
                             ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove))
  {
    s32 dlg_left_value = static_cast<s32>(left_value.value_or(default_left));
    s32 dlg_top_value = static_cast<s32>(top_value.value_or(default_top));
    s32 dlg_right_value = static_cast<s32>(right_value.value_or(default_right));
    s32 dlg_bottom_value = static_cast<s32>(bottom_value.value_or(default_bottom));

    BeginMenuButtons();

    const float midpoint = LayoutScale(150.0f);
    const float end = (ImGui::GetCurrentWindow()->WorkRect.GetWidth() - midpoint) + ImGui::GetStyle().WindowPadding.x;
    ImGui::TextUnformatted("Left: ");
    ImGui::SameLine(midpoint);
    ImGui::SetNextItemWidth(end);
    const bool left_modified =
      ImGui::SliderInt("##left", &dlg_left_value, min_value, max_value, format, ImGuiSliderFlags_NoInput);
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + LayoutScale(10.0f));
    ImGui::TextUnformatted("Top: ");
    ImGui::SameLine(midpoint);
    ImGui::SetNextItemWidth(end);
    const bool top_modified =
      ImGui::SliderInt("##top", &dlg_top_value, min_value, max_value, format, ImGuiSliderFlags_NoInput);
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + LayoutScale(10.0f));
    ImGui::TextUnformatted("Right: ");
    ImGui::SameLine(midpoint);
    ImGui::SetNextItemWidth(end);
    const bool right_modified =
      ImGui::SliderInt("##right", &dlg_right_value, min_value, max_value, format, ImGuiSliderFlags_NoInput);
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + LayoutScale(10.0f));
    ImGui::TextUnformatted("Bottom: ");
    ImGui::SameLine(midpoint);
    ImGui::SetNextItemWidth(end);
    const bool bottom_modified =
      ImGui::SliderInt("##bottom", &dlg_bottom_value, min_value, max_value, format, ImGuiSliderFlags_NoInput);
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + LayoutScale(10.0f));
    if (left_modified)
    {
      if (IsEditingGameSettings(bsi) && dlg_left_value == default_left)
        bsi->DeleteValue(section, left_key);
      else
        bsi->SetIntValue(section, left_key, dlg_left_value);
    }
    if (top_modified)
    {
      if (IsEditingGameSettings(bsi) && dlg_top_value == default_top)
        bsi->DeleteValue(section, top_key);
      else
        bsi->SetIntValue(section, top_key, dlg_top_value);
    }
    if (right_modified)
    {
      if (IsEditingGameSettings(bsi) && dlg_right_value == default_right)
        bsi->DeleteValue(section, right_key);
      else
        bsi->SetIntValue(section, right_key, dlg_right_value);
    }
    if (bottom_modified)
    {
      if (IsEditingGameSettings(bsi) && dlg_bottom_value == default_bottom)
        bsi->DeleteValue(section, bottom_key);
      else
        bsi->SetIntValue(section, bottom_key, dlg_bottom_value);
    }

    if (left_modified || top_modified || right_modified || bottom_modified)
      SetSettingsChanged(bsi);

    if (MenuButtonWithoutSummary("OK", true, LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY, g_large_font, ImVec2(0.5f, 0.0f)))
    {
      ImGui::CloseCurrentPopup();
    }
    EndMenuButtons();

    ImGui::EndPopup();
  }

  ImGui::PopStyleVar(4);
  ImGui::PopFont();
}
#endif

void FullscreenUI::DrawIntSpinBoxSetting(SettingsInterface* bsi, const char* title, const char* summary,
                                         const char* section, const char* key, int default_value, int min_value,
                                         int max_value, int step_value, const char* format, bool enabled, float height,
                                         ImFont* font, ImFont* summary_font, bool arcade_db_default)
{
  const bool game_settings = IsEditingGameSettings(bsi);
  const std::optional<int> value =
    bsi->GetOptionalIntValue(section, key, game_settings ? std::nullopt : std::optional<int>(default_value));
  TinyString value_text;
  if (value.has_value() || arcade_db_default)
    value_text.sprintf(format, value.value_or(default_value));
  else
    value_text = FSUI_VSTR("Use Global Setting");

  static bool manual_input = false;

  if (MenuButtonWithValue(title, summary, value_text, enabled, height, font, summary_font))
  {
    ImGui::OpenPopup(title);
    manual_input = false;
  }

  ImGui::SetNextWindowSize(LayoutScale(500.0f, 192.0f));
  ImGui::SetNextWindowPos(ImGui::GetIO().DisplaySize * 0.5f, ImGuiCond_Always, ImVec2(0.5f, 0.5f));

  ImGui::PushFont(g_large_font);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, LayoutScale(10.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, LayoutScale(ImGuiFullscreen::LAYOUT_MENU_BUTTON_X_PADDING,
                                                              ImGuiFullscreen::LAYOUT_MENU_BUTTON_Y_PADDING));
  ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, LayoutScale(20.0f, 20.0f));

  bool is_open = true;
  if (ImGui::BeginPopupModal(title, &is_open,
                             ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove))
  {
    BeginMenuButtons();

    s32 dlg_value = std::clamp(value.value_or(arcade_db_default ? default_value :
                                             GetEffectiveIntSetting(bsi, section, key, default_value)),
                               min_value, max_value);
    bool dlg_value_changed = false;
    bool reset_requested = false;

    char str_value[32];
    std::snprintf(str_value, std::size(str_value), format, dlg_value);

    if (manual_input)
    {
      const float end = ImGui::GetCurrentWindow()->WorkRect.GetWidth();
      ImGui::SetNextItemWidth(end);

      std::snprintf(str_value, std::size(str_value), "%d", dlg_value);
      if (ImGui::InputText("##value", str_value, std::size(str_value), ImGuiInputTextFlags_CharsDecimal))
      {
        dlg_value = StringUtil::FromChars<s32>(str_value).value_or(dlg_value);
        dlg_value_changed = true;
      }

      ImGui::SetCursorPosY(ImGui::GetCursorPosY() + LayoutScale(10.0f));
    }
    else
    {
      const ImVec2& padding(ImGui::GetStyle().FramePadding);
      ImVec2 button_pos(ImGui::GetCursorPos());

      // Align value text in middle.
      ImGui::SetCursorPosY(
        button_pos.y +
        ((LayoutScale(LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY) + padding.y * 2.0f) - g_large_font->FontSize) * 0.5f);
      ImGui::TextUnformatted(str_value);

      s32 step = 0;
      if (FloatingButton(ICON_FA_CHEVRON_UP, padding.x, button_pos.y, -1.0f, -1.0f, 1.0f, 0.0f, true, g_large_font,
                         &button_pos, true))
      {
        step = step_value;
      }
      if (FloatingButton(ICON_FA_CHEVRON_DOWN, button_pos.x - padding.x, button_pos.y, -1.0f, -1.0f, -1.0f, 0.0f, true,
                         g_large_font, &button_pos, true))
      {
        step = -step_value;
      }
      if (FloatingButton(ICON_FA_KEYBOARD, button_pos.x - padding.x, button_pos.y, -1.0f, -1.0f, -1.0f, 0.0f, true,
                         g_large_font, &button_pos))
      {
        manual_input = true;
      }
      if (FloatingButton(ICON_FA_TRASH, button_pos.x - padding.x, button_pos.y, -1.0f, -1.0f, -1.0f, 0.0f, true,
                         g_large_font, &button_pos))
      {
        reset_requested = true;
      }

      if (step != 0)
      {
        dlg_value += step;
        dlg_value_changed = true;
      }

      ImGui::SetCursorPosY(button_pos.y + (padding.y * 2.0f) +
                           LayoutScale(LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY + 10.0f));
    }

    if (reset_requested || dlg_value_changed)
    {
      dlg_value = reset_requested ? default_value : std::clamp(dlg_value, min_value, max_value);
      if (game_settings && (reset_requested || (arcade_db_default && dlg_value == default_value)))
        bsi->DeleteValue(section, key);
      else
        bsi->SetIntValue(section, key, dlg_value);

      SetSettingsChanged(bsi);
    }

    if (MenuButtonWithoutSummary(FSUI_CSTR("OK"), true, LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY, g_large_font,
                                 ImVec2(0.5f, 0.0f)))
    {
      ImGui::CloseCurrentPopup();
    }
    EndMenuButtons();

    ImGui::EndPopup();
  }

  ImGui::PopStyleVar(4);
  ImGui::PopFont();
}

#if 0
void FullscreenUI::DrawStringListSetting(SettingsInterface* bsi, const char* title, const char* summary,
                                         const char* section, const char* key, const char* default_value,
                                         const char* const* options, const char* const* option_values,
                                         size_t option_count, bool enabled, float height, ImFont* font,
                                         ImFont* summary_font)
{
  const bool game_settings = IsEditingGameSettings(bsi);
  const std::optional<SmallString> value(bsi->GetOptionalSmallStringValue(
    section, key, game_settings ? std::nullopt : std::optional<const char*>(default_value)));

  if (option_count == 0)
  {
    // select from null entry
    while (options && options[option_count] != nullptr)
      option_count++;
  }

  size_t index = option_count;
  if (value.has_value())
  {
    for (size_t i = 0; i < option_count; i++)
    {
      if (value == option_values[i])
      {
        index = i;
        break;
      }
    }
  }

  if (MenuButtonWithValue(title, summary,
                          value.has_value() ? ((index < option_count) ? options[index] : "Unknown") :
                                              "Use Global Setting",
                          enabled, height, font, summary_font))
  {
    ImGuiFullscreen::ChoiceDialogOptions cd_options;
    cd_options.reserve(option_count + 1);
    if (game_settings)
      cd_options.emplace_back("Use Global Setting", !value.has_value());
    for (size_t i = 0; i < option_count; i++)
      cd_options.emplace_back(options[i], (value.has_value() && i == static_cast<size_t>(index)));
    OpenChoiceDialog(title, false, std::move(cd_options),
                     [game_settings, serial = game_settings && s_game_settings_entry ? s_game_settings_entry->serial : std::string(),
                      section, key, option_values](s32 index, const std::string& title, bool checked) {
                       if (index >= 0)
                       {
                         auto lock = Host::GetSettingsLock();
                         if (s_current_main_window != MainWindowType::Settings ||
                             (game_settings && (!s_game_settings_entry || !s_game_settings_interface ||
                                                s_game_settings_entry->serial != serial)) ||
                             (!game_settings && s_game_settings_interface))
                         {
                           CloseChoiceDialog();
                           return;
                         }
                         SettingsInterface* bsi = GetEditingSettingsInterface(game_settings);
                         if (game_settings)
                         {
                           if (index == 0)
                             bsi->DeleteValue(section, key);
                           else
                             bsi->SetStringValue(section, key, option_values[index - 1]);
                         }
                         else
                         {
                           bsi->SetStringValue(section, key, option_values[index]);
                         }

                         SetSettingsChanged(bsi);
                       }

                       CloseChoiceDialog();
                     });
  }
}
#endif

template<typename DataType, typename SizeType>
void FullscreenUI::DrawEnumSetting(SettingsInterface* bsi, const char* title, const char* summary, const char* section,
                                   const char* key, DataType default_value,
                                   std::optional<DataType> (*from_string_function)(const char* str),
                                   const char* (*to_string_function)(DataType value),
                                   const char* (*to_display_string_function)(DataType value), SizeType option_count,
                                   bool enabled /*= true*/,
                                   float height /*= ImGuiFullscreen::LAYOUT_MENU_BUTTON_HEIGHT*/,
                                   ImFont* font /*= g_large_font*/, ImFont* summary_font /*= g_medium_font*/,
                                   const char* inherit_label /*= nullptr*/)
{
  const bool game_settings = IsEditingGameSettings(bsi);
  const char* inherited_label = inherit_label ? inherit_label : FSUI_CSTR("Use Global Setting");
  const std::optional<SmallString> value(bsi->GetOptionalSmallStringValue(
    section, key, game_settings ? std::nullopt : std::optional<const char*>(to_string_function(default_value))));

  const std::optional<DataType> typed_value(value.has_value() ? from_string_function(value->c_str()) : std::nullopt);

  if (MenuButtonWithValue(title, summary,
                          typed_value.has_value() ? to_display_string_function(typed_value.value()) : inherited_label,
                          enabled, height, font, summary_font))
  {
    ImGuiFullscreen::ChoiceDialogOptions cd_options;
    cd_options.reserve(static_cast<u32>(option_count) + 1);
    if (game_settings)
      cd_options.emplace_back(inherited_label, !value.has_value());
    for (u32 i = 0; i < static_cast<u32>(option_count); i++)
      cd_options.emplace_back(to_display_string_function(static_cast<DataType>(i)),
                              (typed_value.has_value() && i == static_cast<u32>(typed_value.value())));
    OpenChoiceDialog(title, false, std::move(cd_options),
                     [section = TinyString(section), key = TinyString(key), to_string_function, game_settings,
                      serial = game_settings && s_game_settings_entry ? s_game_settings_entry->serial : std::string()](s32 index, const std::string& title, bool checked) {
                       if (index >= 0)
                       {
                         auto lock = Host::GetSettingsLock();
                         if (s_current_main_window != MainWindowType::Settings ||
                             (game_settings && (!s_game_settings_entry || !s_game_settings_interface ||
                                                s_game_settings_entry->serial != serial)) ||
                             (!game_settings && s_game_settings_interface))
                         {
                           CloseChoiceDialog();
                           return;
                         }
                         SettingsInterface* bsi = GetEditingSettingsInterface(game_settings);
                         if (game_settings)
                         {
                           if (index == 0)
                             bsi->DeleteValue(section, key);
                           else
                             bsi->SetStringValue(section, key, to_string_function(static_cast<DataType>(index - 1)));
                         }
                         else
                         {
                           bsi->SetStringValue(section, key, to_string_function(static_cast<DataType>(index)));
                         }

                         SetSettingsChanged(bsi);
                       }

                       CloseChoiceDialog();
                     });
  }
}
void FullscreenUI::DrawFloatListSetting(SettingsInterface* bsi, const char* title, const char* summary,
                                        const char* section, const char* key, float default_value,
                                        const char* const* options, const float* option_values, size_t option_count,
                                        bool translate_options, bool enabled, float height, ImFont* font,
                                        ImFont* summary_font)
{
  const bool game_settings = IsEditingGameSettings(bsi);
  const std::optional<float> value(
    bsi->GetOptionalFloatValue(section, key, game_settings ? std::nullopt : std::optional<float>(default_value)));

  if (option_count == 0)
  {
    // select from null entry
    while (options && options[option_count] != nullptr)
      option_count++;
  }

  size_t index = option_count;
  if (value.has_value())
  {
    for (size_t i = 0; i < option_count; i++)
    {
      if (value == option_values[i])
      {
        index = i;
        break;
      }
    }
  }

  if (MenuButtonWithValue(
        title, summary,
        value.has_value() ?
          ((index < option_count) ?
             (translate_options ? Host::TranslateToCString(TR_CONTEXT, options[index]) : options[index]) :
             FSUI_CSTR("Unknown")) :
          FSUI_CSTR("Use Global Setting"),
        enabled, height, font, summary_font))
  {
    ImGuiFullscreen::ChoiceDialogOptions cd_options;
    cd_options.reserve(option_count + 1);
    if (game_settings)
      cd_options.emplace_back(FSUI_CSTR("Use Global Setting"), !value.has_value());
    for (size_t i = 0; i < option_count; i++)
    {
      cd_options.emplace_back(translate_options ? Host::TranslateToString(TR_CONTEXT, options[i]) :
                                                  std::string(options[i]),
                              (value.has_value() && i == static_cast<size_t>(index)));
    }
    OpenChoiceDialog(title, false, std::move(cd_options),
                     [game_settings, serial = game_settings && s_game_settings_entry ? s_game_settings_entry->serial : std::string(),
                      section = TinyString(section), key = TinyString(key),
                      option_values](s32 index, const std::string& title, bool checked) {
                       if (index >= 0)
                       {
                         auto lock = Host::GetSettingsLock();
                         if (s_current_main_window != MainWindowType::Settings ||
                             (game_settings && (!s_game_settings_entry || !s_game_settings_interface ||
                                                s_game_settings_entry->serial != serial)) ||
                             (!game_settings && s_game_settings_interface))
                         {
                           CloseChoiceDialog();
                           return;
                         }
                         SettingsInterface* bsi = GetEditingSettingsInterface(game_settings);
                         if (game_settings)
                         {
                           if (index == 0)
                             bsi->DeleteValue(section, key);
                           else
                             bsi->SetFloatValue(section, key, option_values[index - 1]);
                         }
                         else
                         {
                           bsi->SetFloatValue(section, key, option_values[index]);
                         }

                         SetSettingsChanged(bsi);
                       }

                       CloseChoiceDialog();
                     });
  }
}

void FullscreenUI::DrawFolderSetting(SettingsInterface* bsi, const char* title, const char* section, const char* key,
                                     const std::string& runtime_var,
                                     float height /* = ImGuiFullscreen::LAYOUT_MENU_BUTTON_HEIGHT */,
                                     ImFont* font /* = g_large_font */, ImFont* summary_font /* = g_medium_font */)
{
  if (MenuButton(title, runtime_var.c_str()))
  {
    OpenFileSelector(title, true,
                     [game_settings = IsEditingGameSettings(bsi), section = TinyString(section),
                      key = TinyString(key)](const std::string& dir) {
                       if (dir.empty())
                         return;

                       auto lock = Host::GetSettingsLock();
                       SettingsInterface* bsi = GetEditingSettingsInterface(game_settings);
                       std::string relative_path(Path::MakeRelative(dir, EmuFolders::DataRoot));
                       bsi->SetStringValue(section.c_str(), key.c_str(), relative_path.c_str());
                       SetSettingsChanged(bsi);

                       Host::RunOnCPUThread(&EmuFolders::Update);
                       s_cover_image_map.clear();

                       CloseFileSelector();
                     });
  }
}

bool FullscreenUI::SaveGameSettings(bool retry, std::string* saved_serial)
{
  if (!s_game_settings_changed.load(std::memory_order_acquire))
    return true;
  if (s_game_settings_save_failed && !retry)
    return false;
  if (!s_game_settings_interface || !s_game_settings_entry)
    return false;

  Error error;
  s_game_settings_interface->RemoveEmptySections();
  const std::string& filename = s_game_settings_interface->GetFileName();
  const bool saved = s_game_settings_interface->IsEmpty() ?
                       (!FileSystem::FileExists(filename.c_str()) || FileSystem::DeleteFile(filename.c_str(), &error)) :
                       s_game_settings_interface->Save(&error);
  if (!saved)
  {
    s_game_settings_save_failed = true;
    ERROR_LOG("Failed to save game settings '{}': {}", filename, error.GetDescription());
    ImGuiFullscreen::OpenInfoMessageDialog(
      FSUI_STR("Error"), fmt::format(FSUI_FSTR("An error occurred while saving game settings:\n{}"),
                                      error.GetDescription()));
    return false;
  }

  s_game_settings_changed.store(false, std::memory_order_release);
  s_game_settings_save_failed = false;
  *saved_serial = s_game_settings_entry->serial;
  return true;
}

void FullscreenUI::ReloadSavedGameSettings(std::string serial)
{
  if (serial.empty())
    return;
  Host::RunOnCPUThread([serial = std::move(serial)]() {
    if (System::IsValid() && System::GetGameSerial() == serial)
      System::ReloadGameSettings(false);
  });
}

void FullscreenUI::SwitchToSettings()
{
  if (s_current_main_window != MainWindowType::Settings)
    s_settings_return_window = s_current_main_window;

  std::string saved_serial;
  {
    auto lock = Host::GetSettingsLock();
    if (!SaveGameSettings(true, &saved_serial))
      return;
    s_game_settings_entry.reset();
    s_game_settings_interface.reset();
  }
  ReloadSavedGameSettings(std::move(saved_serial));

  s_graphics_adapter_list_api.reset();
  ResetPostProcessingChain();
  {
    auto lock = Host::GetSettingsLock();
    PopulateGameListDirectoryCache(Host::Internal::GetBaseSettingsLayer());
  }

  s_current_main_window = MainWindowType::Settings;
  s_settings_page = SettingsPage::Interface;
  QueueResetFocus(FocusResetType::ViewChanged);
}

bool FullscreenUI::SwitchToGameSettingsForSet(std::string_view serial, std::string_view path)
{
  const Arcade::Database::GameDefinition* game = Arcade::Database::GetGame(serial);
  if (!game)
    return false;

  std::string saved_serial;
  {
    auto lock = Host::GetSettingsLock();
    if (!SaveGameSettings(true, &saved_serial))
      return false;
  }
  ReloadSavedGameSettings(std::move(saved_serial));

  Error error;
  std::unique_ptr<INISettingsInterface> settings = System::LoadGameSettings(game->id, &error);
  if (!settings)
  {
    ImGuiFullscreen::OpenInfoMessageDialog(FSUI_STR("Error"), std::string(error.GetDescription()));
    return false;
  }

  if (s_current_main_window != MainWindowType::Settings)
    s_settings_return_window = s_current_main_window;

  {
    auto lock = Host::GetSettingsLock();
    if (s_game_settings_changed.load(std::memory_order_acquire))
      return false;
    s_game_settings_entry = std::make_unique<GameList::Entry>();
    s_game_settings_entry->serial = game->id;
    s_game_settings_entry->path = path;
    s_game_settings_entry->title = game->title;
    s_game_settings_interface = std::move(settings);
  }
  s_graphics_adapter_list_api.reset();
  ResetPostProcessingChain();
  s_current_main_window = MainWindowType::Settings;
  s_settings_page = SettingsPage::Interface;
  QueueResetFocus(FocusResetType::ViewChanged);
  return true;
}

void FullscreenUI::SwitchToGameSettings()
{
  SwitchToGameSettingsForSet(System::GetGameSerial(), System::GetDiscPath());
}

void FullscreenUI::SwitchToGameSettingsForPath(const std::string& path)
{
  auto lock = GameList::GetLock();
  const GameList::Entry* entry = GameList::GetEntryForPath(path);
  if (entry && Arcade::Database::IdentifyGamePath(path))
    SwitchToGameSettings(entry);
}

void FullscreenUI::SwitchToGameSettings(const GameList::Entry* entry)
{
  const Arcade::Database::GameDefinition* game = Arcade::Database::GetGame(entry->serial);
  if (!game)
    game = Arcade::Database::IdentifyGamePath(entry->path);
  if (!game)
    return;

  if (SwitchToGameSettingsForSet(game->id, entry->path))
  {
    *s_game_settings_entry = *entry;
    s_game_settings_entry->serial = game->id;
  }
}

void FullscreenUI::PopulateGraphicsAdapterList(RenderAPI api)
{
  if (s_graphics_adapter_list_api == api)
    return;

  s_graphics_adapter_list_cache = GPUDevice::GetAdapterListForAPI(api);
  s_graphics_adapter_list_api = api;
}

void FullscreenUI::PopulateGameListDirectoryCache(SettingsInterface* si)
{
  s_game_list_directories_cache.clear();
  for (std::string& dir : si->GetStringList("GameList", "Paths"))
    s_game_list_directories_cache.emplace_back(std::move(dir), false);
  for (std::string& dir : si->GetStringList("GameList", "RecursivePaths"))
    s_game_list_directories_cache.emplace_back(std::move(dir), true);
}

void FullscreenUI::DoCopyGameSettings()
{
  if (!s_game_settings_interface)
    return;

  SettingsInterface& base_si = *Host::Internal::GetBaseSettingsLayer();
  Settings temp_settings;
  temp_settings.Load(base_si, base_si, base_si);
  temp_settings.Save(*s_game_settings_interface, true);
  ResetPostProcessingChain();
  SetSettingsChanged(s_game_settings_interface.get());

  ShowToast("Game Settings Copied", fmt::format(FSUI_FSTR("Game settings initialized with global settings for '{}'."),
                                                Path::GetFileTitle(s_game_settings_interface->GetFileName())));
}

void FullscreenUI::DoClearGameSettings()
{
  if (!s_game_settings_interface)
    return;

  s_game_settings_interface->Clear();
  ResetPostProcessingChain();
  SetSettingsChanged(s_game_settings_interface.get());

  ShowToast("Game Settings Cleared", fmt::format(FSUI_FSTR("Game settings have been cleared for '{}'."),
                                                 Path::GetFileTitle(s_game_settings_interface->GetFileName())));
}

void FullscreenUI::DrawSettingsWindow()
{
  ImGuiIO& io = ImGui::GetIO();
  const ImVec2 heading_size =
    ImVec2(io.DisplaySize.x, LayoutScale(LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY) +
                               (LayoutScale(LAYOUT_MENU_BUTTON_Y_PADDING) * 2.0f) + LayoutScale(2.0f));

  const float bg_alpha = System::IsValid() ? (s_settings_page == SettingsPage::PostProcessing ? 0.50f : 0.90f) : 1.0f;

  if (BeginFullscreenWindow(ImVec2(0.0f, 0.0f), heading_size, "settings_category",
                            ImVec4(UIPrimaryColor.x, UIPrimaryColor.y, UIPrimaryColor.z, bg_alpha)))
  {
    static constexpr float ITEM_WIDTH = 25.0f;

    struct SettingsPageEntry
    {
      SettingsPage page;
      const char* icon;
      const char* title;
    };

    // Match the windowed Settings menu exactly: same order, labels, and white icon artwork.
    static constexpr SettingsPageEntry global_pages[] = {
      {SettingsPage::Interface, "fullscreenui/settings/settings-3-line.png", FSUI_NSTR("Interface")},
      {SettingsPage::GameList, "fullscreenui/settings/folder-open-line.png", FSUI_NSTR("Game List")},
      {SettingsPage::Folders, "fullscreenui/settings/folder-settings-line.png", FSUI_NSTR("Folders")},
      {SettingsPage::Machine, "fullscreenui/settings/chip-2-line.png", FSUI_NSTR("Machine")},
      {SettingsPage::Operator, "fullscreenui/settings/chip-line.png", FSUI_NSTR("Operator")},
      {SettingsPage::Controls, "fullscreenui/settings/arcade-cabinet-100.png", FSUI_NSTR("Controls")},
      {SettingsPage::Hotkey, "fullscreenui/settings/keyboard-line.png", FSUI_NSTR("Hotkeys")},
      {SettingsPage::Graphics, "fullscreenui/settings/image-fill.png", FSUI_NSTR("Graphics")},
      {SettingsPage::PostProcessing, "fullscreenui/settings/sun-fill.png", FSUI_NSTR("Post-Processing")},
      {SettingsPage::Audio, "fullscreenui/settings/volume-up-line.png", FSUI_NSTR("Audio")},
      {SettingsPage::Advanced, "fullscreenui/settings/alert-line.png", FSUI_NSTR("Advanced")},
    };
    static constexpr SettingsPageEntry per_game_pages[] = {
      {SettingsPage::Interface, "fullscreenui/settings/settings-3-line.png", FSUI_NSTR("Interface")},
      {SettingsPage::Machine, "fullscreenui/settings/chip-2-line.png", FSUI_NSTR("Machine")},
      {SettingsPage::Operator, "fullscreenui/settings/chip-line.png", FSUI_NSTR("Operator")},
      {SettingsPage::Controls, "fullscreenui/settings/arcade-cabinet-100.png", FSUI_NSTR("Controls")},
      {SettingsPage::MemoryCards, "fullscreenui/settings/folder-open-line.png", FSUI_NSTR("Memory Cards")},
      {SettingsPage::SystemLink, "fullscreenui/settings/global-line.png", FSUI_NSTR("System Link")},
      {SettingsPage::Graphics, "fullscreenui/settings/image-fill.png", FSUI_NSTR("Graphics")},
      {SettingsPage::PostProcessing, "fullscreenui/settings/sun-fill.png", FSUI_NSTR("Post-Processing")},
      {SettingsPage::Audio, "fullscreenui/settings/volume-up-line.png", FSUI_NSTR("Audio")},
      {SettingsPage::Advanced, "fullscreenui/settings/alert-line.png", FSUI_NSTR("Advanced")},
    };

    const bool game_settings = IsEditingGameSettings(GetEditingSettingsInterface());
    const Arcade::Database::GameDefinition* arcade_game = nullptr;
    if (game_settings && s_game_settings_entry)
    {
      arcade_game = Arcade::Database::GetGame(s_game_settings_entry->serial);
      if (!arcade_game)
        arcade_game = Arcade::Database::IdentifyGamePath(s_game_settings_entry->path);
    }
    const bool supports_system_link = arcade_game && arcade_game->supports_system_link;
    const bool supports_memory_cards = arcade_game && KonamiSystem573::GameHasMemoryCardReader(*arcade_game);

    const SettingsPageEntry* pages = global_pages;
    u32 count = static_cast<u32>(std::size(global_pages));
    std::array<SettingsPageEntry, std::size(per_game_pages)> visible_pages;
    if (game_settings)
    {
      count = 0;
      for (const SettingsPageEntry& page : per_game_pages)
      {
        if ((page.page == SettingsPage::MemoryCards && !supports_memory_cards) ||
            (page.page == SettingsPage::SystemLink && !supports_system_link))
        {
          continue;
        }

        visible_pages[count++] = page;
      }
      pages = visible_pages.data();
    }

    u32 index = 0;
    bool page_found = false;
    for (u32 i = 0; i < count; i++)
    {
      if (pages[i].page == s_settings_page)
      {
        index = i;
        page_found = true;
        break;
      }
    }
    if (!page_found)
      s_settings_page = pages[0].page;

    BeginNavBar();

    if (!ImGui::IsPopupOpen(0u, ImGuiPopupFlags_AnyPopup))
    {
      if (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft, true) ||
          ImGui::IsKeyPressed(ImGuiKey_NavGamepadTweakSlow, true) || ImGui::IsKeyPressed(ImGuiKey_LeftArrow, true))
      {
        index = (index == 0) ? (count - 1) : (index - 1);
        s_settings_page = pages[index].page;
        QueueResetFocus(FocusResetType::Other);
      }
      else if (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadRight, true) ||
               ImGui::IsKeyPressed(ImGuiKey_NavGamepadTweakFast, true) ||
               ImGui::IsKeyPressed(ImGuiKey_RightArrow, true))
      {
        index = (index + 1) % count;
        s_settings_page = pages[index].page;
        QueueResetFocus(FocusResetType::Other);
      }
    }

    if (NavButton(ICON_FA_BACKWARD, true, true))
      ReturnToPreviousWindow();

    if (s_game_settings_entry)
      NavTitle(s_game_settings_entry->title.c_str());
    else
      NavTitle(Host::TranslateToCString(TR_CONTEXT, pages[index].title));

    RightAlignNavButtons(count, ITEM_WIDTH, LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY);

    for (u32 i = 0; i < count; i++)
    {
      if (NavImageButton(pages[i].icon, GetCachedTexture(pages[i].icon), i == index, true, ITEM_WIDTH,
                         LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY))
      {
        s_settings_page = pages[i].page;
        QueueResetFocus(FocusResetType::Other);
      }
    }

    EndNavBar();
  }

  EndFullscreenWindow();

  // we have to do this here, because otherwise it uses target, and jumps a frame later.
  // don't do it for popups opening/closing, otherwise we lose our position
  if (IsFocusResetFromWindowChange())
    ImGui::SetNextWindowScroll(ImVec2(0.0f, 0.0f));

  if (BeginFullscreenWindow(
        ImVec2(0.0f, heading_size.y),
        ImVec2(io.DisplaySize.x, io.DisplaySize.y - heading_size.y - LayoutScale(LAYOUT_FOOTER_HEIGHT)),
        TinyString::from_format("settings_page_{}", static_cast<u32>(s_settings_page)).c_str(),
        ImVec4(UIBackgroundColor.x, UIBackgroundColor.y, UIBackgroundColor.z, bg_alpha), 0.0f,
        ImVec2(ImGuiFullscreen::LAYOUT_MENU_WINDOW_X_PADDING, 0.0f)))
  {
    ResetFocusHere();

    if (ImGui::IsWindowFocused() && WantsToCloseMenu())
      ReturnToPreviousWindow();

    auto lock = Host::GetSettingsLock();

    switch (s_settings_page)
    {
      case SettingsPage::Summary:
        DrawSummarySettingsPage();
        break;

      case SettingsPage::Interface:
        DrawInterfaceSettingsPage();
        break;

      case SettingsPage::GameList:
        DrawGameListSettingsPage();
        break;

      case SettingsPage::Folders:
        DrawFoldersSettingsPage();
        break;

      case SettingsPage::Emulation:
        DrawEmulationSettingsPage();
        break;

      case SettingsPage::Machine:
        DrawMachineSettingsPage();
        break;

      case SettingsPage::Graphics:
        DrawGraphicsSettingsPage();
        break;

      case SettingsPage::PostProcessing:
        DrawPostProcessingSettingsPage();
        break;

      case SettingsPage::Audio:
        DrawAudioSettingsPage();
        break;

      case SettingsPage::Controls:
        DrawControlsSettingsPage();
        break;

      case SettingsPage::Operator:
        DrawOperatorSettingsPage();
        break;

      case SettingsPage::MemoryCards:
        DrawMemoryCardSettingsPage();
        break;

      case SettingsPage::SystemLink:
        DrawSystemLinkSettingsPage();
        break;

      case SettingsPage::Hotkey:
        DrawHotkeySettingsPage();
        break;

      case SettingsPage::Achievements:
        DrawAchievementsSettingsPage();
        break;

      case SettingsPage::Advanced:
        DrawAdvancedSettingsPage();
        break;

      default:
        break;
    }
  }

  EndFullscreenWindow();

  if (IsGamepadInputSource())
  {
    SetFullscreenFooterText(std::array{std::make_pair(ICON_PF_XBOX_DPAD_LEFT_RIGHT, FSUI_VSTR("Change Page")),
                                       std::make_pair(ICON_PF_XBOX_DPAD_UP_DOWN, FSUI_VSTR("Navigate")),
                                       std::make_pair(ICON_PF_BUTTON_A, FSUI_VSTR("Select")),
                                       std::make_pair(ICON_PF_BUTTON_B, FSUI_VSTR("Back"))});
  }
  else
  {
    SetFullscreenFooterText(std::array{std::make_pair(ICON_PF_ARROW_LEFT ICON_PF_ARROW_RIGHT, FSUI_VSTR("Change Page")),
                                       std::make_pair(ICON_PF_ARROW_UP ICON_PF_ARROW_DOWN, FSUI_VSTR("Navigate")),
                                       std::make_pair(ICON_PF_ENTER, FSUI_VSTR("Select")),
                                       std::make_pair(ICON_PF_ESC, FSUI_VSTR("Back"))});
  }
}

static const Arcade::Database::GameDefinition* GetArcadeGameForEntry(const GameList::Entry* entry)
{
  if (!entry)
    return nullptr;

  if (const Arcade::Database::GameDefinition* game = Arcade::Database::GetGame(entry->serial))
    return game;
  return Arcade::Database::IdentifyGamePath(entry->path);
}

static bool ArcadeGameSupportsSaveStates(const Arcade::Database::GameDefinition* game)
{
  if (!game)
    return false;

  const Arcade::Database::SystemDefinition* system = Arcade::Database::GetSystem(game->system_id);
  return system && Arcade::MachineHandlerSupportsSaveStates(system->machine_handler, *game);
}

static std::string GetArcadeControllerDescription(const Arcade::ArcadePortProfile& port)
{
  const Arcade::ArcadeControllerTypeInfo* type = Arcade::GetArcadeControllerTypeInfo(port.controller_type);
  if (!type || port.controller_type == Arcade::ArcadeControllerType::None)
    return {};

  std::string description(type->display_name);
  if (port.controller_type == Arcade::ArcadeControllerType::Arcade)
  {
    if (port.joystick_mode == Arcade::ArcadeJoystickMode::FourWay)
      description.append(" / 4-Way");
    else if (port.joystick_mode == Arcade::ArcadeJoystickMode::EightWay)
      description.append(" / 8-Way");
  }
  return description;
}

static std::string GetArcadeControllerSummary(std::string_view set_name)
{
  const Arcade::ArcadeGameControlProfile* profile = Arcade::GetArcadeGameControlProfile(set_name);
  if (!profile)
    return {};

  std::vector<std::pair<std::string, u32>> groups;
  for (const Arcade::ArcadePortProfile& port : profile->ports)
  {
    std::string description = GetArcadeControllerDescription(port);
    if (description.empty())
      continue;

    const auto it = std::find_if(groups.begin(), groups.end(), [&description](const auto& group) {
      return group.first == description;
    });
    if (it == groups.end())
      groups.emplace_back(std::move(description), 1u);
    else
      it->second++;
  }

  SmallString summary;
  for (const auto& [description, count] : groups)
  {
    if (!summary.empty())
      summary.append(", ");
    if (count > 1)
      summary.append_format("{} x ", count);
    summary.append(description);
  }
  return std::string(summary);
}

void FullscreenUI::DrawSummarySettingsPage()
{
  BeginMenuButtons();

  MenuHeading(FSUI_CSTR("Arcade Set"));

  const Arcade::Database::GameDefinition* game = GetArcadeGameForEntry(s_game_settings_entry.get());
  if (s_game_settings_entry && game)
  {
    const auto copy_field = [](const char* label, const char* icon, const std::string& value, const char* message) {
      if (!value.empty() && MenuButton(IconStackString<128>(icon, label), value.c_str(), true))
        CopyTextToClipboard(Host::TranslateToString(TR_CONTEXT, message), value);
    };

    copy_field(FSUI_NSTR("Title"), ICON_FA_WINDOW_MAXIMIZE, game->title,
               FSUI_NSTR("Title copied to clipboard."));
    copy_field(FSUI_NSTR("Set Name"), ICON_FA_PAGER, game->id, FSUI_NSTR("Set name copied to clipboard."));
    copy_field(FSUI_NSTR("Set Path"), ICON_FA_FOLDER_OPEN, s_game_settings_entry->path,
               FSUI_NSTR("Set path copied to clipboard."));

    if (const Arcade::Database::SystemDefinition* system = Arcade::Database::GetSystem(game->system_id))
    {
      copy_field(FSUI_NSTR("Arcade System"), ICON_FA_MICROCHIP, system->name,
                 FSUI_NSTR("Arcade system copied to clipboard."));
      copy_field(FSUI_NSTR("Hardware"), ICON_FA_HDD, system->hardware_family,
                 FSUI_NSTR("Hardware copied to clipboard."));
    }

    copy_field(FSUI_NSTR("Manufacturer"), ICON_FA_BUILDING, game->manufacturer,
               FSUI_NSTR("Manufacturer copied to clipboard."));
    copy_field(FSUI_NSTR("Genre"), ICON_FA_TAGS, game->genre, FSUI_NSTR("Genre copied to clipboard."));
    copy_field(FSUI_NSTR("Region"), ICON_FA_GLOBE, game->region, FSUI_NSTR("Region copied to clipboard."));

    if (game->year != 0)
    {
      const std::string year = std::to_string(game->year);
      copy_field(FSUI_NSTR("Release Year"), ICON_FA_CALENDAR, year,
                 FSUI_NSTR("Release year copied to clipboard."));
    }

    const std::string controllers = GetArcadeControllerSummary(game->id);
    copy_field(FSUI_NSTR("Controllers"), ICON_PF_GAMEPAD_ALT, controllers,
               FSUI_NSTR("Controller summary copied to clipboard."));
  }
  else
  {
    ActiveButton(FSUI_ICONSTR(ICON_FA_BAN, "Arcade metadata is unavailable for this set."), false, false,
                 LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY);
  }

  MenuHeading(FSUI_CSTR("Options"));
  if (MenuButton(FSUI_ICONSTR(ICON_FA_COPY, "Copy Settings"),
                 FSUI_CSTR("Copies the current global settings to this arcade set.")))
    DoCopyGameSettings();
  if (MenuButton(FSUI_ICONSTR(ICON_FA_TRASH, "Clear Settings"),
                 FSUI_CSTR("Clears all settings set for this arcade set.")))
    DoClearGameSettings();

  EndMenuButtons();
}

void FullscreenUI::DrawInterfaceSettingsPage()
{
  SettingsInterface* bsi = GetEditingSettingsInterface();

  BeginMenuButtons();

  MenuHeading(FSUI_CSTR("Behavior"));

  DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_PAUSE, "Pause On Start"),
                    FSUI_CSTR("Pauses the emulator when a game is started."), "Main", "StartPaused", false);
  DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_VIDEO, "Pause On Focus Loss"),
                    FSUI_CSTR("Pauses the emulator when you minimize the window or switch to another "
                              "application, and unpauses when you switch back."),
                    "Main", "PauseOnFocusLoss", false);
  DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_GAMEPAD, "Pause On Controller Disconnection"),
                    FSUI_CSTR("Pauses the emulator when a controller with bindings is disconnected."), "Main",
                    "PauseOnControllerDisconnection", false);
  DrawToggleSetting(
    bsi, FSUI_ICONSTR(ICON_FA_POWER_OFF, "Confirm Power Off"),
    FSUI_CSTR("Determines whether a prompt will be displayed to confirm shutting down the emulator/game "
              "when the hotkey is pressed."),
    "Main", "ConfirmPowerOff", true);
  DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_SAVE, "Save State For Resume"),
                    FSUI_CSTR("Saves a resume state when shutting down a supported game."), "Main",
                    "SaveStateOnExit", false);
  if (!IsEditingGameSettings(bsi))
  {
    DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_WINDOW_MAXIMIZE, "Start Fullscreen"),
                      FSUI_CSTR("Automatically switches to fullscreen mode when the program is started."), "Main",
                      "StartFullscreen", false);
  }
  DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_MOUSE, "Double-Click Toggles Fullscreen"),
                    FSUI_CSTR("Switches between full screen and windowed when the window is double-clicked."), "Main",
                    "DoubleClickTogglesFullscreen", true);
  DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_WINDOW_MAXIMIZE, "Render To Separate Window"),
                    FSUI_CSTR("Renders the game in a separate window instead of the main window."), "Main",
                    "RenderToSeparateWindow", false);
  DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_DESKTOP, "Hide Main Window When Running"),
                    FSUI_CSTR("Hides the main window when the game is running in a separate window."), "Main",
                    "HideMainWindowWhenRunning", false,
                    GetEffectiveBoolSetting(bsi, "Main", "RenderToSeparateWindow", false));
  DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_WINDOW_MAXIMIZE, "Disable Window Resizing"),
                    FSUI_CSTR("Prevents resizing the game window."), "Main", "DisableWindowResize", false);
  DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_MOUSE_POINTER, "Hide Cursor In Fullscreen"),
                    FSUI_CSTR("Hides the mouse pointer/cursor when the emulator is in fullscreen mode."), "Main",
                    "HideCursorInFullscreen", true);
  DrawToggleSetting(
    bsi, FSUI_ICONSTR(ICON_FA_MAGIC, "Inhibit Screensaver"),
    FSUI_CSTR("Prevents the screen saver from activating and the host from sleeping while emulation is running."),
    "Main", "InhibitScreensaver", true);

  if (!IsEditingGameSettings(bsi))
  {
    if (DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_PAINT_BRUSH, "Use Light Theme"),
                          FSUI_CSTR("Uses a light coloured theme instead of the default dark theme."), "Main",
                          "UseLightFullscreenUITheme", false))
    {
      ImGuiFullscreen::SetTheme(bsi->GetBoolValue("Main", "UseLightFullscreenUITheme", false));
    }

    // Have to do this the annoying way, because it's host-derived.
    const auto language_list = Host::GetAvailableLanguageList();
    TinyString current_language = bsi->GetTinyStringValue("Main", "Language", "");
    const char* current_language_name = "Unknown";
    for (const auto& [language, code] : language_list)
    {
      if (current_language == code)
        current_language_name = language;
    }
    if (MenuButtonWithValue(FSUI_ICONSTR(ICON_FA_LANGUAGE, "UI Language"),
                            FSUI_CSTR("Chooses the language used for UI elements."), current_language_name))
    {
      ImGuiFullscreen::ChoiceDialogOptions options;
      for (const auto& [language, code] : language_list)
        options.emplace_back(fmt::format("{} [{}]", language, code), (current_language == code));
      OpenChoiceDialog(FSUI_ICONSTR(ICON_FA_LANGUAGE, "UI Language"), false, std::move(options),
                       [language_list](s32 index, const std::string& title, bool checked) {
                         if (static_cast<u32>(index) >= language_list.size())
                           return;

                         Host::RunOnCPUThread(
                           [language = language_list[index].second]() { Host::ChangeLanguage(language); });
                         ImGuiFullscreen::CloseChoiceDialog();
                       });
    }
  }

#if !defined(ENABLE_DISCORD_PRESENCE) || ENABLE_DISCORD_PRESENCE
  MenuHeading(FSUI_CSTR("Integration"));
  DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_CHARGING_STATION, "Enable Discord Presence"),
                    FSUI_CSTR("Shows the game you are currently playing as part of your profile in Discord."), "Main",
                    "EnableDiscordPresence", false);
#endif

  if (!IsEditingGameSettings(bsi))
    DrawOSDSettings(bsi);

  EndMenuButtons();
}

void FullscreenUI::DrawOSDSettings(SettingsInterface* bsi)
{
  MenuHeading(FSUI_CSTR("On-Screen Display"));
  DrawIntSpinBoxSetting(bsi, FSUI_ICONSTR(ICON_FA_SEARCH, "OSD Scale"),
                        FSUI_CSTR("Determines how large the on-screen messages and monitor are."), "Display",
                        "OSDScale", 100, 25, 500, 1, "%d%%");
  DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_LIST, "Show OSD Messages"),
                    FSUI_CSTR("Shows on-screen-display messages when events occur."), "Display", "ShowOSDMessages",
                    true);
  DrawToggleSetting(
    bsi, FSUI_ICONSTR(ICON_FA_CLOCK, "Show Speed"),
    FSUI_CSTR(
      "Shows the current emulation speed of the system in the top-right corner of the display as a percentage."),
    "Display", "ShowSpeed", false);
  DrawToggleSetting(
    bsi, FSUI_ICONSTR(ICON_FA_RULER, "Show FPS"),
    FSUI_CSTR("Shows the number of frames (or v-syncs) displayed per second by the system in the top-right "
              "corner of the display."),
    "Display", "ShowFPS", false);
  DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_BARS, "Show GPU Statistics"),
                    FSUI_CSTR("Shows information about the emulated GPU in the top-right corner of the display."),
                    "Display", "ShowGPUStatistics", false);
  DrawToggleSetting(
    bsi, FSUI_ICONSTR(ICON_FA_STOPWATCH, "Show Latency Statistics"),
    FSUI_CSTR("Shows information about input and audio latency in the top-right corner of the display."), "Display",
    "ShowLatencyStatistics", false);
  DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_BATTERY_HALF, "Show CPU Usage"),
                    FSUI_CSTR("Shows the host's CPU usage based on threads in the top-right corner of the display."),
                    "Display", "ShowCPU", false);
  DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_SPINNER, "Show GPU Usage"),
                    FSUI_CSTR("Shows the host's GPU usage in the top-right corner of the display."), "Display",
                    "ShowGPU", false);
  DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_RULER_HORIZONTAL, "Show Frame Times"),
                    FSUI_CSTR("Shows a visual history of frame times in the upper-left corner of the display."),
                    "Display", "ShowFrameTimes", false);
  DrawToggleSetting(
    bsi, FSUI_ICONSTR(ICON_FA_RULER_VERTICAL, "Show Resolution"),
    FSUI_CSTR("Shows the current rendering resolution of the system in the top-right corner of the display."),
    "Display", "ShowResolution", false);
  DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_GAMEPAD, "Show Inputs"),
                    FSUI_CSTR("Shows the current input state for the game."), "Display", "ShowInputs", false);
  if (IsEditingGameSettings(bsi))
  {
    DrawToggleSetting(bsi, FSUI_CSTR("Show Status Indicators"),
                      FSUI_CSTR("Shows persistent icons when turbo is active or when paused."), "Display",
                      "ShowStatusIndicators", true);
    DrawToggleSetting(bsi, FSUI_CSTR("Show Enhancement Settings"),
                      FSUI_CSTR("Shows enhancement settings in the bottom-right corner of the screen."), "Display",
                      "ShowEnhancements", false);
  }
}

void FullscreenUI::DrawFoldersSettingsPage()
{
  SettingsInterface* bsi = GetEditingSettingsInterface(false);

  BeginMenuButtons();
  MenuHeading(FSUI_CSTR("Folders"));
  DrawFolderSetting(bsi, FSUI_ICONSTR(ICON_FA_FOLDER, "Cache Directory"), "Folders", "Cache", EmuFolders::Cache);
  DrawFolderSetting(bsi, FSUI_ICONSTR(ICON_FA_FOLDER, "Covers Directory"), "Folders", "Covers", EmuFolders::Covers);
  DrawFolderSetting(bsi, FSUI_ICONSTR(ICON_FA_FOLDER, "Bezels Directory"), "Folders", "Bezels", EmuFolders::Bezels);
  DrawFolderSetting(bsi, FSUI_ICONSTR(ICON_FA_FOLDER, "Crosshairs Directory"), "Folders", "Crosshairs",
                    EmuFolders::Crosshairs);
  DrawFolderSetting(bsi, FSUI_ICONSTR(ICON_FA_FOLDER, "Save States Directory"), "Folders", "SaveStates",
                    EmuFolders::SaveStates);
  DrawFolderSetting(bsi, FSUI_ICONSTR(ICON_FA_FOLDER, "Screenshots Directory"), "Folders", "Screenshots",
                    EmuFolders::Screenshots);
  DrawFolderSetting(bsi, FSUI_ICONSTR(ICON_FA_FOLDER, "Videos Directory"), "Folders", "Videos", EmuFolders::Videos);
  EndMenuButtons();
}

SettingsInterface* FullscreenUI::GetMemoryCardSettingsInterface(std::string_view serial)
{
  if (s_current_main_window != MainWindowType::Settings || s_settings_page != SettingsPage::MemoryCards ||
      !s_game_settings_entry || s_game_settings_entry->serial != serial)
  {
    return nullptr;
  }

  return s_game_settings_interface.get();
}

void FullscreenUI::DrawMemoryCardSettingsPage()
{
  if (!s_game_settings_entry)
    return;

  static constexpr const char* section = "ArcadeSystem573";
  static constexpr const char* keys[] = {"MemoryCard1", "MemoryCard2"};

  const std::string serial = s_game_settings_entry->serial;
  SettingsInterface* const bsi = GetMemoryCardSettingsInterface(serial);
  if (!bsi)
    return;

  const bool running =
    System::IsValid() && System::GetGameSerial() == serial && KonamiSystem573::HasMemoryCardReader();

  BeginMenuButtons();

  for (u32 slot = 0; slot < std::size(keys); slot++)
  {
    const char* const key = keys[slot];
    std::string path;
    if (!bsi->GetStringValue(section, key, &path))
      path = Host::Internal::GetBaseSettingsLayer()->GetStringValue(section, key, "");

    const std::optional<std::string> inserted =
      running ? KonamiSystem573::GetInsertedMemoryCard(slot) : std::nullopt;
    const std::optional<KonamiSystem573::MemoryCardSaveFailure> failure =
      inserted.has_value() ? KonamiSystem573::GetMemoryCardSaveFailure(slot) : std::nullopt;

    const std::string resolved_path =
      Path::IsAbsolute(path) ? path : Path::Combine(EmuFolders::DataRoot, path);
    const std::string directory =
      path.empty() ? EmuFolders::DataRoot : std::string(Path::GetDirectory(resolved_path));

    ImGui::PushID(slot);
    MenuHeading(slot == 0 ? FSUI_CSTR("Player 1 Memory Card") : FSUI_CSTR("Player 2 Memory Card"));

    if (MenuButton(FSUI_ICONSTR(ICON_FA_FOLDER_OPEN, "Select Memory Card"),
                   path.empty() ? FSUI_CSTR("No card selected.") : path.c_str()))
    {
      OpenFileSelector(
        FSUI_CSTR("Select Memory Card"), false,
        [serial, key](const std::string& selected_path) {
          if (selected_path.empty())
            return;

          {
            auto lock = Host::GetSettingsLock();
            SettingsInterface* const target = GetMemoryCardSettingsInterface(serial);
            if (target)
            {
              if (!Path::IsAbsolute(selected_path) || FileSystem::GetPathFileSize(selected_path.c_str()) != 128 * 1024)
              {
                ShowToast(FSUI_STR("Select Memory Card"),
                          FSUI_STR("The file must be a raw PlayStation memory card image (131,072 bytes)."));
              }
              else
              {
                target->SetStringValue(section, key, selected_path.c_str());
                SetSettingsChanged(target);
              }
            }
          }

          CloseFileSelector();
        },
        {"*.mcd", "*.mcr"}, directory);
    }

    if (MenuButton(FSUI_ICONSTR(ICON_FA_PLUS, "Create Blank Card"),
                   FSUI_CSTR("Creates a new card image and selects it for this player.")))
    {
      OpenFileSelector(
        FSUI_CSTR("Select Memory Card Directory"), true,
        [serial, key](const std::string& selected_directory) {
          if (selected_directory.empty())
            return;

          bool editing_game;
          {
            auto lock = Host::GetSettingsLock();
            editing_game = GetMemoryCardSettingsInterface(serial) != nullptr;
          }

          if (editing_game)
          {
            OpenInputStringDialog(
              FSUI_STR("Create Blank Memory Card"),
              FSUI_STR("Enter a new memory card filename (.mcd or .mcr)."),
              std::string(), FSUI_ICONSTR(ICON_FA_CHECK, "Create"),
              [serial, key, directory = selected_directory](std::string name) {
                {
                  auto lock = Host::GetSettingsLock();
                  if (!GetMemoryCardSettingsInterface(serial))
                    return;
                }

                if (name == "." || name == ".." || name.find('/') != std::string::npos ||
                    name.find('\\') != std::string::npos || Path::SanitizeFileName(name) != name)
                {
                  ShowToast(FSUI_STR("Create Blank Memory Card"), FSUI_STR("Enter a valid filename."));
                  return;
                }

                const std::string_view extension = Path::GetExtension(name);
                if (extension.empty())
                  name += ".mcd";
                else if (!StringUtil::EqualNoCase(extension, "mcd") && !StringUtil::EqualNoCase(extension, "mcr"))
                {
                  ShowToast(FSUI_STR("Create Blank Memory Card"), FSUI_STR("Use a .mcd or .mcr filename."));
                  return;
                }

                const std::string new_path = Path::Combine(directory, name);
                if (FileSystem::FileExists(new_path.c_str()) || FileSystem::DirectoryExists(new_path.c_str()))
                {
                  ShowToast(FSUI_STR("Create Blank Memory Card"),
                            FSUI_STR("A file or directory with that name already exists."));
                  return;
                }

                Error error;
                if (!KonamiSystem573::CreateBlankMemoryCard(new_path, &error))
                {
                  ImGuiFullscreen::OpenInfoMessageDialog(
                    FSUI_STR("Create Blank Memory Card"), std::string(error.GetDescription()));
                  return;
                }

                auto lock = Host::GetSettingsLock();
                if (SettingsInterface* const target = GetMemoryCardSettingsInterface(serial))
                {
                  target->SetStringValue(section, key, new_path.c_str());
                  SetSettingsChanged(target);
                }
              });
          }
          CloseFileSelector();
        },
        {}, directory);
    }

    if (MenuButton(FSUI_ICONSTR(ICON_FA_TIMES, "Clear Card Selection"),
                   FSUI_CSTR("Clears the card used at startup without ejecting an inserted card."), !path.empty()))
    {
      if (Host::Internal::GetBaseSettingsLayer()->ContainsValue(section, key))
        bsi->SetStringValue(section, key, "");
      else
        bsi->DeleteValue(section, key);
      SetSettingsChanged(bsi);
    }

    std::string status;
    if (!running)
      status = FSUI_STR("The game is not running.");
    else if (inserted.has_value())
      status = fmt::format(FSUI_FSTR("Inserted: {}"), *inserted);
    else
      status = FSUI_STR("No card inserted.");

    if (failure.has_value())
    {
      status += fmt::format(FSUI_FSTR("\nNot saved: {}. The card stays inserted until it can be saved."), failure->reason);
      if (!failure->recovery_path.empty())
      {
        status += fmt::format(FSUI_FSTR("\nThe game's unsaved data was written to {}."), failure->recovery_path);
      }
      else
      {
        status += FSUI_STR("\nThe game's data is still on the inserted card.");
      }
      status += failure->changed_externally ?
                  FSUI_STR("\nRestore the file and eject again, or use Replace File.") :
                  FSUI_STR("\nFix the problem and eject again.");
    }

    MenuButton(FSUI_CSTR("Card Status"), status.c_str(), false);

    if (MenuButton(inserted.has_value() ? FSUI_ICONSTR(ICON_FA_EJECT, "Eject") : FSUI_ICONSTR(ICON_FA_PLAY, "Insert"),
                   inserted.has_value() ? FSUI_CSTR("Saves the card before ejecting it.") :
                                          FSUI_CSTR("Inserts the selected card into the running game."),
                   running && (inserted.has_value() || !path.empty())))
    {
      Host::RunOnCPUThread([serial, slot, path, inserted]() {
        if (!System::IsValid() || System::GetGameSerial() != serial ||
            !KonamiSystem573::HasMemoryCardReader() || KonamiSystem573::GetInsertedMemoryCard(slot) != inserted)
        {
          return;
        }

        if (inserted.has_value())
          KonamiSystem573::EjectMemoryCard(slot);
        else
          KonamiSystem573::InsertMemoryCard(slot, path);
      });
    }

    if (failure.has_value() && failure->changed_externally &&
        MenuButton(FSUI_ICONSTR(ICON_FA_SAVE, "Replace File"),
                   FSUI_CSTR("Keeps a backup of the externally changed file before saving the inserted card.")))
    {
      OpenConfirmMessageDialog(
        FSUI_STR("Replace Memory Card File"),
        fmt::format(FSUI_FSTR("Another program changed {} after the card was inserted. Replace the file with the game's "
                             "data? The other program's version will be kept as a .external.mcd file."),
                    *inserted),
        [serial, slot, inserted](bool confirmed) {
          if (!confirmed)
            return;

          Host::RunOnCPUThread([serial, slot, inserted]() {
            if (!System::IsValid() || System::GetGameSerial() != serial ||
                KonamiSystem573::GetInsertedMemoryCard(slot) != inserted)
            {
              return;
            }

            Error error;
            if (!KonamiSystem573::ReplaceMemoryCardFile(slot, &error))
              ShowToast(FSUI_STR("Replace Memory Card File"), std::string(error.GetDescription()));
          });
        });
    }

    ImGui::PopID();
  }

  EndMenuButtons();
}

void FullscreenUI::DrawSystemLinkSettingsPage()
{
  SettingsInterface* bsi = GetEditingSettingsInterface();
  const bool enabled = bsi->GetBoolValue("SystemLink", "Enabled", false);
  const std::string server_address = bsi->GetStringValue("SystemLink", "ServerAddress", "127.0.0.1");

  BeginMenuButtons();
  MenuHeading(FSUI_CSTR("Network"));
  DrawToggleSetting(
    bsi, FSUI_ICONSTR(ICON_FA_NETWORK_WIRED, "Enable System Link"),
    FSUI_CSTR("Enables the network transport used by supported linked arcade hardware. Leave this disabled for normal single-cabinet operation."),
    "SystemLink", "Enabled", false);

  DrawIntSpinBoxSetting(
    bsi, FSUI_ICONSTR(ICON_FA_HASHTAG, "Cabinet ID"),
    FSUI_CSTR("Cabinet/node ID used by linked arcade hardware with an external ID switch. Taito G-Net Communication PCB supports IDs 1 through 4; use a unique ID for every linked instance."),
    "SystemLink", "CabinetID", 1, 1, 4, 1, "%d", enabled);

  if (MenuButtonWithValue(
        FSUI_ICONSTR(ICON_FA_DESKTOP, "Host IPv4 Address"),
        FSUI_CSTR("IPv4 address of the host machine for the system-link session. Use 127.0.0.1 when multiple ArcadeDuck instances are running on the same PC."),
        server_address.c_str(), enabled))
  {
    OpenInputStringDialog(
      FSUI_ICONSTR(ICON_FA_DESKTOP, "Host IPv4 Address"), FSUI_STR("Enter the IPv4 address of the host machine."),
      server_address, FSUI_ICONSTR(ICON_FA_CHECK, "Apply"), [](std::string value) {
        if (value.empty())
          return;

        auto lock = Host::GetSettingsLock();
        SettingsInterface* bsi = GetEditingSettingsInterface();
        bsi->SetStringValue("SystemLink", "ServerAddress", value.c_str());
        SetSettingsChanged(bsi);
      });
  }

  DrawIntSpinBoxSetting(
    bsi, FSUI_ICONSTR(ICON_FA_PLUG, "Port"),
    FSUI_CSTR("TCP port shared by all ArcadeDuck instances participating in the same system-link group. All cabinets must use the same port."),
    "SystemLink", "Port", 19702, 1, 65535, 1, "%d", enabled);
  EndMenuButtons();
}

void FullscreenUI::DrawMachineSettingsPage()
{
  SettingsInterface* bsi = GetEditingSettingsInterface();

  BeginMenuButtons();

  MenuHeading(FSUI_CSTR("Machine"));
  ActiveButton(FSUI_ICONSTR(ICON_FA_MICROCHIP, "Board configuration is selected by the arcade database."), false,
               false, LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY);
  DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_MAGIC, "Disable All Enhancements"),
                    FSUI_CSTR("Temporarily disables all enhancements, useful when testing."), "Main",
                    "DisableAllEnhancements", false);

  MenuHeading(FSUI_CSTR("CPU Emulation"));

  DrawEnumSetting(bsi, FSUI_ICONSTR(ICON_FA_BOLT, "Execution Mode"),
                  FSUI_CSTR("Determines how the emulated CPU executes instructions."), "CPU", "ExecutionMode",
                  Settings::DEFAULT_CPU_EXECUTION_MODE, &Settings::ParseCPUExecutionMode,
                  &Settings::GetCPUExecutionModeName, &Settings::GetCPUExecutionModeDisplayName,
                  CPUExecutionMode::Count);

  MenuHeading(FSUI_CSTR("Latency Control"));
  DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_TV, "Vertical Sync (VSync)"),
                    FSUI_CSTR("Synchronizes presentation of emulated frames to the host. GSync/FreeSync users "
                              "should enable Optimal Frame Pacing instead."),
                    "Display", "VSync", false);

  DrawToggleSetting(
    bsi, FSUI_ICONSTR(ICON_FA_LIGHTBULB, "Sync To Host Refresh Rate"),
    FSUI_CSTR("Adjusts emulation speed so the arcade display refresh rate matches the host when VSync is enabled."),
    "Main", "SyncToHostRefreshRate", false);

  DrawToggleSetting(
    bsi, FSUI_ICONSTR(ICON_FA_TACHOMETER_ALT, "Optimal Frame Pacing"),
    FSUI_CSTR("Ensures every frame generated is displayed for optimal pacing. Enable for variable refresh displays, "
              "such as GSync/FreeSync. Disable if you are having speed or sound issues."),
    "Display", "OptimalFramePacing", false);

  const bool optimal_frame_pacing_active = GetEffectiveBoolSetting(bsi, "Display", "OptimalFramePacing", false);
  DrawToggleSetting(
    bsi, FSUI_ICONSTR(ICON_FA_STOPWATCH_20, "Reduce Input Latency"),
    FSUI_CSTR("Reduces input latency by delaying the start of frame until closer to the presentation time."), "Display",
    "PreFrameSleep", false, optimal_frame_pacing_active);

  DrawToggleSetting(
    bsi, FSUI_ICONSTR(ICON_FA_CHARGING_STATION, "Skip Duplicate Frame Display"),
    FSUI_CSTR("Skips the presentation/display of frames that are not unique. Can result in worse frame pacing."),
    "Display", "SkipPresentingDuplicateFrames", false,
    !(GetEffectiveBoolSetting(bsi, "Display", "VSync", false) &&
      GetEffectiveBoolSetting(bsi, "Main", "SyncToHostRefreshRate", false)));

  const bool pre_frame_sleep_active =
    (optimal_frame_pacing_active && GetEffectiveBoolSetting(bsi, "Display", "PreFrameSleep", false));
  DrawFloatRangeSetting(
    bsi, FSUI_ICONSTR(ICON_FA_BATTERY_FULL, "Frame Time Buffer"),
    FSUI_CSTR("Specifies the amount of buffer time added, which reduces the additional sleep time introduced."),
    "Display", "PreFrameSleepBuffer", Settings::DEFAULT_DISPLAY_PRE_FRAME_SLEEP_BUFFER, 0.0f, 20.0f, "%.1f", 1.0f,
    pre_frame_sleep_active);

  EndMenuButtons();
}

void FullscreenUI::DrawEmulationSettingsPage()
{
  static constexpr const std::array emulation_speed_values = {
    0.0f,  0.1f, 0.2f, 0.3f, 0.4f, 0.5f, 0.6f, 0.7f, 0.8f, 0.9f, 1.0f, 1.25f, 1.5f,
    1.75f, 2.0f, 2.5f, 3.0f, 3.5f, 4.0f, 4.5f, 5.0f, 6.0f, 7.0f, 8.0f, 9.0f,  10.0f,
  };
  static constexpr const std::array emulation_speed_titles = {
    FSUI_NSTR("Unlimited"),
    "10% [6 FPS (NTSC) / 5 FPS (PAL)]",
    FSUI_NSTR("20% [12 FPS (NTSC) / 10 FPS (PAL)]"),
    FSUI_NSTR("30% [18 FPS (NTSC) / 15 FPS (PAL)]"),
    FSUI_NSTR("40% [24 FPS (NTSC) / 20 FPS (PAL)]"),
    FSUI_NSTR("50% [30 FPS (NTSC) / 25 FPS (PAL)]"),
    FSUI_NSTR("60% [36 FPS (NTSC) / 30 FPS (PAL)]"),
    FSUI_NSTR("70% [42 FPS (NTSC) / 35 FPS (PAL)]"),
    FSUI_NSTR("80% [48 FPS (NTSC) / 40 FPS (PAL)]"),
    FSUI_NSTR("90% [54 FPS (NTSC) / 45 FPS (PAL)]"),
    FSUI_NSTR("100% [60 FPS (NTSC) / 50 FPS (PAL)]"),
    FSUI_NSTR("125% [75 FPS (NTSC) / 62 FPS (PAL)]"),
    FSUI_NSTR("150% [90 FPS (NTSC) / 75 FPS (PAL)]"),
    FSUI_NSTR("175% [105 FPS (NTSC) / 87 FPS (PAL)]"),
    FSUI_NSTR("200% [120 FPS (NTSC) / 100 FPS (PAL)]"),
    FSUI_NSTR("250% [150 FPS (NTSC) / 125 FPS (PAL)]"),
    FSUI_NSTR("300% [180 FPS (NTSC) / 150 FPS (PAL)]"),
    FSUI_NSTR("350% [210 FPS (NTSC) / 175 FPS (PAL)]"),
    FSUI_NSTR("400% [240 FPS (NTSC) / 200 FPS (PAL)]"),
    FSUI_NSTR("450% [270 FPS (NTSC) / 225 FPS (PAL)]"),
    FSUI_NSTR("500% [300 FPS (NTSC) / 250 FPS (PAL)]"),
    FSUI_NSTR("600% [360 FPS (NTSC) / 300 FPS (PAL)]"),
    FSUI_NSTR("700% [420 FPS (NTSC) / 350 FPS (PAL)]"),
    FSUI_NSTR("800% [480 FPS (NTSC) / 400 FPS (PAL)]"),
    FSUI_NSTR("900% [540 FPS (NTSC) / 450 FPS (PAL)]"),
    FSUI_NSTR("1000% [600 FPS (NTSC) / 500 FPS (PAL)]"),
  };

  SettingsInterface* bsi = GetEditingSettingsInterface();

  BeginMenuButtons();

  MenuHeading(FSUI_CSTR("Speed Control"));
  DrawFloatListSetting(
    bsi, FSUI_ICONSTR(ICON_FA_STOPWATCH, "Emulation Speed"),
    FSUI_CSTR("Sets the target emulation speed. It is not guaranteed that this speed will be reached on all systems."),
    "Main", "EmulationSpeed", 1.0f, emulation_speed_titles.data(), emulation_speed_values.data(),
    emulation_speed_titles.size(), true);
  DrawFloatListSetting(
    bsi, FSUI_ICONSTR(ICON_FA_BOLT, "Fast Forward Speed"),
    FSUI_CSTR("Sets the fast forward speed. It is not guaranteed that this speed will be reached on all systems."),
    "Main", "FastForwardSpeed", 0.0f, emulation_speed_titles.data(), emulation_speed_values.data(),
    emulation_speed_titles.size(), true);
  DrawFloatListSetting(
    bsi, FSUI_ICONSTR(ICON_FA_BOLT, "Turbo Speed"),
    FSUI_CSTR("Sets the turbo speed. It is not guaranteed that this speed will be reached on all systems."), "Main",
    "TurboSpeed", 2.0f, emulation_speed_titles.data(), emulation_speed_values.data(), emulation_speed_titles.size(),
    true);

  MenuHeading(FSUI_CSTR("Runahead/Rewind"));

  DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_BACKWARD, "Enable Rewinding"),
                    FSUI_CSTR("Saves state periodically so you can rewind any mistakes while playing."), "Main",
                    "RewindEnable", false);
  DrawFloatRangeSetting(
    bsi, FSUI_ICONSTR(ICON_FA_SAVE, "Rewind Save Frequency"),
    FSUI_CSTR("How often a rewind state will be created. Higher frequencies have greater system requirements."), "Main",
    "RewindFrequency", 10.0f, 0.0f, 3600.0f, FSUI_CSTR("%.2f Seconds"));
  DrawIntRangeSetting(
    bsi, FSUI_ICONSTR(ICON_FA_GLASS_WHISKEY, "Rewind Save Slots"),
    FSUI_CSTR("How many saves will be kept for rewinding. Higher values have greater memory requirements."), "Main",
    "RewindSaveSlots", 10, 1, 10000, FSUI_CSTR("%d Frames"));

  const s32 runahead_frames = GetEffectiveIntSetting(bsi, "Main", "RunaheadFrameCount", 0);
  const bool runahead_enabled = (runahead_frames > 0);
  const bool rewind_enabled = GetEffectiveBoolSetting(bsi, "Main", "RewindEnable", false);

  static constexpr const std::array runahead_options = {
    FSUI_NSTR("Disabled"), FSUI_NSTR("1 Frame"),  FSUI_NSTR("2 Frames"), FSUI_NSTR("3 Frames"),
    FSUI_NSTR("4 Frames"), FSUI_NSTR("5 Frames"), FSUI_NSTR("6 Frames"), FSUI_NSTR("7 Frames"),
    FSUI_NSTR("8 Frames"), FSUI_NSTR("9 Frames"), FSUI_NSTR("10 Frames")};

  DrawIntListSetting(
    bsi, FSUI_ICONSTR(ICON_FA_RUNNING, "Runahead"),
    FSUI_CSTR(
      "Simulates the system ahead of time and rolls back/replays to reduce input lag. Very high system requirements."),
    "Main", "RunaheadFrameCount", 0, runahead_options.data(), runahead_options.size(), true);

  TinyString rewind_summary;
  if (runahead_enabled)
  {
    rewind_summary = FSUI_VSTR("Rewind is disabled because runahead is enabled. Runahead will significantly increase "
                               "system requirements.");
  }
  else if (rewind_enabled)
  {
    const u32 resolution_scale = GetEffectiveUIntSetting(bsi, "GPU", "ResolutionScale", 1);
    const float rewind_frequency = GetEffectiveFloatSetting(bsi, "Main", "RewindFrequency", 10.0f);
    const s32 rewind_save_slots = GetEffectiveIntSetting(bsi, "Main", "RewindSaveSlots", 10);
    const float duration =
      ((rewind_frequency <= std::numeric_limits<float>::epsilon()) ? (1.0f / 60.0f) : rewind_frequency) *
      static_cast<float>(rewind_save_slots);

    u64 ram_usage, vram_usage;
    System::CalculateRewindMemoryUsage(rewind_save_slots, resolution_scale, &ram_usage, &vram_usage);
    rewind_summary.format(
      FSUI_FSTR("Rewind for {0} frames, lasting {1:.2f} seconds will require up to {2} MB of RAM and {3} MB of VRAM."),
      rewind_save_slots, duration, ram_usage / 1048576, vram_usage / 1048576);
  }
  else
  {
    rewind_summary = FSUI_VSTR("Rewind is not enabled. Please note that enabling rewind may significantly increase "
                               "system requirements.");
  }

  ActiveButton(rewind_summary, false, false, ImGuiFullscreen::LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY, g_large_font);

  EndMenuButtons();
}

void FullscreenUI::CopyArcadeInputConfiguration(SettingsInterface* dest_si, const SettingsInterface& src_si)
{
  static constexpr std::array<const char*, 72> binding_keys = {{
    "Up",          "Down",          "Left",         "Right",       "Button1",       "Button2",
    "Button3",     "Button4",       "Button5",      "Button6",     "Button7",       "Button8",
    "Coin",        "Start",
    "TrackballX",  "TrackballY",    "TrackballLeft", "TrackballRight", "TrackballUp", "TrackballDown",
    "GunX",        "GunY",          "GunLeft",      "GunRight",    "GunUp", "GunDown", "Trigger", "Reload",
    "GSRIncrease", "GSRDecrease",   "Steering",     "Accelerator", "Brake",         "Clutch",
    "SteeringLeft", "SteeringRight", "AcceleratorButton", "BrakeButton", "ClutchButton",
    "SpeedLeverDecrease", "SpeedLeverIncrease",
    "GearUp",      "GearDown",      "Handbrake",    "View",        "Horn",          "MusicNext",
    "MusicPrevious", "Select",      "SelectUp",     "SelectDown",  "SelectLeft",    "SelectRight",
    "Enter",       "Sensor",        "Effect",       "VEFX",        "VolumeKnob1",   "VolumeKnob2",
    "VolumeKnob3", "VolumeKnob4",   "VolumeKnob5",
    "VolumeKnob1Decrease", "VolumeKnob1Increase", "VolumeKnob2Decrease", "VolumeKnob2Increase",
    "VolumeKnob3Decrease", "VolumeKnob3Increase", "VolumeKnob4Decrease", "VolumeKnob4Increase",
    "VolumeKnob5Decrease", "VolumeKnob5Increase",
  }};
  static constexpr std::array<const char*, 37> value_keys = {{
    "Type", "Layout", "InputMode", "PhysicalDevice", "PhysicalDeviceName", "Screen", "XSensitivity", "YSensitivity",
    "InvertX", "InvertY", "OffscreenReload", "CrosshairEnabled", "CrosshairImagePath", "CrosshairScale",
    "SindenBorder", "SindenBorderWidth", "UseButtonsAsAxis", "GunAimMode",
    "StickXSensitivity", "StickYSensitivity", "StickInvertX", "StickInvertY", "StickDeadzone",
    "SteeringDeadzone", "SteeringSensitivity", "AcceleratorDeadzone", "AcceleratorSensitivity",
    "BrakeDeadzone", "BrakeSensitivity", "ClutchDeadzone", "ClutchSensitivity",
    "SpeedLeverStep", "SpeedLeverHoldDelay", "SpeedLeverTravelTime", "SpeedLeverInvert", "DialButtonsAsAxis", "CircularAxis",
  }};

  for (u32 port = 0; port < Arcade::NUM_ARCADE_CONTROLLER_PORTS; port++)
  {
    const TinyString section = TinyString::from_format("ArcadeControllerPort{}", port + 1);
    dest_si->RemoveSection(section);
    for (const char* key : binding_keys)
      dest_si->CopyStringListValue(src_si, section, key);
    for (const Arcade::ArcadeStickAxisInfo& axis : Arcade::ARCADE_STICK_AXES)
    {
      dest_si->CopyStringListValue(src_si, section, axis.key);
      dest_si->CopyStringListValue(src_si, section, axis.negative);
      dest_si->CopyStringListValue(src_si, section, axis.positive);
    }
    for (const char* key : value_keys)
      dest_si->CopyStringValue(src_si, section, key);
  }

  dest_si->CopyFloatValue(src_si, "Pointer", "PointerXScale");
  dest_si->CopyFloatValue(src_si, "Pointer", "PointerYScale");
  dest_si->CopyBoolValue(src_si, "Pointer", "PointerXInvert");
  dest_si->CopyBoolValue(src_si, "Pointer", "PointerYInvert");
}

void FullscreenUI::DoLoadInputProfile()
{
  std::vector<std::string> profiles = InputManager::GetInputProfileNames();
  if (profiles.empty())
  {
    ShowToast(std::string(), FSUI_STR("No input profiles available."));
    return;
  }

  ImGuiFullscreen::ChoiceDialogOptions coptions;
  coptions.reserve(profiles.size());
  for (std::string& name : profiles)
    coptions.emplace_back(std::move(name), false);
  OpenChoiceDialog(FSUI_ICONSTR(ICON_FA_FOLDER_OPEN, "Load Profile"), false, std::move(coptions),
                   [](s32 index, const std::string& title, bool checked) {
                     if (index < 0)
                       return;

                     INISettingsInterface ssi(System::GetInputProfilePath(title));
                     if (!ssi.Load())
                     {
                       ShowToast(std::string(), fmt::format(FSUI_FSTR("Failed to load '{}'."), title));
                       CloseChoiceDialog();
                       return;
                     }

                     auto lock = Host::GetSettingsLock();
                     SettingsInterface* dsi = GetEditingSettingsInterface(false);
                     InputManager::CopyConfiguration(dsi, ssi, true, true, false);
                     CopyArcadeInputConfiguration(dsi, ssi);
                     SetSettingsChanged(dsi);
                     ShowToast(std::string(), fmt::format(FSUI_FSTR("Input profile '{}' loaded."), title));
                     CloseChoiceDialog();
                   });
}

void FullscreenUI::DoSaveInputProfile(const std::string& name)
{
  INISettingsInterface dsi(System::GetInputProfilePath(name));

  auto lock = Host::GetSettingsLock();
  SettingsInterface* ssi = GetEditingSettingsInterface(false);
  InputManager::CopyConfiguration(&dsi, *ssi, true, true, false);
  CopyArcadeInputConfiguration(&dsi, *ssi);
  if (dsi.Save())
    ShowToast(std::string(), fmt::format(FSUI_FSTR("Input profile '{}' saved."), name));
  else
    ShowToast(std::string(), fmt::format(FSUI_FSTR("Failed to save input profile '{}'."), name));
}

void FullscreenUI::DoSaveNewInputProfile()
{
  OpenInputStringDialog(FSUI_ICONSTR(ICON_FA_SAVE, "Save Profile"),
                        FSUI_STR("Enter the name of the input profile you wish to create."), std::string(),
                        FSUI_ICONSTR(ICON_FA_FOLDER_PLUS, "Create"), [](std::string title) {
                          if (!title.empty())
                            DoSaveInputProfile(title);
                        });
}

void FullscreenUI::DoSaveInputProfile()
{
  std::vector<std::string> profiles = InputManager::GetInputProfileNames();
  if (profiles.empty())
  {
    DoSaveNewInputProfile();
    return;
  }

  ImGuiFullscreen::ChoiceDialogOptions coptions;
  coptions.reserve(profiles.size() + 1);
  coptions.emplace_back(FSUI_STR("Create New..."), false);
  for (std::string& name : profiles)
    coptions.emplace_back(std::move(name), false);
  OpenChoiceDialog(FSUI_ICONSTR(ICON_FA_SAVE, "Save Profile"), false, std::move(coptions),
                   [](s32 index, const std::string& title, bool checked) {
                     if (index < 0)
                       return;

                     if (index > 0)
                     {
                       DoSaveInputProfile(title);
                       CloseChoiceDialog();
                     }
                     else
                     {
                       CloseChoiceDialog();
                       DoSaveNewInputProfile();
                     }
                   });
}

void FullscreenUI::ResetControllerSettings()
{
  SettingsInterface* dsi = GetEditingSettingsInterface();

  Settings::SetDefaultControllerConfig(*dsi);
  for (u32 port = 0; port < Arcade::NUM_ARCADE_CONTROLLER_PORTS; port++)
    dsi->RemoveSection(TinyString::from_format("ArcadeControllerPort{}", port + 1));
  dsi->RemoveSection("ArcadeProfiles");
  SetSettingsChanged(dsi);
  ShowToast(std::string(), FSUI_STR("Arcade control settings reset to default."));
}

static Arcade::ArcadeControllerType GetConfiguredArcadeControllerType(SettingsInterface* bsi, u32 port)
{
  const TinyString section = TinyString::from_format("ArcadeControllerPort{}", port + 1);
  const TinyString type_name = FullscreenUI::GetEffectiveTinyStringSetting(bsi, section, "Type", "none");
  for (const Arcade::ArcadeControllerTypeInfo& info : Arcade::GetArcadeControllerTypeInfos())
  {
    if (info.name == type_name)
      return info.type;
  }
  return Arcade::ArcadeControllerType::None;
}

static const Arcade::ArcadeControlLayoutInfo* GetConfiguredArcadeLayout(SettingsInterface* bsi, u32 port)
{
  const TinyString section = TinyString::from_format("ArcadeControllerPort{}", port + 1);
  const TinyString layout = FullscreenUI::GetEffectiveTinyStringSetting(bsi, section, "Layout", "");
  return Arcade::GetArcadeControlLayoutInfo(layout);
}

static void DrawArcadePortBindings(SettingsInterface* bsi, u32 port, Arcade::ArcadeControllerType type,
                                   const Arcade::ArcadeControlLayoutInfo* layout)
{
  const TinyString section = TinyString::from_format("ArcadeControllerPort{}", port + 1);
  const bool native_input =
    bsi->GetTinyStringValue(section, "InputMode", "BoundAxis") == "NativeRawInputDevice";
  const bool use_buttons_as_axis =
    bsi->GetBoolValue(section, "UseButtonsAsAxis", false);
  const bool has_dial = type == Arcade::ArcadeControllerType::Arcade && Arcade::HasArcadeDial(layout);
  const bool dial_buttons = has_dial && bsi->GetBoolValue(section, "DialButtonsAsAxis", true);
  const auto draw_pointer_axis = [&](const char* key, std::string_view name, bool x_axis) {
    if (native_input)
      return;
    if (!use_buttons_as_axis)
    {
      FullscreenUI::DrawInputBindingButton(bsi, InputBindingInfo::Type::Axis, section, key, name.data(), nullptr, true);
      return;
    }
    const bool gun = type == Arcade::ArcadeControllerType::Lightgun;
    const char* negative = gun ? (x_axis ? "GunLeft" : "GunUp") : (x_axis ? "TrackballLeft" : "TrackballUp");
    const char* positive = gun ? (x_axis ? "GunRight" : "GunDown") : (x_axis ? "TrackballRight" : "TrackballDown");
    FullscreenUI::DrawInputBindingButton(bsi, InputBindingInfo::Type::Button, section, negative,
                                         SmallString::from_format("{} {}", name, x_axis ? "Left" : "Up").c_str(), nullptr);
    FullscreenUI::DrawInputBindingButton(bsi, InputBindingInfo::Type::Button, section, positive,
                                         SmallString::from_format("{} {}", name, x_axis ? "Right" : "Down").c_str(), nullptr);
  };
  bool has_coin = false;
  bool has_start = false;
  const char* driving_coin_label = nullptr;
  const char* driving_start_label = nullptr;

  if (layout && layout->controller_type == type)
  {
    for (const Arcade::ArcadeControlLayoutBindingInfo& binding : layout->bindings)
    {
      has_coin |= (binding.binding_key == "Coin");
      has_start |= (binding.binding_key == "Start");
      if (type == Arcade::ArcadeControllerType::Driving && binding.binding_key == "Coin")
      {
        driving_coin_label = binding.display_name.data();
        continue;
      }
      if (type == Arcade::ArcadeControllerType::Driving && binding.binding_key == "Start")
      {
        driving_start_label = binding.display_name.data();
        continue;
      }

      if (has_dial && (binding.binding_key == "TrackballX" || binding.binding_key == "TrackballLeft" ||
                       binding.binding_key == "TrackballRight"))
      {
        if (binding.binding_key == "TrackballX" ? native_input : !dial_buttons)
          continue;
      }
      const InputBindingInfo::Type binding_type =
        binding.kind == Arcade::ArcadeControlBindingKind::Axis ? InputBindingInfo::Type::Axis :
                                                                 InputBindingInfo::Type::Button;
      if (binding.kind == Arcade::ArcadeControlBindingKind::Slider)
      {
        const std::string key(binding.binding_key);
        FullscreenUI::DrawInputBindingButton(bsi, InputBindingInfo::Type::Button, section, (key + "Decrease").c_str(),
                                             SmallString::from_format("{} -", binding.display_name).c_str(), nullptr);
        FullscreenUI::DrawInputBindingButton(bsi, InputBindingInfo::Type::Button, section, (key + "Increase").c_str(),
                                             SmallString::from_format("{} +", binding.display_name).c_str(), nullptr);
      }
      else if ((type == Arcade::ArcadeControllerType::Trackball &&
                (binding.binding_key == "TrackballX" || binding.binding_key == "TrackballY")) ||
               (type == Arcade::ArcadeControllerType::Lightgun &&
                (binding.binding_key == "GunX" || binding.binding_key == "GunY")))
      {
        draw_pointer_axis(binding.binding_key.data(), binding.display_name,
                          binding.binding_key == "TrackballX" || binding.binding_key == "GunX");
      }
      else if (type == Arcade::ArcadeControllerType::Turntable && binding.binding_key == "TrackballX")
      {
        if (bsi->GetTinyStringValue(section, "InputMode", "BoundAxis") == "NativeRawInputDevice")
          continue;

        if (bsi->GetBoolValue(section, "UseButtonsAsAxis", false))
        {
          FullscreenUI::DrawInputBindingButton(bsi, InputBindingInfo::Type::Button, section, "TrackballLeft",
                                               "Counterclockwise", nullptr);
          FullscreenUI::DrawInputBindingButton(bsi, InputBindingInfo::Type::Button, section, "TrackballRight",
                                               "Clockwise", nullptr);
        }
        else
        {
          FullscreenUI::DrawInputBindingButton(bsi, binding_type, section, binding.binding_key.data(),
                                               binding.display_name.data(), nullptr, true);
        }
      }
      else if (type == Arcade::ArcadeControllerType::Arcade && use_buttons_as_axis &&
               binding.kind == Arcade::ArcadeControlBindingKind::Axis &&
               Arcade::GetArcadeStickAxisInfo(binding.binding_key))
      {
        const Arcade::ArcadeStickAxisInfo& axis = *Arcade::GetArcadeStickAxisInfo(binding.binding_key);
        FullscreenUI::DrawInputBindingButton(bsi, InputBindingInfo::Type::Button, section, axis.negative,
          SmallString::from_format("{} {}", binding.display_name, axis.x_axis ? "Left" : "Up").c_str(), nullptr);
        FullscreenUI::DrawInputBindingButton(bsi, InputBindingInfo::Type::Button, section, axis.positive,
          SmallString::from_format("{} {}", binding.display_name, axis.x_axis ? "Right" : "Down").c_str(), nullptr);
      }
      else if (type == Arcade::ArcadeControllerType::Driving && use_buttons_as_axis &&
               binding.kind == Arcade::ArcadeControlBindingKind::Axis)
      {
        if (binding.binding_key == "Steering")
        {
          FullscreenUI::DrawInputBindingButton(bsi, binding_type, section, binding.binding_key.data(),
                                               binding.display_name.data(), nullptr, true);
          FullscreenUI::DrawInputBindingButton(bsi, InputBindingInfo::Type::Button, section, "SteeringLeft",
                                               "Steering Left", nullptr);
          FullscreenUI::DrawInputBindingButton(bsi, InputBindingInfo::Type::Button, section, "SteeringRight",
                                               "Steering Right", nullptr);
        }
        else if (layout->layout_key == "aplarail" && binding.binding_key == "Accelerator")
        {
          FullscreenUI::DrawInputBindingButton(bsi, InputBindingInfo::Type::Button, section, "SpeedLeverIncrease",
                                               FSUI_CSTR("Speed Lever Increase"), nullptr);
          FullscreenUI::DrawInputBindingButton(bsi, InputBindingInfo::Type::Button, section, "SpeedLeverDecrease",
                                               FSUI_CSTR("Speed Lever Decrease"), nullptr);
        }
        else if (const char* key = Arcade::GetArcadePedalButtonKey(layout->layout_key, binding.binding_key))
        {
          FullscreenUI::DrawInputBindingButton(bsi, binding_type, section, binding.binding_key.data(),
                                               binding.display_name.data(), nullptr, true);
          FullscreenUI::DrawInputBindingButton(bsi, InputBindingInfo::Type::Button, section, key,
            SmallString::from_format("{} {}", binding.display_name, FSUI_CSTR("Button")).c_str(), nullptr);
        }
        else
        {
          FullscreenUI::DrawInputBindingButton(bsi, binding_type, section, binding.binding_key.data(),
                                               binding.display_name.data(), nullptr, true);
        }
      }
      else
      {
        FullscreenUI::DrawInputBindingButton(bsi, binding_type, section, binding.binding_key.data(),
                                             binding.display_name.data(), nullptr, true);
      }
    }
  }
  else if (type == Arcade::ArcadeControllerType::Trackball)
  {
    draw_pointer_axis("TrackballX", "Trackball X", true);
    draw_pointer_axis("TrackballY", "Trackball Y", false);
    FullscreenUI::DrawInputBindingButton(bsi, InputBindingInfo::Type::Button, section, "Button1",
                                         "Left Action / Select", nullptr);
    FullscreenUI::DrawInputBindingButton(bsi, InputBindingInfo::Type::Button, section, "Button2",
                                         "Right Action / Select", nullptr);
  }
  else if (type == Arcade::ArcadeControllerType::Lightgun)
  {
    draw_pointer_axis("GunX", "Gun X", true);
    draw_pointer_axis("GunY", "Gun Y", false);
    FullscreenUI::DrawInputBindingButton(bsi, InputBindingInfo::Type::Button, section, "Trigger", "Trigger", nullptr);
    FullscreenUI::DrawInputBindingButton(bsi, InputBindingInfo::Type::Button, section, "Reload", "Reload", nullptr);
  }

  if (type == Arcade::ArcadeControllerType::Driving)
  {
    FullscreenUI::DrawInputBindingButton(bsi, InputBindingInfo::Type::Button, section, "Coin",
                                         driving_coin_label ? driving_coin_label : "Coin", nullptr);
    FullscreenUI::DrawInputBindingButton(bsi, InputBindingInfo::Type::Button, section, "Start",
                                         driving_start_label ? driving_start_label : "Start", nullptr);
  }
  else
  {
    if (!has_coin)
      FullscreenUI::DrawInputBindingButton(bsi, InputBindingInfo::Type::Button, section, "Coin", "Coin", nullptr);
    if (!has_start)
      FullscreenUI::DrawInputBindingButton(bsi, InputBindingInfo::Type::Button, section, "Start", "Start", nullptr);
  }
}

void FullscreenUI::DrawControlsSettingsPage()
{
  SettingsInterface* bsi = GetEditingSettingsInterface();
  const bool game_settings = IsEditingGameSettings(bsi);
  const std::string settings_serial =
    game_settings && s_game_settings_entry ? s_game_settings_entry->serial : std::string();

  BeginMenuButtons();

  if (!game_settings)
  {
    MenuHeading(FSUI_CSTR("Arcade Control Profile"));
    if (MenuButton(FSUI_ICONSTR(ICON_FA_DUMPSTER_FIRE, "Reset Arcade Controls"),
                   FSUI_CSTR("Clears shared arcade port configuration and bindings.")))
      ResetControllerSettings();
    if (MenuButton(FSUI_ICONSTR(ICON_FA_FOLDER_OPEN, "Load Profile"),
                   FSUI_CSTR("Replaces these arcade controls with a saved input profile.")))
      DoLoadInputProfile();
    if (MenuButton(FSUI_ICONSTR(ICON_FA_SAVE, "Save Profile"),
                   FSUI_CSTR("Stores these arcade controls in an input profile.")))
      DoSaveInputProfile();

    MenuHeading(FSUI_CSTR("Input Sources"));
    DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_COG, "Enable SDL Input"),
                      FSUI_CSTR("Enables SDL controllers and joysticks."), "InputSources", "SDL", true, true, false);
#ifdef _WIN32
    DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_KEYBOARD, "Enable DInput"),
                      FSUI_CSTR("Enables DirectInput devices."), "InputSources", "DInput", false, true, false);
    DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_GAMEPAD, "Enable XInput"),
                      FSUI_CSTR("Enables XInput controllers."), "InputSources", "XInput", false, true, false);
    DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_MOUSE_POINTER, "Enable Windows Raw Input"),
                      FSUI_CSTR("Enables stable raw mouse and lightgun device identities."), "InputSources", "RawInput",
                      false, true, false);
    DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_KEYBOARD, "Enable Raw Input Keyboard"),
                      FSUI_CSTR("Reads the keyboard with Windows Raw Input while the game display has focus. Bindings "
                                "are unchanged."),
                      "InputSources", "RawKeyboard", false, true, false);
#endif

    DrawFloatRangeSetting(bsi, FSUI_ICONSTR(ICON_FA_ARROWS_ALT_H, "Pointer X Scale"),
                          FSUI_CSTR("Scales relative horizontal pointer movement."), "Pointer", "PointerXScale", 8.0f,
                          0.01f, 100.0f, "%.2f");
    DrawFloatRangeSetting(bsi, FSUI_ICONSTR(ICON_FA_ARROWS_ALT_V, "Pointer Y Scale"),
                          FSUI_CSTR("Scales relative vertical pointer movement."), "Pointer", "PointerYScale", 8.0f,
                          0.01f, 100.0f, "%.2f");
    DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_EXCHANGE_ALT, "Invert Pointer X"), nullptr, "Pointer",
                      "PointerXInvert", false, true, false);
    DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_EXCHANGE_ALT, "Invert Pointer Y"), nullptr, "Pointer",
                      "PointerYInvert", false, true, false);
  }

  const Arcade::ArcadeGameControlProfile* recommended =
    game_settings && s_game_settings_entry ? Arcade::GetArcadeGameControlProfile(s_game_settings_entry->serial) : nullptr;

  if (game_settings && !recommended)
  {
    EndMenuButtons();
    return;
  }

  if (game_settings)
  {
    if (const Arcade::Database::GameDefinition* const game = Arcade::Database::GetGame(settings_serial))
      DrawCabinetIOSettings(bsi, *game);

    DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_STOPWATCH_20, "Preserve Short Presses"),
                      FSUI_CSTR("Holds a press or release that is too quick for the game to see until the next frame. "
                                "This lengthens short presses and short gaps, and can change how presses of different "
                                "buttons overlap. Does not apply to Bemanitools cabinet inputs."),
                      "ArcadeInput", "PreserveShortPresses", false, true, false);
  }

  for (u32 port = 0; port < Arcade::NUM_ARCADE_CONTROLLER_PORTS; port++)
  {
    const Arcade::ArcadeControllerType type =
      recommended ? recommended->ports[port].controller_type : GetConfiguredArcadeControllerType(bsi, port);
    if (recommended && type == Arcade::ArcadeControllerType::None)
      continue;

    const TinyString section = TinyString::from_format("ArcadeControllerPort{}", port + 1);
    MenuHeading(TinyString::from_format(FSUI_FSTR("Arcade Port {}"), port + 1));

    if (recommended)
    {
      const std::string description = GetArcadeControllerDescription(recommended->ports[port]);
      if (!description.empty())
        ActiveButton(description.c_str(), false, false,
                     LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY);
    }

    const Arcade::ArcadeControllerTypeInfo* type_info = Arcade::GetArcadeControllerTypeInfo(type);
    if (!recommended && MenuButtonWithValue(FSUI_ICONSTR(ICON_FA_GAMEPAD, "Controller Type"),
                            FSUI_CSTR("Selects the arcade device assigned to this port."),
                            type_info ? type_info->display_name.data() : FSUI_CSTR("Not Connected")))
    {
      std::vector<std::pair<std::string, std::string>> values;
      ImGuiFullscreen::ChoiceDialogOptions options;
      for (const Arcade::ArcadeControllerTypeInfo& info : Arcade::GetArcadeControllerTypeInfos())
      {
        values.emplace_back(info.name, info.display_name);
        options.emplace_back(std::string(info.display_name), info.type == type);
      }

      OpenChoiceDialog(TinyString::from_format(FSUI_FSTR("Arcade Port {} Controller"), port + 1), false,
                       std::move(options),
                       [game_settings, settings_serial, port, values = std::move(values)](s32 index, const std::string&, bool) {
                         if (index < 0)
                           return;

                         auto lock = Host::GetSettingsLock();
                         if (s_current_main_window != MainWindowType::Settings ||
                             (game_settings && (!s_game_settings_interface || !s_game_settings_entry ||
                                                s_game_settings_entry->serial != settings_serial)) ||
                             (!game_settings && s_game_settings_interface))
                         {
                           CloseChoiceDialog();
                           return;
                         }
                         SettingsInterface* bsi = GetEditingSettingsInterface(game_settings);
                         const TinyString section = TinyString::from_format("ArcadeControllerPort{}", port + 1);
                         bsi->SetStringValue(section, "Type", values[index].first.c_str());
                         bsi->DeleteValue(section, "Layout");
                         SetSettingsChanged(bsi);
                         CloseChoiceDialog();
                       });
    }

    if (type == Arcade::ArcadeControllerType::None)
      continue;

    const Arcade::ArcadeControlLayoutInfo* layout =
      recommended ? Arcade::GetArcadeControlLayoutInfo(recommended->ports[port].game_layout_key) :
                    GetConfiguredArcadeLayout(bsi, port);
    const char* layout_name = layout ? layout->display_name.data() : FSUI_CSTR("Not Selected");
    if (!recommended && MenuButtonWithValue(FSUI_ICONSTR(ICON_FA_LIST, "Control Layout"),
                            FSUI_CSTR("Selects bindings defined by the arcade control registry."), layout_name))
    {
      std::vector<std::string> values;
      ImGuiFullscreen::ChoiceDialogOptions options;
      for (const Arcade::ArcadeControlLayoutInfo& candidate : Arcade::GetArcadeControlLayoutInfos())
      {
        if (candidate.controller_type != type)
          continue;
        values.emplace_back(candidate.layout_key);
        options.emplace_back(std::string(candidate.display_name),
                             layout && candidate.layout_key == layout->layout_key);
      }

      OpenChoiceDialog(TinyString::from_format(FSUI_FSTR("Arcade Port {} Layout"), port + 1), false,
                       std::move(options),
                       [game_settings, settings_serial, port, values = std::move(values)](s32 index, const std::string&, bool) {
                         if (index < 0)
                           return;
                         auto lock = Host::GetSettingsLock();
                         if (s_current_main_window != MainWindowType::Settings ||
                             (game_settings && (!s_game_settings_interface || !s_game_settings_entry ||
                                                s_game_settings_entry->serial != settings_serial)) ||
                             (!game_settings && s_game_settings_interface))
                         {
                           CloseChoiceDialog();
                           return;
                         }
                         SettingsInterface* bsi = GetEditingSettingsInterface(game_settings);
                         const TinyString section = TinyString::from_format("ArcadeControllerPort{}", port + 1);
                         bsi->SetStringValue(section, "Layout", values[index].c_str());
                         SetSettingsChanged(bsi);
                         CloseChoiceDialog();
                       });
    }

    if (type == Arcade::ArcadeControllerType::Arcade && Arcade::HasArcadeStickAxes(layout))
    {
      DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_KEYBOARD, "Use Buttons as Axis"),
                        FSUI_CSTR("Uses directional buttons for analog sticks. Release to return to center."),
                        section, "UseButtonsAsAxis", false, true, false);
      DrawIntRangeSetting(bsi, FSUI_ICONSTR(ICON_FA_ARROWS_ALT_H, "Stick X Sensitivity"), nullptr, section,
                          "StickXSensitivity", 100, 1, 500, "%d%%");
      DrawIntRangeSetting(bsi, FSUI_ICONSTR(ICON_FA_ARROWS_ALT_V, "Stick Y Sensitivity"), nullptr, section,
                          "StickYSensitivity", 100, 1, 500, "%d%%");
      DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_EXCHANGE_ALT, "Invert Stick X"), nullptr, section,
                        "StickInvertX", false, true, false);
      DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_EXCHANGE_ALT, "Invert Stick Y"), nullptr, section,
                        "StickInvertY", false, true, false);
      if (!bsi->GetBoolValue(section, "UseButtonsAsAxis", false))
      {
        DrawIntRangeSetting(bsi, FSUI_ICONSTR(ICON_FA_GAMEPAD, "Stick Deadzone"), nullptr, section,
                            "StickDeadzone", 0, 0, 50, "%d%%");
      }
    }

    if (type == Arcade::ArcadeControllerType::Driving && layout)
    {
      const auto has_axis = [layout](std::string_view key) {
        return std::any_of(layout->bindings.begin(), layout->bindings.end(),
                           [key](const Arcade::ArcadeControlLayoutBindingInfo& binding) {
                             return binding.kind == Arcade::ArcadeControlBindingKind::Axis && binding.binding_key == key;
                           });
      };
      const bool speed_lever = layout->layout_key == "aplarail";
      const bool digital_lever = speed_lever && bsi->GetBoolValue(section, "UseButtonsAsAxis", false);
      if (has_axis("Steering") || has_axis("Accelerator") || has_axis("Brake") || has_axis("Clutch"))
      {
        DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_KEYBOARD, "Use Buttons as Axis"),
                          speed_lever ? FSUI_CSTR("Tap to adjust the lever; hold to move continuously. Release to retain the position.") :
                                        FSUI_CSTR("Adds digital steering and pedal bindings alongside mapped analog axes."),
                          section, "UseButtonsAsAxis", false, true, false);
      }
      const auto draw_adjustments = [&](const char* deadzone_title, const char* deadzone_key,
                                        const char* sensitivity_title, const char* sensitivity_key) {
        DrawIntRangeSetting(bsi, deadzone_title, nullptr, section, deadzone_key, 0, 0, 50, "%d%%");
        DrawIntRangeSetting(bsi, sensitivity_title, nullptr, section, sensitivity_key, 100, 1, 500, "%d%%");
      };
      if (has_axis("Steering"))
        draw_adjustments(FSUI_CSTR("Steering Deadzone"), "SteeringDeadzone",
                         FSUI_CSTR("Steering Sensitivity"), "SteeringSensitivity");
      if (has_axis("Accelerator") && !digital_lever)
        draw_adjustments(speed_lever ? FSUI_CSTR("Speed Lever Deadzone") : FSUI_CSTR("Accelerator Deadzone"),
                         "AcceleratorDeadzone",
                         speed_lever ? FSUI_CSTR("Speed Lever Sensitivity") : FSUI_CSTR("Accelerator Sensitivity"),
                         "AcceleratorSensitivity");
      if (digital_lever)
      {
        DrawIntRangeSetting(bsi, FSUI_CSTR("Lever Step Size"), nullptr, section, "SpeedLeverStep", 5, 1, 25, "%d%%");
        DrawIntRangeSetting(bsi, FSUI_CSTR("Lever Hold Delay"), nullptr, section, "SpeedLeverHoldDelay", 250, 0, 1000,
                            "%d ms");
        DrawIntRangeSetting(bsi, FSUI_CSTR("Lever Travel Time"), nullptr, section, "SpeedLeverTravelTime", 2000, 250,
                            5000, "%d ms");
        DrawToggleSetting(bsi, FSUI_CSTR("Invert Lever Directions"), nullptr, section, "SpeedLeverInvert", false, true,
                          false);
      }
      if (has_axis("Brake"))
        draw_adjustments(FSUI_CSTR("Brake Deadzone"), "BrakeDeadzone",
                         FSUI_CSTR("Brake Sensitivity"), "BrakeSensitivity");
      if (has_axis("Clutch"))
        draw_adjustments(FSUI_CSTR("Clutch Deadzone"), "ClutchDeadzone",
                         FSUI_CSTR("Clutch Sensitivity"), "ClutchSensitivity");
    }

    const bool has_dial = type == Arcade::ArcadeControllerType::Arcade && Arcade::HasArcadeDial(layout);
    if (type == Arcade::ArcadeControllerType::Trackball || type == Arcade::ArcadeControllerType::Lightgun ||
        type == Arcade::ArcadeControllerType::Turntable || has_dial)
    {
      static constexpr std::array<std::pair<const char*, const char*>, 2> input_modes = {{
        {"NativeRawInputDevice", "Native Raw Input Device"},
        {"BoundAxis", "Mapped Axis"},
      }};
      const TinyString input_mode = bsi->GetTinyStringValue(section, "InputMode", "BoundAxis");
      const bool native_input = input_mode == "NativeRawInputDevice";
      const char* mode_name = native_input ? FSUI_CSTR("Native Raw Input Device") : FSUI_CSTR("Mapped Axis");
      if (MenuButtonWithValue(FSUI_ICONSTR(ICON_FA_MOUSE, "Pointer Input Mode"),
                              FSUI_CSTR("Selects a raw pointer device or mapped analog axes."), mode_name))
      {
        ImGuiFullscreen::ChoiceDialogOptions options;
        for (const auto& [value, name] : input_modes)
          options.emplace_back(name, (value == std::string_view("NativeRawInputDevice")) == native_input);

        OpenChoiceDialog(TinyString::from_format(FSUI_FSTR("Arcade Port {} Pointer Mode"), port + 1), false,
                         std::move(options), [game_settings, settings_serial, port](s32 index, const std::string&, bool) {
                           if (index < 0)
                             return;
                           auto lock = Host::GetSettingsLock();
                           if (s_current_main_window != MainWindowType::Settings ||
                               (game_settings && (!s_game_settings_interface || !s_game_settings_entry ||
                                                  s_game_settings_entry->serial != settings_serial)) ||
                               (!game_settings && s_game_settings_interface))
                           {
                             CloseChoiceDialog();
                             return;
                           }
                           SettingsInterface* bsi = GetEditingSettingsInterface(game_settings);
                           const TinyString section = TinyString::from_format("ArcadeControllerPort{}", port + 1);
                           bsi->SetStringValue(section, "InputMode", input_modes[index].first);
                           SetSettingsChanged(bsi);
                           CloseChoiceDialog();
                         });
      }

      if (native_input)
      {
        const TinyString current_device = bsi->GetTinyStringValue(section, "PhysicalDevice", "");
        const TinyString current_name = bsi->GetTinyStringValue(section, "PhysicalDeviceName", "");
        if (MenuButtonWithValue(FSUI_ICONSTR(ICON_FA_MOUSE_POINTER, "Physical Device"),
                                FSUI_CSTR("Selects a raw pointer device."),
                                current_name.empty() ? FSUI_CSTR("No Device") : current_name.c_str()))
        {
          const std::vector<PointerDeviceInfo> devices = InputManager::EnumeratePointerDevices();
          ImGuiFullscreen::ChoiceDialogOptions options;
          options.emplace_back(FSUI_STR("No Device"), current_device.empty());
          for (const PointerDeviceInfo& device : devices)
            options.emplace_back(device.display_name, device.identifier == current_device.view());

          OpenChoiceDialog(TinyString::from_format(FSUI_FSTR("Arcade Port {} Physical Device"), port + 1), false,
                           std::move(options),
                           [game_settings, settings_serial, port, devices](s32 index, const std::string&, bool) {
                             if (index < 0)
                               return;
                             auto lock = Host::GetSettingsLock();
                             if (s_current_main_window != MainWindowType::Settings ||
                                 (game_settings && (!s_game_settings_interface || !s_game_settings_entry ||
                                                    s_game_settings_entry->serial != settings_serial)) ||
                                 (!game_settings && s_game_settings_interface))
                             {
                               CloseChoiceDialog();
                               return;
                             }
                             SettingsInterface* bsi = GetEditingSettingsInterface(game_settings);
                             const TinyString section = TinyString::from_format("ArcadeControllerPort{}", port + 1);
                             if (index == 0)
                             {
                               bsi->DeleteValue(section, "PhysicalDevice");
                               bsi->DeleteValue(section, "PhysicalDeviceName");
                             }
                             else
                             {
                               const PointerDeviceInfo& device = devices[index - 1];
                               bsi->SetStringValue(section, "PhysicalDevice", device.identifier.c_str());
                               bsi->SetStringValue(section, "PhysicalDeviceName", device.display_name.c_str());
                             }
                             SetSettingsChanged(bsi);
                             CloseChoiceDialog();
                           });
        }
      }

      if (type == Arcade::ArcadeControllerType::Turntable || has_dial)
      {
        if (!native_input || has_dial)
        {
          DrawToggleSetting(bsi, has_dial ? FSUI_ICONSTR(ICON_FA_KEYBOARD, "Enable Dial Buttons") :
                                            FSUI_ICONSTR(ICON_FA_KEYBOARD, "Use Buttons as Axis"),
                            FSUI_CSTR("Hold a direction to accelerate rotation. Release to stop."), section,
                            has_dial ? "DialButtonsAsAxis" : "UseButtonsAsAxis",
                            has_dial, true, false);
        }
        if (type == Arcade::ArcadeControllerType::Turntable && !native_input &&
            !bsi->GetBoolValue(section, "UseButtonsAsAxis", false))
        {
          DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_ARROWS_ALT_H, "Encoder Mode"),
                            FSUI_CSTR("Enable for controllers that report continuous rotational position rather than joystick deflection. Supports optical, magnetic, and other rotary encoder-based controllers."),
                            section, "CircularAxis", false, true, false);
        }
        DrawIntRangeSetting(bsi, has_dial ? FSUI_ICONSTR(ICON_FA_ARROWS_ALT_H, "Dial Sensitivity") :
                                          FSUI_ICONSTR(ICON_FA_ARROWS_ALT_H, "Turntable Sensitivity"), nullptr, section,
                            "XSensitivity", 100, 1, 500, "%d%%");
        DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_EXCHANGE_ALT, "Reverse Direction"), nullptr, section, "InvertX",
                          false, true, false);
      }
      else
      {
        if (!native_input)
        {
          DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_KEYBOARD, "Use Buttons as Axis"),
                            FSUI_CSTR("Moves the pointer using directional buttons."), section,
                            "UseButtonsAsAxis", false, true, false);
        }
        DrawIntRangeSetting(bsi, FSUI_ICONSTR(ICON_FA_ARROWS_ALT_H, "X Sensitivity"), nullptr, section,
                            "XSensitivity", 100, 1, 500, "%d%%");
        DrawIntRangeSetting(bsi, FSUI_ICONSTR(ICON_FA_ARROWS_ALT_V, "Y Sensitivity"), nullptr, section,
                            "YSensitivity", 100, 1, 500, "%d%%");
        DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_EXCHANGE_ALT, "Invert X"), nullptr, section, "InvertX", false,
                          true, false);
        DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_EXCHANGE_ALT, "Invert Y"), nullptr, section, "InvertY", false,
                          true, false);
        DrawIntRangeSetting(bsi, FSUI_ICONSTR(ICON_FA_DESKTOP, "Display Route"), nullptr, section, "Screen", 1, 1, 4,
                            FSUI_CSTR("Display %d"));
      }

      if (type == Arcade::ArcadeControllerType::Lightgun)
      {
        if (!native_input && bsi->GetBoolValue(section, "UseButtonsAsAxis", false))
        {
          const bool joystick_aim = bsi->GetTinyStringValue(section, "GunAimMode", "Relative") == "Joystick";
          if (MenuButtonWithValue(FSUI_ICONSTR(ICON_FA_CROSSHAIRS, "Directional Aiming Mode"),
                                  FSUI_CSTR("Selects whether directional aiming retains its position or returns to center."),
                                  joystick_aim ? FSUI_CSTR("Joystick - Return to Center") :
                                                 FSUI_CSTR("Relative - Retain Position")))
          {
            ImGuiFullscreen::ChoiceDialogOptions options;
            options.emplace_back(FSUI_STR("Relative - Retain Position"), !joystick_aim);
            options.emplace_back(FSUI_STR("Joystick - Return to Center"), joystick_aim);
            OpenChoiceDialog(FSUI_CSTR("Directional Aiming Mode"), false, std::move(options),
                             [game_settings, settings_serial, port](s32 index, const std::string&, bool) {
                               if (index < 0)
                                 return;
                               auto lock = Host::GetSettingsLock();
                               if (s_current_main_window != MainWindowType::Settings ||
                                   (game_settings && (!s_game_settings_interface || !s_game_settings_entry ||
                                                      s_game_settings_entry->serial != settings_serial)) ||
                                   (!game_settings && s_game_settings_interface))
                               {
                                 CloseChoiceDialog();
                                 return;
                               }
                               SettingsInterface* bsi = GetEditingSettingsInterface(game_settings);
                               const TinyString section = TinyString::from_format("ArcadeControllerPort{}", port + 1);
                               bsi->SetStringValue(section, "GunAimMode", index == 1 ? "Joystick" : "Relative");
                               SetSettingsChanged(bsi);
                               CloseChoiceDialog();
                             });
          }
        }
        DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_CROSSHAIRS, "Off-Screen Reload"), nullptr, section,
                          "OffscreenReload", true, true, false);
        DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_CROSSHAIRS, "Show Crosshair"), nullptr, section,
                          "CrosshairEnabled", false, true, false);
        if (port == 0)
        {
          DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_BORDER_STYLE, "Sinden Border"), nullptr, section,
                            "SindenBorder", false, true, false);
          DrawIntRangeSetting(bsi, FSUI_ICONSTR(ICON_FA_BORDER_STYLE, "Sinden Border Width"), nullptr, section,
                              "SindenBorderWidth", 4, 1, 64, "%d px");
        }
      }
    }

    DrawArcadePortBindings(bsi, port, type, layout);
  }

  EndMenuButtons();
}

void FullscreenUI::DrawCabinetIOSettings(SettingsInterface* bsi, const Arcade::Database::GameDefinition& game)
{
  const Arcade::Bemanitools::Interface io_interface = Arcade::Bemanitools::GetInterface(game);
  if (io_interface == Arcade::Bemanitools::Interface::None)
    return;

  const bool ddr = (io_interface == Arcade::Bemanitools::Interface::DDR);
  MenuHeading(FSUI_CSTR("Cabinet I/O"));

  DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_PLUG, "Enable Bemanitools 5 (BT5) I/O"),
                    FSUI_CSTR("Drive the cabinet through a Bemanitools 5 I/O library for this game. Changes apply the "
                              "next time the game starts."),
                    "Bemanitools", "Enabled", false, true, false);
  const bool enabled = bsi->GetBoolValue("Bemanitools", "Enabled", false);

  const TinyString library = bsi->GetTinyStringValue("Bemanitools", "Library", "");
  if (MenuButton(
        FSUI_ICONSTR(ICON_FA_FOLDER_OPEN, "I/O Library"),
        !library.empty() ? library.c_str() :
        ddr ? FSUI_CSTR("The x64 BT5 library for this game's I/O board, such as ddrio.dll or ddrio-p3io.dll.") :
              FSUI_CSTR("The x64 BT5 library for this game's I/O board, such as iidxio.dll or iidxio-bio2.dll."),
        enabled))
  {
    OpenFileSelector(FSUI_CSTR("Select I/O Library"), false,
                     [serial = game.id](const std::string& path) {
                       if (!path.empty())
                       {
                         auto lock = Host::GetSettingsLock();
                         if (s_game_settings_interface && s_game_settings_entry &&
                             s_game_settings_entry->serial == serial)
                         {
                           s_game_settings_interface->SetStringValue("Bemanitools", "Library", path.c_str());
                           SetSettingsChanged(s_game_settings_interface.get());
                         }
                       }
                       CloseFileSelector();
                     },
                     {"*.dll"});
  }

  static constexpr std::array<int, 5> poll_intervals = {{1, 2, 4, 8, 16}};
  const int poll_interval = bsi->GetIntValue("Bemanitools", "PollInterval", 1);
  if (MenuButtonWithValue(FSUI_ICONSTR(ICON_FA_STOPWATCH, "Polling Interval"),
                          FSUI_CSTR("The shortest time between two exchanges with the library. The board's own "
                                    "response time limits the real rate."),
                          TinyString::from_format("{} ms", poll_interval), enabled))
  {
    ImGuiFullscreen::ChoiceDialogOptions options;
    for (const int interval : poll_intervals)
      options.emplace_back(fmt::format("{} ms", interval), interval == poll_interval);
    OpenChoiceDialog(FSUI_CSTR("Polling Interval"), false, std::move(options),
                     [serial = game.id](s32 index, const std::string&, bool) {
                       if (index < 0)
                         return;

                       auto lock = Host::GetSettingsLock();
                       if (s_game_settings_interface && s_game_settings_entry &&
                           s_game_settings_entry->serial == serial)
                       {
                         s_game_settings_interface->SetIntValue("Bemanitools", "PollInterval", poll_intervals[index]);
                         SetSettingsChanged(s_game_settings_interface.get());
                       }
                       CloseChoiceDialog();
                     });
  }

  DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_LIGHTBULB, "Enable Cabinet Lighting"), nullptr, "Bemanitools", "Lights",
                    true, enabled, false);
  if (!ddr)
  {
    DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_DESKTOP, "Enable Cabinet Display"),
                      FSUI_CSTR("Show the game's text on the cabinet's 16-segment display."), "Bemanitools", "Display",
                      true, enabled, false);
  }
  DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_GAMEPAD, "Allow Standard Input Bindings"),
                    ddr ? FSUI_CSTR("Accept this game's button and panel bindings alongside the cabinet.") :
                          FSUI_CSTR("Accept this game's button bindings alongside the cabinet. Turntables and sliders "
                                    "always come from the cabinet while BT5 I/O is enabled."),
                    "Bemanitools", "StandardInputs", true, enabled, false);
}

void FullscreenUI::DrawCabinetLEDSettings(SettingsInterface* bsi, const Arcade::Database::GameDefinition& game,
                                         bool punch)
{
  using Arcade::JVS::NamcoCyberLead;

  const auto draw_choice = [&game](const char* title, const char* summary, const char* key, int value,
                                  std::span<const char* const> names, int offset, bool enabled) {
    const int selected = std::clamp(value - offset, 0, static_cast<int>(names.size()) - 1);
    if (!MenuButtonWithValue(title, summary, names[selected], enabled))
      return;

    ImGuiFullscreen::ChoiceDialogOptions options;
    for (int i = 0; i < static_cast<int>(names.size()); i++)
      options.emplace_back(names[i], i == selected);

    OpenChoiceDialog(title, false, std::move(options),
                     [key, offset, serial = game.id](s32 index, const std::string&, bool) {
                       if (index < 0)
                         return;

                       auto lock = Host::GetSettingsLock();
                       if (s_game_settings_interface && s_game_settings_entry &&
                           s_game_settings_entry->serial == serial)
                       {
                         s_game_settings_interface->SetIntValue("ArcadeMachine", key, index + offset);
                         SetSettingsChanged(s_game_settings_interface.get());
                       }
                       CloseChoiceDialog();
                     });
  };

  const char* mode_key = punch ? "PunchMatrixMode" : "NamcoSystem12CyberLeadLEDMode";
  const char* size_key = punch ? "PunchMatrixSize" : "NamcoSystem12CyberLeadLEDSize";
  const char* monitor_key = punch ? "PunchMatrixMonitor" : "NamcoSystem12CyberLeadLEDMonitor";
  const char* borderless_key = punch ? "PunchMatrixBorderlessFullscreen" : "NamcoSystem12CyberLeadLEDBorderlessFullscreen";

  MenuHeading(punch ? FSUI_CSTR("Punch Mania LED Panel") : FSUI_CSTR("Namco Cyber Lead LED Panel"));

  bool hardware_enabled = true;
  if (!punch)
  {
    const bool compatible = NamcoCyberLead::GetCabinetSupport(game.id) == NamcoCyberLead::CabinetSupport::Compatible;
    DrawToggleSetting(bsi, FSUI_CSTR("Enable LED Hardware Emulation"),
                      compatible ?
                        FSUI_CSTR("Attaches the cabinet JVS I/O and LED firmware board. Restart the game after changing.") :
                        FSUI_CSTR("Runs LED firmware. Cabinet JVS controls remain available. Restart after changing."),
                      "ArcadeMachine", "NamcoSystem12CyberLeadLEDHardwareEnabled", false, true, false);
    hardware_enabled = bsi->GetBoolValue("ArcadeMachine", "NamcoSystem12CyberLeadLEDHardwareEnabled", false);

    const char* behavior = FSUI_CSTR("Unknown");
    switch (NamcoCyberLead::GetLEDCapability(game.id))
    {
      case NamcoCyberLead::LEDCapability::Upload:
        behavior = FSUI_CSTR("Game uploads LED graphics");
        break;
      case NamcoCyberLead::LEDCapability::Enable:
        behavior = FSUI_CSTR("Game enables factory display");
        break;
      case NamcoCyberLead::LEDCapability::Control:
        behavior = FSUI_CSTR("Game selects LED scenes");
        break;
      case NamcoCyberLead::LEDCapability::None:
        behavior = FSUI_CSTR("Factory display after setup timeout");
        break;
    }
    MenuButtonWithValue(FSUI_CSTR("LED Firmware"),
                        FSUI_CSTR("Requires namco_cyberlead_led.zip or loose cl1-leda.ic5 in the BIOS folder."),
                        behavior, false);
  }

  int mode = bsi->GetIntValue("ArcadeMachine", mode_key, 0);
  if (!punch && !bsi->ContainsValue("ArcadeMachine", mode_key) &&
      bsi->ContainsValue("ArcadeMachine", "NamcoSystem12CyberLeadLEDPosition"))
  {
    mode = (bsi->GetIntValue("ArcadeMachine", "NamcoSystem12CyberLeadLEDPosition", 1) == 0) ? 0 : 1;
  }
  mode = std::clamp(mode, 0, 3);

  const char* const modes[] = {FSUI_CSTR("Off"), FSUI_CSTR("Above Game"), FSUI_CSTR("Below Game"),
                               FSUI_CSTR("Separate Window")};
  draw_choice(FSUI_CSTR("LED Display Mode"),
              FSUI_CSTR("Places the LED panel above or below the game, or in a separate window."),
              mode_key, mode, modes, 0, hardware_enabled);

  const char* const sizes[] = {FSUI_CSTR("Small"), FSUI_CSTR("Medium"), FSUI_CSTR("Large")};
  draw_choice(FSUI_CSTR("LED Display Size"),
              FSUI_CSTR("Controls the attached panel height and initial separate window size."),
              size_key, std::clamp(bsi->GetIntValue("ArcadeMachine", size_key, 2), 1, 3), sizes, 1,
              hardware_enabled && (!punch || mode != 0));

  if (!punch)
  {
    const char* const colors[] = {FSUI_CSTR("Amber"), FSUI_CSTR("Red"), FSUI_CSTR("Orange"), FSUI_CSTR("Yellow"),
                                  FSUI_CSTR("Green"), FSUI_CSTR("Cyan"), FSUI_CSTR("Blue"), FSUI_CSTR("Violet"),
                                  FSUI_CSTR("White")};
    draw_choice(FSUI_CSTR("LED Color"), FSUI_CSTR("Selects the tint for the LED firmware display."),
                "NamcoSystem12CyberLeadLEDColor", bsi->GetIntValue("ArcadeMachine", "NamcoSystem12CyberLeadLEDColor", 0),
                colors, 0, hardware_enabled);

    DrawInputBindingButton(bsi, InputBindingInfo::Type::Button, "ArcadeMachine", "NamcoSystem12CyberLeadLEDModeA",
                           FSUI_CSTR("LED Mode A"), nullptr, false, hardware_enabled);
    DrawInputBindingButton(bsi, InputBindingInfo::Type::Button, "ArcadeMachine", "NamcoSystem12CyberLeadLEDModeB",
                           FSUI_CSTR("LED Mode B"), nullptr, false, hardware_enabled);
  }

  const bool separate_window = hardware_enabled && mode == 3;
  const std::string monitor_name = bsi->GetStringValue("ArcadeMachine", monitor_key, "");
  if (MenuButtonWithValue(FSUI_CSTR("LED Display Monitor"), FSUI_CSTR("Selects the monitor for Separate Window mode."),
                          monitor_name.empty() ? FSUI_CSTR("Default / Current Monitor") : monitor_name.c_str(),
                          separate_window))
  {
    std::vector<std::string> monitors = Host::GetDisplayMonitorNames();
    ImGuiFullscreen::ChoiceDialogOptions options;
    options.emplace_back(FSUI_CSTR("Default / Current Monitor"), monitor_name.empty());
    for (size_t i = 0; i < monitors.size(); i++)
      options.emplace_back(fmt::format(FSUI_FSTR("Monitor {} - {}"), i + 1, monitors[i]), monitors[i] == monitor_name);

    OpenChoiceDialog(FSUI_CSTR("LED Display Monitor"), false, std::move(options),
                     [monitor_key, serial = game.id, monitors = std::move(monitors)](s32 index, const std::string&, bool) {
                       if (index < 0)
                         return;

                       auto lock = Host::GetSettingsLock();
                       if (s_game_settings_interface && s_game_settings_entry &&
                           s_game_settings_entry->serial == serial && static_cast<size_t>(index) <= monitors.size())
                       {
                         s_game_settings_interface->SetStringValue("ArcadeMachine", monitor_key,
                                                                   index == 0 ? "" : monitors[index - 1].c_str());
                         SetSettingsChanged(s_game_settings_interface.get());
                       }
                       CloseChoiceDialog();
                     });
  }

  DrawToggleSetting(bsi, FSUI_CSTR("Borderless Fullscreen"),
                    FSUI_CSTR("Fills the selected monitor with the LED window."),
                    "ArcadeMachine", borderless_key, false, separate_window, false);
}

void FullscreenUI::DrawOperatorSettingsPage()
{
  BeginMenuButtons();

  SettingsInterface* bsi = GetEditingSettingsInterface();
  if (IsEditingGameSettings(bsi))
  {
    const Arcade::Database::GameDefinition* const game =
      s_game_settings_entry ? Arcade::Database::GetGame(s_game_settings_entry->serial) : nullptr;
    if (!game)
    {
      EndMenuButtons();
      return;
    }

    const auto draw_switch = [bsi, game](const char* title, const char* key, bool default_value,
                                         const char* off_name, const char* on_name, const char* summary) {
      const bool value = bsi->GetBoolValue("ArcadeMachine", key, default_value);
      if (!MenuButtonWithValue(title, summary, value ? on_name : off_name))
        return;

      ImGuiFullscreen::ChoiceDialogOptions options;
      options.emplace_back(off_name, !value);
      options.emplace_back(on_name, value);
      OpenChoiceDialog(title, false, std::move(options),
                       [key, serial = game->id](s32 index, const std::string&, bool) {
                         if (index < 0)
                           return;

                         auto lock = Host::GetSettingsLock();
                         if (s_game_settings_interface && s_game_settings_entry &&
                             s_game_settings_entry->serial == serial)
                         {
                           s_game_settings_interface->SetBoolValue("ArcadeMachine", key, index != 0);
                           SetSettingsChanged(s_game_settings_interface.get());
                         }
                         CloseChoiceDialog();
                       });
    };

    const std::string_view system_id = game->system_id;
    const bool is_bust_a_move_2 = game->id == "bam2" || game->id == "bam2a";
    const bool is_punch_matrix_game = KonamiSystem573::IsPunchMatrixGame(game->id);
    const bool is_sony_zn =
      system_id == "capcom_zn1" || system_id == "taito_fx1" || system_id == "acclaim_zn1" ||
      system_id == "time_warner_zn1" || system_id == "atlus_zn1" || system_id == "video_system_zn1" ||
      system_id == "eighting_raizing_zn1" || system_id == "tecmo_tps";

    if (game->id == "cryptklr")
    {
      MenuHeading(FSUI_CSTR("Crypt Killer GQ420 DIP Switches"));
      draw_switch(FSUI_CSTR("Sound Output"), "CryptKillerStereo", true, FSUI_CSTR("Mono"), FSUI_CSTR("Stereo"),
                  FSUI_CSTR("Physical DIP switch 1. Selects stereo or mono cabinet audio output."));
      draw_switch(FSUI_CSTR("Stage Set"), "CryptKillerEndlessStages", false, FSUI_CSTR("6 Stage End"),
                  FSUI_CSTR("Endless"), FSUI_CSTR("Physical DIP switch 2. Selects normal or endless play."));
      draw_switch(FSUI_CSTR("Mirror"), "CryptKillerMirror", false, FSUI_CSTR("No"), FSUI_CSTR("Yes"),
                  FSUI_CSTR("Physical DIP switch 3. Enables the cabinet mirror configuration."));
      draw_switch(FSUI_CSTR("Woofer"), "CryptKillerWoofer", false, FSUI_CSTR("No"), FSUI_CSTR("Yes"),
                  FSUI_CSTR("Physical DIP switch 4. Enables the cabinet woofer configuration."));
      draw_switch(FSUI_CSTR("Number of Players"), "CryptKillerThreePlayers", true, "2", "3",
                  FSUI_CSTR("Physical DIP switch 5. Selects a two-player or three-player cabinet."));
      draw_switch(FSUI_CSTR("Coin Mechanism (2-player only)"), "CryptKillerCommonCoinMechanism", true,
                  FSUI_CSTR("Independent"), FSUI_CSTR("Common"),
                  FSUI_CSTR("Physical DIP switch 6. Selects common or independent coin mechanisms in two-player mode."));
    }
    else if (system_id == "namco_system11")
    {
      MenuHeading(FSUI_CSTR("Namco System 11 DIP Switches"));
      draw_switch(FSUI_CSTR("DIP1 Test (SW2:1)"), "NamcoSystem11DIPTest", false, FSUI_CSTR("Off"), FSUI_CSTR("On"),
                  FSUI_CSTR("Physical DIP SW2:1. This is separate from the cabinet Test switch/hotkey."));
      draw_switch(FSUI_CSTR("DIP2 Freeze (SW2:2)"), "NamcoSystem11DIPFreeze", false, FSUI_CSTR("Off"),
                  FSUI_CSTR("On"), FSUI_CSTR("Physical DIP SW2:2. Freezes game execution."));
    }
    else if (system_id == "video_system_zn1")
    {
      MenuHeading(FSUI_CSTR("Video System COH-1002V DIP Switches"));
      draw_switch(FSUI_CSTR("BIOS Service Mode (S551:2)"), "VideoSystemZN1BIOSServiceMode", false,
                  FSUI_CSTR("Off"), FSUI_CSTR("On"), FSUI_CSTR("Forces the ZN BIOS service/test configuration."));
      draw_switch(FSUI_CSTR("Game Test Mode (S551:3)"), "VideoSystemZN1TestMode", false,
                  FSUI_CSTR("Off"), FSUI_CSTR("On"), FSUI_CSTR("Enables the game software test mode."));
      draw_switch(FSUI_CSTR("Save (S551:4)"), "VideoSystemZN1Save", true, FSUI_CSTR("No"), FSUI_CSTR("Yes"),
                  FSUI_CSTR("Yes is the normal setting; No disables the game's save setting."));
    }
    else if (is_bust_a_move_2)
    {
      MenuHeading(FSUI_CSTR("Bust-A-Move 2 COH-1002E DIP Switches"));
      MenuButtonWithValue(FSUI_CSTR("Cabinet Type (S551:1)"),
                          FSUI_CSTR("Generic cabinet support is unavailable for this game."),
                          FSUI_CSTR("Dedicated Cab"), false);
      draw_switch(FSUI_CSTR("BIOS Service Mode (S551:2)"), "SonyZNBIOSServiceMode", false,
                  FSUI_CSTR("Off"), FSUI_CSTR("On"), FSUI_CSTR("Forces the ZN BIOS service/test configuration."));

      const char* const regions[] = {FSUI_CSTR("English"), FSUI_CSTR("Japanese (2)"), FSUI_CSTR("Korean"),
                                     FSUI_CSTR("Japanese")};
      int region = bsi->GetIntValue("ArcadeMachine", "BustAMove2Region", 3);
      if (region < 0 || region >= static_cast<int>(std::size(regions)))
        region = 3;

      if (MenuButtonWithValue(FSUI_CSTR("Region (S551:3-4)"), FSUI_CSTR("Physical motherboard region encoding."),
                              regions[region]))
      {
        ImGuiFullscreen::ChoiceDialogOptions options;
        for (int i = 0; i < static_cast<int>(std::size(regions)); i++)
          options.emplace_back(regions[i], i == region);
        OpenChoiceDialog(FSUI_CSTR("Region (S551:3-4)"), false, std::move(options),
                         [serial = game->id](s32 index, const std::string&, bool) {
                           if (index < 0)
                             return;

                           auto lock = Host::GetSettingsLock();
                           if (s_game_settings_interface && s_game_settings_entry &&
                               s_game_settings_entry->serial == serial)
                           {
                             s_game_settings_interface->SetIntValue("ArcadeMachine", "BustAMove2Region", index);
                             SetSettingsChanged(s_game_settings_interface.get());
                           }
                           CloseChoiceDialog();
                         });
      }
    }
    else if (is_sony_zn)
    {
      MenuHeading(FSUI_CSTR("Sony ZN Motherboard DIP Switches"));
      draw_switch(FSUI_CSTR("BIOS Service Mode (S551:2)"), "SonyZNBIOSServiceMode", false,
                  FSUI_CSTR("Off"), FSUI_CSTR("On"), FSUI_CSTR("Forces the ZN BIOS service/test configuration."));
      if (system_id == "taito_fx1" || game->hardware_profile == "coh1002e")
      {
        draw_switch(FSUI_CSTR("Game Test Mode (S551:4)"), "SonyZNGameTestMode", false,
                    FSUI_CSTR("Off"), FSUI_CSTR("On"), FSUI_CSTR("Enables the game software test mode."));
      }
    }
    else if (is_punch_matrix_game || Arcade::JVS::NamcoCyberLead::IsCyberLeadGame(game->id))
    {
      DrawCabinetLEDSettings(bsi, *game, is_punch_matrix_game);
      EndMenuButtons();
      return;
    }
    else
    {
      ActiveButton(FSUI_CSTR("No physical DIP switch settings are available for this game."), false, false,
                   LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY);
      EndMenuButtons();
      return;
    }

    ActiveButton(FSUI_CSTR("Restart the game after changing a DIP switch."), false, false,
                 LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY);
    EndMenuButtons();
    return;
  }

  MenuHeading(FSUI_CSTR("Operator Controls"));
  DrawInputBindingButton(bsi, InputBindingInfo::Type::Button, "ArcadeOperator", "Test", "Test Switch", nullptr, false);
  DrawInputBindingButton(bsi, InputBindingInfo::Type::Button, "ArcadeOperator", "Service", "Service Button", nullptr,
                         false);

  MenuHeading(FSUI_CSTR("Arcade Firmware"));
  DrawFolderSetting(bsi, FSUI_ICONSTR(ICON_FA_FOLDER_OPEN, "Arcade Firmware Directory"), "BIOS", "SearchDirectory",
                    EmuFolders::Bios);

  EndMenuButtons();
}

void FullscreenUI::DrawHotkeySettingsPage()
{
  SettingsInterface* bsi = GetEditingSettingsInterface();

  BeginMenuButtons();

  const HotkeyInfo* last_category = nullptr;
  for (const HotkeyInfo* hotkey : s_hotkey_list_cache)
  {
    if (!hotkey->visible_in_ui)
      continue;

    if (!last_category || std::strcmp(hotkey->category, last_category->category) != 0)
    {
      MenuHeading(Host::TranslateToCString("Hotkeys", hotkey->category));
      last_category = hotkey;
    }

    DrawInputBindingButton(bsi, InputBindingInfo::Type::Button, "Hotkeys", hotkey->name,
                           Host::TranslateToCString("Hotkeys", hotkey->display_name), nullptr, false);
  }

  EndMenuButtons();
}

void FullscreenUI::DrawGraphicsSettingsPage()
{
  static constexpr const std::array resolution_scales = {
    FSUI_NSTR("Automatic based on window size"),
    FSUI_NSTR("1x Native (Default)"),
    FSUI_NSTR("2x"),
    FSUI_NSTR("3x (for 720p)"),
    FSUI_NSTR("4x"),
    FSUI_NSTR("5x (for 1080p)"),
    FSUI_NSTR("6x (for 1440p)"),
    FSUI_NSTR("7x"),
    FSUI_NSTR("8x"),
    FSUI_NSTR("9x (for 4K)"),
    FSUI_NSTR("10x"),
    FSUI_NSTR("11x"),
    FSUI_NSTR("12x"),
    FSUI_NSTR("13x"),
    FSUI_NSTR("14x"),
    FSUI_NSTR("15x"),
    FSUI_NSTR("16x"),
  };

  SettingsInterface* bsi = GetEditingSettingsInterface();
  const bool game_settings = IsEditingGameSettings(bsi);
  const u32 resolution_scale = GetEffectiveUIntSetting(bsi, "GPU", "ResolutionScale", 1);

  BeginMenuButtons();

  MenuHeading(FSUI_CSTR("Device Settings"));

  DrawEnumSetting(
    bsi, FSUI_CSTR("GPU Renderer"),
    FSUI_CSTR("Selects the graphics API used by the host PC. Automatic is recommended and lets ArcadeDuck choose a "
              "supported renderer. Select a specific API only for driver compatibility or troubleshooting."),
    "GPU", "Renderer", Settings::DEFAULT_GPU_RENDERER, &Settings::ParseRendererName, &Settings::GetRendererName,
    &Settings::GetRendererDisplayName, GPURenderer::Count);

  const GPURenderer renderer =
    Settings::ParseRendererName(
      GetEffectiveTinyStringSetting(bsi, "GPU", "Renderer", Settings::GetRendererName(Settings::DEFAULT_GPU_RENDERER))
        .c_str())
      .value_or(Settings::DEFAULT_GPU_RENDERER);
  const bool is_hardware = (renderer != GPURenderer::Software);
  const RenderAPI render_api = Settings::GetRenderAPIForRenderer(renderer);
  PopulateGraphicsAdapterList(render_api);

  const TinyString effective_adapter = GetEffectiveTinyStringSetting(bsi, "GPU", "Adapter", "");
  const GPUDevice::AdapterInfo* selected_adapter = nullptr;
  if (!s_graphics_adapter_list_cache.empty() && effective_adapter.empty())
    selected_adapter = &s_graphics_adapter_list_cache.front();
  else
  {
    for (const GPUDevice::AdapterInfo& adapter : s_graphics_adapter_list_cache)
    {
      if (adapter.name == effective_adapter.view())
      {
        selected_adapter = &adapter;
        break;
      }
    }
  }

  std::optional<SmallString> current_adapter =
    bsi->GetOptionalSmallStringValue("GPU", "Adapter", game_settings ? std::nullopt : std::optional<const char*>(""));

  if (MenuButtonWithValue(
        FSUI_CSTR("GPU Adapter"),
        FSUI_CSTR("Selects which host GPU ArcadeDuck uses for hardware rendering. Default is recommended. Choose "
                  "another adapter only on a multi-GPU system or for troubleshooting."),
        current_adapter.has_value() ?
          (current_adapter->empty() ? FSUI_CSTR("Default") : current_adapter->c_str()) :
          FSUI_CSTR("Use Global Setting"), !s_graphics_adapter_list_cache.empty()))
  {
    ImGuiFullscreen::ChoiceDialogOptions options;
    options.reserve(s_graphics_adapter_list_cache.size() + 2);
    if (game_settings)
      options.emplace_back(FSUI_STR("Use Global Setting"), !current_adapter.has_value());
    options.emplace_back(FSUI_STR("Default"), current_adapter.has_value() && current_adapter->empty());
    for (const GPUDevice::AdapterInfo& adapter : s_graphics_adapter_list_cache)
    {
      const bool checked = (current_adapter.has_value() && current_adapter.value() == adapter.name);
      options.emplace_back(adapter.name, checked);
    }

    auto callback = [game_settings, serial = game_settings ? s_game_settings_entry->serial : std::string()]
                    (s32 index, const std::string& title, bool checked) {
      if (index < 0)
        return;

      auto lock = Host::GetSettingsLock();
      if (game_settings && (!s_game_settings_interface || !s_game_settings_entry ||
                            s_game_settings_entry->serial != serial))
      {
        CloseChoiceDialog();
        return;
      }

      const char* value;
      if (game_settings && index == 0)
        value = nullptr;
      else if ((!game_settings && index == 0) || (game_settings && index == 1))
        value = "";
      else
        value = title.c_str();

      SettingsInterface* bsi = GetEditingSettingsInterface(game_settings);
      if (!value)
        bsi->DeleteValue("GPU", "Adapter");
      else
        bsi->SetStringValue("GPU", "Adapter", value);
      SetSettingsChanged(bsi);
      ShowToast(std::string(), FSUI_STR("GPU adapter will be applied after restarting."), 10.0f);
      CloseChoiceDialog();
    };
    OpenChoiceDialog(FSUI_ICONSTR(ICON_FA_TV, "GPU Adapter"), false, std::move(options), std::move(callback));
  }

  const bool true_color_enabled = (is_hardware && GetEffectiveBoolSetting(bsi, "GPU", "TrueColor", false));
  const bool pgxp_enabled = (is_hardware && GetEffectiveBoolSetting(bsi, "GPU", "PGXPEnable", false));
  const bool texture_correction_enabled =
    (pgxp_enabled && GetEffectiveBoolSetting(bsi, "GPU", "PGXPTextureCorrection", true));

  MenuHeading(FSUI_CSTR("Rendering"));

  if (is_hardware)
  {
    DrawIntListSetting(
      bsi, FSUI_CSTR("Internal Resolution"),
      FSUI_CSTR("Controls the resolution used for 3D rendering. 1x Native reproduces the original arcade hardware "
                "output and is the ArcadeDuck default. Higher values sharpen 3D graphics but can expose rendering "
                "errors or change the original appearance."),
      "GPU", "ResolutionScale", 1, resolution_scales.data(), resolution_scales.size(), true, 0);

    const bool inherit_msaa = game_settings && !bsi->ContainsValue("GPU", "Multisamples") &&
                              !bsi->ContainsValue("GPU", "PerSampleShading");
    const u32 samples = GetEffectiveUIntSetting(bsi, "GPU", "Multisamples", 1);
    const bool ssaa = GetEffectiveBoolSetting(bsi, "GPU", "PerSampleShading", false);
    SmallString msaa_text;
    if (inherit_msaa)
      msaa_text = FSUI_VSTR("Use Global Setting");
    else if (samples <= 1)
      msaa_text = FSUI_VSTR("Disabled");
    else
      msaa_text.format("{}x {}", samples, ssaa ? "SSAA" : "MSAA");

    if (MenuButtonWithValue(FSUI_CSTR("Anti-Aliasing"), FSUI_CSTR("Selects MSAA or SSAA for hardware rendering."),
                            msaa_text))
    {
      ImGuiFullscreen::ChoiceDialogOptions options;
      std::vector<std::pair<u32, bool>> modes;
      if (game_settings)
        options.emplace_back(FSUI_CSTR("Use Global Setting"), inherit_msaa);
      options.emplace_back(FSUI_CSTR("Disabled"), !inherit_msaa && samples <= 1);
      modes.emplace_back(1, false);
      const u32 max_samples = selected_adapter ? selected_adapter->max_multisamples : 8;
      for (const bool per_sample_shading : {false, true})
      {
        for (u32 count = 2; count <= max_samples; count *= 2)
        {
          options.emplace_back(fmt::format("{}x {}", count, per_sample_shading ? "SSAA" : "MSAA"),
                               !inherit_msaa && samples == count && ssaa == per_sample_shading);
          modes.emplace_back(count, per_sample_shading);
        }
      }

      OpenChoiceDialog(
        FSUI_CSTR("Anti-Aliasing"), false, std::move(options),
        [game_settings, serial = game_settings ? s_game_settings_entry->serial : std::string(),
         modes = std::move(modes)](s32 index, const std::string&, bool) {
          if (index < 0)
            return;

          auto lock = Host::GetSettingsLock();
          if (game_settings && (!s_game_settings_interface || !s_game_settings_entry ||
                                s_game_settings_entry->serial != serial))
          {
            CloseChoiceDialog();
            return;
          }

          SettingsInterface* bsi = GetEditingSettingsInterface(game_settings);
          if (game_settings && index == 0)
          {
            bsi->DeleteValue("GPU", "Multisamples");
            bsi->DeleteValue("GPU", "PerSampleShading");
          }
          else
          {
            const u32 mode_index = static_cast<u32>(index - (game_settings ? 1 : 0));
            if (mode_index >= modes.size())
            {
              CloseChoiceDialog();
              return;
            }
            const auto [samples, per_sample_shading] = modes[mode_index];
            bsi->SetIntValue("GPU", "Multisamples", static_cast<int>(samples));
            bsi->SetBoolValue("GPU", "PerSampleShading", per_sample_shading);
          }
          SetSettingsChanged(bsi);
          CloseChoiceDialog();
        });
    }

    DrawEnumSetting(
      bsi, FSUI_CSTR("Downsampling"),
      FSUI_CSTR("Reduces an internally upscaled image before presentation. It has no benefit at 1x Native and is "
                "disabled by default."),
      "GPU", "DownsampleMode", Settings::DEFAULT_GPU_DOWNSAMPLE_MODE, &Settings::ParseDownsampleModeName,
      &Settings::GetDownsampleModeName, &Settings::GetDownsampleModeDisplayName, GPUDownsampleMode::Count,
      (renderer != GPURenderer::Software));
    if (Settings::ParseDownsampleModeName(
          GetEffectiveTinyStringSetting(bsi, "GPU", "DownsampleMode",
                                        Settings::GetDownsampleModeName(Settings::DEFAULT_GPU_DOWNSAMPLE_MODE))
            .c_str())
          .value_or(Settings::DEFAULT_GPU_DOWNSAMPLE_MODE) == GPUDownsampleMode::Box)
    {
      DrawIntRangeSetting(bsi, FSUI_CSTR("Downsampling Display Scale"),
                          FSUI_CSTR("Controls the final scale used by Box downsampling. 1x returns the upscaled image to "
                                    "the original hardware resolution."),
                          "GPU", "DownsampleScale", 1, 1, GPU::MAX_RESOLUTION_SCALE, "%dx");
    }

    DrawEnumSetting(
      bsi, FSUI_CSTR("Texture Filtering"),
      FSUI_CSTR("Controls filtering for 3D textures. Nearest-Neighbor preserves the original texture sampling and is "
                "the ArcadeDuck default. Smoother filters can blur artwork or create texture seams."),
      "GPU", "TextureFilter", Settings::DEFAULT_GPU_TEXTURE_FILTER, &Settings::ParseTextureFilterName,
      &Settings::GetTextureFilterName, &Settings::GetTextureFilterDisplayName, GPUTextureFilter::Count);

    DrawEnumSetting(
      bsi, FSUI_CSTR("Sprite Texture Filtering"),
      FSUI_CSTR("Controls filtering for sprites, HUD elements, and other 2D artwork. Nearest-Neighbor is recommended to "
                "keep text and overlays sharp."),
      "GPU", "SpriteTextureFilter", Settings::DEFAULT_GPU_TEXTURE_FILTER, &Settings::ParseTextureFilterName,
      &Settings::GetTextureFilterName, &Settings::GetTextureFilterDisplayName, GPUTextureFilter::Count);
  }

  DrawEnumSetting(
    bsi, FSUI_CSTR("Aspect Ratio"),
    FSUI_CSTR("Controls the physical shape of the displayed image. Auto uses the game or arcade hardware's native "
              "presentation rules and is recommended. ArcadeDuck may apply hardware-specific aspect handling when raw "
              "pixel dimensions are not the intended display shape."),
    "Display", "AspectRatio", Settings::DEFAULT_DISPLAY_ASPECT_RATIO, &Settings::ParseDisplayAspectRatio,
    &Settings::GetDisplayAspectRatioName, &Settings::GetDisplayAspectRatioDisplayName, DisplayAspectRatio::Count);

  const DisplayAspectRatio aspect_ratio =
    Settings::ParseDisplayAspectRatio(
      GetEffectiveTinyStringSetting(bsi, "Display", "AspectRatio",
                                    Settings::GetDisplayAspectRatioName(Settings::DEFAULT_DISPLAY_ASPECT_RATIO))
        .c_str())
      .value_or(Settings::DEFAULT_DISPLAY_ASPECT_RATIO);
  if (aspect_ratio == DisplayAspectRatio::Custom)
  {
    DrawIntSpinBoxSetting(bsi, FSUI_CSTR("Custom Aspect Ratio Numerator"), nullptr, "Display",
                          "CustomAspectRatioNumerator", 1, 1, 9999, 1);
    DrawIntSpinBoxSetting(bsi, FSUI_CSTR("Custom Aspect Ratio Denominator"), nullptr, "Display",
                          "CustomAspectRatioDenominator", 1, 1, 9999, 1);
  }

  DrawEnumSetting(
    bsi, FSUI_CSTR("Deinterlacing Mode"),
    FSUI_CSTR("Controls how interlaced video modes are presented. Disabled preserves native behavior and is the default. "
              "Enable a deinterlacing method per game when visible combing or flicker requires it."),
    "Display", "DeinterlacingMode", Settings::DEFAULT_DISPLAY_DEINTERLACING_MODE,
    &Settings::ParseDisplayDeinterlacingMode, &Settings::GetDisplayDeinterlacingModeName,
    &Settings::GetDisplayDeinterlacingModeDisplayName, DisplayDeinterlacingMode::Count);

  DrawEnumSetting(
    bsi, FSUI_CSTR("Crop Mode"),
    FSUI_CSTR("Controls which programmed border areas are shown. All Borders removes inactive borders and is the "
              "ArcadeDuck default. Only Overscan Area applies a television-safe crop and may remove boot or "
              "game content. None preserves the complete programmed display canvas."),
    "Display", "CropMode", Settings::DEFAULT_DISPLAY_CROP_MODE, &Settings::ParseDisplayCropMode,
    &Settings::GetDisplayCropModeName, &Settings::GetDisplayCropModeDisplayName, DisplayCropMode::Count);

  DrawEnumSetting(
    bsi, FSUI_CSTR("Scaling"),
    FSUI_CSTR("Controls how the final image is resized to the host display. Bilinear (Smooth) is recommended for "
              "aspect-correct arcade output and non-square pixels. Nearest-Neighbor is sharper but can produce uneven "
              "pixels at non-integer scales."),
    "Display", "Scaling", Settings::DEFAULT_DISPLAY_SCALING, &Settings::ParseDisplayScaling,
    &Settings::GetDisplayScalingName, &Settings::GetDisplayScalingDisplayName, DisplayScalingMode::Count);

  if (is_hardware)
  {
    DrawToggleSetting(
      bsi, FSUI_CSTR("True Color Rendering"),
      FSUI_CSTR("Replaces the original 15-bit color and dithering with higher-precision color. Leave disabled for "
                "hardware-accurate arcade presentation."),
      "GPU", "TrueColor", false);
  }

  DrawToggleSetting(
    bsi, FSUI_CSTR("Widescreen Rendering"),
    FSUI_CSTR("Expands supported 3D scenes beyond their original aspect ratio. It is disabled by default because it "
              "changes the intended presentation and can reveal missing or incorrect geometry."),
    "GPU", "WidescreenHack", false);

  if (is_hardware)
  {
    DrawToggleSetting(
      bsi, FSUI_CSTR("PGXP Geometry Correction"),
      FSUI_CSTR("Optional legacy geometry enhancement. It changes original polygon and texture behavior and may cause "
                "rendering problems. It is disabled by default in ArcadeDuck."),
      "GPU", "PGXPEnable", false);

    DrawToggleSetting(
      bsi, FSUI_CSTR("PGXP Depth Buffer"),
      FSUI_CSTR("Optional PGXP enhancement that uses depth data to improve polygon ordering. It only matters while PGXP "
                "Geometry Correction is enabled. Compatibility is limited, so leave it disabled unless a specific "
                "game has been verified."),
      "GPU", "PGXPDepthBuffer", false, pgxp_enabled);
  }

  DrawToggleSetting(
    bsi, FSUI_CSTR("Force 4:3 For FMVs"),
    FSUI_CSTR("Forces 24-bit video playback to 4:3. Leave disabled by default because Auto aspect and hardware-specific "
              "rules normally determine the correct presentation."),
    "Display", "Force4_3For24Bit", false);

  DrawToggleSetting(
    bsi, FSUI_CSTR("FMV Chroma Smoothing"),
    FSUI_CSTR("Smooths blocky color transitions in full-motion video. This is an optional visual enhancement and is "
              "disabled by default."),
    "GPU", "ChromaSmoothing24Bit", false);

  DrawToggleSetting(
    bsi, FSUI_CSTR("Disable Interlacing"),
    FSUI_CSTR("Forces compatible interlaced modes into progressive output. It can break games that rely on interlacing "
              "and is disabled by default."),
    "GPU", "DisableInterlacing", false);

  DrawToggleSetting(
    bsi, FSUI_CSTR("Force NTSC Timings"),
    FSUI_CSTR("Forces PAL software to use NTSC timing. This changes game speed and video timing and must remain disabled "
              "unless explicitly required."),
    "GPU", "ForceNTSCTimings", false);

  const Arcade::Database::GameDefinition* const arcade_game =
    game_settings ? GetArcadeGameForEntry(s_game_settings_entry.get()) : nullptr;
  if (arcade_game)
  {
    MenuHeading(FSUI_CSTR("Arcade Monitor Adjustment"));
    const auto draw_adjustment = [bsi](const char* title, const char* summary, const char* key,
                                      int database_default, int min_value, int max_value) {
      DrawIntSpinBoxSetting(bsi, title, summary, "Display", key, database_default, min_value, max_value, 1, "%d",
                            true, LAYOUT_MENU_BUTTON_HEIGHT, g_large_font, g_medium_font, true);
    };
    draw_adjustment(FSUI_CSTR("Top Crop"), FSUI_CSTR("Crops scanlines from the top edge of the arcade image."),
                    "ArcadeMonitorCropTop", arcade_game->display.monitor_crop_top, 0, 64);
    draw_adjustment(FSUI_CSTR("Bottom Crop"), FSUI_CSTR("Crops scanlines from the bottom edge of the arcade image."),
                    "ArcadeMonitorCropBottom", arcade_game->display.monitor_crop_bottom, 0, 64);
    draw_adjustment(FSUI_CSTR("Horizontal Position"),
                    FSUI_CSTR("Moves the arcade image left (negative) or right (positive)."),
                    "ArcadeMonitorOffsetX", arcade_game->display.monitor_offset_x, -64, 64);
    if (MenuButton(FSUI_CSTR("Restore ArcadeDB Defaults"), FSUI_CSTR("Removes this game's monitor overrides."),
                   bsi->ContainsValue("Display", "ArcadeMonitorCropTop") ||
                   bsi->ContainsValue("Display", "ArcadeMonitorCropBottom") ||
                   bsi->ContainsValue("Display", "ArcadeMonitorOffsetX")))
    {
      bsi->DeleteValue("Display", "ArcadeMonitorCropTop");
      bsi->DeleteValue("Display", "ArcadeMonitorCropBottom");
      bsi->DeleteValue("Display", "ArcadeMonitorOffsetX");
      SetSettingsChanged(bsi);
    }
  }

  MenuHeading(FSUI_CSTR("Advanced"));

  std::optional<SmallString> strvalue = bsi->GetOptionalSmallStringValue(
    "GPU", "FullscreenMode", game_settings ? std::nullopt : std::optional<const char*>(""));

  if (MenuButtonWithValue(
        FSUI_CSTR("Fullscreen Resolution"),
        FSUI_CSTR("Selects borderless fullscreen or a specific exclusive resolution and refresh rate. Borderless "
                  "Fullscreen is the ArcadeDuck default and uses the desktop display mode. Choose an exclusive mode "
                  "only when required by a display or driver."),
        strvalue.has_value() ? (strvalue->empty() ? FSUI_CSTR("Borderless Fullscreen") : strvalue->c_str()) :
                               FSUI_CSTR("Use Global Setting")))
  {
    ImGuiFullscreen::ChoiceDialogOptions options;
    options.reserve((selected_adapter ? selected_adapter->fullscreen_modes.size() : 0) + 2);
    if (game_settings)
      options.emplace_back(FSUI_STR("Use Global Setting"), !strvalue.has_value());
    options.emplace_back(FSUI_STR("Borderless Fullscreen"), strvalue.has_value() && strvalue->empty());
    if (selected_adapter)
    {
      for (const std::string& mode : selected_adapter->fullscreen_modes)
      {
        const bool checked = (strvalue.has_value() && strvalue.value() == mode);
        options.emplace_back(mode, checked);
      }
    }

    auto callback = [game_settings, serial = game_settings ? s_game_settings_entry->serial : std::string()]
                    (s32 index, const std::string& title, bool checked) {
      if (index < 0)
        return;

      auto lock = Host::GetSettingsLock();
      if (game_settings && (!s_game_settings_interface || !s_game_settings_entry ||
                            s_game_settings_entry->serial != serial))
      {
        CloseChoiceDialog();
        return;
      }

      const char* value;
      if (game_settings && index == 0)
        value = nullptr;
      else if ((!game_settings && index == 0) || (game_settings && index == 1))
        value = "";
      else
        value = title.c_str();

      SettingsInterface* bsi = GetEditingSettingsInterface(game_settings);
      if (!value)
        bsi->DeleteValue("GPU", "FullscreenMode");
      else
        bsi->SetStringValue("GPU", "FullscreenMode", value);
      SetSettingsChanged(bsi);
      ShowToast(std::string(), FSUI_STR("Resolution change will be applied after restarting."), 10.0f);
      CloseChoiceDialog();
    };
    OpenChoiceDialog(FSUI_ICONSTR(ICON_FA_TV, "Fullscreen Resolution"), false, std::move(options), std::move(callback));
  }

  if (render_api == RenderAPI::Vulkan)
  {
    DrawEnumSetting(
      bsi, FSUI_CSTR("Exclusive Fullscreen Control"),
      FSUI_CSTR("Controls whether Vulkan uses exclusive fullscreen where supported."),
      "Display", "ExclusiveFullscreenControl", Settings::DEFAULT_DISPLAY_EXCLUSIVE_FULLSCREEN_CONTROL,
      &Settings::ParseDisplayExclusiveFullscreenControl, &Settings::GetDisplayExclusiveFullscreenControlName,
      &Settings::GetDisplayExclusiveFullscreenControlDisplayName, DisplayExclusiveFullscreenControl::Count);
  }

  DrawEnumSetting(
    bsi, FSUI_CSTR("Screen Position"),
    FSUI_CSTR("Controls where the arcade image is placed when aspect-correct borders are required. Center is the "
              "ArcadeDuck default."),
    "Display", "Alignment", Settings::DEFAULT_DISPLAY_ALIGNMENT, &Settings::ParseDisplayAlignment,
    &Settings::GetDisplayAlignmentName, &Settings::GetDisplayAlignmentDisplayName, DisplayAlignment::Count);

  const bool arcade_default_rotation = arcade_game && arcade_game->display.GetDefaultRotation().has_value();
  DrawEnumSetting(
    bsi, FSUI_CSTR("Screen Rotation"),
    FSUI_CSTR("Rotates the displayed arcade image. Arcade database defaults take priority over global rotation. "
              "Select an explicit per-game rotation to override the database and Vertical Rotation (TATE)."),
    "Display", "Rotation", Settings::DEFAULT_DISPLAY_ROTATION, &Settings::ParseDisplayRotation,
    &Settings::GetDisplayRotationName, &Settings::GetDisplayRotationDisplayName, DisplayRotation::Count,
    true, LAYOUT_MENU_BUTTON_HEIGHT, g_large_font, g_medium_font,
    arcade_default_rotation ? FSUI_CSTR("Use Arcade Default") : nullptr);

  if (!game_settings)
  {
    DrawEnumSetting(
      bsi, FSUI_CSTR("Vertical Rotation (TATE)"),
      FSUI_CSTR("Rotates only vertical arcade games relative to their upright database orientation. Explicit per-game "
                "rotation takes priority."),
      "Display", "VerticalRotation", Settings::DEFAULT_DISPLAY_VERTICAL_ROTATION,
      &Settings::ParseDisplayVerticalRotation, &Settings::GetDisplayVerticalRotationName,
      &Settings::GetDisplayVerticalRotationDisplayName, DisplayVerticalRotation::Count);
  }

  if (is_hardware)
  {
    DrawEnumSetting(
      bsi, FSUI_CSTR("Line Detection"),
      FSUI_CSTR("Attempts to preserve thin polygon lines when rendering above native resolution. It is unnecessary at "
                "1x Native and is disabled by default."),
      "GPU", "LineDetectMode", Settings::DEFAULT_GPU_LINE_DETECT_MODE, &Settings::ParseLineDetectModeName,
      &Settings::GetLineDetectModeName, &Settings::GetLineDetectModeDisplayName, GPULineDetectMode::Count,
      resolution_scale > 1);

    DrawToggleSetting(
      bsi, FSUI_CSTR("True Color Debanding"),
      FSUI_CSTR("Reduces visible color banding when True Color Rendering is enabled. It has no effect on the default "
                "hardware-accurate color path."),
      "GPU", "Debanding", false, true_color_enabled);

    DrawToggleSetting(
      bsi, FSUI_CSTR("Scaled Dithering"),
      FSUI_CSTR("Scales the original dithering pattern with higher internal resolutions. It remains enabled so "
                "dithering behaves consistently when a user raises resolution."),
      "GPU", "ScaledDithering", true, !true_color_enabled);

    DrawToggleSetting(
      bsi, FSUI_CSTR("Accurate Blending"),
      FSUI_CSTR("Uses a more accurate but potentially slower blending path. Leave disabled globally and enable it "
                "through a verified per-game compatibility override when necessary."),
      "GPU", "AccurateBlending", false, !true_color_enabled);

    const GPUTextureFilter texture_filtering =
      Settings::ParseTextureFilterName(
        GetEffectiveTinyStringSetting(bsi, "GPU", "TextureFilter",
                                      Settings::GetTextureFilterName(Settings::DEFAULT_GPU_TEXTURE_FILTER)))
        .value_or(Settings::DEFAULT_GPU_TEXTURE_FILTER);

    DrawToggleSetting(
      bsi, FSUI_CSTR("Round Upscaled Texture Coordinates"),
      FSUI_CSTR("Adjusts texture coordinates to reduce seams at higher internal resolutions. It is disabled by default "
                "because it can break effects in some games."),
      "GPU", "ForceRoundTextureCoordinates", false,
      resolution_scale > 1 && texture_filtering == GPUTextureFilter::Nearest);

    DrawToggleSetting(
      bsi, FSUI_CSTR("Use Software Renderer For Readbacks"),
      FSUI_CSTR("Uses the software renderer for GPU readbacks to improve compatibility in specific games. It can reduce "
                "performance and is disabled globally."),
      "GPU", "UseSoftwareRendererForReadbacks", false);
  }

  DrawToggleSetting(
    bsi, FSUI_CSTR("Stretch Display Vertically"),
    FSUI_CSTR("Stretches the image to fill more of the host window vertically. This overrides the calculated "
              "presentation shape and is disabled by default."),
    "Display", "StretchVertically", false);

  DrawToggleSetting(
    bsi, FSUI_CSTR("Disable Mailbox Presentation"),
    FSUI_CSTR("Disables low-latency mailbox presentation and uses a fallback presentation path. This can increase "
              "latency or worsen frame pacing. Leave disabled unless required by a specific GPU driver or display."),
    "Display", "DisableMailboxPresentation", false);

#ifdef _WIN32
  if (render_api == RenderAPI::D3D11)
  {
    DrawToggleSetting(
      bsi, FSUI_CSTR("Use Blit Swap Chain"),
      FSUI_CSTR("Uses a compatibility-oriented presentation path that is generally slower. Leave disabled unless the "
                "normal swap-chain path fails on a specific system."),
      "Display", "UseBlitSwapChain", false);
  }
#endif

#ifdef ENABLE_VULKAN
  if (render_api == RenderAPI::Vulkan)
  {
    DrawToggleSetting(bsi, FSUI_CSTR("Threaded Presentation"),
                      FSUI_CSTR("Presents frames on a background thread when fast forwarding or vsync is disabled."),
                      "GPU", "ThreadedPresentation", Settings::DEFAULT_THREADED_PRESENTATION);
  }
#endif

  if (!is_hardware)
  {
    DrawToggleSetting(
      bsi, FSUI_CSTR("Threaded Rendering"),
      FSUI_CSTR("Processes rendering work on a separate thread. It is recommended and enabled by default because it "
                "generally improves performance without changing emulation behavior."),
      "GPU", "UseThread", true);
  }

  if (is_hardware && pgxp_enabled)
  {
    MenuHeading(FSUI_CSTR("PGXP (Precision Geometry Transform Pipeline)"));

    DrawToggleSetting(
      bsi, FSUI_CSTR("Perspective Correct Textures"),
      FSUI_CSTR("Optional PGXP enhancement that applies perspective-correct texture coordinates. It only matters while "
                "PGXP Geometry Correction is enabled and may cause compatibility problems."),
      "GPU", "PGXPTextureCorrection", true, pgxp_enabled);
    DrawToggleSetting(
      bsi, FSUI_CSTR("Perspective Correct Colors"),
      FSUI_CSTR("Optional PGXP enhancement that applies perspective-correct vertex colors. It only matters while PGXP "
                "Geometry Correction and Perspective Correct Textures are enabled, and can cause rendering errors."),
      "GPU", "PGXPColorCorrection", false, texture_correction_enabled);
    DrawToggleSetting(
      bsi, FSUI_CSTR("Culling Correction"),
      FSUI_CSTR("Optional PGXP enhancement that increases polygon-culling precision. It only matters while PGXP "
                "Geometry Correction is enabled and can reduce holes in geometry."),
      "GPU", "PGXPCulling", true, pgxp_enabled);
    DrawToggleSetting(
      bsi, FSUI_CSTR("Preserve Projection Precision"),
      FSUI_CSTR("Optional PGXP enhancement that preserves additional post-projection precision. It only matters while "
                "PGXP Geometry Correction is enabled and is game-dependent."),
      "GPU", "PGXPPreserveProjFP", false, pgxp_enabled);

    DrawToggleSetting(
      bsi, FSUI_CSTR("CPU Mode"),
      FSUI_CSTR("Optional PGXP compatibility mode that applies correction to all CPU instructions. It only matters "
                "while PGXP Geometry Correction is enabled and has a high performance cost."),
      "GPU", "PGXPCPU", false, pgxp_enabled);

    DrawToggleSetting(
      bsi, FSUI_CSTR("Vertex Cache"),
      FSUI_CSTR("Optional PGXP compatibility workaround that resolves data from screen-space vertex positions. It only "
                "matters while PGXP Geometry Correction is enabled and generally provides no benefit."),
      "GPU", "PGXPVertexCache", false, pgxp_enabled);

    DrawToggleSetting(
      bsi, FSUI_CSTR("Disable on 2D Polygons"),
      FSUI_CSTR("Optional PGXP compatibility workaround that uses native coordinates for 2D polygons. It only matters "
                "while PGXP Geometry Correction is enabled and should remain disabled unless a game's 2D elements are "
                "misaligned."),
      "GPU", "PGXPDisableOn2DPolygons", false, pgxp_enabled);

    DrawFloatRangeSetting(
      bsi, FSUI_CSTR("Geometry Tolerance"),
      FSUI_CSTR("Optional PGXP compatibility workaround that discards corrected geometry beyond the selected offset. "
                "It only matters while PGXP Geometry Correction is enabled; leave it disabled unless a game has "
                "verified geometry issues."),
      "GPU", "PGXPTolerance", -1.0f, -1.0f, 100.0f, "%.2f", 1.0f, pgxp_enabled);

    DrawFloatRangeSetting(
      bsi, FSUI_CSTR("Depth Clear Threshold"),
      FSUI_CSTR("Optional PGXP depth-buffer compatibility threshold. It only matters while PGXP Geometry Correction "
                "and PGXP Depth Buffer are enabled; adjust it only for a verified game."),
      "GPU", "PGXPDepthClearThreshold", Settings::DEFAULT_GPU_PGXP_DEPTH_THRESHOLD, 0.0f, 4096.0f, "%.2f", 1.0f,
      GetEffectiveBoolSetting(bsi, "GPU", "PGXPDepthBuffer", false));
  }

  if (game_settings)
    DrawOSDSettings(bsi);

  if (!game_settings)
  {
    MenuHeading(FSUI_CSTR("Capture"));

    DrawEnumSetting(bsi, FSUI_CSTR("Screenshot Size"),
                    FSUI_CSTR("Determines the size of screenshots created by ArcadeDuck."), "Display", "ScreenshotMode",
                    Settings::DEFAULT_DISPLAY_SCREENSHOT_MODE, &Settings::ParseDisplayScreenshotMode,
                    &Settings::GetDisplayScreenshotModeName, &Settings::GetDisplayScreenshotModeDisplayName,
                    DisplayScreenshotMode::Count);
    DrawEnumSetting(bsi, FSUI_CSTR("Screenshot Format"),
                    FSUI_CSTR("Determines the format that screenshots will be saved/compressed with."), "Display",
                    "ScreenshotFormat", Settings::DEFAULT_DISPLAY_SCREENSHOT_FORMAT,
                    &Settings::ParseDisplayScreenshotFormat, &Settings::GetDisplayScreenshotFormatName,
                    &Settings::GetDisplayScreenshotFormatDisplayName, DisplayScreenshotFormat::Count);
    DrawIntRangeSetting(bsi, FSUI_CSTR("Screenshot Quality"),
                        FSUI_CSTR("Selects the quality at which screenshots will be compressed."), "Display",
                        "ScreenshotQuality", Settings::DEFAULT_DISPLAY_SCREENSHOT_QUALITY, 1, 100, "%d%%");
  }

  MenuHeading(FSUI_CSTR("Texture Replacements"));

  DrawToggleSetting(bsi, FSUI_CSTR("Enable VRAM Write Texture Replacement"),
                    FSUI_CSTR("Enables the replacement of background textures in supported games."),
                    "TextureReplacements", "EnableVRAMWriteReplacements", false);
  DrawToggleSetting(bsi, FSUI_CSTR("Preload Replacement Textures"),
                    FSUI_CSTR("Loads all replacement texture to RAM, reducing stuttering at runtime."),
                    "TextureReplacements", "PreloadTextures", false,
                    GetEffectiveBoolSetting(bsi, "TextureReplacements", "EnableVRAMWriteReplacements", false));
  DrawToggleSetting(bsi, FSUI_CSTR("Use Old MDEC Routines"),
                    FSUI_CSTR("Enables the older, less accurate MDEC decoding routines. May be required for old "
                              "replacement backgrounds to match/load."),
                    "Hacks", "UseOldMDECRoutines", false);

  DrawToggleSetting(bsi, FSUI_CSTR("Dump Replaceable VRAM Writes"),
                    FSUI_CSTR("Writes textures which can be replaced to the dump directory."), "TextureReplacements",
                    "DumpVRAMWrites", false);
  const bool dump_vram = GetEffectiveBoolSetting(bsi, "TextureReplacements", "DumpVRAMWrites", false);
  DrawToggleSetting(bsi, FSUI_CSTR("Set VRAM Write Dump Alpha Channel"),
                    FSUI_CSTR("Clears the mask/transparency bit in VRAM write dumps."), "TextureReplacements",
                    "DumpVRAMWriteForceAlphaChannel", true, dump_vram);
  DrawIntSpinBoxSetting(bsi, FSUI_CSTR("Minimum Dumped VRAM Write Width"), nullptr, "TextureReplacements",
                        "DumpVRAMWriteWidthThreshold", Settings::DEFAULT_VRAM_WRITE_DUMP_WIDTH_THRESHOLD,
                        1, 1024, 1, "%d px", dump_vram);
  DrawIntSpinBoxSetting(bsi, FSUI_CSTR("Minimum Dumped VRAM Write Height"), nullptr, "TextureReplacements",
                        "DumpVRAMWriteHeightThreshold", Settings::DEFAULT_VRAM_WRITE_DUMP_HEIGHT_THRESHOLD,
                        1, 512, 1, "%d px", dump_vram);

  EndMenuButtons();
}

void FullscreenUI::ResetPostProcessingChain()
{
  s_postprocessing_stages.clear();
  s_postprocessing_chain_section = PostProcessing::Config::DISPLAY_CHAIN_SECTION;
  s_postprocessing_stages_dirty = true;
  s_postprocessing_reload_serial.reset();
}

SettingsInterface* FullscreenUI::GetPostProcessingSettingsInterface(bool game_settings, const std::string& serial,
                                                                     const char* section)
{
  if (s_current_main_window != MainWindowType::Settings || s_settings_page != SettingsPage::PostProcessing ||
      s_postprocessing_chain_section != section)
    return nullptr;

  if (game_settings)
  {
    if (!s_game_settings_interface || !s_game_settings_entry || s_game_settings_entry->serial != serial)
      return nullptr;

    return s_game_settings_interface.get();
  }

  return s_game_settings_interface ? nullptr : Host::Internal::GetBaseSettingsLayer();
}

void FullscreenUI::PopulatePostProcessingChain(SettingsInterface* si, const char* section)
{
  const u32 stages = PostProcessing::Config::GetStageCount(*si, section);
  s_postprocessing_stages.clear();
  s_postprocessing_stages.reserve(stages);
  for (u32 i = 0; i < stages; i++)
  {
    PostProcessingStageInfo psi;
    psi.name = PostProcessing::Config::GetStageShaderName(*si, section, i);
    psi.options = PostProcessing::Config::GetStageOptions(*si, section, i);
    s_postprocessing_stages.push_back(std::move(psi));
  }
  s_postprocessing_stages_dirty = false;
}

enum
{
  POSTPROCESSING_ACTION_NONE = 0,
  POSTPROCESSING_ACTION_REMOVE,
  POSTPROCESSING_ACTION_MOVE_UP,
  POSTPROCESSING_ACTION_MOVE_DOWN,
};

void FullscreenUI::DrawPostProcessingSettingsPage()
{
  SettingsInterface* bsi = GetEditingSettingsInterface();
  const bool game_settings = IsEditingGameSettings(bsi);
  const std::string serial = (game_settings && s_game_settings_entry) ? s_game_settings_entry->serial : std::string();
  const char* section = s_postprocessing_chain_section;
  const bool internal = section == PostProcessing::Config::INTERNAL_CHAIN_SECTION;

  if (s_postprocessing_stages_dirty)
    PopulatePostProcessingChain(bsi, section);

  BeginMenuButtons();

  MenuHeading(FSUI_CSTR("Controls"));
  if (MenuButtonWithValue(FSUI_CSTR("Shader Chain"), FSUI_CSTR("Selects the display or internal rendering shader chain."),
                          internal ? FSUI_CSTR("Internal") : FSUI_CSTR("Display")))
  {
    ImGuiFullscreen::ChoiceDialogOptions options;
    options.emplace_back(FSUI_CSTR("Display"), !internal);
    options.emplace_back(FSUI_CSTR("Internal"), internal);
    OpenChoiceDialog(FSUI_CSTR("Shader Chain"), false, std::move(options),
                     [game_settings, serial, section](s32 index, const std::string&, bool) {
                       if (index < 0 || index > 1)
                         return;

                       auto lock = Host::GetSettingsLock();
                       if (GetPostProcessingSettingsInterface(game_settings, serial, section))
                       {
                         s_postprocessing_chain_section = index == 0 ? PostProcessing::Config::DISPLAY_CHAIN_SECTION :
                                                                       PostProcessing::Config::INTERNAL_CHAIN_SECTION;
                         s_postprocessing_stages.clear();
                         s_postprocessing_stages_dirty = true;
                       }
                       CloseChoiceDialog();
                     });
  }

  DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_MAGIC, "Enable Post Processing"),
                    game_settings ?
                      FSUI_CSTR("Use Global Setting uses the entire global chain. Enable to use this game's own chain.") :
                      FSUI_CSTR("If not enabled, the current post processing chain will be ignored."),
                    section, "Enabled", false);

  const bool editing_running_game = System::IsValid() && (!game_settings || System::GetGameSerial() == serial);
  if (MenuButton(FSUI_ICONSTR(ICON_FA_SEARCH, "Reload Shaders"),
                 FSUI_CSTR("Reloads the shaders from disk, applying any changes."),
                 editing_running_game && !s_postprocessing_stages.empty()))
  {
    PopulatePostProcessingChain(bsi, section);
    // ReloadShaders acquires the settings lock itself. Defer until Render releases the settings lock.
    s_postprocessing_reload_serial = serial;
  }

  MenuHeading(FSUI_CSTR("Operations"));

  if (MenuButton(FSUI_ICONSTR(ICON_FA_PLUS, "Add Shader"), FSUI_CSTR("Adds a new shader to the chain.")))
  {
    std::vector<std::pair<std::string, std::string>> shaders = PostProcessing::GetAvailableShaderNames();
    if (shaders.empty())
    {
      ShowToast(std::string(), FSUI_STR("No shaders available."));
    }
    else
    {
      ImGuiFullscreen::ChoiceDialogOptions options;
      options.reserve(shaders.size());
      for (auto& [display_name, name] : shaders)
        options.emplace_back(std::move(display_name), false);

      OpenChoiceDialog(FSUI_ICONSTR(ICON_FA_PLUS, "Add Shader"), false, std::move(options),
                       [game_settings, serial, section, shaders = std::move(shaders)]
                       (s32 index, const std::string& title, bool checked) {
                         if (index < 0 || static_cast<u32>(index) >= shaders.size())
                           return;

                         auto lock = Host::GetSettingsLock();
                         SettingsInterface* bsi = GetPostProcessingSettingsInterface(game_settings, serial, section);
                         if (!bsi)
                         {
                           CloseChoiceDialog();
                           return;
                         }

                         const std::string& shader_name = shaders[index].second;
                         Error error;
                         if (PostProcessing::Config::AddStage(*bsi, section, shader_name, &error))
                         {
                           ShowToast(std::string(), fmt::format(FSUI_FSTR("Shader {} added as stage {}."), title,
                                                                PostProcessing::Config::GetStageCount(*bsi, section)));
                           PopulatePostProcessingChain(bsi, section);
                           SetSettingsChanged(bsi);
                         }
                         else
                         {
                           ShowToast(std::string(),
                                     fmt::format(FSUI_FSTR("Failed to load shader {}: {}"),
                                                 title, error.GetDescription()));
                         }

                         CloseChoiceDialog();
                       });
    }
  }

  if (MenuButton(FSUI_ICONSTR(ICON_FA_TIMES, "Clear Shaders"), FSUI_CSTR("Clears all shaders from the current chain."),
                 !s_postprocessing_stages.empty()))
  {
    OpenConfirmMessageDialog(
      FSUI_ICONSTR(ICON_FA_TIMES, "Clear Shaders"),
      FSUI_CSTR("Are you sure you want to clear the current post-processing chain? All configuration will be lost."),
      [game_settings, serial, section](bool confirmed) {
        if (!confirmed)
          return;

        auto lock = Host::GetSettingsLock();
        SettingsInterface* bsi = GetPostProcessingSettingsInterface(game_settings, serial, section);
        if (!bsi)
          return;

        PostProcessing::Config::ClearStages(*bsi, section);
        PopulatePostProcessingChain(bsi, section);
        SetSettingsChanged(bsi);
        ShowToast(std::string(), FSUI_STR("Post-processing chain cleared."));
      });
  }

  u32 postprocessing_action = POSTPROCESSING_ACTION_NONE;
  u32 postprocessing_action_index = 0;

  SmallString str;
  SmallString tstr;
  ImGui::PushID(section);
  ImGui::PushID(game_settings ? serial.c_str() : "global");
  for (u32 stage_index = 0; stage_index < static_cast<u32>(s_postprocessing_stages.size()); stage_index++)
  {
    PostProcessingStageInfo& si = s_postprocessing_stages[stage_index];

    ImGui::PushID(stage_index);
    str.format(FSUI_FSTR("Stage {}: {}"), stage_index + 1, si.name);
    MenuHeading(str);

    if (MenuButton(FSUI_ICONSTR(ICON_FA_TIMES, "Remove From Chain"), FSUI_CSTR("Removes this shader from the chain.")))
    {
      postprocessing_action = POSTPROCESSING_ACTION_REMOVE;
      postprocessing_action_index = stage_index;
    }

    if (MenuButton(FSUI_ICONSTR(ICON_FA_ARROW_UP, "Move Up"),
                   FSUI_CSTR("Moves this shader higher in the chain, applying it earlier."), (stage_index > 0)))
    {
      postprocessing_action = POSTPROCESSING_ACTION_MOVE_UP;
      postprocessing_action_index = stage_index;
    }

    if (MenuButton(FSUI_ICONSTR(ICON_FA_ARROW_DOWN, "Move Down"),
                   FSUI_CSTR("Moves this shader lower in the chain, applying it later."),
                   (stage_index != (s_postprocessing_stages.size() - 1))))
    {
      postprocessing_action = POSTPROCESSING_ACTION_MOVE_DOWN;
      postprocessing_action_index = stage_index;
    }

    if (MenuButton(FSUI_CSTR("Restore Shader Defaults"), FSUI_CSTR("Resets the settings for this shader."),
                   !si.options.empty()))
    {
      for (PostProcessing::ShaderOption& option : si.options)
      {
        PostProcessing::Config::UnsetStageOption(*bsi, section, stage_index, option);
        option.value = option.default_value;
      }
      SetSettingsChanged(bsi);
    }

    for (PostProcessing::ShaderOption& opt : si.options)
    {
      if (opt.ui_name.empty())
        continue;

      if (opt.type == PostProcessing::ShaderOption::Type::Int && !opt.choice_options.empty())
      {
        tstr.format("{}##{}", opt.ui_name, opt.name);
        const s32 selected = opt.value[0].int_value;
        const char* value = (selected >= 0 && static_cast<size_t>(selected) < opt.choice_options.size()) ?
                              opt.choice_options[selected].c_str() : FSUI_CSTR("Unknown");
        if (MenuButtonWithValue(tstr, opt.tooltip.empty() ? nullptr : opt.tooltip.c_str(), value))
        {
          ImGuiFullscreen::ChoiceDialogOptions options;
          for (size_t i = 0; i < opt.choice_options.size(); i++)
            options.emplace_back(opt.choice_options[i], static_cast<s32>(i) == selected);

          OpenChoiceDialog(
            opt.ui_name.c_str(), false, std::move(options),
            [game_settings, serial, section, stage_index, shader_name = si.name,
             option_name = opt.name](s32 index, const std::string&, bool) {
              if (index < 0)
                return;

              auto lock = Host::GetSettingsLock();
              SettingsInterface* bsi = GetPostProcessingSettingsInterface(game_settings, serial, section);
              if (bsi && !s_postprocessing_stages_dirty && stage_index < s_postprocessing_stages.size())
              {
                PostProcessingStageInfo& stage = s_postprocessing_stages[stage_index];
                if (stage.name == shader_name)
                {
                  const auto it = std::find_if(stage.options.begin(), stage.options.end(),
                                               [&option_name](const auto& option) { return option.name == option_name; });
                  if (it != stage.options.end() && static_cast<size_t>(index) < it->choice_options.size())
                  {
                    it->value[0].int_value = index;
                    PostProcessing::Config::SetStageOption(*bsi, section, stage_index, *it);
                    SetSettingsChanged(bsi);
                  }
                }
              }
              CloseChoiceDialog();
            });
        }
        continue;
      }

      switch (opt.type)
      {
        case PostProcessing::ShaderOption::Type::Bool:
        {
          bool value = (opt.value[0].int_value != 0);
          tstr.format(ICON_FA_COGS "{}##{}", opt.ui_name, opt.name);
          if (ToggleButton(tstr,
                           (opt.default_value[0].int_value != 0) ? FSUI_CSTR("Default: Enabled") :
                                                                   FSUI_CSTR("Default: Disabled"),
                           &value))
          {
            opt.value[0].int_value = (value != 0);
            PostProcessing::Config::SetStageOption(*bsi, section, stage_index, opt);
            SetSettingsChanged(bsi);
          }
        }
        break;

        case PostProcessing::ShaderOption::Type::Float:
        case PostProcessing::ShaderOption::Type::Int:
        {
          const bool is_float = opt.type == PostProcessing::ShaderOption::Type::Float;
          const u32 component_count = std::min<u32>(opt.vector_size, PostProcessing::ShaderOption::MAX_VECTOR_COMPONENTS);
          if (component_count == 0)
            break;

          tstr.format(ICON_FA_RULER_VERTICAL "{}##{}", opt.ui_name, opt.name);
          if (is_float)
          {
            str.format(FSUI_FSTR("Value: {} | Default: {} | Minimum: {} | Maximum: {}"), opt.value[0].float_value,
                       opt.default_value[0].float_value, opt.min_value[0].float_value, opt.max_value[0].float_value);
          }
          else
          {
            str.format(FSUI_FSTR("Value: {} | Default: {} | Minimum: {} | Maximum: {}"), opt.value[0].int_value,
                       opt.default_value[0].int_value, opt.min_value[0].int_value, opt.max_value[0].int_value);
          }
          if (MenuButton(tstr, str))
            ImGui::OpenPopup(tstr);

          ImGui::SetNextWindowSize(LayoutScale(500.0f, 190.0f + (component_count - 1) * 48.0f));
          ImGui::SetNextWindowPos(ImGui::GetIO().DisplaySize * 0.5f, ImGuiCond_Always, ImVec2(0.5f, 0.5f));

          ImGui::PushFont(g_large_font);
          ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, LayoutScale(10.0f));
          ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, LayoutScale(ImGuiFullscreen::LAYOUT_MENU_BUTTON_X_PADDING,
                                                                      ImGuiFullscreen::LAYOUT_MENU_BUTTON_Y_PADDING));
          ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, LayoutScale(20.0f, 20.0f));

          bool is_open = true;
          if (ImGui::BeginPopupModal(tstr, &is_open,
                                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove))
          {
            BeginMenuButtons();

            static constexpr const char* components[] = {"R", "G", "B", "A"};
            const float end = ImGui::GetCurrentWindow()->WorkRect.GetWidth();
            bool changed = false;
            for (u32 i = 0; i < component_count; i++)
            {
              ImGui::PushID(static_cast<int>(i));
              const char* label = component_count == 1 ? "##value" : components[i];
              ImGui::SetNextItemWidth(component_count == 1 ? end : end - LayoutScale(30.0f));
              if (is_float)
              {
                changed |= ImGui::SliderFloat(label, &opt.value[i].float_value, opt.min_value[i].float_value,
                                              opt.max_value[i].float_value);
              }
              else
              {
                changed |= ImGui::SliderInt(label, &opt.value[i].int_value, opt.min_value[i].int_value,
                                            opt.max_value[i].int_value);
              }
              ImGui::PopID();
            }

            if (changed)
            {
              PostProcessing::Config::SetStageOption(*bsi, section, stage_index, opt);
              SetSettingsChanged(bsi);
            }

            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + LayoutScale(10.0f));
            if (MenuButtonWithoutSummary(FSUI_CSTR("OK"), true, LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY, g_large_font,
                                         ImVec2(0.5f, 0.0f)))
            {
              ImGui::CloseCurrentPopup();
            }
            EndMenuButtons();

            ImGui::EndPopup();
          }

          ImGui::PopStyleVar(3);
          ImGui::PopFont();
        }
        break;

        default:
          break;
      }
    }

    ImGui::PopID();
  }
  ImGui::PopID();
  ImGui::PopID();

  switch (postprocessing_action)
  {
    case POSTPROCESSING_ACTION_REMOVE:
    {
      const PostProcessingStageInfo& si = s_postprocessing_stages[postprocessing_action_index];
      ShowToast(std::string(),
                fmt::format(FSUI_FSTR("Removed stage {} ({})."), postprocessing_action_index + 1, si.name));
      PostProcessing::Config::RemoveStage(*bsi, section, postprocessing_action_index);
      PopulatePostProcessingChain(bsi, section);
      SetSettingsChanged(bsi);
    }
    break;
    case POSTPROCESSING_ACTION_MOVE_UP:
    {
      PostProcessing::Config::MoveStageUp(*bsi, section, postprocessing_action_index);
      PopulatePostProcessingChain(bsi, section);
      SetSettingsChanged(bsi);
    }
    break;
    case POSTPROCESSING_ACTION_MOVE_DOWN:
    {
      PostProcessing::Config::MoveStageDown(*bsi, section, postprocessing_action_index);
      PopulatePostProcessingChain(bsi, section);
      SetSettingsChanged(bsi);
    }
    break;
    default:
      break;
  }

  EndMenuButtons();
}

void FullscreenUI::DrawAudioSettingsPage()
{
  SettingsInterface* bsi = GetEditingSettingsInterface();

  BeginMenuButtons();

  MenuHeading(IsEditingGameSettings(bsi) ? FSUI_CSTR("Game Audio") : FSUI_CSTR("Audio Control"));

  DrawIntRangeSetting(bsi, FSUI_CSTR("Output Volume"),
                      FSUI_CSTR("Controls the volume of the audio played on the host."), "Audio", "OutputVolume", 100,
                      0, 200, "%d%%");
  DrawIntRangeSetting(bsi, FSUI_CSTR("Fast Forward Volume"),
                      FSUI_CSTR("Controls the volume of the audio played on the host when fast forwarding."), "Audio",
                      "FastForwardVolume", 100, 0, 200, "%d%%");
  DrawIntRangeSetting(
    bsi, FSUI_CSTR("Arcade Gain Adjustment"),
    FSUI_CSTR("Adjusts arcade playback level relative to ArcadeDuck's cabinet-normalized default. 0 dB is the "
              "normal level; use negative or positive trim for quieter or louder playback."),
    "Audio", "ArcadeGainAdjustmentDB", 0, -30, 12, FSUI_CSTR("%d dB"));
  DrawToggleSetting(bsi, FSUI_CSTR("Mute All Sound"),
                    FSUI_CSTR("Prevents the emulator from producing any audible sound."), "Audio", "OutputMuted",
                    false);

  // Only in a set's properties, and only for the sets whose timing it changes. There is no global value.
  const Arcade::Database::GameDefinition* offset_game =
    (IsEditingGameSettings(bsi) && s_game_settings_entry) ? Arcade::Database::GetGame(s_game_settings_entry->serial) :
                                                            nullptr;
  if (offset_game && KonamiSystem573::GameSupportsChartTimingOffset(*offset_game))
  {
    MenuHeading(FSUI_CSTR("System 573 Chart Timing"));
    DrawIntRangeSetting(bsi, FSUI_ICONSTR(ICON_FA_STOPWATCH, "Chart Timing Offset"),
                        FSUI_CSTR("Positive values move the chart later relative to the song, negative values earlier. "
                                  "Applies from the next song. Does not reduce audio latency."),
                        "ArcadeSystem573", "DigitalAudioOffsetMs", 0, -500, 500, FSUI_CSTR("%d ms"));
  }

  if (IsEditingGameSettings(bsi))
  {
    EndMenuButtons();
    return;
  }

  MenuHeading(FSUI_CSTR("Backend Settings"));

  DrawEnumSetting(
    bsi, FSUI_CSTR("Audio Backend"),
    FSUI_CSTR("The audio backend determines how frames produced by the emulator are submitted to the host."), "Audio",
    "Backend", AudioStream::DEFAULT_BACKEND, &AudioStream::ParseBackendName, &AudioStream::GetBackendName,
    &AudioStream::GetBackendDisplayName, AudioBackend::Count);
#ifdef _WIN32
  const TinyString audio_backend_name =
    GetEffectiveTinyStringSetting(bsi, "Audio", "Backend", AudioStream::GetBackendName(AudioStream::DEFAULT_BACKEND));
  const AudioBackend audio_backend =
    AudioStream::ParseBackendName(audio_backend_name.c_str()).value_or(AudioStream::DEFAULT_BACKEND);
  if (audio_backend == AudioBackend::Cubeb)
  {
    DrawToggleSetting(
      bsi, FSUI_CSTR("WASAPI RAW Output"),
      FSUI_CSTR("Bypasses optional Windows audio signal processing when Cubeb is using WASAPI. RAW remains shared "
                "mode; it does not enable exclusive output or change ArcadeDuck's Low Latency target."),
      "Audio", "WasapiRawOutput", AudioStreamParameters::DEFAULT_WASAPI_RAW_OUTPUT);
  }
  else if (audio_backend == AudioBackend::ASIO)
  {
    DrawIntRangeSetting(
      bsi, FSUI_CSTR("ASIO Buffer Size"),
      FSUI_CSTR("Sets the ASIO buffer size in frames, adjusted to a size the driver accepts. Zero uses the driver's "
                "preferred size."),
      "Audio", "ASIOBufferFrames", AudioStreamParameters::DEFAULT_ASIO_BUFFER_FRAMES, 0, 4096,
      FSUI_CSTR("%d frames"));
  }
#endif
  DrawEnumSetting(bsi, FSUI_CSTR("Expansion Mode"),
                  FSUI_CSTR("Determines how audio is expanded from stereo to surround for supported games."), "Audio",
                  "ExpansionMode", AudioStreamParameters::DEFAULT_EXPANSION_MODE, &AudioStream::ParseExpansionMode,
                  &AudioStream::GetExpansionModeName, &AudioStream::GetExpansionModeDisplayName,
                  AudioExpansionMode::Count);
  DrawEnumSetting(bsi, FSUI_CSTR("Stretch Mode"),
                  FSUI_CSTR("Determines quality of audio when not running at 100% speed."), "Audio", "StretchMode",
                  AudioStreamParameters::DEFAULT_STRETCH_MODE, &AudioStream::ParseStretchMode,
                  &AudioStream::GetStretchModeName, &AudioStream::GetStretchModeDisplayName, AudioStretchMode::Count);
  DrawIntRangeSetting(bsi, FSUI_CSTR("Buffer Size"),
                      FSUI_CSTR("Determines the amount of audio buffered before being pulled by the host API."),
                      "Audio", "BufferMS", AudioStreamParameters::DEFAULT_BUFFER_MS, 10, 500, FSUI_CSTR("%d ms"));
  DrawIntRangeSetting(
    bsi, FSUI_CSTR("Low Latency Target"),
    FSUI_CSTR("Sets the requested latency target for Low Latency mode. ArcadeDuck automatically raises the effective "
              "buffer when the audio backend or game requires more headroom."),
    "Audio", "LowLatencyBufferMS", AudioStreamParameters::DEFAULT_LOW_LATENCY_BUFFER_MS, 5, 100, FSUI_CSTR("%d ms"));

  const TinyString stretch_mode_name = GetEffectiveTinyStringSetting(
    bsi, "Audio", "StretchMode", AudioStream::GetStretchModeName(AudioStreamParameters::DEFAULT_STRETCH_MODE));
  const bool low_latency_mode =
    (AudioStream::ParseStretchMode(stretch_mode_name.c_str()).value_or(AudioStreamParameters::DEFAULT_STRETCH_MODE) ==
     AudioStretchMode::LowLatency);
  if (!low_latency_mode)
  {
    if (!GetEffectiveBoolSetting(bsi, "Audio", "OutputLatencyMinimal",
                                 AudioStreamParameters::DEFAULT_OUTPUT_LATENCY_MINIMAL))
    {
      DrawIntRangeSetting(
        bsi, FSUI_CSTR("Output Latency"),
        FSUI_CSTR("Determines how much latency there is between the audio being picked up by the host API, and "
                  "played through speakers."),
        "Audio", "OutputLatencyMS", AudioStreamParameters::DEFAULT_OUTPUT_LATENCY_MS, 1, 500, FSUI_CSTR("%d ms"));
    }
    DrawToggleSetting(bsi, FSUI_CSTR("Minimal Output Latency"),
                      FSUI_CSTR("When enabled, the minimum supported output latency will be used for the host API."),
                      "Audio", "OutputLatencyMinimal", AudioStreamParameters::DEFAULT_OUTPUT_LATENCY_MINIMAL);
  }

  EndMenuButtons();
}

void FullscreenUI::DrawAchievementsSettingsPage()
{

  SettingsInterface* bsi = GetEditingSettingsInterface();

  BeginMenuButtons();

  MenuHeading(FSUI_CSTR("Settings"));
  DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_TROPHY, "Enable Achievements"),
                    FSUI_CSTR("When enabled and logged in, ArcadeDuck will scan for achievements on startup."),
                    "Cheevos", "Enabled", false);

  const bool enabled = bsi->GetBoolValue("Cheevos", "Enabled", false);

  if (DrawToggleSetting(
        bsi, FSUI_ICONSTR(ICON_FA_HARD_HAT, "Hardcore Mode"),
        FSUI_CSTR("\"Challenge\" mode for achievements, including leaderboard tracking. Disables save state, "
                  "cheats, and slowdown functions."),
        "Cheevos", "ChallengeMode", false, enabled))
  {
    if (System::IsValid() && bsi->GetBoolValue("Cheevos", "ChallengeMode", false))
      ShowToast(std::string(), FSUI_STR("Hardcore mode will be enabled on next game restart."));
  }
  DrawToggleSetting(
    bsi, FSUI_ICONSTR(ICON_FA_INBOX, "Achievement Notifications"),
    FSUI_CSTR("Displays popup messages on events such as achievement unlocks and leaderboard submissions."), "Cheevos",
    "Notifications", true, enabled);
  DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_LIST_OL, "Leaderboard Notifications"),
                    FSUI_CSTR("Displays popup messages when starting, submitting, or failing a leaderboard challenge."),
                    "Cheevos", "LeaderboardNotifications", true, enabled);
  DrawToggleSetting(
    bsi, FSUI_ICONSTR(ICON_FA_HEADPHONES, "Sound Effects"),
    FSUI_CSTR("Plays sound effects for events such as achievement unlocks and leaderboard submissions."), "Cheevos",
    "SoundEffects", true, enabled);
  DrawToggleSetting(
    bsi, FSUI_ICONSTR(ICON_FA_MAGIC, "Enable In-Game Overlays"),
    FSUI_CSTR("Shows icons in the lower-right corner of the screen when a challenge/primed achievement is active."),
    "Cheevos", "Overlays", true, enabled);
  DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_USER_FRIENDS, "Encore Mode"),
                    FSUI_CSTR("When enabled, each session will behave as if no achievements have been unlocked."),
                    "Cheevos", "EncoreMode", false, enabled);
  DrawToggleSetting(bsi, FSUI_ICONSTR(ICON_FA_STETHOSCOPE, "Spectator Mode"),
                    FSUI_CSTR("When enabled, ArcadeDuck will assume all achievements are locked and not send any "
                              "unlock notifications to the server."),
                    "Cheevos", "SpectatorMode", false, enabled);
  DrawToggleSetting(
    bsi, FSUI_ICONSTR(ICON_FA_MEDAL, "Test Unofficial Achievements"),
    FSUI_CSTR("When enabled, ArcadeDuck will list achievements from unofficial sets. These achievements are not "
              "tracked by RetroAchievements."),
    "Cheevos", "UnofficialTestMode", false, enabled);

  if (!IsEditingGameSettings(bsi))
  {
    MenuHeading(FSUI_CSTR("Account"));
    if (bsi->ContainsValue("Cheevos", "Token"))
    {
      ImGui::PushStyleColor(ImGuiCol_TextDisabled, ImGui::GetStyle().Colors[ImGuiCol_Text]);
      ActiveButton(SmallString::from_format(fmt::runtime(FSUI_ICONSTR(ICON_FA_USER, "Username: {}")),
                                            bsi->GetTinyStringValue("Cheevos", "Username")),
                   false, false, ImGuiFullscreen::LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY);

      TinyString ts_string;
      ts_string.format(
        FSUI_FSTR("{:%Y-%m-%d %H:%M:%S}"),
        GetLocalTime(static_cast<time_t>(
          StringUtil::FromChars<u64>(bsi->GetTinyStringValue("Cheevos", "LoginTimestamp", "0")).value_or(0))));
      ActiveButton(
        SmallString::from_format(fmt::runtime(FSUI_ICONSTR(ICON_FA_CLOCK, "Login token generated on {}")), ts_string),
        false, false, ImGuiFullscreen::LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY);
      ImGui::PopStyleColor();

      if (MenuButton(FSUI_ICONSTR(ICON_FA_KEY, "Logout"), FSUI_CSTR("Logs out of RetroAchievements.")))
      {
        Host::RunOnCPUThread([]() { Achievements::Logout(); });
      }
    }
    else
    {
      ActiveButton(FSUI_ICONSTR(ICON_FA_USER, "Not Logged In"), false, false,
                   ImGuiFullscreen::LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY);

      if (MenuButton(FSUI_ICONSTR(ICON_FA_KEY, "Login"), FSUI_CSTR("Logs in to RetroAchievements.")))
        Host::OnAchievementsLoginRequested(Achievements::LoginRequestReason::UserInitiated);
    }

    MenuHeading(FSUI_CSTR("Current Game"));
    if (Achievements::HasActiveGame())
    {
      const auto lock = Achievements::GetLock();

      ImGui::PushStyleColor(ImGuiCol_TextDisabled, ImGui::GetStyle().Colors[ImGuiCol_Text]);
      ActiveButton(SmallString::from_format(fmt::runtime(FSUI_ICONSTR(ICON_FA_BOOKMARK, "Game: {} ({})")),
                                            Achievements::GetGameID(), Achievements::GetGameTitle()),
                   false, false, LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY);

      const std::string& rich_presence_string = Achievements::GetRichPresenceString();
      if (!rich_presence_string.empty())
      {
        ActiveButton(SmallString::from_format(ICON_FA_MAP "{}", rich_presence_string), false, false,
                     LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY);
      }
      else
      {
        ActiveButton(FSUI_ICONSTR(ICON_FA_MAP, "Rich presence inactive or unsupported."), false, false,
                     LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY);
      }

      ImGui::PopStyleColor();
    }
    else
    {
      ActiveButton(FSUI_ICONSTR(ICON_FA_BAN, "Game not loaded or no RetroAchievements available."), false, false,
                   LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY);
    }
  }

  EndMenuButtons();
}

void FullscreenUI::DrawAdvancedSettingsPage()
{
  SettingsInterface* bsi = GetEditingSettingsInterface();

  BeginMenuButtons();

  MenuHeading(FSUI_CSTR("System Settings"));
  DrawModifiedGameFilesSetting(bsi);

  // Game properties only carry the modified game files override.
  if (IsEditingGameSettings(bsi))
  {
    EndMenuButtons();
    return;
  }

  MenuHeading(FSUI_CSTR("Logging Settings"));
  DrawEnumSetting(
    bsi, FSUI_CSTR("Log Level"),
    FSUI_CSTR("Sets normal log verbosity. Developer, Debug, and Trace output require Detailed Debug Logging."),
    "Logging", "LogLevel", Settings::DEFAULT_LOG_LEVEL, &Settings::ParseLogLevelName, &Settings::GetLogLevelName,
    &Settings::GetLogLevelDisplayName, LOGLEVEL_COUNT);
  DrawToggleSetting(
    bsi, FSUI_CSTR("Enable Detailed Debug Logging"),
    FSUI_CSTR("Enables developer-level diagnostic logging for troubleshooting. This can substantially increase log volume."),
    "Logging", "EnableDebugLogging", false);
  DrawToggleSetting(bsi, FSUI_CSTR("Log To System Console"), FSUI_CSTR("Logs messages to the console window."),
                    FSUI_CSTR("Logging"), "LogToConsole", Settings::DEFAULT_LOG_TO_CONSOLE);
  DrawToggleSetting(bsi, FSUI_CSTR("Log To Debug Console"),
                    FSUI_CSTR("Logs messages to the debug console where supported."), "Logging", "LogToDebug", false);
  DrawToggleSetting(bsi, FSUI_CSTR("Log To File"), FSUI_CSTR("Logs messages to the ArcadeDuck log file."),
                    "Logging", "LogToFile", false);

  MenuHeading(FSUI_CSTR("Debugging Settings"));

  DrawToggleSetting(bsi, FSUI_CSTR("Use Debug GPU Device"),
                    FSUI_CSTR("Enable debugging when supported by the host's renderer API. Only for developer use."),
                    "GPU", "UseDebugDevice", false);

#ifdef _WIN32
  DrawToggleSetting(bsi, FSUI_CSTR("Increase Timer Resolution"),
                    FSUI_CSTR("Enables more precise frame pacing at the cost of battery life."), "Main",
                    "IncreaseTimerResolution", true);
#endif

  MenuHeading(FSUI_CSTR("Display Settings"));
  DrawToggleSetting(bsi, FSUI_CSTR("Show Status Indicators"),
                    FSUI_CSTR("Shows persistent icons when turbo is active or when paused."), "Display",
                    "ShowStatusIndicators", true);
  DrawToggleSetting(bsi, FSUI_CSTR("Show Enhancement Settings"),
                    FSUI_CSTR("Shows enhancement settings in the bottom-right corner of the screen."), "Display",
                    "ShowEnhancements", false);
  DrawEnumSetting(bsi, FSUI_CSTR("Wireframe Rendering"),
                  FSUI_CSTR("Overlays or replaces normal triangle drawing with a wireframe/line view."), "GPU",
                  "WireframeMode", GPUWireframeMode::Disabled, &Settings::ParseGPUWireframeMode,
                  &Settings::GetGPUWireframeModeName, &Settings::GetGPUWireframeModeDisplayName,
                  GPUWireframeMode::Count);

  MenuHeading(FSUI_CSTR("CPU Emulation"));


  DrawToggleSetting(bsi, FSUI_CSTR("Enable Recompiler Memory Exceptions"),
                    FSUI_CSTR("Enables alignment and bus exceptions. Not needed for any known games."), "CPU",
                    "RecompilerMemoryExceptions", false);
  DrawToggleSetting(
    bsi, FSUI_CSTR("Enable Recompiler Block Linking"),
    FSUI_CSTR("Performance enhancement - jumps directly between blocks instead of returning to the dispatcher."), "CPU",
    "RecompilerBlockLinking", true);
  DrawEnumSetting(bsi, FSUI_CSTR("Recompiler Fast Memory Access"),
                  FSUI_CSTR("Avoids calls to C++ code, significantly speeding up the recompiler."), "CPU",
                  "FastmemMode", Settings::DEFAULT_CPU_FASTMEM_MODE, &Settings::ParseCPUFastmemMode,
                  &Settings::GetCPUFastmemModeName, &Settings::GetCPUFastmemModeDisplayName, CPUFastmemMode::Count);

  EndMenuButtons();
}

void FullscreenUI::SetModifiedGameFilesValue(bool game_settings, const std::string& serial, std::optional<bool> value)
{
  auto lock = Host::GetSettingsLock();
  if (s_current_main_window != MainWindowType::Settings ||
      (game_settings &&
       (!s_game_settings_entry || !s_game_settings_interface || s_game_settings_entry->serial != serial)) ||
      (!game_settings && s_game_settings_interface))
  {
    return;
  }

  SettingsInterface* bsi = GetEditingSettingsInterface(game_settings);
  if (value.has_value())
    bsi->SetBoolValue("ArcadeMachine", "AllowModifiedGameFiles", value.value());
  else
    bsi->DeleteValue("ArcadeMachine", "AllowModifiedGameFiles");

  SetSettingsChanged(bsi);
}

void FullscreenUI::ConfirmAllowModifiedGameFiles(bool game_settings, std::string serial)
{
  std::string message = fmt::format(
    "{}\n\n{}\n\n{}",
    FSUI_STR("Enabling this option allows ArcadeDuck to run modified ROM and CHD files that do not match the original "
             "game data."),
    FSUI_STR("Modified game files may cause unexpected behavior, crashes, or other compatibility issues."),
    FSUI_STR("Bug reports involving modified game files will not be accepted. All reported issues must be reproducible "
             "using original, unmodified game files with this option disabled."));

  // Cancel is listed first so that it has focus when the warning opens.
  ImGuiFullscreen::OpenMessageDialog(
    FSUI_STR("Unsupported Game Files"), std::move(message),
    [game_settings, serial = std::move(serial)](s32 index) {
      if (index == 1)
        SetModifiedGameFilesValue(game_settings, serial, true);
    },
    FSUI_STR("Cancel"), FSUI_STR("I Understand, Enable Anyway"), std::string());
  // Only the buttons close this warning. Escape is left to the user's own bindings.
  ImGuiFullscreen::HideMessageDialogCancelHint();
}

void FullscreenUI::DrawModifiedGameFilesSetting(SettingsInterface* bsi)
{
  const bool game_settings = IsEditingGameSettings(bsi);
  const std::string serial =
    (game_settings && s_game_settings_entry) ? s_game_settings_entry->serial : std::string();
  const std::optional<bool> value = bsi->GetOptionalBoolValue("ArcadeMachine", "AllowModifiedGameFiles", std::nullopt);
  const char* value_text = value.has_value() ?
                             (value.value() ? FSUI_CSTR("Enabled") : FSUI_CSTR("Disabled")) :
                             (game_settings ? FSUI_CSTR("Use Global Setting") : FSUI_CSTR("Disabled"));

  if (!MenuButtonWithValue(
        FSUI_CSTR("Allow Modified Game Files"),
        FSUI_CSTR("Allows arcade games to run ROM and CHD files whose checksums do not match the original game data. "
                  "Modified game files are not supported."),
        value_text))
  {
    return;
  }

  // A global setting has two states, so it toggles without a list.
  if (!game_settings)
  {
    if (value.value_or(false))
    {
      // The page is drawn with the settings lock held.
      bsi->SetBoolValue("ArcadeMachine", "AllowModifiedGameFiles", false);
      SetSettingsChanged(bsi);
    }
    else
    {
      ConfirmAllowModifiedGameFiles(false, serial);
    }

    return;
  }

  ImGuiFullscreen::ChoiceDialogOptions options;
  options.emplace_back(FSUI_STR("Use Global Setting"), !value.has_value());
  options.emplace_back(FSUI_STR("Disabled"), value.has_value() && !value.value());
  options.emplace_back(FSUI_STR("Enabled"), value.value_or(false));
  OpenChoiceDialog(FSUI_CSTR("Allow Modified Game Files"), false, std::move(options),
                   [serial, value](s32 index, const std::string& title, bool checked) {
                     if (index == 0)
                       SetModifiedGameFilesValue(true, serial, std::nullopt);
                     else if (index == 1)
                       SetModifiedGameFilesValue(true, serial, false);
                     else if (index == 2 && !value.value_or(false))
                       ConfirmAllowModifiedGameFiles(true, serial);

                     // Closing destroys this callback, so it comes last.
                     CloseChoiceDialog();
                   });
}

void FullscreenUI::DrawPauseMenu()
{
  SmallString buffer;

  ImDrawList* dl = ImGui::GetBackgroundDrawList();
  const ImVec2 display_size(ImGui::GetIO().DisplaySize);
  const ImU32 text_color = ImGui::GetColorU32(UIBackgroundTextColor) | IM_COL32_A_MASK;
  dl->AddRectFilled(ImVec2(0.0f, 0.0f), display_size,
                    (ImGui::GetColorU32(UIBackgroundColor) & ~IM_COL32_A_MASK) | (200 << IM_COL32_A_SHIFT));

  // title info
  {
    const std::string& title = System::GetGameTitle();
    const std::string& serial = System::GetGameSerial();

    if (!serial.empty())
      buffer.format("{} - ", serial);
    buffer.append(Path::GetFileName(System::GetDiscPath()));

    const float image_width = 60.0f;
    const float image_height = 60.0f;

    const ImVec2 title_size(
      g_large_font->CalcTextSizeA(g_large_font->FontSize, std::numeric_limits<float>::max(), -1.0f, title.c_str()));
    const ImVec2 subtitle_size(
      g_medium_font->CalcTextSizeA(g_medium_font->FontSize, std::numeric_limits<float>::max(), -1.0f, buffer.c_str()));

    ImVec2 title_pos(display_size.x - LayoutScale(10.0f + image_width + 20.0f) - title_size.x,
                     display_size.y - LayoutScale(LAYOUT_FOOTER_HEIGHT) - LayoutScale(10.0f + image_height));
    ImVec2 subtitle_pos(display_size.x - LayoutScale(10.0f + image_width + 20.0f) - subtitle_size.x,
                        title_pos.y + g_large_font->FontSize + LayoutScale(4.0f));

    float rp_height = 0.0f;
    {
      const auto lock = Achievements::GetLock();
      const std::string& rp = Achievements::IsActive() ? Achievements::GetRichPresenceString() : std::string();

      if (!rp.empty())
      {
        const float wrap_width = LayoutScale(350.0f);
        const ImVec2 rp_size = g_medium_font->CalcTextSizeA(g_medium_font->FontSize, std::numeric_limits<float>::max(),
                                                            wrap_width, rp.data(), rp.data() + rp.length());

        // Add a small extra gap if any Rich Presence is displayed
        rp_height = rp_size.y - g_medium_font->FontSize + LayoutScale(2.0f);

        const ImVec2 rp_pos(display_size.x - LayoutScale(20.0f + 50.0f + 20.0f) - rp_size.x,
                            subtitle_pos.y + g_medium_font->FontSize + LayoutScale(4.0f) - rp_height);

        title_pos.y -= rp_height;
        subtitle_pos.y -= rp_height;

        DrawShadowedText(dl, g_medium_font, rp_pos, text_color, rp.data(), rp.data() + rp.length(), wrap_width);
      }
    }

    DrawShadowedText(dl, g_large_font, title_pos, text_color, title.c_str());
    DrawShadowedText(dl, g_medium_font, subtitle_pos, text_color, buffer.c_str());

    GPUTexture* const cover = GetCoverForCurrentGame();
    const ImVec2 image_min(display_size.x - LayoutScale(10.0f + image_width),
                           display_size.y - LayoutScale(LAYOUT_FOOTER_HEIGHT) - LayoutScale(10.0f + image_height) -
                             rp_height);
    const ImVec2 image_max(image_min.x + LayoutScale(image_width), image_min.y + LayoutScale(image_height) + rp_height);
    const ImRect image_rect(CenterImage(ImRect(image_min, image_max), ImVec2(static_cast<float>(cover->GetWidth()),
                                                                             static_cast<float>(cover->GetHeight()))));
    dl->AddImage(cover, image_rect.Min, image_rect.Max);
  }

  // current time / play time
  {
    buffer.format("{:%X}", GetLocalTime(std::time(nullptr)));

    const ImVec2 time_size(g_large_font->CalcTextSizeA(g_large_font->FontSize, std::numeric_limits<float>::max(), -1.0f,
                                                       buffer.c_str(), buffer.end_ptr()));
    const ImVec2 time_pos(display_size.x - LayoutScale(10.0f) - time_size.x, LayoutScale(10.0f));
    DrawShadowedText(dl, g_large_font, time_pos, text_color, buffer.c_str(), buffer.end_ptr());

    const std::string& serial = System::GetGameSerial();
    if (!serial.empty())
    {
      const std::time_t cached_played_time = GameList::GetCachedPlayedTimeForSerial(serial);
      const std::time_t session_time = static_cast<std::time_t>(System::GetSessionPlayedTime());

      buffer.format(FSUI_FSTR("Session: {}"), GameList::FormatTimespan(session_time, true));
      const ImVec2 session_size(g_medium_font->CalcTextSizeA(g_medium_font->FontSize, std::numeric_limits<float>::max(),
                                                             -1.0f, buffer.c_str(), buffer.end_ptr()));
      const ImVec2 session_pos(display_size.x - LayoutScale(10.0f) - session_size.x,
                               time_pos.y + g_large_font->FontSize + LayoutScale(4.0f));
      DrawShadowedText(dl, g_medium_font, session_pos, text_color, buffer.c_str(), buffer.end_ptr());

      buffer.format(FSUI_FSTR("All Time: {}"), GameList::FormatTimespan(cached_played_time + session_time, true));
      const ImVec2 total_size(g_medium_font->CalcTextSizeA(g_medium_font->FontSize, std::numeric_limits<float>::max(),
                                                           -1.0f, buffer.c_str(), buffer.end_ptr()));
      const ImVec2 total_pos(display_size.x - LayoutScale(10.0f) - total_size.x,
                             session_pos.y + g_medium_font->FontSize + LayoutScale(4.0f));
      DrawShadowedText(dl, g_medium_font, total_pos, text_color, buffer.c_str(), buffer.end_ptr());
    }
  }

  const ImVec2 window_size(LayoutScale(500.0f, LAYOUT_SCREEN_HEIGHT));
  const ImVec2 window_pos(0.0f, display_size.y - LayoutScale(LAYOUT_FOOTER_HEIGHT) - window_size.y);

  if (BeginFullscreenWindow(window_pos, window_size, "pause_menu", ImVec4(0.0f, 0.0f, 0.0f, 0.0f), 0.0f,
                            ImVec2(10.0f, 10.0f), ImGuiWindowFlags_NoBackground))
  {
    static constexpr u32 submenu_item_count[] = {
      10, // None
      5, // Exit
      3,  // Achievements
    };

    ResetFocusHere();
    BeginMenuButtons(submenu_item_count[static_cast<u32>(s_current_pause_submenu)], 1.0f,
                     ImGuiFullscreen::LAYOUT_MENU_BUTTON_X_PADDING, ImGuiFullscreen::LAYOUT_MENU_BUTTON_Y_PADDING,
                     ImGuiFullscreen::LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY);

    switch (s_current_pause_submenu)
    {
      case PauseSubMenu::None:
      {
        // NOTE: Menu close must come first, because otherwise VM destruction options will race.
        const bool has_game = System::IsValid() && !System::GetGameSerial().empty();

        if (DefaultActiveButton(FSUI_ICONSTR(ICON_FA_PLAY, "Resume Arcade Set"), false) || WantsToCloseMenu())
          ClosePauseMenu();

        if (ActiveButton(FSUI_ICONSTR(ICON_FA_FAST_FORWARD, "Toggle Fast Forward"), false))
        {
          ClosePauseMenu();
          DoToggleFastForward();
        }

        if (ActiveButton(FSUI_ICONSTR(ICON_FA_UNDO, "Load State"), false, has_game))
        {
          if (OpenSaveStateSelector(true))
            s_current_main_window = MainWindowType::None;
        }

        if (ActiveButton(FSUI_ICONSTR(ICON_FA_DOWNLOAD, "Save State"), false, has_game))
        {
          if (OpenSaveStateSelector(false))
            s_current_main_window = MainWindowType::None;
        }
        if (ActiveButton(FSUI_ICONSTR(ICON_FA_FROWN_OPEN, "Cheat List"), false,
                         has_game && !Achievements::IsHardcoreModeActive()))
        {
          DoCheatsMenu();
        }

        if (ActiveButton(FSUI_ICONSTR(ICON_FA_WRENCH, "Set Properties"), false, has_game))
        {
          SwitchToGameSettings();
        }

        if (ActiveButton(FSUI_ICONSTR(ICON_FA_TROPHY, "Achievements"), false,
                         Achievements::HasAchievementsOrLeaderboards()))
        {
          // skip second menu and go straight to cheevos if there's no lbs
          if (!Achievements::HasLeaderboards())
            OpenAchievementsWindow();
          else
            OpenPauseSubMenu(PauseSubMenu::Achievements);
        }

        if (ActiveButton(FSUI_ICONSTR(ICON_FA_CAMERA, "Save Screenshot"), false))
        {
          System::SaveScreenshot();
          ClosePauseMenu();
        }

        if (ActiveButton(FSUI_ICONSTR(ICON_FA_VIDEO, "Toggle Media Capture"), false, has_game))
        {
          ClosePauseMenu();
          Host::RunOnCPUThread([]() {
            if (!System::IsValid())
              return;

            if (System::GetMediaCapture())
              System::StopMediaCapture();
            else
              System::StartMediaCapture();
          });
        }

        if (ActiveButton(FSUI_ICONSTR(ICON_FA_POWER_OFF, "Power Off Arcade Set"), false))
        {
          // skip submenu when we can't save anyway
          if (!has_game)
            RequestShutdown(false);
          else
            OpenPauseSubMenu(PauseSubMenu::Exit);
        }
      }
      break;

      case PauseSubMenu::Exit:
      {
        if (ActiveButton(FSUI_ICONSTR(ICON_FA_BACKWARD, "Back To Pause Menu"), false) || WantsToCloseMenu())
          OpenPauseSubMenu(PauseSubMenu::None);

        if (ActiveButton(FSUI_ICONSTR(ICON_FA_SYNC, "Reset Arcade Set"), false))
        {
          ClosePauseMenu();
          RequestReset();
        }

        if (ActiveButton(FSUI_ICONSTR(ICON_FA_SAVE, "Power Off And Save State"), false))
          RequestShutdown(true);

        if (DefaultActiveButton(FSUI_ICONSTR(ICON_FA_POWER_OFF, "Power Off Without Saving"), false))
          RequestShutdown(false);

        if (ActiveButton(FSUI_ICONSTR(ICON_FA_POWER_OFF, "Exit ArcadeDuck"), false))
          DoRequestExit();
      }
      break;

      case PauseSubMenu::Achievements:
      {
        if (ActiveButton(FSUI_ICONSTR(ICON_FA_BACKWARD, "Back To Pause Menu"), false) || WantsToCloseMenu())
          OpenPauseSubMenu(PauseSubMenu::None);

        if (DefaultActiveButton(FSUI_ICONSTR(ICON_FA_TROPHY, "Achievements"), false))
          OpenAchievementsWindow();

        if (ActiveButton(FSUI_ICONSTR(ICON_FA_STOPWATCH, "Leaderboards"), false))
          OpenLeaderboardsWindow();
      }
      break;
    }

    EndMenuButtons();
    if (s_current_pause_submenu == PauseSubMenu::None)
      ImGui::NavMoveRequestTryWrapping(ImGui::GetCurrentWindow(), ImGuiNavMoveFlags_LoopY);

    EndFullscreenWindow();
  }

  Achievements::DrawPauseMenuOverlays();

  if (IsGamepadInputSource())
  {
    SetFullscreenFooterText(std::array{std::make_pair(ICON_PF_XBOX_DPAD_UP_DOWN, FSUI_VSTR("Change Selection")),
                                       std::make_pair(ICON_PF_BUTTON_A, FSUI_VSTR("Select")),
                                       std::make_pair(ICON_PF_BUTTON_B, FSUI_VSTR("Return To Game"))});
  }
  else
  {
    SetFullscreenFooterText(std::array{
      std::make_pair(ICON_PF_ARROW_UP ICON_PF_ARROW_DOWN, FSUI_VSTR("Change Selection")),
      std::make_pair(ICON_PF_ENTER, FSUI_VSTR("Select")), std::make_pair(ICON_PF_ESC, FSUI_VSTR("Return To Game"))});
  }
}

void FullscreenUI::InitializePlaceholderSaveStateListEntry(SaveStateListEntry* li, const std::string& serial, s32 slot,
                                                           bool global)
{
  li->title = (global || slot > 0) ? fmt::format(global ? FSUI_FSTR("Global Slot {0}##global_slot_{0}") :
                                                          FSUI_FSTR("Game Slot {0}##game_slot_{0}"),
                                                 slot) :
                                     FSUI_STR("Quick Save");
  li->summary = FSUI_STR("No save present in this slot.");
  li->path = {};
  li->timestamp = 0;
  li->slot = slot;
  li->preview_texture = {};
  li->global = global;
}

bool FullscreenUI::InitializeSaveStateListEntryFromSerial(SaveStateListEntry* li, const std::string& serial, s32 slot,
                                                          bool global)
{
  const std::string path =
    (global ? System::GetGlobalSaveStateFileName(slot) : System::GetGameSaveStateFileName(serial, slot));
  if (!InitializeSaveStateListEntryFromPath(li, path.c_str(), slot, global))
  {
    InitializePlaceholderSaveStateListEntry(li, serial, slot, global);
    return false;
  }

  return true;
}

bool FullscreenUI::InitializeSaveStateListEntryFromPath(SaveStateListEntry* li, std::string path, s32 slot, bool global)
{
  std::optional<ExtendedSaveStateInfo> ssi(System::GetExtendedSaveStateInfo(path.c_str()));
  if (!ssi.has_value())
    return false;

  if (global)
  {
    li->title = fmt::format(FSUI_FSTR("Global Slot {0} - {1}##global_slot_{0}"), slot, ssi->serial);
  }
  else
  {
    li->title = (slot > 0) ? fmt::format(FSUI_FSTR("Game Slot {0}##game_slot_{0}"), slot) : FSUI_STR("Game Quick Save");
  }

  li->summary = fmt::format(FSUI_FSTR("Saved {:%c}"), GetLocalTime(ssi->timestamp));
  li->timestamp = ssi->timestamp;
  li->slot = slot;
  li->path = std::move(path);
  li->global = global;
  if (ssi->screenshot.IsValid())
    li->preview_texture = CreateTextureFromImage(ssi->screenshot);

  return true;
}

void FullscreenUI::ClearSaveStateEntryList()
{
  for (SaveStateListEntry& entry : s_save_state_selector_slots)
  {
    if (entry.preview_texture)
      g_gpu_device->RecycleTexture(std::move(entry.preview_texture));
  }
  s_save_state_selector_slots.clear();
}

u32 FullscreenUI::PopulateSaveStateListEntries(const std::string& title, const std::string& serial)
{
  ClearSaveStateEntryList();

  if (s_save_state_selector_loading)
  {
    std::optional<ExtendedSaveStateInfo> ssi = System::GetUndoSaveStateInfo();
    if (ssi)
    {
      SaveStateListEntry li;
      li.title = FSUI_STR("Undo Load State");
      li.summary = FSUI_STR("Restores the state of the system prior to the last state loaded.");
      if (ssi->screenshot.IsValid())
        li.preview_texture = CreateTextureFromImage(ssi->screenshot);
      s_save_state_selector_slots.push_back(std::move(li));
    }
  }

  if (!serial.empty() && Arcade::Database::GetGame(serial))
  {
    PopulateArcadeSaveStateListEntries(serial);
    return static_cast<u32>(s_save_state_selector_slots.size());
  }

  if (!serial.empty())
  {
    for (s32 i = 1; i <= System::PER_GAME_SAVE_STATE_SLOTS; i++)
    {
      SaveStateListEntry li;
      if (InitializeSaveStateListEntryFromSerial(&li, serial, i, false) || !s_save_state_selector_loading)
        s_save_state_selector_slots.push_back(std::move(li));
    }
  }

  for (s32 i = 1; i <= System::GLOBAL_SAVE_STATE_SLOTS; i++)
  {
    SaveStateListEntry li;
    if (InitializeSaveStateListEntryFromSerial(&li, serial, i, true) || !s_save_state_selector_loading)
      s_save_state_selector_slots.push_back(std::move(li));
  }

  return static_cast<u32>(s_save_state_selector_slots.size());
}

void FullscreenUI::PopulateArcadeSaveStateListEntries(const std::string& serial)
{
  // Arcade saves are identified by their metadata; there are no global slots.
  if (!s_save_state_selector_loading)
  {
    SaveStateListEntry li;
    li.title = FSUI_STR("Save As...");
    li.summary = FSUI_STR("Creates an independent named save that does not use a slot.");
    li.timestamp = 0;
    li.slot = SAVE_AS_ENTRY_SLOT;
    li.global = false;
    s_save_state_selector_slots.push_back(std::move(li));

    for (s32 i = 1; i <= System::PER_GAME_SAVE_STATE_SLOTS; i++)
    {
      SaveStateListEntry slot_li;
      InitializeSaveStateListEntryFromSerial(&slot_li, serial, i, false);
      s_save_state_selector_slots.push_back(std::move(slot_li));
    }

    return;
  }

  for (Arcade::SaveState::Entry& entry : Arcade::SaveState::FindSaves(serial))
  {
    SaveStateListEntry li;
    if (!InitializeSaveStateListEntryFromPath(&li, entry.path, entry.metadata.slot, false))
      continue;

    if (entry.metadata.slot == Arcade::SaveState::SLOT_NONE)
    {
      li.title = fmt::format("{}##named_{}",
                             entry.metadata.label.empty() ? Path::GetFileTitle(entry.path) :
                                                            std::string_view(entry.metadata.label),
                             Path::GetFileName(entry.path));
    }
    else if (entry.duplicate_slot)
    {
      li.duplicate = true;
      li.title = fmt::format(FSUI_FSTR("{0} (duplicate) - {1}##dup_{1}"), ImGuiFullscreen::RemoveHash(li.title),
                             Path::GetFileName(entry.path));
      li.summary = FSUI_STR("More than one save claims this slot. Convert one to a named save or delete it.");
    }

    s_save_state_selector_slots.push_back(std::move(li));
  }
}

void FullscreenUI::DoSaveNamedState()
{
  OpenInputStringDialog(FSUI_ICONSTR(ICON_FA_SAVE, "Save As"), FSUI_STR("Enter a name for this save."), std::string(),
                        FSUI_ICONSTR(ICON_FA_SAVE, "Save"), [](std::string label) {
                          if (label.empty())
                            return;

                          Host::RunOnCPUThread([label = std::move(label)]() {
                            Error error;
                            if (!System::SaveNamedStateWhenReady(label, &error))
                            {
                              ShowToast(std::string(), fmt::format(TRANSLATE_FS("System", "Failed to save state: {}"),
                                                                   error.GetDescription()));
                            }
                          });
                        });
}

bool FullscreenUI::OpenLoadStateSelectorForGame(const GameList::Entry* entry)
{
  if (!ArcadeGameSupportsSaveStates(GetArcadeGameForEntry(entry)))
  {
    ShowToast({}, System::GetSaveStateUnsupportedMessage());
    return false;
  }

  s_save_state_selector_loading = true;
  if (PopulateSaveStateListEntries(entry->title, entry->serial) > 0)
  {
    s_save_state_selector_open = true;
    s_save_state_selector_resuming = false;
    s_save_state_selector_game_path = entry->path;
    s_save_state_selector_game_id = entry->serial;
    return true;
  }

  ShowToast({}, FSUI_STR("No save states found."), 5.0f);
  return false;
}

bool FullscreenUI::OpenSaveStateSelector(bool is_loading)
{
  if (!System::SupportsSaveStates())
  {
    ShowToast({}, System::GetSaveStateUnsupportedMessage());
    return false;
  }

  s_save_state_selector_game_path = {};
  s_save_state_selector_game_id = {};
  s_save_state_selector_loading = is_loading;
  s_save_state_selector_resuming = false;
  if (PopulateSaveStateListEntries(System::GetGameTitle(), System::GetGameSerial()) > 0)
  {
    s_save_state_selector_open = true;
    QueueResetFocus(FocusResetType::PopupOpened);
    return true;
  }

  ShowToast({}, FSUI_STR("No save states found."), 5.0f);
  return false;
}

void FullscreenUI::CloseSaveStateSelector()
{
  if (s_save_state_selector_open)
    QueueResetFocus(FocusResetType::PopupClosed);

  ClearSaveStateEntryList();
  s_save_state_selector_open = false;
  s_save_state_selector_loading = false;
  s_save_state_selector_resuming = false;
  s_save_state_selector_game_path = {};
  s_save_state_selector_game_id = {};
}

void FullscreenUI::DrawSaveStateSelector(bool is_loading)
{
  ImGuiIO& io = ImGui::GetIO();

  ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
  ImGui::SetNextWindowSize(io.DisplaySize - LayoutScale(0.0f, LAYOUT_FOOTER_HEIGHT));

  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 0.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 0.0f);

  const char* window_title = is_loading ? FSUI_CSTR("Load State") : FSUI_CSTR("Save State");
  ImGui::OpenPopup(window_title);

  bool is_open = true;
  const bool valid =
    ImGui::BeginPopupModal(window_title, &is_open,
                           ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                             ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoBackground);
  if (!valid || !is_open)
  {
    if (valid)
      ImGui::EndPopup();

    ImGui::PopStyleVar(5);
    if (!is_open)
    {
      CloseSaveStateSelector();
      ReturnToPreviousWindow();
    }
    return;
  }

  const ImVec2 heading_size =
    ImVec2(io.DisplaySize.x, LayoutScale(LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY) +
                               (LayoutScale(LAYOUT_MENU_BUTTON_Y_PADDING) * 2.0f) + LayoutScale(2.0f));

  ImGui::PushStyleColor(ImGuiCol_ChildBg, ModAlpha(UIPrimaryColor, 0.9f));

  bool closed = false;
  bool was_close_not_back = false;
  if (ImGui::BeginChild("state_titlebar", heading_size, false, ImGuiWindowFlags_NavFlattened))
  {
    BeginNavBar();
    if (NavButton(ICON_FA_BACKWARD, true, true))
      closed = true;

    NavTitle(is_loading ? FSUI_CSTR("Load State") : FSUI_CSTR("Save State"));
    EndNavBar();
    ImGui::EndChild();
  }

  ImGui::PopStyleColor();
  ImGui::PushStyleColor(ImGuiCol_ChildBg, ModAlpha(UIBackgroundColor, 0.9f));
  ImGui::SetCursorPos(ImVec2(0.0f, heading_size.y));

  if (IsFocusResetFromWindowChange())
    ImGui::SetNextWindowScroll(ImVec2(0.0f, 0.0f));


  if (ImGui::BeginChild("state_list",
                        ImVec2(io.DisplaySize.x, io.DisplaySize.y - LayoutScale(LAYOUT_FOOTER_HEIGHT) - heading_size.y),
                        false, ImGuiWindowFlags_NavFlattened))
  {
    ResetFocusHere();
    BeginMenuButtons();

    const ImGuiStyle& style = ImGui::GetStyle();

    const float title_spacing = LayoutScale(10.0f);
    const float summary_spacing = LayoutScale(4.0f);
    const float item_spacing = LayoutScale(20.0f);
    const float item_width_with_spacing = std::floor(LayoutScale(LAYOUT_SCREEN_WIDTH / 4.0f));
    const float item_width = item_width_with_spacing - item_spacing;
    const float image_width = item_width - (style.FramePadding.x * 2.0f);
    const float image_height = image_width / 1.33f;
    const ImVec2 image_size(image_width, image_height);
    const float item_height = (style.FramePadding.y * 2.0f) + image_height + title_spacing + g_large_font->FontSize +
                              summary_spacing + g_medium_font->FontSize;
    const ImVec2 item_size(item_width, item_height);
    const u32 grid_count_x = static_cast<u32>(std::floor(ImGui::GetWindowWidth() / item_width_with_spacing));
    const float start_x =
      (static_cast<float>(ImGui::GetWindowWidth()) - (item_width_with_spacing * static_cast<float>(grid_count_x))) *
      0.5f;

    u32 grid_x = 0;
    ImGui::SetCursorPos(ImVec2(start_x, 0.0f));
    for (u32 i = 0; i < s_save_state_selector_slots.size();)
    {
      SaveStateListEntry& entry = s_save_state_selector_slots[i];
      if (static_cast<s32>(i) == s_save_state_selector_submenu_index)
      {
        // can't use a choice dialog here, because we're already in a modal...
        ImGuiFullscreen::PushResetLayout();
        ImGui::PushFont(g_large_font);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, LayoutScale(10.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                            LayoutScale(LAYOUT_MENU_BUTTON_X_PADDING, LAYOUT_MENU_BUTTON_Y_PADDING));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
        ImGui::PushStyleColor(ImGuiCol_Text, UIPrimaryTextColor);
        ImGui::PushStyleColor(ImGuiCol_TitleBg, UIPrimaryDarkColor);
        ImGui::PushStyleColor(ImGuiCol_TitleBgActive, UIPrimaryColor);

        const float width = LayoutScale(600.0f);
        const float title_height =
          g_large_font->FontSize + ImGui::GetStyle().FramePadding.y * 2.0f + ImGui::GetStyle().WindowPadding.y * 2.0f;
        const float height =
          title_height + LayoutScale(LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY + (LAYOUT_MENU_BUTTON_Y_PADDING * 2.0f)) *
                           (entry.duplicate ? 4.0f : 3.0f);
        ImGui::SetNextWindowSize(ImVec2(width, height));
        ImGui::SetNextWindowPos(ImGui::GetIO().DisplaySize * 0.5f, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        ImGui::OpenPopup(entry.title.c_str());

        bool removed = false;
        if (ImGui::BeginPopupModal(entry.title.c_str(), &is_open,
                                   ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove))
        {
          ImGui::PushStyleColor(ImGuiCol_Text, UIBackgroundTextColor);

          BeginMenuButtons();

          if (ActiveButton(is_loading ? FSUI_ICONSTR(ICON_FA_FOLDER_OPEN, "Load State") :
                                        FSUI_ICONSTR(ICON_FA_FOLDER_OPEN, "Save State"),
                           false, true, LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY))
          {
            if (is_loading)
              DoLoadState(std::move(entry.path));
            else if (entry.slot == SAVE_AS_ENTRY_SLOT)
              DoSaveNamedState();
            else
              DoSaveState(entry.slot, entry.global);

            closed = true;
            was_close_not_back = true;
          }

          if (entry.duplicate && ActiveButton(FSUI_ICONSTR(ICON_FA_FOLDER_PLUS, "Convert to Named Save"), false, true,
                                              LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY))
          {
            Error error;
            if (Arcade::SaveState::RewriteSlot(entry.path.c_str(), Arcade::SaveState::SLOT_NONE,
                                               Path::GetFileTitle(entry.path), &error))
            {
              ShowToast({}, fmt::format(FSUI_FSTR("{} is now a named save."), Path::GetFileName(entry.path)));
            }
            else
            {
              ShowToast({}, fmt::format(FSUI_FSTR("Failed to convert {}: {}"), Path::GetFileName(entry.path),
                                        error.GetDescription()));
            }

            closed = true;
            was_close_not_back = true;
          }

          if (!entry.path.empty() && ActiveButton(FSUI_ICONSTR(ICON_FA_FOLDER_MINUS, "Delete Save"), false, true,
                                                  LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY))
          {
            if (!FileSystem::FileExists(entry.path.c_str()))
            {
              ShowToast({}, fmt::format(FSUI_FSTR("{} does not exist."), ImGuiFullscreen::RemoveHash(entry.title)));
              is_open = true;
            }
            else if (FileSystem::DeleteFile(entry.path.c_str()))
            {
              ShowToast({}, fmt::format(FSUI_FSTR("{} deleted."), ImGuiFullscreen::RemoveHash(entry.title)));
              s_save_state_selector_slots.erase(s_save_state_selector_slots.begin() + i);
              removed = true;

              if (s_save_state_selector_slots.empty())
              {
                closed = true;
                was_close_not_back = true;
              }
              else
              {
                is_open = false;
              }
            }
            else
            {
              ShowToast({}, fmt::format(FSUI_FSTR("Failed to delete {}."), ImGuiFullscreen::RemoveHash(entry.title)));
              is_open = false;
            }
          }

          if (ActiveButton(FSUI_ICONSTR(ICON_FA_WINDOW_CLOSE, "Close Menu"), false, true,
                           LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY))
          {
            is_open = false;
          }

          EndMenuButtons();

          ImGui::PopStyleColor();
          ImGui::EndPopup();
        }

        if (!is_open)
          s_save_state_selector_submenu_index = -1;

        ImGui::PopStyleColor(3);
        ImGui::PopStyleVar(3);
        ImGui::PopFont();
        ImGuiFullscreen::PopResetLayout();

        if (removed)
          continue;
      }

      ImGuiWindow* window = ImGui::GetCurrentWindow();
      if (window->SkipItems)
      {
        i++;
        continue;
      }

      const ImGuiID id = window->GetID(static_cast<int>(i));
      const ImVec2 pos(window->DC.CursorPos);
      ImRect bb(pos, pos + item_size);
      ImGui::ItemSize(item_size);
      if (ImGui::ItemAdd(bb, id))
      {
        bool held;
        bool hovered;
        bool pressed = ImGui::ButtonBehavior(bb, id, &hovered, &held, 0);
        if (hovered)
        {
          const ImU32 col = ImGui::GetColorU32(held ? ImGuiCol_ButtonActive : ImGuiCol_ButtonHovered, 1.0f);

          const float t = std::min(static_cast<float>(std::abs(std::sin(ImGui::GetTime() * 0.75) * 1.1)), 1.0f);
          ImGui::PushStyleColor(ImGuiCol_Border, ImGui::GetColorU32(ImGuiCol_Border, t));

          ImGuiFullscreen::DrawMenuButtonFrame(bb.Min, bb.Max, col, true, 0.0f);

          ImGui::PopStyleColor();
        }

        bb.Min += style.FramePadding;
        bb.Max -= style.FramePadding;

        GPUTexture* const screenshot =
          entry.preview_texture ? entry.preview_texture.get() : GetCachedTextureAsync("no-save.png");
        const ImRect image_rect(
          CenterImage(ImRect(bb.Min, bb.Min + image_size),
                      ImVec2(static_cast<float>(screenshot->GetWidth()), static_cast<float>(screenshot->GetHeight()))));

        ImGui::GetWindowDrawList()->AddImage(screenshot, image_rect.Min, image_rect.Max, ImVec2(0.0f, 0.0f),
                                             ImVec2(1.0f, 1.0f), IM_COL32(255, 255, 255, 255));

        const ImVec2 title_pos(bb.Min.x, bb.Min.y + image_height + title_spacing);
        const ImRect title_bb(title_pos, ImVec2(bb.Max.x, title_pos.y + g_large_font->FontSize));
        ImGui::PushFont(g_large_font);
        ImGui::RenderTextClipped(title_bb.Min, title_bb.Max, entry.title.c_str(), nullptr, nullptr, ImVec2(0.0f, 0.0f),
                                 &title_bb);
        ImGui::PopFont();

        if (!entry.summary.empty())
        {
          const ImVec2 summary_pos(bb.Min.x, title_pos.y + g_large_font->FontSize + summary_spacing);
          const ImRect summary_bb(summary_pos, ImVec2(bb.Max.x, summary_pos.y + g_medium_font->FontSize));
          ImGui::PushFont(g_medium_font);
          ImGui::RenderTextClipped(summary_bb.Min, summary_bb.Max, entry.summary.c_str(), nullptr, nullptr,
                                   ImVec2(0.0f, 0.0f), &summary_bb);
          ImGui::PopFont();
        }

        if (pressed)
        {
          if (is_loading)
            DoLoadState(entry.path);
          else
            DoSaveState(entry.slot, entry.global);

          closed = true;
          was_close_not_back = true;
        }
        else if (hovered &&
                 (ImGui::IsItemClicked(ImGuiMouseButton_Right) || ImGui::IsKeyPressed(ImGuiKey_NavGamepadMenu, false) ||
                  ImGui::IsKeyPressed(ImGuiKey_F1, false)))
        {
          s_save_state_selector_submenu_index = static_cast<s32>(i);
        }
      }

      grid_x++;
      if (grid_x == grid_count_x)
      {
        grid_x = 0;
        ImGui::SetCursorPosX(start_x);
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + item_spacing);
      }
      else
      {
        ImGui::SameLine(start_x + static_cast<float>(grid_x) * (item_width + item_spacing));
      }

      i++;
    }

    EndMenuButtons();
    ImGui::EndChild();
  }

  ImGui::PopStyleColor();

  ImGui::EndPopup();
  ImGui::PopStyleVar(5);

  if (IsGamepadInputSource())
  {
    SetFullscreenFooterText(std::array{std::make_pair(ICON_PF_XBOX_DPAD, FSUI_VSTR("Select State")),
                                       std::make_pair(ICON_PF_BUTTON_Y, FSUI_VSTR("Delete State")),
                                       std::make_pair(ICON_PF_BUTTON_A, FSUI_VSTR("Load State")),
                                       std::make_pair(ICON_PF_BUTTON_B, FSUI_VSTR("Cancel"))});
  }
  else
  {
    SetFullscreenFooterText(std::array{
      std::make_pair(ICON_PF_ARROW_UP ICON_PF_ARROW_DOWN ICON_PF_ARROW_LEFT ICON_PF_ARROW_RIGHT,
                     FSUI_VSTR("Select State")),
      std::make_pair(ICON_PF_F1, FSUI_VSTR("Delete State")), std::make_pair(ICON_PF_ENTER, FSUI_VSTR("Load State")),
      std::make_pair(ICON_PF_ESC, FSUI_VSTR("Cancel"))});
  }

  if (WantsToCloseMenu() || closed)
  {
    CloseSaveStateSelector();
    if (was_close_not_back)
      ReturnToMainWindow();
    else if (s_current_main_window != MainWindowType::GameList)
      ReturnToPreviousWindow();
  }
}

bool FullscreenUI::OpenLoadStateSelectorForGameResume(const GameList::Entry* entry)
{
  if (!ArcadeGameSupportsSaveStates(GetArcadeGameForEntry(entry)))
    return false;

  SaveStateListEntry slentry;
  if (!InitializeSaveStateListEntryFromSerial(&slentry, entry->serial, -1, false))
    return false;

  CloseSaveStateSelector();
  s_save_state_selector_slots.push_back(std::move(slentry));
  s_save_state_selector_game_path = entry->path;
  s_save_state_selector_game_id = entry->serial;
  s_save_state_selector_loading = true;
  s_save_state_selector_open = true;
  s_save_state_selector_resuming = true;
  QueueResetFocus(FocusResetType::PopupOpened);
  return true;
}

void FullscreenUI::DrawResumeStateSelector()
{
  ImGui::SetNextWindowSize(LayoutScale(800.0f, 602.0f));
  ImGui::SetNextWindowPos(ImGui::GetIO().DisplaySize * 0.5f, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
  ImGui::OpenPopup(FSUI_CSTR("Load Resume State"));

  ImGui::PushFont(g_large_font);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, LayoutScale(10.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, LayoutScale(20.0f, 20.0f));

  bool is_open = true;
  if (ImGui::BeginPopupModal(FSUI_CSTR("Load Resume State"), &is_open,
                             ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize))
  {
    SaveStateListEntry& entry = s_save_state_selector_slots.front();
    SmallString time;
    TimeToPrintableString(&time, entry.timestamp);
    ImGui::TextWrapped(
      FSUI_CSTR("A resume save state created at %s was found.\n\nDo you want to load this save and continue?"),
      time.c_str());

    const GPUTexture* image = entry.preview_texture ? entry.preview_texture.get() : GetPlaceholderTexture().get();
    const float image_height = LayoutScale(250.0f);
    const float image_width =
      image_height * (static_cast<float>(image->GetWidth()) / static_cast<float>(image->GetHeight()));
    const ImVec2 pos(ImGui::GetCursorScreenPos() +
                     ImVec2((ImGui::GetCurrentWindow()->WorkRect.GetWidth() - image_width) * 0.5f, LayoutScale(20.0f)));
    const ImRect image_bb(pos, pos + ImVec2(image_width, image_height));
    ImGui::GetWindowDrawList()->AddImage(
      static_cast<ImTextureID>(entry.preview_texture ? entry.preview_texture.get() : GetPlaceholderTexture().get()),
      image_bb.Min, image_bb.Max);

    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + image_height + LayoutScale(40.0f));

    BeginMenuButtons();

    if (ActiveButton(FSUI_ICONSTR(ICON_FA_PLAY, "Load State"), false))
    {
      DoStartPath(s_save_state_selector_game_path, std::move(entry.path), s_save_state_selector_game_id);
      is_open = false;
    }

    if (ActiveButton(FSUI_ICONSTR(ICON_FA_LIGHTBULB, "Clean Boot"), false))
    {
      DoStartPath(s_save_state_selector_game_path, {}, s_save_state_selector_game_id);
      is_open = false;
    }

    if (ActiveButton(FSUI_ICONSTR(ICON_FA_FOLDER_MINUS, "Delete State"), false))
    {
      if (FileSystem::DeleteFile(entry.path.c_str()))
      {
        DoStartPath(s_save_state_selector_game_path, {}, s_save_state_selector_game_id);
        is_open = false;
      }
      else
      {
        ShowToast(std::string(), FSUI_STR("Failed to delete save state."));
      }
    }

    if (ActiveButton(FSUI_ICONSTR(ICON_FA_WINDOW_CLOSE, "Cancel"), false) || WantsToCloseMenu())
    {
      ImGui::CloseCurrentPopup();
      is_open = false;
    }
    EndMenuButtons();

    ImGui::EndPopup();
  }

  ImGui::PopStyleVar(2);
  ImGui::PopFont();

  if (!is_open)
  {
    ClearSaveStateEntryList();
    s_save_state_selector_open = false;
    s_save_state_selector_loading = false;
    s_save_state_selector_resuming = false;
    s_save_state_selector_game_path = {};
    s_save_state_selector_game_id = {};
  }
  else
  {
    SetStandardSelectionFooterText(false);
  }
}

void FullscreenUI::DoLoadState(std::string path)
{
  Host::RunOnCPUThread([boot_path = s_save_state_selector_game_path, game_id = s_save_state_selector_game_id,
                        path = std::move(path)]() {
    CloseSaveStateSelector();

    if (System::IsValid())
    {
      if (!System::SupportsSaveStates())
      {
        ShowToast({}, System::GetSaveStateUnsupportedMessage());
        return;
      }

      if (path.empty())
      {
        // Loading undo state.
        if (!System::UndoLoadState())
          ShowToast(std::string(), TRANSLATE_STR("System", "Failed to undo load state."));
      }
      else
      {
        Error error;
        if (!System::LoadState(path.c_str(), &error, true) && !System::WasLoadRejectionReported())
        {
          ShowToast(std::string(),
                    fmt::format(TRANSLATE_FS("System", "Failed to load state: {}"), error.GetDescription()));
        }
      }
    }
    else
    {
      DoStartPath(std::move(boot_path), std::move(path), std::move(game_id));
    }
  });
}

void FullscreenUI::DoSaveState(s32 slot, bool global)
{
  Host::RunOnCPUThread([slot, global]() {
    CloseSaveStateSelector();
    if (!System::IsValid())
      return;

    if (!System::SupportsSaveStates())
    {
      ShowToast({}, System::GetSaveStateUnsupportedMessage());
      return;
    }

    std::string filename(global ? System::GetGlobalSaveStateFileName(slot) :
                                  System::GetGameSaveStateFileName(System::GetGameSerial(), slot));
    Error error;
    if (!System::SaveStateWhenReady(filename.c_str(), &error, g_settings.create_save_state_backups))
    {
      ShowToast(std::string(), fmt::format(TRANSLATE_FS("System", "Failed to save state: {}"), error.GetDescription()));
    }
  });
}

static bool ContainsNoCase(std::string_view value, std::string_view search)
{
  return std::search(value.begin(), value.end(), search.begin(), search.end(), [](char lhs, char rhs) {
           return std::tolower(static_cast<unsigned char>(lhs)) == std::tolower(static_cast<unsigned char>(rhs));
         }) != value.end();
}

static bool ArcadeGameMatchesSearch(const GameList::Entry* entry, const Arcade::Database::GameDefinition& game)
{
  if (FullscreenUI::s_game_list_search.empty())
    return true;

  if (ContainsNoCase(game.title, FullscreenUI::s_game_list_search) ||
      ContainsNoCase(game.id, FullscreenUI::s_game_list_search) ||
      ContainsNoCase(game.manufacturer, FullscreenUI::s_game_list_search) ||
      ContainsNoCase(game.genre, FullscreenUI::s_game_list_search) ||
      ContainsNoCase(game.region, FullscreenUI::s_game_list_search) ||
      ContainsNoCase(game.system_id, FullscreenUI::s_game_list_search) ||
      ContainsNoCase(game.hardware_profile, FullscreenUI::s_game_list_search) ||
      ContainsNoCase(entry->path, FullscreenUI::s_game_list_search))
  {
    return true;
  }

  if (game.year != 0 && ContainsNoCase(std::to_string(game.year), FullscreenUI::s_game_list_search))
    return true;
  return ContainsNoCase(GetArcadeControllerSummary(game.id), FullscreenUI::s_game_list_search);
}

void FullscreenUI::PopulateGameListEntryList()
{
  const s32 sort = Host::GetBaseIntSettingValue("Main", "FullscreenUIGameSort", 0);
  const bool reverse = Host::GetBaseBoolSettingValue("Main", "FullscreenUIGameSortReverse", false);

  const u32 count = GameList::GetEntryCount();
  s_game_list_sorted_entries.clear();
  s_game_list_sorted_entries.reserve(count);
  for (u32 i = 0; i < count; i++)
  {
    const GameList::Entry* entry = GameList::GetEntryByIndex(i);
    const Arcade::Database::GameDefinition* game = GetArcadeGameForEntry(entry);
    if (!game || !ArcadeGameMatchesSearch(entry, *game))
      continue;

    s_game_list_sorted_entries.push_back(entry);
  }

  std::sort(s_game_list_sorted_entries.begin(), s_game_list_sorted_entries.end(),
            [sort, reverse](const GameList::Entry* lhs, const GameList::Entry* rhs) {
              switch (sort)
              {
                case 0: // Title
                  break;

                case 1: // Set Name
                {
                  const Arcade::Database::GameDefinition* lhs_game = GetArcadeGameForEntry(lhs);
                  const Arcade::Database::GameDefinition* rhs_game = GetArcadeGameForEntry(rhs);
                  if (lhs_game->id != rhs_game->id)
                    return reverse ? (lhs_game->id > rhs_game->id) : (lhs_game->id < rhs_game->id);
                }
                break;

                case 2: // Manufacturer
                {
                  const std::string& lhs_value = GetArcadeGameForEntry(lhs)->manufacturer;
                  const std::string& rhs_value = GetArcadeGameForEntry(rhs)->manufacturer;
                  if (lhs_value != rhs_value)
                    return reverse ? (lhs_value > rhs_value) : (lhs_value < rhs_value);
                }
                break;

                case 3: // Release Year
                {
                  const u16 lhs_value = GetArcadeGameForEntry(lhs)->year;
                  const u16 rhs_value = GetArcadeGameForEntry(rhs)->year;
                  if (lhs_value != rhs_value)
                    return reverse ? (lhs_value > rhs_value) : (lhs_value < rhs_value);
                }
                break;

                case 4: // Genre
                {
                  const std::string& lhs_value = GetArcadeGameForEntry(lhs)->genre;
                  const std::string& rhs_value = GetArcadeGameForEntry(rhs)->genre;
                  if (lhs_value != rhs_value)
                    return reverse ? (lhs_value > rhs_value) : (lhs_value < rhs_value);
                }
                break;

                case 5: // Arcade System
                {
                  const std::string& lhs_value = GetArcadeGameForEntry(lhs)->system_id;
                  const std::string& rhs_value = GetArcadeGameForEntry(rhs)->system_id;
                  if (lhs_value != rhs_value)
                    return reverse ? (lhs_value > rhs_value) : (lhs_value < rhs_value);
                }
                break;

                case 6: // Controllers
                {
                  const std::string lhs_value = GetArcadeControllerSummary(GetArcadeGameForEntry(lhs)->id);
                  const std::string rhs_value = GetArcadeControllerSummary(GetArcadeGameForEntry(rhs)->id);
                  if (lhs_value != rhs_value)
                    return reverse ? (lhs_value > rhs_value) : (lhs_value < rhs_value);
                }
                break;

                case 7: // Time Played
                {
                  if (lhs->total_played_time != rhs->total_played_time)
                  {
                    return reverse ? (lhs->total_played_time > rhs->total_played_time) :
                                     (lhs->total_played_time < rhs->total_played_time);
                  }
                }
                break;

                case 8: // Last Played (reversed by default)
                {
                  if (lhs->last_played_time != rhs->last_played_time)
                  {
                    return reverse ? (lhs->last_played_time < rhs->last_played_time) :
                                     (lhs->last_played_time > rhs->last_played_time);
                  }
                }
                break;

              }

              // fallback to title when all else is equal
              const int res = StringUtil::Strcasecmp(lhs->title.c_str(), rhs->title.c_str());
              return reverse ? (res > 0) : (res < 0);
            });
}

void FullscreenUI::OpenGameListSearch()
{
  OpenInputStringDialog(FSUI_ICONSTR(ICON_FA_SEARCH, "Search Arcade Sets"),
                        FSUI_STR("Search by title, set name, system, manufacturer, year, genre, region, or controls."),
                        s_game_list_search, FSUI_ICONSTR(ICON_FA_SEARCH, "Apply"), [](std::string search) {
                          s_game_list_search = std::move(search);
                          QueueResetFocus(FocusResetType::ViewChanged);
                        });
}

void FullscreenUI::DrawGameListWindow()
{
  auto game_list_lock = GameList::GetLock();
  PopulateGameListEntryList();

  ImGuiIO& io = ImGui::GetIO();
  const ImVec2 heading_size =
    ImVec2(io.DisplaySize.x, LayoutScale(LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY) +
                               (LayoutScale(LAYOUT_MENU_BUTTON_Y_PADDING) * 2.0f) + LayoutScale(2.0f));

  const float bg_alpha = System::IsValid() ? 0.90f : 1.0f;

  if (BeginFullscreenWindow(ImVec2(0.0f, 0.0f), heading_size, "gamelist_view", MulAlpha(UIPrimaryColor, bg_alpha)))
  {
    static constexpr float ITEM_WIDTH = 25.0f;
    static constexpr const char* icons[] = {ICON_FA_BORDER_ALL, ICON_FA_LIST};
    static constexpr const char* titles[] = {FSUI_NSTR("Game Grid"), FSUI_NSTR("Game List")};
    static constexpr u32 view_count = static_cast<u32>(std::size(titles));
    static constexpr u32 nav_count = view_count + 1;

    BeginNavBar();

    if (NavButton(ICON_FA_BACKWARD, true, true))
      ReturnToPreviousWindow();

    NavTitle(Host::TranslateToCString(TR_CONTEXT, titles[static_cast<u32>(s_game_list_view)]));
    RightAlignNavButtons(nav_count, ITEM_WIDTH, LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY);

    for (u32 i = 0; i < view_count; i++)
    {
      if (NavButton(icons[i], static_cast<GameListView>(i) == s_game_list_view, true, ITEM_WIDTH,
                    LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY))
      {
        s_game_list_view = static_cast<GameListView>(i);
      }
    }
    if (NavButton(ICON_FA_SEARCH, !s_game_list_search.empty(), true, ITEM_WIDTH,
                  LAYOUT_MENU_BUTTON_HEIGHT_NO_SUMMARY))
    {
      OpenGameListSearch();
    }

    EndNavBar();
  }

  EndFullscreenWindow();

  if (ImGui::IsKeyPressed(ImGuiKey_NavGamepadInput, false) || ImGui::IsKeyPressed(ImGuiKey_F1, false))
  {
    s_game_list_view = (s_game_list_view == GameListView::Grid) ? GameListView::List : GameListView::Grid;
  }
  else if (ImGui::IsKeyPressed(ImGuiKey_GamepadStart, false) || ImGui::IsKeyPressed(ImGuiKey_F2))
  {
    SwitchToSettings();
    s_settings_page = SettingsPage::GameList;
  }
  else if (ImGui::IsKeyPressed(ImGuiKey_F4, false))
  {
    OpenGameListSearch();
  }

  switch (s_game_list_view)
  {
    case GameListView::Grid:
      DrawGameGrid(heading_size);
      break;
    case GameListView::List:
      DrawGameList(heading_size);
      break;
    default:
      break;
  }

  if (IsGamepadInputSource())
  {
    SetFullscreenFooterText(std::array{std::make_pair(ICON_PF_XBOX_DPAD, FSUI_VSTR("Select Game")),
                                       std::make_pair(ICON_PF_BUTTON_X, FSUI_VSTR("Change View")),
                                       std::make_pair(ICON_PF_BURGER_MENU, FSUI_VSTR("Settings")),
                                       std::make_pair(ICON_PF_BUTTON_Y, FSUI_VSTR("Launch Options")),
                                       std::make_pair(ICON_PF_BUTTON_A, FSUI_VSTR("Start Game")),
                                       std::make_pair(ICON_PF_BUTTON_B, FSUI_VSTR("Back"))});
  }
  else
  {
    SetFullscreenFooterText(std::array{
      std::make_pair(ICON_PF_ARROW_UP ICON_PF_ARROW_DOWN ICON_PF_ARROW_LEFT ICON_PF_ARROW_RIGHT,
                     FSUI_VSTR("Select Game")),
      std::make_pair(ICON_PF_F1, FSUI_VSTR("Change View")), std::make_pair(ICON_PF_F2, FSUI_VSTR("Settings")),
      std::make_pair(ICON_PF_F3, FSUI_VSTR("Launch Options")), std::make_pair(ICON_PF_F4, FSUI_VSTR("Search")),
      std::make_pair(ICON_PF_ENTER, FSUI_VSTR("Start Arcade Set")),
      std::make_pair(ICON_PF_ESC, FSUI_VSTR("Back"))});
  }
}

void FullscreenUI::DrawGameList(const ImVec2& heading_size)
{
  if (!BeginFullscreenColumns(nullptr, heading_size.y, true, true))
  {
    EndFullscreenColumns();
    return;
  }

  if (!AreAnyDialogsOpen() && WantsToCloseMenu())
    ReturnToPreviousWindow();

  auto game_list_lock = GameList::GetLock();
  const GameList::Entry* selected_entry = nullptr;
  PopulateGameListEntryList();

  if (IsFocusResetFromWindowChange())
    ImGui::SetNextWindowScroll(ImVec2(0.0f, 0.0f));

  if (BeginFullscreenColumnWindow(0.0f, -530.0f, "game_list_entries"))
  {
    const ImVec2 image_size(LayoutScale(LAYOUT_MENU_BUTTON_HEIGHT, LAYOUT_MENU_BUTTON_HEIGHT));

    ResetFocusHere();

    BeginMenuButtons();

    SmallString summary;

    for (const GameList::Entry* entry : s_game_list_sorted_entries)
    {
      const Arcade::Database::GameDefinition* game = GetArcadeGameForEntry(entry);
      ImRect bb;
      bool visible, hovered;
      bool pressed =
        MenuButtonFrame(entry->path.c_str(), true, LAYOUT_MENU_BUTTON_HEIGHT, &visible, &hovered, &bb.Min, &bb.Max);
      if (!visible)
        continue;

      GPUTexture* cover_texture = GetGameListCover(entry);

      summary.format("{}", game->id);
      if (!game->manufacturer.empty())
        summary.append_format(" - {}", game->manufacturer);
      if (game->year != 0)
        summary.append_format(" - {}", game->year);

      const ImRect image_rect(
        CenterImage(ImRect(bb.Min, bb.Min + image_size), ImVec2(static_cast<float>(cover_texture->GetWidth()),
                                                                static_cast<float>(cover_texture->GetHeight()))));

      ImGui::GetWindowDrawList()->AddImage(cover_texture, image_rect.Min, image_rect.Max, ImVec2(0.0f, 0.0f),
                                           ImVec2(1.0f, 1.0f), IM_COL32(255, 255, 255, 255));

      const float midpoint = bb.Min.y + g_large_font->FontSize + LayoutScale(4.0f);
      const float text_start_x = bb.Min.x + image_size.x + LayoutScale(15.0f);
      const ImRect title_bb(ImVec2(text_start_x, bb.Min.y), ImVec2(bb.Max.x, midpoint));
      const ImRect summary_bb(ImVec2(text_start_x, midpoint), bb.Max);

      ImGui::PushFont(g_large_font);
      ImGui::RenderTextClipped(title_bb.Min, title_bb.Max, entry->title.c_str(),
                               entry->title.c_str() + entry->title.size(), nullptr, ImVec2(0.0f, 0.0f), &title_bb);
      ImGui::PopFont();

      if (!summary.empty())
      {
        ImGui::PushFont(g_medium_font);
        ImGui::RenderTextClipped(summary_bb.Min, summary_bb.Max, summary.c_str(), summary.end_ptr(), nullptr,
                                 ImVec2(0.0f, 0.0f), &summary_bb);
        ImGui::PopFont();
      }

      if (pressed)
      {
        HandleGameListActivate(entry);
      }
      else
      {
        if (hovered)
          selected_entry = entry;

        if (selected_entry &&
            (ImGui::IsItemClicked(ImGuiMouseButton_Right) || ImGui::IsKeyPressed(ImGuiKey_NavGamepadMenu, false) ||
             ImGui::IsKeyPressed(ImGuiKey_F3, false)))
        {
          HandleGameListOptions(selected_entry);
        }
      }
    }

    EndMenuButtons();
  }
  EndFullscreenColumnWindow();

  if (BeginFullscreenColumnWindow(-530.0f, 0.0f, "game_list_info", UIPrimaryDarkColor))
  {
    const GPUTexture* cover_texture = selected_entry ? GetGameListCover(selected_entry) : s_fallback_arcade_texture.get();
    if (cover_texture)
    {
      const ImRect image_rect(
        CenterImage(LayoutScale(ImVec2(350.0f, 350.0f)), ImVec2(static_cast<float>(cover_texture->GetWidth()),
                                                                static_cast<float>(cover_texture->GetHeight()))));

      ImGui::SetCursorPos(LayoutScale(ImVec2(90.0f, 0.0f)) + image_rect.Min);
      ImGui::Image(selected_entry ? GetGameListCover(selected_entry) : s_fallback_arcade_texture.get(),
                   image_rect.GetSize());
    }

    const float work_width = ImGui::GetCurrentWindow()->WorkRect.GetWidth();
    constexpr float field_margin_y = 10.0f;
    constexpr float start_x = 50.0f;
    float text_y = 400.0f;
    float text_width;

    PushPrimaryColor();
    ImGui::SetCursorPos(LayoutScale(start_x, text_y));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, field_margin_y));
    ImGui::BeginGroup();

    if (selected_entry)
    {
      const Arcade::Database::GameDefinition* game = GetArcadeGameForEntry(selected_entry);
      // title
      ImGui::PushFont(g_large_font);
      text_width = ImGui::CalcTextSize(game->title.c_str(), nullptr, false, work_width).x;
      ImGui::SetCursorPosX((work_width - text_width) / 2.0f);
      ImGui::TextWrapped("%s", game->title.c_str());
      ImGui::PopFont();

      ImGui::PushFont(g_medium_font);

      // manufacturer
      if (!game->manufacturer.empty())
      {
        text_width = ImGui::CalcTextSize(game->manufacturer.c_str(),
                                         game->manufacturer.c_str() + game->manufacturer.length(), false, work_width).x;
        ImGui::SetCursorPosX((work_width - text_width) / 2.0f);
        ImGui::TextWrapped("%s", game->manufacturer.c_str());
      }

      // set name
      text_width = ImGui::CalcTextSize(game->id.c_str(), nullptr, false, work_width).x;
      ImGui::SetCursorPosX((work_width - text_width) / 2.0f);
      ImGui::TextWrapped("%s", game->id.c_str());
      ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 15.0f);

      if (const Arcade::Database::SystemDefinition* system = Arcade::Database::GetSystem(game->system_id))
      {
        if (!system->name.empty())
          ImGui::Text(FSUI_CSTR("Arcade System: %s"), system->name.c_str());
        if (!system->hardware_family.empty())
          ImGui::Text(FSUI_CSTR("Hardware: %s"), system->hardware_family.c_str());
      }

      if (!game->region.empty())
        ImGui::Text(FSUI_CSTR("Region: %s"), game->region.c_str());
      if (!game->genre.empty())
        ImGui::Text(FSUI_CSTR("Genre: %s"), game->genre.c_str());
      if (game->year != 0)
        ImGui::Text(FSUI_CSTR("Release Year: %u"), static_cast<unsigned>(game->year));
      const std::string controllers = GetArcadeControllerSummary(game->id);
      if (!controllers.empty())
        ImGui::Text(FSUI_CSTR("Controllers: %s"), controllers.c_str());

      // play time
      ImGui::Text(FSUI_CSTR("Time Played: %s"), GameList::FormatTimespan(selected_entry->total_played_time).c_str());
      ImGui::Text(FSUI_CSTR("Last Played: %s"), GameList::FormatTimestamp(selected_entry->last_played_time).c_str());

      // size
      if (selected_entry->file_size >= 0)
        ImGui::Text(FSUI_CSTR("File Size: %.2f MB"), static_cast<float>(selected_entry->file_size) / 1048576.0f);
      if (selected_entry->uncompressed_size > 0)
      {
        ImGui::Text(FSUI_CSTR("Uncompressed Size: %.2f MB"),
                    static_cast<float>(selected_entry->uncompressed_size) / 1048576.0f);
      }

      ImGui::PopFont();
    }
    else
    {
      // title
      const char* title = FSUI_CSTR("No Game Selected");
      ImGui::PushFont(g_large_font);
      text_width = ImGui::CalcTextSize(title, nullptr, false, work_width).x;
      ImGui::SetCursorPosX((work_width - text_width) / 2.0f);
      ImGui::TextWrapped("%s", title);
      ImGui::PopFont();
    }

    ImGui::EndGroup();
    ImGui::PopStyleVar();
    PopPrimaryColor();
  }
  EndFullscreenColumnWindow();

  EndFullscreenColumns();
}

void FullscreenUI::DrawGameGrid(const ImVec2& heading_size)
{
  if (IsFocusResetFromWindowChange())
    ImGui::SetNextWindowScroll(ImVec2(0.0f, 0.0f));

  ImGuiIO& io = ImGui::GetIO();
  if (!BeginFullscreenWindow(
        ImVec2(0.0f, heading_size.y),
        ImVec2(io.DisplaySize.x, io.DisplaySize.y - heading_size.y - LayoutScale(LAYOUT_FOOTER_HEIGHT)), "game_grid",
        UIBackgroundColor))
  {
    EndFullscreenWindow();
    return;
  }

  if (ImGui::IsWindowFocused() && WantsToCloseMenu())
    ReturnToPreviousWindow();

  ResetFocusHere();
  BeginMenuButtons();

  const ImGuiStyle& style = ImGui::GetStyle();

  const float title_spacing = LayoutScale(10.0f);
  const float item_spacing = LayoutScale(20.0f);
  const float item_width_with_spacing = std::floor(LayoutScale(LAYOUT_SCREEN_WIDTH / 5.0f));
  const float item_width = item_width_with_spacing - item_spacing;
  const float image_width = item_width - (style.FramePadding.x * 2.0f);
  const float image_height = image_width;
  const ImVec2 image_size(image_width, image_height);
  const float item_height = (style.FramePadding.y * 2.0f) + image_height + title_spacing + g_medium_font->FontSize;
  const ImVec2 item_size(item_width, item_height);
  const u32 grid_count_x = static_cast<u32>(std::floor(ImGui::GetWindowWidth() / item_width_with_spacing));
  const float start_x =
    (static_cast<float>(ImGui::GetWindowWidth()) - (item_width_with_spacing * static_cast<float>(grid_count_x))) * 0.5f;

  SmallString draw_title;

  u32 grid_x = 0;
  ImGui::SetCursorPos(ImVec2(start_x, 0.0f));
  for (const GameList::Entry* entry : s_game_list_sorted_entries)
  {
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    if (window->SkipItems)
      continue;

    const ImGuiID id = window->GetID(entry->path.c_str(), entry->path.c_str() + entry->path.length());
    const ImVec2 pos(window->DC.CursorPos);
    ImRect bb(pos, pos + item_size);
    ImGui::ItemSize(item_size);
    if (ImGui::ItemAdd(bb, id))
    {
      bool held;
      bool hovered;
      bool pressed = ImGui::ButtonBehavior(bb, id, &hovered, &held, 0);
      if (hovered)
      {
        const ImU32 col = ImGui::GetColorU32(held ? ImGuiCol_ButtonActive : ImGuiCol_ButtonHovered, 1.0f);

        const float t = static_cast<float>(std::min(std::abs(std::sin(ImGui::GetTime() * 0.75) * 1.1), 1.0));
        ImGui::PushStyleColor(ImGuiCol_Border, ImGui::GetColorU32(ImGuiCol_Border, t));

        ImGuiFullscreen::DrawMenuButtonFrame(bb.Min, bb.Max, col, true, 0.0f);

        ImGui::PopStyleColor();
      }

      bb.Min += style.FramePadding;
      bb.Max -= style.FramePadding;

      GPUTexture* const cover_texture = GetGameListCover(entry);
      const ImRect image_rect(
        CenterImage(ImRect(bb.Min, bb.Min + image_size), ImVec2(static_cast<float>(cover_texture->GetWidth()),
                                                                static_cast<float>(cover_texture->GetHeight()))));

      ImGui::GetWindowDrawList()->AddImage(cover_texture, image_rect.Min, image_rect.Max, ImVec2(0.0f, 0.0f),
                                           ImVec2(1.0f, 1.0f), IM_COL32(255, 255, 255, 255));

      const ImRect title_bb(ImVec2(bb.Min.x, bb.Min.y + image_height + title_spacing), bb.Max);
      const std::string_view title(
        std::string_view(entry->title).substr(0, (entry->title.length() > 31) ? 31 : std::string_view::npos));
      draw_title.format("{}{}", title, (title.length() == entry->title.length()) ? "" : "...");
      ImGui::PushFont(g_medium_font);
      ImGui::RenderTextClipped(title_bb.Min, title_bb.Max, draw_title.c_str(), draw_title.end_ptr(), nullptr,
                               ImVec2(0.5f, 0.0f), &title_bb);
      ImGui::PopFont();

      if (pressed)
      {
        HandleGameListActivate(entry);
      }
      else if (hovered &&
               (ImGui::IsItemClicked(ImGuiMouseButton_Right) || ImGui::IsKeyPressed(ImGuiKey_NavGamepadMenu, false) ||
                ImGui::IsKeyPressed(ImGuiKey_F3, false)))
      {
        HandleGameListOptions(entry);
      }
    }

    grid_x++;
    if (grid_x == grid_count_x)
    {
      grid_x = 0;
      ImGui::SetCursorPosX(start_x);
      ImGui::SetCursorPosY(ImGui::GetCursorPosY() + item_spacing);
    }
    else
    {
      ImGui::SameLine(start_x + static_cast<float>(grid_x) * (item_width + item_spacing));
    }
  }

  EndMenuButtons();
  EndFullscreenWindow();
}

void FullscreenUI::HandleGameListActivate(const GameList::Entry* entry)
{
  if (!GetArcadeGameForEntry(entry))
  {
    ShowToast({}, FSUI_CSTR("This library entry is not a recognized ArcadeDuck set."));
    return;
  }

  const GameList::Entry resolved = GameList::ResolveDefaultVersion(*entry);
  if (!OpenLoadStateSelectorForGameResume(&resolved))
    DoStartPath(resolved.path, {}, resolved.serial);
}

void FullscreenUI::HandleGameListOptions(const GameList::Entry* entry)
{
  const Arcade::Database::GameDefinition* game = GetArcadeGameForEntry(entry);
  if (!game)
    return;
  const GameList::Entry resolved = GameList::ResolveDefaultVersion(*entry);
  const bool supports_save_states = ArcadeGameSupportsSaveStates(GetArcadeGameForEntry(&resolved));

  struct CloneLaunchOption
  {
    std::string path;
    std::string game_id;
  };

  std::vector<CloneLaunchOption> clone_launch_options;
  const std::string start_label =
    resolved.serial == entry->serial ? std::string(FSUI_ICONSTR(ICON_FA_PLAY_CIRCLE, "Start Arcade Set")) :
                                      fmt::format("{} {}", ICON_FA_PLAY_CIRCLE,
                                                  fmt::format(FSUI_FSTR("Start Arcade Set ({})"), resolved.serial));
  ImGuiFullscreen::ChoiceDialogOptions options = {
    {FSUI_ICONSTR(ICON_FA_WRENCH, "Set Properties"), false},
    {FSUI_ICONSTR(ICON_FA_FOLDER_OPEN, "Open Containing Directory"), false},
    {FSUI_ICONSTR(ICON_FA_PLAY, "Resume Arcade Set"), false},
    {FSUI_ICONSTR(ICON_FA_UNDO, "Load State"), false},
    {start_label, false},
  };

  const std::string default_version =
    game->parent.empty() ? GameList::GetDefaultVersionForPath(entry->path) : std::string();
  const Arcade::Database::SystemDefinition* const system = Arcade::Database::GetSystem(game->system_id);
  if (game->parent.empty() && system && Arcade::MachineHandlerSupportsSplitMergedSets(system->machine_handler))
  {
    for (const Arcade::Database::GameDefinition* const clone : Arcade::Database::GetClones(game->id))
    {
      std::string clone_path = GameList::GetCloneLaunchPath(*entry, clone->id);
      if (clone_path.empty())
        continue;

      std::string label = clone->title;
      if (!clone->region.empty())
        label.append(fmt::format(" - {}", clone->region));
      if (!clone->revision.empty())
        label.append(fmt::format(" - {}", clone->revision));
      label.append(fmt::format(" [{}]", clone->id));
      options.emplace_back(fmt::format("{} Start Clone: {}", ICON_FA_PLAY_CIRCLE, label), false);
      options.emplace_back(fmt::format("{} Clone Properties: {}", ICON_FA_WRENCH, label), false);
      options.emplace_back(
        fmt::format("{} {}", ICON_FA_PLAY_CIRCLE, fmt::format(FSUI_FSTR("Set Default Version: {}"), label)),
        clone->id == default_version);
      clone_launch_options.push_back({std::move(clone_path), clone->id});
    }
  }

  const s32 clone_options_end = static_cast<s32>(options.size());
  s32 default_parent_index = -1;
  s32 start_parent_index = -1;
  if (!clone_launch_options.empty() || !default_version.empty())
  {
    default_parent_index = static_cast<s32>(options.size());
    options.emplace_back(FSUI_ICONSTR(ICON_FA_PLAY_CIRCLE, "Set Default Version: Parent Version"),
                         default_version.empty());
  }
  if (!default_version.empty())
  {
    start_parent_index = static_cast<s32>(options.size());
    options.emplace_back(FSUI_ICONSTR(ICON_FA_PLAY_CIRCLE, "Start Parent Version"), false);
  }

  const s32 reset_play_time_index = static_cast<s32>(options.size());
  options.emplace_back(FSUI_ICONSTR(ICON_FA_FOLDER_MINUS, "Reset Play Time"), false);
  const s32 close_menu_index = static_cast<s32>(options.size());
  options.emplace_back(FSUI_ICONSTR(ICON_FA_WINDOW_CLOSE, "Close Menu"), false);

  OpenChoiceDialog(
    game->title.c_str(), false, std::move(options),
    [entry_path = entry->path, set_name = game->id, resolved, supports_save_states,
     clone_launch_options = std::move(clone_launch_options), clone_options_end, default_parent_index,
     start_parent_index, reset_play_time_index, close_menu_index](s32 index, const std::string&, bool) mutable {
      if (index < 0)
        return;
      switch (index)
      {
        case 0:
          SwitchToGameSettingsForPath(entry_path);
          break;
        case 1:
          ExitFullscreenAndOpenURL(Path::CreateFileURL(Path::GetDirectory(entry_path)));
          break;
        case 2:
          if (supports_save_states)
            DoStartPath(resolved.path, System::GetGameSaveStateFileName(resolved.serial, -1), resolved.serial);
          else
            ShowToast({}, System::GetSaveStateUnsupportedMessage());
          break;
        case 3:
          OpenLoadStateSelectorForGame(&resolved);
          break;
        case 4:
          DoStartPath(resolved.path, {}, resolved.serial);
          break;
        default:
          if (index >= 5 && index < clone_options_end)
          {
            const size_t clone_option = static_cast<size_t>(index - 5);
            CloneLaunchOption& clone = clone_launch_options[clone_option / 3];
            if ((clone_option % 3) == 0)
              DoStartPath(std::move(clone.path), {}, std::move(clone.game_id));
            else if ((clone_option % 3) == 1)
              SwitchToGameSettingsForSet(clone.game_id, clone.path);
            else if (!GameList::SaveDefaultVersionForPath(entry_path, clone.game_id))
              ShowToast({}, FSUI_CSTR("Failed to save default version."));
          }
          else if (index == default_parent_index)
          {
            if (!GameList::SaveDefaultVersionForPath(entry_path, {}))
              ShowToast({}, FSUI_CSTR("Failed to save default version."));
          }
          else if (index == start_parent_index)
          {
            DoStartPath(entry_path, {}, set_name);
          }
          else if (index == reset_play_time_index)
          {
            GameList::ClearPlayedTimeForSerial(set_name);
          }
          else if (index != close_menu_index)
          {
            return;
          }
          break;
      }

      CloseChoiceDialog();
    });
}

void FullscreenUI::DrawGameListSettingsPage()
{
  SettingsInterface* bsi = GetEditingSettingsInterface(false);

  BeginMenuButtons();

  MenuHeading(FSUI_CSTR("Content Directories"));
  if (MenuButton(FSUI_ICONSTR(ICON_FA_FOLDER_PLUS, "Add Content Directory"),
                 FSUI_CSTR("Adds a directory containing arcade games or supporting media.")))
  {
    OpenFileSelector(FSUI_ICONSTR(ICON_FA_FOLDER_PLUS, "Add Content Directory"), true, [](const std::string& dir) {
      if (!dir.empty())
      {
        auto lock = Host::GetSettingsLock();
        SettingsInterface* bsi = Host::Internal::GetBaseSettingsLayer();

        bsi->AddToStringList("GameList", "RecursivePaths", dir.c_str());
        bsi->RemoveFromStringList("GameList", "Paths", dir.c_str());
        SetSettingsChanged(bsi);
        PopulateGameListDirectoryCache(bsi);
        Host::RefreshGameListAsync(false);
      }

      CloseFileSelector();
    });
  }

  for (const auto& it : s_game_list_directories_cache)
  {
    if (MenuButton(SmallString::from_format(ICON_FA_FOLDER " {}", it.first),
                   it.second ? FSUI_CSTR("Scanning Subdirectories") : FSUI_CSTR("Not Scanning Subdirectories")))
    {
      ImGuiFullscreen::ChoiceDialogOptions options = {
        {FSUI_ICONSTR(ICON_FA_FOLDER_OPEN, "Open in File Browser"), false},
        {it.second ? (FSUI_ICONSTR(ICON_FA_FOLDER_MINUS, "Disable Subdirectory Scanning")) :
                     (FSUI_ICONSTR(ICON_FA_FOLDER_PLUS, "Enable Subdirectory Scanning")),
         false},
        {FSUI_ICONSTR(ICON_FA_TIMES, "Remove From List"), false},
        {FSUI_ICONSTR(ICON_FA_WINDOW_CLOSE, "Close Menu"), false},
      };

      OpenChoiceDialog(it.first.c_str(), false, std::move(options),
                       [dir = it.first, recursive = it.second](s32 index, const std::string& title, bool checked) {
                         if (index < 0)
                           return;

                         if (index == 0)
                         {
                           // Open in file browser
                           ExitFullscreenAndOpenURL(Path::CreateFileURL(dir));
                         }
                         else if (index == 1)
                         {
                           // toggle subdirectory scanning
                           {
                             auto lock = Host::GetSettingsLock();
                             SettingsInterface* bsi = Host::Internal::GetBaseSettingsLayer();
                             if (!recursive)
                             {
                               bsi->RemoveFromStringList("GameList", "Paths", dir.c_str());
                               bsi->AddToStringList("GameList", "RecursivePaths", dir.c_str());
                             }
                             else
                             {
                               bsi->RemoveFromStringList("GameList", "RecursivePaths", dir.c_str());
                               bsi->AddToStringList("GameList", "Paths", dir.c_str());
                             }

                             SetSettingsChanged(bsi);
                             PopulateGameListDirectoryCache(bsi);
                           }

                           Host::RefreshGameListAsync(false);
                         }
                         else if (index == 2)
                         {
                           // remove from list
                           auto lock = Host::GetSettingsLock();
                           SettingsInterface* bsi = Host::Internal::GetBaseSettingsLayer();
                           bsi->RemoveFromStringList("GameList", "Paths", dir.c_str());
                           bsi->RemoveFromStringList("GameList", "RecursivePaths", dir.c_str());
                           SetSettingsChanged(bsi);
                           PopulateGameListDirectoryCache(bsi);
                           Host::RefreshGameListAsync(false);
                         }

                         CloseChoiceDialog();
                       });
    }
  }

  MenuHeading(FSUI_CSTR("List Settings"));
  {
    static constexpr const char* view_types[] = {FSUI_NSTR("Game Grid"), FSUI_NSTR("Game List")};
    static constexpr const char* sort_types[] = {
      FSUI_NSTR("Title"),        FSUI_NSTR("Set Name"),    FSUI_NSTR("Manufacturer"), FSUI_NSTR("Release Year"),
      FSUI_NSTR("Genre"),        FSUI_NSTR("Arcade System"), FSUI_NSTR("Controllers"), FSUI_NSTR("Time Played"),
      FSUI_NSTR("Last Played")};

    DrawIntListSetting(bsi, FSUI_ICONSTR(ICON_FA_BORDER_ALL, "Default View"),
                       FSUI_CSTR("Selects the view that the game list will open to."), "Main",
                       "DefaultFullscreenUIGameView", 0, view_types, std::size(view_types), true);
    DrawIntListSetting(bsi, FSUI_ICONSTR(ICON_FA_SORT, "Sort By"),
                       FSUI_CSTR("Determines that field that the game list will be sorted by."), "Main",
                       "FullscreenUIGameSort", 0, sort_types, std::size(sort_types), true);
    DrawToggleSetting(
      bsi, FSUI_ICONSTR(ICON_FA_SORT_ALPHA_DOWN, "Sort Reversed"),
      FSUI_CSTR("Reverses the game list sort order from the default (usually ascending to descending)."), "Main",
      "FullscreenUIGameSortReverse", false);
  }

  MenuHeading(FSUI_CSTR("Artwork Settings"));
  {
    DrawFolderSetting(bsi, FSUI_ICONSTR(ICON_FA_FOLDER, "Covers Directory"), "Folders", "Covers", EmuFolders::Covers);
    if (MenuButton(FSUI_ICONSTR(ICON_FA_DOWNLOAD, "Download Artwork"),
                   FSUI_CSTR("Downloads curated ArcadeDuck artwork and lets you choose Clear Logo, 2D Box, or 3D Box.")))
    {
      Host::OnCoverDownloaderOpenRequested();
    }
  }

  MenuHeading(FSUI_CSTR("Operations"));
  {
    if (MenuButton(FSUI_ICONSTR(ICON_FA_SEARCH, "Scan For New Games"),
                   FSUI_CSTR("Identifies any new files added to the game directories.")))
    {
      Host::RefreshGameListAsync(false);
    }
    if (MenuButton(FSUI_ICONSTR(ICON_FA_SEARCH_PLUS, "Rescan All Games"),
                   FSUI_CSTR("Forces a full rescan of all games previously identified.")))
    {
      Host::RefreshGameListAsync(true);
    }
  }

  EndMenuButtons();
}

void FullscreenUI::SwitchToGameList()
{
  s_current_main_window = MainWindowType::GameList;
  s_game_list_view = static_cast<GameListView>(Host::GetBaseIntSettingValue("Main", "DefaultFullscreenUIGameView", 0));
  {
    auto lock = Host::GetSettingsLock();
    PopulateGameListDirectoryCache(Host::Internal::GetBaseSettingsLayer());
  }
  QueueResetFocus(FocusResetType::ViewChanged);
}

GPUTexture* FullscreenUI::GetGameListCover(const GameList::Entry* entry)
{
  // lookup and grab cover image
  auto cover_it = s_cover_image_map.find(entry->path);
  if (cover_it == s_cover_image_map.end())
  {
    std::string cover_path(GameList::GetCoverImagePathForEntry(entry));
    cover_it = s_cover_image_map.emplace(entry->path, std::move(cover_path)).first;
  }

  GPUTexture* tex = (!cover_it->second.empty()) ? GetCachedTextureAsync(cover_it->second.c_str()) : nullptr;
  return tex ? tex : s_fallback_arcade_texture.get();
}

GPUTexture* FullscreenUI::GetCoverForCurrentGame()
{
  auto lock = GameList::GetLock();

  const GameList::Entry* entry = GameList::GetEntryForPath(System::GetDiscPath());
  if (!entry)
    return s_fallback_arcade_texture.get();

  return GetGameListCover(entry);
}

//////////////////////////////////////////////////////////////////////////
// Overlays
//////////////////////////////////////////////////////////////////////////

void FullscreenUI::OpenAboutWindow()
{
  s_about_window_open = true;
}

void FullscreenUI::ExitFullscreenAndOpenURL(std::string_view url)
{
  Host::RunOnCPUThread([url = std::string(url)]() {
    if (Host::IsFullscreen())
      Host::SetFullscreen(false);

    Host::OpenURL(url);
  });
}

void FullscreenUI::CopyTextToClipboard(std::string title, std::string_view text)
{
  if (Host::CopyTextToClipboard(text))
    ShowToast(std::string(), std::move(title));
  else
    ShowToast(std::string(), FSUI_STR("Failed to copy text to clipboard."));
}

void FullscreenUI::DrawAboutWindow()
{
  ImGui::SetNextWindowSize(LayoutScale(1000.0f, 540.0f));
  ImGui::SetNextWindowPos(ImGui::GetIO().DisplaySize * 0.5f, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
  ImGui::OpenPopup(FSUI_CSTR("About ArcadeDuck"));

  ImGui::PushFont(g_large_font);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, LayoutScale(10.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, LayoutScale(30.0f, 30.0f));

  if (ImGui::BeginPopupModal(FSUI_CSTR("About ArcadeDuck"), &s_about_window_open,
                             ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize))
  {
    ImGui::TextWrapped("%s",
                       FSUI_CSTR("ArcadeDuck is a free and open-source emulator for supported arcade systems."));
    ImGui::NewLine();
    ImGui::TextWrapped(FSUI_CSTR("Version: %s"), g_scm_version_str);
    ImGui::NewLine();
    ImGui::TextWrapped(
      "%s", FSUI_CSTR("Duck icon by icons8 (https://icons8.com/icon/74847/platforms.undefined.short-title)"));
    ImGui::NewLine();

    BeginMenuButtons();
    if (ActiveButton(FSUI_ICONSTR(ICON_FA_GLOBE, "GitHub Repository"), false))
      ExitFullscreenAndOpenURL("https://github.com/StillJC/ArcadeDuck");
    if (ActiveButton(FSUI_ICONSTR(ICON_FA_COMMENT, "Support"), false))
      ExitFullscreenAndOpenURL("https://discord.gg/fQ9HvgKCg");
    if (ActiveButton(FSUI_ICONSTR(ICON_FA_PEOPLE_CARRY, "Contributor List"), false))
      ExitFullscreenAndOpenURL("https://github.com/StillJC/ArcadeDuck/blob/main/CONTRIBUTORS.md");

    if (ActiveButton(FSUI_ICONSTR(ICON_FA_WINDOW_CLOSE, "Close"), false) || WantsToCloseMenu())
    {
      ImGui::CloseCurrentPopup();
      s_about_window_open = false;
    }
    else
    {
      SetStandardSelectionFooterText(true);
    }

    EndMenuButtons();

    ImGui::EndPopup();
  }

  ImGui::PopStyleVar(2);
  ImGui::PopFont();
}

void FullscreenUI::OpenAchievementsWindow()
{
  if (!Achievements::IsActive())
  {
    Host::AddKeyedOSDMessage("achievements_disabled", FSUI_STR("Achievements are not enabled."),
                             Host::OSD_INFO_DURATION);
    return;
  }

  if (!System::IsValid() || !Initialize())
    return;

  if (!Achievements::HasAchievements() || !Achievements::PrepareAchievementsWindow())
  {
    ShowToast(std::string(), FSUI_STR("This game has no achievements."));
    return;
  }

  if (s_current_main_window != MainWindowType::PauseMenu)
  {
    PauseForMenuOpen(false);
    ForceKeyNavEnabled();
  }

  s_current_main_window = MainWindowType::Achievements;
  QueueResetFocus(FocusResetType::ViewChanged);
  FixStateIfPaused();
}

bool FullscreenUI::IsAchievementsWindowOpen()
{
  return (s_current_main_window == MainWindowType::Achievements);
}

void FullscreenUI::OpenLeaderboardsWindow()
{
  if (!Achievements::IsActive())
  {
    Host::AddKeyedOSDMessage("achievements_disabled", FSUI_STR("Leaderboards are not enabled."),
                             Host::OSD_INFO_DURATION);
    return;
  }

  if (!System::IsValid() || !Initialize())
    return;

  if (!Achievements::HasLeaderboards() || !Achievements::PrepareLeaderboardsWindow())
  {
    ShowToast(std::string(), FSUI_STR("This game has no leaderboards."));
    return;
  }

  if (s_current_main_window != MainWindowType::PauseMenu)
  {
    PauseForMenuOpen(false);
    ForceKeyNavEnabled();
  }

  s_current_main_window = MainWindowType::Leaderboards;
  QueueResetFocus(FocusResetType::ViewChanged);
  FixStateIfPaused();
}

bool FullscreenUI::IsLeaderboardsWindowOpen()
{
  return (s_current_main_window == MainWindowType::Leaderboards);
}


/////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Translation String Area
// To avoid having to type T_RANSLATE("FullscreenUI", ...) everywhere, we use the shorter macros at the top
// of the file, then preprocess and generate a bunch of noops here to define the strings. Sadly that means
// the view in Linguist is gonna suck, but you can search the file for the string for more context.
/////////////////////////////////////////////////////////////////////////////////////////////////////////////

#if 0
// TRANSLATION-STRING-AREA-BEGIN
TRANSLATE_NOOP("FullscreenUI", "%.2f Seconds");
TRANSLATE_NOOP("FullscreenUI", "%d Frames");
TRANSLATE_NOOP("FullscreenUI", "%d dB");
TRANSLATE_NOOP("FullscreenUI", "%d frames");
TRANSLATE_NOOP("FullscreenUI", "%d ms");
TRANSLATE_NOOP("FullscreenUI", "-");
TRANSLATE_NOOP("FullscreenUI", "1 Frame");
TRANSLATE_NOOP("FullscreenUI", "10 Frames");
TRANSLATE_NOOP("FullscreenUI", "100% [60 FPS (NTSC) / 50 FPS (PAL)]");
TRANSLATE_NOOP("FullscreenUI", "1000% [600 FPS (NTSC) / 500 FPS (PAL)]");
TRANSLATE_NOOP("FullscreenUI", "10x");
TRANSLATE_NOOP("FullscreenUI", "11x");
TRANSLATE_NOOP("FullscreenUI", "125% [75 FPS (NTSC) / 62 FPS (PAL)]");
TRANSLATE_NOOP("FullscreenUI", "12x");
TRANSLATE_NOOP("FullscreenUI", "13x");
TRANSLATE_NOOP("FullscreenUI", "14x");
TRANSLATE_NOOP("FullscreenUI", "150% [90 FPS (NTSC) / 75 FPS (PAL)]");
TRANSLATE_NOOP("FullscreenUI", "15x");
TRANSLATE_NOOP("FullscreenUI", "16x");
TRANSLATE_NOOP("FullscreenUI", "175% [105 FPS (NTSC) / 87 FPS (PAL)]");
TRANSLATE_NOOP("FullscreenUI", "1x");
TRANSLATE_NOOP("FullscreenUI", "2 Frames");
TRANSLATE_NOOP("FullscreenUI", "20% [12 FPS (NTSC) / 10 FPS (PAL)]");
TRANSLATE_NOOP("FullscreenUI", "200% [120 FPS (NTSC) / 100 FPS (PAL)]");
TRANSLATE_NOOP("FullscreenUI", "250% [150 FPS (NTSC) / 125 FPS (PAL)]");
TRANSLATE_NOOP("FullscreenUI", "2x");
TRANSLATE_NOOP("FullscreenUI", "3 Frames");
TRANSLATE_NOOP("FullscreenUI", "30% [18 FPS (NTSC) / 15 FPS (PAL)]");
TRANSLATE_NOOP("FullscreenUI", "300% [180 FPS (NTSC) / 150 FPS (PAL)]");
TRANSLATE_NOOP("FullscreenUI", "350% [210 FPS (NTSC) / 175 FPS (PAL)]");
TRANSLATE_NOOP("FullscreenUI", "3x (for 720p)");
TRANSLATE_NOOP("FullscreenUI", "4 Frames");
TRANSLATE_NOOP("FullscreenUI", "40% [24 FPS (NTSC) / 20 FPS (PAL)]");
TRANSLATE_NOOP("FullscreenUI", "400% [240 FPS (NTSC) / 200 FPS (PAL)]");
TRANSLATE_NOOP("FullscreenUI", "450% [270 FPS (NTSC) / 225 FPS (PAL)]");
TRANSLATE_NOOP("FullscreenUI", "4x");
TRANSLATE_NOOP("FullscreenUI", "5 Frames");
TRANSLATE_NOOP("FullscreenUI", "50% [30 FPS (NTSC) / 25 FPS (PAL)]");
TRANSLATE_NOOP("FullscreenUI", "500% [300 FPS (NTSC) / 250 FPS (PAL)]");
TRANSLATE_NOOP("FullscreenUI", "5x (for 1080p)");
TRANSLATE_NOOP("FullscreenUI", "6 Frames");
TRANSLATE_NOOP("FullscreenUI", "60% [36 FPS (NTSC) / 30 FPS (PAL)]");
TRANSLATE_NOOP("FullscreenUI", "600% [360 FPS (NTSC) / 300 FPS (PAL)]");
TRANSLATE_NOOP("FullscreenUI", "6x (for 1440p)");
TRANSLATE_NOOP("FullscreenUI", "7 Frames");
TRANSLATE_NOOP("FullscreenUI", "70% [42 FPS (NTSC) / 35 FPS (PAL)]");
TRANSLATE_NOOP("FullscreenUI", "700% [420 FPS (NTSC) / 350 FPS (PAL)]");
TRANSLATE_NOOP("FullscreenUI", "7x");
TRANSLATE_NOOP("FullscreenUI", "8 Frames");
TRANSLATE_NOOP("FullscreenUI", "80% [48 FPS (NTSC) / 40 FPS (PAL)]");
TRANSLATE_NOOP("FullscreenUI", "800% [480 FPS (NTSC) / 400 FPS (PAL)]");
TRANSLATE_NOOP("FullscreenUI", "8x");
TRANSLATE_NOOP("FullscreenUI", "9 Frames");
TRANSLATE_NOOP("FullscreenUI", "90% [54 FPS (NTSC) / 45 FPS (PAL)]");
TRANSLATE_NOOP("FullscreenUI", "900% [540 FPS (NTSC) / 450 FPS (PAL)]");
TRANSLATE_NOOP("FullscreenUI", "9x (for 4K)");
TRANSLATE_NOOP("FullscreenUI", "A resume save state created at %s was found.\n\nDo you want to load this save and continue?");
TRANSLATE_NOOP("FullscreenUI", "ASIO Buffer Size");
TRANSLATE_NOOP("FullscreenUI", "About");
TRANSLATE_NOOP("FullscreenUI", "About ArcadeDuck");
TRANSLATE_NOOP("FullscreenUI", "Accept this game's button and panel bindings alongside the cabinet.");
TRANSLATE_NOOP("FullscreenUI", "Accept this game's button bindings alongside the cabinet. Turntables and sliders always come from the cabinet while BT5 I/O is enabled.");
TRANSLATE_NOOP("FullscreenUI", "Account");
TRANSLATE_NOOP("FullscreenUI", "Accurate Blending");
TRANSLATE_NOOP("FullscreenUI", "Achievement Notifications");
TRANSLATE_NOOP("FullscreenUI", "Achievements");
TRANSLATE_NOOP("FullscreenUI", "Achievements are not enabled.");
TRANSLATE_NOOP("FullscreenUI", "Active Profile: {}");
TRANSLATE_NOOP("FullscreenUI", "Add Content Directory");
TRANSLATE_NOOP("FullscreenUI", "Add Shader");
TRANSLATE_NOOP("FullscreenUI", "Adds a directory containing arcade games or supporting media.");
TRANSLATE_NOOP("FullscreenUI", "Adds a new shader to the chain.");
TRANSLATE_NOOP("FullscreenUI", "Adjusts arcade playback level relative to ArcadeDuck's cabinet-normalized default. 0 dB is the normal level; use negative or positive trim for quieter or louder playback.");
TRANSLATE_NOOP("FullscreenUI", "Adjusts emulation speed so the arcade display refresh rate matches the host when VSync is enabled.");
TRANSLATE_NOOP("FullscreenUI", "Adjusts texture coordinates to reduce seams at higher internal resolutions. It is disabled by default because it can break effects in some games.");
TRANSLATE_NOOP("FullscreenUI", "Advanced");
TRANSLATE_NOOP("FullscreenUI", "All Time: {}");
TRANSLATE_NOOP("FullscreenUI", "Allow Modified Game Files");
TRANSLATE_NOOP("FullscreenUI", "Allow Standard Input Bindings");
TRANSLATE_NOOP("FullscreenUI", "Allows arcade games to run ROM and CHD files whose checksums do not match the original game data. Modified game files are not supported.");
TRANSLATE_NOOP("FullscreenUI", "An error occurred while deleting empty game settings:\n{}");
TRANSLATE_NOOP("FullscreenUI", "An error occurred while saving game settings:\n{}");
TRANSLATE_NOOP("FullscreenUI", "Apply");
TRANSLATE_NOOP("FullscreenUI", "Arcade Control Profile");
TRANSLATE_NOOP("FullscreenUI", "Arcade Firmware");
TRANSLATE_NOOP("FullscreenUI", "Arcade Firmware Directory");
TRANSLATE_NOOP("FullscreenUI", "Arcade Gain Adjustment");
TRANSLATE_NOOP("FullscreenUI", "Arcade Port {}");
TRANSLATE_NOOP("FullscreenUI", "Arcade Port {} Controller");
TRANSLATE_NOOP("FullscreenUI", "Arcade Port {} Layout");
TRANSLATE_NOOP("FullscreenUI", "Arcade Port {} Physical Device");
TRANSLATE_NOOP("FullscreenUI", "Arcade Port {} Pointer Mode");
TRANSLATE_NOOP("FullscreenUI", "Arcade Set");
TRANSLATE_NOOP("FullscreenUI", "Arcade System");
TRANSLATE_NOOP("FullscreenUI", "Arcade System: %s");
TRANSLATE_NOOP("FullscreenUI", "Arcade control settings reset to default.");
TRANSLATE_NOOP("FullscreenUI", "Arcade metadata is unavailable for this set.");
TRANSLATE_NOOP("FullscreenUI", "Arcade system copied to clipboard.");
TRANSLATE_NOOP("FullscreenUI", "ArcadeDuck is a free and open-source emulator for supported arcade systems.");
TRANSLATE_NOOP("FullscreenUI", "Are you sure you want to clear the current post-processing chain? All configuration will be lost.");
TRANSLATE_NOOP("FullscreenUI", "Artwork Settings");
TRANSLATE_NOOP("FullscreenUI", "Aspect Ratio");
TRANSLATE_NOOP("FullscreenUI", "Attempts to preserve thin polygon lines when rendering above native resolution. It is unnecessary at 1x Native and is disabled by default.");
TRANSLATE_NOOP("FullscreenUI", "Audio");
TRANSLATE_NOOP("FullscreenUI", "Audio Backend");
TRANSLATE_NOOP("FullscreenUI", "Audio Control");
TRANSLATE_NOOP("FullscreenUI", "Automatic based on window size");
TRANSLATE_NOOP("FullscreenUI", "Automatically switches to fullscreen mode when the program is started.");
TRANSLATE_NOOP("FullscreenUI", "Avoids calls to C++ code, significantly speeding up the recompiler.");
TRANSLATE_NOOP("FullscreenUI", "Back");
TRANSLATE_NOOP("FullscreenUI", "Back To Pause Menu");
TRANSLATE_NOOP("FullscreenUI", "Backend Settings");
TRANSLATE_NOOP("FullscreenUI", "Behavior");
TRANSLATE_NOOP("FullscreenUI", "Bezels Directory");
TRANSLATE_NOOP("FullscreenUI", "Board configuration is selected by the arcade database.");
TRANSLATE_NOOP("FullscreenUI", "Borderless Fullscreen");
TRANSLATE_NOOP("FullscreenUI", "Bug reports involving modified game files will not be accepted. All reported issues must be reproducible using original, unmodified game files with this option disabled.");
TRANSLATE_NOOP("FullscreenUI", "Cabinet I/O");
TRANSLATE_NOOP("FullscreenUI", "Chart Timing Offset");
TRANSLATE_NOOP("FullscreenUI", "Drive the cabinet through a Bemanitools 5 I/O library for this game. Changes apply the next time the game starts.");
TRANSLATE_NOOP("FullscreenUI", "Enable Bemanitools 5 (BT5) I/O");
TRANSLATE_NOOP("FullscreenUI", "Enable Cabinet Display");
TRANSLATE_NOOP("FullscreenUI", "Enable Cabinet Lighting");
TRANSLATE_NOOP("FullscreenUI", "Enable Raw Input Keyboard");
TRANSLATE_NOOP("FullscreenUI", "Enabled");
TRANSLATE_NOOP("FullscreenUI", "Enabling this option allows ArcadeDuck to run modified ROM and CHD files that do not match the original game data.");
TRANSLATE_NOOP("FullscreenUI", "Holds a press or release that is too quick for the game to see until the next frame. This lengthens short presses and short gaps, and can change how presses of different buttons overlap. Does not apply to Bemanitools cabinet inputs.");
TRANSLATE_NOOP("FullscreenUI", "I Understand, Enable Anyway");
TRANSLATE_NOOP("FullscreenUI", "I/O Library");
TRANSLATE_NOOP("FullscreenUI", "Mapped Axis");
TRANSLATE_NOOP("FullscreenUI", "Browse and launch recognized arcade sets from your library.");
TRANSLATE_NOOP("FullscreenUI", "Buffer Size");
TRANSLATE_NOOP("FullscreenUI", "Bypasses optional Windows audio signal processing when Cubeb is using WASAPI. RAW remains shared mode; it does not enable exclusive output or change ArcadeDuck's Low Latency target.");
TRANSLATE_NOOP("FullscreenUI", "CPU Emulation");
TRANSLATE_NOOP("FullscreenUI", "CPU Mode");
TRANSLATE_NOOP("FullscreenUI", "Cache Directory");
TRANSLATE_NOOP("FullscreenUI", "Cancel");
TRANSLATE_NOOP("FullscreenUI", "Capture");
TRANSLATE_NOOP("FullscreenUI", "Change Page");
TRANSLATE_NOOP("FullscreenUI", "Change Selection");
TRANSLATE_NOOP("FullscreenUI", "Change Value");
TRANSLATE_NOOP("FullscreenUI", "Change View");
TRANSLATE_NOOP("FullscreenUI", "Changes settings for the application.");
TRANSLATE_NOOP("FullscreenUI", "Cheat List");
TRANSLATE_NOOP("FullscreenUI", "Modified game files may cause unexpected behavior, crashes, or other compatibility issues.");
TRANSLATE_NOOP("FullscreenUI", "No MAME cheats are available for this arcade set.");
TRANSLATE_NOOP("FullscreenUI", "Chooses the language used for UI elements.");
TRANSLATE_NOOP("FullscreenUI", "Clean Boot");
TRANSLATE_NOOP("FullscreenUI", "Clear Settings");
TRANSLATE_NOOP("FullscreenUI", "Clear Shaders");
TRANSLATE_NOOP("FullscreenUI", "Clears a shader from the chain.");
TRANSLATE_NOOP("FullscreenUI", "Clears all settings set for this arcade set.");
TRANSLATE_NOOP("FullscreenUI", "Clears shared arcade port configuration and bindings.");
TRANSLATE_NOOP("FullscreenUI", "Clears the mask/transparency bit in VRAM write dumps.");
TRANSLATE_NOOP("FullscreenUI", "Close");
TRANSLATE_NOOP("FullscreenUI", "Close Menu");
TRANSLATE_NOOP("FullscreenUI", "Completely exits the application, returning you to your desktop.");
TRANSLATE_NOOP("FullscreenUI", "Confirm Power Off");
TRANSLATE_NOOP("FullscreenUI", "Continue the most recent arcade save state.");
TRANSLATE_NOOP("FullscreenUI", "Contributor List");
TRANSLATE_NOOP("FullscreenUI", "Control Layout");
TRANSLATE_NOOP("FullscreenUI", "Controller Type");
TRANSLATE_NOOP("FullscreenUI", "Controller summary copied to clipboard.");
TRANSLATE_NOOP("FullscreenUI", "Controllers");
TRANSLATE_NOOP("FullscreenUI", "Controllers: %s");
TRANSLATE_NOOP("FullscreenUI", "Controls");
TRANSLATE_NOOP("FullscreenUI", "Controls filtering for 3D textures. Nearest-Neighbor preserves the original texture sampling and is the ArcadeDuck default. Smoother filters can blur artwork or create texture seams.");
TRANSLATE_NOOP("FullscreenUI", "Controls filtering for sprites, HUD elements, and other 2D artwork. Nearest-Neighbor is recommended to keep text and overlays sharp.");
TRANSLATE_NOOP("FullscreenUI", "Controls how interlaced video modes are presented. Disabled preserves native behavior and is the default. Enable a deinterlacing method per game when visible combing or flicker requires it.");
TRANSLATE_NOOP("FullscreenUI", "Controls how the final image is resized to the host display. Bilinear (Smooth) is recommended for aspect-correct arcade output and non-square pixels. Nearest-Neighbor is sharper but can produce uneven pixels at non-integer scales.");
TRANSLATE_NOOP("FullscreenUI", "Controls the final scale used by Box downsampling. 1x returns the upscaled image to the original hardware resolution.");
TRANSLATE_NOOP("FullscreenUI", "Controls the physical shape of the displayed image. Auto uses the game or arcade hardware's native presentation rules and is recommended. ArcadeDuck may apply hardware-specific aspect handling when raw pixel dimensions are not the intended display shape.");
TRANSLATE_NOOP("FullscreenUI", "Controls the resolution used for 3D rendering. 1x Native reproduces the original arcade hardware output and is the ArcadeDuck default. Higher values sharpen 3D graphics but can expose rendering errors or change the original appearance.");
TRANSLATE_NOOP("FullscreenUI", "Controls the volume of the audio played on the host when fast forwarding.");
TRANSLATE_NOOP("FullscreenUI", "Controls the volume of the audio played on the host.");
TRANSLATE_NOOP("FullscreenUI", "Controls where the arcade image is placed when aspect-correct borders are required. Center is the ArcadeDuck default.");
TRANSLATE_NOOP("FullscreenUI", "Controls which programmed border areas are shown. All Borders removes inactive borders and is the ArcadeDuck default. Only Overscan Area applies a television-safe crop and may remove boot or game content. None preserves the complete programmed display canvas.");
TRANSLATE_NOOP("FullscreenUI", "Copies the active arcade controls into editable settings for this set.");
TRANSLATE_NOOP("FullscreenUI", "Copies the current global settings to this arcade set.");
TRANSLATE_NOOP("FullscreenUI", "Copies the global arcade control configuration to this set.");
TRANSLATE_NOOP("FullscreenUI", "Copy Global Controls");
TRANSLATE_NOOP("FullscreenUI", "Copy Settings");
TRANSLATE_NOOP("FullscreenUI", "Covers Directory");
TRANSLATE_NOOP("FullscreenUI", "Create");
TRANSLATE_NOOP("FullscreenUI", "Create Game Configuration");
TRANSLATE_NOOP("FullscreenUI", "Create New...");
TRANSLATE_NOOP("FullscreenUI", "Crop Mode");
TRANSLATE_NOOP("FullscreenUI", "Crosshairs Directory");
TRANSLATE_NOOP("FullscreenUI", "Culling Correction");
TRANSLATE_NOOP("FullscreenUI", "Current Game");
TRANSLATE_NOOP("FullscreenUI", "Debugging Settings");
TRANSLATE_NOOP("FullscreenUI", "Default");
TRANSLATE_NOOP("FullscreenUI", "Default View");
TRANSLATE_NOOP("FullscreenUI", "Default: Disabled");
TRANSLATE_NOOP("FullscreenUI", "Default: Enabled");
TRANSLATE_NOOP("FullscreenUI", "Deinterlacing Mode");
TRANSLATE_NOOP("FullscreenUI", "Delete Save");
TRANSLATE_NOOP("FullscreenUI", "Delete State");
TRANSLATE_NOOP("FullscreenUI", "Depth Clear Threshold");
TRANSLATE_NOOP("FullscreenUI", "Desktop Mode");
TRANSLATE_NOOP("FullscreenUI", "Determines how audio is expanded from stereo to surround for supported games.");
TRANSLATE_NOOP("FullscreenUI", "Determines how large the on-screen messages and monitor are.");
TRANSLATE_NOOP("FullscreenUI", "Determines how much latency there is between the audio being picked up by the host API, and played through speakers.");
TRANSLATE_NOOP("FullscreenUI", "Determines how the emulated CPU executes instructions.");
TRANSLATE_NOOP("FullscreenUI", "Determines quality of audio when not running at 100% speed.");
TRANSLATE_NOOP("FullscreenUI", "Determines that field that the game list will be sorted by.");
TRANSLATE_NOOP("FullscreenUI", "Determines the amount of audio buffered before being pulled by the host API.");
TRANSLATE_NOOP("FullscreenUI", "Determines the format that screenshots will be saved/compressed with.");
TRANSLATE_NOOP("FullscreenUI", "Determines the size of screenshots created by ArcadeDuck.");
TRANSLATE_NOOP("FullscreenUI", "Determines whether a prompt will be displayed to confirm shutting down the emulator/game when the hotkey is pressed.");
TRANSLATE_NOOP("FullscreenUI", "Device Settings");
TRANSLATE_NOOP("FullscreenUI", "Disable All Enhancements");
TRANSLATE_NOOP("FullscreenUI", "Disable Interlacing");
TRANSLATE_NOOP("FullscreenUI", "Disable Mailbox Presentation");
TRANSLATE_NOOP("FullscreenUI", "Disable Subdirectory Scanning");
TRANSLATE_NOOP("FullscreenUI", "Disable Window Resizing");
TRANSLATE_NOOP("FullscreenUI", "Disable on 2D Polygons");
TRANSLATE_NOOP("FullscreenUI", "Disabled");
TRANSLATE_NOOP("FullscreenUI", "Disables low-latency mailbox presentation and uses a fallback presentation path. This can increase latency or worsen frame pacing. Leave disabled unless required by a specific GPU driver or display.");
TRANSLATE_NOOP("FullscreenUI", "Display %d");
TRANSLATE_NOOP("FullscreenUI", "Display Route");
TRANSLATE_NOOP("FullscreenUI", "Display Settings");
TRANSLATE_NOOP("FullscreenUI", "Displays popup messages on events such as achievement unlocks and leaderboard submissions.");
TRANSLATE_NOOP("FullscreenUI", "Displays popup messages when starting, submitting, or failing a leaderboard challenge.");
TRANSLATE_NOOP("FullscreenUI", "Double-Click Toggles Fullscreen");
TRANSLATE_NOOP("FullscreenUI", "Download Artwork");
TRANSLATE_NOOP("FullscreenUI", "Downloads curated ArcadeDuck artwork and lets you choose Clear Logo, 2D Box, or 3D Box.");
TRANSLATE_NOOP("FullscreenUI", "Downsampling");
TRANSLATE_NOOP("FullscreenUI", "Downsampling Display Scale");
TRANSLATE_NOOP("FullscreenUI", "Duck icon by icons8 (https://icons8.com/icon/74847/platforms.undefined.short-title)");
TRANSLATE_NOOP("FullscreenUI", "Dump Replaceable VRAM Writes");
TRANSLATE_NOOP("FullscreenUI", "Emulation Speed");
TRANSLATE_NOOP("FullscreenUI", "Enable Achievements");
TRANSLATE_NOOP("FullscreenUI", "Enable DInput");
TRANSLATE_NOOP("FullscreenUI", "Enable Detailed Debug Logging");
TRANSLATE_NOOP("FullscreenUI", "Enable Discord Presence");
TRANSLATE_NOOP("FullscreenUI", "Enable In-Game Overlays");
TRANSLATE_NOOP("FullscreenUI", "Enable Post Processing");
TRANSLATE_NOOP("FullscreenUI", "Enable Recompiler Block Linking");
TRANSLATE_NOOP("FullscreenUI", "Enable Recompiler Memory Exceptions");
TRANSLATE_NOOP("FullscreenUI", "Enable Rewinding");
TRANSLATE_NOOP("FullscreenUI", "Enable SDL Input");
TRANSLATE_NOOP("FullscreenUI", "Enable Subdirectory Scanning");
TRANSLATE_NOOP("FullscreenUI", "Enable System Link");
TRANSLATE_NOOP("FullscreenUI", "Enable VRAM Write Texture Replacement");
TRANSLATE_NOOP("FullscreenUI", "Enable Windows Raw Input");
TRANSLATE_NOOP("FullscreenUI", "Enable XInput");
TRANSLATE_NOOP("FullscreenUI", "Enable debugging when supported by the host's renderer API. Only for developer use.");
TRANSLATE_NOOP("FullscreenUI", "Enables DirectInput devices.");
TRANSLATE_NOOP("FullscreenUI", "Enables SDL controllers and joysticks.");
TRANSLATE_NOOP("FullscreenUI", "Enables XInput controllers.");
TRANSLATE_NOOP("FullscreenUI", "Enables alignment and bus exceptions. Not needed for any known games.");
TRANSLATE_NOOP("FullscreenUI", "Enables developer-level diagnostic logging for troubleshooting. This can substantially increase log volume.");
TRANSLATE_NOOP("FullscreenUI", "Enables more precise frame pacing at the cost of battery life.");
TRANSLATE_NOOP("FullscreenUI", "Enables stable raw mouse and lightgun device identities.");
TRANSLATE_NOOP("FullscreenUI", "Enables the network transport used by supported linked arcade hardware. Leave this disabled for normal single-cabinet operation.");
TRANSLATE_NOOP("FullscreenUI", "Enables the older, less accurate MDEC decoding routines. May be required for old replacement backgrounds to match/load.");
TRANSLATE_NOOP("FullscreenUI", "Enables the replacement of background textures in supported games.");
TRANSLATE_NOOP("FullscreenUI", "Encore Mode");
TRANSLATE_NOOP("FullscreenUI", "Ensures every frame generated is displayed for optimal pacing. Enable for variable refresh displays, such as GSync/FreeSync. Disable if you are having speed or sound issues.");
TRANSLATE_NOOP("FullscreenUI", "Enter Value");
TRANSLATE_NOOP("FullscreenUI", "Enter the IPv4 address of the host machine.");
TRANSLATE_NOOP("FullscreenUI", "Enter the name of the input profile you wish to create.");
TRANSLATE_NOOP("FullscreenUI", "Error");
TRANSLATE_NOOP("FullscreenUI", "Execution Mode");
TRANSLATE_NOOP("FullscreenUI", "Exit");
TRANSLATE_NOOP("FullscreenUI", "Exit ArcadeDuck");
TRANSLATE_NOOP("FullscreenUI", "Exits Big Picture mode, returning to the desktop interface.");
TRANSLATE_NOOP("FullscreenUI", "Expands supported 3D scenes beyond their original aspect ratio. It is disabled by default because it changes the intended presentation and can reveal missing or incorrect geometry.");
TRANSLATE_NOOP("FullscreenUI", "Expansion Mode");
TRANSLATE_NOOP("FullscreenUI", "FMV Chroma Smoothing");
TRANSLATE_NOOP("FullscreenUI", "Failed to copy text to clipboard.");
TRANSLATE_NOOP("FullscreenUI", "Failed to delete save state.");
TRANSLATE_NOOP("FullscreenUI", "Failed to delete {}.");
TRANSLATE_NOOP("FullscreenUI", "Failed to load '{}'.");
TRANSLATE_NOOP("FullscreenUI", "Failed to load shader {}. It may be invalid.\nError was:");
TRANSLATE_NOOP("FullscreenUI", "Failed to save input profile '{}'.");
TRANSLATE_NOOP("FullscreenUI", "Fast Forward Speed");
TRANSLATE_NOOP("FullscreenUI", "Fast Forward Volume");
TRANSLATE_NOOP("FullscreenUI", "File Size: %.2f MB");
TRANSLATE_NOOP("FullscreenUI", "Folders");
TRANSLATE_NOOP("FullscreenUI", "Force 4:3 For FMVs");
TRANSLATE_NOOP("FullscreenUI", "Force NTSC Timings");
TRANSLATE_NOOP("FullscreenUI", "Forces 24-bit video playback to 4:3. Leave disabled by default because Auto aspect and hardware-specific rules normally determine the correct presentation.");
TRANSLATE_NOOP("FullscreenUI", "Forces PAL software to use NTSC timing. This changes game speed and video timing and must remain disabled unless explicitly required.");
TRANSLATE_NOOP("FullscreenUI", "Forces a full rescan of all games previously identified.");
TRANSLATE_NOOP("FullscreenUI", "Forces compatible interlaced modes into progressive output. It can break games that rely on interlacing and is disabled by default.");
TRANSLATE_NOOP("FullscreenUI", "Frame Time Buffer");
TRANSLATE_NOOP("FullscreenUI", "Fullscreen Resolution");
TRANSLATE_NOOP("FullscreenUI", "GPU Adapter");
TRANSLATE_NOOP("FullscreenUI", "GPU Renderer");
TRANSLATE_NOOP("FullscreenUI", "GPU adapter will be applied after restarting.");
TRANSLATE_NOOP("FullscreenUI", "Game Audio");
TRANSLATE_NOOP("FullscreenUI", "Game Grid");
TRANSLATE_NOOP("FullscreenUI", "Game List");
TRANSLATE_NOOP("FullscreenUI", "Game Quick Save");
TRANSLATE_NOOP("FullscreenUI", "Game Slot {0}##game_slot_{0}");
TRANSLATE_NOOP("FullscreenUI", "Game Specific Configuration");
TRANSLATE_NOOP("FullscreenUI", "Game not loaded or no RetroAchievements available.");
TRANSLATE_NOOP("FullscreenUI", "Game settings have been cleared for '{}'.");
TRANSLATE_NOOP("FullscreenUI", "Game settings initialized with global settings for '{}'.");
TRANSLATE_NOOP("FullscreenUI", "Game: {} ({})");
TRANSLATE_NOOP("FullscreenUI", "Genre");
TRANSLATE_NOOP("FullscreenUI", "Genre copied to clipboard.");
TRANSLATE_NOOP("FullscreenUI", "Genre: %s");
TRANSLATE_NOOP("FullscreenUI", "Geometry Tolerance");
TRANSLATE_NOOP("FullscreenUI", "GitHub Repository");
TRANSLATE_NOOP("FullscreenUI", "Global Slot {0} - {1}##global_slot_{0}");
TRANSLATE_NOOP("FullscreenUI", "Global Slot {0}##global_slot_{0}");
TRANSLATE_NOOP("FullscreenUI", "Graphics");
TRANSLATE_NOOP("FullscreenUI", "Hardcore Mode");
TRANSLATE_NOOP("FullscreenUI", "Hardcore mode will be enabled on next game restart.");
TRANSLATE_NOOP("FullscreenUI", "Hardware");
TRANSLATE_NOOP("FullscreenUI", "Hardware copied to clipboard.");
TRANSLATE_NOOP("FullscreenUI", "Hardware: %s");
TRANSLATE_NOOP("FullscreenUI", "Hide Cursor In Fullscreen");
TRANSLATE_NOOP("FullscreenUI", "Hide Main Window When Running");
TRANSLATE_NOOP("FullscreenUI", "Hides the main window when the game is running in a separate window.");
TRANSLATE_NOOP("FullscreenUI", "Hides the mouse pointer/cursor when the emulator is in fullscreen mode.");
TRANSLATE_NOOP("FullscreenUI", "Host IPv4 Address");
TRANSLATE_NOOP("FullscreenUI", "Hotkeys");
TRANSLATE_NOOP("FullscreenUI", "How many saves will be kept for rewinding. Higher values have greater memory requirements.");
TRANSLATE_NOOP("FullscreenUI", "How often a rewind state will be created. Higher frequencies have greater system requirements.");
TRANSLATE_NOOP("FullscreenUI", "IPv4 address of the host machine for the system-link session. Use 127.0.0.1 when multiple ArcadeDuck instances are running on the same PC.");
TRANSLATE_NOOP("FullscreenUI", "Identifies any new files added to the game directories.");
TRANSLATE_NOOP("FullscreenUI", "If not enabled, the current post processing chain will be ignored.");
TRANSLATE_NOOP("FullscreenUI", "Increase Timer Resolution");
TRANSLATE_NOOP("FullscreenUI", "Inhibit Screensaver");
TRANSLATE_NOOP("FullscreenUI", "Input Profile");
TRANSLATE_NOOP("FullscreenUI", "Input Sources");
TRANSLATE_NOOP("FullscreenUI", "Input profile '{}' loaded.");
TRANSLATE_NOOP("FullscreenUI", "Input profile '{}' saved.");
TRANSLATE_NOOP("FullscreenUI", "Integration");
TRANSLATE_NOOP("FullscreenUI", "Interface");
TRANSLATE_NOOP("FullscreenUI", "Internal Resolution");
TRANSLATE_NOOP("FullscreenUI", "Invert Pointer X");
TRANSLATE_NOOP("FullscreenUI", "Invert Pointer Y");
TRANSLATE_NOOP("FullscreenUI", "Invert X");
TRANSLATE_NOOP("FullscreenUI", "Invert Y");
TRANSLATE_NOOP("FullscreenUI", "Last Played");
TRANSLATE_NOOP("FullscreenUI", "Last Played: %s");
TRANSLATE_NOOP("FullscreenUI", "Latency Control");
TRANSLATE_NOOP("FullscreenUI", "Launch Options");
TRANSLATE_NOOP("FullscreenUI", "Leaderboard Notifications");
TRANSLATE_NOOP("FullscreenUI", "Leaderboards");
TRANSLATE_NOOP("FullscreenUI", "Leaderboards are not enabled.");
TRANSLATE_NOOP("FullscreenUI", "Line Detection");
TRANSLATE_NOOP("FullscreenUI", "List Settings");
TRANSLATE_NOOP("FullscreenUI", "Load Profile");
TRANSLATE_NOOP("FullscreenUI", "Load Resume State");
TRANSLATE_NOOP("FullscreenUI", "Load State");
TRANSLATE_NOOP("FullscreenUI", "Loads all replacement texture to RAM, reducing stuttering at runtime.");
TRANSLATE_NOOP("FullscreenUI", "Log Level");
TRANSLATE_NOOP("FullscreenUI", "Log To Debug Console");
TRANSLATE_NOOP("FullscreenUI", "Log To File");
TRANSLATE_NOOP("FullscreenUI", "Log To System Console");
TRANSLATE_NOOP("FullscreenUI", "Logging");
TRANSLATE_NOOP("FullscreenUI", "Logging Settings");
TRANSLATE_NOOP("FullscreenUI", "Login");
TRANSLATE_NOOP("FullscreenUI", "Login token generated on {}");
TRANSLATE_NOOP("FullscreenUI", "Logout");
TRANSLATE_NOOP("FullscreenUI", "Logs in to RetroAchievements.");
TRANSLATE_NOOP("FullscreenUI", "Logs messages to the ArcadeDuck log file.");
TRANSLATE_NOOP("FullscreenUI", "Logs messages to the console window.");
TRANSLATE_NOOP("FullscreenUI", "Logs messages to the debug console where supported.");
TRANSLATE_NOOP("FullscreenUI", "Logs out of RetroAchievements.");
TRANSLATE_NOOP("FullscreenUI", "Low Latency Target");
TRANSLATE_NOOP("FullscreenUI", "Machine");
TRANSLATE_NOOP("FullscreenUI", "Manufacturer");
TRANSLATE_NOOP("FullscreenUI", "Manufacturer copied to clipboard.");
TRANSLATE_NOOP("FullscreenUI", "Minimal Output Latency");
TRANSLATE_NOOP("FullscreenUI", "Move Down");
TRANSLATE_NOOP("FullscreenUI", "Move Up");
TRANSLATE_NOOP("FullscreenUI", "Moves this shader higher in the chain, applying it earlier.");
TRANSLATE_NOOP("FullscreenUI", "Moves this shader lower in the chain, applying it later.");
TRANSLATE_NOOP("FullscreenUI", "Mute All Sound");
TRANSLATE_NOOP("FullscreenUI", "Navigate");
TRANSLATE_NOOP("FullscreenUI", "Network");
TRANSLATE_NOOP("FullscreenUI", "No Binding");
TRANSLATE_NOOP("FullscreenUI", "No Device");
TRANSLATE_NOOP("FullscreenUI", "No Game Selected");
TRANSLATE_NOOP("FullscreenUI", "No input profiles available.");
TRANSLATE_NOOP("FullscreenUI", "No resume save state found.");
TRANSLATE_NOOP("FullscreenUI", "No save present in this slot.");
TRANSLATE_NOOP("FullscreenUI", "No save states found.");
TRANSLATE_NOOP("FullscreenUI", "Not Connected");
TRANSLATE_NOOP("FullscreenUI", "Not Logged In");
TRANSLATE_NOOP("FullscreenUI", "Not Scanning Subdirectories");
TRANSLATE_NOOP("FullscreenUI", "Not Selected");
TRANSLATE_NOOP("FullscreenUI", "OK");
TRANSLATE_NOOP("FullscreenUI", "OSD Scale");
TRANSLATE_NOOP("FullscreenUI", "Off-Screen Reload");
TRANSLATE_NOOP("FullscreenUI", "On-Screen Display");
TRANSLATE_NOOP("FullscreenUI", "Open Containing Directory");
TRANSLATE_NOOP("FullscreenUI", "Open in File Browser");
TRANSLATE_NOOP("FullscreenUI", "Operations");
TRANSLATE_NOOP("FullscreenUI", "Operator");
TRANSLATE_NOOP("FullscreenUI", "Operator Controls");
TRANSLATE_NOOP("FullscreenUI", "Optimal Frame Pacing");
TRANSLATE_NOOP("FullscreenUI", "Optional PGXP compatibility mode that applies correction to all CPU instructions. It only matters while PGXP Geometry Correction is enabled and has a high performance cost.");
TRANSLATE_NOOP("FullscreenUI", "Optional PGXP compatibility workaround that discards corrected geometry beyond the selected offset. It only matters while PGXP Geometry Correction is enabled; leave it disabled unless a game has verified geometry issues.");
TRANSLATE_NOOP("FullscreenUI", "Optional PGXP compatibility workaround that resolves data from screen-space vertex positions. It only matters while PGXP Geometry Correction is enabled and generally provides no benefit.");
TRANSLATE_NOOP("FullscreenUI", "Optional PGXP compatibility workaround that uses native coordinates for 2D polygons. It only matters while PGXP Geometry Correction is enabled and should remain disabled unless a game's 2D elements are misaligned.");
TRANSLATE_NOOP("FullscreenUI", "Optional PGXP depth-buffer compatibility threshold. It only matters while PGXP Geometry Correction and PGXP Depth Buffer are enabled; adjust it only for a verified game.");
TRANSLATE_NOOP("FullscreenUI", "Optional PGXP enhancement that applies perspective-correct texture coordinates. It only matters while PGXP Geometry Correction is enabled and may cause compatibility problems.");
TRANSLATE_NOOP("FullscreenUI", "Optional PGXP enhancement that applies perspective-correct vertex colors. It only matters while PGXP Geometry Correction and Perspective Correct Textures are enabled, and can cause rendering errors.");
TRANSLATE_NOOP("FullscreenUI", "Optional PGXP enhancement that increases polygon-culling precision. It only matters while PGXP Geometry Correction is enabled and can reduce holes in geometry.");
TRANSLATE_NOOP("FullscreenUI", "Optional PGXP enhancement that preserves additional post-projection precision. It only matters while PGXP Geometry Correction is enabled and is game-dependent.");
TRANSLATE_NOOP("FullscreenUI", "Optional PGXP enhancement that uses depth data to improve polygon ordering. It only matters while PGXP Geometry Correction is enabled. Compatibility is limited, so leave it disabled unless a specific game has been verified.");
TRANSLATE_NOOP("FullscreenUI", "Optional legacy geometry enhancement. It changes original polygon and texture behavior and may cause rendering problems. It is disabled by default in ArcadeDuck.");
TRANSLATE_NOOP("FullscreenUI", "Options");
TRANSLATE_NOOP("FullscreenUI", "Output Latency");
TRANSLATE_NOOP("FullscreenUI", "Output Volume");
TRANSLATE_NOOP("FullscreenUI", "Overlays or replaces normal triangle drawing with a wireframe/line view.");
TRANSLATE_NOOP("FullscreenUI", "PGXP (Precision Geometry Transform Pipeline)");
TRANSLATE_NOOP("FullscreenUI", "PGXP Depth Buffer");
TRANSLATE_NOOP("FullscreenUI", "PGXP Geometry Correction");
TRANSLATE_NOOP("FullscreenUI", "Parent Directory");
TRANSLATE_NOOP("FullscreenUI", "Pause On Controller Disconnection");
TRANSLATE_NOOP("FullscreenUI", "Pause On Focus Loss");
TRANSLATE_NOOP("FullscreenUI", "Pause On Start");
TRANSLATE_NOOP("FullscreenUI", "Pauses the emulator when a controller with bindings is disconnected.");
TRANSLATE_NOOP("FullscreenUI", "Pauses the emulator when a game is started.");
TRANSLATE_NOOP("FullscreenUI", "Pauses the emulator when you minimize the window or switch to another application, and unpauses when you switch back.");
TRANSLATE_NOOP("FullscreenUI", "Per-game controller configuration initialized with global settings.");
TRANSLATE_NOOP("FullscreenUI", "Performance enhancement - jumps directly between blocks instead of returning to the dispatcher.");
TRANSLATE_NOOP("FullscreenUI", "Perspective Correct Colors");
TRANSLATE_NOOP("FullscreenUI", "Perspective Correct Textures");
TRANSLATE_NOOP("FullscreenUI", "Physical Device");
TRANSLATE_NOOP("FullscreenUI", "Plays sound effects for events such as achievement unlocks and leaderboard submissions.");
TRANSLATE_NOOP("FullscreenUI", "Pointer Input Mode");
TRANSLATE_NOOP("FullscreenUI", "Pointer X Scale");
TRANSLATE_NOOP("FullscreenUI", "Pointer Y Scale");
TRANSLATE_NOOP("FullscreenUI", "Polling Interval");
TRANSLATE_NOOP("FullscreenUI", "Port");
TRANSLATE_NOOP("FullscreenUI", "Positive values move the chart later relative to the song, negative values earlier. Applies from the next song. Does not reduce audio latency.");
TRANSLATE_NOOP("FullscreenUI", "Post-Processing");
TRANSLATE_NOOP("FullscreenUI", "Post-processing chain cleared.");
TRANSLATE_NOOP("FullscreenUI", "Post-processing shaders reloaded.");
TRANSLATE_NOOP("FullscreenUI", "Power Off And Save State");
TRANSLATE_NOOP("FullscreenUI", "Power Off Arcade Set");
TRANSLATE_NOOP("FullscreenUI", "Power Off Without Saving");
TRANSLATE_NOOP("FullscreenUI", "Preload Replacement Textures");
TRANSLATE_NOOP("FullscreenUI", "Presents frames on a background thread when fast forwarding or vsync is disabled.");
TRANSLATE_NOOP("FullscreenUI", "Preserve Projection Precision");
TRANSLATE_NOOP("FullscreenUI", "Preserve Short Presses");
TRANSLATE_NOOP("FullscreenUI", "Prevents resizing the game window.");
TRANSLATE_NOOP("FullscreenUI", "Prevents the emulator from producing any audible sound.");
TRANSLATE_NOOP("FullscreenUI", "Prevents the screen saver from activating and the host from sleeping while emulation is running.");
TRANSLATE_NOOP("FullscreenUI", "Processes rendering work on a separate thread. It is recommended and enabled by default because it generally improves performance without changing emulation behavior.");
TRANSLATE_NOOP("FullscreenUI", "Push a controller button or axis now.");
TRANSLATE_NOOP("FullscreenUI", "Quick Save");
TRANSLATE_NOOP("FullscreenUI", "Reads the keyboard with Windows Raw Input while the game display has focus. Bindings are unchanged.");
TRANSLATE_NOOP("FullscreenUI", "Recommended: {}");
TRANSLATE_NOOP("FullscreenUI", "Recompiler Fast Memory Access");
TRANSLATE_NOOP("FullscreenUI", "Reduce Input Latency");
TRANSLATE_NOOP("FullscreenUI", "Reduces an internally upscaled image before presentation. It has no benefit at 1x Native and is disabled by default.");
TRANSLATE_NOOP("FullscreenUI", "Reduces input latency by delaying the start of frame until closer to the presentation time.");
TRANSLATE_NOOP("FullscreenUI", "Reduces visible color banding when True Color Rendering is enabled. It has no effect on the default hardware-accurate color path.");
TRANSLATE_NOOP("FullscreenUI", "Region");
TRANSLATE_NOOP("FullscreenUI", "Region copied to clipboard.");
TRANSLATE_NOOP("FullscreenUI", "Region: %s");
TRANSLATE_NOOP("FullscreenUI", "Release Year");
TRANSLATE_NOOP("FullscreenUI", "Release Year: %u");
TRANSLATE_NOOP("FullscreenUI", "Release year copied to clipboard.");
TRANSLATE_NOOP("FullscreenUI", "Reload Shaders");
TRANSLATE_NOOP("FullscreenUI", "Reloads the shaders from disk, applying any changes.");
TRANSLATE_NOOP("FullscreenUI", "Remove From Chain");
TRANSLATE_NOOP("FullscreenUI", "Remove From List");
TRANSLATE_NOOP("FullscreenUI", "Removed stage {} ({}).");
TRANSLATE_NOOP("FullscreenUI", "Removes this shader from the chain.");
TRANSLATE_NOOP("FullscreenUI", "Render To Separate Window");
TRANSLATE_NOOP("FullscreenUI", "Rendering");
TRANSLATE_NOOP("FullscreenUI", "Renders the game in a separate window instead of the main window.");
TRANSLATE_NOOP("FullscreenUI", "Replaces the original 15-bit color and dithering with higher-precision color. Leave disabled for hardware-accurate arcade presentation.");
TRANSLATE_NOOP("FullscreenUI", "Replaces these arcade controls with a saved input profile.");
TRANSLATE_NOOP("FullscreenUI", "Rescan All Games");
TRANSLATE_NOOP("FullscreenUI", "Reset Arcade Controls");
TRANSLATE_NOOP("FullscreenUI", "Reset Arcade Set");
TRANSLATE_NOOP("FullscreenUI", "Reset Play Time");
TRANSLATE_NOOP("FullscreenUI", "Resolution change will be applied after restarting.");
TRANSLATE_NOOP("FullscreenUI", "Restores the state of the system prior to the last state loaded.");
TRANSLATE_NOOP("FullscreenUI", "Resume Arcade Set");
TRANSLATE_NOOP("FullscreenUI", "Resume Last Session");
TRANSLATE_NOOP("FullscreenUI", "Return To Game");
TRANSLATE_NOOP("FullscreenUI", "Return to desktop mode, or exit the application.");
TRANSLATE_NOOP("FullscreenUI", "Return to the previous menu.");
TRANSLATE_NOOP("FullscreenUI", "Reverses the game list sort order from the default (usually ascending to descending).");
TRANSLATE_NOOP("FullscreenUI", "Rewind Save Frequency");
TRANSLATE_NOOP("FullscreenUI", "Rewind Save Slots");
TRANSLATE_NOOP("FullscreenUI", "Rewind for {0} frames, lasting {1:.2f} seconds will require up to {2} MB of RAM and {3} MB of VRAM.");
TRANSLATE_NOOP("FullscreenUI", "Rewind is disabled because runahead is enabled. Runahead will significantly increase system requirements.");
TRANSLATE_NOOP("FullscreenUI", "Rewind is not enabled. Please note that enabling rewind may significantly increase system requirements.");
TRANSLATE_NOOP("FullscreenUI", "Rich presence inactive or unsupported.");
TRANSLATE_NOOP("FullscreenUI", "Rotates only vertical arcade games relative to their upright database orientation. Explicit per-game rotation takes priority.");
TRANSLATE_NOOP("FullscreenUI", "Rotates the displayed arcade image. Arcade database defaults take priority over global rotation. Select an explicit per-game rotation to override the database and Vertical Rotation (TATE).");
TRANSLATE_NOOP("FullscreenUI", "Round Upscaled Texture Coordinates");
TRANSLATE_NOOP("FullscreenUI", "Runahead");
TRANSLATE_NOOP("FullscreenUI", "Runahead/Rewind");
TRANSLATE_NOOP("FullscreenUI", "Save Profile");
TRANSLATE_NOOP("FullscreenUI", "Save Screenshot");
TRANSLATE_NOOP("FullscreenUI", "Save State");
TRANSLATE_NOOP("FullscreenUI", "Save State For Resume");
TRANSLATE_NOOP("FullscreenUI", "Save States Directory");
TRANSLATE_NOOP("FullscreenUI", "Saved {:%c}");
TRANSLATE_NOOP("FullscreenUI", "Saves a resume state when shutting down a supported game.");
TRANSLATE_NOOP("FullscreenUI", "Saves state periodically so you can rewind any mistakes while playing.");
TRANSLATE_NOOP("FullscreenUI", "Scaled Dithering");
TRANSLATE_NOOP("FullscreenUI", "Scales relative horizontal pointer movement.");
TRANSLATE_NOOP("FullscreenUI", "Scales relative vertical pointer movement.");
TRANSLATE_NOOP("FullscreenUI", "Scales the original dithering pattern with higher internal resolutions. It remains enabled so dithering behaves consistently when a user raises resolution.");
TRANSLATE_NOOP("FullscreenUI", "Scaling");
TRANSLATE_NOOP("FullscreenUI", "Scan For New Games");
TRANSLATE_NOOP("FullscreenUI", "Scanning Subdirectories");
TRANSLATE_NOOP("FullscreenUI", "Screen Position");
TRANSLATE_NOOP("FullscreenUI", "Screen Rotation");
TRANSLATE_NOOP("FullscreenUI", "Screenshot Format");
TRANSLATE_NOOP("FullscreenUI", "Screenshot Quality");
TRANSLATE_NOOP("FullscreenUI", "Screenshot Size");
TRANSLATE_NOOP("FullscreenUI", "Screenshots Directory");
TRANSLATE_NOOP("FullscreenUI", "Search");
TRANSLATE_NOOP("FullscreenUI", "Search Arcade Sets");
TRANSLATE_NOOP("FullscreenUI", "Content Directories");
TRANSLATE_NOOP("FullscreenUI", "Search by title, set name, system, manufacturer, year, genre, region, or controls.");
TRANSLATE_NOOP("FullscreenUI", "Select I/O Library");
TRANSLATE_NOOP("FullscreenUI", "Select");
TRANSLATE_NOOP("FullscreenUI", "Select Game");
TRANSLATE_NOOP("FullscreenUI", "Select Game Specific Configuration to edit arcade ports for this set.");
TRANSLATE_NOOP("FullscreenUI", "Select State");
TRANSLATE_NOOP("FullscreenUI", "Selects a raw trackball or lightgun device.");
TRANSLATE_NOOP("FullscreenUI", "Selects absolute, relative, or bound-axis pointer input.");
TRANSLATE_NOOP("FullscreenUI", "Selects bindings defined by the arcade control registry.");
TRANSLATE_NOOP("FullscreenUI", "Selects borderless fullscreen or a specific exclusive resolution and refresh rate. Borderless Fullscreen is the ArcadeDuck default and uses the desktop display mode. Choose an exclusive mode only when required by a display or driver.");
TRANSLATE_NOOP("FullscreenUI", "Selects the arcade control profile used by this set.");
TRANSLATE_NOOP("FullscreenUI", "Selects the arcade device assigned to this port.");
TRANSLATE_NOOP("FullscreenUI", "Selects the graphics API used by the host PC. Automatic is recommended and lets ArcadeDuck choose a supported renderer. Select a specific API only for driver compatibility or troubleshooting.");
TRANSLATE_NOOP("FullscreenUI", "Selects the quality at which screenshots will be compressed.");
TRANSLATE_NOOP("FullscreenUI", "Selects the view that the game list will open to.");
TRANSLATE_NOOP("FullscreenUI", "Selects which host GPU ArcadeDuck uses for hardware rendering. Default is recommended. Choose another adapter only on a multi-GPU system or for troubleshooting.");
TRANSLATE_NOOP("FullscreenUI", "Session: {}");
TRANSLATE_NOOP("FullscreenUI", "Set Input Binding");
TRANSLATE_NOOP("FullscreenUI", "Set Name");
TRANSLATE_NOOP("FullscreenUI", "Set Path");
TRANSLATE_NOOP("FullscreenUI", "Set Properties");
TRANSLATE_NOOP("FullscreenUI", "Set VRAM Write Dump Alpha Channel");
TRANSLATE_NOOP("FullscreenUI", "Set name copied to clipboard.");
TRANSLATE_NOOP("FullscreenUI", "Set path copied to clipboard.");
TRANSLATE_NOOP("FullscreenUI", "Sets normal log verbosity. Developer, Debug, and Trace output require Detailed Debug Logging.");
TRANSLATE_NOOP("FullscreenUI", "Sets the ASIO buffer size in frames, adjusted to a size the driver accepts. Zero uses the driver's preferred size.");
TRANSLATE_NOOP("FullscreenUI", "Sets the fast forward speed. It is not guaranteed that this speed will be reached on all systems.");
TRANSLATE_NOOP("FullscreenUI", "Sets the requested latency target for Low Latency mode. ArcadeDuck automatically raises the effective buffer when the audio backend or game requires more headroom.");
TRANSLATE_NOOP("FullscreenUI", "Sets the target emulation speed. It is not guaranteed that this speed will be reached on all systems.");
TRANSLATE_NOOP("FullscreenUI", "Sets the turbo speed. It is not guaranteed that this speed will be reached on all systems.");
TRANSLATE_NOOP("FullscreenUI", "Setting {} binding {}.");
TRANSLATE_NOOP("FullscreenUI", "Settings");
TRANSLATE_NOOP("FullscreenUI", "Shader {} added as stage {}.");
TRANSLATE_NOOP("FullscreenUI", "Show CPU Usage");
TRANSLATE_NOOP("FullscreenUI", "Show Crosshair");
TRANSLATE_NOOP("FullscreenUI", "Show Enhancement Settings");
TRANSLATE_NOOP("FullscreenUI", "Show FPS");
TRANSLATE_NOOP("FullscreenUI", "Show Frame Times");
TRANSLATE_NOOP("FullscreenUI", "Show GPU Statistics");
TRANSLATE_NOOP("FullscreenUI", "Show GPU Usage");
TRANSLATE_NOOP("FullscreenUI", "Show Latency Statistics");
TRANSLATE_NOOP("FullscreenUI", "Show OSD Messages");
TRANSLATE_NOOP("FullscreenUI", "Show Resolution");
TRANSLATE_NOOP("FullscreenUI", "Show Speed");
TRANSLATE_NOOP("FullscreenUI", "Show Status Indicators");
TRANSLATE_NOOP("FullscreenUI", "Show the game's text on the cabinet's 16-segment display.");
TRANSLATE_NOOP("FullscreenUI", "Shows a visual history of frame times in the upper-left corner of the display.");
TRANSLATE_NOOP("FullscreenUI", "Shows enhancement settings in the bottom-right corner of the screen.");
TRANSLATE_NOOP("FullscreenUI", "Shows icons in the lower-right corner of the screen when a challenge/primed achievement is active.");
TRANSLATE_NOOP("FullscreenUI", "Shows information about input and audio latency in the top-right corner of the display.");
TRANSLATE_NOOP("FullscreenUI", "Shows information about the emulated GPU in the top-right corner of the display.");
TRANSLATE_NOOP("FullscreenUI", "Shows on-screen-display messages when events occur.");
TRANSLATE_NOOP("FullscreenUI", "Shows persistent icons when turbo is active or when paused.");
TRANSLATE_NOOP("FullscreenUI", "Shows the current emulation speed of the system in the top-right corner of the display as a percentage.");
TRANSLATE_NOOP("FullscreenUI", "Shows the current rendering resolution of the system in the top-right corner of the display.");
TRANSLATE_NOOP("FullscreenUI", "Shows the game you are currently playing as part of your profile in Discord.");
TRANSLATE_NOOP("FullscreenUI", "Shows the host's CPU usage based on threads in the top-right corner of the display.");
TRANSLATE_NOOP("FullscreenUI", "Shows the host's GPU usage in the top-right corner of the display.");
TRANSLATE_NOOP("FullscreenUI", "Shows the number of frames (or v-syncs) displayed per second by the system in the top-right corner of the display.");
TRANSLATE_NOOP("FullscreenUI", "Simulates the system ahead of time and rolls back/replays to reduce input lag. Very high system requirements.");
TRANSLATE_NOOP("FullscreenUI", "Sinden Border");
TRANSLATE_NOOP("FullscreenUI", "Sinden Border Width");
TRANSLATE_NOOP("FullscreenUI", "Skip Duplicate Frame Display");
TRANSLATE_NOOP("FullscreenUI", "Skips the presentation/display of frames that are not unique. Can result in worse frame pacing.");
TRANSLATE_NOOP("FullscreenUI", "Smooths blocky color transitions in full-motion video. This is an optional visual enhancement and is disabled by default.");
TRANSLATE_NOOP("FullscreenUI", "Sort By");
TRANSLATE_NOOP("FullscreenUI", "Sort Reversed");
TRANSLATE_NOOP("FullscreenUI", "Sound Effects");
TRANSLATE_NOOP("FullscreenUI", "Specifies the amount of buffer time added, which reduces the additional sleep time introduced.");
TRANSLATE_NOOP("FullscreenUI", "Spectator Mode");
TRANSLATE_NOOP("FullscreenUI", "Speed Control");
TRANSLATE_NOOP("FullscreenUI", "Sprite Texture Filtering");
TRANSLATE_NOOP("FullscreenUI", "Stage {}: {}");
TRANSLATE_NOOP("FullscreenUI", "Start Arcade Set");
TRANSLATE_NOOP("FullscreenUI", "Start Fullscreen");
TRANSLATE_NOOP("FullscreenUI", "Start Game");
TRANSLATE_NOOP("FullscreenUI", "Stores these arcade controls in an input profile.");
TRANSLATE_NOOP("FullscreenUI", "Stretch Display Vertically");
TRANSLATE_NOOP("FullscreenUI", "Stretch Mode");
TRANSLATE_NOOP("FullscreenUI", "Stretches the image to fill more of the host window vertically. This overrides the calculated presentation shape and is disabled by default.");
TRANSLATE_NOOP("FullscreenUI", "Support");
TRANSLATE_NOOP("FullscreenUI", "Switches between full screen and windowed when the window is double-clicked.");
TRANSLATE_NOOP("FullscreenUI", "Sync To Host Refresh Rate");
TRANSLATE_NOOP("FullscreenUI", "Synchronizes presentation of emulated frames to the host. GSync/FreeSync users should enable Optimal Frame Pacing instead.");
TRANSLATE_NOOP("FullscreenUI", "System 573 Chart Timing");
TRANSLATE_NOOP("FullscreenUI", "System Link");
TRANSLATE_NOOP("FullscreenUI", "System Settings");
TRANSLATE_NOOP("FullscreenUI", "TCP port shared by all ArcadeDuck instances participating in the same system-link group. All cabinets must use the same port.");
TRANSLATE_NOOP("FullscreenUI", "Temporarily disables all enhancements, useful when testing.");
TRANSLATE_NOOP("FullscreenUI", "Test Unofficial Achievements");
TRANSLATE_NOOP("FullscreenUI", "Texture Filtering");
TRANSLATE_NOOP("FullscreenUI", "Texture Replacements");
TRANSLATE_NOOP("FullscreenUI", "The audio backend determines how frames produced by the emulator are submitted to the host.");
TRANSLATE_NOOP("FullscreenUI", "The selected file is not a recognized ArcadeDuck set.");
TRANSLATE_NOOP("FullscreenUI", "The shortest time between two exchanges with the library. The board's own response time limits the real rate.");
TRANSLATE_NOOP("FullscreenUI", "The x64 BT5 library for this game's I/O board, such as ddrio.dll or ddrio-p3io.dll.");
TRANSLATE_NOOP("FullscreenUI", "The x64 BT5 library for this game's I/O board, such as iidxio.dll or iidxio-bio2.dll.");
TRANSLATE_NOOP("FullscreenUI", "This game has no achievements.");
TRANSLATE_NOOP("FullscreenUI", "This game has no leaderboards.");
TRANSLATE_NOOP("FullscreenUI", "This library entry is not a recognized ArcadeDuck set.");
TRANSLATE_NOOP("FullscreenUI", "Threaded Presentation");
TRANSLATE_NOOP("FullscreenUI", "Threaded Rendering");
TRANSLATE_NOOP("FullscreenUI", "Time Played");
TRANSLATE_NOOP("FullscreenUI", "Time Played: %s");
TRANSLATE_NOOP("FullscreenUI", "Timing out in {:.0f} seconds...");
TRANSLATE_NOOP("FullscreenUI", "Title");
TRANSLATE_NOOP("FullscreenUI", "Title copied to clipboard.");
TRANSLATE_NOOP("FullscreenUI", "Toggle Fast Forward");
TRANSLATE_NOOP("FullscreenUI", "Toggle Fullscreen");
TRANSLATE_NOOP("FullscreenUI", "Toggle Media Capture");
TRANSLATE_NOOP("FullscreenUI", "True Color Debanding");
TRANSLATE_NOOP("FullscreenUI", "True Color Rendering");
TRANSLATE_NOOP("FullscreenUI", "Turbo Speed");
TRANSLATE_NOOP("FullscreenUI", "UI Language");
TRANSLATE_NOOP("FullscreenUI", "Uncompressed Size: %.2f MB");
TRANSLATE_NOOP("FullscreenUI", "Undo Load State");
TRANSLATE_NOOP("FullscreenUI", "Unknown");
TRANSLATE_NOOP("FullscreenUI", "Unlimited");
TRANSLATE_NOOP("FullscreenUI", "Unsupported Game Files");
TRANSLATE_NOOP("FullscreenUI", "Use Blit Swap Chain");
TRANSLATE_NOOP("FullscreenUI", "Use Debug GPU Device");
TRANSLATE_NOOP("FullscreenUI", "Use Arcade Default");
TRANSLATE_NOOP("FullscreenUI", "Use Global Setting");
TRANSLATE_NOOP("FullscreenUI", "Use Global Settings");
TRANSLATE_NOOP("FullscreenUI", "Vertical Rotation (TATE)");
TRANSLATE_NOOP("FullscreenUI", "Use Light Theme");
TRANSLATE_NOOP("FullscreenUI", "Use Old MDEC Routines");
TRANSLATE_NOOP("FullscreenUI", "Use Software Renderer For Readbacks");
TRANSLATE_NOOP("FullscreenUI", "Username: {}");
TRANSLATE_NOOP("FullscreenUI", "Uses a compatibility-oriented presentation path that is generally slower. Leave disabled unless the normal swap-chain path fails on a specific system.");
TRANSLATE_NOOP("FullscreenUI", "Uses a light coloured theme instead of the default dark theme.");
TRANSLATE_NOOP("FullscreenUI", "Uses a more accurate but potentially slower blending path. Leave disabled globally and enable it through a verified per-game compatibility override when necessary.");
TRANSLATE_NOOP("FullscreenUI", "Uses the software renderer for GPU readbacks to improve compatibility in specific games. It can reduce performance and is disabled globally.");
TRANSLATE_NOOP("FullscreenUI", "Value: {} | Default: {} | Minimum: {} | Maximum: {}");
TRANSLATE_NOOP("FullscreenUI", "Version: %s");
TRANSLATE_NOOP("FullscreenUI", "Vertex Cache");
TRANSLATE_NOOP("FullscreenUI", "Vertical Sync (VSync)");
TRANSLATE_NOOP("FullscreenUI", "Videos Directory");
TRANSLATE_NOOP("FullscreenUI", "WASAPI RAW Output");
TRANSLATE_NOOP("FullscreenUI", "When enabled and logged in, ArcadeDuck will scan for achievements on startup.");
TRANSLATE_NOOP("FullscreenUI", "When enabled, ArcadeDuck will assume all achievements are locked and not send any unlock notifications to the server.");
TRANSLATE_NOOP("FullscreenUI", "When enabled, ArcadeDuck will list achievements from unofficial sets. These achievements are not tracked by RetroAchievements.");
TRANSLATE_NOOP("FullscreenUI", "When enabled, each session will behave as if no achievements have been unlocked.");
TRANSLATE_NOOP("FullscreenUI", "When enabled, the minimum supported output latency will be used for the host API.");
TRANSLATE_NOOP("FullscreenUI", "Widescreen Rendering");
TRANSLATE_NOOP("FullscreenUI", "Wireframe Rendering");
TRANSLATE_NOOP("FullscreenUI", "Writes textures which can be replaced to the dump directory.");
TRANSLATE_NOOP("FullscreenUI", "X Sensitivity");
TRANSLATE_NOOP("FullscreenUI", "Y Sensitivity");
TRANSLATE_NOOP("FullscreenUI", "\"Challenge\" mode for achievements, including leaderboard tracking. Disables save state, cheats, and slowdown functions.");
TRANSLATE_NOOP("FullscreenUI", "{:%H:%M}");
TRANSLATE_NOOP("FullscreenUI", "{:%Y-%m-%d %H:%M:%S}");
TRANSLATE_NOOP("FullscreenUI", "{} deleted.");
TRANSLATE_NOOP("FullscreenUI", "{} does not exist.");
TRANSLATE_NOOP("FullscreenUI", "6 Stage End");
TRANSLATE_NOOP("FullscreenUI", "BIOS Service Mode (S551:2)");
TRANSLATE_NOOP("FullscreenUI", "Bust-A-Move 2 COH-1002E DIP Switches");
TRANSLATE_NOOP("FullscreenUI", "Cabinet Type (S551:1)");
TRANSLATE_NOOP("FullscreenUI", "Coin Mechanism (2-player only)");
TRANSLATE_NOOP("FullscreenUI", "Common");
TRANSLATE_NOOP("FullscreenUI", "Crypt Killer GQ420 DIP Switches");
TRANSLATE_NOOP("FullscreenUI", "DIP1 Test (SW2:1)");
TRANSLATE_NOOP("FullscreenUI", "DIP2 Freeze (SW2:2)");
TRANSLATE_NOOP("FullscreenUI", "Dedicated Cab");
TRANSLATE_NOOP("FullscreenUI", "Enables the game software test mode.");
TRANSLATE_NOOP("FullscreenUI", "Endless");
TRANSLATE_NOOP("FullscreenUI", "English");
TRANSLATE_NOOP("FullscreenUI", "Forces the ZN BIOS service/test configuration.");
TRANSLATE_NOOP("FullscreenUI", "Game Test Mode (S551:3)");
TRANSLATE_NOOP("FullscreenUI", "Game Test Mode (S551:4)");
TRANSLATE_NOOP("FullscreenUI", "Generic cabinet support is unavailable for this game.");
TRANSLATE_NOOP("FullscreenUI", "Independent");
TRANSLATE_NOOP("FullscreenUI", "Japanese");
TRANSLATE_NOOP("FullscreenUI", "Japanese (2)");
TRANSLATE_NOOP("FullscreenUI", "Korean");
TRANSLATE_NOOP("FullscreenUI", "Mirror");
TRANSLATE_NOOP("FullscreenUI", "Mono");
TRANSLATE_NOOP("FullscreenUI", "Namco System 11 DIP Switches");
TRANSLATE_NOOP("FullscreenUI", "No");
TRANSLATE_NOOP("FullscreenUI", "No physical DIP switch settings are available for this game.");
TRANSLATE_NOOP("FullscreenUI", "Number of Players");
TRANSLATE_NOOP("FullscreenUI", "Off");
TRANSLATE_NOOP("FullscreenUI", "On");
TRANSLATE_NOOP("FullscreenUI", "Physical DIP SW2:1. This is separate from the cabinet Test switch/hotkey.");
TRANSLATE_NOOP("FullscreenUI", "Physical DIP SW2:2. Freezes game execution.");
TRANSLATE_NOOP("FullscreenUI", "Physical DIP switch 1. Selects stereo or mono cabinet audio output.");
TRANSLATE_NOOP("FullscreenUI", "Physical DIP switch 2. Selects normal or endless play.");
TRANSLATE_NOOP("FullscreenUI", "Physical DIP switch 3. Enables the cabinet mirror configuration.");
TRANSLATE_NOOP("FullscreenUI", "Physical DIP switch 4. Enables the cabinet woofer configuration.");
TRANSLATE_NOOP("FullscreenUI", "Physical DIP switch 5. Selects a two-player or three-player cabinet.");
TRANSLATE_NOOP("FullscreenUI", "Physical DIP switch 6. Selects common or independent coin mechanisms in two-player mode.");
TRANSLATE_NOOP("FullscreenUI", "Physical motherboard region encoding.");
TRANSLATE_NOOP("FullscreenUI", "Region (S551:3-4)");
TRANSLATE_NOOP("FullscreenUI", "Restart the game after changing a DIP switch.");
TRANSLATE_NOOP("FullscreenUI", "Save (S551:4)");
TRANSLATE_NOOP("FullscreenUI", "Sony ZN Motherboard DIP Switches");
TRANSLATE_NOOP("FullscreenUI", "Sound Output");
TRANSLATE_NOOP("FullscreenUI", "Stage Set");
TRANSLATE_NOOP("FullscreenUI", "Stereo");
TRANSLATE_NOOP("FullscreenUI", "Video System COH-1002V DIP Switches");
TRANSLATE_NOOP("FullscreenUI", "Woofer");
TRANSLATE_NOOP("FullscreenUI", "Yes");
TRANSLATE_NOOP("FullscreenUI", "Yes is the normal setting; No disables the game's save setting.");
TRANSLATE_NOOP("FullscreenUI", "1x Native (Default)");
TRANSLATE_NOOP("FullscreenUI", "Anti-Aliasing");
TRANSLATE_NOOP("FullscreenUI", "Arcade Monitor Adjustment");
TRANSLATE_NOOP("FullscreenUI", "Bottom Crop");
TRANSLATE_NOOP("FullscreenUI", "Controls whether Vulkan uses exclusive fullscreen where supported.");
TRANSLATE_NOOP("FullscreenUI", "Crops scanlines from the bottom edge of the arcade image.");
TRANSLATE_NOOP("FullscreenUI", "Crops scanlines from the top edge of the arcade image.");
TRANSLATE_NOOP("FullscreenUI", "Custom Aspect Ratio Denominator");
TRANSLATE_NOOP("FullscreenUI", "Custom Aspect Ratio Numerator");
TRANSLATE_NOOP("FullscreenUI", "Exclusive Fullscreen Control");
TRANSLATE_NOOP("FullscreenUI", "Horizontal Position");
TRANSLATE_NOOP("FullscreenUI", "Minimum Dumped VRAM Write Height");
TRANSLATE_NOOP("FullscreenUI", "Minimum Dumped VRAM Write Width");
TRANSLATE_NOOP("FullscreenUI", "Moves the arcade image left (negative) or right (positive).");
TRANSLATE_NOOP("FullscreenUI", "Removes this game's monitor overrides.");
TRANSLATE_NOOP("FullscreenUI", "Restore ArcadeDB Defaults");
TRANSLATE_NOOP("FullscreenUI", "Selects MSAA or SSAA for hardware rendering.");
TRANSLATE_NOOP("FullscreenUI", "Show Inputs");
TRANSLATE_NOOP("FullscreenUI", "Shows the current input state for the game.");
TRANSLATE_NOOP("FullscreenUI", "Top Crop");
TRANSLATE_NOOP("FullscreenUI", "Clears all shaders from the current chain.");
TRANSLATE_NOOP("FullscreenUI", "Display");
TRANSLATE_NOOP("FullscreenUI", "Failed to load shader {}: {}");
TRANSLATE_NOOP("FullscreenUI", "Internal");
TRANSLATE_NOOP("FullscreenUI", "No shaders available.");
TRANSLATE_NOOP("FullscreenUI", "Resets the settings for this shader.");
TRANSLATE_NOOP("FullscreenUI", "Restore Shader Defaults");
TRANSLATE_NOOP("FullscreenUI", "Selects the display or internal rendering shader chain.");
TRANSLATE_NOOP("FullscreenUI", "Shader Chain");
TRANSLATE_NOOP("FullscreenUI", "Use Global Setting uses the entire global chain. Enable to use this game's own chain.");
TRANSLATE_NOOP("FullscreenUI", "A file or directory with that name already exists.");
TRANSLATE_NOOP("FullscreenUI", "Another program changed {} after the card was inserted. Replace the file with the game's data? The other program's version will be kept as a .external.mcd file.");
TRANSLATE_NOOP("FullscreenUI", "Card Status");
TRANSLATE_NOOP("FullscreenUI", "Clear Card Selection");
TRANSLATE_NOOP("FullscreenUI", "Clears the card used at startup without ejecting an inserted card.");
TRANSLATE_NOOP("FullscreenUI", "Create Blank Card");
TRANSLATE_NOOP("FullscreenUI", "Create Blank Memory Card");
TRANSLATE_NOOP("FullscreenUI", "Creates a new card image and selects it for this player.");
TRANSLATE_NOOP("FullscreenUI", "Eject");
TRANSLATE_NOOP("FullscreenUI", "Enter a new memory card filename (.mcd or .mcr).");
TRANSLATE_NOOP("FullscreenUI", "Enter a valid filename.");
TRANSLATE_NOOP("FullscreenUI", "Insert");
TRANSLATE_NOOP("FullscreenUI", "Inserted: {}");
TRANSLATE_NOOP("FullscreenUI", "Inserts the selected card into the running game.");
TRANSLATE_NOOP("FullscreenUI", "Keeps a backup of the externally changed file before saving the inserted card.");
TRANSLATE_NOOP("FullscreenUI", "Memory Cards");
TRANSLATE_NOOP("FullscreenUI", "No card inserted.");
TRANSLATE_NOOP("FullscreenUI", "No card selected.");
TRANSLATE_NOOP("FullscreenUI", "Player 1 Memory Card");
TRANSLATE_NOOP("FullscreenUI", "Player 2 Memory Card");
TRANSLATE_NOOP("FullscreenUI", "Replace File");
TRANSLATE_NOOP("FullscreenUI", "Replace Memory Card File");
TRANSLATE_NOOP("FullscreenUI", "Saves the card before ejecting it.");
TRANSLATE_NOOP("FullscreenUI", "Select Memory Card");
TRANSLATE_NOOP("FullscreenUI", "Select Memory Card Directory");
TRANSLATE_NOOP("FullscreenUI", "The file must be a raw PlayStation memory card image (131,072 bytes).");
TRANSLATE_NOOP("FullscreenUI", "The game is not running.");
TRANSLATE_NOOP("FullscreenUI", "Use a .mcd or .mcr filename.");
TRANSLATE_NOOP("FullscreenUI", "\nFix the problem and eject again.");
TRANSLATE_NOOP("FullscreenUI", "\nNot saved: {}. The card stays inserted until it can be saved.");
TRANSLATE_NOOP("FullscreenUI", "\nRestore the file and eject again, or use Replace File.");
TRANSLATE_NOOP("FullscreenUI", "\nThe game's data is still on the inserted card.");
TRANSLATE_NOOP("FullscreenUI", "\nThe game's unsaved data was written to {}.");
// TRANSLATION-STRING-AREA-END
#endif
