/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 *
 * Metro Exodus Enhanced Edition: what the game gives to DLSS.
 *
 * History reset: the game has a reset flag for DLSS but never sets it, so the
 * old image bleeds into the new one after a camera cut. A cut shows in the
 * camera's view matrix.
 *
 * Heat haze shows a pixel what lies next to it, with the motion vectors of the
 * pixel itself. Those of hands and people near the camera shake, as the game
 * works out their previous place with too few digits far from the origin of a
 * level. Better ones are built from the game's render targets just before DLSS
 * runs.
 *
 * Precision: the image DLSS gets is compressed into 11 bit floats, and expanded
 * again afterwards, where the steps become several percent wide in highlights.
 * The render target is created with 16 bit floats instead.
 *
 * Wind: some vertex shaders leave the wind out of the previous position, or use
 * this frame's wind for it, so their motion vectors are wrong. They are replaced
 * when their pipelines are created.
 *
 * All addresses belong to one exact build of the game. Nothing is read or
 * patched in any other.
 */

#pragma once

#include <windows.h>
#include <d3d11.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <nvsdk_ngx.h>
#include <nvsdk_ngx_defs.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <format>
#include <optional>
#include <shared_mutex>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <deps/imgui/imgui.h>
#include <embed/shaders.h>
#include <include/reshade.hpp>

#include "../../utils/detour.hpp"
#include "../../utils/hash.hpp"
#include "../../utils/settings.hpp"
#include "./dlss/wind_shaders.h"
#include "./dlss_view.hpp"
#include "./menu.hpp"
#include "./pipeline_tracking.hpp"
#include "./ray_reconstruction.hpp"
#include "./super_resolution.hpp"

#pragma comment(lib, "d3d12.lib")

namespace metroexodus::dlss {

using Microsoft::WRL::ComPtr;

constexpr DWORD GAME_TIMESTAMP = 0x6A9046B0;

constexpr uintptr_t VIEW_MATRIX_RVA = 0x27C5630;
// Points to the object that holds the render targets.
constexpr uintptr_t RENDER_TARGETS_RVA = 0x27C68B0;

// Where that object points to a target.
enum class RenderTargetOffset : uintptr_t {
  MOTION = 0x40,
  DLSS_COLOR = 0xB58,
  DISTORTION = 0xB68,
  SCENE_COLOR = 0xBB0,
  EXPOSURE = 0xC00,
};

// From a target to its D3D12 resource.
constexpr uintptr_t TARGET_SURFACE_OFFSET = 0x28;
constexpr uintptr_t SURFACE_WRAPPER_OFFSET = 0x18;
constexpr uintptr_t WRAPPER_RESOURCE_OFFSET = 0x68;

// The game's render target creation: destination, name, engine format, then size and flags. It runs from a copy of
// the code that sets the targets up, so the format of "$ld", the target DLSS reads, is changed here.
constexpr uintptr_t CREATE_TARGET_RVA = 0x390180;
constexpr std::array<uint8_t, 15> CREATE_TARGET_CODE = {
    0x48, 0x89, 0x5C, 0x24, 0x18, 0x55, 0x56, 0x57, 0x48, 0x83, 0xEC, 0x40, 0x48, 0x8B, 0xD9,
};
// Engine formats: R11G11B10 float and RGBA16 float.
constexpr int STOCK_COLOR_FORMAT = 0x18;
constexpr int PRECISE_COLOR_FORMAT = 0xE;

constexpr uintptr_t PROJECTION_MATRIX_RVA = 0x27C5670;

// Vertical, in degrees: that of the player, and of the current view.
constexpr uintptr_t BASE_FIELD_OF_VIEW_RVA = 0x15AD820;
constexpr uintptr_t FIELD_OF_VIEW_RVA = 0x27C5AA4;
// Near, focus and far, in meters. Levels always set them, usually with a far beyond a kilometer, which does not show.
constexpr uintptr_t DEPTH_OF_FIELD_RVA = 0x1703814;
// Of the console variable r_dlss_rx: zero is off.
constexpr uintptr_t DLSS_SETTING_RVA = 0x169B4DC;
// The quality the game draws with, from low to extreme.
constexpr uintptr_t QUALITY_RVA = 0x27C5068;
constexpr int32_t EXTREME_QUALITY = 4;
constexpr size_t NEAR_INDEX = 0;
constexpr size_t FOCUS_INDEX = 1;
constexpr size_t FAR_INDEX = 2;
// With a far below or a focus above, what is close to the player is blurred.
constexpr float MAX_BLURRED_FAR = 150.f;
// With a scope or binoculars it is thousands of meters.
constexpr float MAX_MENU_FAR = 100.f;
constexpr float MIN_BLURRED_FOCUS = 1.f;
constexpr float NOTABLE_CHANGE = 1.5f;
// Below this share of the player's field of view it is a scope or binoculars.
constexpr float ZOOM = 0.75f;

// How much the movement changes from one frame to the next: a camera that flies
// fast does so evenly.
constexpr float CUT_DISTANCE_METERS = 3.f;
// More than a fast mouse turns.
constexpr float CUT_ANGLE_COSINE = 0.5f;
constexpr uint32_t MAX_LOGGED_CUTS = 50;

// Of a 32 bit float.
constexpr float MANTISSA_BITS = 23.f;
// How far off a previous place is on average, in steps between the numbers that can be told apart there.
constexpr float MOTION_ERROR_STEPS = 0.5f;

constexpr uint32_t INPUT_GROUP_SIZE = 8;
constexpr uint32_t MAX_INPUT_FAILURES = 300;
constexpr uint64_t RETIRED_FRAME_COUNT = 8;

using EvaluateFeatureFunction = NVSDK_NGX_Result(NVSDK_CONV*)(
    ID3D12GraphicsCommandList*, const NVSDK_NGX_Handle*, const NVSDK_NGX_Parameter*, PFN_NVSDK_NGX_ProgressCallback);
using EvaluateFeatureCFunction = NVSDK_NGX_Result(NVSDK_CONV*)(
    ID3D12GraphicsCommandList*, const NVSDK_NGX_Handle*, const NVSDK_NGX_Parameter*, PFN_NVSDK_NGX_ProgressCallback_C);

static EvaluateFeatureFunction real_evaluate_feature = nullptr;
static EvaluateFeatureCFunction real_evaluate_feature_c = nullptr;

constexpr size_t PASS_SRV_COUNT = 3;
constexpr size_t PASS_UAV_COUNT = 1;
constexpr D3D12_SHADER_RESOURCE_VIEW_DESC DEPTH_VIEW = {
    .Format = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS,
    .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
    .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
    .Texture2D = {.MipLevels = 1},
};
constexpr size_t PASS_DESCRIPTOR_COUNT = PASS_SRV_COUNT + PASS_UAV_COUNT;
// Descriptors are written anew for every frame, so as many sets as frames can
// be in flight.
constexpr size_t DESCRIPTOR_SET_COUNT = 6;

// Layout of dlss_inputs.cs_6_5.hlsl's b0.
struct InputConstants {
  std::array<uint32_t, 2> size;
  float motion_error;
  float depth_scale;
  float depth_offset;
};
constexpr uint32_t INPUT_CONSTANT_COUNT = sizeof(InputConstants) / sizeof(uint32_t);

struct InputTexture {
  ComPtr<ID3D12Resource> motion;
  std::array<uint32_t, 2> size = {};
  uint64_t retired_frame = 0;
};

struct InputPass {
  std::shared_mutex mutex;
  ComPtr<ID3D12RootSignature> root_signature;
  ComPtr<ID3D12PipelineState> pipeline;
  ComPtr<ID3D12DescriptorHeap> heap;
  InputTexture current;
  // From an earlier render size, possibly still in use by the GPU.
  std::vector<InputTexture> retired;
  size_t descriptor_set = 0;
  uint32_t failure_count = 0;
  bool has_failed = false;
  bool is_logged = false;
};

struct Camera {
  std::shared_mutex mutex;
  std::array<float, 3> position = {};
  std::array<float, 3> movement = {};
  std::array<float, 3> forward = {};
  bool is_known = false;
  uint32_t cut_count = 0;
};

static InputPass input_pass;
static Camera camera;
static uintptr_t game_base = 0;
// Only used on the thread that calls DLSS.
static uint32_t logged_blur_count = 0;
static bool is_in_menu = false;
static float logged_far = 0.f;
static bool are_hooks_tried = false;
static bool are_hooks_installed = false;
static std::atomic<uint64_t> call_count = 0;
static std::atomic<bool> is_locked = false;
// NGX may call one of the hooked functions from the other.
static thread_local bool is_in_dlss_call = false;

static float input_fixes = 1.f;

static void Log(const std::string& message, reshade::log::level level = reshade::log::level::info) {
  reshade::log::message(level, ("metroexodusdlss: " + message).c_str());
}

static ID3D12Resource* GetRenderTarget(RenderTargetOffset offset) {
  uintptr_t object = *reinterpret_cast<const uintptr_t*>(game_base + RENDER_TARGETS_RVA);
  for (const uintptr_t next : {static_cast<uintptr_t>(offset), TARGET_SURFACE_OFFSET, SURFACE_WRAPPER_OFFSET,
                               WRAPPER_RESOURCE_OFFSET}) {
    if (object == 0) return nullptr;
    object = *reinterpret_cast<const uintptr_t*>(object + next);
  }
  return reinterpret_cast<ID3D12Resource*>(object);
}

// Builds the motion vectors and hands them to DLSS. The caller holds the lock.
static std::optional<std::string> AddInputs(ID3D12GraphicsCommandList* cmd_list, NVSDK_NGX_Parameter* parameters) {
  ID3D12Resource* dlss_color = nullptr;
  ID3D12Resource* dlss_motion = nullptr;
  parameters->Get(NVSDK_NGX_Parameter_Color, &dlss_color);
  parameters->Get(NVSDK_NGX_Parameter_MotionVectors, &dlss_motion);
  auto* color = GetRenderTarget(RenderTargetOffset::DLSS_COLOR);
  auto* motion = GetRenderTarget(RenderTargetOffset::MOTION);
  // What is known about the game's objects holds when they lead to the same
  // textures the game passed.
  if (dlss_color == nullptr || color != dlss_color || motion != dlss_motion) {
    return "the render targets are not where expected";
  }
  auto* distortion = GetRenderTarget(RenderTargetOffset::DISTORTION);
  if (distortion == nullptr) return "a render target is missing";
  ID3D12Resource* depth = nullptr;
  parameters->Get(NVSDK_NGX_Parameter_Depth, &depth);
  if (depth == nullptr || depth->GetDesc().Format != DXGI_FORMAT_R32G8X24_TYPELESS) return "the depth is not as expected";
  const D3D12_RESOURCE_DESC color_desc = color->GetDesc();
  const std::array<uint32_t, 2> size = {static_cast<uint32_t>(color_desc.Width), color_desc.Height};

  ComPtr<ID3D12Device> device;
  if (FAILED(cmd_list->GetDevice(IID_PPV_ARGS(&device)))) return "no device";
  if (input_pass.heap == nullptr) {
    const std::array<D3D12_DESCRIPTOR_RANGE, 2> ranges = {{
        {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV, .NumDescriptors = PASS_SRV_COUNT},
        {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV,
         .NumDescriptors = PASS_UAV_COUNT,
         .OffsetInDescriptorsFromTableStart = PASS_SRV_COUNT},
    }};
    std::array<D3D12_ROOT_PARAMETER, 2> root_parameters = {};
    root_parameters[0] = {
        .ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS,
        .Constants = {.Num32BitValues = INPUT_CONSTANT_COUNT},
    };
    root_parameters[1] = {
        .ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,
        .DescriptorTable = {.NumDescriptorRanges = static_cast<UINT>(ranges.size()), .pDescriptorRanges = ranges.data()},
    };
    const D3D12_ROOT_SIGNATURE_DESC signature_desc = {
        .NumParameters = static_cast<UINT>(root_parameters.size()),
        .pParameters = root_parameters.data(),
    };
    ComPtr<ID3DBlob> serialized;
    ComPtr<ID3DBlob> error;
    if (FAILED(D3D12SerializeRootSignature(&signature_desc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &error))
        || FAILED(device->CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(),
                                              IID_PPV_ARGS(&input_pass.root_signature)))) {
      return "could not create the root signature";
    }
    const D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline_desc = {
        .pRootSignature = input_pass.root_signature.Get(),
        .CS = {.pShaderBytecode = __dlss_inputs.data(), .BytecodeLength = __dlss_inputs.size()},
    };
    if (FAILED(device->CreateComputePipelineState(&pipeline_desc, IID_PPV_ARGS(&input_pass.pipeline)))) {
      return "could not create the pipeline";
    }
    const D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {
        .Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
        .NumDescriptors = PASS_DESCRIPTOR_COUNT * DESCRIPTOR_SET_COUNT,
        .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE,
    };
    if (FAILED(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&input_pass.heap)))) {
      return "could not create the descriptor heap";
    }
  }

  const uint64_t frame = pipeline_tracking::frame_index.load();
  std::erase_if(input_pass.retired, [frame](const InputTexture& textures) {
    return frame - textures.retired_frame >= RETIRED_FRAME_COUNT;
  });
  constexpr D3D12_RESOURCE_STATES READ_STATE = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  if (input_pass.current.size != size) {
    if (input_pass.current.size[0] != 0) {
      input_pass.current.retired_frame = frame;
      input_pass.retired.push_back(std::move(input_pass.current));
    }
    // Without the size until there is a texture, so that a failure is tried again.
    input_pass.current = {};
    const D3D12_HEAP_PROPERTIES heap_properties = {.Type = D3D12_HEAP_TYPE_DEFAULT};
    const D3D12_RESOURCE_DESC desc = {
        .Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
        .Width = size[0],
        .Height = size[1],
        .DepthOrArraySize = 1,
        .MipLevels = 1,
        .Format = DXGI_FORMAT_R16G16_FLOAT,
        .SampleDesc = {.Count = 1},
        .Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
    };
    if (FAILED(device->CreateCommittedResource(&heap_properties, D3D12_HEAP_FLAG_NONE, &desc, READ_STATE, nullptr,
                                               IID_PPV_ARGS(&input_pass.current.motion)))) {
      return "could not create a texture";
    }
    input_pass.current.size = size;
  }

  const std::array read_textures = {motion, distortion};
  input_pass.descriptor_set = (input_pass.descriptor_set + 1) % DESCRIPTOR_SET_COUNT;
  const UINT stride = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  const size_t heap_offset = input_pass.descriptor_set * PASS_DESCRIPTOR_COUNT * stride;
  auto cpu_handle = input_pass.heap->GetCPUDescriptorHandleForHeapStart();
  cpu_handle.ptr += heap_offset;
  for (auto* texture : read_textures) {
    device->CreateShaderResourceView(texture, nullptr, cpu_handle);
    cpu_handle.ptr += stride;
  }
  device->CreateShaderResourceView(depth, &DEPTH_VIEW, cpu_handle);
  cpu_handle.ptr += stride;
  device->CreateUnorderedAccessView(input_pass.current.motion.Get(), nullptr, nullptr, cpu_handle);
  auto gpu_handle = input_pass.heap->GetGPUDescriptorHandleForHeapStart();
  gpu_handle.ptr += heap_offset;

  D3D12_RESOURCE_BARRIER barrier = {
      .Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
      .Transition = {
          .pResource = input_pass.current.motion.Get(),
          .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
          .StateBefore = READ_STATE,
          .StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
      },
  };
  cmd_list->ResourceBarrier(1, &barrier);
  std::array<float, 16> projection;
  std::memcpy(projection.data(), reinterpret_cast<const void*>(game_base + PROJECTION_MATRIX_RVA), sizeof(projection));
  const float largest_coordinate = [] {
    const std::shared_lock lock(camera.mutex);
    return std::max({std::abs(camera.position[0]), std::abs(camera.position[1]), std::abs(camera.position[2]), 1.f});
  }();
  const float error_meters = MOTION_ERROR_STEPS * std::exp2(std::floor(std::log2(largest_coordinate)) - MANTISSA_BITS);
  const InputConstants constants = {
      .size = size,
      .motion_error = error_meters * projection[0] * static_cast<float>(size[0]) * 0.5f,
      .depth_scale = projection[14],
      .depth_offset = projection[10],
  };
  // DLSS replaces the same state, so the game sets its own again afterwards.
  cmd_list->SetDescriptorHeaps(1, input_pass.heap.GetAddressOf());
  cmd_list->SetComputeRootSignature(input_pass.root_signature.Get());
  cmd_list->SetPipelineState(input_pass.pipeline.Get());
  cmd_list->SetComputeRoot32BitConstants(0, INPUT_CONSTANT_COUNT, &constants, 0);
  cmd_list->SetComputeRootDescriptorTable(1, gpu_handle);
  cmd_list->Dispatch((size[0] + INPUT_GROUP_SIZE - 1) / INPUT_GROUP_SIZE,
                     (size[1] + INPUT_GROUP_SIZE - 1) / INPUT_GROUP_SIZE, 1);
  std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
  cmd_list->ResourceBarrier(1, &barrier);

  parameters->Set(NVSDK_NGX_Parameter_MotionVectors, input_pass.current.motion.Get());
  if (!input_pass.is_logged) {
    input_pass.is_logged = true;
    Log(std::format("inputs added at {} x {}, color format {}", size[0], size[1], static_cast<int>(color_desc.Format)));
  }
  return std::nullopt;
}

// False with another build of the game, where it is not known.
static bool IsOtherPreset() {
  return game_base != 0 && *reinterpret_cast<const volatile int32_t*>(game_base + QUALITY_RVA) != EXTREME_QUALITY;
}

static bool IsZoomed() {
  return *reinterpret_cast<const volatile float*>(game_base + FIELD_OF_VIEW_RVA)
         < *reinterpret_cast<const volatile float*>(game_base + BASE_FIELD_OF_VIEW_RVA) * ZOOM;
}

// The main menu is zoomed with a near far blur. False with another build of the game, where it is not known.
static bool IsInMainMenu() {
  if (game_base == 0) return false;
  const float far_blur = *reinterpret_cast<const volatile float*>(game_base + DEPTH_OF_FIELD_RVA + (FAR_INDEX * sizeof(float)));
  return IsZoomed() && far_blur > 0.f && far_blur < MAX_MENU_FAR;
}

// Before every DLSS call, for which the game sets all of these parameters again.
static void ChangeParameters(ID3D12GraphicsCommandList* cmd_list, NVSDK_NGX_Parameter* parameters) {
  if (is_in_dlss_call || cmd_list == nullptr || parameters == nullptr) return;

  std::array<float, 16> view;
  std::memcpy(view.data(), reinterpret_cast<const void*>(game_base + VIEW_MATRIX_RVA), sizeof(view));
  // Row vectors: the translation is the last row, the axes are the columns.
  std::array<float, 3> position = {};
  const std::array<float, 3> forward = {view[2], view[6], view[10]};
  bool is_rigid = true;
  for (size_t axis = 0; axis < position.size(); ++axis) {
    const float* row = &view[axis * 4];
    const float length_squared = (row[0] * row[0]) + (row[1] * row[1]) + (row[2] * row[2]);
    position[axis] = -((view[12] * row[0]) + (view[13] * row[1]) + (view[14] * row[2]));
    is_rigid = is_rigid && std::abs(length_squared - 1.f) < 0.01f && std::isfinite(position[axis]);
  }
  bool is_cut = false;
  if (is_rigid) {
    const std::unique_lock lock(camera.mutex);
    float distance_squared = 0.f;
    float cosine = 0.f;
    for (size_t axis = 0; axis < position.size(); ++axis) {
      const float movement = position[axis] - camera.position[axis];
      const float change = movement - camera.movement[axis];
      distance_squared += change * change;
      cosine += forward[axis] * camera.forward[axis];
      camera.movement[axis] = movement;
    }
    is_cut = camera.is_known
             && (distance_squared > CUT_DISTANCE_METERS * CUT_DISTANCE_METERS || cosine < CUT_ANGLE_COSINE);
    camera.position = position;
    camera.forward = forward;
    camera.is_known = true;
    if (is_cut) {
      // The jump is not how the camera moves on.
      camera.movement = {};
      ++camera.cut_count;
      if (camera.cut_count <= MAX_LOGGED_CUTS) {
        Log(std::format("camera cut: {:.1f} m, cosine {:.2f}", std::sqrt(distance_squared), cosine));
      }
    }
  }
  if (is_rigid && dlss_view::IsView(dlss_view::View::OBJECT_MOTION)) {
    std::array<float, 16> projection;
    std::memcpy(projection.data(), reinterpret_cast<const void*>(game_base + PROJECTION_MATRIX_RVA), sizeof(projection));
    dlss_view::UpdateMatrices(view, projection, position, is_cut);
  }
  if (dlss_view::IsView(dlss_view::View::NO_HISTORY)) {
    parameters->Set(NVSDK_NGX_Parameter_Reset, 1);
  }
  if (input_fixes == 0.f || is_locked.load()) return;
  if (is_cut) {
    parameters->Set(NVSDK_NGX_Parameter_Reset, 1);
  }
  const std::unique_lock lock(input_pass.mutex);
  if (input_pass.has_failed) return;
  if (const auto error = AddInputs(cmd_list, parameters); error.has_value()) {
    // While the game changes its settings, its objects may not fit for a moment.
    if (++input_pass.failure_count < MAX_INPUT_FAILURES) return;
    input_pass.has_failed = true;
    Log("inputs not added: " + *error, reshade::log::level::warning);
    return;
  }
  input_pass.failure_count = 0;
}

// Returns whether it did what the game asked DLSS for.
template <typename EvaluateFunction>
static bool EvaluateRayReconstruction(EvaluateFunction evaluate, ID3D12GraphicsCommandList* cmd_list,
                                      const NVSDK_NGX_Parameter* parameters) {
  ray_reconstruction::Camera current;
  std::memcpy(current.world_to_view.data(), reinterpret_cast<const void*>(game_base + VIEW_MATRIX_RVA),
              sizeof(current.world_to_view));
  std::memcpy(current.view_to_clip.data(), reinterpret_cast<const void*>(game_base + PROJECTION_MATRIX_RVA),
              sizeof(current.view_to_clip));
  std::array<float, 3> depth_of_field;
  std::memcpy(depth_of_field.data(), reinterpret_cast<const void*>(game_base + DEPTH_OF_FIELD_RVA), sizeof(depth_of_field));
  const bool is_zoomed = IsZoomed();
  const bool is_far_blurred = depth_of_field[FAR_INDEX] > 0.f && depth_of_field[FAR_INDEX] < MAX_BLURRED_FAR;
  const bool is_everything_blurred = depth_of_field[NEAR_INDEX] > depth_of_field[FOCUS_INDEX];
  const bool is_blurred = is_zoomed || is_far_blurred || is_everything_blurred || depth_of_field[FOCUS_INDEX] > MIN_BLURRED_FOCUS;
  if ((ray_reconstruction::has_depth_of_field.exchange(is_blurred) != is_blurred
       || std::max(depth_of_field[FAR_INDEX], logged_far) > std::min(depth_of_field[FAR_INDEX], logged_far) * NOTABLE_CHANGE)
      && logged_blur_count < MAX_LOGGED_CUTS) {
    ++logged_blur_count;
    logged_far = depth_of_field[FAR_INDEX];
    Log(std::format("depth of field {}: near {:.3f}, focus {:.3f}, far {:.3f}, zoomed {}", is_blurred, depth_of_field[NEAR_INDEX],
                    depth_of_field[FOCUS_INDEX], depth_of_field[FAR_INDEX], is_zoomed));
  }
  // In the main menu the image is blurred all the time, and text changes in place, which ray reconstruction takes for noise.
  is_in_menu = IsInMainMenu();
  if (is_in_menu) {
    ray_reconstruction::Pause("Off in the main menu");
    return false;
  }
  // The jitter is what shifts the image with the depth.
  current.view_to_clip[8] = 0.f;
  current.view_to_clip[9] = 0.f;
  // Read on this thread only.
  static ray_reconstruction::Camera previous;
  const bool is_still = is_everything_blurred && current.world_to_view == previous.world_to_view
                        && current.view_to_clip == previous.view_to_clip;
  previous = current;
  current.near_blur = {depth_of_field[NEAR_INDEX], depth_of_field[FOCUS_INDEX]};
  ray_reconstruction::scene_target = reinterpret_cast<uint64_t>(GetRenderTarget(RenderTargetOffset::SCENE_COLOR));
  return ray_reconstruction::Evaluate(evaluate, cmd_list, parameters, GetRenderTarget(RenderTargetOffset::DISTORTION),
                                      GetRenderTarget(RenderTargetOffset::EXPOSURE), current, is_still);
}

template <typename EvaluateFunction, typename Callback>
static NVSDK_NGX_Result EvaluateInstead(EvaluateFunction evaluate, ID3D12GraphicsCommandList* cmd_list,
                                        const NVSDK_NGX_Handle* handle, const NVSDK_NGX_Parameter* parameters, Callback callback) {
  auto* changed_parameters = const_cast<NVSDK_NGX_Parameter*>(parameters);
  ChangeParameters(cmd_list, changed_parameters);
  if (is_in_dlss_call) return evaluate(cmd_list, handle, parameters, callback);
  ++call_count;
  is_in_dlss_call = true;
  auto result = NVSDK_NGX_Result_Success;
  if (EvaluateRayReconstruction(evaluate, cmd_list, parameters)) {
    super_resolution::Retire();
  } else if (ray_reconstruction::IsWanted() && !is_in_menu) {
    // While it is being made ready, the game's own DLSS takes its place for a few frames: another model would first have to be made.
    super_resolution::Retire();
    result = evaluate(cmd_list, handle, parameters, callback);
  } else if (!super_resolution::Evaluate(evaluate, cmd_list, changed_parameters)) {
    result = evaluate(cmd_list, handle, parameters, callback);
  }
  is_in_dlss_call = false;
  dlss_view::Draw(cmd_list, parameters,
                  {
                      .distortion = GetRenderTarget(RenderTargetOffset::DISTORTION),
                      .scene_color = GetRenderTarget(RenderTargetOffset::SCENE_COLOR),
                      .game_color = GetRenderTarget(RenderTargetOffset::DLSS_COLOR),
                      .game_motion = GetRenderTarget(RenderTargetOffset::MOTION),
                      .cut_count = camera.cut_count,
                  });
  return result;
}

static NVSDK_NGX_Result NVSDK_CONV OnEvaluateFeature(ID3D12GraphicsCommandList* cmd_list, const NVSDK_NGX_Handle* handle,
                                                     const NVSDK_NGX_Parameter* parameters,
                                                     PFN_NVSDK_NGX_ProgressCallback callback) {
  return EvaluateInstead(real_evaluate_feature, cmd_list, handle, parameters, callback);
}

static NVSDK_NGX_Result NVSDK_CONV OnEvaluateFeatureC(ID3D12GraphicsCommandList* cmd_list, const NVSDK_NGX_Handle* handle,
                                                      const NVSDK_NGX_Parameter* parameters,
                                                      PFN_NVSDK_NGX_ProgressCallback_C callback) {
  return EvaluateInstead(real_evaluate_feature_c, cmd_list, handle, parameters, callback);
}

// Installed at the first present and removed with the device, when no thread is in
// a DLSS call. The other threads must not be paused for it: one of them may hold
// the heap lock, which the installation needs, and the game would hang.
static const std::array HOOKS = {
    renodx::utils::detour::Export("NVSDK_NGX_D3D12_EvaluateFeature", &real_evaluate_feature, &OnEvaluateFeature,
                                  renodx::utils::detour::ThreadPolicy::CALLER_GUARANTEES_QUIESCENCE),
    renodx::utils::detour::Export("NVSDK_NGX_D3D12_EvaluateFeature_C", &real_evaluate_feature_c, &OnEvaluateFeatureC,
                                  renodx::utils::detour::ThreadPolicy::CALLER_GUARANTEES_QUIESCENCE),
};

// The game loads NGX while it starts up, before its first frame.
static void OnPresent(reshade::api::command_queue* /*queue*/, reshade::api::swapchain* /*swapchain*/,
                      const reshade::api::rect* /*source_rect*/, const reshade::api::rect* /*dest_rect*/,
                      uint32_t /*dirty_rect_count*/, const reshade::api::rect* /*dirty_rects*/) {
  if (game_base == 0) return;
  std::array<float, 3> depth_of_field;
  std::memcpy(depth_of_field.data(), reinterpret_cast<const void*>(game_base + DEPTH_OF_FIELD_RVA), sizeof(depth_of_field));
  // Near beyond focus blurs everything, as the pause menu does.
  ray_reconstruction::is_everything_blurred = depth_of_field[NEAR_INDEX] > depth_of_field[FOCUS_INDEX];
  if (are_hooks_tried) return;
  HMODULE ngx = GetModuleHandleW(L"_nvngx.dll");
  if (ngx == nullptr) return;
  are_hooks_tried = true;
  try {
    const auto result = renodx::utils::detour::Install(ngx, HOOKS);
    are_hooks_installed = result.installed != 0;
    Log(std::format("{} of {} DLSS calls hooked", result.installed, result.requested));
  } catch (const std::exception& exception) {
    Log(std::format("DLSS calls not hooked: {}", exception.what()), reshade::log::level::warning);
  }
}

static bool OnCreatePipeline(reshade::api::device* device, reshade::api::pipeline_layout /*layout*/,
                             uint32_t subobject_count, const reshade::api::pipeline_subobject* subobjects) {
  if (input_fixes == 0.f || device->get_api() != reshade::api::device_api::d3d12) return false;
  const std::span all_subobjects(subobjects, subobject_count);
  const auto subobject = std::ranges::find_if(all_subobjects, [](const auto& candidate) {
    return candidate.count == 1 && candidate.type == reshade::api::pipeline_subobject_type::vertex_shader;
  });
  if (subobject == all_subobjects.end()) return false;
  auto* shader = static_cast<reshade::api::shader_desc*>(subobject->data);
  if (shader->code == nullptr) return false;
  if (std::ranges::find(WIND_SHADERS, shader->code_size, &WindShader::stock_size) == WIND_SHADERS.end()) return false;
  const uint32_t hash = renodx::utils::hash::ComputeCRC32(static_cast<const uint8_t*>(shader->code), shader->code_size);
  const auto wind_shader = std::ranges::find(WIND_SHADERS, hash, &WindShader::hash);
  if (wind_shader == WIND_SHADERS.end()) return false;
  shader->code = wind_shader->code.data();
  shader->code_size = wind_shader->code.size();
  Log(std::format("wind motion in {:#010x}", hash));
  return true;
}

static void OnDestroyDevice(reshade::api::device* device) {
  if (device->get_api() != reshade::api::device_api::d3d12) return;
  const std::unique_lock lock(input_pass.mutex);
  input_pass.root_signature.Reset();
  input_pass.pipeline.Reset();
  input_pass.heap.Reset();
  input_pass.current = {};
  input_pass.retired.clear();
}

static renodx::utils::settings::Settings settings = {
    new renodx::utils::settings::Setting{
        .key = "DlssFixes",
        .binding = &input_fixes,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "DLSS fixes",
        .section = menu::FIXES,
        .tooltip = "DLSS gets 16-bit color instead of 11-bit. Motion vectors are corrected for hands, people, heat haze and wavy\n"
                   "glass, and added for plants in the wind. The history is reset at camera cuts.\n"
                   "Needs a restart.",
        .is_global = true,
    },
};

using CreateTarget = void (*)(void* destination, const char* name, int format, int arg_3, int arg_4, int arg_5,
                              int arg_6);
static CreateTarget real_create_target = nullptr;

static void OnCreateTarget(void* destination, const char* name, int format, int arg_3, int arg_4, int arg_5,
                           int arg_6) {
  if (format == STOCK_COLOR_FORMAT && name != nullptr && std::strcmp(name, "$ld") == 0) format = PRECISE_COLOR_FORMAT;
  real_create_target(destination, name, format, arg_3, arg_4, arg_5, arg_6);
}

static const std::array CREATE_TARGET_HOOK = {
    renodx::utils::detour::Function(&real_create_target, &OnCreateTarget),
};

// Needs the saved settings.
static void Attach() {
  const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
  const auto* dos_header = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
  const auto* nt_headers = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos_header->e_lfanew);
  if (nt_headers->FileHeader.TimeDateStamp == GAME_TIMESTAMP) {
    game_base = base;
    const auto* create_target = reinterpret_cast<const uint8_t*>(base + CREATE_TARGET_RVA);
    const bool is_known = std::ranges::equal(CREATE_TARGET_CODE, std::span(create_target, CREATE_TARGET_CODE.size()));
    if (input_fixes != 0.f && !is_known) {
      Log("color format not changed: unexpected code in the game", reshade::log::level::warning);
    } else if (input_fixes != 0.f) {
      real_create_target = reinterpret_cast<CreateTarget>(base + CREATE_TARGET_RVA);
      try {
        renodx::utils::detour::Install(CREATE_TARGET_HOOK);
        Log("color format changed");
      } catch (const std::exception& exception) {
        real_create_target = nullptr;
        Log(std::format("color format not changed: {}", exception.what()), reshade::log::level::warning);
      }
    }
  } else {
    Log("different game build", reshade::log::level::warning);
  }
  ray_reconstruction::is_dlss_off = [] {
    return game_base != 0 && *reinterpret_cast<const volatile int32_t*>(game_base + DLSS_SETTING_RVA) == 0;
  };
  reshade::register_event<reshade::addon_event::create_pipeline>(OnCreatePipeline);
  reshade::register_event<reshade::addon_event::present>(OnPresent);
  reshade::register_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
}

static void Detach(bool is_process_ending) {
  // NGX may already be gone when the process ends.
  if (are_hooks_installed && !is_process_ending) {
    try {
      renodx::utils::detour::Uninstall(HOOKS);
    } catch (const std::exception& exception) {
      Log(std::format("DLSS calls still hooked: {}", exception.what()), reshade::log::level::error);
    }
  }
  reshade::unregister_event<reshade::addon_event::create_pipeline>(OnCreatePipeline);
  reshade::unregister_event<reshade::addon_event::present>(OnPresent);
  reshade::unregister_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
  if (real_create_target != nullptr && !is_process_ending) {
    try {
      renodx::utils::detour::Uninstall(CREATE_TARGET_HOOK);
    } catch (const std::exception& exception) {
      Log(std::format("color format still hooked: {}", exception.what()), reshade::log::level::error);
    }
  }
}

}  // namespace metroexodus::dlss
