/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 *
 * Metro Exodus Enhanced Edition: windshields and other glass that moves.
 *
 * The game draws the motion vectors of such glass over those of what is behind,
 * blended by its opacity. That fits neither, and DLSS and TAA smear what is seen
 * through a windshield while driving.
 *
 * With ray reconstruction, glass is drawn a second time to a layer of its own,
 * and so are its motion vectors (see ray_reconstruction.hpp). The game draws it
 * last, with the smoke, so smoke and lights behind it stay in the image. What is behind it
 * keeps its own. Which draws are glass that moves shows in the draws of its
 * motion vectors, which have the same index range.
 *
 * Without ray reconstruction a pixel has to do with one motion vector: that of
 * the glass where it hides what is behind it, and else that of what is behind.
 *
 * Glass is lit with random numbers, new in every pixel and frame, and reflects
 * the screen in 33 coarse steps. What those meet depends on the jitter of the
 * camera: whole areas of a windshield get brighter and darker, which looks like
 * shadows. Glass that moves is drawn with variants of the game's shaders without
 * either, and reflects the environment instead. They differ in a few bits, which
 * are flipped in the code the game creates its pipelines with.
 */

#pragma once

#include <d3d12.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include <embed/shaders.h>
#include <include/reshade.hpp>

#include "../../utils/data.hpp"
#include "../../utils/hash.hpp"
#include "../../utils/pipeline.hpp"
#include "../../utils/settings.hpp"
#include "./glass/color_shaders.h"
#include "./glass/steady_shaders.h"
#include "./menu.hpp"
#include "./pipeline_tracking.hpp"
#include "./ray_reconstruction.hpp"

namespace metroexodus::glass {

struct MotionShader {
  uint32_t hash;
  // Cheap filter in front of the hash: the game creates thousands of pipelines.
  size_t stock_size;
  // Writes the motion vectors only where the glass hides what is behind it.
  std::span<const uint8_t> dirt_code;
  // Writes all of them, without blending.
  std::span<const uint8_t> layer_code;
};

static const std::array<MotionShader, 10> MOTION_SHADERS = {{
    {.hash = 0x0963582B, .stock_size = 13672, .dirt_code = __glass_motion_dirt10_0963582B, .layer_code = __glass_layer_motion_0963582B},
    {.hash = 0x1E2BB4C7, .stock_size = 13781, .dirt_code = __glass_motion_dirt10_1E2BB4C7, .layer_code = __glass_layer_motion_1E2BB4C7},
    {.hash = 0x33F1913B, .stock_size = 13828, .dirt_code = __glass_motion_dirt10_33F1913B, .layer_code = __glass_layer_motion_33F1913B},
    {.hash = 0x400D1BBD, .stock_size = 13157, .dirt_code = __glass_motion_dirt10_400D1BBD, .layer_code = __glass_layer_motion_400D1BBD},
    {.hash = 0x4F855703, .stock_size = 13044, .dirt_code = __glass_motion_dirt10_4F855703, .layer_code = __glass_layer_motion_4F855703},
    {.hash = 0x82A89C53, .stock_size = 13781, .dirt_code = __glass_motion_dirt10_82A89C53, .layer_code = __glass_layer_motion_82A89C53},
    {.hash = 0x92898187, .stock_size = 13044, .dirt_code = __glass_motion_dirt10_92898187, .layer_code = __glass_layer_motion_92898187},
    {.hash = 0xC6E7C743, .stock_size = 13672, .dirt_code = __glass_motion_dirt10_C6E7C743, .layer_code = __glass_layer_motion_C6E7C743},
    {.hash = 0xF83B221F, .stock_size = 13828, .dirt_code = __glass_motion_dirt10_F83B221F, .layer_code = __glass_layer_motion_F83B221F},
    {.hash = 0xF97E184E, .stock_size = 13672, .dirt_code = __glass_motion_dirt10_F97E184E, .layer_code = __glass_layer_motion_F97E184E},
}};

// Of the checksum in a compiled shader.
constexpr size_t DIGEST_OFFSET = 4;
constexpr size_t MAX_RENDER_TARGETS = 8;
// How long glass is known after its motion vectors were drawn: the color may be drawn before them.
constexpr uint64_t KNOWN_FRAME_COUNT = 2;

struct MotionPipeline {
  reshade::api::pipeline dirt = {0};
  reshade::api::pipeline layer = {0};
};

// Most of them never draw glass that moves, so those for it are created when they are first needed.
struct ColorPipeline {
  reshade::api::device* device = nullptr;
  reshade::api::pipeline_layout layout = {0};
  reshade::api::pipeline_subobject* subobjects = nullptr;
  uint32_t subobject_count = 0;
  std::atomic<bool> is_requested = false;
  // Instead of the game's, if there is a steady variant of its shader.
  std::atomic<uint64_t> image_handle = 0;
  std::atomic<uint64_t> layer_handle = 0;
  bool is_steady = false;
};

struct __declspec(uuid("3a5f7d1c-52ab-4d1f-9a0e-8c6b1f2e4d90")) CommandListData {
  MotionPipeline motion;
  std::shared_ptr<ColorPipeline> color;
  bool is_active = false;
  // What the game's draws use.
  reshade::api::pipeline bound = {0};
  std::array<D3D12_CPU_DESCRIPTOR_HANDLE, MAX_RENDER_TARGETS> render_targets = {};
  uint32_t render_target_count = 0;
  D3D12_CPU_DESCRIPTOR_HANDLE depth = {};
};

struct DrawRange {
  uint32_t index_count = 0;
  uint32_t first_index = 0;
  int32_t vertex_offset = 0;
  bool operator==(const DrawRange&) const = default;
};

struct KnownDraw {
  DrawRange range;
  uint64_t frame = 0;
};

struct KnownDraws {
  std::shared_mutex mutex;
  std::vector<KnownDraw> draws;
};

static renodx::utils::data::ParallelFlatHashMap<uint64_t, MotionPipeline, std::shared_mutex> motion_pipelines;
static renodx::utils::data::ParallelFlatHashMap<uint64_t, std::shared_ptr<ColorPipeline>, std::shared_mutex> color_pipelines;
static KnownDraws known_draws;
// Of known_draws. While it is zero, there is no color to draw.
static std::atomic<size_t> known_count = 0;
// Command lists with is_active set. While it is zero, draws need no lookup.
static std::atomic<uint32_t> active_list_count = 0;
// Pipelines that are being created on other threads.
static std::atomic<uint32_t> pending_count = 0;
static std::atomic<bool> is_layer_logged = false;
static std::atomic<bool> is_scene_logged = false;

static float glass_fix = 1.f;

static void Log(const std::string& message, reshade::log::level level = reshade::log::level::info) {
  reshade::log::message(level, ("metroexodusglass: " + message).c_str());
}

static void OnInitPipeline(reshade::api::device* device, reshade::api::pipeline_layout layout, uint32_t subobject_count,
                           const reshade::api::pipeline_subobject* subobjects, reshade::api::pipeline pipeline) {
  if (device->get_api() != reshade::api::device_api::d3d12) return;
  const std::span stock_subobjects(subobjects, subobject_count);
  const reshade::api::pipeline_subobject* pixel_subobject = nullptr;
  const reshade::api::blend_desc* blend = nullptr;
  const reshade::api::format* format = nullptr;
  for (const auto& subobject : stock_subobjects) {
    if (subobject.count == 0 || subobject.data == nullptr) continue;
    switch (subobject.type) {
      case reshade::api::pipeline_subobject_type::pixel_shader:
        pixel_subobject = &subobject;
        break;
      case reshade::api::pipeline_subobject_type::blend_state:
        blend = static_cast<const reshade::api::blend_desc*>(subobject.data);
        break;
      case reshade::api::pipeline_subobject_type::render_target_formats:
        format = static_cast<const reshade::api::format*>(subobject.data);
        break;
      default:
        break;
    }
  }
  if (pixel_subobject == nullptr || blend == nullptr || format == nullptr || !blend->blend_enable[0]) return;
  auto shader = *static_cast<const reshade::api::shader_desc*>(pixel_subobject->data);
  if (shader.code == nullptr || shader.code_size < DIGEST_OFFSET + sizeof(uint32_t)) return;

  if (std::ranges::find(MOTION_SHADERS, shader.code_size, &MotionShader::stock_size) != MOTION_SHADERS.end()) {
    const uint32_t hash = renodx::utils::hash::ComputeCRC32(static_cast<const uint8_t*>(shader.code), shader.code_size);
    const auto motion_shader = std::ranges::find(MOTION_SHADERS, hash, &MotionShader::hash);
    if (motion_shader != MOTION_SHADERS.end()) {
      std::vector patched_subobjects(stock_subobjects.begin(), stock_subobjects.end());
      patched_subobjects[pixel_subobject - subobjects].data = &shader;
      MotionPipeline motion;
      const auto create = [&](std::span<const uint8_t> code, reshade::api::pipeline* created) {
        shader.code = code.data();
        shader.code_size = code.size();
        if (!device->create_pipeline(layout, subobject_count, patched_subobjects.data(), created)) {
          *created = {0};
          Log(std::format("could not create a variant of {:#010x}", hash), reshade::log::level::error);
        }
      };
      create(motion_shader->dirt_code, &motion.dirt);
      create(motion_shader->layer_code, &motion.layer);
      motion_pipelines.insert_or_assign(pipeline.handle, motion);
      pipeline_tracking::Track(pipeline);
      Log(std::format("patched {:#010x}", hash));
      return;
    }
  }

  uint32_t digest = 0;
  std::memcpy(&digest, static_cast<const std::byte*>(shader.code) + DIGEST_OFFSET, sizeof(digest));
  if (!std::ranges::binary_search(COLOR_SHADER_DIGESTS, digest)) return;
  const auto source = blend->source_color_blend_factor[0];
  if (blend->color_blend_op[0] != reshade::api::blend_op::add
      || (source != reshade::api::blend_factor::one && source != reshade::api::blend_factor::source_alpha)
      || blend->dest_color_blend_factor[0] != reshade::api::blend_factor::one_minus_source_alpha
      || *format != reshade::api::format::r16g16b16a16_float) {
    return;
  }
  auto color = std::make_shared<ColorPipeline>();
  color->device = device;
  color->layout = layout;
  color->subobjects = renodx::utils::pipeline::ClonePipelineSubObjects(subobjects, subobject_count);
  color->subobject_count = subobject_count;
  const auto steady = std::ranges::lower_bound(STEADY_SHADERS, digest, {}, &SteadyShader::digest);
  if (steady != STEADY_SHADERS.end() && steady->digest == digest && steady->code_size == shader.code_size) {
    auto* steady_shader = static_cast<reshade::api::shader_desc*>(color->subobjects[pixel_subobject - subobjects].data);
    // The copy of the code belongs to the clone.
    auto* code = const_cast<std::byte*>(static_cast<const std::byte*>(steady_shader->code));
    std::memcpy(code + DIGEST_OFFSET, steady->checksum.data(), sizeof(steady->checksum));
    for (const auto& [offset, mask] : std::span(STEADY_EDITS).subspan(steady->first_edit, steady->edit_count)) {
      uint32_t bits = 0;
      std::memcpy(&bits, code + offset, sizeof(bits));
      bits ^= mask;
      std::memcpy(code + offset, &bits, sizeof(bits));
    }
    color->is_steady = true;
  }
  color_pipelines.insert_or_assign(pipeline.handle, std::move(color));
  pipeline_tracking::Track(pipeline);
}

static void WaitForPending() {
  for (uint32_t count = pending_count.load(); count != 0; count = pending_count.load()) {
    pending_count.wait(count);
  }
}

static void Release(ColorPipeline* color) {
  for (const uint64_t handle : {color->image_handle.load(), color->layer_handle.load()}) {
    if (handle == 0) continue;
    color->device->destroy_pipeline({handle});
  }
  renodx::utils::pipeline::DestroyPipelineSubobjects(color->subobjects, color->subobject_count);
}

static void OnDestroyPipeline(reshade::api::device* device, reshade::api::pipeline pipeline) {
  if (!pipeline_tracking::MayBeTracked(pipeline)) return;
  std::shared_ptr<ColorPipeline> color;
  color_pipelines.erase_if(pipeline.handle, [&color](const auto& entry) {
    color = entry.second;
    return true;
  });
  if (color != nullptr) {
    WaitForPending();
    Release(color.get());
  }
  MotionPipeline motion;
  motion_pipelines.erase_if(pipeline.handle, [&motion](const auto& entry) {
    motion = entry.second;
    return true;
  });
  for (const auto& variant : {motion.dirt, motion.layer}) {
    if (variant.handle == 0) continue;
    device->destroy_pipeline(variant);
  }
}

static void SetActive(CommandListData* data, bool is_active) {
  if (data->is_active == is_active) return;
  data->is_active = is_active;
  if (is_active) {
    ++active_list_count;
  } else {
    --active_list_count;
  }
}

static void OnInitCommandList(reshade::api::command_list* cmd_list) {
  renodx::utils::data::Create<CommandListData>(cmd_list);
}

static void OnDestroyCommandList(reshade::api::command_list* cmd_list) {
  if (auto* data = renodx::utils::data::Get<CommandListData>(cmd_list); data != nullptr) {
    SetActive(data, false);
  }
  renodx::utils::data::Delete<CommandListData>(cmd_list);
}

static void OnResetCommandList(reshade::api::command_list* cmd_list) {
  if (auto* data = renodx::utils::data::Get<CommandListData>(cmd_list); data != nullptr) {
    SetActive(data, false);
    data->render_target_count = 0;
    data->depth = {};
  }
}

static void OnBindRenderTargets(reshade::api::command_list* cmd_list, uint32_t count,
                                const reshade::api::resource_view* render_targets, reshade::api::resource_view depth) {
  if (glass_fix == 0.f) return;
  auto* data = renodx::utils::data::Get<CommandListData>(cmd_list);
  if (data == nullptr) return;
  data->render_target_count = std::min(count, static_cast<uint32_t>(MAX_RENDER_TARGETS));
  for (uint32_t index = 0; index < data->render_target_count; ++index) {
    data->render_targets[index] = {.ptr = static_cast<SIZE_T>(render_targets[index].handle)};
  }
  data->depth = {.ptr = static_cast<SIZE_T>(depth.handle)};
}

// Runs after the game's own bind, so this one wins.
static void OnBindPipeline(reshade::api::command_list* cmd_list, reshade::api::pipeline_stage /*stages*/,
                           reshade::api::pipeline pipeline) {
  const bool may_be_tracked = glass_fix != 0.f && pipeline_tracking::MayBeTracked(pipeline);
  if (!may_be_tracked && active_list_count.load(std::memory_order_relaxed) == 0) return;
  auto* data = renodx::utils::data::Get<CommandListData>(cmd_list);
  if (data == nullptr) return;
  data->motion = {};
  data->color.reset();
  data->bound = pipeline;
  if (may_be_tracked) {
    motion_pipelines.if_contains(pipeline.handle, [data](const auto& entry) { data->motion = entry.second; });
    if (known_count.load(std::memory_order_relaxed) != 0) {
      color_pipelines.if_contains(pipeline.handle, [data](const auto& entry) { data->color = entry.second; });
    }
  }
  SetActive(data, data->motion.layer.handle != 0 || data->color != nullptr);
  if (data->motion.dirt.handle == 0) return;
  data->bound = data->motion.dirt;
  // Bound natively: ReShade's own bind would also set topology and blend state
  // the game did not ask for.
  reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native())
      ->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(data->bound.handle));
}

static bool OnDrawIndexed(reshade::api::command_list* cmd_list, uint32_t index_count, uint32_t instance_count,
                          uint32_t first_index, int32_t vertex_offset, uint32_t first_instance) {
  if (active_list_count.load(std::memory_order_relaxed) == 0) return false;
  const auto* data = renodx::utils::data::Get<CommandListData>(cmd_list);
  if (data == nullptr || !data->is_active) return false;
  const DrawRange range = {.index_count = index_count, .first_index = first_index, .vertex_offset = vertex_offset};
  const uint64_t frame = pipeline_tracking::frame_index.load();
  const bool is_motion = data->motion.layer.handle != 0;
  reshade::api::pipeline layer = data->motion.layer;
  if (is_motion) {
    const std::unique_lock lock(known_draws.mutex);
    std::erase_if(known_draws.draws, [frame](const KnownDraw& draw) { return draw.frame + KNOWN_FRAME_COUNT < frame; });
    if (const auto known = std::ranges::find(known_draws.draws, range, &KnownDraw::range); known != known_draws.draws.end()) {
      known->frame = frame;
    } else {
      known_draws.draws.push_back({.range = range, .frame = frame});
    }
    known_count = known_draws.draws.size();
  } else {
    {
      const std::shared_lock lock(known_draws.mutex);
      const auto known = std::ranges::find(known_draws.draws, range, &KnownDraw::range);
      if (known == known_draws.draws.end() || known->frame + KNOWN_FRAME_COUNT < frame) return false;
    }
    layer = {data->color->layer_handle.load()};
    if (layer.handle == 0) {
      // On another thread: the game would wait for the driver.
      if (!data->color->is_requested.exchange(true)) {
        ++pending_count;
        std::thread([color = data->color] {
          reshade::api::pipeline image = {0};
          bool is_created = !color->is_steady
                            || color->device->create_pipeline(color->layout, color->subobject_count, color->subobjects, &image);
          color->image_handle = image.handle;
          std::vector layer_subobjects(color->subobjects, color->subobjects + color->subobject_count);
          reshade::api::blend_desc layer_blend;
          for (auto& subobject : layer_subobjects) {
            if (subobject.type == reshade::api::pipeline_subobject_type::blend_state) {
              // So that the opacity of several layers of glass adds up.
              layer_blend = *static_cast<const reshade::api::blend_desc*>(subobject.data);
              layer_blend.source_alpha_blend_factor[0] = reshade::api::blend_factor::one;
              layer_blend.dest_alpha_blend_factor[0] = reshade::api::blend_factor::one_minus_source_alpha;
              layer_blend.alpha_blend_op[0] = reshade::api::blend_op::add;
              layer_blend.render_target_write_mask[0] = 0xF;
              subobject.data = &layer_blend;
            } else if (subobject.type == reshade::api::pipeline_subobject_type::render_target_formats) {
              subobject.count = 1;
            }
          }
          reshade::api::pipeline created = {0};
          is_created = is_created
                       && color->device->create_pipeline(color->layout, color->subobject_count, layer_subobjects.data(), &created);
          // Last: it tells that both are there.
          color->layer_handle = created.handle;
          if (!is_created) {
            Log("could not create the pipelines of moving glass", reshade::log::level::error);
          }
          --pending_count;
          pending_count.notify_all();
        }).detach();
      }
      return false;
    }
  }

  const auto views = ray_reconstruction::GetGlassViews();
  bool has_views = views.color.ptr != 0 && data->depth.ptr != 0 && data->render_target_count != 0;
  if (has_views) {
    // The game may draw with another size before the layer follows.
    auto* device = cmd_list->get_device();
    const auto target = device->get_resource_from_view({data->render_targets[0].ptr});
    const auto desc = (target.handle == 0 ? reshade::api::resource_desc{} : device->get_resource_desc(target));
    has_views = desc.texture.width == views.size[0] && desc.texture.height == views.size[1];
    // The game draws glass over everything else, with the smoke. Only that can be taken out of the image again.
    if (!is_motion && target.handle == ray_reconstruction::scene_target.load()) {
      has_views = false;
      if (!is_scene_logged.exchange(true)) {
        Log("some glass is drawn to the scene, and stays there");
      }
    }
  }
  const uint64_t image = (is_motion ? 0 : data->color->image_handle.load());
  if (!has_views && image == 0) return false;
  auto* native_list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  if (image != 0) {
    native_list->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(image));
    native_list->DrawIndexedInstanced(index_count, instance_count, first_index, vertex_offset, first_instance);
  }
  if (has_views) {
    native_list->OMSetRenderTargets(1, (is_motion ? &views.motion : &views.color), FALSE, &data->depth);
    native_list->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(layer.handle));
    native_list->DrawIndexedInstanced(index_count, instance_count, first_index, vertex_offset, first_instance);
    native_list->OMSetRenderTargets(data->render_target_count, data->render_targets.data(), FALSE, &data->depth);
    if (!is_motion) {
      ray_reconstruction::glass_drawn_frame = frame;
      if (!is_layer_logged.exchange(true)) {
        Log("glass is drawn to its own layer");
      }
    }
  }
  native_list->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(data->bound.handle));
  // What is behind the glass keeps its motion vectors. The color stays in the image as well.
  return is_motion || image != 0;
}

static void OnDestroyDevice(reshade::api::device* device) {
  if (device->get_api() != reshade::api::device_api::d3d12) return;
  WaitForPending();
  color_pipelines.for_each([](const auto& entry) { Release(entry.second.get()); });
  color_pipelines.clear();
  const std::unique_lock lock(known_draws.mutex);
  known_draws.draws.clear();
  known_count = 0;
}

static renodx::utils::settings::Settings settings = {
    new renodx::utils::settings::Setting{
        .key = "GlassMotionFix",
        .binding = &glass_fix,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Windshield fix",
        .section = menu::FIXES,
        .tooltip = "Fixes windshields that smeared what is behind them while driving: glass and background had to share one\n"
                   "motion vector. With ray reconstruction, moving glass is taken out of the image and put back on top with\n"
                   "its own motion, with DLSS the motion vector of what is more visible.\n"
                   "Replaces the coarse screen space reflections and the random lighting of moving glass, which flickered like\n"
                   "shadows, with stable reflections of the environment.",
        .is_global = true,
    },
};

static void Attach() {
  reshade::register_event<reshade::addon_event::init_pipeline>(OnInitPipeline);
  reshade::register_event<reshade::addon_event::destroy_pipeline>(OnDestroyPipeline);
  reshade::register_event<reshade::addon_event::init_command_list>(OnInitCommandList);
  reshade::register_event<reshade::addon_event::destroy_command_list>(OnDestroyCommandList);
  reshade::register_event<reshade::addon_event::reset_command_list>(OnResetCommandList);
  reshade::register_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(OnBindRenderTargets);
  reshade::register_event<reshade::addon_event::bind_pipeline>(OnBindPipeline);
  reshade::register_event<reshade::addon_event::draw_indexed>(OnDrawIndexed);
  reshade::register_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
}

static void Detach() {
  reshade::unregister_event<reshade::addon_event::init_pipeline>(OnInitPipeline);
  reshade::unregister_event<reshade::addon_event::destroy_pipeline>(OnDestroyPipeline);
  reshade::unregister_event<reshade::addon_event::init_command_list>(OnInitCommandList);
  reshade::unregister_event<reshade::addon_event::destroy_command_list>(OnDestroyCommandList);
  reshade::unregister_event<reshade::addon_event::reset_command_list>(OnResetCommandList);
  reshade::unregister_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(OnBindRenderTargets);
  reshade::unregister_event<reshade::addon_event::bind_pipeline>(OnBindPipeline);
  reshade::unregister_event<reshade::addon_event::draw_indexed>(OnDrawIndexed);
  reshade::unregister_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
}

}  // namespace metroexodus::glass
