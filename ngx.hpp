/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 *
 * Metro Exodus Enhanced Edition: NVIDIA's library for DLSS, as the game loaded it.
 */

#pragma once

#include <windows.h>
#include <d3d12.h>

#include <nvsdk_ngx.h>
#include <nvsdk_ngx_defs.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <vector>

namespace metroexodus::ngx {

using CreateFeatureFunction = NVSDK_NGX_Result(NVSDK_CONV*)(
    ID3D12GraphicsCommandList*, NVSDK_NGX_Feature, NVSDK_NGX_Parameter*, NVSDK_NGX_Handle**);
using ReleaseFeatureFunction = NVSDK_NGX_Result(NVSDK_CONV*)(NVSDK_NGX_Handle*);
using GetParametersFunction = NVSDK_NGX_Result(NVSDK_CONV*)(NVSDK_NGX_Parameter**);
using DestroyParametersFunction = NVSDK_NGX_Result(NVSDK_CONV*)(NVSDK_NGX_Parameter*);

struct Model {
  std::string label;
  unsigned int preset;
  std::string description;
};

struct Functions {
  CreateFeatureFunction create_feature = nullptr;
  ReleaseFeatureFunction release_feature = nullptr;
  GetParametersFunction allocate_parameters = nullptr;
  GetParametersFunction get_capabilities = nullptr;
  DestroyParametersFunction destroy_parameters = nullptr;
};

// How many frames a feature may still be in use by the GPU.
constexpr uint64_t RETIRED_FRAME_COUNT = 8;

static std::optional<std::string> Load(Functions* functions) {
  HMODULE module = GetModuleHandleW(L"_nvngx.dll");
  if (module == nullptr) return "no NGX";
  const auto get_function = [module](const char* name, auto* function) {
    *function = reinterpret_cast<std::remove_pointer_t<decltype(function)>>(GetProcAddress(module, name));
    return *function != nullptr;
  };
  if (!get_function("NVSDK_NGX_D3D12_CreateFeature", &functions->create_feature)
      || !get_function("NVSDK_NGX_D3D12_ReleaseFeature", &functions->release_feature)
      || !get_function("NVSDK_NGX_D3D12_AllocateParameters", &functions->allocate_parameters)
      || !get_function("NVSDK_NGX_D3D12_GetCapabilityParameters", &functions->get_capabilities)
      || !get_function("NVSDK_NGX_D3D12_DestroyParameters", &functions->destroy_parameters)) {
    return "NGX lacks a function";
  }
  return std::nullopt;
}

static std::vector<std::string> GetLabels(std::span<const Model> models) {
  std::vector<std::string> labels;
  std::ranges::transform(models, std::back_inserter(labels), &Model::label);
  return labels;
}

static std::string GetTooltip(std::string tooltip, std::span<const Model> models) {
  for (const auto& model : models) {
    tooltip += std::format("\n\n{}: {}", model.label, model.description);
  }
  return tooltip;
}

static std::array<uint32_t, 2> GetSize(ID3D12Resource* texture) {
  const D3D12_RESOURCE_DESC desc = texture->GetDesc();
  return {static_cast<uint32_t>(desc.Width), desc.Height};
}

}  // namespace metroexodus::ngx
