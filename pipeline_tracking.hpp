/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 *
 * Metro Exodus Enhanced Edition: what the modules that replace pipelines share.
 *
 * Root parameters are appended to the game's root signatures for data that its
 * own bindings do not offer. The game binds thousands of pipelines per frame, of
 * which a few dozen matter, so a small filter answers for the rest without a
 * lock or a lookup.
 */

#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <shared_mutex>
#include <span>
#include <vector>

#include <include/reshade.hpp>

#include "../../utils/data.hpp"

namespace metroexodus::pipeline_tracking {

// Register space of the appended root parameters, unused by the game.
constexpr uint32_t INJECTED_REGISTER_SPACE = 77;
constexpr uint32_t MAX_ROOT_SIGNATURE_DWORDS = 64;
constexpr uint32_t INJECTED_CONSTANT_COUNT = 12;
constexpr uint32_t INJECTED_ROOT_DWORDS = 2 + 2 + 2 + INJECTED_CONSTANT_COUNT;

// Root parameter indices.
struct InjectedParams {
  // t0
  uint32_t acceleration_structure = 0;
  // t1
  uint32_t read_buffer = 0;
  // u0
  uint32_t write_buffer = 0;
  // b0
  uint32_t constants = 0;
};

static renodx::utils::data::ParallelFlatHashMap<uint64_t, InjectedParams, std::shared_mutex> injected_layouts;
static std::atomic<uint64_t> frame_index = 1;

// Keeps the parameter array alive between the create and init events.
static thread_local std::vector<reshade::api::pipeline_layout_param> layout_params;

constexpr size_t FILTER_WORDS = 256;
constexpr uint64_t FILTER_BITS = FILTER_WORDS * 64;
static std::array<std::atomic<uint64_t>, FILTER_WORDS> filter;

static uint64_t GetFilterBit(uint64_t handle) {
  // Pointers differ in their middle bits; a multiplication spreads them.
  return ((handle >> 4) * 0x9E3779B97F4A7C15ull) >> 50;
}
static_assert(FILTER_BITS == 1ull << (64 - 50));

// Entries are never removed: a handle that is used again only costs a lookup.
static void Track(reshade::api::pipeline pipeline) {
  const uint64_t bit = GetFilterBit(pipeline.handle);
  filter[bit / 64].fetch_or(1ull << (bit % 64), std::memory_order_relaxed);
}

static bool MayBeTracked(reshade::api::pipeline pipeline) {
  const uint64_t bit = GetFilterBit(pipeline.handle);
  return (filter[bit / 64].load(std::memory_order_relaxed) >> (bit % 64) & 1) != 0;
}

static bool OnCreatePipelineLayout(reshade::api::device* device, uint32_t& param_count,
                                   reshade::api::pipeline_layout_param*& params) {
  if (device->get_api() != reshade::api::device_api::d3d12) return false;
  if (!device->check_capability(reshade::api::device_caps::ray_tracing)) return false;
  if (param_count == 0 || param_count == UINT32_MAX) return false;

  const std::span existing(params, param_count);
  uint32_t dword_count = INJECTED_ROOT_DWORDS;
  for (const auto& param : existing) {
    switch (param.type) {
      case reshade::api::pipeline_layout_param_type::push_constants:
        dword_count += param.push_constants.count;
        break;
      case reshade::api::pipeline_layout_param_type::push_descriptors:
        dword_count += 2;
        break;
      case reshade::api::pipeline_layout_param_type::push_descriptors_with_static_samplers:
        break;
      default:
        dword_count += 1;
        break;
    }
  }
  if (dword_count > MAX_ROOT_SIGNATURE_DWORDS) return false;

  // Static samplers follow the root parameters and are not one themselves.
  const auto static_samplers = std::ranges::find(
      existing, reshade::api::pipeline_layout_param_type::push_descriptors_with_static_samplers,
      &reshade::api::pipeline_layout_param::type);
  layout_params.assign(existing.begin(), static_samplers);
  layout_params.emplace_back(reshade::api::descriptor_range{
      .dx_register_space = INJECTED_REGISTER_SPACE,
      .count = 1,
      .type = reshade::api::descriptor_type::acceleration_structure,
  });
  layout_params.emplace_back(reshade::api::descriptor_range{
      .dx_register_index = 1,
      .dx_register_space = INJECTED_REGISTER_SPACE,
      .count = 1,
      .type = reshade::api::descriptor_type::buffer_shader_resource_view,
  });
  layout_params.emplace_back(reshade::api::descriptor_range{
      .dx_register_space = INJECTED_REGISTER_SPACE,
      .count = 1,
      .type = reshade::api::descriptor_type::buffer_unordered_access_view,
  });
  layout_params.emplace_back(reshade::api::constant_range{
      .dx_register_space = INJECTED_REGISTER_SPACE,
      .count = INJECTED_CONSTANT_COUNT,
  });
  layout_params.insert(layout_params.end(), static_samplers, existing.end());

  params = layout_params.data();
  param_count = static_cast<uint32_t>(layout_params.size());
  return true;
}

static void OnInitPipelineLayout(reshade::api::device* /*device*/, uint32_t param_count,
                                 const reshade::api::pipeline_layout_param* params,
                                 reshade::api::pipeline_layout layout) {
  InjectedParams injected;
  uint32_t found_count = 0;
  for (uint32_t index = 0; index < param_count; ++index) {
    const auto& param = params[index];
    if (param.type == reshade::api::pipeline_layout_param_type::push_constants
        && param.push_constants.dx_register_space == INJECTED_REGISTER_SPACE) {
      injected.constants = index;
      ++found_count;
    } else if (param.type == reshade::api::pipeline_layout_param_type::push_descriptors
               && param.push_descriptors.dx_register_space == INJECTED_REGISTER_SPACE) {
      switch (param.push_descriptors.type) {
        case reshade::api::descriptor_type::acceleration_structure:
          injected.acceleration_structure = index;
          ++found_count;
          break;
        case reshade::api::descriptor_type::buffer_shader_resource_view:
          injected.read_buffer = index;
          ++found_count;
          break;
        case reshade::api::descriptor_type::buffer_unordered_access_view:
          injected.write_buffer = index;
          ++found_count;
          break;
        default:
          break;
      }
    }
  }
  if (found_count == 4) {
    injected_layouts.insert_or_assign(layout.handle, injected);
  }
}

static void OnDestroyPipelineLayout(reshade::api::device* /*device*/, reshade::api::pipeline_layout layout) {
  injected_layouts.erase(layout.handle);
}

static void OnPresent(reshade::api::command_queue* /*queue*/, reshade::api::swapchain* /*swapchain*/,
                      const reshade::api::rect* /*source_rect*/, const reshade::api::rect* /*dest_rect*/,
                      uint32_t /*dirty_rect_count*/, const reshade::api::rect* /*dirty_rects*/) {
  ++frame_index;
}

static void Attach() {
  reshade::register_event<reshade::addon_event::create_pipeline_layout>(OnCreatePipelineLayout);
  reshade::register_event<reshade::addon_event::init_pipeline_layout>(OnInitPipelineLayout);
  reshade::register_event<reshade::addon_event::destroy_pipeline_layout>(OnDestroyPipelineLayout);
  reshade::register_event<reshade::addon_event::present>(OnPresent);
}

static void Detach() {
  reshade::unregister_event<reshade::addon_event::create_pipeline_layout>(OnCreatePipelineLayout);
  reshade::unregister_event<reshade::addon_event::init_pipeline_layout>(OnInitPipelineLayout);
  reshade::unregister_event<reshade::addon_event::destroy_pipeline_layout>(OnDestroyPipelineLayout);
  reshade::unregister_event<reshade::addon_event::present>(OnPresent);
}

}  // namespace metroexodus::pipeline_tracking
