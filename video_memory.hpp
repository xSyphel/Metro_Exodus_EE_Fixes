/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 *
 * Metro Exodus Enhanced Edition: shows how much video memory the game uses.
 *
 * What the game loads while there is none left goes to system memory, which the
 * GPU reads about 25 times slower, and stays there for long after there is space
 * again. Larger texture pools and ray reconstruction can take it that far.
 */

#pragma once

#include <windows.h>
#include <psapi.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <format>
#include <shared_mutex>
#include <string>

#include <deps/imgui/imgui.h>
#include <include/reshade.hpp>

#include "../../utils/directx.hpp"
#include "../../utils/settings.hpp"
#include "./menu.hpp"

namespace metroexodus::video_memory {

using Microsoft::WRL::ComPtr;

constexpr uint64_t QUERY_INTERVAL_MILLISECONDS = 500;
constexpr double BYTES_PER_GIGABYTE = 1024. * 1024. * 1024.;
// How far something has to change to be logged again.
constexpr double LOGGED_CHANGE_GIGABYTES = 0.5;
constexpr ImVec4 WARNING_COLOR = {1.f, 0.6f, 0.2f, 1.f};

// In gigabytes.
struct Usage {
  double used = 0.;
  // What Windows grants the game at the moment.
  double budget = 0.;
  // All memory of the process, which includes a copy of what is in video memory.
  double committed = 0.;
};

struct State {
  std::shared_mutex mutex;
  ComPtr<IDXGIAdapter3> adapter;
  LUID adapter_luid = {};
  Usage current;
  Usage logged;
};

static State state;
static std::atomic<uint64_t> next_query = 0;

// Found again at the next present.
static void OnDestroyDevice(reshade::api::device* device) {
  if (device->get_api() != reshade::api::device_api::d3d12) return;
  const std::unique_lock lock(state.mutex);
  state.adapter.Reset();
  state.current = {};
}

static void OnPresent(reshade::api::command_queue* queue, reshade::api::swapchain* /*swapchain*/,
                      const reshade::api::rect* /*source_rect*/, const reshade::api::rect* /*dest_rect*/,
                      uint32_t /*dirty_rect_count*/, const reshade::api::rect* /*dirty_rects*/) {
  const uint64_t now = GetTickCount64();
  if (now < next_query.load(std::memory_order_relaxed)) return;
  next_query = now + QUERY_INTERVAL_MILLISECONDS;
  auto* device = queue->get_device();
  if (device->get_api() != reshade::api::device_api::d3d12) return;
  const std::unique_lock lock(state.mutex);
  // The presenting device's: the game creates others at startup, and the last one may be on the integrated GPU.
  const LUID luid = reinterpret_cast<ID3D12Device*>(device->get_native())->GetAdapterLuid();
  if (state.adapter == nullptr || luid.LowPart != state.adapter_luid.LowPart || luid.HighPart != state.adapter_luid.HighPart) {
    ComPtr<IDXGIFactory4> factory;
    if (!renodx::utils::directx::Initialize()
        || FAILED(renodx::utils::directx::pCreateDXGIFactory2(0, IID_PPV_ARGS(&factory)))
        || FAILED(factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(state.adapter.ReleaseAndGetAddressOf())))) {
      return;
    }
    state.adapter_luid = luid;
  }
  DXGI_QUERY_VIDEO_MEMORY_INFO memory = {};
  if (FAILED(state.adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &memory))) return;
  PROCESS_MEMORY_COUNTERS_EX process = {.cb = sizeof(process)};
  GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&process), sizeof(process));
  state.current = {
      .used = static_cast<double>(memory.CurrentUsage) / BYTES_PER_GIGABYTE,
      .budget = static_cast<double>(memory.Budget) / BYTES_PER_GIGABYTE,
      .committed = static_cast<double>(process.PrivateUsage) / BYTES_PER_GIGABYTE,
  };
  const bool is_full = state.current.used > state.current.budget;
  const bool was_full = state.logged.used > state.logged.budget;
  if (is_full == was_full && std::abs(state.current.used - state.logged.used) < LOGGED_CHANGE_GIGABYTES
      && std::abs(state.current.committed - state.logged.committed) < 2. * LOGGED_CHANGE_GIGABYTES) {
    return;
  }
  state.logged = state.current;
  reshade::log::message((is_full ? reshade::log::level::warning : reshade::log::level::info),
                        std::format("metroexodusmemory: video memory {:.1f} of {:.1f} GB{}, committed {:.1f} GB", state.current.used,
                                    state.current.budget, (is_full ? ", full" : ""), state.current.committed)
                            .c_str());
}

static renodx::utils::settings::Settings settings = {
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::CUSTOM,
        .section = menu::IMPROVEMENTS,
        .on_draw = [] {
          const std::shared_lock lock(state.mutex);
          if (state.current.budget == 0.) return false;
          const std::string text = std::format("Video memory: {:.1f} of {:.1f} GB", state.current.used, state.current.budget);
          if (state.current.used > state.current.budget) {
            ImGui::TextColored(WARNING_COLOR, "%s",
                               (text + "\nFull: expect a low frame rate. Choose a smaller texture pool, or close other programs.").c_str());
          } else {
            ImGui::TextUnformatted(text.c_str());
          }
          return false;
        },
    },
};

static void Attach() {
  reshade::register_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
  reshade::register_event<reshade::addon_event::present>(OnPresent);
}

static void Detach() {
  reshade::unregister_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
  reshade::unregister_event<reshade::addon_event::present>(OnPresent);
}

}  // namespace metroexodus::video_memory
