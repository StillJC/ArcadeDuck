// SPDX-FileCopyrightText: 2019-2024 Connor McLaughlin <stenzek@gmail.com>
// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only
//
// Modified for ArcadeDuck by StillJC, 2026.

#include "imgui_overlays.h"
#include "core/arcade/arcade_database.h"
#include "core/arcade/devices/jvs/namco_cyberlead.h"
#include "core/arcade/arcade_output.h"
#include "core/arcade/systems/konami/system573/konami_system573.h"
#include "cdrom.h"
#include "cpu_core_private.h"
#include "dma.h"
#include "fullscreen_ui.h"
#include "gpu.h"
#include "host.h"
#include "mdec.h"
#include "settings.h"
#include "spu.h"
#include "system.h"

#include "util/gpu_device.h"
#include "util/imgui_animated.h"
#include "util/imgui_fullscreen.h"
#include "util/imgui_manager.h"
#include "util/input_manager.h"
#include "util/media_capture.h"

#include "common/align.h"
#include "common/error.h"
#include "common/file_system.h"
#include "common/gsvector.h"
#include "common/log.h"
#include "common/path.h"
#include "common/string_util.h"
#include "common/thirdparty/SmallVector.h"
#include "common/timer.h"

#include "IconsEmoji.h"
#include "IconsPromptFont.h"
#include "fmt/chrono.h"
#include "imgui.h"
#include "imgui_internal.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cfloat>
#include <cmath>
#include <deque>
#include <mutex>
#include <span>
#include <string_view>
#include <vector>

Log_SetChannel(ImGuiManager);

static struct tm FormatLocalTime(time_t t)
{
  struct tm lt = {};
#ifdef _MSC_VER
  localtime_s(&lt, &t);
#else
  localtime_r(&t, &lt);
#endif
  return lt;
}

namespace ImGuiManager {
static void FormatProcessorStat(SmallStringBase& text, double usage, double time);
static void DrawPerformanceOverlay(float& position_y, float scale, float margin, float spacing);
static void DrawMediaCaptureOverlay(float& position_y, float scale, float margin, float spacing);
static void DrawFrameTimeOverlay(float& position_y, float scale, float margin, float spacing);
static void DrawMAMECheatOutputs();
static void DrawEnhancementsOverlay();
static void DrawInputsOverlay();
} // namespace ImGuiManager

static std::tuple<float, float> GetMinMax(std::span<const float> values)
{
  GSVector4 vmin(GSVector4::load<false>(values.data()));
  GSVector4 vmax(vmin);

  const u32 count = static_cast<u32>(values.size());
  const u32 aligned_count = Common::AlignDownPow2(count, 4);
  u32 i = 4;
  for (; i < aligned_count; i += 4)
  {
    const GSVector4 v(GSVector4::load<false>(&values[i]));
    vmin = vmin.min(v);
    vmax = vmax.max(v);
  }

  float min = std::min(vmin.x, std::min(vmin.y, std::min(vmin.z, vmin.w)));
  float max = std::max(vmax.x, std::max(vmax.y, std::max(vmax.z, vmax.w)));
  for (; i < count; i++)
  {
    min = std::min(min, values[i]);
    max = std::max(max, values[i]);
  }

  return std::tie(min, max);
}

void Host::DisplayLoadingScreen(const char* message, int progress_min /*= -1*/, int progress_max /*= -1*/,
                                int progress_value /*= -1*/)
{
  if (!g_gpu_device)
  {
    INFO_LOG("{}: {}/{}", message, progress_value, progress_max);
    return;
  }

  const auto& io = ImGui::GetIO();
  const float scale = ImGuiManager::GetGlobalScale();
  const float width = (400.0f * scale);
  const bool has_progress = (progress_min < progress_max);

  // eat the last imgui frame, it might've been partially rendered by the caller.
  ImGui::EndFrame();
  ImGui::NewFrame();

  const float logo_width = 260.0f * scale;
  const float logo_height = 260.0f * scale;

  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
  ImGui::SetNextWindowSize(ImVec2(logo_width, logo_height), ImGuiCond_Always);
  ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, (io.DisplaySize.y * 0.5f) - (50.0f * scale)),
                          ImGuiCond_Always, ImVec2(0.5f, 0.5f));
  if (ImGui::Begin("LoadingScreenLogo", nullptr,
                   ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoFocusOnAppearing |
                     ImGuiWindowFlags_NoBackground))
  {
    GPUTexture* tex = ImGuiFullscreen::GetCachedTexture("images/duck.png");
    if (tex)
    {
      const ImRect image_rect = ImGuiFullscreen::CenterImage(
        ImVec2(logo_width, logo_height), ImVec2(static_cast<float>(tex->GetWidth()), static_cast<float>(tex->GetHeight())));
      const double phase = std::fmod(Common::Timer::ConvertValueToSeconds(Common::Timer::GetCurrentValue()), 2.5);
      const float alpha = static_cast<float>(0.5 + 0.5 * std::cos(phase * (6.283185307179586 / 2.5)));
      ImGui::SetCursorPos(image_rect.Min);
      ImGui::Image(tex, image_rect.GetSize(), ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f),
                   ImVec4(1.0f, 1.0f, 1.0f, alpha));
    }
  }
  ImGui::End();
  ImGui::PopStyleVar(2);

  const float padding_and_rounding = 18.0f * scale;
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, padding_and_rounding);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(padding_and_rounding, padding_and_rounding));
  ImGui::SetNextWindowSize(ImVec2(width, (has_progress ? 90.0f : 55.0f) * scale), ImGuiCond_Always);
  ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, (io.DisplaySize.y * 0.5f) + (100.0f * scale)),
                          ImGuiCond_Always, ImVec2(0.5f, 0.0f));
  if (ImGui::Begin("LoadingScreen", nullptr,
                   ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoFocusOnAppearing))
  {
    if (has_progress)
    {
      ImGui::TextUnformatted(message);

      TinyString buf;
      buf.format("{}/{}", progress_value, progress_max);

      const ImVec2 prog_size = ImGui::CalcTextSize(buf.c_str(), buf.end_ptr());
      ImGui::SameLine();
      ImGui::SetCursorPosX(width - padding_and_rounding - prog_size.x);
      ImGui::TextUnformatted(buf.c_str(), buf.end_ptr());
      ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 5.0f);

      ImGui::ProgressBar(static_cast<float>(progress_value) / static_cast<float>(progress_max - progress_min),
                         ImVec2(-1.0f, 0.0f), "");
      INFO_LOG("{}: {}", message, buf);
    }
    else
    {
      const ImVec2 text_size(ImGui::CalcTextSize(message));
      ImGui::SetCursorPosX((width - text_size.x) / 2.0f);
      ImGui::TextUnformatted(message);
      INFO_LOG(message);
    }
  }
  ImGui::End();
  ImGui::PopStyleVar(2);

  ImGui::EndFrame();

  // TODO: Glass effect or something.

  if (g_gpu_device->BeginPresent(false))
  {
    g_gpu_device->RenderImGui();
    g_gpu_device->EndPresent(false);
  }

  ImGui::NewFrame();
}

void ImGuiManager::RenderDebugWindows()
{
  if (System::IsValid())
  {
    if (g_settings.debugging.show_gpu_state)
      g_gpu->DrawDebugStateWindow();
    if (g_settings.debugging.show_cdrom_state)
      CDROM::DrawDebugWindow();
    if (g_settings.debugging.show_timers_state)
      Timers::DrawDebugStateWindow();
    if (g_settings.debugging.show_spu_state)
      SPU::DrawDebugStateWindow();
    if (g_settings.debugging.show_mdec_state)
      MDEC::DrawDebugStateWindow();
    if (g_settings.debugging.show_dma_state)
      DMA::DrawDebugStateWindow();
    if (g_settings.debugging.show_arcade_outputs)
      Arcade::Output::DrawDebugWindow();
  }
}

static bool IsCyberLeadLEDGame()
{
  // Asked every presented frame; the answer only changes with the game.
  thread_local std::string s_serial;
  thread_local bool s_result = false;
  const std::string& serial = System::GetGameSerial();
  if (serial == s_serial)
    return s_result;

  s_serial = serial;
  s_result = Arcade::JVS::NamcoCyberLead::IsCyberLeadGame(serial);
  return s_result;
}

struct CyberLeadLEDSnapshot
{
  std::array<u8, 96 * 16> pixels{};
  std::array<u32, 4> levels{};
  u16 start_address = 0;
  u32 scroll_x = 0;
  u32 scroll_y = 0;
  u64 generation = 0;
  bool valid = false;
};

static std::mutex s_cyber_lead_led_snapshot_mutex;
static CyberLeadLEDSnapshot s_cyber_lead_led_snapshot;

// CPU-thread copy of what the shared snapshot currently holds.
static std::string s_cyber_lead_led_snapshot_serial;
static u64 s_cyber_lead_led_snapshot_generation = 0;
static bool s_cyber_lead_led_snapshot_valid = false;

// Bumped whenever the shared snapshot changes, so the LED window can skip repaints.
static std::atomic<u64> s_cyber_lead_led_snapshot_version{0};

static void UpdateCyberLeadLEDSnapshot()
{
  // Only the attached panel and the separate LED window read the snapshot.
  if (!Arcade::JVS::NamcoCyberLead::IsLEDHardwareActive() ||
      g_settings.arcade_namco_system12_cyber_lead_led_mode == 0 || !IsCyberLeadLEDGame())
  {
    if (s_cyber_lead_led_snapshot_valid)
    {
      const std::lock_guard lock(s_cyber_lead_led_snapshot_mutex);
      s_cyber_lead_led_snapshot = {};
      s_cyber_lead_led_snapshot_valid = false;
      s_cyber_lead_led_snapshot_version.fetch_add(1, std::memory_order_release);
    }
    return;
  }

  const Arcade::JVS::NamcoCyberLead* const device = Arcade::JVS::NamcoCyberLead::GetActive();
  if (s_cyber_lead_led_snapshot_valid && device)
  {
    const Arcade::JVS::NamcoCyberLeadLEDDevice::FrameState& frame = device->GetLEDDevice().GetFrameState();
    if (frame.valid && frame.generation == s_cyber_lead_led_snapshot_generation &&
        System::GetGameSerial() == s_cyber_lead_led_snapshot_serial)
    {
      return;
    }
  }

  CyberLeadLEDSnapshot snapshot;
  snapshot.valid = device && device->CopyLEDFrame(std::span<u8>(snapshot.pixels.data(), snapshot.pixels.size()),
                                                  &snapshot.levels, &snapshot.start_address, &snapshot.scroll_x,
                                                  &snapshot.scroll_y, &snapshot.generation);
  s_cyber_lead_led_snapshot_serial = System::GetGameSerial();
  s_cyber_lead_led_snapshot_generation = snapshot.generation;
  s_cyber_lead_led_snapshot_valid = snapshot.valid;

  const std::lock_guard lock(s_cyber_lead_led_snapshot_mutex);
  s_cyber_lead_led_snapshot = snapshot;
  s_cyber_lead_led_snapshot_version.fetch_add(1, std::memory_order_release);
}

static bool CopyCyberLeadLEDSnapshot(CyberLeadLEDSnapshot* snapshot)
{
  const std::lock_guard lock(s_cyber_lead_led_snapshot_mutex);
  if (!s_cyber_lead_led_snapshot.valid)
    return false;

  *snapshot = s_cyber_lead_led_snapshot;
  return true;
}

namespace ImGuiManager {
bool CopyCyberLeadLEDFrameSnapshot(std::span<u8> pixels);
u64 GetCyberLeadLEDSnapshotVersion();
}

u64 ImGuiManager::GetCyberLeadLEDSnapshotVersion()
{
  return s_cyber_lead_led_snapshot_version.load(std::memory_order_acquire);
}

bool ImGuiManager::CopyCyberLeadLEDFrameSnapshot(std::span<u8> pixels)
{
  const std::lock_guard lock(s_cyber_lead_led_snapshot_mutex);
  if (!s_cyber_lead_led_snapshot.valid || pixels.size() < s_cyber_lead_led_snapshot.pixels.size())
    return false;

  std::copy(s_cyber_lead_led_snapshot.pixels.begin(), s_cyber_lead_led_snapshot.pixels.end(), pixels.begin());
  return true;
}

static void DrawCyberLeadLEDAttached(float scale)
{
  static constexpr u32 WIDTH = 96;
  static constexpr u32 HEIGHT = 16;

  const u32 mode = g_settings.arcade_namco_system12_cyber_lead_led_mode;
  if (mode != 1 && mode != 2)
    return;

  CyberLeadLEDSnapshot snapshot;
  if (!CopyCyberLeadLEDSnapshot(&snapshot))
    return;

  const ImVec2 display = ImGui::GetIO().DisplaySize;
  if (display.x <= 0.0f || display.y <= 0.0f || !g_gpu)
    return;

  GSVector4i panel_rect;
  if (!g_gpu->CalculateCyberLeadLEDAttachedRect(
        static_cast<s32>(display.x), static_cast<s32>(display.y), !g_settings.debugging.show_vram, true, &panel_rect))
  {
    return;
  }

  const float grid_width = static_cast<float>(panel_rect.width());
  const float grid_height = static_cast<float>(panel_rect.height());
  const float grid_x = static_cast<float>(panel_rect.x);
  const float grid_y = static_cast<float>(panel_rect.y);
  const float nominal_cell = std::max(
    1.0f, std::floor(std::min(grid_width / static_cast<float>(WIDTH), grid_height / static_cast<float>(HEIGHT))));
  const s32 gap = static_cast<s32>(
    std::clamp(std::round(nominal_cell * 0.12f), 1.0f, std::max(nominal_cell - 1.0f, 1.0f)));
  const float pad = std::max(2.0f, std::ceil(scale * 4.0f));

  ImDrawList* const dl = ImGui::GetBackgroundDrawList();
  dl->AddRectFilled(ImVec2(grid_x, grid_y), ImVec2(grid_x + grid_width, grid_y + grid_height),
                    IM_COL32(0, 0, 0, 255));

  static constexpr std::array<std::array<ImU32, 4>, 9> COLOR_PALETTES = {{
    {{IM_COL32(20, 16, 8, 255), IM_COL32(96, 64, 8, 255), IM_COL32(208, 128, 8, 255),
      IM_COL32(255, 210, 64, 255)}},
    {{IM_COL32(20, 5, 5, 255), IM_COL32(96, 8, 8, 255), IM_COL32(208, 20, 12, 255),
      IM_COL32(255, 64, 48, 255)}},
    {{IM_COL32(20, 10, 4, 255), IM_COL32(96, 40, 4, 255), IM_COL32(208, 88, 8, 255),
      IM_COL32(255, 160, 32, 255)}},
    {{IM_COL32(20, 18, 4, 255), IM_COL32(96, 80, 4, 255), IM_COL32(208, 176, 8, 255),
      IM_COL32(255, 240, 64, 255)}},
    {{IM_COL32(4, 18, 6, 255), IM_COL32(8, 80, 12, 255), IM_COL32(16, 176, 24, 255),
      IM_COL32(64, 255, 80, 255)}},
    {{IM_COL32(4, 16, 18, 255), IM_COL32(8, 72, 80, 255), IM_COL32(16, 160, 176, 255),
      IM_COL32(64, 240, 255, 255)}},
    {{IM_COL32(4, 6, 20, 255), IM_COL32(8, 20, 96, 255), IM_COL32(16, 48, 208, 255),
      IM_COL32(64, 112, 255, 255)}},
    {{IM_COL32(12, 5, 20, 255), IM_COL32(52, 12, 96, 255), IM_COL32(120, 24, 208, 255),
      IM_COL32(200, 80, 255, 255)}},
    {{IM_COL32(12, 12, 12, 255), IM_COL32(72, 72, 72, 255), IM_COL32(176, 176, 176, 255),
      IM_COL32(255, 255, 255, 255)}},
  }};
  const auto& colors =
    COLOR_PALETTES[std::min<u8>(g_settings.arcade_namco_system12_cyber_lead_led_color, 8)];

  for (u32 y = 0; y < HEIGHT; y++)
  {
    const s32 cell_top = panel_rect.y + ((static_cast<s32>(y) * panel_rect.height()) / static_cast<s32>(HEIGHT));
    const s32 cell_bottom =
      panel_rect.y + ((static_cast<s32>(y + 1) * panel_rect.height()) / static_cast<s32>(HEIGHT));
    const s32 dot_bottom = std::max(cell_top + 1, cell_bottom - gap);
    for (u32 x = 0; x < WIDTH; x++)
    {
      const s32 cell_left = panel_rect.x + ((static_cast<s32>(x) * panel_rect.width()) / static_cast<s32>(WIDTH));
      const s32 cell_right =
        panel_rect.x + ((static_cast<s32>(x + 1) * panel_rect.width()) / static_cast<s32>(WIDTH));
      const s32 dot_right = std::max(cell_left + 1, cell_right - gap);
      const float dot_size = static_cast<float>(std::min(dot_right - cell_left, dot_bottom - cell_top));
      const u8 level = snapshot.pixels[(y * WIDTH) + x] & 3;
      dl->AddRectFilled(ImVec2(static_cast<float>(cell_left), static_cast<float>(cell_top)),
                        ImVec2(static_cast<float>(dot_right), static_cast<float>(dot_bottom)), colors[level],
                        std::min(1.0f, dot_size * 0.2f));
    }
  }

  if (g_settings.debugging.show_arcade_outputs)
  {
    ImFont* const font = ImGuiManager::GetStandardFont();
    const float font_size = font->FontSize;
    const float side_space = grid_x;
    if (side_space > (font_size * 10.0f))
    {
      const float text_x = pad;
      const float text_y = grid_y + pad;
      LargeString meta;
      meta.append_format("gen={} start={:04X}\nscroll={},{} lit={}",
                         snapshot.generation, snapshot.start_address, snapshot.scroll_x, snapshot.scroll_y,
                         snapshot.levels[1] + snapshot.levels[2] + snapshot.levels[3]);
      ImDrawList* const debug_dl = ImGui::GetForegroundDrawList();
      debug_dl->AddText(font, font_size, ImVec2(text_x, text_y), IM_COL32(255, 208, 96, 255), "CYBER LEAD LED");
      debug_dl->AddText(font, font_size, ImVec2(text_x, text_y + font_size + 2.0f),
                        IM_COL32(255, 255, 255, 255), meta.c_str(), meta.end_ptr());
    }
  }
}

static void DrawPunchMatrixAttached()
{
  const u8 mode = g_settings.arcade_punch_matrix_mode;
  if ((mode != 1 && mode != 2) || !g_gpu || !KonamiSystem573::IsPunchMatrixGame(System::GetGameSerial()))
    return;

  const auto matrix = KonamiSystem573::GetPunchMatrixSnapshot();
  if (!matrix)
    return;

  const ImVec2 display = ImGui::GetIO().DisplaySize;
  GSVector4i panel_rect;
  if (!g_gpu->CalculateCyberLeadLEDAttachedRect(static_cast<s32>(display.x), static_cast<s32>(display.y),
                                               !g_settings.debugging.show_vram, true, &panel_rect, true))
    return;

  const float pitch = std::min(panel_rect.width() / 64.0f, panel_rect.height() / 16.0f);
  const float x = panel_rect.x + (panel_rect.width() - pitch * 64.0f) * 0.5f;
  const float y = panel_rect.y + (panel_rect.height() - pitch * 16.0f) * 0.5f;
  static constexpr std::array<ImU32, 4> colors = {{
    IM_COL32(28, 22, 18, 255), IM_COL32(255, 40, 24, 255),
    IM_COL32(32, 230, 48, 255), IM_COL32(255, 140, 20, 255),
  }};
  ImDrawList* const dl = ImGui::GetBackgroundDrawList();
  dl->AddRectFilled(ImVec2(x, y), ImVec2(x + pitch * 64.0f, y + pitch * 16.0f), IM_COL32(12, 12, 12, 255));
  for (u32 row = 0; row < 16; row++)
  {
    for (u32 col = 0; col < 64; col++)
    {
      dl->AddCircleFilled(ImVec2(x + (col + 0.5f) * pitch, y + (row + 0.5f) * pitch),
                          pitch * 0.36f, colors[(*matrix)[row * 64 + col] & 3], 6);
    }
  }
}

void ImGuiManager::RenderCabinetOverlays()
{
  if (System::GetState() == System::State::Shutdown)
    return;

  UpdateCyberLeadLEDSnapshot();
  DrawCyberLeadLEDAttached(ImGuiManager::GetGlobalScale());
  DrawPunchMatrixAttached();
}

void ImGuiManager::RenderPunchManiaOverlay()
{
  // 0: off, 1: bezel, 2: game image, 3: both.
  const u8 mode = g_settings.display_fighting_mania_overlay;
  if (mode == 0 || !System::IsValid() || !g_gpu || g_settings.debugging.show_vram ||
      g_settings.display_rotation != DisplayRotation::Normal)
  {
    return;
  }

  const std::string& serial = System::GetGameSerial();
  if (!KonamiSystem573::IsPunchMatrixGame(serial))
  {
    return;
  }

  const s32 window_width = g_gpu_device->GetWindowWidth();
  const s32 window_height = g_gpu_device->GetWindowHeight();
  if (window_width <= 0 || window_height <= 0)
    return;

  GSVector4i display_rect, draw_rect;
  g_gpu->CalculatePresentationDrawRect(window_width, window_height, true, true, &display_rect, &draw_rect);
  const float left = static_cast<float>(draw_rect.x);
  const float top = static_cast<float>(draw_rect.y);
  const float width = static_cast<float>(draw_rect.width());
  const float height = static_cast<float>(draw_rect.height());
  if (width <= 0.0f || height <= 0.0f)
    return;

  static constexpr std::array<std::string_view, 6> lamp_names = {{
    "left top lamp", "right top lamp", "left middle lamp", "right middle lamp", "left bottom lamp",
    "right bottom lamp",
  }};
  static constexpr std::array<std::string_view, 6> pad_names = {{
    "left top pad", "right top pad", "left middle pad", "right middle pad", "left bottom pad", "right bottom pad",
  }};
  static constexpr std::array<float, 3> row_positions = {{0.503f, 0.673f, 0.841f}};
  static constexpr std::array<const char*, 6> labels = {{"UL", "UR", "ML", "MR", "LL", "LR"}};
  const u32 lamps = Arcade::Output::GetActiveMask(lamp_names);
  std::array<s32, 6> pad_positions;
  Arcade::Output::GetValues(pad_names, pad_positions);
  const float right = left + width;
  const float right_space = static_cast<float>(window_width) - right;
  const float base_radius = std::min(width * 0.065f, height * 0.085f);
  const float radius = base_radius * (static_cast<float>(g_settings.display_fighting_mania_overlay_size) / 100.0f);
  const float bezel_radius = std::min(radius, std::min(left, right_space) * 0.42f);
  const bool bezel = (mode & 1) != 0 && bezel_radius >= base_radius * 0.35f;
  const bool screen = (mode & 2) != 0 || !bezel;

  static constexpr std::array<ImU32, 4> colors = {{
    IM_COL32(255, 80, 32, 255), IM_COL32(255, 190, 32, 255), IM_COL32(48, 230, 88, 255),
    IM_COL32(255, 255, 255, 255),
  }};
  const ImU32 rgb = colors[g_settings.display_fighting_mania_overlay_color] & ~IM_COL32_A_MASK;
  const auto with_opacity = [](ImU32 color, u32 alpha) {
    alpha = alpha * g_settings.display_fighting_mania_overlay_opacity / 100;
    return (color & ~IM_COL32_A_MASK) | (alpha << IM_COL32_A_SHIFT);
  };
  const ImU32 active_edge = with_opacity(rgb, 255);
  const ImU32 active_highlight = with_opacity(IM_COL32(255, 255, 255, 255), 255);
  ImDrawList* const dl = ImGui::GetBackgroundDrawList();
  for (u32 i = 0; i < lamp_names.size(); i++)
  {
    const bool active = (lamps & (u32(1) << i)) != 0;
    const bool right_side = (i & 1) != 0;
    const float y = top + height * row_positions[i / 2];

    // White shows how far the pad is out, as MAME's pnchmn layout: clear at rest (50), opaque fully out (150). The
    // lamp is drawn over it.
    const u32 extension = static_cast<u32>(std::clamp(pad_positions[i] - 50, 0, 100) * 255 / 100);

    if (screen && (active || extension != 0))
    {
      const ImVec2 center(left + width * (right_side ? 0.900f : 0.099f), y);
      if (extension != 0)
      {
        dl->AddCircleFilled(center, radius, with_opacity(IM_COL32(255, 255, 255, 255), extension * 80 / 255), 32);
        dl->AddCircle(center, radius, with_opacity(IM_COL32(255, 255, 255, 255), extension), 32,
                      std::max(radius * 0.09f, 1.0f));
      }
      if (active)
      {
        dl->AddCircleFilled(center, radius, with_opacity(rgb, 80), 32);
        dl->AddCircle(center, radius, active_edge, 32, std::max(radius * 0.09f, 1.0f));
        dl->AddCircle(center, radius * 1.08f, active_highlight, 32, std::max(radius * 0.035f, 1.0f));
      }
    }

    const bool framed = active || g_settings.display_fighting_mania_show_inactive;
    if (bezel && (framed || extension != 0))
    {
      const ImVec2 center(right_side ? right + right_space * 0.5f : left * 0.5f, y);
      if (!active && framed)
        dl->AddCircleFilled(center, bezel_radius, with_opacity(IM_COL32(24, 30, 40, 255), 220), 32);
      if (extension != 0)
        dl->AddCircleFilled(center, bezel_radius, with_opacity(IM_COL32(255, 255, 255, 255), extension), 32);
      if (active)
        dl->AddCircleFilled(center, bezel_radius, with_opacity(rgb, 235), 32);

      if (framed)
      {
        const ImU32 edge = active ? active_highlight : with_opacity(IM_COL32(112, 128, 144, 255), 255);
        dl->AddCircle(center, bezel_radius, edge, 32, std::max(bezel_radius * 0.08f, 1.0f));
        ImFont* const font = ImGuiManager::GetStandardFont();
        const float font_size = bezel_radius;
        const ImVec2 text_size = font->CalcTextSizeA(font_size, FLT_MAX, 0.0f, labels[i]);
        dl->AddText(font, font_size, ImVec2(center.x - text_size.x * 0.5f, center.y - text_size.y * 0.5f),
                    (active || extension >= 128) ? with_opacity(IM_COL32(16, 20, 24, 255), 255) : edge, labels[i]);
      }
    }
  }
}

void ImGuiManager::RenderTextOverlays()
{
  const System::State state = System::GetState();
  if (state != System::State::Shutdown)
  {
    const float scale = ImGuiManager::GetGlobalScale();
    const float margin = std::ceil(10.0f * scale);
    const float spacing = std::ceil(5.0f * scale);
    float position_y = margin;
    DrawPerformanceOverlay(position_y, scale, margin, spacing);
    DrawFrameTimeOverlay(position_y, scale, margin, spacing);
    DrawMediaCaptureOverlay(position_y, scale, margin, spacing);
    DrawMAMECheatOutputs();

    if (g_settings.display_show_enhancements && state != System::State::Paused)
      DrawEnhancementsOverlay();

    if (g_settings.display_show_inputs && state != System::State::Paused)
      DrawInputsOverlay();
  }
}

void ImGuiManager::DrawMAMECheatOutputs()
{
  const std::vector<System::MAMECheatOutputInfo> outputs = System::GetMAMECheatOutputs();
  if (outputs.empty())
    return;

  ImFont* const font = ImGuiManager::GetFixedFont();
  const ImGuiIO& io = ImGui::GetIO();
  const float scale = ImGuiManager::GetGlobalScale();
  const float line_height = std::ceil(font->FontSize + scale);
  const s32 line_count = std::max<s32>(static_cast<s32>(std::floor(io.DisplaySize.y / line_height)), 1);

  std::vector<const System::MAMECheatOutputInfo*> lines(static_cast<size_t>(line_count), nullptr);
  // MAME uses positive lines from the top, negative lines from the bottom, and line 0 as the next line
  // relative to the previous output request.
  s32 last_line = 0;
  for (const System::MAMECheatOutputInfo& output : outputs)
  {
    s32 requested_line = output.line;
    if (requested_line == 0)
      requested_line = (last_line >= 0) ? (last_line + 1) : (last_line - 1);
    last_line = requested_line;

    s32 line_index = (requested_line < 0) ? (line_count + requested_line) : (requested_line - 1);
    line_index = std::clamp(line_index, 0, line_count - 1);
    lines[static_cast<size_t>(line_index)] = &output;
  }

  ImDrawList* const dl = ImGui::GetForegroundDrawList();
  const float horizontal_margin = std::ceil(4.0f * scale);
  const float shadow_offset = std::max(std::ceil(scale), 1.0f);
  const ImU32 text_color = IM_COL32(255, 255, 255, 255);
  const ImU32 shadow_color = IM_COL32(0, 0, 0, 255);

  for (s32 line_index = 0; line_index < line_count; line_index++)
  {
    const System::MAMECheatOutputInfo* const output = lines[static_cast<size_t>(line_index)];
    if (!output || output->text.empty())
      continue;

    const char* const text_begin = output->text.data();
    const char* const text_end = text_begin + output->text.size();
    const ImVec2 text_size =
      font->CalcTextSizeA(font->FontSize, std::numeric_limits<float>::max(), -1.0f, text_begin, text_end);

    float position_x = horizontal_margin;
    switch (output->alignment)
    {
      case System::MAMECheatOutputAlignment::Center:
        position_x = (io.DisplaySize.x - text_size.x) * 0.5f;
        break;
      case System::MAMECheatOutputAlignment::Right:
        position_x = io.DisplaySize.x - horizontal_margin - text_size.x;
        break;
      default:
        break;
    }
    position_x = std::max(position_x, 0.0f);

    const float position_y = static_cast<float>(line_index) * line_height;
    dl->AddText(font, font->FontSize, ImVec2(position_x + shadow_offset, position_y + shadow_offset), shadow_color,
                text_begin, text_end);
    dl->AddText(font, font->FontSize, ImVec2(position_x, position_y), text_color, text_begin, text_end);
  }
}

void ImGuiManager::FormatProcessorStat(SmallStringBase& text, double usage, double time)
{
  // Some values, such as GPU (and even CPU to some extent) can be out of phase with the wall clock,
  // which the processor time is divided by to get a utilization percentage. Let's clamp it at 100%,
  // so that people don't get confused, and remove the decimal places when it's there while we're at it.
  if (usage >= 99.95)
    text.append_format("100% ({:.2f}ms)", time);
  else
    text.append_format("{:.1f}% ({:.2f}ms)", usage, time);
}

void ImGuiManager::DrawPerformanceOverlay(float& position_y, float scale, float margin, float spacing)
{
  if (!(g_settings.display_show_fps || g_settings.display_show_speed || g_settings.display_show_gpu_stats ||
        g_settings.display_show_resolution || g_settings.display_show_cpu_usage ||
        (g_settings.display_show_status_indicators &&
         (System::IsPaused() || System::IsFastForwardEnabled() || System::IsTurboEnabled()))))
  {
    return;
  }

  const float shadow_offset = std::ceil(1.0f * scale);
  ImFont* fixed_font = ImGuiManager::GetFixedFont();
  ImFont* standard_font = ImGuiManager::GetStandardFont();
  ImDrawList* dl = ImGui::GetBackgroundDrawList();
  SmallString text;
  ImVec2 text_size;

#define DRAW_LINE(font, text, color)                                                                                   \
  do                                                                                                                   \
  {                                                                                                                    \
    text_size =                                                                                                        \
      font->CalcTextSizeA(font->FontSize, std::numeric_limits<float>::max(), -1.0f, (text), nullptr, nullptr);         \
    dl->AddText(                                                                                                       \
      font, font->FontSize,                                                                                            \
      ImVec2(ImGui::GetIO().DisplaySize.x - margin - text_size.x + shadow_offset, position_y + shadow_offset),         \
      IM_COL32(0, 0, 0, 100), text.c_str(), text.end_ptr());                                                           \
    dl->AddText(font, font->FontSize, ImVec2(ImGui::GetIO().DisplaySize.x - margin - text_size.x, position_y), color,  \
                (text));                                                                                               \
    position_y += text_size.y + spacing;                                                                               \
  } while (0)

  const System::State state = System::GetState();
  if (state == System::State::Running)
  {
    const float speed = System::GetEmulationSpeed();
    if (g_settings.display_show_fps)
      text.append_format("G: {:.2f} | V: {:.2f}", System::GetFPS(), System::GetVPS());
    if (g_settings.display_show_speed)
    {
      text.append_format("{}{}%", text.empty() ? "" : " | ", static_cast<u32>(std::round(speed)));

      const float target_speed = System::GetTargetSpeed();
      if (target_speed <= 0.0f)
        text.append(" (Max)");
      else
        text.append_format(" ({:.0f}%)", target_speed * 100.0f);
    }
    if (!text.empty())
    {
      ImU32 color;
      if (speed < 95.0f)
        color = IM_COL32(255, 100, 100, 255);
      else if (speed > 105.0f)
        color = IM_COL32(100, 255, 100, 255);
      else
        color = IM_COL32(255, 255, 255, 255);

      DRAW_LINE(fixed_font, text, color);
    }

    if (g_settings.display_show_gpu_stats)
    {
      g_gpu->GetStatsString(text);
      DRAW_LINE(fixed_font, text, IM_COL32(255, 255, 255, 255));

      g_gpu->GetMemoryStatsString(text);
      DRAW_LINE(fixed_font, text, IM_COL32(255, 255, 255, 255));
    }

    if (g_settings.display_show_resolution)
    {
      // TODO: this seems wrong?
      const auto [effective_width, effective_height] = g_gpu->GetEffectiveDisplayResolution();
      const bool interlaced = g_gpu->IsInterlacedDisplayEnabled();
      const bool pal = g_gpu->IsInPALMode();
      text.format("{}x{} {} {}", effective_width, effective_height, pal ? "PAL" : "NTSC",
                  interlaced ? "Interlaced" : "Progressive");
      DRAW_LINE(fixed_font, text, IM_COL32(255, 255, 255, 255));
    }

    if (g_settings.display_show_latency_stats)
    {
      System::FormatLatencyStats(text);
      DRAW_LINE(fixed_font, text, IM_COL32(255, 255, 255, 255));
    }

    if (g_settings.display_show_cpu_usage)
    {
      text.format("{:.2f}ms | {:.2f}ms | {:.2f}ms", System::GetMinimumFrameTime(), System::GetAverageFrameTime(),
                  System::GetMaximumFrameTime());
      DRAW_LINE(fixed_font, text, IM_COL32(255, 255, 255, 255));

      if (g_settings.cpu_overclock_active || CPU::g_state.using_interpreter ||
          g_settings.cpu_execution_mode != CPUExecutionMode::Recompiler || g_settings.cpu_recompiler_icache ||
          g_settings.cpu_recompiler_memory_exceptions)
      {
        bool first = true;
        text.assign("CPU[");
        if (g_settings.cpu_overclock_active)
        {
          text.append_format("{}", g_settings.GetCPUOverclockPercent());
          first = false;
        }
        if (CPU::g_state.using_interpreter)
        {
          text.append_format("{}{}", first ? "" : "/", "I");
          first = false;
        }
        else if (g_settings.cpu_execution_mode == CPUExecutionMode::CachedInterpreter)
        {
          text.append_format("{}{}", first ? "" : "/", "CI");
          first = false;
        }
        else if (g_settings.cpu_execution_mode == CPUExecutionMode::NewRec)
        {
          text.append_format("{}{}", first ? "" : "/", "NR");
          first = false;
        }
        else
        {
          if (g_settings.cpu_recompiler_icache)
          {
            text.append_format("{}{}", first ? "" : "/", "IC");
            first = false;
          }
          if (g_settings.cpu_recompiler_memory_exceptions)
          {
            text.append_format("{}{}", first ? "" : "/", "ME");
            first = false;
          }
        }

        text.append("]: ");
      }
      else
      {
        text.assign("CPU: ");
      }
      FormatProcessorStat(text, System::GetCPUThreadUsage(), System::GetCPUThreadAverageTime());
      DRAW_LINE(fixed_font, text, IM_COL32(255, 255, 255, 255));

      if (g_gpu->GetSWThread())
      {
        text.assign("SW: ");
        FormatProcessorStat(text, System::GetSWThreadUsage(), System::GetSWThreadAverageTime());
        DRAW_LINE(fixed_font, text, IM_COL32(255, 255, 255, 255));
      }

      if (MediaCapture* cap = System::GetMediaCapture())
      {
        text.assign("CAP: ");
        FormatProcessorStat(text, cap->GetCaptureThreadUsage(), cap->GetCaptureThreadTime());
        DRAW_LINE(fixed_font, text, IM_COL32(255, 255, 255, 255));
      }
    }

    if (g_settings.display_show_gpu_usage && g_gpu_device->IsGPUTimingEnabled())
    {
      text.assign("GPU: ");
      FormatProcessorStat(text, System::GetGPUUsage(), System::GetGPUAverageTime());
      DRAW_LINE(fixed_font, text, IM_COL32(255, 255, 255, 255));
    }

    if (g_settings.display_show_status_indicators)
    {
      const bool rewinding = System::IsRewinding();
      if (rewinding || System::IsFastForwardEnabled() || System::IsTurboEnabled())
      {
        text.assign(rewinding ? ICON_EMOJI_FAST_REVERSE : ICON_EMOJI_FAST_FORWARD);
        DRAW_LINE(standard_font, text, IM_COL32(255, 255, 255, 255));
      }
    }
  }
  else if (g_settings.display_show_status_indicators && state == System::State::Paused &&
           !FullscreenUI::HasActiveWindow())
  {
    text.assign(ICON_EMOJI_PAUSE);
    DRAW_LINE(standard_font, text, IM_COL32(255, 255, 255, 255));
  }

#undef DRAW_LINE
}

void ImGuiManager::DrawEnhancementsOverlay()
{
  LargeString text;
  const char* const timing_name = System::IsArcadeVideoTiming() ?
                                    (System::IsPALVideoTiming() ? "PAL-derived" : "NTSC-derived") :
                                    Settings::GetConsoleRegionName(System::GetRegion());
  text.append_format("{} {}-{}", timing_name,
                     GPUDevice::RenderAPIToString(g_gpu_device->GetRenderAPI()),
                     g_gpu->IsHardwareRenderer() ? "HW" : "SW");

  if (g_settings.rewind_enable)
    text.append_format(" RW={}/{}", g_settings.rewind_save_frequency, g_settings.rewind_save_slots);
  if (g_settings.IsRunaheadEnabled())
    text.append_format(" RA={}", g_settings.runahead_frames);

  if (g_settings.cpu_overclock_active)
    text.append_format(" CPU={}%", g_settings.GetCPUOverclockPercent());
  if (g_settings.enable_8mb_ram)
    text.append(" 8MB");
  if (g_settings.cdrom_read_speedup != 1)
    text.append_format(" CDR={}x", g_settings.cdrom_read_speedup);
  if (g_settings.cdrom_seek_speedup != 1)
    text.append_format(" CDS={}x", g_settings.cdrom_seek_speedup);
  if (g_settings.gpu_resolution_scale != 1)
    text.append_format(" IR={}x", g_settings.gpu_resolution_scale);
  if (g_settings.gpu_multisamples != 1)
  {
    text.append_format(" {}x{}", g_settings.gpu_multisamples, g_settings.gpu_per_sample_shading ? "SSAA" : "MSAA");
  }
  if (g_settings.gpu_true_color)
  {
    if (g_settings.gpu_debanding)
    {
      text.append(" TrueColDeband");
    }
    else
    {
      text.append(" TrueCol");
    }
  }
  if (g_settings.gpu_disable_interlacing)
    text.append(" ForceProg");
  if (g_settings.gpu_force_ntsc_timings && System::IsPALVideoTiming())
    text.append(" PAL60");
  if (g_settings.gpu_texture_filter != GPUTextureFilter::Nearest)
  {
    if (g_settings.gpu_sprite_texture_filter != g_settings.gpu_texture_filter)
    {
      text.append_format(" {}/{}", Settings::GetTextureFilterName(g_settings.gpu_texture_filter),
                         Settings::GetTextureFilterName(g_settings.gpu_sprite_texture_filter));
    }
    else
    {
      text.append_format(" {}", Settings::GetTextureFilterName(g_settings.gpu_texture_filter));
    }
  }
  if (g_settings.gpu_widescreen_hack && g_settings.display_aspect_ratio != DisplayAspectRatio::Auto &&
      g_settings.display_aspect_ratio != DisplayAspectRatio::R4_3)
  {
    text.append(" WSHack");
  }
  if (g_settings.gpu_line_detect_mode != GPULineDetectMode::Disabled)
    text.append_format(" LD={}", Settings::GetLineDetectModeName(g_settings.gpu_line_detect_mode));
  if (g_settings.gpu_pgxp_enable)
  {
    text.append(" PGXP");
    if (g_settings.gpu_pgxp_culling)
      text.append("/Cull");
    if (g_settings.gpu_pgxp_texture_correction)
      text.append("/Tex");
    if (g_settings.gpu_pgxp_color_correction)
      text.append("/Col");
    if (g_settings.gpu_pgxp_vertex_cache)
      text.append("/VC");
    if (g_settings.gpu_pgxp_cpu)
      text.append("/CPU");
    if (g_settings.gpu_pgxp_depth_buffer)
      text.append("/Depth");
  }

  const float scale = ImGuiManager::GetGlobalScale();
  const float shadow_offset = 1.0f * scale;
  const float margin = 10.0f * scale;
  ImFont* font = ImGuiManager::GetFixedFont();
  const float position_y = ImGui::GetIO().DisplaySize.y - margin - font->FontSize;

  ImDrawList* dl = ImGui::GetBackgroundDrawList();
  ImVec2 text_size = font->CalcTextSizeA(font->FontSize, std::numeric_limits<float>::max(), -1.0f, text.c_str(),
                                         text.end_ptr(), nullptr);
  dl->AddText(font, font->FontSize,
              ImVec2(ImGui::GetIO().DisplaySize.x - margin - text_size.x + shadow_offset, position_y + shadow_offset),
              IM_COL32(0, 0, 0, 100), text.c_str(), text.end_ptr());
  dl->AddText(font, font->FontSize, ImVec2(ImGui::GetIO().DisplaySize.x - margin - text_size.x, position_y),
              IM_COL32(255, 255, 255, 255), text.c_str(), text.end_ptr());
}

void ImGuiManager::DrawMediaCaptureOverlay(float& position_y, float scale, float margin, float spacing)
{
  MediaCapture* const cap = System::GetMediaCapture();
  if (!cap || FullscreenUI::HasActiveWindow())
    return;

  const float shadow_offset = std::ceil(scale);
  ImFont* const standard_font = ImGuiManager::GetStandardFont();
  ImDrawList* dl = ImGui::GetBackgroundDrawList();

  static constexpr const char* ICON = ICON_PF_CIRCLE;
  const time_t elapsed_time = cap->GetElapsedTime();
  const TinyString text_msg = TinyString::from_format(" {:02d}:{:02d}:{:02d}", elapsed_time / 3600,
                                                      (elapsed_time % 3600) / 60, (elapsed_time % 3600) % 60);
  const ImVec2 icon_size = standard_font->CalcTextSizeA(standard_font->FontSize, std::numeric_limits<float>::max(),
                                                        -1.0f, ICON, nullptr, nullptr);
  const ImVec2 text_size = standard_font->CalcTextSizeA(standard_font->FontSize, std::numeric_limits<float>::max(),
                                                        -1.0f, text_msg.c_str(), text_msg.end_ptr(), nullptr);

  const float box_margin = 5.0f * scale;
  const ImVec2 box_size = ImVec2(icon_size.x + shadow_offset + text_size.x + box_margin * 2.0f,
                                 std::max(icon_size.x, text_size.y) + box_margin * 2.0f);
  const ImVec2 box_pos = ImVec2(ImGui::GetIO().DisplaySize.x - margin - box_size.x, position_y);
  dl->AddRectFilled(box_pos, box_pos + box_size, IM_COL32(0, 0, 0, 64), box_margin);

  const ImVec2 text_start = ImVec2(box_pos.x + box_margin, box_pos.y + box_margin);
  dl->AddText(standard_font, standard_font->FontSize,
              ImVec2(text_start.x + shadow_offset, text_start.y + shadow_offset), IM_COL32(0, 0, 0, 100), ICON);
  dl->AddText(standard_font, standard_font->FontSize,
              ImVec2(text_start.x + icon_size.x + shadow_offset, text_start.y + shadow_offset), IM_COL32(0, 0, 0, 100),
              text_msg.c_str(), text_msg.end_ptr());
  dl->AddText(standard_font, standard_font->FontSize, text_start, IM_COL32(255, 0, 0, 255), ICON);
  dl->AddText(standard_font, standard_font->FontSize, ImVec2(text_start.x + icon_size.x, text_start.y),
              IM_COL32(255, 255, 255, 255), text_msg.c_str(), text_msg.end_ptr());

  position_y += box_size.y + spacing;
}

void ImGuiManager::DrawFrameTimeOverlay(float& position_y, float scale, float margin, float spacing)
{
  if (!g_settings.display_show_frame_times || System::IsPaused())
    return;

  const float shadow_offset = std::ceil(1.0f * scale);
  ImFont* fixed_font = ImGuiManager::GetFixedFont();

  const ImVec2 history_size(200.0f * scale, 50.0f * scale);
  ImGui::SetNextWindowSize(ImVec2(history_size.x, history_size.y));
  ImGui::SetNextWindowPos(ImVec2(ImGui::GetIO().DisplaySize.x - margin - history_size.x, position_y));
  ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.0f, 0.0f, 0.0f, 0.25f));
  ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
  ImGui::PushStyleColor(ImGuiCol_PlotLines, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, 0.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
  if (ImGui::Begin("##frame_times", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs))
  {
    ImGui::PushFont(fixed_font);

    auto [min, max] = GetMinMax(System::GetFrameTimeHistory());

    // add a little bit of space either side, so we're not constantly resizing
    if ((max - min) < 4.0f)
    {
      min = min - std::fmod(min, 1.0f);
      max = max - std::fmod(max, 1.0f) + 1.0f;
      min = std::max(min - 2.0f, 0.0f);
      max += 2.0f;
    }

    ImGui::PlotEx(
      ImGuiPlotType_Lines, "##frame_times",
      [](void*, int idx) -> float {
        return System::GetFrameTimeHistory()[((System::GetFrameTimeHistoryPos() + idx) %
                                              System::NUM_FRAME_TIME_SAMPLES)];
      },
      nullptr, System::NUM_FRAME_TIME_SAMPLES, 0, nullptr, min, max, history_size);

    ImDrawList* win_dl = ImGui::GetCurrentWindow()->DrawList;
    const ImVec2 wpos(ImGui::GetCurrentWindow()->Pos);

    TinyString text;
    text.format("{:.1f} ms", max);
    ImVec2 text_size = fixed_font->CalcTextSizeA(fixed_font->FontSize, FLT_MAX, 0.0f, text.c_str(), text.end_ptr());
    win_dl->AddText(ImVec2(wpos.x + history_size.x - text_size.x - spacing + shadow_offset, wpos.y + shadow_offset),
                    IM_COL32(0, 0, 0, 100), text.c_str(), text.end_ptr());
    win_dl->AddText(ImVec2(wpos.x + history_size.x - text_size.x - spacing, wpos.y), IM_COL32(255, 255, 255, 255),
                    text.c_str(), text.end_ptr());

    text.format("{:.1f} ms", min);
    text_size = fixed_font->CalcTextSizeA(fixed_font->FontSize, FLT_MAX, 0.0f, text.c_str(), text.end_ptr());
    win_dl->AddText(ImVec2(wpos.x + history_size.x - text_size.x - spacing + shadow_offset,
                           wpos.y + history_size.y - fixed_font->FontSize + shadow_offset),
                    IM_COL32(0, 0, 0, 100), text.c_str(), text.end_ptr());
    win_dl->AddText(
      ImVec2(wpos.x + history_size.x - text_size.x - spacing, wpos.y + history_size.y - fixed_font->FontSize),
      IM_COL32(255, 255, 255, 255), text.c_str(), text.end_ptr());
    ImGui::PopFont();
  }
  ImGui::End();
  ImGui::PopStyleVar(5);
  ImGui::PopStyleColor(3);

  position_y += history_size.y + spacing;
}

void ImGuiManager::DrawInputsOverlay()
{
}

namespace SaveStateSelectorUI {
namespace {
struct ListEntry
{
  std::string summary;
  std::string game_details; // only in global slots
  std::string filename;
  std::unique_ptr<GPUTexture> preview_texture;
  s32 slot;
  bool global;
};
} // namespace

static void InitializePlaceholderListEntry(ListEntry* li, const std::string& path, s32 slot, bool global);
static void InitializeListEntry(ListEntry* li, ExtendedSaveStateInfo* ssi, const std::string& path, s32 slot,
                                bool global);

static void DestroyTextures();
static void RefreshHotkeyLegend();
static void Draw();
static void ShowSlotOSDMessage();
static std::string GetCurrentSlotPath();

static constexpr const char* DATE_TIME_FORMAT =
  TRANSLATE_NOOP("SaveStateSelectorUI", "Saved at {0:%H:%M} on {0:%a} {0:%Y/%m/%d}.");

static std::shared_ptr<GPUTexture> s_placeholder_texture;

static std::string s_load_legend;
static std::string s_save_legend;
static std::string s_prev_legend;
static std::string s_next_legend;

static llvm::SmallVector<ListEntry, System::PER_GAME_SAVE_STATE_SLOTS + System::GLOBAL_SAVE_STATE_SLOTS> s_slots;
static s32 s_current_slot = 0;
static bool s_current_slot_global = false;

static float s_open_time = 0.0f;
static float s_close_time = 0.0f;

static ImAnimatedFloat s_scroll_animated;
static ImAnimatedFloat s_background_animated;

static bool s_open = false;
} // namespace SaveStateSelectorUI

bool SaveStateSelectorUI::IsOpen()
{
  return s_open;
}

void SaveStateSelectorUI::Open(float open_time /* = DEFAULT_OPEN_TIME */)
{
  if (!System::SupportsSaveStates())
  {
    Host::AddKeyedOSDMessage("SaveState", System::GetSaveStateUnsupportedMessage(), Host::OSD_ERROR_DURATION);
    return;
  }

  const std::string& serial = System::GetGameSerial();

  s_open_time = 0.0f;
  s_close_time = open_time;

  if (s_open)
    return;

  if (!s_placeholder_texture)
    s_placeholder_texture = ImGuiFullscreen::LoadTexture("no-save.png");

  s_open = true;
  RefreshList(serial);
  RefreshHotkeyLegend();
}

void SaveStateSelectorUI::Close()
{
  s_open = false;
  s_load_legend = {};
  s_save_legend = {};
  s_prev_legend = {};
  s_next_legend = {};
}

void SaveStateSelectorUI::RefreshList(const std::string& serial)
{
  for (ListEntry& entry : s_slots)
  {
    if (entry.preview_texture)
      g_gpu_device->RecycleTexture(std::move(entry.preview_texture));
  }
  s_slots.clear();

  if (System::IsShutdown() || !System::SupportsSaveStates())
    return;

  if (!serial.empty())
  {
    for (s32 i = 1; i <= System::PER_GAME_SAVE_STATE_SLOTS; i++)
    {
      std::string path(System::GetGameSaveStateFileName(serial, i));
      std::optional<ExtendedSaveStateInfo> ssi = System::GetExtendedSaveStateInfo(path.c_str());

      ListEntry li;
      if (ssi)
        InitializeListEntry(&li, &ssi.value(), std::move(path), i, false);
      else
        InitializePlaceholderListEntry(&li, std::move(path), i, false);

      s_slots.push_back(std::move(li));
    }
  }

  // Global slots are not game-specific, so arcade games do not offer them.
  if (System::IsArcadeSaveStateSession())
    return;

  for (s32 i = 1; i <= System::GLOBAL_SAVE_STATE_SLOTS; i++)
  {
    std::string path(System::GetGlobalSaveStateFileName(i));
    std::optional<ExtendedSaveStateInfo> ssi = System::GetExtendedSaveStateInfo(path.c_str());

    ListEntry li;
    if (ssi)
      InitializeListEntry(&li, &ssi.value(), std::move(path), i, true);
    else
      InitializePlaceholderListEntry(&li, std::move(path), i, true);

    s_slots.push_back(std::move(li));
  }
}

void SaveStateSelectorUI::Clear()
{
  // called on CPU thread at shutdown, textures should already be deleted, unless running
  // big picture UI, in which case we have to delete them here...
  ClearList();

  s_current_slot = 0;
  s_current_slot_global = false;
  s_scroll_animated.Reset(0.0f);
  s_background_animated.Reset(0.0f);
}

void SaveStateSelectorUI::ClearList()
{
  for (ListEntry& li : s_slots)
  {
    if (li.preview_texture)
      g_gpu_device->RecycleTexture(std::move(li.preview_texture));
  }
  s_slots.clear();
}

void SaveStateSelectorUI::DestroyTextures()
{
  Close();

  for (ListEntry& entry : s_slots)
  {
    if (entry.preview_texture)
      g_gpu_device->RecycleTexture(std::move(entry.preview_texture));
  }

  s_placeholder_texture.reset();
}

void SaveStateSelectorUI::RefreshHotkeyLegend()
{
  auto format_legend_entry = [](SmallString binding, std::string_view caption) {
    InputManager::PrettifyInputBinding(binding);
    return fmt::format("{} - {}", binding, caption);
  };

  s_load_legend = format_legend_entry(Host::GetSmallStringSettingValue("Hotkeys", "LoadSelectedSaveState"),
                                      TRANSLATE_SV("SaveStateSelectorUI", "Load"));
  s_save_legend = format_legend_entry(Host::GetSmallStringSettingValue("Hotkeys", "SaveSelectedSaveState"),
                                      TRANSLATE_SV("SaveStateSelectorUI", "Save"));
  s_prev_legend = format_legend_entry(Host::GetSmallStringSettingValue("Hotkeys", "SelectPreviousSaveStateSlot"),
                                      TRANSLATE_SV("SaveStateSelectorUI", "Select Previous"));
  s_next_legend = format_legend_entry(Host::GetSmallStringSettingValue("Hotkeys", "SelectNextSaveStateSlot"),
                                      TRANSLATE_SV("SaveStateSelectorUI", "Select Next"));
}

void SaveStateSelectorUI::SelectNextSlot(bool open_selector)
{
  const s32 total_slots = s_current_slot_global ? System::GLOBAL_SAVE_STATE_SLOTS : System::PER_GAME_SAVE_STATE_SLOTS;
  s_current_slot++;
  if (s_current_slot >= total_slots)
  {
    s_current_slot -= total_slots;
    s_current_slot_global = !s_current_slot_global && !System::IsArcadeSaveStateSession();
    if (System::GetGameSerial().empty() && !s_current_slot_global)
    {
      s_current_slot_global = false;
      s_current_slot = 0;
    }
  }

  if (open_selector)
  {
    if (!s_open)
      Open();

    s_open_time = 0.0f;
  }
  else
  {
    ShowSlotOSDMessage();
  }
}

void SaveStateSelectorUI::SelectPreviousSlot(bool open_selector)
{
  s_current_slot--;
  if (s_current_slot < 0)
  {
    s_current_slot_global = !s_current_slot_global && !System::IsArcadeSaveStateSession();
    s_current_slot += s_current_slot_global ? System::GLOBAL_SAVE_STATE_SLOTS : System::PER_GAME_SAVE_STATE_SLOTS;
    if (System::GetGameSerial().empty() && !s_current_slot_global)
    {
      s_current_slot_global = false;
      s_current_slot = 0;
    }
  }

  if (open_selector)
  {
    if (!s_open)
      Open();

    s_open_time = 0.0f;
  }
  else
  {
    ShowSlotOSDMessage();
  }
}

void SaveStateSelectorUI::InitializeListEntry(ListEntry* li, ExtendedSaveStateInfo* ssi, const std::string& path,
                                              s32 slot, bool global)
{
  if (global)
    li->game_details = fmt::format(TRANSLATE_FS("SaveStateSelectorUI", "{} ({})"), ssi->title, ssi->serial);

  li->summary = fmt::format(TRANSLATE_FS("SaveStateSelectorUI", DATE_TIME_FORMAT), FormatLocalTime(ssi->timestamp));
  li->filename = Path::GetFileName(path);
  li->slot = slot;
  li->global = global;

  // Might not have a display yet, we're called at startup..
  if (g_gpu_device)
  {
    g_gpu_device->RecycleTexture(std::move(li->preview_texture));

    if (ssi->screenshot.IsValid())
    {
      li->preview_texture = g_gpu_device->FetchTexture(ssi->screenshot.GetWidth(), ssi->screenshot.GetHeight(), 1, 1, 1,
                                                       GPUTexture::Type::Texture, GPUTexture::Format::RGBA8,
                                                       ssi->screenshot.GetPixels(), ssi->screenshot.GetPitch());
      if (!li->preview_texture) [[unlikely]]
        ERROR_LOG("Failed to upload save state image to GPU");
    }
  }
}

void SaveStateSelectorUI::InitializePlaceholderListEntry(ListEntry* li, const std::string& path, s32 slot, bool global)
{
  li->summary = TRANSLATE_STR("SaveStateSelectorUI", "No save present in this slot.");
  li->slot = slot;
  li->global = global;
}

void SaveStateSelectorUI::Draw()
{
  static constexpr float SCROLL_ANIMATION_TIME = 0.25f;
  static constexpr float BG_ANIMATION_TIME = 0.15f;

  const auto& io = ImGui::GetIO();
  const float scale = ImGuiManager::GetGlobalScale();
  const float width = (640.0f * scale);
  const float height = (450.0f * scale);

  const float padding_and_rounding = 18.0f * scale;
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, padding_and_rounding);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(padding_and_rounding, padding_and_rounding));
  ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.11f, 0.15f, 0.17f, 0.8f));
  ImGui::SetNextWindowSize(ImVec2(width, height), ImGuiCond_Always);
  ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always,
                          ImVec2(0.5f, 0.5f));

  if (ImGui::Begin("##save_state_selector", nullptr,
                   ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoTitleBar |
                     ImGuiWindowFlags_NoScrollbar))
  {
    // Leave 2 lines for the legend
    const float legend_margin = ImGui::GetFontSize() * 2.0f + ImGui::GetStyle().ItemSpacing.y * 3.0f;
    const float padding = 12.0f * scale;

    ImGui::BeginChild("##item_list", ImVec2(0, -legend_margin), false,
                      ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoTitleBar |
                        ImGuiWindowFlags_NoBackground);
    {
      const s32 current_slot = GetCurrentSlot();
      const bool current_slot_global = IsCurrentSlotGlobal();
      const ImVec2 image_size = ImVec2(128.0f * scale, (128.0f / (4.0f / 3.0f)) * scale);
      const float item_width = std::floor(width - (padding_and_rounding * 2.0f) - ImGui::GetStyle().ScrollbarSize);
      const float item_height = std::floor(image_size.y + padding * 2.0f);
      const float text_indent = image_size.x + padding + padding;

      for (size_t i = 0; i < s_slots.size(); i++)
      {
        const ListEntry& entry = s_slots[i];
        const float y_start = item_height * static_cast<float>(i);

        if (entry.slot == current_slot && entry.global == current_slot_global)
        {
          ImGui::SetCursorPosY(y_start);

          const ImVec2 p_start(ImGui::GetCursorScreenPos());
          const ImVec2 p_end(p_start.x + item_width, p_start.y + item_height);
          const ImRect item_rect(p_start, p_end);
          const ImRect& window_rect = ImGui::GetCurrentWindow()->ClipRect;
          if (!window_rect.Contains(item_rect))
          {
            float scroll_target = ImGui::GetScrollY();
            if (item_rect.Min.y < window_rect.Min.y)
              scroll_target = (ImGui::GetScrollY() - (window_rect.Min.y - item_rect.Min.y));
            else if (item_rect.Max.y > window_rect.Max.y)
              scroll_target = (ImGui::GetScrollY() + (item_rect.Max.y - window_rect.Max.y));

            if (scroll_target != s_scroll_animated.GetEndValue())
              s_scroll_animated.Start(ImGui::GetScrollY(), scroll_target, SCROLL_ANIMATION_TIME);
          }

          if (s_scroll_animated.IsActive())
            ImGui::SetScrollY(s_scroll_animated.UpdateAndGetValue());

          if (s_background_animated.GetEndValue() != p_start.y)
            s_background_animated.Start(s_background_animated.UpdateAndGetValue(), p_start.y, BG_ANIMATION_TIME);

          ImVec2 highlight_pos;
          if (s_background_animated.IsActive())
            highlight_pos = ImVec2(p_start.x, s_background_animated.UpdateAndGetValue());
          else
            highlight_pos = p_start;

          ImGui::GetWindowDrawList()->AddRectFilled(highlight_pos,
                                                    ImVec2(highlight_pos.x + item_width, highlight_pos.y + item_height),
                                                    ImColor(0.22f, 0.30f, 0.34f, 0.9f), padding_and_rounding);
        }

        if (GPUTexture* preview_texture =
              entry.preview_texture ? entry.preview_texture.get() : s_placeholder_texture.get())
        {
          ImGui::SetCursorPosY(y_start + padding);
          ImGui::SetCursorPosX(padding);
          ImGui::Image(preview_texture, image_size);
        }

        ImGui::SetCursorPosY(y_start + padding);

        ImGui::Indent(text_indent);

        ImGui::TextUnformatted(TinyString::from_format(entry.global ?
                                                         TRANSLATE_FS("SaveStateSelectorUI", "Global Slot {}") :
                                                         TRANSLATE_FS("SaveStateSelectorUI", "Game Slot {}"),
                                                       entry.slot)
                                 .c_str());
        if (entry.global)
          ImGui::TextUnformatted(entry.game_details.c_str(), entry.game_details.c_str() + entry.game_details.length());
        ImGui::TextUnformatted(entry.summary.c_str(), entry.summary.c_str() + entry.summary.length());
        ImGui::PushFont(ImGuiManager::GetFixedFont());
        ImGui::TextUnformatted(entry.filename.data(), entry.filename.data() + entry.filename.length());
        ImGui::PopFont();

        ImGui::Unindent(text_indent);
        ImGui::SetCursorPosY(y_start);
        ImGui::ItemSize(ImVec2(item_width, item_height));
      }
    }
    ImGui::EndChild();

    ImGui::BeginChild("##legend", ImVec2(0, 0), false,
                      ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoTitleBar |
                        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoBackground);
    {
      ImGui::SetCursorPosX(padding);
      if (ImGui::BeginTable("table", 2))
      {
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(s_load_legend.c_str());
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(s_prev_legend.c_str());
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(s_save_legend.c_str());
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(s_next_legend.c_str());

        ImGui::EndTable();
      }
    }
    ImGui::EndChild();
  }
  ImGui::End();

  ImGui::PopStyleVar(2);
  ImGui::PopStyleColor();

  // auto-close
  s_open_time += io.DeltaTime;
  if (s_open_time >= s_close_time)
    Close();
}

s32 SaveStateSelectorUI::GetCurrentSlot()
{
  return s_current_slot + 1;
}

bool SaveStateSelectorUI::IsCurrentSlotGlobal()
{
  return s_current_slot_global;
}

std::string SaveStateSelectorUI::GetCurrentSlotPath()
{
  std::string filename;
  if (!s_current_slot_global)
  {
    if (const std::string& serial = System::GetGameSerial(); !serial.empty())
      filename = System::GetGameSaveStateFileName(serial, s_current_slot + 1);
  }
  else
  {
    filename = System::GetGlobalSaveStateFileName(s_current_slot + 1);
  }

  return filename;
}

void SaveStateSelectorUI::LoadCurrentSlot()
{
  if (!System::SupportsSaveStates())
  {
    Host::AddKeyedOSDMessage("LoadState", System::GetSaveStateUnsupportedMessage(), Host::OSD_ERROR_DURATION);
    Close();
    return;
  }

  if (std::string path = GetCurrentSlotPath(); !path.empty())
  {
    if (FileSystem::FileExists(path.c_str()))
    {
      Error error;
      if (!System::LoadState(path.c_str(), &error, true) && !System::WasLoadRejectionReported())
      {
        Host::AddKeyedOSDMessage("LoadState",
                                 fmt::format(TRANSLATE_FS("OSDMessage", "Failed to load state from slot {0}:\n{1}"),
                                             GetCurrentSlot(), error.GetDescription()),
                                 Host::OSD_ERROR_DURATION);
      }
    }
    else
    {
      Host::AddIconOSDMessage(
        "LoadState", ICON_EMOJI_FLOPPY_DISK,
        IsCurrentSlotGlobal() ?
          fmt::format(TRANSLATE_FS("SaveStateSelectorUI", "No save state found in Global Slot {}."), GetCurrentSlot()) :
          fmt::format(TRANSLATE_FS("SaveStateSelectorUI", "No save state found in Slot {}."), GetCurrentSlot()),
        Host::OSD_INFO_DURATION);
    }
  }

  Close();
}

void SaveStateSelectorUI::SaveCurrentSlot()
{
  if (!System::SupportsSaveStates())
  {
    Host::AddKeyedOSDMessage("SaveState", System::GetSaveStateUnsupportedMessage(), Host::OSD_ERROR_DURATION);
    Close();
    return;
  }

  if (std::string path = GetCurrentSlotPath(); !path.empty())
  {
    Error error;
    if (!System::SaveStateWhenReady(path.c_str(), &error, g_settings.create_save_state_backups))
    {
      Host::AddIconOSDMessage("SaveState", ICON_EMOJI_WARNING,
                              fmt::format(TRANSLATE_FS("OSDMessage", "Failed to save state to slot {0}:\n{1}"),
                                          GetCurrentSlot(), error.GetDescription()),
                              Host::OSD_ERROR_DURATION);
    }
  }

  Close();
}

void SaveStateSelectorUI::LoadSlot(s32 slot)
{
  s_current_slot = slot - 1;
  s_current_slot_global = false;
  LoadCurrentSlot();
}

void SaveStateSelectorUI::SaveSlot(s32 slot)
{
  s_current_slot = slot - 1;
  s_current_slot_global = false;
  SaveCurrentSlot();
}

void SaveStateSelectorUI::ShowSlotOSDMessage()
{
  const std::string path = GetCurrentSlotPath();
  FILESYSTEM_STAT_DATA sd;
  std::string date;
  if (!path.empty() && FileSystem::StatFile(path.c_str(), &sd))
    date = fmt::format(TRANSLATE_FS("SaveStateSelectorUI", DATE_TIME_FORMAT), FormatLocalTime(sd.ModificationTime));
  else
    date = TRANSLATE_STR("SaveStateSelectorUI", "no save yet");

  Host::AddIconOSDMessage(
    "ShowSlotOSDMessage", ICON_EMOJI_MAGNIFIYING_GLASS_TILTED_LEFT,
    IsCurrentSlotGlobal() ?
      fmt::format(TRANSLATE_FS("SaveStateSelectorUI", "Global Save Slot {0} selected ({1})."), GetCurrentSlot(), date) :
      fmt::format(TRANSLATE_FS("SaveStateSelectorUI", "Save Slot {0} selected ({1})."), GetCurrentSlot(), date),
    Host::OSD_QUICK_DURATION);
}

void ImGuiManager::RenderOverlayWindows()
{
  const System::State state = System::GetState();
  if (state != System::State::Shutdown)
  {
    if (SaveStateSelectorUI::s_open)
      SaveStateSelectorUI::Draw();
  }
}

void ImGuiManager::DestroyOverlayTextures()
{
  SaveStateSelectorUI::DestroyTextures();
}
