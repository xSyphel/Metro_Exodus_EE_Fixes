/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <windows.h>
#include <d3d11.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <nvsdk_ngx.h>
#include <nvsdk_ngx_defs.h>
#include <nvsdk_ngx_defs_dlssd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <shared_mutex>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <deps/imgui/imgui.h>
#include <embed/shaders.h>
#include <include/reshade.hpp>

#include "../../utils/settings.hpp"
#include "./menu.hpp"
#include "./ngx.hpp"
#include "./pipeline_tracking.hpp"

#pragma comment(lib, "d3d12.lib")

namespace metroexodus::ray_reconstruction {

using Microsoft::WRL::ComPtr;

// The render targets surfaces are drawn to: albedo, normal, material and motion.
constexpr std::array SURFACE_FORMATS = {
    reshade::api::format::r8g8b8a8_unorm_srgb,
    reshade::api::format::r10g10b10a2_unorm,
    reshade::api::format::r8g8b8a8_unorm_srgb,
    reshade::api::format::r16g16_float,
};
constexpr size_t SURFACE_COUNT = 3;

// What rr_inputs.cs_6_5.hlsl writes.
enum class Input : uint8_t {
  DIFFUSE_ALBEDO,
  SPECULAR_ALBEDO,
  NORMAL_ROUGHNESS,
  LINEAR_COLOR,
  REFLECTION_DISTANCE,
  GLASS,
};
constexpr DXGI_FORMAT TEXTURE_FORMAT = DXGI_FORMAT_R16G16B16A16_FLOAT;
constexpr DXGI_FORMAT SINGLE_FORMAT = DXGI_FORMAT_R16_FLOAT;
constexpr std::array INPUT_FORMATS = {
    TEXTURE_FORMAT, TEXTURE_FORMAT, TEXTURE_FORMAT, TEXTURE_FORMAT, SINGLE_FORMAT, TEXTURE_FORMAT,
};
constexpr size_t INPUT_COUNT = INPUT_FORMATS.size();
// Written by rr_inputs.cs: the image before the particle layer and the depth of field guide.
constexpr std::array GUIDE_FORMATS = {TEXTURE_FORMAT, SINGLE_FORMAT};
constexpr size_t BEFORE_TRANSPARENCY_GUIDE = 0;
constexpr size_t DEPTH_OF_FIELD_GUIDE = 1;
// Frame number, then 8 bytes per pixel and one spare for pixels outside the image.
constexpr uint64_t GUIDE_HEADER_SIZE = 16;
constexpr uint64_t GUIDE_PIXEL_SIZE = 8;

// What glass.hpp draws to: color with opacity, and motion vectors.
constexpr std::array GLASS_FORMATS = {DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16_FLOAT};
constexpr std::array<float, 4> NO_GLASS = {};

// t0 to t7, u0 to u5, t8 to t10, u6, u8 to u16, u17 to u18.
constexpr size_t READ_COUNT = SURFACE_COUNT + 5;
constexpr size_t OUTPUT_DESCRIPTOR_OFFSET = READ_COUNT + INPUT_COUNT;
// What ray reconstruction made, and the depth and motion vectors it got.
constexpr size_t OUTPUT_READ_COUNT = 3;
// Of the frame and the one before, in turn.
constexpr size_t HISTORY_COUNT = 2;
// The glass, the held weapon, the glass averaged once more, and as it was shown.
constexpr size_t HISTORY_KIND_COUNT = 4;
constexpr size_t GUIDE_DESCRIPTOR_OFFSET = OUTPUT_DESCRIPTOR_OFFSET + OUTPUT_READ_COUNT + 2 + (HISTORY_KIND_COUNT * HISTORY_COUNT);
constexpr size_t DESCRIPTOR_COUNT = GUIDE_DESCRIPTOR_OFFSET + GUIDE_FORMATS.size();
constexpr DXGI_FORMAT WEAPON_FORMAT = DXGI_FORMAT_R10G10B10A2_UNORM;
constexpr D3D12_SHADER_RESOURCE_VIEW_DESC DEPTH_VIEW = {
    .Format = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS,
    .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
    .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
    .Texture2D = {.MipLevels = 1},
};
// One descriptor set per frame in flight.
constexpr size_t DESCRIPTOR_SET_COUNT = 6;
constexpr uint32_t GROUP_SIZE = 8;
// Measured with nvngx_dlssd.dll 310.9.16. C is the same as B, and what comes after F makes no image.
static const std::array<ngx::Model, 5> MODELS = {{
    {.label = "A", .preset = 1, .description = "CNN. Calm and soft, the lightest."},
    {.label = "B", .preset = 2, .description = "CNN. As light as A, sharper, slightly noisier."},
    {.label = "D", .preset = 4, .description = "1st generation transformer. Sharper than A and B, heavier."},
    {.label = "E", .preset = 5, .description = "1st generation transformer. Smoothest, heavier. Light that went out stays visible for long."},
    {.label = "F", .preset = 6, .description = "2nd generation transformer. Most detail, the most stable, heavier. The default."},
}};
// Where the shader reads what the reflection rays wrote.
constexpr uint32_t DISTANCE_BUFFER_REGISTER = INPUT_COUNT + 1;
constexpr uint32_t STILL_IMAGE_REGISTER = DISTANCE_BUFFER_REGISTER + 1;
constexpr uint32_t GUIDE_REGISTER = STILL_IMAGE_REGISTER + 1 + (HISTORY_KIND_COUNT * HISTORY_COUNT);
// Where the shader reads what the depth of field pass wrote.
constexpr uint32_t GUIDE_BUFFER_REGISTER = GUIDE_REGISTER + static_cast<uint32_t>(GUIDE_FORMATS.size());
// How many images of a paused game are averaged.
constexpr uint32_t MAX_STILL_IMAGES = 64;
// How many frames the light passes rely on an earlier success.
constexpr uint64_t ACTIVE_FRAME_COUNT = 2;
// Reflection distance of the sky: the largest 16 bit float.
constexpr float SKY_REFLECTION_DISTANCE = 65504.f;

using Size = std::array<uint32_t, 2>;
// Row vectors.
using Matrix = std::array<float, 16>;

// Of the frame, without the jitter.
struct Camera {
  Matrix world_to_view = {};
  Matrix view_to_clip = {};
  // What is closer than the first is blurred the most, up to the second less and less. In meters.
  std::array<float, 2> near_blur = {};
};

// Layout of b0 of the shaders.
struct Constants {
  Size size;
  uint32_t frame;
  // How much of a still image is replaced. Zero while there is none.
  float still_weight;
  // Of half the field of view.
  std::array<float, 2> view_tangents;
  uint32_t has_glass;
  uint32_t has_glass_history;
  Size render_size;
  // View depth = depth_scale / (depth - depth_offset)
  float depth_scale;
  float depth_offset;
  uint32_t has_weapon_history;
  // How much what is near is blurred: 1 - (x * view depth - y). Zero without any blur.
  std::array<float, 2> near_blur;
  uint32_t has_shown_glass;
  std::array<float, 2> jitter;
  // Reflection distance of the sky, or zero.
  float sky_reflection_distance;
  // A bit per guide to write.
  uint32_t guides;
  // Rows that turn a view space normal into the space of the normals given to ray reconstruction.
  std::array<std::array<float, 4>, 3> normal_to_world;
  uint32_t has_specular_fit;
};
// Shaders do not let a vector cross a boundary of 16 bytes.
static_assert(offsetof(Constants, view_tangents) == 16 && offsetof(Constants, render_size) == 32
              && offsetof(Constants, near_blur) == 52 && offsetof(Constants, jitter) == 64
              && offsetof(Constants, normal_to_world) == 80 && offsetof(Constants, has_specular_fit) == 128);
constexpr uint32_t CONSTANT_COUNT = sizeof(Constants) / sizeof(uint32_t);

// Written by the reflection rays (distances) and the depth of field pass (guides).
struct ReflectionDistance {
  uint64_t gpu_address = 0;
  // Zero while no guide is wanted.
  uint64_t guide_address = 0;
  Size size = {};
};

struct Feature {
  Size render_size = {};
  Size output_size = {};
  float model = 0.f;
  NVSDK_NGX_Handle* handle = nullptr;
  NVSDK_NGX_Parameter* parameters = nullptr;
  std::array<ComPtr<ID3D12Resource>, INPUT_COUNT> inputs;
  ComPtr<ID3D12Resource> output;
  ComPtr<ID3D12Resource> reflection_distance;
  // Once a guide was wanted.
  std::array<ComPtr<ID3D12Resource>, GUIDE_FORMATS.size()> guides;
  ComPtr<ID3D12Resource> guide_buffer;
  // The average, once the game was paused.
  ComPtr<ID3D12Resource> still_image;
  uint32_t still_image_count = 0;
  // Render targets between two evaluations.
  std::array<ComPtr<ID3D12Resource>, GLASS_FORMATS.size()> glass;
  ComPtr<ID3D12DescriptorHeap> glass_views;
  // The last one the glass was empty after.
  uint64_t glass_frame = 0;
  // Its color without the noise.
  std::array<ComPtr<ID3D12Resource>, HISTORY_COUNT> glass_history;
  std::array<ComPtr<ID3D12Resource>, HISTORY_COUNT> steady_glass;
  uint64_t glass_history_frame = 0;
  // At the size of the output, once there was any.
  std::array<ComPtr<ID3D12Resource>, HISTORY_COUNT> shown_glass;
  uint64_t shown_glass_frame = 0;
  // The held weapon as it was shown.
  std::array<ComPtr<ID3D12Resource>, HISTORY_COUNT> weapon_history;
  uint64_t weapon_history_frame = 0;
  uint64_t retired_frame = 0;
};

struct GlassViews {
  D3D12_CPU_DESCRIPTOR_HANDLE color = {};
  D3D12_CPU_DESCRIPTOR_HANDLE motion = {};
  Size size = {};
};

struct SharedGlassViews {
  std::shared_mutex mutex;
  // Zero while there are none.
  GlassViews current;
};

struct Surfaces {
  std::shared_mutex mutex;
  // The views they were last drawn through, to skip the lookup.
  std::array<uint64_t, SURFACE_FORMATS.size()> views = {};
  std::array<ComPtr<ID3D12Resource>, SURFACE_COUNT> resources;
};

struct State {
  std::shared_mutex mutex;
  ngx::Functions ngx;
  ComPtr<ID3D12RootSignature> root_signature;
  ComPtr<ID3D12PipelineState> input_pipeline;
  ComPtr<ID3D12PipelineState> glass_pipeline;
  ComPtr<ID3D12PipelineState> output_pipeline;
  ComPtr<ID3D12DescriptorHeap> heap;
  size_t descriptor_set = 0;
  // Read while the evaluation is recorded.
  Camera camera;
  Feature current;
  // Possibly still in use by the GPU.
  std::vector<Feature> retired;
  bool has_failed = false;
  bool needs_reset = true;
  std::string status = "Off";
};

struct SharedReflectionDistance {
  std::shared_mutex mutex;
  ReflectionDistance current;
};

static Surfaces surfaces;
static SharedReflectionDistance reflection_distance;
static SharedGlassViews glass_views;
// What the game draws opaque things to, set by dlss.hpp.
static std::atomic<uint64_t> scene_target = 0;
// When glass was last drawn to its layer.
static std::atomic<uint64_t> glass_drawn_frame = 0;
static State state;
// Zero before there was one.
static std::atomic<uint64_t> active_frame = 0;
static std::atomic<bool> has_depth_of_field = false;
// Near beyond focus, as in the pause menu. Set by dlss.hpp.
static std::atomic<bool> is_everything_blurred = false;

static float mode = 0.f;
// Whether it is off in the game's settings, set by dlss.hpp.
static bool (*is_dlss_off)() = nullptr;
// An index of MODELS.
static float model = 0.f;
// World space normals, the distance of every reflection and the sky distance for missed rays.
static float world_normals = 1.f;
static float every_reflection_distance = 1.f;
static float missed_ray_distance = 1.f;
// Reflection distance on water.
static float water_reflection_distance = 0.f;
static float depth_of_field_guide = 1.f;
static float specular_fit = 1.f;
static float color_before_transparency = 0.f;

static void Log(const std::string& message, reshade::log::level level = reshade::log::level::info) {
  reshade::log::message(level, ("metroexodusrr: " + message).c_str());
}

static bool IsActive() {
  const uint64_t frame = active_frame.load();
  return mode != 0.f && frame != 0 && pipeline_tracking::frame_index.load() - frame <= ACTIVE_FRAME_COUNT;
}

// Not while the image is blurred before ray reconstruction: noise could not be told apart.
static bool UsesRawLight() {
  return !has_depth_of_field.load() && IsActive();
}

// Whether the next frames are to be made by it, also while it is being made ready.
static bool IsWanted() {
  const std::shared_lock lock(state.mutex);
  return mode != 0.f && !state.has_failed;
}

// Keeps everything, for when it goes on.
static void Pause(const char* reason) {
  const std::unique_lock lock(state.mutex);
  if (mode == 0.f) return;
  state.status = reason;
  state.needs_reset = true;
}

// A bit per guide.
static uint32_t GetGuides() {
  return (depth_of_field_guide != 0.f ? 1u << DEPTH_OF_FIELD_GUIDE : 0u)
         | (color_before_transparency != 0.f ? 1u << BEFORE_TRANSPARENCY_GUIDE : 0u);
}

// Without an address while nothing is to be written.
static ReflectionDistance GetReflectionDistance() {
  if (!IsActive()) return {};
  const std::shared_lock lock(reflection_distance.mutex);
  auto current = reflection_distance.current;
  if (GetGuides() == 0) current.guide_address = 0;
  return current;
}

// Where to draw glass. Without views while it is not to be drawn.
static GlassViews GetGlassViews() {
  // What is out of focus must not be put on top again sharp.
  if (has_depth_of_field.load() || !IsActive()) return {};
  const std::shared_lock lock(glass_views.mutex);
  return glass_views.current;
}

// Until there are some of the size the game draws with.
static void DropSharedTargets() {
  {
    const std::unique_lock lock(reflection_distance.mutex);
    reflection_distance.current = {};
  }
  const std::unique_lock lock(glass_views.mutex);
  glass_views.current = {};
}

static void CaptureSurfaces(reshade::api::device* device, std::span<const reshade::api::resource_view> views) {
  if (mode == 0.f || views.size() != SURFACE_FORMATS.size()) return;
  {
    const std::shared_lock lock(surfaces.mutex);
    if (std::ranges::equal(views, surfaces.views, {}, &reshade::api::resource_view::handle)) return;
  }
  std::array<reshade::api::resource, SURFACE_FORMATS.size()> resources;
  for (size_t index = 0; index < views.size(); ++index) {
    if (views[index].handle == 0) return;
    resources[index] = device->get_resource_from_view(views[index]);
    if (resources[index].handle == 0) return;
    if (device->get_resource_desc(resources[index]).texture.format != SURFACE_FORMATS[index]) return;
  }
  const auto desc = device->get_resource_desc(resources[0]);
  const Size shared_size = [] {
    const std::shared_lock lock(reflection_distance.mutex);
    return reflection_distance.current.size;
  }();
  if (shared_size != Size{} && shared_size != Size{desc.texture.width, desc.texture.height}) {
    DropSharedTargets();
  }
  const std::unique_lock lock(surfaces.mutex);
  std::ranges::transform(views, surfaces.views.begin(), &reshade::api::resource_view::handle);
  for (size_t index = 0; index < SURFACE_COUNT; ++index) {
    surfaces.resources[index] = reinterpret_cast<ID3D12Resource*>(resources[index].handle);
  }
}

static void OnBindRenderTargets(reshade::api::command_list* cmd_list, uint32_t count,
                                const reshade::api::resource_view* views, reshade::api::resource_view /*dsv*/) {
  if (count != SURFACE_FORMATS.size() || cmd_list->get_device()->get_api() != reshade::api::device_api::d3d12) return;
  CaptureSurfaces(cmd_list->get_device(), std::span(views, count));
}

static void OnBeginRenderPass(reshade::api::command_list* cmd_list, uint32_t count,
                              const reshade::api::render_pass_render_target_desc* targets,
                              const reshade::api::render_pass_depth_stencil_desc* /*depth_stencil*/) {
  if (count != SURFACE_FORMATS.size() || cmd_list->get_device()->get_api() != reshade::api::device_api::d3d12) return;
  std::array<reshade::api::resource_view, SURFACE_FORMATS.size()> views;
  for (size_t index = 0; index < views.size(); ++index) {
    views[index] = targets[index].view;
  }
  CaptureSurfaces(cmd_list->get_device(), views);
}

static void Release(Feature* feature) {
  if (feature->handle != nullptr) {
    state.ngx.release_feature(feature->handle);
  }
  if (feature->parameters != nullptr) {
    state.ngx.destroy_parameters(feature->parameters);
  }
  *feature = {};
}

static void RetireCurrent() {
  DropSharedTargets();
  if (state.current.parameters == nullptr) return;
  state.current.retired_frame = pipeline_tracking::frame_index.load();
  state.retired.push_back(std::move(state.current));
  state.current = {};
}

// The caller holds the lock.
static std::optional<std::string> CreatePasses(ID3D12Device* device) {
  if (const auto error = ngx::Load(&state.ngx); error.has_value()) return error;
  NVSDK_NGX_Parameter* capabilities = nullptr;
  int is_available = 0;
  if (NVSDK_NGX_SUCCEED(state.ngx.get_capabilities(&capabilities)) && capabilities != nullptr) {
    capabilities->Get(NVSDK_NGX_Parameter_SuperSamplingDenoising_Available, &is_available);
    state.ngx.destroy_parameters(capabilities);
  }
  if (is_available == 0) return "not available, is nvngx_dlssd.dll in the game folder?";

  const std::array<D3D12_DESCRIPTOR_RANGE, 6> ranges = {{
      {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV, .NumDescriptors = READ_COUNT},
      {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV,
       .NumDescriptors = INPUT_COUNT,
       .OffsetInDescriptorsFromTableStart = READ_COUNT},
      {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
       .NumDescriptors = OUTPUT_READ_COUNT,
       .BaseShaderRegister = READ_COUNT,
       .OffsetInDescriptorsFromTableStart = OUTPUT_DESCRIPTOR_OFFSET},
      {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV,
       .NumDescriptors = 1,
       .BaseShaderRegister = INPUT_COUNT,
       .OffsetInDescriptorsFromTableStart = OUTPUT_DESCRIPTOR_OFFSET + OUTPUT_READ_COUNT},
      // The still image, the glass and the weapon.
      {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV,
       .NumDescriptors = 1 + (HISTORY_KIND_COUNT * HISTORY_COUNT),
       .BaseShaderRegister = STILL_IMAGE_REGISTER,
       .OffsetInDescriptorsFromTableStart = OUTPUT_DESCRIPTOR_OFFSET + OUTPUT_READ_COUNT + 1},
      {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV,
       .NumDescriptors = GUIDE_FORMATS.size(),
       .BaseShaderRegister = GUIDE_REGISTER,
       .OffsetInDescriptorsFromTableStart = GUIDE_DESCRIPTOR_OFFSET},
  }};
  std::array<D3D12_ROOT_PARAMETER, 4> root_parameters = {};
  root_parameters[0] = {
      .ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS,
      .Constants = {.Num32BitValues = CONSTANT_COUNT},
  };
  root_parameters[1] = {
      .ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,
      .DescriptorTable = {.NumDescriptorRanges = static_cast<UINT>(ranges.size()), .pDescriptorRanges = ranges.data()},
  };
  root_parameters[2] = {
      .ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV,
      .Descriptor = {.ShaderRegister = DISTANCE_BUFFER_REGISTER},
  };
  root_parameters[3] = {
      .ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV,
      .Descriptor = {.ShaderRegister = GUIDE_BUFFER_REGISTER},
  };
  const D3D12_ROOT_SIGNATURE_DESC signature_desc = {
      .NumParameters = static_cast<UINT>(root_parameters.size()),
      .pParameters = root_parameters.data(),
  };
  ComPtr<ID3DBlob> serialized;
  ComPtr<ID3DBlob> error;
  if (FAILED(D3D12SerializeRootSignature(&signature_desc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &error))
      || FAILED(device->CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(),
                                            IID_PPV_ARGS(&state.root_signature)))) {
    return "could not create the root signature";
  }
  D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline_desc = {
      .pRootSignature = state.root_signature.Get(),
      .CS = {.pShaderBytecode = __rr_inputs.data(), .BytecodeLength = __rr_inputs.size()},
  };
  if (FAILED(device->CreateComputePipelineState(&pipeline_desc, IID_PPV_ARGS(&state.input_pipeline)))) {
    return "could not create the input pipeline";
  }
  pipeline_desc.CS = {.pShaderBytecode = __rr_glass.data(), .BytecodeLength = __rr_glass.size()};
  if (FAILED(device->CreateComputePipelineState(&pipeline_desc, IID_PPV_ARGS(&state.glass_pipeline)))) {
    return "could not create the glass pipeline";
  }
  pipeline_desc.CS = {.pShaderBytecode = __rr_output.data(), .BytecodeLength = __rr_output.size()};
  if (FAILED(device->CreateComputePipelineState(&pipeline_desc, IID_PPV_ARGS(&state.output_pipeline)))) {
    return "could not create the output pipeline";
  }
  const D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {
      .Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
      .NumDescriptors = DESCRIPTOR_COUNT * DESCRIPTOR_SET_COUNT,
      .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE,
  };
  if (FAILED(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&state.heap)))) {
    return "could not create the descriptor heap";
  }
  return std::nullopt;
}

static bool CreateTexture(ID3D12Device* device, const Size& size, DXGI_FORMAT format, D3D12_RESOURCE_STATES initial_state,
                          ComPtr<ID3D12Resource>* texture) {
  const D3D12_HEAP_PROPERTIES heap_properties = {.Type = D3D12_HEAP_TYPE_DEFAULT};
  const D3D12_RESOURCE_DESC desc = {
      .Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
      .Width = size[0],
      .Height = size[1],
      .DepthOrArraySize = 1,
      .MipLevels = 1,
      .Format = format,
      .SampleDesc = {.Count = 1},
      .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
  };
  return SUCCEEDED(device->CreateCommittedResource(&heap_properties, D3D12_HEAP_FLAG_NONE, &desc, initial_state, nullptr,
                                                   IID_PPV_ARGS(texture->ReleaseAndGetAddressOf())));
}

static bool CreateBuffer(ID3D12Device* device, uint64_t byte_size, ComPtr<ID3D12Resource>* buffer) {
  const D3D12_HEAP_PROPERTIES heap_properties = {.Type = D3D12_HEAP_TYPE_DEFAULT};
  const D3D12_RESOURCE_DESC desc = {
      .Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
      .Width = byte_size,
      .Height = 1,
      .DepthOrArraySize = 1,
      .MipLevels = 1,
      .SampleDesc = {.Count = 1},
      .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
      .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
  };
  return SUCCEEDED(device->CreateCommittedResource(&heap_properties, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COMMON,
                                                   nullptr, IID_PPV_ARGS(buffer->ReleaseAndGetAddressOf())));
}

static std::optional<std::string> CreateCurrent(ID3D12Device* device, ID3D12GraphicsCommandList* cmd_list,
                                                const Size& render_size, const Size& output_size,
                                                bool is_motion_at_render_size, const NVSDK_NGX_Parameter* game_parameters) {
  auto& feature = state.current;
  feature.render_size = render_size;
  feature.output_size = output_size;
  feature.model = model;
  if (NVSDK_NGX_FAILED(state.ngx.allocate_parameters(&feature.parameters)) || feature.parameters == nullptr) {
    feature.parameters = nullptr;
    return "no NGX parameters";
  }
  const D3D12_HEAP_PROPERTIES heap_properties = {.Type = D3D12_HEAP_TYPE_DEFAULT};
  for (size_t index = 0; index < INPUT_COUNT; ++index) {
    if (!CreateTexture(device, render_size, INPUT_FORMATS[index], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                       &feature.inputs[index])) {
      return "could not create a texture";
    }
  }
  // One more, for what is outside of the image: the game may draw larger ones before this one is replaced.
  if (!CreateBuffer(device, ((static_cast<uint64_t>(render_size[0]) * render_size[1]) + 1) * sizeof(uint32_t),
                    &feature.reflection_distance)) {
    return "could not create a buffer";
  }
  if (!CreateTexture(device, output_size, TEXTURE_FORMAT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, &feature.output)) {
    return "could not create the output texture";
  }
  for (size_t index = 0; index < HISTORY_COUNT; ++index) {
    if (!CreateTexture(device, render_size, TEXTURE_FORMAT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, &feature.glass_history[index])
        || !CreateTexture(device, render_size, TEXTURE_FORMAT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, &feature.steady_glass[index])
        || !CreateTexture(device, output_size, WEAPON_FORMAT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                          &feature.weapon_history[index])) {
      return "could not create a history";
    }
  }
  const D3D12_DESCRIPTOR_HEAP_DESC view_heap_desc = {
      .Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV,
      .NumDescriptors = static_cast<UINT>(GLASS_FORMATS.size()),
  };
  if (FAILED(device->CreateDescriptorHeap(&view_heap_desc, IID_PPV_ARGS(&feature.glass_views)))) {
    return "could not create the glass views";
  }
  std::array<D3D12_CPU_DESCRIPTOR_HANDLE, GLASS_FORMATS.size()> views;
  for (size_t index = 0; index < GLASS_FORMATS.size(); ++index) {
    const D3D12_RESOURCE_DESC glass_desc = {
        .Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
        .Width = render_size[0],
        .Height = render_size[1],
        .DepthOrArraySize = 1,
        .MipLevels = 1,
        .Format = GLASS_FORMATS[index],
        .SampleDesc = {.Count = 1},
        .Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
    };
    const D3D12_CLEAR_VALUE clear_value = {.Format = GLASS_FORMATS[index]};
    if (FAILED(device->CreateCommittedResource(&heap_properties, D3D12_HEAP_FLAG_NONE, &glass_desc,
                                               D3D12_RESOURCE_STATE_RENDER_TARGET, &clear_value,
                                               IID_PPV_ARGS(&feature.glass[index])))) {
      return "could not create a glass texture";
    }
    views[index] = feature.glass_views->GetCPUDescriptorHandleForHeapStart();
    views[index].ptr += index * device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    device->CreateRenderTargetView(feature.glass[index].Get(), nullptr, views[index]);
  }
  // Compute queues cannot clear them.
  if (cmd_list->GetType() == D3D12_COMMAND_LIST_TYPE_DIRECT) {
    for (const auto& view : views) {
      cmd_list->ClearRenderTargetView(view, NO_GLASS.data(), 0, nullptr);
    }
    const std::unique_lock lock(glass_views.mutex);
    glass_views.current = {.color = views[0], .motion = views[1], .size = render_size};
  }

  int game_flags = NVSDK_NGX_DLSS_Feature_Flags_DepthInverted;
  game_parameters->Get(NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags, &game_flags);
  int flags = NVSDK_NGX_DLSS_Feature_Flags_IsHDR | NVSDK_NGX_DLSS_Feature_Flags_AutoExposure
              | (game_flags & (NVSDK_NGX_DLSS_Feature_Flags_DepthInverted | NVSDK_NGX_DLSS_Feature_Flags_MVJittered));
  if (is_motion_at_render_size) {
    flags |= NVSDK_NGX_DLSS_Feature_Flags_MVLowRes;
  }
  int quality = NVSDK_NGX_PerfQuality_Value_MaxQuality;
  game_parameters->Get(NVSDK_NGX_Parameter_PerfQualityValue, &quality);

  auto* parameters = feature.parameters;
  parameters->Set(NVSDK_NGX_Parameter_CreationNodeMask, 1u);
  parameters->Set(NVSDK_NGX_Parameter_VisibilityNodeMask, 1u);
  parameters->Set(NVSDK_NGX_Parameter_Width, render_size[0]);
  parameters->Set(NVSDK_NGX_Parameter_Height, render_size[1]);
  parameters->Set(NVSDK_NGX_Parameter_OutWidth, output_size[0]);
  parameters->Set(NVSDK_NGX_Parameter_OutHeight, output_size[1]);
  parameters->Set(NVSDK_NGX_Parameter_PerfQualityValue, quality);
  parameters->Set(NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags, flags);
  parameters->Set(NVSDK_NGX_Parameter_DLSS_Enable_Output_Subrects, 0);
  // Otherwise NGX keeps its memory.
  parameters->Set(NVSDK_NGX_Parameter_FreeMemOnReleaseFeature, 1);
  parameters->Set(NVSDK_NGX_Parameter_DLSS_Denoise_Mode, static_cast<int>(NVSDK_NGX_DLSS_Denoise_Mode_DLUnified));
  parameters->Set(NVSDK_NGX_Parameter_DLSS_Roughness_Mode, static_cast<unsigned int>(NVSDK_NGX_DLSS_Roughness_Mode_Packed));
  parameters->Set(NVSDK_NGX_Parameter_Use_HW_Depth, static_cast<unsigned int>(NVSDK_NGX_DLSS_Depth_Type_HW));
  const unsigned int preset = MODELS[std::min(static_cast<size_t>(model), MODELS.size() - 1)].preset;
  for (const char* name : {
           NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_DLAA,
           NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_Quality,
           NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_Balanced,
           NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_Performance,
           NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_UltraPerformance,
           NVSDK_NGX_Parameter_RayReconstruction_Hint_Render_Preset_UltraQuality,
       }) {
    parameters->Set(name, preset);
  }
  const auto result = state.ngx.create_feature(cmd_list, NVSDK_NGX_Feature_RayReconstruction, parameters, &feature.handle);
  if (NVSDK_NGX_FAILED(result) || feature.handle == nullptr) {
    feature.handle = nullptr;
    return std::format("not created, {:#010x}", static_cast<uint32_t>(result));
  }
  state.needs_reset = true;
  {
    const std::unique_lock lock(reflection_distance.mutex);
    reflection_distance.current = {
        .gpu_address = feature.reflection_distance->GetGPUVirtualAddress(),
        .size = render_size,
    };
  }
  Log(std::format("created: {} x {} to {} x {}, quality {}, flags {:#x}", render_size[0], render_size[1], output_size[0],
                  output_size[1], quality, flags));
  return std::nullopt;
}

static void Transition(ID3D12GraphicsCommandList* cmd_list, std::span<const ComPtr<ID3D12Resource>> textures,
                       D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
  std::array<D3D12_RESOURCE_BARRIER, INPUT_COUNT> barriers;
  for (size_t index = 0; index < textures.size(); ++index) {
    barriers[index] = {
        .Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
        .Transition = {
            .pResource = textures[index].Get(),
            .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
            .StateBefore = before,
            .StateAfter = after,
        },
    };
  }
  cmd_list->ResourceBarrier(static_cast<UINT>(textures.size()), barriers.data());
}

// Returns whether it did the game's DLSS call. DLSS replaces the list's state.
template <typename EvaluateFunction>
static bool Evaluate(EvaluateFunction evaluate, ID3D12GraphicsCommandList* cmd_list, const NVSDK_NGX_Parameter* game_parameters,
                     ID3D12Resource* distortion, ID3D12Resource* exposure, const Camera& camera, bool is_still) {
  const uint64_t frame = pipeline_tracking::frame_index.load();
  const std::unique_lock lock(state.mutex);
  if (!state.retired.empty()) {
    std::erase_if(state.retired, [frame](Feature& feature) {
      if (frame - feature.retired_frame < ngx::RETIRED_FRAME_COUNT) return false;
      Release(&feature);
      return true;
    });
  }
  if (mode == 0.f) {
    RetireCurrent();
    state.needs_reset = true;
    state.has_failed = false;
    state.status = "Off";
    return false;
  }
  if (state.has_failed || cmd_list == nullptr || game_parameters == nullptr) return false;

  ID3D12Resource* color = nullptr;
  ID3D12Resource* output = nullptr;
  ID3D12Resource* depth = nullptr;
  ID3D12Resource* motion = nullptr;
  game_parameters->Get(NVSDK_NGX_Parameter_Color, &color);
  game_parameters->Get(NVSDK_NGX_Parameter_Output, &output);
  game_parameters->Get(NVSDK_NGX_Parameter_Depth, &depth);
  game_parameters->Get(NVSDK_NGX_Parameter_MotionVectors, &motion);
  if (color == nullptr || output == nullptr || depth == nullptr || motion == nullptr) return false;
  const Size render_size = ngx::GetSize(color);
  const Size output_size = ngx::GetSize(output);

  std::array<ComPtr<ID3D12Resource>, SURFACE_COUNT> surface_textures;
  {
    const std::shared_lock surfaces_lock(surfaces.mutex);
    surface_textures = surfaces.resources;
  }
  for (const auto& texture : surface_textures) {
    // They follow once the game draws to them.
    if (texture == nullptr || ngx::GetSize(texture.Get()) != render_size) {
      state.status = "Waiting for the surfaces";
      state.needs_reset = true;
      if (state.current.render_size != render_size) {
        RetireCurrent();
      }
      // New textures may be drawn through views like those of the old ones.
      const std::unique_lock surfaces_lock(surfaces.mutex);
      surfaces.views = {};
      return false;
    }
  }

  const auto fail = [](const std::string& message) {
    state.has_failed = true;
    state.status = "Failed: " + message;
    Log(message, reshade::log::level::warning);
    return false;
  };
  ComPtr<ID3D12Device> device;
  if (FAILED(cmd_list->GetDevice(IID_PPV_ARGS(&device)))) return fail("no device");
  if (state.heap == nullptr) {
    if (const auto error = CreatePasses(device.Get()); error.has_value()) return fail(*error);
  }
  if (state.current.render_size != render_size || state.current.output_size != output_size || state.current.model != model) {
    RetireCurrent();
    if (!state.retired.empty()) {
      // Each takes about a gigabyte at 4K. What the game loads while there is none left stays in system memory for long.
      state.status = "Switching";
      return false;
    }
    if (const auto error = CreateCurrent(device.Get(), cmd_list, render_size, output_size,
                                         ngx::GetSize(motion) == render_size, game_parameters);
        error.has_value()) {
      RetireCurrent();
      return fail(*error);
    }
  }

  auto& feature = state.current;
  if (is_still && feature.still_image == nullptr
      && !CreateTexture(device.Get(), output_size, TEXTURE_FORMAT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, &feature.still_image)) {
    return fail("could not create the still image");
  }
  feature.still_image_count = (is_still ? std::min(feature.still_image_count + 1, MAX_STILL_IMAGES) : 0);
  const uint32_t wanted_guides = GetGuides();
  for (size_t index = 0; index < GUIDE_FORMATS.size(); ++index) {
    if ((wanted_guides & (1u << index)) == 0 || feature.guides[index] != nullptr) continue;
    if (!CreateTexture(device.Get(), render_size, GUIDE_FORMATS[index], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                       &feature.guides[index])) {
      return fail("could not create a guide");
    }
  }
  if (wanted_guides != 0 && feature.guide_buffer == nullptr) {
    const uint64_t pixel_count = (static_cast<uint64_t>(render_size[0]) * render_size[1]) + 1;
    if (!CreateBuffer(device.Get(), GUIDE_HEADER_SIZE + (pixel_count * GUIDE_PIXEL_SIZE), &feature.guide_buffer)) {
      return fail("could not create the guide buffer");
    }
    const std::unique_lock distance_lock(reflection_distance.mutex);
    reflection_distance.current.guide_address = feature.guide_buffer->GetGPUVirtualAddress();
  }
  const uint32_t guides = (feature.guide_buffer != nullptr ? wanted_guides : 0u);
  state.descriptor_set = (state.descriptor_set + 1) % DESCRIPTOR_SET_COUNT;
  const UINT stride = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  const size_t heap_offset = state.descriptor_set * DESCRIPTOR_COUNT * stride;
  auto cpu_handle = state.heap->GetCPUDescriptorHandleForHeapStart();
  cpu_handle.ptr += heap_offset;
  for (auto* texture : {surface_textures[0].Get(), surface_textures[1].Get(), surface_textures[2].Get(), color}) {
    device->CreateShaderResourceView(texture, nullptr, cpu_handle);
    cpu_handle.ptr += stride;
  }
  constexpr D3D12_SHADER_RESOURCE_VIEW_DESC EMPTY_VIEW = {
      .Format = TEXTURE_FORMAT,
      .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
      .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
      .Texture2D = {.MipLevels = 1},
  };
  // Drawn to since it was last emptied. Not used with what earlier frames may have left there.
  const uint64_t drawn_frame = glass_drawn_frame.load();
  const bool is_glass_drawn = drawn_frame > feature.glass_frame;
  const bool has_glass = is_glass_drawn && drawn_frame == frame && feature.glass_frame + 1 == frame && exposure != nullptr
                         && !has_depth_of_field.load();
  if (has_glass && feature.shown_glass[0] == nullptr) {
    for (auto& texture : feature.shown_glass) {
      if (!CreateTexture(device.Get(), output_size, TEXTURE_FORMAT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, &texture)) {
        return fail("could not create the glass");
      }
    }
  }
  for (auto* texture : {distortion, feature.glass[0].Get(), exposure, feature.glass[1].Get()}) {
    device->CreateShaderResourceView(texture, (texture == nullptr ? &EMPTY_VIEW : nullptr), cpu_handle);
    cpu_handle.ptr += stride;
  }
  for (const auto& input : feature.inputs) {
    device->CreateUnorderedAccessView(input.Get(), nullptr, nullptr, cpu_handle);
    cpu_handle.ptr += stride;
  }
  for (auto* texture : {feature.output.Get(), depth, motion}) {
    const bool is_typeless = texture->GetDesc().Format == DXGI_FORMAT_R32G8X24_TYPELESS;
    device->CreateShaderResourceView(texture, (is_typeless ? &DEPTH_VIEW : nullptr), cpu_handle);
    cpu_handle.ptr += stride;
  }
  device->CreateUnorderedAccessView(output, nullptr, nullptr, cpu_handle);
  cpu_handle.ptr += stride;
  constexpr D3D12_UNORDERED_ACCESS_VIEW_DESC NO_TEXTURE = {
      .Format = TEXTURE_FORMAT,
      .ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D,
  };
  device->CreateUnorderedAccessView(feature.still_image.Get(), nullptr,
                                    (feature.still_image == nullptr ? &NO_TEXTURE : nullptr), cpu_handle);
  for (const auto* history : {&feature.glass_history, &feature.weapon_history, &feature.steady_glass, &feature.shown_glass}) {
    for (size_t index = 0; index < HISTORY_COUNT; ++index) {
      cpu_handle.ptr += stride;
      auto* texture = (*history)[(frame + index) % HISTORY_COUNT].Get();
      device->CreateUnorderedAccessView(texture, nullptr, (texture == nullptr ? &NO_TEXTURE : nullptr), cpu_handle);
    }
  }
  for (size_t index = 0; index < GUIDE_FORMATS.size(); ++index) {
    cpu_handle.ptr += stride;
    const D3D12_UNORDERED_ACCESS_VIEW_DESC no_guide = {
        .Format = GUIDE_FORMATS[index],
        .ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D,
    };
    auto* texture = feature.guides[index].Get();
    device->CreateUnorderedAccessView(texture, nullptr, (texture == nullptr ? &no_guide : nullptr), cpu_handle);
  }
  auto gpu_handle = state.heap->GetGPUDescriptorHandleForHeapStart();
  gpu_handle.ptr += heap_offset;
  // The game leaves that to this, see lighting_fixes.hpp.
  std::array<float, 2> near_blur = {};
  if (const auto& [start, end] = camera.near_blur; end > start && UsesRawLight()) {
    near_blur = {1.f / (end - start), start / (end - start)};
  }
  // Identity keeps them in view space.
  std::array<std::array<float, 4>, 3> normal_to_world = {{{1.f, 0.f, 0.f, 0.f}, {0.f, 1.f, 0.f, 0.f}, {0.f, 0.f, 1.f, 0.f}}};
  if (world_normals != 0.f) {
    // Row vectors: the rows of the view's rotation turn a view space direction back.
    for (size_t row = 0; row < normal_to_world.size(); ++row) {
      normal_to_world[row] = {camera.world_to_view[row * 4], camera.world_to_view[(row * 4) + 1],
                              camera.world_to_view[(row * 4) + 2], 0.f};
    }
  }
  std::array<float, 2> jitter = {};
  game_parameters->Get(NVSDK_NGX_Parameter_Jitter_Offset_X, jitter.data());
  game_parameters->Get(NVSDK_NGX_Parameter_Jitter_Offset_Y, &jitter[1]);
  int reset = 0;
  game_parameters->Get(NVSDK_NGX_Parameter_Reset, &reset);
  const bool is_reset = reset != 0 || std::exchange(state.needs_reset, false);
  if (is_reset) {
    feature.weapon_history_frame = 0;
    feature.glass_history_frame = 0;
    feature.shown_glass_frame = 0;
  }
  const auto run_pass = [&](ID3D12PipelineState* pipeline, const Size& size) {
    cmd_list->SetDescriptorHeaps(1, state.heap.GetAddressOf());
    cmd_list->SetComputeRootSignature(state.root_signature.Get());
    cmd_list->SetPipelineState(pipeline);
    const Constants constants = {
        .size = size,
        .frame = static_cast<uint32_t>(frame),
        .still_weight = (feature.still_image_count == 0 ? 0.f : 1.f / static_cast<float>(feature.still_image_count)),
        .view_tangents = {1.f / camera.view_to_clip[0], 1.f / camera.view_to_clip[5]},
        .has_glass = (has_glass ? 1u : 0u),
        .has_glass_history = (feature.glass_history_frame + 1 == frame ? 1u : 0u),
        .render_size = render_size,
        .depth_scale = camera.view_to_clip[14],
        .depth_offset = camera.view_to_clip[10],
        .has_weapon_history = (feature.weapon_history_frame + 1 == frame ? 1u : 0u),
        .near_blur = near_blur,
        .has_shown_glass = (feature.shown_glass_frame + 1 == frame ? 1u : 0u),
        .jitter = jitter,
        .sky_reflection_distance = (every_reflection_distance != 0.f ? SKY_REFLECTION_DISTANCE : 0.f),
        .guides = guides,
        .normal_to_world = normal_to_world,
        .has_specular_fit = (specular_fit != 0.f ? 1u : 0u),
    };
    cmd_list->SetComputeRoot32BitConstants(0, CONSTANT_COUNT, &constants, 0);
    cmd_list->SetComputeRootDescriptorTable(1, gpu_handle);
    cmd_list->SetComputeRootUnorderedAccessView(2, feature.reflection_distance->GetGPUVirtualAddress());
    // A root view needs a valid address; the shader reads the guides only when it writes one.
    cmd_list->SetComputeRootUnorderedAccessView(
        3, (guides != 0 ? feature.guide_buffer : feature.reflection_distance)->GetGPUVirtualAddress());
    cmd_list->Dispatch((size[0] + GROUP_SIZE - 1) / GROUP_SIZE, (size[1] + GROUP_SIZE - 1) / GROUP_SIZE, 1);
  };

  // For the reflection distance, glass and weapon written before; the game leaves its surfaces readable.
  const D3D12_RESOURCE_BARRIER written_barrier = {.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV};
  cmd_list->ResourceBarrier(1, &written_barrier);
  const auto transition_guides = [&](D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    for (size_t index = 0; index < GUIDE_FORMATS.size(); ++index) {
      if ((guides & (1u << index)) != 0) Transition(cmd_list, std::span(feature.guides).subspan(index, 1), before, after);
    }
  };
  transition_guides(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  Transition(cmd_list, feature.inputs, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  if (is_glass_drawn) {
    Transition(cmd_list, feature.glass, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  }
  run_pass(state.input_pipeline.Get(), render_size);
  if (has_glass) {
    feature.glass_history_frame = frame;
    cmd_list->ResourceBarrier(1, &written_barrier);
    run_pass(state.glass_pipeline.Get(), output_size);
    feature.shown_glass_frame = frame;
  }
  Transition(cmd_list, feature.inputs, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  transition_guides(D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

  const auto get_input = [&feature](Input input) { return feature.inputs[static_cast<size_t>(input)].Get(); };
  auto* parameters = feature.parameters;
  parameters->Set(NVSDK_NGX_Parameter_Color, get_input(Input::LINEAR_COLOR));
  parameters->Set(NVSDK_NGX_Parameter_Output, feature.output.Get());
  parameters->Set(NVSDK_NGX_Parameter_Depth, depth);
  parameters->Set(NVSDK_NGX_Parameter_MotionVectors, motion);
  parameters->Set(NVSDK_NGX_Parameter_DiffuseAlbedo, get_input(Input::DIFFUSE_ALBEDO));
  parameters->Set(NVSDK_NGX_Parameter_SpecularAlbedo, get_input(Input::SPECULAR_ALBEDO));
  parameters->Set(NVSDK_NGX_Parameter_GBuffer_Normals, get_input(Input::NORMAL_ROUGHNESS));
  parameters->Set(NVSDK_NGX_Parameter_GBuffer_Roughness, get_input(Input::NORMAL_ROUGHNESS));
  state.camera = camera;
  parameters->Set(NVSDK_NGX_Parameter_DLSSD_SpecularHitDistance, get_input(Input::REFLECTION_DISTANCE));
  // The parameters stay from frame to frame: one switched off has to be taken away.
  for (const auto& [index, name] : {std::pair{BEFORE_TRANSPARENCY_GUIDE, NVSDK_NGX_Parameter_DLSSD_ColorBeforeTransparency},
                                     std::pair{DEPTH_OF_FIELD_GUIDE, NVSDK_NGX_Parameter_DLSSD_DepthOfFieldGuide}}) {
    parameters->Set(name, ((guides & (1u << index)) != 0 ? feature.guides[index].Get() : nullptr));
  }
  parameters->Set(NVSDK_NGX_Parameter_DLSS_WORLD_TO_VIEW_MATRIX, static_cast<void*>(state.camera.world_to_view.data()));
  parameters->Set(NVSDK_NGX_Parameter_DLSS_VIEW_TO_CLIP_MATRIX, static_cast<void*>(state.camera.view_to_clip.data()));
  parameters->Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, render_size[0]);
  parameters->Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, render_size[1]);
  parameters->Set(NVSDK_NGX_Parameter_DLSS_Pre_Exposure, 1.f);
  parameters->Set(NVSDK_NGX_Parameter_DLSS_Exposure_Scale, 1.f);
  for (const char* name : {NVSDK_NGX_Parameter_Jitter_Offset_X, NVSDK_NGX_Parameter_Jitter_Offset_Y,
                           NVSDK_NGX_Parameter_MV_Scale_X, NVSDK_NGX_Parameter_MV_Scale_Y}) {
    float value = 0.f;
    game_parameters->Get(name, &value);
    parameters->Set(name, value);
  }
  parameters->Set(NVSDK_NGX_Parameter_Reset, (is_reset ? 1 : 0));

  const auto result = evaluate(cmd_list, feature.handle, parameters, nullptr);
  if (is_glass_drawn) {
    Transition(cmd_list, feature.glass, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    auto view = feature.glass_views->GetCPUDescriptorHandleForHeapStart();
    for (size_t index = 0; index < GLASS_FORMATS.size(); ++index) {
      cmd_list->ClearRenderTargetView(view, NO_GLASS.data(), 0, nullptr);
      view.ptr += device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    }
  }
  feature.glass_frame = frame;
  if (NVSDK_NGX_FAILED(result)) return fail(std::format("evaluation failed, {:#010x}", static_cast<uint32_t>(result)));

  const std::span output_texture(std::addressof(feature.output), 1);
  Transition(cmd_list, output_texture, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  // For the glass.
  cmd_list->ResourceBarrier(1, &written_barrier);
  run_pass(state.output_pipeline.Get(), output_size);
  feature.weapon_history_frame = frame;
  Transition(cmd_list, output_texture, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  // For the game's output and the still image.
  const D3D12_RESOURCE_BARRIER barrier = {.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV};
  cmd_list->ResourceBarrier(1, &barrier);
  if (active_frame.exchange(frame) == 0) {
    Log("in use");
  }
  state.status = std::format("On, {} x {} to {} x {}", render_size[0], render_size[1], output_size[0], output_size[1]);
  return true;
}

static void OnDestroyDevice(reshade::api::device* device) {
  if (device->get_api() != reshade::api::device_api::d3d12) return;
  {
    const std::unique_lock lock(surfaces.mutex);
    surfaces.views = {};
    surfaces.resources = {};
  }
  const std::unique_lock lock(state.mutex);
  {
    const std::unique_lock distance_lock(reflection_distance.mutex);
    reflection_distance.current = {};
  }
  {
    const std::unique_lock glass_lock(glass_views.mutex);
    glass_views.current = {};
  }
  // The game may have shut NGX down already, with all of its features.
  state.current = {};
  state.retired.clear();
  state.root_signature.Reset();
  state.input_pipeline.Reset();
  state.glass_pipeline.Reset();
  state.output_pipeline.Reset();
  state.heap.Reset();
  state.needs_reset = true;
  active_frame = 0;
}

static renodx::utils::settings::Settings settings = {
    new renodx::utils::settings::Setting{
        .key = "RayReconstruction",
        .binding = &mode,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 0.f,
        .label = "DLSS ray reconstruction",
        .section = menu::RENDERING,
        .tooltip = "Replaces DLSS super resolution and the game's denoiser with a neural denoiser, for sharper and faster\n"
                   "reacting ray traced light and reflections.\n"
                   "Needs DLSS in the game's settings and nvngx_dlssd.dll in the game folder.",
        .is_global = true,
    },
    new renodx::utils::settings::Setting{
        .key = "RayReconstructionModel",
        .binding = &model,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 0.f,
        .label = "Ray reconstruction model",
        .section = menu::RENDERING,
        .tooltip = ngx::GetTooltip("Ray reconstruction models:", MODELS)
                   + "\n\nA nvngx_dlssd.dll without the model uses its own default.",
        .labels = ngx::GetLabels(MODELS),
        .is_global = true,
    },
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::CUSTOM,
        .section = menu::RENDERING,
        .on_draw = [] {
          if (mode != 0.f) {
            ImGui::TextDisabled("%s", MODELS[std::min(static_cast<size_t>(model), MODELS.size() - 1)].description.c_str());
            if (is_dlss_off != nullptr && is_dlss_off()) {
              ImGui::TextUnformatted("Not in use: DLSS is off in the game's video settings");
              return false;
            }
            const std::shared_lock lock(state.mutex);
            ImGui::TextUnformatted(state.status.c_str());
          }
          return false;
        },
    },
    new renodx::utils::settings::Setting{
        .key = "WaterReflectionDistance",
        .binding = &water_reflection_distance,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 0.f,
        .label = "Water reflection distance",
        .section = menu::FIXES,
        .tooltip = "Ray reconstruction learns how far away what water reflects is, instead of keeping the distance of the\n"
                   "ground under the water. Needs ray reconstruction, and for all of the water the Water reflection fix.",
        .is_global = true,
    },
    new renodx::utils::settings::Setting{
        .key = "ColorBeforeTransparency",
        .binding = &color_before_transparency,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 0.f,
        .label = "Image without smoke for ray reconstruction",
        .section = menu::FIXES,
        .tooltip = "Ray reconstruction gets the image before smoke, dust and glass, against smearing and ghosting.\n"
                   "Models E and F. With model F the tint of scope lenses can lag behind when turning.",
        .is_global = true,
    },
};

static void Attach() {
  reshade::register_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(OnBindRenderTargets);
  reshade::register_event<reshade::addon_event::begin_render_pass>(OnBeginRenderPass);
  reshade::register_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
}

static void Detach() {
  reshade::unregister_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(OnBindRenderTargets);
  reshade::unregister_event<reshade::addon_event::begin_render_pass>(OnBeginRenderPass);
  reshade::unregister_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
}

}  // namespace metroexodus::ray_reconstruction
