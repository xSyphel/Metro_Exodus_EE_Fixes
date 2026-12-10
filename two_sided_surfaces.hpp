/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 *
 * Metro Exodus Enhanced Edition: thin metal sheets are two layers in the same place that face opposite ways, and the
 * one that faces away from the camera gets no light. Which layer is in front changes with every frame, so the sheets
 * flicker with dark triangles. Where the game stops drawing surfaces and starts reading them, normals that face away
 * from the camera are turned toward it.
 */

#pragma once

#include <windows.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <climits>
#include <cstdint>
#include <cstring>
#include <format>
#include <shared_mutex>
#include <string>
#include <utility>
#include <vector>

#include <embed/shaders.h>
#include <include/reshade.hpp>

#include "../../utils/data.hpp"
#include "../../utils/settings.hpp"
#include "./dlss.hpp"
#include "./menu.hpp"
#include "./pipeline_tracking.hpp"
#include "./ray_reconstruction.hpp"

namespace metroexodus::two_sided_surfaces {

using Microsoft::WRL::ComPtr;

constexpr DXGI_FORMAT NORMAL_FORMAT = DXGI_FORMAT_R10G10B10A2_UNORM;
constexpr size_t NORMAL_INDEX = 1;
constexpr uint32_t NORMAL_PIXEL_SIZE = 4;
constexpr UINT CONSTANT_COUNT = 5;
constexpr size_t MAX_VIEWPORTS = D3D12_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
// Until the GPU is done with a copy of another size.
constexpr uint64_t RETIRE_FRAME_COUNT = 8;

static float is_enabled = 1.f;

// What the game set last in the list, put back after the pass. What it never set there it has to set before its next
// draw anyway.
struct __declspec(uuid("7b6d59dd-bec7-4c2b-a4c8-3fce91c1c483")) CommandListData {
  reshade::api::pipeline pipeline = {0};
  reshade::api::pipeline_layout graphics_layout = {0};
  std::array<D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT> targets = {};
  uint32_t target_count = 0;
  D3D12_CPU_DESCRIPTOR_HANDLE depth = {};
  bool has_targets = false;
  std::array<D3D12_VIEWPORT, MAX_VIEWPORTS> viewports = {};
  uint32_t viewport_count = 0;
  std::array<D3D12_RECT, MAX_VIEWPORTS> scissors = {};
  uint32_t scissor_count = 0;
  uint32_t topology = 0;
};

struct LayoutPipeline {
  uint64_t layout = 0;
  // Null where it could not be made.
  ComPtr<ID3D12PipelineState> pipeline;
};

struct RetiredCopy {
  ComPtr<ID3D12Resource> buffer;
  uint64_t frame = 0;
};

static struct {
  std::shared_mutex mutex;
  // The game's root signature stays bound, so a pipeline per root signature.
  std::vector<LayoutPipeline> pipelines;
  // Read when the list records the draw, so one is enough.
  ComPtr<ID3D12DescriptorHeap> target_heap;
  // In the common state between passes.
  ComPtr<ID3D12Resource> copy;
  UINT copy_width = 0;
  UINT copy_height = 0;
  std::vector<RetiredCopy> retired;
} pass;

// The game's normals and the root signature it draws surfaces with.
static std::atomic<uint64_t> normal_resource = 0;
static std::atomic<uint64_t> surface_layout = 0;
static std::atomic<bool> has_logged_layout = false;

static void Log(const std::string& message, reshade::log::level level = reshade::log::level::info) {
  reshade::log::message(level, ("metroexodustwosided: " + message).c_str());
}

static UINT GetRowPitch(UINT width) {
  return ((width * NORMAL_PIXEL_SIZE) + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);
}

// The caller holds the lock.
static ID3D12PipelineState* GetPipeline(ID3D12Device* device, uint64_t layout) {
  for (const auto& entry : pass.pipelines) {
    if (entry.layout == layout) return entry.pipeline.Get();
  }
  const D3D12_GRAPHICS_PIPELINE_STATE_DESC pipeline_desc = {
      .pRootSignature = reinterpret_cast<ID3D12RootSignature*>(layout),
      .VS = {.pShaderBytecode = __facing_normals_vertex.data(), .BytecodeLength = __facing_normals_vertex.size()},
      .PS = {.pShaderBytecode = __facing_normals.data(), .BytecodeLength = __facing_normals.size()},
      .BlendState = {.RenderTarget = {{.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL}}},
      .SampleMask = UINT_MAX,
      .RasterizerState = {.FillMode = D3D12_FILL_MODE_SOLID, .CullMode = D3D12_CULL_MODE_NONE, .DepthClipEnable = TRUE},
      .PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE,
      .NumRenderTargets = 1,
      .RTVFormats = {NORMAL_FORMAT},
      .SampleDesc = {.Count = 1},
  };
  ComPtr<ID3D12PipelineState> pipeline;
  if (FAILED(device->CreateGraphicsPipelineState(&pipeline_desc, IID_PPV_ARGS(&pipeline)))) {
    Log(std::format("could not make the pipeline for root signature {:x}", layout), reshade::log::level::warning);
  }
  pass.pipelines.push_back({.layout = layout, .pipeline = pipeline});
  return pipeline.Get();
}

// The caller holds the lock.
static bool PrepareCopy(ID3D12Device* device, UINT width, UINT height) {
  if (pass.copy != nullptr && pass.copy_width == width && pass.copy_height == height) return true;
  if (pass.copy != nullptr) {
    pass.retired.push_back({.buffer = std::move(pass.copy), .frame = pipeline_tracking::frame_index.load()});
  }
  if (pass.target_heap == nullptr) {
    const D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV, .NumDescriptors = 1};
    if (FAILED(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&pass.target_heap)))) {
      Log("could not create the descriptor heap", reshade::log::level::warning);
      return false;
    }
  }
  const D3D12_HEAP_PROPERTIES heap_properties = {.Type = D3D12_HEAP_TYPE_DEFAULT};
  const D3D12_RESOURCE_DESC desc = {
      .Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
      .Width = static_cast<UINT64>(GetRowPitch(width)) * height,
      .Height = 1,
      .DepthOrArraySize = 1,
      .MipLevels = 1,
      .SampleDesc = {.Count = 1},
      .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
  };
  if (FAILED(device->CreateCommittedResource(&heap_properties, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COMMON,
                                             nullptr, IID_PPV_ARGS(&pass.copy)))) {
    Log("could not create the copy", reshade::log::level::warning);
    return false;
  }
  pass.copy_width = width;
  pass.copy_height = height;
  return true;
}

// Right after the game's barrier that ends drawing to the normals. normal_usage: the state the game moved them to.
static void FixNormals(reshade::api::command_list* cmd_list, reshade::api::resource normal_handle,
                       reshade::api::resource_usage normal_usage) {
  if (dlss::game_base == 0 || normal_usage == reshade::api::resource_usage::copy_source) return;
  const auto* data = renodx::utils::data::Get<CommandListData>(cmd_list);
  if (data == nullptr) return;
  // A list that has not set one yet sets its own before it draws.
  const bool is_layout_own = data->graphics_layout.handle == 0;
  const uint64_t layout = (is_layout_own ? surface_layout.load(std::memory_order_relaxed) : data->graphics_layout.handle);
  pipeline_tracking::InjectedParams injected;
  if (layout == 0
      || !pipeline_tracking::injected_layouts.if_contains(layout, [&injected](const auto& entry) { injected = entry.second; })) {
    if (!has_logged_layout.exchange(true)) {
      Log(std::format("not fixed: root signature {:x} has no parameters of the add-on", layout), reshade::log::level::warning);
    }
    return;
  }
  std::array<float, 16> projection;
  std::memcpy(projection.data(), reinterpret_cast<const void*>(dlss::game_base + dlss::PROJECTION_MATRIX_RVA),
              sizeof(projection));
  if (projection[0] == 0.f || projection[5] == 0.f) return;

  auto* native_list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  auto* normal = reinterpret_cast<ID3D12Resource*>(normal_handle.handle);
  const D3D12_RESOURCE_DESC normal_desc = normal->GetDesc();
  if (normal_desc.Format != NORMAL_FORMAT || normal_desc.SampleDesc.Count != 1) return;
  const auto width = static_cast<UINT>(normal_desc.Width);
  const UINT height = normal_desc.Height;
  ComPtr<ID3D12Device> device;
  if (FAILED(native_list->GetDevice(IID_PPV_ARGS(&device)))) return;

  const std::unique_lock lock(pass.mutex);
  auto* pipeline = GetPipeline(device.Get(), layout);
  if (pipeline == nullptr || !PrepareCopy(device.Get(), width, height)) return;

  const reshade::api::resource copy = {reinterpret_cast<uint64_t>(pass.copy.Get())};
  const std::array resources = {normal_handle, copy};
  const std::array to_copy_old = {normal_usage, reshade::api::resource_usage::general};
  const std::array to_copy_new = {reshade::api::resource_usage::copy_source, reshade::api::resource_usage::copy_dest};
  cmd_list->barrier(static_cast<uint32_t>(resources.size()), resources.data(), to_copy_old.data(), to_copy_new.data());
  const D3D12_TEXTURE_COPY_LOCATION destination = {
      .pResource = pass.copy.Get(),
      .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
      .PlacedFootprint = {.Footprint = {.Format = NORMAL_FORMAT, .Width = width, .Height = height, .Depth = 1,
                                        .RowPitch = GetRowPitch(width)}},
  };
  const D3D12_TEXTURE_COPY_LOCATION source = {.pResource = normal, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
  native_list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
  const std::array to_draw_old = {reshade::api::resource_usage::copy_source, reshade::api::resource_usage::copy_dest};
  const std::array to_draw_new = {reshade::api::resource_usage::render_target, reshade::api::resource_usage::shader_resource_pixel};
  cmd_list->barrier(static_cast<uint32_t>(resources.size()), resources.data(), to_draw_old.data(), to_draw_new.data());

  const D3D12_CPU_DESCRIPTOR_HANDLE target = pass.target_heap->GetCPUDescriptorHandleForHeapStart();
  device->CreateRenderTargetView(normal, nullptr, target);
  native_list->OMSetRenderTargets(1, &target, FALSE, nullptr);
  const D3D12_VIEWPORT viewport = {.Width = static_cast<float>(width), .Height = static_cast<float>(height), .MaxDepth = 1.f};
  native_list->RSSetViewports(1, &viewport);
  const D3D12_RECT scissor = {.right = static_cast<LONG>(width), .bottom = static_cast<LONG>(height)};
  native_list->RSSetScissorRects(1, &scissor);
  native_list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  if (is_layout_own) {
    native_list->SetGraphicsRootSignature(reinterpret_cast<ID3D12RootSignature*>(layout));
  }
  native_list->SetPipelineState(pipeline);
  const std::array<float, 4> scales = {1.f / static_cast<float>(width), 1.f / static_cast<float>(height),
                                       1.f / projection[0], 1.f / projection[5]};
  std::array<uint32_t, CONSTANT_COUNT> constants;
  std::memcpy(constants.data(), scales.data(), sizeof(scales));
  constants[4] = GetRowPitch(width);
  native_list->SetGraphicsRoot32BitConstants(injected.constants, CONSTANT_COUNT, constants.data(), 0);
  native_list->SetGraphicsRootShaderResourceView(injected.read_buffer, pass.copy->GetGPUVirtualAddress());
  native_list->DrawInstanced(3, 1, 0, 0);

  const std::array to_end_old = {reshade::api::resource_usage::render_target, reshade::api::resource_usage::shader_resource_pixel};
  const std::array to_end_new = {normal_usage, reshade::api::resource_usage::general};
  cmd_list->barrier(static_cast<uint32_t>(resources.size()), resources.data(), to_end_old.data(), to_end_new.data());

  if (data->pipeline.handle != 0) {
    native_list->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(data->pipeline.handle));
  }
  if (data->has_targets) {
    native_list->OMSetRenderTargets(data->target_count, data->targets.data(), FALSE,
                                    (data->depth.ptr != 0 ? &data->depth : nullptr));
  }
  if (data->viewport_count != 0) {
    native_list->RSSetViewports(data->viewport_count, data->viewports.data());
  }
  if (data->scissor_count != 0) {
    native_list->RSSetScissorRects(data->scissor_count, data->scissors.data());
  }
  if (data->topology != 0) {
    native_list->IASetPrimitiveTopology(static_cast<D3D12_PRIMITIVE_TOPOLOGY>(data->topology));
  }
}

static void OnInitCommandList(reshade::api::command_list* cmd_list) {
  renodx::utils::data::Create<CommandListData>(cmd_list);
}

static void OnDestroyCommandList(reshade::api::command_list* cmd_list) {
  renodx::utils::data::Delete<CommandListData>(cmd_list);
}

static void OnResetCommandList(reshade::api::command_list* cmd_list) {
  if (auto* data = renodx::utils::data::Get<CommandListData>(cmd_list); data != nullptr) {
    *data = {};
  }
}

static void OnBindPipeline(reshade::api::command_list* cmd_list, reshade::api::pipeline_stage /*stages*/,
                           reshade::api::pipeline pipeline) {
  if (auto* data = renodx::utils::data::Get<CommandListData>(cmd_list); data != nullptr) {
    data->pipeline = pipeline;
  }
}

// Called without tables when the game sets a root signature.
static void OnBindDescriptorTables(reshade::api::command_list* cmd_list, reshade::api::shader_stage stages,
                                   reshade::api::pipeline_layout layout, uint32_t /*first*/, uint32_t count,
                                   const reshade::api::descriptor_table* /*tables*/) {
  if (count != 0 || stages != reshade::api::shader_stage::all_graphics) return;
  if (auto* data = renodx::utils::data::Get<CommandListData>(cmd_list); data != nullptr) {
    data->graphics_layout = layout;
  }
}

static void OnBindViewports(reshade::api::command_list* cmd_list, uint32_t first, uint32_t count,
                            const reshade::api::viewport* viewports) {
  if (first + count > MAX_VIEWPORTS) return;
  auto* data = renodx::utils::data::Get<CommandListData>(cmd_list);
  if (data == nullptr) return;
  for (uint32_t index = 0; index < count; ++index) {
    const auto& viewport = viewports[index];
    data->viewports[first + index] = {
        .TopLeftX = viewport.x,
        .TopLeftY = viewport.y,
        .Width = viewport.width,
        .Height = viewport.height,
        .MinDepth = viewport.min_depth,
        .MaxDepth = viewport.max_depth,
    };
  }
  data->viewport_count = first + count;
}

static void OnBindScissorRects(reshade::api::command_list* cmd_list, uint32_t first, uint32_t count,
                               const reshade::api::rect* rects) {
  if (first + count > MAX_VIEWPORTS) return;
  auto* data = renodx::utils::data::Get<CommandListData>(cmd_list);
  if (data == nullptr) return;
  for (uint32_t index = 0; index < count; ++index) {
    const auto& rect = rects[index];
    data->scissors[first + index] = {.left = rect.left, .top = rect.top, .right = rect.right, .bottom = rect.bottom};
  }
  data->scissor_count = first + count;
}

static void OnBindPipelineStates(reshade::api::command_list* cmd_list, uint32_t count,
                                 const reshade::api::dynamic_state* states, const uint32_t* values) {
  auto* data = renodx::utils::data::Get<CommandListData>(cmd_list);
  if (data == nullptr) return;
  for (uint32_t index = 0; index < count; ++index) {
    if (states[index] == reshade::api::dynamic_state::primitive_topology) {
      data->topology = values[index];
    }
  }
}

static void OnBindRenderTargets(reshade::api::command_list* cmd_list, uint32_t count,
                                const reshade::api::resource_view* views, reshade::api::resource_view depth) {
  if (count > D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT) return;
  auto* device = cmd_list->get_device();
  if (device->get_api() != reshade::api::device_api::d3d12) return;
  auto* data = renodx::utils::data::Get<CommandListData>(cmd_list);
  if (data == nullptr) return;
  data->target_count = count;
  for (uint32_t index = 0; index < count; ++index) {
    data->targets[index] = {.ptr = static_cast<SIZE_T>(views[index].handle)};
  }
  data->depth = {.ptr = static_cast<SIZE_T>(depth.handle)};
  data->has_targets = true;

  if (count != ray_reconstruction::SURFACE_FORMATS.size()) return;
  std::array<reshade::api::resource, ray_reconstruction::SURFACE_FORMATS.size()> resources;
  for (size_t index = 0; index < resources.size(); ++index) {
    if (views[index].handle == 0) return;
    resources[index] = device->get_resource_from_view(views[index]);
    if (resources[index].handle == 0) return;
    if (device->get_resource_desc(resources[index]).texture.format != ray_reconstruction::SURFACE_FORMATS[index]) return;
  }
  normal_resource.store(resources[NORMAL_INDEX].handle, std::memory_order_relaxed);
  if (data->graphics_layout.handle != 0) {
    surface_layout.store(data->graphics_layout.handle, std::memory_order_relaxed);
  }
}

static void OnBarrier(reshade::api::command_list* cmd_list, uint32_t count, const reshade::api::resource* resources,
                      const reshade::api::resource_usage* old_states, const reshade::api::resource_usage* new_states) {
  if (is_enabled == 0.f) return;
  const uint64_t normal = normal_resource.load(std::memory_order_relaxed);
  if (normal == 0) return;
  for (uint32_t index = 0; index < count; ++index) {
    if (resources[index].handle == normal && old_states[index] == reshade::api::resource_usage::render_target
        && new_states[index] != reshade::api::resource_usage::render_target) {
      FixNormals(cmd_list, resources[index], new_states[index]);
      return;
    }
  }
}

static void OnPresent(reshade::api::command_queue* /*queue*/, reshade::api::swapchain* /*swapchain*/,
                      const reshade::api::rect* /*source_rect*/, const reshade::api::rect* /*dest_rect*/,
                      uint32_t /*dirty_rect_count*/, const reshade::api::rect* /*dirty_rects*/) {
  const uint64_t frame = pipeline_tracking::frame_index.load();
  const std::unique_lock lock(pass.mutex);
  std::erase_if(pass.retired, [frame](const RetiredCopy& retired) { return frame - retired.frame >= RETIRE_FRAME_COUNT; });
}

static void OnDestroyResource(reshade::api::device* /*device*/, reshade::api::resource resource) {
  uint64_t expected = resource.handle;
  normal_resource.compare_exchange_strong(expected, 0, std::memory_order_relaxed);
}

static void OnDestroyDevice(reshade::api::device* device) {
  if (device->get_api() != reshade::api::device_api::d3d12) return;
  const std::unique_lock lock(pass.mutex);
  pass.pipelines.clear();
  pass.target_heap.Reset();
  pass.copy.Reset();
  pass.copy_width = 0;
  pass.copy_height = 0;
  pass.retired.clear();
  normal_resource = 0;
  surface_layout = 0;
}

static renodx::utils::settings::Settings settings = {
    new renodx::utils::settings::Setting{
        .key = "TwoSidedSurfaceFix",
        .binding = &is_enabled,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Two-sided surface fix",
        .section = menu::FIXES,
        .tooltip = "Thin two-sided surfaces such as metal sheets no longer flicker with dark triangles.\n"
                   "Some right next to a torch or lamp still do.",
        .is_global = true,
    },
};

static void Attach() {
  reshade::register_event<reshade::addon_event::init_command_list>(OnInitCommandList);
  reshade::register_event<reshade::addon_event::destroy_command_list>(OnDestroyCommandList);
  reshade::register_event<reshade::addon_event::reset_command_list>(OnResetCommandList);
  reshade::register_event<reshade::addon_event::bind_pipeline>(OnBindPipeline);
  reshade::register_event<reshade::addon_event::bind_descriptor_tables>(OnBindDescriptorTables);
  reshade::register_event<reshade::addon_event::bind_viewports>(OnBindViewports);
  reshade::register_event<reshade::addon_event::bind_scissor_rects>(OnBindScissorRects);
  reshade::register_event<reshade::addon_event::bind_pipeline_states>(OnBindPipelineStates);
  reshade::register_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(OnBindRenderTargets);
  reshade::register_event<reshade::addon_event::barrier>(OnBarrier);
  reshade::register_event<reshade::addon_event::present>(OnPresent);
  reshade::register_event<reshade::addon_event::destroy_resource>(OnDestroyResource);
  reshade::register_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
}

static void Detach() {
  reshade::unregister_event<reshade::addon_event::init_command_list>(OnInitCommandList);
  reshade::unregister_event<reshade::addon_event::destroy_command_list>(OnDestroyCommandList);
  reshade::unregister_event<reshade::addon_event::reset_command_list>(OnResetCommandList);
  reshade::unregister_event<reshade::addon_event::bind_pipeline>(OnBindPipeline);
  reshade::unregister_event<reshade::addon_event::bind_descriptor_tables>(OnBindDescriptorTables);
  reshade::unregister_event<reshade::addon_event::bind_viewports>(OnBindViewports);
  reshade::unregister_event<reshade::addon_event::bind_scissor_rects>(OnBindScissorRects);
  reshade::unregister_event<reshade::addon_event::bind_pipeline_states>(OnBindPipelineStates);
  reshade::unregister_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(OnBindRenderTargets);
  reshade::unregister_event<reshade::addon_event::barrier>(OnBarrier);
  reshade::unregister_event<reshade::addon_event::present>(OnPresent);
  reshade::unregister_event<reshade::addon_event::destroy_resource>(OnDestroyResource);
  reshade::unregister_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
}

}  // namespace metroexodus::two_sided_surfaces
