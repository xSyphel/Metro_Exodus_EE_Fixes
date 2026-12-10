/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 *
 * Metro Exodus Enhanced Edition: ray traced sun shadows, and short ones of lamps.
 *
 * The game's three deferred sun shaders already have the view-space position,
 * normal and light direction at hand, as does the one for lamps, so the rays are traced inline in patched
 * copies of them (in the rt_shadows folder) against the top-level
 * acceleration structure the game builds for its own ray tracing. The patched
 * shaders read root parameters that are appended to the game's root signatures:
 * the acceleration structure, a copy of the game's per-object records and twelve
 * constants.
 *
 * The game's pipelines are never modified. Each such pipeline gets a sibling
 * that is bound just before the draw, and only while an acceleration structure
 * of the current or previous frame is known.
 */

#pragma once

#include <windows.h>
#include <d3d12.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <mutex>
#include <numbers>
#include <shared_mutex>
#include <span>
#include <string>
#include <vector>

#include <deps/imgui/imgui.h>
#include <embed/shaders.h>
#include <include/reshade.hpp>

#include "../../utils/data.hpp"
#include "../../utils/hash.hpp"
#include "../../utils/settings.hpp"
#include "./lighting_fixes.hpp"
#include "./dlss.hpp"
#include "./menu.hpp"
#include "./pipeline_tracking.hpp"

namespace metroexodus::rt_shadows {

constexpr float MAX_DISTANCE = 180.f;
// Reach of the held weapon's shadows onto itself.
constexpr float SELF_SHADOW_LENGTH_METERS = 0.3f;
// Added to the length, it tells the shader to give everything self-shadows.
constexpr float SELF_SHADOW_ALL = 1.f;
constexpr float RAY_COUNT = 2.f;
// The real sun's apparent size sets how fast shadows soften with distance.
constexpr float SUN_DIAMETER_DEGREES = 0.53f;
// Bounds of the shadow map blur: cost and cascade edges above, texel size below.
constexpr float MAX_BLUR_RADIUS_METERS = 0.3f;
constexpr float MIN_BLUR_RADIUS_TEXELS = 1.25f;

struct LightShader {
  uint32_t hash;
  // Cheap filter in front of the hash: the game creates thousands of pipelines.
  size_t stock_size;
  std::span<const uint8_t> patched_code;
  const char* name;
  // Lamps and fires rather than the sun.
  bool is_local = false;
};

static const std::array<LightShader, 4> LIGHT_SHADERS = {{
    {.hash = 0x3475BCE5, .stock_size = 11647, .patched_code = __rt_shadows_3475BCE5, .name = "ps_main"},
    {.hash = 0x50BDCE15, .stock_size = 9795, .patched_code = __rt_shadows_50BDCE15, .name = "exp_shadow"},
    {.hash = 0xB46A1488, .stock_size = 25447, .patched_code = __rt_shadows_B46A1488, .name = "ps_shade_light"},
    {.hash = 0x0BB11023, .stock_size = 9583, .patched_code = __lamp_rays_0BB11023, .name = "main_ps", .is_local = true},
}};

// The game's GI, probe and reflection trace passes. They read a record per object, with its emissive
// level, from the register given here. The records are copied there, as the sun
// shaders cannot see that binding.
struct TracePass {
  uint32_t hash;
  size_t stock_size;
  uint32_t object_register;
};

static const std::array<TracePass, 29> TRACE_PASSES = {{
    {.hash = 0x08098B2A, .stock_size = 4404, .object_register = 5},
    {.hash = 0x1760FA85, .stock_size = 5332, .object_register = 6},
    {.hash = 0x1A4D3269, .stock_size = 5284, .object_register = 6},
    {.hash = 0x1CED70AA, .stock_size = 4024, .object_register = 4},
    {.hash = 0x2F7A8D60, .stock_size = 4044, .object_register = 4},
    {.hash = 0x449AFCDD, .stock_size = 4368, .object_register = 5},
    {.hash = 0x4C716249, .stock_size = 4416, .object_register = 5},
    {.hash = 0x4CFE05C3, .stock_size = 4056, .object_register = 4},
    {.hash = 0x577498FD, .stock_size = 4088, .object_register = 4},
    {.hash = 0x5E9A47FF, .stock_size = 5320, .object_register = 6},
    {.hash = 0x829960A2, .stock_size = 4000, .object_register = 4},
    {.hash = 0x9A3A01AA, .stock_size = 4048, .object_register = 4},
    {.hash = 0xC02EF1F7, .stock_size = 4016, .object_register = 4},
    {.hash = 0xCE972A2A, .stock_size = 4072, .object_register = 4},
    {.hash = 0xD4B3F0A9, .stock_size = 4036, .object_register = 4},
    {.hash = 0xDFEC2F89, .stock_size = 3984, .object_register = 4},
    {.hash = 0xECA009B2, .stock_size = 4028, .object_register = 4},
    {.hash = 0xEFBF721F, .stock_size = 4076, .object_register = 4},
    {.hash = 0x1A67A60C, .stock_size = 5364, .object_register = 5},
    {.hash = 0x48E40657, .stock_size = 5332, .object_register = 5},
    {.hash = 0x889FECD1, .stock_size = 5360, .object_register = 5},
    {.hash = 0x91DAB4F9, .stock_size = 5312, .object_register = 5},
    {.hash = 0xB56148F7, .stock_size = 5376, .object_register = 5},
    {.hash = 0xF2044C7B, .stock_size = 5348, .object_register = 5},
    {.hash = 0xC0208F7E, .stock_size = 5344, .object_register = 3},
    {.hash = 0x1B1547DB, .stock_size = 16440, .object_register = 17},
    {.hash = 0xD38553AD, .stock_size = 16040, .object_register = 16},
    {.hash = 0xD8EDEACC, .stock_size = 15260, .object_register = 14},
    {.hash = 0xE2279C83, .stock_size = 19664, .object_register = 21},
}};

// Tells the patched shaders that the records are bound. Not a D3D12 ray flag.
constexpr uint32_t RAY_FLAG_HAS_OBJECT_RECORDS = 0x80000000;

constexpr uint32_t MAX_OBJECT_RECORDS = 65536;
constexpr uint64_t OBJECT_RECORD_SIZE = 16;
constexpr uint32_t COPY_GROUP_SIZE = 64;

struct CopyShader {
  uint32_t object_register;
  std::span<const uint8_t> code;
};

static const std::array<CopyShader, 8> COPY_SHADERS = {{
    {.object_register = 3, .code = __copy_records_t3},
    {.object_register = 4, .code = __copy_records_t4},
    {.object_register = 5, .code = __copy_records_t5},
    {.object_register = 6, .code = __copy_records_t6},
    {.object_register = 14, .code = __copy_records_t14},
    {.object_register = 16, .code = __copy_records_t16},
    {.object_register = 17, .code = __copy_records_t17},
    {.object_register = 21, .code = __copy_records_t21},
}};

// Layout of the patched shaders' b0, space77.
struct ShadowConstants {
  float max_distance;
  // Of lamps: whether everything has shadows rather than the weapon.
  float mode;
  float sun_radius_tangent;
  float self_shadow_length;
  // Not in use: whether the weapon keeps the game's soft sun shadows.
  float steady_weapon = 0.f;
  // How much of the cloud shadows is kept.
  float cloud_shadows;
  float ray_count;
  uint32_t ray_flags;
  float soften_game_shadows;
  float max_blur_radius;
  float min_blur_texels;
  // Whether the held weapon's own shadow map is bound to u0, for the sun shaders to use on it in
  // place of the march: 0 no, 1 with sharp edges, 2 with edges as soft as the sun's size and the blockers' distance give.
  float weapon_map;
};
constexpr uint32_t SHADOW_CONSTANT_COUNT = sizeof(ShadowConstants) / sizeof(uint32_t);
static_assert(SHADOW_CONSTANT_COUNT == pipeline_tracking::INJECTED_CONSTANT_COUNT);
struct TracePipeline {
  reshade::api::pipeline original = {0};
  reshade::api::pipeline copy = {0};
  reshade::api::pipeline_layout layout = {0};
};

struct LightPipeline {
  reshade::api::pipeline original = {0};
  reshade::api::pipeline replacement = {0};
  reshade::api::pipeline_layout layout = {0};
  size_t shader_index = 0;
};

struct __declspec(uuid("7b1f0f0c-5d6e-4a0a-9c1e-2f7c0e4a77d1")) CommandListData {
  LightPipeline light;
  bool replacement_bound = false;
  TracePipeline trace;
  bool is_active = false;
};

struct ObjectRecords {
  std::shared_mutex mutex;
  struct Buffer {
    reshade::api::resource resource = {0};
    uint64_t gpu_address = 0;
  };
  // Written in turn, so that a copy never meets a sun pass that still reads the
  // previous one.
  std::array<Buffer, 3> buffers;
  size_t current = 0;
  uint64_t copied_frame = 0;
};

struct AccelerationStructure {
  std::shared_mutex mutex;
  uint64_t gpu_address = 0;
  uint64_t built_frame = 0;
  uint32_t instance_count = 0;
  bool is_logged = false;
};

static renodx::utils::data::ParallelFlatHashMap<uint64_t, LightPipeline, std::shared_mutex> light_pipelines;
static renodx::utils::data::ParallelFlatHashMap<uint64_t, TracePipeline, std::shared_mutex> trace_pipelines;
static ObjectRecords object_records;
static AccelerationStructure top_level;
// Command lists with a pipeline of ours bound. While it is zero, draws and dispatches need no lookup.
static std::atomic<uint32_t> active_list_count = 0;
static std::array<std::atomic<bool>, LIGHT_SHADERS.size()> has_traced;

constexpr DWORD GAME_TIMESTAMP = 0x6A9046B0;
// The game fits the shadow maps of the sun to the field of view, but uses the last one up to one and a half times as
// far away. Without a scope it is large enough for that. With one, shadows ended in a line that came closer with the zoom.
// The code has a lower limit for the field of view, which it only applies in photo mode: the branch is taken out.
constexpr uintptr_t SHADOW_VIEW_BRANCH_RVA = 0xE339FD;
constexpr std::array<uint8_t, 6> SHADOW_VIEW_CODE = {0x74, 0x08, 0xF3, 0x0F, 0x5F, 0x0D};
constexpr std::array<uint8_t, 2> NO_BRANCH = {0x90, 0x90};
constexpr uintptr_t MIN_SHADOW_VIEW_RVA = 0x27C7FD0;
constexpr float MIN_SHADOW_VIEW_DEGREES = 50.f;
// Console variable r_sun_ortho_initial_offs: how far towards the sun or moon its shadow maps begin, counted from a point in
// front of the camera. What lies beyond casts no shadow, so shadows of what is behind the camera came and went as it turned.
constexpr uintptr_t CASTER_RANGE_RVA = 0x1653FF8;
constexpr const char* CASTER_RANGE_NAME = "r_sun_ortho_initial_offs";
constexpr size_t VARIABLE_NAME_OFFSET = 0x8;
constexpr size_t VARIABLE_VALUE_OFFSET = 0x28;
constexpr float STOCK_CASTER_RANGE = 250.f;
// Beyond about this, shadows looked broken.
constexpr float CASTER_RANGE = 500.f;
// Zero while the running game is not the build the addresses belong to.
static uintptr_t game_base = 0;
static bool has_shadow_view = false;
static bool has_caster_range = false;

static float shadows_enabled = 1.f;
static float realistic_softness = 1.f;
static float scope_shadows = 1.f;
static float caster_range = 1.f;

static void Log(const std::string& message, reshade::log::level level = reshade::log::level::info) {
  reshade::log::message(level, ("metroexodusrtshadows: " + message).c_str());
}

static void OnInitPipeline(reshade::api::device* device, reshade::api::pipeline_layout layout, uint32_t subobject_count,
                    const reshade::api::pipeline_subobject* subobjects, reshade::api::pipeline pipeline) {
  if (device->get_api() != reshade::api::device_api::d3d12) return;
  const std::span stock_subobjects(subobjects, subobject_count);
  const auto compute_subobject = std::ranges::find(
      stock_subobjects, reshade::api::pipeline_subobject_type::compute_shader, &reshade::api::pipeline_subobject::type);
  if (compute_subobject != stock_subobjects.end() && compute_subobject->count == 1) {
    const auto& compute_shader = *static_cast<const reshade::api::shader_desc*>(compute_subobject->data);
    if (compute_shader.code == nullptr) return;
    if (std::ranges::find(TRACE_PASSES, compute_shader.code_size, &TracePass::stock_size) == TRACE_PASSES.end()) return;
    const uint32_t compute_hash = renodx::utils::hash::ComputeCRC32(static_cast<const uint8_t*>(compute_shader.code), compute_shader.code_size);
    const auto pass = std::ranges::find(TRACE_PASSES, compute_hash, &TracePass::hash);
    if (pass == TRACE_PASSES.end() || !pipeline_tracking::injected_layouts.contains(layout.handle)) return;
    const auto copy_shader = std::ranges::find(COPY_SHADERS, pass->object_register, &CopyShader::object_register);
    if (copy_shader == COPY_SHADERS.end()) return;

    reshade::api::shader_desc copy_desc = {.code = copy_shader->code.data(), .code_size = copy_shader->code.size()};
    const reshade::api::pipeline_subobject copy_subobject = {
        .type = reshade::api::pipeline_subobject_type::compute_shader,
        .count = 1,
        .data = &copy_desc,
    };
    TracePipeline trace = {.original = pipeline, .layout = layout};
    if (device->create_pipeline(layout, 1, &copy_subobject, &trace.copy)) {
      trace_pipelines.insert_or_assign(pipeline.handle, trace);
      pipeline_tracking::Track(pipeline);
      Log(std::format("trace pass {:#010x}: record copy ready", pass->hash));
    } else {
      Log(std::format("trace pass {:#010x}: could not create the record copy", pass->hash), reshade::log::level::error);
    }
    return;
  }
  const auto pixel_subobject = std::ranges::find(
      stock_subobjects, reshade::api::pipeline_subobject_type::pixel_shader, &reshade::api::pipeline_subobject::type);
  if (pixel_subobject == stock_subobjects.end() || pixel_subobject->count != 1) return;

  auto pixel_shader = *static_cast<const reshade::api::shader_desc*>(pixel_subobject->data);
  if (pixel_shader.code == nullptr) return;
  const auto light_shader = std::ranges::find(LIGHT_SHADERS, pixel_shader.code_size, &LightShader::stock_size);
  if (light_shader == LIGHT_SHADERS.end()) return;
  const uint32_t hash = renodx::utils::hash::ComputeCRC32(static_cast<const uint8_t*>(pixel_shader.code), pixel_shader.code_size);
  if (hash != light_shader->hash) return;
  if (!pipeline_tracking::injected_layouts.contains(layout.handle)) {
    Log(std::format("{}: pipeline uses an unpatched root signature", light_shader->name), reshade::log::level::warning);
    return;
  }

  pixel_shader.code = light_shader->patched_code.data();
  pixel_shader.code_size = light_shader->patched_code.size();
  std::vector patched_subobjects(stock_subobjects.begin(), stock_subobjects.end());
  patched_subobjects[pixel_subobject - stock_subobjects.begin()].data = &pixel_shader;

  const auto shader_index = static_cast<size_t>(light_shader - LIGHT_SHADERS.begin());
  LightPipeline light = {.original = pipeline, .layout = layout, .shader_index = shader_index};
  if (!device->create_pipeline(layout, subobject_count, patched_subobjects.data(), &light.replacement)) {
    Log(std::format("{}: could not create the patched pipeline", light_shader->name), reshade::log::level::error);
    return;
  }
  light_pipelines.insert_or_assign(pipeline.handle, light);
  pipeline_tracking::Track(pipeline);
  Log(std::format("{}: patched pipeline created", light_shader->name));
}

static void OnDestroyPipeline(reshade::api::device* device, reshade::api::pipeline pipeline) {
  if (!pipeline_tracking::MayBeTracked(pipeline)) return;
  reshade::api::pipeline copy = {0};
  trace_pipelines.erase_if(pipeline.handle, [&copy](const auto& entry) {
    copy = entry.second.copy;
    return true;
  });
  if (copy.handle != 0) {
    device->destroy_pipeline(copy);
  }
  LightPipeline light;
  light_pipelines.erase_if(pipeline.handle, [&light](const auto& entry) {
    light = entry.second;
    return true;
  });
  if (light.replacement.handle != 0) {
    device->destroy_pipeline(light.replacement);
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
  if (active_list_count.load(std::memory_order_relaxed) == 0) return;
  if (auto* data = renodx::utils::data::Get<CommandListData>(cmd_list); data != nullptr) {
    SetActive(data, false);
    *data = {};
  }
}

static void OnBindPipeline(reshade::api::command_list* cmd_list, reshade::api::pipeline_stage /*stages*/,
                           reshade::api::pipeline pipeline) {
  const bool may_be_tracked = pipeline_tracking::MayBeTracked(pipeline);
  if (!may_be_tracked && active_list_count.load(std::memory_order_relaxed) == 0) return;
  auto* data = renodx::utils::data::Get<CommandListData>(cmd_list);
  if (data == nullptr) return;
  data->light = {};
  data->trace = {};
  data->replacement_bound = false;
  if (may_be_tracked) {
    light_pipelines.if_contains(pipeline.handle, [data](const auto& entry) { data->light = entry.second; });
    trace_pipelines.if_contains(pipeline.handle, [data](const auto& entry) { data->trace = entry.second; });
  }
  SetActive(data, data->light.replacement.handle != 0 || data->trace.copy.handle != 0);
}

// Copies the records just before a GI trace pass, whose bindings the copy
// shader shares. The game's root arguments stay untouched.
static void CopyObjectRecords(reshade::api::command_list* cmd_list) {
  if (active_list_count.load(std::memory_order_relaxed) == 0) return;
  const auto* data = renodx::utils::data::Get<CommandListData>(cmd_list);
  // Without is_active the rest may be left over from before a reset.
  if (data == nullptr || !data->is_active || data->trace.copy.handle == 0) return;
  const auto layout = data->trace.layout;
  pipeline_tracking::InjectedParams injected;
  if (!pipeline_tracking::injected_layouts.if_contains(layout.handle, [&injected](const auto& entry) { injected = entry.second; })) return;

  const uint64_t frame = pipeline_tracking::frame_index.load();
  ObjectRecords::Buffer buffer;
  {
    const std::unique_lock lock(object_records.mutex);
    // Once per frame: afterwards the buffer is in its readable state.
    if (object_records.copied_frame == frame) return;
    const size_t next = (object_records.current + 1) % object_records.buffers.size();
    auto& next_buffer = object_records.buffers[next];
    if (next_buffer.resource.handle == 0) {
      const reshade::api::resource_desc desc(MAX_OBJECT_RECORDS * OBJECT_RECORD_SIZE, reshade::api::memory_heap::gpu_only,
                                             reshade::api::resource_usage::shader_resource
                                                 | reshade::api::resource_usage::unordered_access);
      if (!cmd_list->get_device()->create_resource(desc, nullptr, reshade::api::resource_usage::general,
                                                   &next_buffer.resource)) return;
      next_buffer.gpu_address = reinterpret_cast<ID3D12Resource*>(next_buffer.resource.handle)->GetGPUVirtualAddress();
    }
    if (object_records.copied_frame == 0) {
      Log("object records copied");
    }
    object_records.current = next;
    object_records.copied_frame = frame;
    buffer = next_buffer;
  }

  auto* native_list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  native_list->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(data->trace.copy.handle));
  native_list->SetComputeRootUnorderedAccessView(injected.write_buffer, buffer.gpu_address);
  native_list->Dispatch(MAX_OBJECT_RECORDS / COPY_GROUP_SIZE, 1, 1);
  // A buffer decays to the common state between submissions, from which it was
  // promoted for the copy. The sun pass may follow in the same one.
  const bool on_graphics_queue = native_list->GetType() == D3D12_COMMAND_LIST_TYPE_DIRECT;
  const D3D12_RESOURCE_BARRIER barrier = {
      .Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
      .Transition = {
          .pResource = reinterpret_cast<ID3D12Resource*>(buffer.resource.handle),
          .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
          .StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
          .StateAfter = (on_graphics_queue ? D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
      },
  };
  native_list->ResourceBarrier(1, &barrier);
  const auto bound_pipeline = lighting_fixes::GetBoundPipeline(data->trace.original);
  native_list->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(bound_pipeline.handle));
}

static void OnDestroyDevice(reshade::api::device* device) {
  if (device->get_api() != reshade::api::device_api::d3d12) return;
  const std::unique_lock lock(object_records.mutex);
  for (auto& buffer : object_records.buffers) {
    if (buffer.resource.handle == 0) continue;
    device->destroy_resource(buffer.resource);
    buffer = {};
  }
  object_records.copied_frame = 0;
}

static bool OnBuildAccelerationStructure(reshade::api::command_list* /*cmd_list*/, reshade::api::acceleration_structure_type type,
                                  reshade::api::acceleration_structure_build_flags /*flags*/, uint32_t input_count,
                                  const reshade::api::acceleration_structure_build_input* inputs,
                                  reshade::api::resource /*scratch*/, uint64_t /*scratch_offset*/,
                                  reshade::api::resource_view /*source*/, reshade::api::resource_view dest,
                                  reshade::api::acceleration_structure_build_mode /*mode*/) {
  if (type != reshade::api::acceleration_structure_type::top_level || input_count == 0) return false;
  const uint32_t instance_count = inputs->instances.count;
  const uint64_t frame = pipeline_tracking::frame_index.load();

  const std::unique_lock lock(top_level.mutex);
  // With several builds in one frame, the largest is the main scene.
  if (top_level.built_frame == frame && instance_count < top_level.instance_count) return false;
  top_level.gpu_address = dest.handle;
  top_level.built_frame = frame;
  top_level.instance_count = instance_count;
  if (!top_level.is_logged) {
    top_level.is_logged = true;
    Log(std::format("acceleration structure: {} instances", instance_count));
  }
  return false;
}

static void BindLightPipeline(reshade::api::command_list* cmd_list) {
  if (active_list_count.load(std::memory_order_relaxed) == 0) return;
  auto* data = renodx::utils::data::Get<CommandListData>(cmd_list);
  if (data == nullptr || !data->is_active || data->light.replacement.handle == 0) return;

  const uint64_t frame = pipeline_tracking::frame_index.load();
  uint64_t gpu_address = 0;
  {
    const std::shared_lock lock(top_level.mutex);
    if (frame - top_level.built_frame <= 1) {
      gpu_address = top_level.gpu_address;
    }
  }
  const auto layout = data->light.layout;
  pipeline_tracking::InjectedParams injected;
  const bool has_layout =
      pipeline_tracking::injected_layouts.if_contains(layout.handle, [&injected](const auto& entry) { injected = entry.second; });

  // Bound natively: ReShade's own bind would also set topology and root
  // signature state the game did not ask for.
  auto* native_list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  const auto& light_shader = LIGHT_SHADERS[data->light.shader_index];
  const bool is_wanted = (light_shader.is_local ? lighting_fixes::HasLampShadowsOnWeapon() : shadows_enabled != 0.f);
  if (!is_wanted || gpu_address == 0 || !has_layout) {
    if (data->replacement_bound) {
      const auto bound_pipeline = lighting_fixes::GetBoundPipeline(data->light.original);
      native_list->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(bound_pipeline.handle));
      data->replacement_bound = false;
    }
    return;
  }

  // The acceleration structure stands in while there is no copy: a root
  // descriptor needs a valid address even when it is not read.
  uint64_t records_address = gpu_address;
  bool has_records = false;
  {
    const std::shared_lock lock(object_records.mutex);
    if (object_records.copied_frame != 0 && frame - object_records.copied_frame <= 2) {
      records_address = object_records.buffers[object_records.current].gpu_address;
      has_records = true;
    }
  }

  // Leaves, which the game does not mark opaque, would cast solid blocks.
  uint32_t ray_flags = D3D12_RAY_FLAG_CULL_BACK_FACING_TRIANGLES | D3D12_RAY_FLAG_CULL_NON_OPAQUE;
  if (has_records) {
    ray_flags |= RAY_FLAG_HAS_OBJECT_RECORDS;
  }
  // The held weapon's own sun shadow map, in u0 where there is one; where it holds nothing, the march of Fine shadows stays.
  float weapon_map = 0.f;
  uint64_t write_address = records_address;
  const ShadowConstants constants = {
      .max_distance = MAX_DISTANCE,
      .mode = (light_shader.is_local && lighting_fixes::HasLampShadowsOnEverything() ? 1.f : 0.f),
      .sun_radius_tangent = std::tan(SUN_DIAMETER_DEGREES * 0.5f * std::numbers::pi_v<float> / 180.f),
      .self_shadow_length = (lighting_fixes::fine_shadows == 0.f   ? 0.f
                             : lighting_fixes::fine_shadows == 1.f ? SELF_SHADOW_LENGTH_METERS
                                                   : SELF_SHADOW_LENGTH_METERS + SELF_SHADOW_ALL),
      .cloud_shadows = 1.f,
      .ray_count = RAY_COUNT,
      .ray_flags = ray_flags,
      .soften_game_shadows = realistic_softness,
      .max_blur_radius = MAX_BLUR_RADIUS_METERS,
      .min_blur_texels = MIN_BLUR_RADIUS_TEXELS,
      .weapon_map = weapon_map,
  };
  native_list->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(data->light.replacement.handle));
  native_list->SetGraphicsRootShaderResourceView(injected.acceleration_structure, gpu_address);
  native_list->SetGraphicsRoot32BitConstants(injected.constants, SHADOW_CONSTANT_COUNT, &constants, 0);
  native_list->SetGraphicsRootShaderResourceView(injected.read_buffer, records_address);
  native_list->SetGraphicsRootUnorderedAccessView(injected.write_buffer, write_address);
  data->replacement_bound = true;
  if (!has_traced[data->light.shader_index].exchange(true)) {
    Log(std::format("{}: first traced draw", light_shader.name));
  }
}

static bool OnDraw(reshade::api::command_list* cmd_list, uint32_t /*vertex_count*/, uint32_t /*instance_count*/,
            uint32_t /*first_vertex*/, uint32_t /*first_instance*/) {
  BindLightPipeline(cmd_list);
  return false;
}

static bool OnDrawIndexed(reshade::api::command_list* cmd_list, uint32_t /*index_count*/, uint32_t /*instance_count*/,
                   uint32_t /*first_index*/, int32_t /*vertex_offset*/, uint32_t /*first_instance*/) {
  BindLightPipeline(cmd_list);
  return false;
}

static bool OnDispatch(reshade::api::command_list* cmd_list, uint32_t /*group_count_x*/, uint32_t /*group_count_y*/,
                uint32_t /*group_count_z*/) {
  CopyObjectRecords(cmd_list);
  return false;
}

static bool OnDrawOrDispatchIndirect(reshade::api::command_list* cmd_list, reshade::api::indirect_command type,
                              reshade::api::resource /*buffer*/, uint64_t /*offset*/, uint32_t /*draw_count*/,
                              uint32_t /*stride*/) {
  BindLightPipeline(cmd_list);
  // ReShade cannot always tell the kind of an ExecuteIndirect. Only compute
  // pipelines have a record copy.
  if (type == reshade::api::indirect_command::dispatch || type == reshade::api::indirect_command::unknown) {
    CopyObjectRecords(cmd_list);
  }
  return false;
}

static bool WriteShadowViewBranch(std::span<const uint8_t> code) {
  auto* target = reinterpret_cast<uint8_t*>(game_base + SHADOW_VIEW_BRANCH_RVA);
  DWORD old_protection = 0;
  if (VirtualProtect(target, code.size(), PAGE_EXECUTE_READWRITE, &old_protection) == FALSE) return false;
  std::ranges::copy(code, target);
  VirtualProtect(target, code.size(), old_protection, &old_protection);
  FlushInstructionCache(GetCurrentProcess(), target, code.size());
  return true;
}

static void SetCasterRange(float range) {
  std::atomic_ref(*reinterpret_cast<float*>(game_base + CASTER_RANGE_RVA + VARIABLE_VALUE_OFFSET)).store(range);
}

static void OnPresent(reshade::api::command_queue* /*queue*/, reshade::api::swapchain* /*swapchain*/,
               const reshade::api::rect* /*source_rect*/, const reshade::api::rect* /*dest_rect*/,
               uint32_t /*dirty_rect_count*/, const reshade::api::rect* /*dirty_rects*/) {
  // In the main menu a longer range made a shadow flicker.
  if (has_caster_range) {
    const bool is_longer = caster_range != 0.f && !dlss::IsInMainMenu();
    SetCasterRange(is_longer ? CASTER_RANGE : STOCK_CASTER_RANGE);
  }
  if (has_shadow_view) {
    std::atomic_ref(*reinterpret_cast<float*>(game_base + MIN_SHADOW_VIEW_RVA))
        .store(scope_shadows != 0.f ? MIN_SHADOW_VIEW_DEGREES : 0.f);
  }
}

static bool IsEnabled() { return shadows_enabled != 0.f; }

static renodx::utils::settings::Settings settings = {
    new renodx::utils::settings::Setting{
        .key = "RtShadows",
        .binding = &shadows_enabled,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Ray traced sun shadows",
        .section = menu::IMPROVEMENTS,
        .tooltip = "Adds ray traced shadows of the sun and moon to the shadow maps, for small and distant objects that they\n"
                   "miss.",
        .is_global = true,
    },
    new renodx::utils::settings::Setting{
        .key = "RealisticSoftness",
        .binding = &realistic_softness,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "PCSS sun shadows",
        .section = menu::IMPROVEMENTS,
        .tooltip = "Percentage closer soft shadows: sun shadows are sharp at the contact and become softer with the distance to\n"
                   "the object, instead of a fixed blur.",
        .is_enabled = IsEnabled,
        .is_global = true,
    },
    new renodx::utils::settings::Setting{
        .key = "ScopeShadows",
        .binding = &scope_shadows,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Far shadows in scopes",
        .section = menu::FIXES,
        .tooltip = "Fixes sun shadows that ended in a visible line, which came closer with every zoom step of a scope.",
        .is_enabled = [] { return has_shadow_view; },
        .is_global = true,
    },
    new renodx::utils::settings::Setting{
        .key = "ShadowCasterRange",
        .binding = &caster_range,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Shadows from behind the camera",
        .section = menu::FIXES,
        .tooltip = "Fixes sun and moon shadows that flickered or vanished when what casts them was behind you, by keeping shadow\n"
                   "casters up to 500 m towards the light instead of 250 m.",
        .is_enabled = [] { return has_caster_range; },
        .is_global = true,
    },
};

static void Attach() {
  const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
  const auto* dos_header = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
  const auto* nt_headers = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos_header->e_lfanew);
  if (nt_headers->FileHeader.TimeDateStamp == GAME_TIMESTAMP) {
    game_base = base;
    const std::span code(reinterpret_cast<const uint8_t*>(game_base + SHADOW_VIEW_BRANCH_RVA), SHADOW_VIEW_CODE.size());
    has_shadow_view = std::ranges::equal(code, SHADOW_VIEW_CODE) && WriteShadowViewBranch(NO_BRANCH);
    const auto* name = *reinterpret_cast<const char* const*>(game_base + CASTER_RANGE_RVA + VARIABLE_NAME_OFFSET);
    has_caster_range = name != nullptr && std::strcmp(name, CASTER_RANGE_NAME) == 0;
  }
  Log(has_shadow_view ? "far shadows in scopes installed" : "far shadows in scopes not installed");
  Log(has_caster_range ? "shadow caster range found" : "shadow caster range not found");
  reshade::register_event<reshade::addon_event::init_pipeline>(OnInitPipeline);
  reshade::register_event<reshade::addon_event::destroy_pipeline>(OnDestroyPipeline);
  reshade::register_event<reshade::addon_event::init_command_list>(OnInitCommandList);
  reshade::register_event<reshade::addon_event::destroy_command_list>(OnDestroyCommandList);
  reshade::register_event<reshade::addon_event::reset_command_list>(OnResetCommandList);
  reshade::register_event<reshade::addon_event::bind_pipeline>(OnBindPipeline);
  reshade::register_event<reshade::addon_event::build_acceleration_structure>(OnBuildAccelerationStructure);
  reshade::register_event<reshade::addon_event::draw>(OnDraw);
  reshade::register_event<reshade::addon_event::draw_indexed>(OnDrawIndexed);
  reshade::register_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
  reshade::register_event<reshade::addon_event::dispatch>(OnDispatch);
  reshade::register_event<reshade::addon_event::draw_or_dispatch_indirect>(OnDrawOrDispatchIndirect);
  reshade::register_event<reshade::addon_event::present>(OnPresent);
}

static void Detach(bool is_process_ending) {
  // The game's objects may already be gone when the process ends.
  if (!is_process_ending && has_shadow_view) {
    WriteShadowViewBranch(std::span(SHADOW_VIEW_CODE).first(NO_BRANCH.size()));
    has_shadow_view = false;
  }
  if (!is_process_ending && has_caster_range) {
    SetCasterRange(STOCK_CASTER_RANGE);
    has_caster_range = false;
  }
  reshade::unregister_event<reshade::addon_event::init_pipeline>(OnInitPipeline);
  reshade::unregister_event<reshade::addon_event::destroy_pipeline>(OnDestroyPipeline);
  reshade::unregister_event<reshade::addon_event::init_command_list>(OnInitCommandList);
  reshade::unregister_event<reshade::addon_event::destroy_command_list>(OnDestroyCommandList);
  reshade::unregister_event<reshade::addon_event::reset_command_list>(OnResetCommandList);
  reshade::unregister_event<reshade::addon_event::bind_pipeline>(OnBindPipeline);
  reshade::unregister_event<reshade::addon_event::build_acceleration_structure>(OnBuildAccelerationStructure);
  reshade::unregister_event<reshade::addon_event::draw>(OnDraw);
  reshade::unregister_event<reshade::addon_event::draw_indexed>(OnDrawIndexed);
  reshade::unregister_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
  reshade::unregister_event<reshade::addon_event::dispatch>(OnDispatch);
  reshade::unregister_event<reshade::addon_event::draw_or_dispatch_indirect>(OnDrawOrDispatchIndirect);
  reshade::unregister_event<reshade::addon_event::present>(OnPresent);
}

}  // namespace metroexodus::rt_shadows
