/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 *
 * Metro Exodus Enhanced Edition: another model for DLSS super resolution.
 *
 * The model is chosen when a DLSS feature is created. The game's call is
 * answered by a feature of the same size with the chosen one, and its own is
 * left alone. Should anything fail, the game's own call goes ahead.
 */

#pragma once

#include <d3d12.h>

#include <nvsdk_ngx.h>
#include <nvsdk_ngx_defs.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <shared_mutex>
#include <string>
#include <utility>
#include <vector>

#include <deps/imgui/imgui.h>
#include <include/reshade.hpp>

#include "../../utils/settings.hpp"
#include "./menu.hpp"
#include "./ngx.hpp"
#include "./pipeline_tracking.hpp"

namespace metroexodus::super_resolution {

// Measured with nvngx_dlss.dll 310.9.16: the others are the same as one of these.
static const std::array<ngx::Model, 4> CNN_MODELS = {{
    {.label = "A", .preset = 1, .description = "Soft, follows changes of light quickly."},
    {.label = "C", .preset = 3, .description = "Favors fast motion over a stable image, noisier."},
    {.label = "D", .preset = 4, .description = "The most stable of them, changes of light lag behind."},
    {.label = "F", .preset = NVSDK_NGX_DLSS_Hint_Render_Preset_F, .description = "Made for DLAA and Ultra Performance, very smooth and soft."},
}};
static const std::array<ngx::Model, 4> TRANSFORMER_MODELS = {{
    {.label = "J", .preset = NVSDK_NGX_DLSS_Hint_Render_Preset_J, .description = "1st generation. Sharp, the least ghosting, flickers a little more than K."},
    {.label = "K", .preset = NVSDK_NGX_DLSS_Hint_Render_Preset_K, .description = "1st generation. Sharp and stable, NVIDIA's default."},
    {.label = "L", .preset = NVSDK_NGX_DLSS_Hint_Render_Preset_L, .description = "2nd generation. Most detail and the least flicker, the heaviest."},
    {.label = "M", .preset = NVSDK_NGX_DLSS_Hint_Render_Preset_M, .description = "2nd generation. Nearly the detail of L, lighter, changes of light lag behind."},
}};

enum class ModelType : uint8_t {
  GAME,
  CNN,
  TRANSFORMER,
};

// What the game creates its feature with.
constexpr int GAME_FLAGS = NVSDK_NGX_DLSS_Feature_Flags_IsHDR | NVSDK_NGX_DLSS_Feature_Flags_MVLowRes
                           | NVSDK_NGX_DLSS_Feature_Flags_DepthInverted;

struct Feature {
  std::array<uint32_t, 2> render_size = {};
  std::array<uint32_t, 2> output_size = {};
  unsigned int preset = 0;
  NVSDK_NGX_Handle* handle = nullptr;
  NVSDK_NGX_Parameter* parameters = nullptr;
  uint64_t retired_frame = 0;
};

struct State {
  std::shared_mutex mutex;
  ngx::Functions ngx;
  Feature current;
  std::vector<Feature> retired;
  bool has_failed = false;
};

static State state;

static float model_type = 0.f;
// Indices of the models of each type.
static float cnn_model = 2.f;
static float transformer_model = 1.f;

static bool IsType(ModelType candidate) {
  return model_type == static_cast<float>(candidate);
}

// None for what the game chooses.
static const ngx::Model* GetModel() {
  if (IsType(ModelType::CNN)) return &CNN_MODELS[std::min(static_cast<size_t>(cnn_model), CNN_MODELS.size() - 1)];
  if (IsType(ModelType::TRANSFORMER)) {
    return &TRANSFORMER_MODELS[std::min(static_cast<size_t>(transformer_model), TRANSFORMER_MODELS.size() - 1)];
  }
  return nullptr;
}

static void Log(const std::string& message, reshade::log::level level = reshade::log::level::info) {
  reshade::log::message(level, ("metroexodussr: " + message).c_str());
}

// The caller holds the lock.
static void ReleaseRetired(uint64_t frame) {
  std::erase_if(state.retired, [frame](const Feature& feature) {
    if (frame - feature.retired_frame < ngx::RETIRED_FRAME_COUNT) return false;
    state.ngx.release_feature(feature.handle);
    state.ngx.destroy_parameters(feature.parameters);
    return true;
  });
}

// Does what the game asked DLSS for. Returns whether it did, otherwise the game's own call has to.
template <typename EvaluateFunction>
static bool Evaluate(EvaluateFunction evaluate, ID3D12GraphicsCommandList* cmd_list, NVSDK_NGX_Parameter* parameters) {
  const uint64_t frame = pipeline_tracking::frame_index.load();
  const std::unique_lock lock(state.mutex);
  ReleaseRetired(frame);
  const auto retire_current = [frame] {
    if (state.current.handle == nullptr) return;
    state.current.retired_frame = frame;
    state.retired.push_back(std::exchange(state.current, {}));
  };
  const auto* model = GetModel();
  if (model == nullptr) {
    retire_current();
    state.has_failed = false;
    return false;
  }
  const unsigned int preset = model->preset;
  if (state.has_failed || cmd_list == nullptr || parameters == nullptr) return false;

  ID3D12Resource* color = nullptr;
  ID3D12Resource* output = nullptr;
  parameters->Get(NVSDK_NGX_Parameter_Color, &color);
  parameters->Get(NVSDK_NGX_Parameter_Output, &output);
  if (color == nullptr || output == nullptr) return false;
  const auto render_size = ngx::GetSize(color);
  const auto output_size = ngx::GetSize(output);
  const auto fail = [](const std::string& message) {
    state.has_failed = true;
    Log(message, reshade::log::level::warning);
    return false;
  };
  auto& feature = state.current;
  bool is_new = false;
  if (feature.render_size != render_size || feature.output_size != output_size || feature.preset != preset) {
    retire_current();
    if (!state.retired.empty()) return false;
    if (state.ngx.create_feature == nullptr) {
      if (const auto error = ngx::Load(&state.ngx); error.has_value()) return fail(*error);
    }
    Feature next = {.render_size = render_size, .output_size = output_size, .preset = preset};
    if (NVSDK_NGX_FAILED(state.ngx.allocate_parameters(&next.parameters)) || next.parameters == nullptr) {
      return fail("no NGX parameters");
    }
    int flags = GAME_FLAGS;
    parameters->Get(NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags, &flags);
    int quality = NVSDK_NGX_PerfQuality_Value_Balanced;
    parameters->Get(NVSDK_NGX_Parameter_PerfQualityValue, &quality);
    next.parameters->Set(NVSDK_NGX_Parameter_CreationNodeMask, 1u);
    next.parameters->Set(NVSDK_NGX_Parameter_VisibilityNodeMask, 1u);
    next.parameters->Set(NVSDK_NGX_Parameter_Width, render_size[0]);
    next.parameters->Set(NVSDK_NGX_Parameter_Height, render_size[1]);
    next.parameters->Set(NVSDK_NGX_Parameter_OutWidth, output_size[0]);
    next.parameters->Set(NVSDK_NGX_Parameter_OutHeight, output_size[1]);
    next.parameters->Set(NVSDK_NGX_Parameter_PerfQualityValue, quality);
    next.parameters->Set(NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags, flags);
    // Otherwise NGX keeps its memory.
    next.parameters->Set(NVSDK_NGX_Parameter_FreeMemOnReleaseFeature, 1);
    for (const char* name : {
             NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_DLAA,
             NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Quality,
             NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Balanced,
             NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_Performance,
             NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_UltraPerformance,
             NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_UltraQuality,
         }) {
      next.parameters->Set(name, preset);
    }
    const auto result = state.ngx.create_feature(cmd_list, NVSDK_NGX_Feature_SuperSampling, next.parameters, &next.handle);
    if (NVSDK_NGX_FAILED(result) || next.handle == nullptr) {
      state.ngx.destroy_parameters(next.parameters);
      return fail(std::format("not created, {:#010x}", static_cast<uint32_t>(result)));
    }
    feature = next;
    is_new = true;
    Log(std::format("model {}: {} x {} to {} x {}, quality {}, flags {:#x}", model->label, render_size[0], render_size[1],
                    output_size[0], output_size[1], quality, flags));
  }
  if (is_new) {
    parameters->Set(NVSDK_NGX_Parameter_Reset, 1);
  }
  const auto result = evaluate(cmd_list, feature.handle, parameters, nullptr);
  if (NVSDK_NGX_FAILED(result)) return fail(std::format("evaluation failed, {:#010x}", static_cast<uint32_t>(result)));
  return true;
}

// While ray reconstruction or the game's DLSS takes its place. Evaluate does not run then to release the old ones.
static void Retire() {
  const uint64_t frame = pipeline_tracking::frame_index.load();
  const std::unique_lock lock(state.mutex);
  ReleaseRetired(frame);
  if (state.current.handle == nullptr) return;
  state.current.retired_frame = frame;
  state.retired.push_back(std::exchange(state.current, {}));
}

static void OnDestroyDevice(reshade::api::device* device) {
  if (device->get_api() != reshade::api::device_api::d3d12) return;
  const std::unique_lock lock(state.mutex);
  // The game may have shut NGX down already, with all of its features.
  state.current = {};
  state.retired.clear();
  state.has_failed = false;
}

static renodx::utils::settings::Settings settings = {
    new renodx::utils::settings::Setting{
        .key = "DlssModelType",
        .binding = &model_type,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 0.f,
        .label = "DLSS model type",
        .section = menu::IMPROVEMENTS,
        .tooltip = "Game: what the game or the NVIDIA app chooses.\n"
                   "CNN: older convolutional networks, light and soft.\n"
                   "Transformer: newer networks, sharper and heavier.\n\n"
                   "Has no effect when using ray reconstruction.",
        .labels = {"Game", "CNN", "Transformer"},
        .is_global = true,
    },
    new renodx::utils::settings::Setting{
        .key = "DlssCnnModel",
        .binding = &cnn_model,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 2.f,
        .label = "DLSS model",
        .section = menu::IMPROVEMENTS,
        .tooltip = ngx::GetTooltip("DLSS models:", CNN_MODELS) + "\n\nHas no effect when using ray reconstruction.",
        .labels = ngx::GetLabels(CNN_MODELS),
        .is_global = true,
        .is_visible = [] { return IsType(ModelType::CNN); },
    },
    new renodx::utils::settings::Setting{
        .key = "DlssTransformerModel",
        .binding = &transformer_model,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 1.f,
        .label = "DLSS model",
        .section = menu::IMPROVEMENTS,
        .tooltip = ngx::GetTooltip("DLSS models:", TRANSFORMER_MODELS) + "\n\nHas no effect when using ray reconstruction.",
        .labels = ngx::GetLabels(TRANSFORMER_MODELS),
        .is_global = true,
        .is_visible = [] { return IsType(ModelType::TRANSFORMER); },
    },
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::CUSTOM,
        .section = menu::IMPROVEMENTS,
        .on_draw = [] {
          if (const auto* model = GetModel(); model != nullptr) {
            ImGui::TextDisabled("%s", model->description.c_str());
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

}  // namespace metroexodus::super_resolution
