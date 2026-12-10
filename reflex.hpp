/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 *
 * Metro Exodus Enhanced Edition: NVIDIA Reflex, which the game does not have.
 *
 * The driver is asked to wait right after a frame was presented, for as long as
 * that frame would otherwise wait for the GPU. The frames are not started before
 * they can be drawn, instead of being kept in a queue.
 */

#pragma once

#include <windows.h>
#include <unknwn.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <shared_mutex>
#include <string>

#include <deps/imgui/imgui.h>
#include <include/reshade.hpp>

#include "../../utils/settings.hpp"
#include "./menu.hpp"

namespace metroexodus::reflex {

// As in nvapi.h and nvapi_interface.h of the NVAPI SDK.
constexpr uint32_t INITIALIZE_ID = 0x0150E828u;
constexpr uint32_t SET_SLEEP_MODE_ID = 0xAC1CA9E0u;
constexpr uint32_t SLEEP_ID = 0x852CD1D2u;
constexpr uint32_t GET_LATENCY_ID = 0x1A587F9Cu;
constexpr uint32_t SET_LATENCY_MARKER_ID = 0xD9984C05u;
constexpr size_t REPORTED_FRAMES = 64;

enum class Marker : uint32_t {
  SIMULATION_START = 0,
  SIMULATION_END = 1,
  RENDER_SUBMIT_START = 2,
  RENDER_SUBMIT_END = 3,
  PRESENT_START = 4,
  PRESENT_END = 5,
};

template <typename T>
constexpr uint32_t STRUCT_VERSION = static_cast<uint32_t>(sizeof(T)) | (1u << 16u);

struct SleepMode {
  uint32_t version = 0;
  uint8_t has_low_latency = 0;
  uint8_t has_boost = 0;
  uint32_t minimum_interval_microseconds = 0;
  std::array<uint8_t, 32> reserved = {};

  bool operator==(const SleepMode&) const = default;
};
static_assert(sizeof(SleepMode) == 44);

struct LatencyMarker {
  uint32_t version = 0;
  uint64_t frame = 0;
  Marker marker = Marker::SIMULATION_START;
  uint64_t reserved_value = 0;
  std::array<uint8_t, 56> reserved = {};
};
static_assert(sizeof(LatencyMarker) == 88);

// The times are in microseconds.
struct FrameReport {
  uint64_t frame = 0;
  uint64_t input_sample_time = 0;
  uint64_t simulation_start_time = 0;
  std::array<uint64_t, 10> between = {};
  uint64_t gpu_render_end_time = 0;
  uint32_t gpu_active_microseconds = 0;
  uint32_t gpu_frame_microseconds = 0;
  std::array<uint8_t, 120> reserved = {};
};
static_assert(offsetof(FrameReport, gpu_render_end_time) == 104 && sizeof(FrameReport) == 240);

struct LatencyReport {
  uint32_t version = 0;
  std::array<FrameReport, REPORTED_FRAMES> frames = {};
  std::array<uint8_t, 32> reserved = {};
};
static_assert(sizeof(LatencyReport) == 15400);

using QueryInterfaceFunction = void* (*)(uint32_t id);
using InitializeFunction = int (*)();
using SetSleepModeFunction = int (*)(IUnknown* device, SleepMode* mode);
using SleepFunction = int (*)(IUnknown* device);
using GetLatencyFunction = int (*)(IUnknown* device, LatencyReport* report);
using SetLatencyMarkerFunction = int (*)(IUnknown* device, LatencyMarker* marker);

struct State {
  std::shared_mutex mutex;
  SetSleepModeFunction set_sleep_mode = nullptr;
  SleepFunction sleep = nullptr;
  GetLatencyFunction get_latency = nullptr;
  SetLatencyMarkerFunction set_latency_marker = nullptr;
  // Of the swapchain. Null where there is no Reflex.
  IUnknown* device = nullptr;
  uint64_t frame = 0;
  SleepMode mode;
  std::unique_ptr<LatencyReport> report;
};

static State state;
static float reflex_mode = 0.f;

// With the state locked.
static void Mark(Marker marker) {
  LatencyMarker latency_marker = {.version = STRUCT_VERSION<LatencyMarker>, .frame = state.frame, .marker = marker};
  state.set_latency_marker(state.device, &latency_marker);
}

static void OnInitSwapchain(reshade::api::swapchain* swapchain, bool /*resize*/) {
  auto* device = swapchain->get_device();
  if (device->get_api() != reshade::api::device_api::d3d12) return;
  const std::unique_lock lock(state.mutex);
  if (state.set_latency_marker == nullptr) {
    HMODULE nvapi = LoadLibraryExW(L"nvapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (nvapi == nullptr) return;
    const auto query_interface =
        reinterpret_cast<QueryInterfaceFunction>(GetProcAddress(nvapi, "nvapi_QueryInterface"));
    if (query_interface == nullptr) return;
    const auto initialize = reinterpret_cast<InitializeFunction>(query_interface(INITIALIZE_ID));
    const auto set_sleep_mode = reinterpret_cast<SetSleepModeFunction>(query_interface(SET_SLEEP_MODE_ID));
    const auto sleep = reinterpret_cast<SleepFunction>(query_interface(SLEEP_ID));
    const auto get_latency = reinterpret_cast<GetLatencyFunction>(query_interface(GET_LATENCY_ID));
    const auto set_latency_marker = reinterpret_cast<SetLatencyMarkerFunction>(query_interface(SET_LATENCY_MARKER_ID));
    if (initialize == nullptr || set_sleep_mode == nullptr || sleep == nullptr || get_latency == nullptr
        || set_latency_marker == nullptr || initialize() != 0) {
      return;
    }
    state.set_sleep_mode = set_sleep_mode;
    state.sleep = sleep;
    state.get_latency = get_latency;
    state.set_latency_marker = set_latency_marker;
  }
  auto* native_device = reinterpret_cast<IUnknown*>(device->get_native());
  if (state.device == native_device) return;
  state.device = native_device;
  state.mode = {};
}

static void OnDestroyDevice(reshade::api::device* device) {
  const std::unique_lock lock(state.mutex);
  if (reinterpret_cast<IUnknown*>(device->get_native()) == state.device) {
    state.device = nullptr;
  }
}

static void OnPresent(reshade::api::command_queue* /*queue*/, reshade::api::swapchain* /*swapchain*/,
                      const reshade::api::rect* /*source_rect*/, const reshade::api::rect* /*dest_rect*/,
                      uint32_t /*dirty_rect_count*/, const reshade::api::rect* /*dirty_rects*/) {
  const std::unique_lock lock(state.mutex);
  if (state.device == nullptr || state.frame == 0) return;
  Mark(Marker::RENDER_SUBMIT_END);
  Mark(Marker::PRESENT_START);
}

static void OnFinishPresent(reshade::api::command_queue* /*queue*/, reshade::api::swapchain* /*swapchain*/) {
  IUnknown* device = nullptr;
  SleepFunction sleep = nullptr;
  {
    const std::unique_lock lock(state.mutex);
    if (state.device == nullptr) return;
    if (state.frame != 0) {
      Mark(Marker::PRESENT_END);
    }
    SleepMode wanted = {
        .version = STRUCT_VERSION<SleepMode>,
        .has_low_latency = static_cast<uint8_t>(reflex_mode >= 1.f ? 1 : 0),
        .has_boost = static_cast<uint8_t>(reflex_mode >= 2.f ? 1 : 0),
    };
    if (wanted != state.mode) {
      state.mode = wanted;
      if (const int error = state.set_sleep_mode(state.device, &wanted); error != 0) {
        reshade::log::message(reshade::log::level::warning,
                              std::format("metroexodusreflex: no Reflex on this device ({})", error).c_str());
        state.device = nullptr;
        return;
      }
    }
    if (wanted.has_low_latency != 0) {
      device = state.device;
      sleep = state.sleep;
    }
  }
  if (device != nullptr) {
    sleep(device);
  }

  // When the game starts with the next frame is not known. What it waits for is this thread.
  const std::unique_lock lock(state.mutex);
  if (state.device == nullptr) return;
  ++state.frame;
  Mark(Marker::SIMULATION_START);
  Mark(Marker::SIMULATION_END);
  Mark(Marker::RENDER_SUBMIT_START);
}

static bool IsAvailable() {
  const std::shared_lock lock(state.mutex);
  return state.device != nullptr;
}

static renodx::utils::settings::Settings settings = {
    new renodx::utils::settings::Setting{
        .key = "Reflex",
        .binding = &reflex_mode,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 0.f,
        .label = "NVIDIA Reflex",
        .section = menu::DISPLAY,
        .tooltip = "Reduces input latency by starting each frame just in time instead of queuing finished frames for the GPU.\n"
                   "Boost also keeps the GPU clocks up.",
        .labels = {"Off", "On", "On + Boost"},
        .is_enabled = IsAvailable,
        .is_global = true,
    },
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::CUSTOM,
        .section = menu::DISPLAY,
        .on_draw = [] {
          const std::unique_lock lock(state.mutex);
          if (state.device == nullptr) {
            ImGui::TextUnformatted("NVIDIA Reflex is not available");
            return false;
          }
          if (state.report == nullptr) {
            state.report = std::make_unique<LatencyReport>();
          }
          state.report->version = STRUCT_VERSION<LatencyReport>;
          if (state.get_latency(state.device, state.report.get()) != 0) return false;
          uint64_t latency_sum = 0;
          uint64_t count = 0;
          for (const auto& report : state.report->frames) {
            if (report.simulation_start_time == 0 || report.gpu_render_end_time <= report.simulation_start_time) continue;
            latency_sum += report.gpu_render_end_time - report.simulation_start_time;
            ++count;
          }
          if (count == 0) return false;
          ImGui::TextUnformatted(
              std::format("RLAT: {:.1f} ms", static_cast<double>(latency_sum) / static_cast<double>(count) / 1000.).c_str());
          return false;
        },
    },
};

static void Attach() {
  reshade::register_event<reshade::addon_event::init_swapchain>(OnInitSwapchain);
  reshade::register_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
  reshade::register_event<reshade::addon_event::present>(OnPresent);
  reshade::register_event<reshade::addon_event::finish_present>(OnFinishPresent);
}

static void Detach() {
  reshade::unregister_event<reshade::addon_event::init_swapchain>(OnInitSwapchain);
  reshade::unregister_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
  reshade::unregister_event<reshade::addon_event::present>(OnPresent);
  reshade::unregister_event<reshade::addon_event::finish_present>(OnFinishPresent);
}

}  // namespace metroexodus::reflex
