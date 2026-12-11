/*
 * Copyright (C) 2023 Carlos Lopez
 * SPDX-License-Identifier: MIT
 */

#define ImTextureID ImU64

#define DEBUG_LEVEL_0

#include <dxgi1_6.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include <deps/imgui/imgui.h>
#include <include/reshade.hpp>

#include "../../utils/settings.hpp"
#include "../../utils/windowing.hpp"
#include "./decals.hpp"
#include "./dlss.hpp"
#include "./dlss_view.hpp"
#include "./glass.hpp"
#include "./lighting_fixes.hpp"
#include "./menu.hpp"
#include "./physics.hpp"
#include "./pipeline_tracking.hpp"
#include "./ray_reconstruction.hpp"
#include "./reflex.hpp"
#include "./rt_shadows.hpp"
#include "./super_resolution.hpp"
#include "./textures.hpp"
#include "./version.hpp"
#include "./video_memory.hpp"

namespace {

float borderless_setting = 1.f;
// Off: rendering options and fixes act as 0, choices are kept. Not saved.
float enhancements_setting = 1.f;
// As loaded: the swapchain flags it controls cannot change while the game runs.
bool is_borderless = false;

// How long and how often to ask for the foreground after the game first goes fullscreen.
constexpr uint64_t FOCUS_TIMEOUT_MILLISECONDS = 5000;
constexpr uint64_t FOCUS_RETRY_MILLISECONDS = 200;
constexpr ImVec4 LOCK_COLOR = {1.f, 0.6f, 0.2f, 1.f};
bool has_requested_focus = false;
std::atomic<uint64_t> focus_deadline = 0;
std::atomic<uint64_t> next_focus_attempt = 0;

// Of ReShade.ini. The HDR add-on keeps RenoDX's own section, where builds with the HDR part saved these too.
constexpr const char* SETTINGS_SECTION = "renodx-metroexoduseefixes";
constexpr const char* OLD_SETTINGS_SECTION = "renodx";

void WriteSettings();

renodx::utils::settings::Settings settings = {
    new renodx::utils::settings::Setting{
        .binding = &enhancements_setting,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Enable/Disable all",
        .section = metroexodus::menu::RENDERING,
        .tooltip = "Off: Rendering and Bug Fixes work as in the game, for comparing.\n"
                   "Settings that need a restart are not changed.",
        .on_change_value = [](float /*previous*/, float /*current*/) { WriteSettings(); },
        .is_global = true,
    },
    new renodx::utils::settings::Setting{
        .key = "Borderless",
        .binding = &borderless_setting,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Borderless Fullscreen",
        .section = metroexodus::menu::DISPLAY,
        .tooltip = "Runs the game's fullscreen as a borderless window over the whole screen, for quicker alt-tabbing.\n"
                   "Needs a restart.",
        .is_global = true,
    },
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::TEXT,
        .label = "Mod by RokHel",
        .section = metroexodus::menu::ABOUT,
    },
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::TEXT,
        .label = metroexodus::version::BUILD_LABEL,
        .section = metroexodus::menu::ABOUT,
    },
};

// What takes effect when the game starts, with any preset of the game.
const std::array<std::string_view, 5> STARTUP_KEYS = {"Borderless", "PoolSize", "PhysXFix", "DecalBias", "DlssFixes"};

// Settings act as 0 with presets other than Extreme (other shaders), and while "Enable/Disable all" is off.
void AddLock() {
  for (auto* setting : settings) {
    if (setting->section == metroexodus::menu::ABOUT || setting->section == metroexodus::menu::DEBUG) continue;
    if (std::ranges::find(STARTUP_KEYS, setting->key) != STARTUP_KEYS.end()) continue;
    if (setting->binding == &enhancements_setting) continue;
    const bool is_enhancement = setting->section != metroexodus::menu::DISPLAY;
    const auto is_off = [is_enhancement] {
      return metroexodus::dlss::is_locked.load() || (is_enhancement && enhancements_setting == 0.f);
    };
    setting->is_enabled = [is_enabled = setting->is_enabled, is_off] {
      return !is_off() && (is_enabled == nullptr || is_enabled());
    };
    if (setting->binding == nullptr) continue;
    setting->parse = [parse = setting->parse, is_off](float value) { return parse(is_off() ? 0.f : value); };
  }
  settings.insert(settings.begin(), new renodx::utils::settings::Setting{
                                        .value_type = renodx::utils::settings::SettingValueType::CUSTOM,
                                        .on_draw = [] {
                                          ImGui::TextColored(LOCK_COLOR, "Only works with the Extreme preset.\n"
                                                                         "Set Quality to Extreme in the game's video settings.");
                                          return false;
                                        },
                                        .is_visible = [] { return metroexodus::dlss::is_locked.load(); },
                                    });
}

void WriteSettings() {
  for (auto* setting : settings) {
    if (setting->binding == nullptr || setting->binding == &enhancements_setting) continue;
    setting->Write();
  }
}

void UpdateLock() {
  const bool is_locked = metroexodus::dlss::IsOtherPreset();
  if (metroexodus::dlss::is_locked.exchange(is_locked) == is_locked) return;
  WriteSettings();
  reshade::log::message(reshade::log::level::info, is_locked ? "metroexodus: off, the preset is not Extreme"
                                                             : "metroexodus: on, the preset is Extreme");
}

// The game only treats itself as active once Windows tells it so.
void RequestForeground(HWND window) {
  const DWORD current_thread = GetCurrentThreadId();
  const DWORD foreground_thread = GetWindowThreadProcessId(GetForegroundWindow(), nullptr);
  // Windows only lets the thread that owns the current input hand it over.
  const bool attached = foreground_thread != 0 && foreground_thread != current_thread
                        && AttachThreadInput(current_thread, foreground_thread, TRUE) != FALSE;
  if (IsIconic(window) != FALSE) {
    ShowWindow(window, SW_RESTORE);
  }
  BringWindowToTop(window);
  SetForegroundWindow(window);
  SetActiveWindow(window);
  SetFocus(window);
  if (attached) {
    AttachThreadInput(current_thread, foreground_thread, FALSE);
  }
}

bool OnCreateSwapchain(reshade::api::device_api api, reshade::api::swapchain_desc& desc, void* /*hwnd*/) {
  if (!is_borderless || api != reshade::api::device_api::d3d12) return false;
  desc.fullscreen_state = false;
  return true;
}

bool OnSetFullscreenState(reshade::api::swapchain* swapchain, bool fullscreen, void* /*hmonitor*/) {
  if (!is_borderless || !fullscreen) return false;
  auto* window = static_cast<HWND>(swapchain->get_hwnd());
  RECT monitor_rect = {};
  if (!renodx::utils::windowing::GetMonitorRect(window, &monitor_rect)) return false;

  // Alt+Enter would switch to exclusive fullscreen behind the game's back.
  auto* native_swapchain = reinterpret_cast<IDXGISwapChain*>(swapchain->get_native());
  IDXGIFactory* factory = nullptr;
  if (SUCCEEDED(native_swapchain->GetParent(IID_PPV_ARGS(&factory)))) {
    factory->MakeWindowAssociation(window, DXGI_MWA_NO_WINDOW_CHANGES | DXGI_MWA_NO_ALT_ENTER);
    factory->Release();
  }

  renodx::utils::windowing::RemoveWindowBorder(window);
  // Another thread's window must not be waited for.
  const bool is_own_window = GetWindowThreadProcessId(window, nullptr) == GetCurrentThreadId();
  SetWindowPos(window, HWND_TOP, monitor_rect.left, monitor_rect.top, monitor_rect.right - monitor_rect.left,
               monitor_rect.bottom - monitor_rect.top,
               SWP_FRAMECHANGED | SWP_SHOWWINDOW | (is_own_window ? 0u : static_cast<UINT>(SWP_ASYNCWINDOWPOS)));

  // Only at launch: later requests must not take the focus from another window.
  if (!has_requested_focus) {
    has_requested_focus = true;
    RequestForeground(window);
    const uint64_t now = GetTickCount64();
    next_focus_attempt = now + FOCUS_RETRY_MILLISECONDS;
    focus_deadline = now + FOCUS_TIMEOUT_MILLISECONDS;
  }
  reshade::log::message(reshade::log::level::info, "metroexodus: borderless fullscreen applied");
  return true;
}

void OnPresent(reshade::api::command_queue* /*queue*/, reshade::api::swapchain* swapchain,
               const reshade::api::rect* /*source_rect*/, const reshade::api::rect* /*dest_rect*/,
               uint32_t /*dirty_rect_count*/, const reshade::api::rect* /*dirty_rects*/) {
  UpdateLock();
  const uint64_t deadline = focus_deadline.load();
  if (deadline == 0) return;
  const uint64_t now = GetTickCount64();
  if (now < next_focus_attempt.load()) return;
  auto* window = static_cast<HWND>(swapchain->get_hwnd());
  const bool has_focus = GetForegroundWindow() == window;
  if (has_focus || now > deadline) {
    focus_deadline = 0;
    reshade::log::message(reshade::log::level::info,
                          has_focus ? "metroexodus: window has the focus" : "metroexodus: could not get the focus");
    return;
  }
  next_focus_attempt = now + FOCUS_RETRY_MILLISECONDS;
  RequestForeground(window);
}

}  // namespace

extern "C" __declspec(dllexport) constexpr const char* NAME = "Metro Exodus EE Fixes";
extern "C" __declspec(dllexport) constexpr const char* DESCRIPTION =
    "Ray traced sun shadows, DLSS ray reconstruction, lighting fixes, physics fix and texture streaming for Metro Exodus "
    "Enhanced Edition";

BOOL APIENTRY DllMain(HMODULE h_module, DWORD fdw_reason, LPVOID lpv_reserved) {
  switch (fdw_reason) {
    case DLL_PROCESS_ATTACH:
      if (!reshade::register_addon(h_module)) return FALSE;
      reshade::log::message(reshade::log::level::info, (std::string("metroexodus: ") + metroexodus::version::BUILD_LABEL).c_str());
      reshade::register_event<reshade::addon_event::create_swapchain>(OnCreateSwapchain);
      reshade::register_event<reshade::addon_event::set_fullscreen_state>(OnSetFullscreenState);
      reshade::register_event<reshade::addon_event::present>(OnPresent);
      break;
    case DLL_PROCESS_DETACH:
      metroexodus::video_memory::Detach();
      metroexodus::reflex::Detach();
      metroexodus::rt_shadows::Detach(lpv_reserved != nullptr);
      metroexodus::dlss_view::Detach();
      metroexodus::dlss::Detach(lpv_reserved != nullptr);
      metroexodus::super_resolution::Detach();
      metroexodus::ray_reconstruction::Detach();
      metroexodus::decals::Detach();
      metroexodus::physics::Detach(lpv_reserved != nullptr);
      metroexodus::glass::Detach();
      metroexodus::lighting_fixes::Detach();
      metroexodus::pipeline_tracking::Detach();
      reshade::unregister_event<reshade::addon_event::create_swapchain>(OnCreateSwapchain);
      reshade::unregister_event<reshade::addon_event::set_fullscreen_state>(OnSetFullscreenState);
      reshade::unregister_event<reshade::addon_event::present>(OnPresent);

      reshade::unregister_addon(h_module);
      break;
  }

  if (fdw_reason == DLL_PROCESS_ATTACH) {
    for (const auto* module_settings : {&metroexodus::reflex::settings, &metroexodus::ray_reconstruction::settings,
                                        &metroexodus::super_resolution::settings,
                                        &metroexodus::rt_shadows::settings, &metroexodus::lighting_fixes::settings,
                                        &metroexodus::glass::settings, &metroexodus::dlss::settings,
                                        &metroexodus::decals::settings, &metroexodus::physics::settings,
                                        &metroexodus::textures::settings, &metroexodus::video_memory::settings,
                                        &metroexodus::dlss_view::settings,
                                       }) {
      settings.insert(settings.end(), module_settings->begin(), module_settings->end());
    }
    // A section that comes up twice would open and close together with its double.
    std::ranges::stable_sort(settings, {}, [](const renodx::utils::settings::Setting* setting) {
      if (setting->section.empty()) return ptrdiff_t{-1};
      return std::ranges::find(metroexodus::menu::SECTIONS, setting->section) - metroexodus::menu::SECTIONS.begin();
    });
    AddLock();
    renodx::utils::settings::global_name = SETTINGS_SECTION;
    renodx::utils::settings::use_presets = false;
    for (const auto* setting : settings) {
      if (setting->key.empty()) continue;
      size_t size = 0;
      if (reshade::get_config_value(nullptr, SETTINGS_SECTION, setting->key.c_str(), nullptr, &size)) continue;
      std::array<char, 64> value = {};
      size = value.size();
      if (reshade::get_config_value(nullptr, OLD_SETTINGS_SECTION, setting->key.c_str(), value.data(), &size)) {
        reshade::set_config_value(nullptr, SETTINGS_SECTION, setting->key.c_str(), static_cast<const char*>(value.data()));
      }
    }
  }
  renodx::utils::settings::Use(fdw_reason, &settings);
  if (fdw_reason == DLL_PROCESS_ATTACH) {
    is_borderless = borderless_setting != 0.f;
    metroexodus::pipeline_tracking::Attach();
    // Before the lighting fixes: its record copy must bind before theirs.
    metroexodus::rt_shadows::Attach();
    metroexodus::lighting_fixes::Attach();
    metroexodus::physics::Attach();
    metroexodus::textures::Attach();
    metroexodus::ray_reconstruction::Attach();
    metroexodus::glass::Attach();
    metroexodus::super_resolution::Attach();
    metroexodus::dlss::Attach();
    metroexodus::decals::Attach();
    metroexodus::dlss_view::Attach();
    metroexodus::reflex::Attach();
    metroexodus::video_memory::Attach();
  }

  return TRUE;
}
