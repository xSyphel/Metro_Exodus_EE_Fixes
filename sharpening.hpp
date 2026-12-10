/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 *
 * Metro Exodus Enhanced Edition: sharpens what DLSS or ray reconstruction made.
 * DLSS has no sharpening of its own any more.
 */

#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <nvsdk_ngx.h>
#include <nvsdk_ngx_defs.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <shared_mutex>
#include <string>
#include <utility>

#include <embed/shaders.h>
#include <include/reshade.hpp>

#include "../../utils/settings.hpp"
#include "./menu.hpp"
#include "./ngx.hpp"
#include "./pipeline_tracking.hpp"

namespace metroexodus::sharpening {

using Microsoft::WRL::ComPtr;

constexpr uint32_t GROUP_SIZE = 8;
constexpr UINT DESCRIPTOR_COUNT = 2;
// As many as frames can be in flight.
constexpr UINT DESCRIPTOR_SET_COUNT = 6;

// Layout of b0 of the shader.
struct Constants {
  std::array<uint32_t, 2> size;
  float strength;
};
constexpr UINT CONSTANT_COUNT = sizeof(Constants) / sizeof(uint32_t);

struct State {
  std::shared_mutex mutex;
  ComPtr<ID3D12RootSignature> root_signature;
  ComPtr<ID3D12PipelineState> pipeline;
  ComPtr<ID3D12DescriptorHeap> heap;
  UINT descriptor_set = 0;
  // What was made, before.
  ComPtr<ID3D12Resource> source;
  ComPtr<ID3D12Resource> retired_source;
  uint64_t retired_frame = 0;
  bool has_failed = false;
};

static State state;

static float strength = 0.f;

static bool Create(ID3D12Device* device) {
  const std::array<D3D12_DESCRIPTOR_RANGE, DESCRIPTOR_COUNT> ranges = {{
      {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV, .NumDescriptors = 1},
      {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV, .NumDescriptors = 1, .OffsetInDescriptorsFromTableStart = 1},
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
  const D3D12_ROOT_SIGNATURE_DESC signature_desc = {
      .NumParameters = static_cast<UINT>(root_parameters.size()),
      .pParameters = root_parameters.data(),
  };
  ComPtr<ID3DBlob> serialized;
  ComPtr<ID3DBlob> error;
  if (FAILED(D3D12SerializeRootSignature(&signature_desc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &error))
      || FAILED(device->CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(),
                                            IID_PPV_ARGS(&state.root_signature)))) {
    return false;
  }
  const D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline_desc = {
      .pRootSignature = state.root_signature.Get(),
      .CS = {.pShaderBytecode = __sharpen.data(), .BytecodeLength = __sharpen.size()},
  };
  const D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {
      .Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
      .NumDescriptors = DESCRIPTOR_COUNT * DESCRIPTOR_SET_COUNT,
      .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE,
  };
  return SUCCEEDED(device->CreateComputePipelineState(&pipeline_desc, IID_PPV_ARGS(&state.pipeline)))
         && SUCCEEDED(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&state.heap)));
}

// The output is written by the passes before, and stays a texture they may write to.
static void Apply(ID3D12GraphicsCommandList* cmd_list, const NVSDK_NGX_Parameter* parameters) {
  const uint64_t frame = pipeline_tracking::frame_index.load();
  const std::unique_lock lock(state.mutex);
  if (state.retired_source != nullptr && frame - state.retired_frame >= ngx::RETIRED_FRAME_COUNT) {
    state.retired_source.Reset();
  }
  if (strength == 0.f || state.has_failed || cmd_list == nullptr || parameters == nullptr) {
    if (state.source != nullptr && state.retired_source == nullptr) {
      state.retired_source = std::move(state.source);
      state.retired_frame = frame;
    }
    return;
  }
  ID3D12Resource* output = nullptr;
  parameters->Get(NVSDK_NGX_Parameter_Output, &output);
  ComPtr<ID3D12Device> device;
  if (output == nullptr || FAILED(cmd_list->GetDevice(IID_PPV_ARGS(&device)))) return;
  auto desc = output->GetDesc();
  const auto fail = [] {
    state.has_failed = true;
    reshade::log::message(reshade::log::level::warning, "metroexodussharpening: not available");
  };
  if (state.heap == nullptr && !Create(device.Get())) return fail();
  if (state.source != nullptr) {
    const auto source_desc = state.source->GetDesc();
    if (source_desc.Width != desc.Width || source_desc.Height != desc.Height || source_desc.Format != desc.Format) {
      if (state.retired_source != nullptr) return;
      state.retired_source = std::move(state.source);
      state.retired_frame = frame;
    }
  }
  if (state.source == nullptr) {
    const D3D12_HEAP_PROPERTIES heap_properties = {.Type = D3D12_HEAP_TYPE_DEFAULT};
    desc.Flags = D3D12_RESOURCE_FLAG_NONE;
    if (FAILED(device->CreateCommittedResource(&heap_properties, D3D12_HEAP_FLAG_NONE, &desc,
                                               D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&state.source)))) {
      return fail();
    }
  }

  state.descriptor_set = (state.descriptor_set + 1) % DESCRIPTOR_SET_COUNT;
  const UINT stride = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  const size_t heap_offset = static_cast<size_t>(state.descriptor_set) * DESCRIPTOR_COUNT * stride;
  auto cpu_handle = state.heap->GetCPUDescriptorHandleForHeapStart();
  cpu_handle.ptr += heap_offset;
  device->CreateShaderResourceView(state.source.Get(), nullptr, cpu_handle);
  cpu_handle.ptr += stride;
  device->CreateUnorderedAccessView(output, nullptr, nullptr, cpu_handle);
  auto gpu_handle = state.heap->GetGPUDescriptorHandleForHeapStart();
  gpu_handle.ptr += heap_offset;

  const auto transition = [cmd_list](ID3D12Resource* texture, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    const D3D12_RESOURCE_BARRIER barrier = {
        .Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
        .Transition = {
            .pResource = texture,
            .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
            .StateBefore = before,
            .StateAfter = after,
        },
    };
    cmd_list->ResourceBarrier(1, &barrier);
  };
  transition(output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
  cmd_list->CopyResource(state.source.Get(), output);
  transition(output, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  transition(state.source.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  const Constants constants = {.size = ngx::GetSize(output), .strength = strength / 100.f};
  cmd_list->SetDescriptorHeaps(1, state.heap.GetAddressOf());
  cmd_list->SetComputeRootSignature(state.root_signature.Get());
  cmd_list->SetPipelineState(state.pipeline.Get());
  cmd_list->SetComputeRoot32BitConstants(0, CONSTANT_COUNT, &constants, 0);
  cmd_list->SetComputeRootDescriptorTable(1, gpu_handle);
  cmd_list->Dispatch((constants.size[0] + GROUP_SIZE - 1) / GROUP_SIZE, (constants.size[1] + GROUP_SIZE - 1) / GROUP_SIZE, 1);
  transition(state.source.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
  const D3D12_RESOURCE_BARRIER written_barrier = {
      .Type = D3D12_RESOURCE_BARRIER_TYPE_UAV,
      .UAV = {.pResource = output},
  };
  cmd_list->ResourceBarrier(1, &written_barrier);
}

static void OnDestroyDevice(reshade::api::device* device) {
  if (device->get_api() != reshade::api::device_api::d3d12) return;
  const std::unique_lock lock(state.mutex);
  state.root_signature.Reset();
  state.pipeline.Reset();
  state.heap.Reset();
  state.source.Reset();
  state.retired_source.Reset();
  state.has_failed = false;
}

static renodx::utils::settings::Settings settings = {
    new renodx::utils::settings::Setting{
        .key = "DlssSharpness",
        .binding = &strength,
        .value_type = renodx::utils::settings::SettingValueType::FLOAT,
        .default_value = 0.f,
        .label = "AMD RCAS sharpness",
        .section = menu::IMPROVEMENTS,
        .tooltip = "Sharpens the output image. Up to 100 % AMD's RCAS, which limits itself in dark and flat areas; above that\n"
                   "a stronger pass that stays within the darkest and brightest of the neighboring pixels, so edges get no\n"
                   "halos.",
        .min = 0.f,
        .max = 200.f,
        .is_global = true,
    },
};

static void Attach() {
  reshade::register_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
}

static void Detach() {
  reshade::unregister_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
}

}  // namespace metroexodus::sharpening
