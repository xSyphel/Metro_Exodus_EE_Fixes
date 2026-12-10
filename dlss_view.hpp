/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 *
 * Metro Exodus Enhanced Edition: shows what the game gives to DLSS.
 */

#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <nvsdk_ngx.h>
#include <nvsdk_ngx_defs.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <shared_mutex>
#include <string>

#include <deps/imgui/imgui.h>
#include <embed/shaders.h>
#include <include/reshade.hpp>

#include "../../utils/settings.hpp"
#include "./menu.hpp"

namespace metroexodus::dlss_view {

using Microsoft::WRL::ComPtr;
using Matrix = std::array<double, 16>;

constexpr uint32_t GROUP_SIZE = 8;
// The weapon map's constants, float4 rows.
constexpr uint32_t WEAPON_CONSTANT_ROWS = 16;
// As many as frames can be in flight.
constexpr size_t DESCRIPTOR_SET_COUNT = 6;
constexpr D3D12_SHADER_RESOURCE_VIEW_DESC DEPTH_VIEW = {
    .Format = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS,
    .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
    .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
    .Texture2D = {.MipLevels = 1},
};

struct GameTextures {
  ID3D12Resource* distortion = nullptr;
  ID3D12Resource* scene_color = nullptr;
  ID3D12Resource* game_color = nullptr;
  ID3D12Resource* game_motion = nullptr;
  uint32_t cut_count = 0;
};

enum class View : uint8_t {
  OFF,
  // Drawn by dlss_debug.cs_6_5.hlsl.
  INPUT,
  MOTION,
  OBJECT_MOTION,
  HISTORY,
  DISTORTION,
  INVALID,
  // Changes the inputs instead.
  NO_HISTORY,
  // Drawn by dlss_debug.cs_6_5.hlsl from the held weapon's own shadow map, where there is one.
  WEAPON_SHADOW,
  WEAPON_SHADOW_AND_MAP,
};

// Layout of dlss_debug.cs_6_5.hlsl's b0.
struct Constants {
  std::array<uint32_t, 2> output_size;
  std::array<uint32_t, 2> render_size;
  std::array<float, 16> clip_to_current;
  std::array<float, 16> clip_to_previous;
  uint32_t view;
  uint32_t has_previous;
};
constexpr uint32_t CONSTANT_COUNT = sizeof(Constants) / sizeof(uint32_t);
constexpr size_t SRV_COUNT = 7;
constexpr size_t DESCRIPTOR_COUNT = SRV_COUNT + 1;

struct Pass {
  std::shared_mutex mutex;
  ComPtr<ID3D12RootSignature> root_signature;
  ComPtr<ID3D12PipelineState> pipeline;
  ComPtr<ID3D12DescriptorHeap> heap;
  size_t descriptor_set = 0;
  bool has_failed = false;
  // Of the frame being drawn.
  std::array<float, 16> clip_to_current = {};
  std::array<float, 16> clip_to_previous = {};
  bool has_previous = false;
  // View and projection, without the jitter.
  Matrix world_to_clip = {};
  std::string status = "No DLSS call seen yet";
};

static Pass pass;

static float view = 0.f;

static bool IsView(View candidate) {
  return view == static_cast<float>(candidate);
}

static Matrix Multiply(const Matrix& left, const Matrix& right) {
  Matrix product = {};
  for (size_t row = 0; row < 4; ++row) {
    for (size_t column = 0; column < 4; ++column) {
      for (size_t index = 0; index < 4; ++index) {
        product[(row * 4) + column] += left[(row * 4) + index] * right[(index * 4) + column];
      }
    }
  }
  return product;
}

static void UpdateMatrices(const std::array<float, 16>& view_matrix, const std::array<float, 16>& projection,
                           const std::array<float, 3>& position, bool is_cut) {
  Matrix jittered;
  Matrix world_to_view;
  std::ranges::copy(projection, jittered.begin());
  std::ranges::copy(view_matrix, world_to_view.begin());
  Matrix steady = jittered;
  // The jitter is what shifts the image with the depth.
  steady[8] = 0.;
  steady[9] = 0.;
  const Matrix world_to_clip = Multiply(world_to_view, steady);
  // Clip to view with the jitter. Only these elements are in use.
  const double depth_scale = jittered[10];
  const double depth_offset = jittered[14];
  Matrix clip_to_view = {};
  clip_to_view[0] = 1. / jittered[0];
  clip_to_view[5] = 1. / jittered[5];
  clip_to_view[11] = 1. / depth_offset;
  clip_to_view[12] = -jittered[8] / jittered[0];
  clip_to_view[13] = -jittered[9] / jittered[5];
  clip_to_view[14] = 1.;
  clip_to_view[15] = -depth_scale / depth_offset;
  // The view is rigid: transposed axes, and the camera's place.
  const Matrix view_to_world = {view_matrix[0], view_matrix[4], view_matrix[8], 0., view_matrix[1], view_matrix[5], view_matrix[9], 0.,
                                view_matrix[2], view_matrix[6], view_matrix[10], 0., position[0], position[1], position[2], 1.};
  const Matrix clip_to_world = Multiply(clip_to_view, view_to_world);
  const std::unique_lock lock(pass.mutex);
  const auto to_float = [](double value) { return static_cast<float>(value); };
  std::ranges::transform(Multiply(clip_to_view, steady), pass.clip_to_current.begin(), to_float);
  std::ranges::transform(Multiply(clip_to_world, pass.world_to_clip), pass.clip_to_previous.begin(), to_float);
  pass.has_previous = !is_cut && pass.world_to_clip[0] != 0.;
  pass.world_to_clip = world_to_clip;
}

// Draws the chosen view over what DLSS drew.
static void Draw(ID3D12GraphicsCommandList* cmd_list, const NVSDK_NGX_Parameter* parameters, const GameTextures& game) {
  if (view == 0.f || cmd_list == nullptr || parameters == nullptr) return;
  ID3D12Resource* color = nullptr;
  ID3D12Resource* motion = nullptr;
  ID3D12Resource* depth = nullptr;
  ID3D12Resource* output = nullptr;
  parameters->Get(NVSDK_NGX_Parameter_Color, &color);
  parameters->Get(NVSDK_NGX_Parameter_MotionVectors, &motion);
  parameters->Get(NVSDK_NGX_Parameter_Depth, &depth);
  parameters->Get(NVSDK_NGX_Parameter_Output, &output);
  for (const auto* texture : {color, motion, depth, output, game.distortion, game.scene_color, game.game_color}) {
    if (texture == nullptr) return;
  }
  const D3D12_RESOURCE_DESC color_desc = color->GetDesc();
  const D3D12_RESOURCE_DESC output_desc = output->GetDesc();
  const Constants constants = [&] {
    const std::shared_lock lock(pass.mutex);
    return Constants{
        .output_size = {static_cast<uint32_t>(output_desc.Width), output_desc.Height},
        .render_size = {static_cast<uint32_t>(color_desc.Width), color_desc.Height},
        .clip_to_current = pass.clip_to_current,
        .clip_to_previous = pass.clip_to_previous,
        .view = static_cast<uint32_t>(view),
        .has_previous = (pass.has_previous ? 1u : 0u),
    };
  }();

  const std::unique_lock lock(pass.mutex);
  pass.status = std::format(
      "Render {} x {}, output {} x {}\nColor: {}\nMotion vectors: {}\nHistory cleared: {} times",
      constants.render_size[0], constants.render_size[1], constants.output_size[0], constants.output_size[1],
      (game.game_color->GetDesc().Format == DXGI_FORMAT_R16G16B16A16_FLOAT ? "16 bits (fixed)" : "11 bits (game)"),
      (motion == game.game_motion ? "game" : "corrected"), game.cut_count);
  if (IsView(View::NO_HISTORY) || pass.has_failed) return;
  ComPtr<ID3D12Device> device;
  if (FAILED(cmd_list->GetDevice(IID_PPV_ARGS(&device)))) return;
  if (pass.heap == nullptr) {
    const std::array<D3D12_DESCRIPTOR_RANGE, 2> ranges = {{
        {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV, .NumDescriptors = SRV_COUNT},
        {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV,
         .NumDescriptors = 1,
         .OffsetInDescriptorsFromTableStart = SRV_COUNT},
    }};
    std::array<D3D12_ROOT_PARAMETER, 2> root_parameters = {};
    root_parameters[0] = {
        .ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS,
        .Constants = {.Num32BitValues = CONSTANT_COUNT},
    };
    root_parameters[1] = {
        .ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,
        .DescriptorTable = {.NumDescriptorRanges = static_cast<UINT>(ranges.size()), .pDescriptorRanges = ranges.data()},
    };
    const D3D12_STATIC_SAMPLER_DESC sampler = {
        .Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR,
        .AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
        .AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
        .AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
    };
    const D3D12_ROOT_SIGNATURE_DESC signature_desc = {
        .NumParameters = static_cast<UINT>(root_parameters.size()),
        .pParameters = root_parameters.data(),
        .NumStaticSamplers = 1,
        .pStaticSamplers = &sampler,
    };
    ComPtr<ID3DBlob> serialized;
    ComPtr<ID3DBlob> error;
    HRESULT result = D3D12SerializeRootSignature(&signature_desc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &error);
    if (SUCCEEDED(result)) {
      result = device->CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(),
                                           IID_PPV_ARGS(&pass.root_signature));
    }
    if (SUCCEEDED(result)) {
      const D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline_desc = {
          .pRootSignature = pass.root_signature.Get(),
          .CS = {.pShaderBytecode = __dlss_debug.data(), .BytecodeLength = __dlss_debug.size()},
      };
      result = device->CreateComputePipelineState(&pipeline_desc, IID_PPV_ARGS(&pass.pipeline));
    }
    if (SUCCEEDED(result)) {
      const D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {
          .Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
          .NumDescriptors = DESCRIPTOR_COUNT * DESCRIPTOR_SET_COUNT,
          .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE,
      };
      result = device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&pass.heap));
    }
    if (FAILED(result)) {
      pass.has_failed = true;
      reshade::log::message(reshade::log::level::warning, "metroexodusdlss: could not create the debug view");
      return;
    }
  }

  pass.descriptor_set = (pass.descriptor_set + 1) % DESCRIPTOR_SET_COUNT;
  const UINT stride = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  const size_t heap_offset = pass.descriptor_set * DESCRIPTOR_COUNT * stride;
  auto cpu_handle = pass.heap->GetCPUDescriptorHandleForHeapStart();
  cpu_handle.ptr += heap_offset;
  for (auto* texture : {color, motion}) {
    device->CreateShaderResourceView(texture, nullptr, cpu_handle);
    cpu_handle.ptr += stride;
  }
  device->CreateShaderResourceView(depth, &DEPTH_VIEW, cpu_handle);
  cpu_handle.ptr += stride;
  for (auto* texture : {game.distortion, game.scene_color}) {
    device->CreateShaderResourceView(texture, nullptr, cpu_handle);
    cpu_handle.ptr += stride;
  }
  // Views without a resource where the weapon's map is not made (always in the published build).
  ID3D12Resource* weapon_map = nullptr;
  ID3D12Resource* weapon_buffer = nullptr;
  DXGI_FORMAT weapon_map_format = DXGI_FORMAT_R32_FLOAT;
  const D3D12_SHADER_RESOURCE_VIEW_DESC map_view = {
      .Format = weapon_map_format,
      .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
      .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
      .Texture2D = {.MipLevels = 1},
  };
  device->CreateShaderResourceView(weapon_map, &map_view, cpu_handle);
  cpu_handle.ptr += stride;
  const D3D12_SHADER_RESOURCE_VIEW_DESC constants_view = {
      .Format = DXGI_FORMAT_R32G32B32A32_FLOAT,
      .ViewDimension = D3D12_SRV_DIMENSION_BUFFER,
      .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
      .Buffer = {.NumElements = WEAPON_CONSTANT_ROWS},
  };
  device->CreateShaderResourceView(weapon_buffer, &constants_view, cpu_handle);
  cpu_handle.ptr += stride;
  device->CreateUnorderedAccessView(output, nullptr, nullptr, cpu_handle);
  auto gpu_handle = pass.heap->GetGPUDescriptorHandleForHeapStart();
  gpu_handle.ptr += heap_offset;

  // DLSS leaves its output as it got it, writable.
  const D3D12_RESOURCE_BARRIER barrier = {
      .Type = D3D12_RESOURCE_BARRIER_TYPE_UAV,
      .UAV = {.pResource = output},
  };
  cmd_list->ResourceBarrier(1, &barrier);
  cmd_list->SetDescriptorHeaps(1, pass.heap.GetAddressOf());
  cmd_list->SetComputeRootSignature(pass.root_signature.Get());
  cmd_list->SetPipelineState(pass.pipeline.Get());
  cmd_list->SetComputeRoot32BitConstants(0, CONSTANT_COUNT, &constants, 0);
  cmd_list->SetComputeRootDescriptorTable(1, gpu_handle);
  cmd_list->Dispatch((constants.output_size[0] + GROUP_SIZE - 1) / GROUP_SIZE,
                     (constants.output_size[1] + GROUP_SIZE - 1) / GROUP_SIZE, 1);
  cmd_list->ResourceBarrier(1, &barrier);
}

static void OnDestroyDevice(reshade::api::device* device) {
  if (device->get_api() != reshade::api::device_api::d3d12) return;
  const std::unique_lock lock(pass.mutex);
  pass.root_signature.Reset();
  pass.pipeline.Reset();
  pass.heap.Reset();
}

static renodx::utils::settings::Settings settings = {
    new renodx::utils::settings::Setting{
        .key = "DlssDebugView",
        .binding = &view,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 0.f,
        .label = "DLSS debug view",
        .section = menu::DEBUG,
        .tooltip = "Image before DLSS: what the game gives to DLSS, only enlarged.\n"
                   "Motion vectors: color is the direction, brightness the speed.\n"
                   "Motion of objects: the same without the camera's movement.\n"
                   "Left over from earlier frames: red where DLSS shows what is not in this frame.\n"
                   "Distortion: where heat haze or glass shifts the image.\n"
                   "Invalid values: red and yellow pixels hold no number and can spread, blue is negative light,\n"
                   "green a broken motion vector.\n"
                   "Test, no history: DLSS without earlier frames."
        ,
        .labels = {"Off", "Image before DLSS", "Motion vectors", "Motion of objects", "Left over from earlier frames",
                   "Distortion", "Invalid values", "Test: no history",
        },
        .is_global = true,
    },
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::CUSTOM,
        .section = menu::DEBUG,
        .on_draw = [] {
          if (view != 0.f) {
            const std::shared_lock lock(pass.mutex);
            ImGui::TextUnformatted(pass.status.c_str());
          }
          return false;
        },
    },
};

static void Attach() {
  reshade::register_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
}

static void Detach() {
  reshade::unregister_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
}

}  // namespace metroexodus::dlss_view
