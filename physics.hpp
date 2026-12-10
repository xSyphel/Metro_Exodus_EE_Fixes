/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 *
 * Metro Exodus Enhanced Edition: keeps debris from being frozen in mid-air.
 *
 * The game puts dynamic bodies to sleep itself when it sets up joints, and
 * inside force fields far from the camera. PhysX zeroes a body's
 * velocity when that happens, so debris that is already flying stops in
 * mid-air. Every one of those calls goes through PxRigidDynamic::putToSleep,
 * so its vtable slot is replaced and the calls made from those places, told
 * apart by return address, are dropped.
 *
 * All addresses belong to one exact build of the game and of PhysX3_x64.dll.
 * Nothing is patched when either module differs.
 */

#pragma once

#include <windows.h>

#include <intrin.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

#include <include/reshade.hpp>

#include "../../utils/settings.hpp"
#include "./menu.hpp"

namespace metroexodus::physics {

constexpr DWORD GAME_TIMESTAMP = 0x6A9046B0;
constexpr DWORD PHYSX_TIMESTAMP = 0x5B27F808;

// PxRigidDynamic's vtable (PhysX 3.4).
constexpr uintptr_t RIGID_DYNAMIC_VTABLE_RVA = 0x1AA160;
constexpr size_t PUT_TO_SLEEP_SLOT = 0x248 / sizeof(void*);
constexpr uintptr_t PUT_TO_SLEEP_RVA = 0x4B3E0;

// Return addresses of the game's forced sleeps: deferred joint rebuild, joint
// create, shell joints, joint update, force field far from the camera.
constexpr std::array<uintptr_t, 5> BLOCKED_SLEEP_RETURN_RVAS = {0x7763FD, 0x766565, 0x76B295, 0x79BBA8, 0x750490};

using PutToSleepFunction = void (*)(void*);

static uintptr_t game_base = 0;
static PutToSleepFunction real_put_to_sleep = nullptr;
static void** put_to_sleep_slot = nullptr;
static std::string status = "Not installed";
static float physx_fix = 1.f;

static void PutToSleepDetour(void* body) {
  const uintptr_t return_rva = reinterpret_cast<uintptr_t>(_ReturnAddress()) - game_base;
  const bool is_forced = std::ranges::find(BLOCKED_SLEEP_RETURN_RVAS, return_rva) != BLOCKED_SLEEP_RETURN_RVAS.end();
  if (physx_fix != 0.f && is_forced) return;
  real_put_to_sleep(body);
}

static renodx::utils::settings::Settings settings = {
    new renodx::utils::settings::Setting{
        .key = "PhysXFix",
        .binding = &physx_fix,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "PhysX fix",
        .section = menu::FIXES,
        .tooltip = "Fixes debris that froze in mid-air because the game puts physics objects to sleep while they still move.",
        .is_global = true,
    },
};

static void Attach() {
  const auto module_matches = [](HMODULE module, DWORD timestamp) {
    if (module == nullptr) return false;
    const auto base = reinterpret_cast<uintptr_t>(module);
    const auto* dos_header = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt_headers = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos_header->e_lfanew);
    return nt_headers->FileHeader.TimeDateStamp == timestamp;
  };
  HMODULE game_module = GetModuleHandleW(nullptr);
  HMODULE physx_module = GetModuleHandleW(L"PhysX3_x64.dll");
  if (module_matches(game_module, GAME_TIMESTAMP) && module_matches(physx_module, PHYSX_TIMESTAMP)) {
    game_base = reinterpret_cast<uintptr_t>(game_module);
    const auto physx_base = reinterpret_cast<uintptr_t>(physx_module);
    auto** slot = reinterpret_cast<void**>(physx_base + RIGID_DYNAMIC_VTABLE_RVA) + PUT_TO_SLEEP_SLOT;
    const bool slot_expected = *slot == reinterpret_cast<void*>(physx_base + PUT_TO_SLEEP_RVA);
    DWORD old_protection = 0;
    if (slot_expected && VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &old_protection) != FALSE) {
      real_put_to_sleep = reinterpret_cast<PutToSleepFunction>(*slot);
      put_to_sleep_slot = slot;
      *slot = reinterpret_cast<void*>(&PutToSleepDetour);
      VirtualProtect(slot, sizeof(*slot), old_protection, &old_protection);
      status = "Installed";
    } else {
      status = "Not installed: unexpected code in PhysX";
    }
  } else {
    status = "Not installed: different game or PhysX build";
  }
  reshade::log::message(reshade::log::level::info, ("metroexodusphysics: " + status).c_str());
}

// ReShade reloads add-ons when the game recreates its device at launch, so the
// vtable must not point at this module any more.
static void Detach(bool is_process_ending) {
  if (is_process_ending || put_to_sleep_slot == nullptr) return;
  DWORD old_protection = 0;
  if (*put_to_sleep_slot == reinterpret_cast<void*>(&PutToSleepDetour)
      && VirtualProtect(put_to_sleep_slot, sizeof(*put_to_sleep_slot), PAGE_READWRITE, &old_protection) != FALSE) {
    *put_to_sleep_slot = reinterpret_cast<void*>(real_put_to_sleep);
    VirtualProtect(put_to_sleep_slot, sizeof(*put_to_sleep_slot), old_protection, &old_protection);
  }
  put_to_sleep_slot = nullptr;
}

}  // namespace metroexodus::physics
