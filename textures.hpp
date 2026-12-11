/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <span>
#include <string>
#include <vector>

#include <deps/imgui/imgui.h>
#include <include/reshade.hpp>

#include "../../utils/settings.hpp"
#include "./menu.hpp"

namespace metroexodus::textures {

constexpr DWORD GAME_TIMESTAMP = 0x6A9046B0;

constexpr uintptr_t POOL_SETUP_RVA = 0x383BA0;
constexpr size_t POOL_SETUP_SIZE = 0x254;

// Zero until the pools are built, -1 while they are being built.
constexpr uintptr_t POOLS_GUARD_RVA = 0x2FFBF48;
constexpr uintptr_t POOLS_RVA = 0x2FFBF50;
constexpr size_t POOL_STRIDE = 0x58;
constexpr size_t SLOT_SIZE = 0x20;

constexpr std::array<uint32_t, 4> MULTIPLIERS = {1, 2, 4, 8};

// Head of the game's pool structure.
struct TexturePool {
  const std::byte* slots;
  uint16_t capacity;
  uint16_t count;
  uint32_t padding;
  uint32_t resolution;
};
static_assert(offsetof(TexturePool, count) == 0xA);
static_assert(offsetof(TexturePool, resolution) == 0x10);

struct PoolPatch {
  uint32_t stock_count;
  uintptr_t count_rva;
  std::vector<uint8_t> stock_opcode;
  // Replaces the stock opcode; its immediate is the count / patched_divisor.
  std::vector<uint8_t> patched_opcode;
  uint32_t patched_divisor;
  size_t immediate_size;
  // lea rdx, [rax+disp32], the end of the slot array; zero when derived from the count.
  uintptr_t end_rva = 0;
};

static const std::array<PoolPatch, 4> POOL_PATCHES = {{
    // imul r8d, r9d (= 2), imm8 fits the 4 bytes of lea r8d, [rbx+imm8] and reaches 254.
    {
        .stock_count = 24,
        .count_rva = 0x383C3F,
        .stock_opcode = {0x44, 0x8D, 0x43},
        .patched_opcode = {0x45, 0x6B, 0xC1},
        .patched_divisor = 2,
        .immediate_size = sizeof(uint8_t),
    },
    {
        .stock_count = 91,
        .count_rva = 0x383C4F,
        .stock_opcode = {0xBF},
        .patched_opcode = {0xBF},
        .patched_divisor = 1,
        .immediate_size = sizeof(uint32_t),
        .end_rva = 0x383C7B,
    },
    {
        .stock_count = 260,
        .count_rva = 0x383CB6,
        .stock_opcode = {0xBF},
        .patched_opcode = {0xBF},
        .patched_divisor = 1,
        .immediate_size = sizeof(uint32_t),
        .end_rva = 0x383CE2,
    },
    {
        .stock_count = 624,
        .count_rva = 0x383D1D,
        .stock_opcode = {0xBF},
        .patched_opcode = {0xBF},
        .patched_divisor = 1,
        .immediate_size = sizeof(uint32_t),
        .end_rva = 0x383D49,
    },
}};
constexpr std::array<uint8_t, 3> END_OPCODE = {0x48, 0x8D, 0x90};

static uintptr_t game_base = 0;
static float pool_size = 0.f;
static std::string status = "Not installed";

static renodx::utils::settings::Settings settings = {
    new renodx::utils::settings::Setting{
        .key = "PoolSize",
        .binding = &pool_size,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 0.f,
        .label = "Texture pool size",
        .section = menu::RENDERING,
        .tooltip = "Raises how many high resolution textures the game keeps in memory, for fewer blurry or late loading\n"
                   "textures.\n"
                   "Extra VRAM: 2x 1.5 GB, 4x 4.5 GB, 8x 10.6 GB.\n"
                   "Needs a restart.",
        .labels = {"Default", "2x", "4x", "8x"},
        .is_global = true,
    },
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::CUSTOM,
        .section = menu::DEBUG,
        .on_draw = [] {
          if (game_base == 0) return false;
          const auto guard = std::atomic_ref(*reinterpret_cast<int32_t*>(game_base + POOLS_GUARD_RVA)).load();
          if (guard == 0 || guard == -1) {
            ImGui::TextUnformatted("Pools not created yet");
            return false;
          }
          for (size_t index = 0; index < POOL_PATCHES.size(); ++index) {
            const auto* pool = reinterpret_cast<const TexturePool*>(game_base + POOLS_RVA + (index * POOL_STRIDE));
            uint32_t used = 0;
            for (size_t slot = 0; slot < pool->count; ++slot) {
              // Read while the game may swap textures: only compared with null and shown.
              const auto* texture = reinterpret_cast<void* const volatile*>(pool->slots + (slot * SLOT_SIZE));
              if (*texture != nullptr) {
                ++used;
              }
            }
            ImGui::TextUnformatted(std::format("{}: {} / {} loaded (game default {})", pool->resolution, used,
                                               pool->count, POOL_PATCHES[index].stock_count)
                                       .c_str());
          }
          return false;
        },
    },
};

// Needs the saved pool size.
static void Attach() {
  const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
  const auto* dos_header = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
  const auto* nt_headers = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos_header->e_lfanew);

  // May already hold an earlier patch: ReShade reloads add-ons when the device is recreated.
  const bool build_matches = nt_headers->FileHeader.TimeDateStamp == GAME_TIMESTAMP;
  const bool code_matches = build_matches && std::ranges::any_of(MULTIPLIERS, [base](uint32_t multiplier) {
    return std::ranges::all_of(POOL_PATCHES, [base, multiplier](const PoolPatch& patch) {
      const uint32_t count = patch.stock_count * multiplier;
      const auto* count_code = reinterpret_cast<const uint8_t*>(base + patch.count_rva);
      const auto instruction_matches = [count_code, &patch](const std::vector<uint8_t>& opcode, uint32_t immediate) {
        return std::ranges::equal(opcode, std::span(count_code, opcode.size()))
               && std::memcmp(count_code + opcode.size(), &immediate, patch.immediate_size) == 0;
      };
      if (!instruction_matches(patch.patched_opcode, count / patch.patched_divisor)
          && !(multiplier == 1 && instruction_matches(patch.stock_opcode, count))) {
        return false;
      }
      if (patch.end_rva == 0) return true;
      const uint32_t end = count * SLOT_SIZE;
      const auto* end_code = reinterpret_cast<const uint8_t*>(base + patch.end_rva);
      return std::ranges::equal(END_OPCODE, std::span(end_code, END_OPCODE.size()))
             && std::memcmp(end_code + END_OPCODE.size(), &end, sizeof(end)) == 0;
    });
  });

  if (!build_matches) {
    status = "Not installed: different game build";
  } else if (!code_matches) {
    status = "Not installed: unexpected code in the game";
  } else {
    game_base = base;
    const uint32_t multiplier =
        MULTIPLIERS[static_cast<size_t>(std::clamp(pool_size, 0.f, static_cast<float>(MULTIPLIERS.size() - 1)))];
    auto* setup_code = reinterpret_cast<void*>(base + POOL_SETUP_RVA);
    DWORD old_protection = 0;
    if (std::atomic_ref(*reinterpret_cast<int32_t*>(base + POOLS_GUARD_RVA)).load() != 0) {
      status = "Pools were already created; the sizes below are in use";
    } else if (VirtualProtect(setup_code, POOL_SETUP_SIZE, PAGE_EXECUTE_READWRITE, &old_protection) == FALSE) {
      status = "Not installed: could not change code protection";
    } else {
      for (const auto& patch : POOL_PATCHES) {
        const uint32_t count = patch.stock_count * multiplier;
        const uint32_t immediate = count / patch.patched_divisor;
        auto* count_code = reinterpret_cast<uint8_t*>(base + patch.count_rva);
        std::ranges::copy(patch.patched_opcode, count_code);
        std::memcpy(count_code + patch.patched_opcode.size(), &immediate, patch.immediate_size);
        if (patch.end_rva != 0) {
          const uint32_t end = count * SLOT_SIZE;
          std::memcpy(reinterpret_cast<void*>(base + patch.end_rva + END_OPCODE.size()), &end, sizeof(end));
        }
      }
      VirtualProtect(setup_code, POOL_SETUP_SIZE, old_protection, &old_protection);
      FlushInstructionCache(GetCurrentProcess(), setup_code, POOL_SETUP_SIZE);
      status = std::format("Installed: {}x pools", multiplier);
    }
  }
  reshade::log::message(reshade::log::level::info, ("metroexodustextures: " + status).c_str());
}

}  // namespace metroexodus::textures
