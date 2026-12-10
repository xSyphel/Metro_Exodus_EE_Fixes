/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 *
 * Metro Exodus Enhanced Edition: posters, dirt and the like lie so close to the
 * surface below that their depths cannot be told apart, and flicker. What is
 * tested against the depth buffer without being written to it is drawn slightly
 * closer to the camera. The depth buffer is reversed, so that closer is larger.
 */

#pragma once

#include <cstdint>
#include <span>

#include <include/reshade.hpp>

#include "../../utils/settings.hpp"
#include "./menu.hpp"

namespace metroexodus::decals {

// For 32 bit float depths this is a share of the distance: 0.05 mm per meter.
constexpr float DEPTH_BIAS = 400.f;
constexpr float SLOPE_SCALED_DEPTH_BIAS = 1.f;

static float is_enabled = 1.f;

static bool OnCreatePipeline(reshade::api::device* device, reshade::api::pipeline_layout /*layout*/,
                             uint32_t subobject_count, const reshade::api::pipeline_subobject* subobjects) {
  if (device->get_api() != reshade::api::device_api::d3d12) return false;
  reshade::api::rasterizer_desc* rasterizer = nullptr;
  const reshade::api::depth_stencil_desc* depth_stencil = nullptr;
  bool has_pixel_shader = false;
  bool has_render_target = false;
  for (const auto& subobject : std::span(subobjects, subobject_count)) {
    if (subobject.count == 0 || subobject.data == nullptr) continue;
    switch (subobject.type) {
      case reshade::api::pipeline_subobject_type::rasterizer_state:
        rasterizer = static_cast<reshade::api::rasterizer_desc*>(subobject.data);
        break;
      case reshade::api::pipeline_subobject_type::depth_stencil_state:
        depth_stencil = static_cast<const reshade::api::depth_stencil_desc*>(subobject.data);
        break;
      case reshade::api::pipeline_subobject_type::pixel_shader:
        has_pixel_shader = static_cast<const reshade::api::shader_desc*>(subobject.data)->code_size != 0;
        break;
      case reshade::api::pipeline_subobject_type::render_target_formats:
        has_render_target = true;
        break;
      default:
        break;
    }
  }
  if (rasterizer == nullptr || depth_stencil == nullptr || !has_pixel_shader || !has_render_target) return false;
  if (!depth_stencil->depth_enable) return false;
  if (is_enabled == 0.f || depth_stencil->depth_write_mask) return false;
  if (depth_stencil->depth_func != reshade::api::compare_op::greater
      && depth_stencil->depth_func != reshade::api::compare_op::greater_equal) {
    return false;
  }
  rasterizer->depth_bias += DEPTH_BIAS;
  rasterizer->slope_scaled_depth_bias += SLOPE_SCALED_DEPTH_BIAS;
  return true;
}

static renodx::utils::settings::Settings settings = {
    new renodx::utils::settings::Setting{
        .key = "DecalBias",
        .binding = &is_enabled,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Poster and dirt flicker fix",
        .section = menu::FIXES,
        .tooltip = "Fixes z-fighting of posters, dirt and stains by drawing decals with a small depth bias. Needs a restart.",
        .is_global = true,
    },
};

// Needs the saved settings.
static void Attach() {
  reshade::register_event<reshade::addon_event::create_pipeline>(OnCreatePipeline);
}

static void Detach() {
  reshade::unregister_event<reshade::addon_event::create_pipeline>(OnCreatePipeline);
}

}  // namespace metroexodus::decals
