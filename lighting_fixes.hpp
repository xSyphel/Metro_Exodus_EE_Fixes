/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <windows.h>
#include <d3d12.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <format>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include <embed/shaders.h>
#include <include/reshade.hpp>

#include "../../utils/data.hpp"
#include "../../utils/hash.hpp"
#include "../../utils/settings.hpp"
#include "./menu.hpp"
#include "./pipeline_tracking.hpp"
#include "./ray_reconstruction.hpp"

namespace metroexodus::lighting_fixes {

// What is left out to find out what causes something.
enum class LightTest : uint8_t {
  NOTHING,
  ROUGH_BOUNCE_LIGHT,
  GLOSSY_BOUNCE_LIGHT,
  BOUNCE_LIGHT,
  LAMP_FIXES,
  LAMPS,
  LAMP_OPENNESS,
  FILL_LAMPS,
  SKIN_BLUR,
  // The bounce light fix without one of its parts.
  BOUNCE_RAY_START,
  BOUNCE_PROBE_SPEED,
  BOUNCE_HIT_LIGHT,
  // On glossy surfaces with ray reconstruction: only the highlight of the bounce light, or only the reflections.
  REFLECTIONS,
  BOUNCE_HIGHLIGHT,
  // With ray reconstruction: the highlight of a single bounce ray at most as bright as a mirror makes it.
  CAPPED_HIGHLIGHT,
};

enum class PassKind : uint8_t {
  // codes: guarded
  GUARDED,
  // Has the motion vectors bound.
  LIGHT_HISTORY,
  // codes: guarded, guarded and without any blur, the same with what the motion vector copy averaged
  LIGHT_BLUR,
  // Light in a grid of probes. codes: guarded, guarded and quicker
  PROBES,
  // codes: guarded, with the storm shadow fix, with the beam trail fix, with both
  FOG_LIGHTING,
  // codes: also behind opaque surfaces
  FOG_CELLS,
  // codes: also of the particles, for light without any history: not of what is near
  DEPTH_OF_FIELD,
  // Puts the indirect light together.
  INDIRECT_LIGHT,
  // Traces bounce light.
  BOUNCE_RAYS,
  // What bounce rays hit.
  BOUNCE_HITS,
  // What reflection rays hit.
  REFLECTION_HITS,
  // What the water's reflection rays hit, with codes as REFLECTION_HITS.
  WATER_HITS,
  // Traces reflections.
  REFLECTION_TRACE,
  // Where the game looks for reflections in water. codes: a ray for every pixel
  WATER_RAYS,
  // codes: rays first
  WATER,
  // The lamps and fires.
  LOCAL_LIGHTS,
  // Puts the light on the surfaces, and blurs it on skin.
  SKIN,
};

constexpr size_t VARIANT_COUNT = 30;
// The variants with motion vectors are the odd ones.
constexpr size_t VARIANTS_PER_MODE = 2;
// Of the reflection trace: a pair for each RaysFirst mode.
constexpr size_t VARIANTS_PER_FAMILY = 6;
constexpr size_t METAL_VARIANTS = 6;
// The fix and the metal's rays switched by flags, also writing down distances (reflectionsource.py).
constexpr size_t FLAGGED_REFLECTION_VARIANTS = 12;
// Without the screen space reflection fix; an empty slot is the game's own pass.
constexpr size_t UNFIXED_REFLECTION_VARIANTS = 18;
constexpr size_t UNFIXED_METAL_VARIANTS = 24;
// Of the flagged ones.
constexpr uint32_t WRITES_DISTANCE = 1;
constexpr uint32_t VOTES = 2;
constexpr uint32_t ROUGH_METAL_RAYS = 4;
constexpr uint32_t SCREEN_SPACE_FIX = 8;
// In the 4th constant of the reflection ray passes, above the ray count (reflectiondistance.py).
constexpr uint32_t SKY_FOR_MISSES = 256;
constexpr size_t FAST_HISTORY_VARIANT = 2;
constexpr size_t RAW_HISTORY_VARIANT = 3;
constexpr size_t STEADY_HISTORY_VARIANT = 4;
constexpr size_t RAW_BLUR_VARIANT = 1;
constexpr size_t STEADY_BLUR_VARIANT = 2;
constexpr size_t RAW_COMPOSITE_VARIANT = 4;
// Reads light_level.cs's levels through the appended root parameter.
constexpr size_t GLOSSY_CAP_VARIANT = 12;
// What a pixel's glossy light may be at most, times the squared mean of the roots of its neighbors'.
constexpr float SPARKLE_LIMIT = 2.5f;
constexpr size_t NO_BOUNCE_LIGHT_VARIANT = 5;
constexpr size_t RAW_TEST_VARIANTS = 6;
constexpr size_t RAW_GLOSSY_TEST_VARIANTS = 9;
// The raw combine, without the game's hold of specular light to its 3x3 neighbors.
constexpr size_t RAW_SKIN_VARIANT = 2;
constexpr size_t REFLECTION_DISTANCE_VARIANTS = 5;
// The light at reflection ray hits by where it comes from (refldump.py), of 1B1547DB.
constexpr size_t REFLECTION_DUMP_VARIANTS = 10;
// The same 14, lit from the side the ray sees (backface.py).
constexpr size_t BACK_FACE_VARIANTS = 14;
// What each bounce ray hits, of 1A4D3269.
constexpr size_t RAY_DUMP_VARIANT = 1;
// The light at bounce ray hits by where it comes from (hitdump.py), of 14E5E8AF.
constexpr size_t HIT_DUMP_VARIANT = 2;
// Lamp light at bounce ray hits blurred by how far the ray went (lampblur.py), and its dump.
constexpr size_t LAMP_BLUR_VARIANT = 3;
constexpr size_t LAMP_BLUR_DUMP_VARIANT = 4;
// Bounce rays that pass through particles (particles.py): as the game starts them, the next one outside.
constexpr size_t SEE_THROUGH_VARIANT = 2;
// Depth of field: particles blurred, sharp, the game's; then the same writing the guides.
constexpr size_t DEPTH_OF_FIELD_FAMILY = 3;
constexpr size_t DEPTH_OF_FIELD_GUIDE_VARIANTS = DEPTH_OF_FIELD_FAMILY;
constexpr std::span<const uint8_t> NO_CODE;

struct PatchedShader {
  uint32_t hash;
  // Cheap filter in front of the hash: the game creates thousands of pipelines.
  size_t stock_size;
  PassKind kind;
  std::array<std::span<const uint8_t>, VARIANT_COUNT> codes;
};

static const std::array<PatchedShader, 81> PATCHED_SHADERS = {{
    {.hash = 0x0515AF5D, .stock_size = 7688, .kind = PassKind::GUARDED, .codes = {__black_fix_0515AF5D}},
    {.hash = 0x0AE92558, .stock_size = 7700, .kind = PassKind::GUARDED, .codes = {__black_fix_0AE92558}},
    {.hash = 0x0DD96992, .stock_size = 12528, .kind = PassKind::LIGHT_HISTORY, .codes = {__black_fix_0DD96992, __quick_light_0DD96992, __fast_light_0DD96992, __raw_light_0DD96992, __steady_light_0DD96992}},
    {.hash = 0x14E5E8AF, .stock_size = 12344, .kind = PassKind::BOUNCE_HITS, .codes = {__black_fix_14E5E8AF, __bounce_light_14E5E8AF, {}, __lamp_blur_14E5E8AF, {}}},
    {.hash = 0x1A4D3269, .stock_size = 5284, .kind = PassKind::BOUNCE_RAYS, .codes = {__outside_1A4D3269, {}, __clear_1A4D3269, __clear_outside_1A4D3269}},
    // With the lower ray tracing settings of the game, which trace every second or fourth pixel per frame.
    {.hash = 0x5E9A47FF, .stock_size = 5320, .kind = PassKind::BOUNCE_RAYS, .codes = {__outside_5E9A47FF, NO_CODE, __clear_5E9A47FF, __clear_outside_5E9A47FF}},
    {.hash = 0x1760FA85, .stock_size = 5332, .kind = PassKind::BOUNCE_RAYS, .codes = {__outside_1760FA85, NO_CODE, __clear_1760FA85, __clear_outside_1760FA85}},
    {.hash = 0x1B1547DB, .stock_size = 16440, .kind = PassKind::REFLECTION_HITS, .codes = {__black_fix_1B1547DB, __reflected_fixed_1B1547DB, __reflected_clear_1B1547DB, __reflected_blur_1B1547DB, __reflected_both_1B1547DB, __reflected_distance_plain_1B1547DB, __reflected_rays_fixed_1B1547DB, __reflected_rays_clear_1B1547DB, __reflected_rays_blur_1B1547DB, __reflected_rays_both_1B1547DB, {}, {}, {}, {}, NO_CODE, __reflected_back_fixed_1B1547DB, __reflected_back_clear_1B1547DB, __reflected_back_blur_1B1547DB, __reflected_back_both_1B1547DB, NO_CODE, __reflected_rays_back_fixed_1B1547DB, __reflected_rays_back_clear_1B1547DB, __reflected_rays_back_blur_1B1547DB, __reflected_rays_back_both_1B1547DB, {}, {}, {}, {}}},
    {.hash = 0xD38553AD, .stock_size = 16040, .kind = PassKind::REFLECTION_HITS, .codes = {__black_fix_D38553AD, __reflected_fixed_D38553AD, __reflected_clear_D38553AD, __reflected_blur_D38553AD, __reflected_both_D38553AD, NO_CODE, NO_CODE, NO_CODE, NO_CODE, NO_CODE, NO_CODE, NO_CODE, NO_CODE, NO_CODE, NO_CODE, __reflected_back_fixed_D38553AD, __reflected_back_clear_D38553AD, __reflected_back_blur_D38553AD, __reflected_back_both_D38553AD}},
    // Water reads no roughness, so it keeps sharp lamps.
    {.hash = 0xD8EDEACC, .stock_size = 15260, .kind = PassKind::WATER_HITS, .codes = {__black_fix_D8EDEACC, __reflected_fixed_D8EDEACC, __reflected_clear_D8EDEACC, __reflected_fixed_D8EDEACC, __reflected_clear_D8EDEACC, __water_distance_plain_D8EDEACC, __water_distance_fixed_D8EDEACC, __water_distance_clear_D8EDEACC, __water_distance_fixed_D8EDEACC, __water_distance_clear_D8EDEACC, NO_CODE, NO_CODE, NO_CODE, NO_CODE, NO_CODE, __reflected_back_fixed_D8EDEACC, __reflected_back_clear_D8EDEACC, __reflected_back_fixed_D8EDEACC, __reflected_back_clear_D8EDEACC, NO_CODE, __water_distance_back_fixed_D8EDEACC, __water_distance_back_clear_D8EDEACC, __water_distance_back_fixed_D8EDEACC, __water_distance_back_clear_D8EDEACC}},
    {.hash = 0x2EB0FA42, .stock_size = 2679, .kind = PassKind::GUARDED, .codes = {__black_fix_2EB0FA42}},
    {.hash = 0x2FBD6569, .stock_size = 12380, .kind = PassKind::BOUNCE_HITS, .codes = {__black_fix_2FBD6569, __bounce_light_2FBD6569, NO_CODE, __lamp_blur_2FBD6569}},
    {.hash = 0x42022C40, .stock_size = 12556, .kind = PassKind::LIGHT_HISTORY, .codes = {__black_fix_42022C40, __quick_light_42022C40, __fast_light_42022C40, __raw_light_42022C40, __steady_light_42022C40}},
    {.hash = 0x51430F80, .stock_size = 8099, .kind = PassKind::SKIN, .codes = {__black_fix_51430F80, {}, __raw_unclamped_51430F80}},
    {.hash = 0x523E998B, .stock_size = 2779, .kind = PassKind::GUARDED, .codes = {__black_fix_523E998B}},
    {.hash = 0x56C6B691, .stock_size = 9652, .kind = PassKind::LIGHT_BLUR, .codes = {__black_fix_56C6B691, __raw_light_56C6B691, __steady_blur_56C6B691}},
    {.hash = 0x584BA0BD, .stock_size = 2855, .kind = PassKind::GUARDED, .codes = {__black_fix_584BA0BD}},
    {.hash = 0x60312BA5, .stock_size = 7656, .kind = PassKind::GUARDED, .codes = {__black_fix_60312BA5}},
    {.hash = 0x60E717D8, .stock_size = 5748, .kind = PassKind::GUARDED, .codes = {__black_fix_60E717D8}},
    {.hash = 0x6162F415, .stock_size = 12568, .kind = PassKind::LIGHT_HISTORY, .codes = {__black_fix_6162F415, __quick_light_6162F415, __fast_light_6162F415, __raw_light_6162F415, __steady_light_6162F415}},
    {.hash = 0x673E123C, .stock_size = 5768, .kind = PassKind::GUARDED, .codes = {__black_fix_673E123C}},
    {.hash = 0x69584205, .stock_size = 6164, .kind = PassKind::GUARDED, .codes = {__black_fix_69584205}},
    {.hash = 0x6DD0D828, .stock_size = 12388, .kind = PassKind::BOUNCE_HITS, .codes = {__black_fix_6DD0D828, __bounce_light_6DD0D828, NO_CODE, __lamp_blur_6DD0D828}},
    {.hash = 0xAAC38A5B, .stock_size = 9652, .kind = PassKind::LIGHT_BLUR, .codes = {__black_fix_AAC38A5B, __raw_light_AAC38A5B, __steady_blur_AAC38A5B}},
    {.hash = 0xB30E34A9, .stock_size = 9652, .kind = PassKind::LIGHT_BLUR, .codes = {__black_fix_B30E34A9, __raw_light_B30E34A9, __steady_blur_B30E34A9}},
    {.hash = 0xCAB9214D, .stock_size = 9652, .kind = PassKind::LIGHT_BLUR, .codes = {__black_fix_CAB9214D, __raw_light_CAB9214D, __steady_blur_CAB9214D}},
    {.hash = 0xCF209C8D, .stock_size = 5112, .kind = PassKind::GUARDED, .codes = {__black_fix_CF209C8D}},
    {.hash = 0xD07146D1, .stock_size = 5600, .kind = PassKind::GUARDED, .codes = {__black_fix_D07146D1}},
    {.hash = 0xE0BA1F1B, .stock_size = 7652, .kind = PassKind::INDIRECT_LIGHT, .codes = {__black_fix_E0BA1F1B, __calm_light_E0BA1F1B, {}, {}, __raw_light_E0BA1F1B, {}, {}, {}, {}, {}, {}, {}, __raw_glossy_cap_E0BA1F1B}},
    {.hash = 0xEC624D0D, .stock_size = 10572, .kind = PassKind::BOUNCE_HITS, .codes = {__black_fix_EC624D0D, __bounce_light_EC624D0D}},
    {.hash = 0xF73C8C5A, .stock_size = 3691, .kind = PassKind::GUARDED, .codes = {__black_fix_F73C8C5A}},
    {.hash = 0xF9B8D3B8, .stock_size = 3023, .kind = PassKind::GUARDED, .codes = {__black_fix_F9B8D3B8}},
    {.hash = 0x781A8795, .stock_size = 3640, .kind = PassKind::GUARDED, .codes = {__black_fix_781A8795}},
    {.hash = 0x80D7914D, .stock_size = 3536, .kind = PassKind::GUARDED, .codes = {__black_fix_80D7914D}},
    {.hash = 0x8FD1FA59, .stock_size = 3692, .kind = PassKind::PROBES, .codes = {__black_fix_8FD1FA59, __quick_light_8FD1FA59}},
    // Depth of field, also composites the particles.
    {.hash = 0x8454AF2E, .stock_size = 10486, .kind = PassKind::DEPTH_OF_FIELD, .codes = {__particle_dof_8454AF2E, __sharp_dof_8454AF2E, NO_CODE, __particle_dof_guides_8454AF2E, __sharp_dof_guides_8454AF2E, __dof_guides_8454AF2E}},
    {.hash = 0x3486E040, .stock_size = 2484, .kind = PassKind::FOG_CELLS, .codes = {__fog_integration}},
    {.hash = 0xC3B6B747, .stock_size = 13180, .kind = PassKind::FOG_LIGHTING, .codes = {__black_fix_C3B6B747, __fog_shadow_C3B6B747, __black_fix_fast_C3B6B747, __fog_shadow_fast_C3B6B747}},
    {.hash = 0xDB33B0B7, .stock_size = 15388, .kind = PassKind::FOG_LIGHTING, .codes = {__black_fix_DB33B0B7, __fog_shadow_DB33B0B7, __black_fix_fast_DB33B0B7, __fog_shadow_fast_DB33B0B7}},
    {.hash = 0x46A30F7A, .stock_size = 9212, .kind = PassKind::REFLECTION_TRACE, .codes = {__reflections_46A30F7A, __reflections_motion_46A30F7A}},
    {.hash = 0xDADAECBD, .stock_size = 6856, .kind = PassKind::REFLECTION_TRACE, .codes = {__reflections_DADAECBD, __reflections_motion_DADAECBD}},
    {.hash = 0xDD9E385D, .stock_size = 8300, .kind = PassKind::REFLECTION_TRACE, .codes = {__reflections_DD9E385D, __reflections_motion_DD9E385D, __reflections_rays_DD9E385D, __reflections_rays_motion_DD9E385D, __reflections_rays_weapon_DD9E385D, __reflections_rays_weapon_motion_DD9E385D, __reflections_metal_DD9E385D, __reflections_metal_motion_DD9E385D, __reflections_metal_rays_DD9E385D, __reflections_metal_rays_motion_DD9E385D, __reflections_metal_rays_weapon_DD9E385D, __reflections_metal_rays_weapon_motion_DD9E385D, __reflections_source_DD9E385D, __reflections_source_motion_DD9E385D, __reflections_source_rays_DD9E385D, __reflections_source_rays_motion_DD9E385D, __reflections_source_rays_weapon_DD9E385D, __reflections_source_rays_weapon_motion_DD9E385D, NO_CODE, NO_CODE, __reflections_rays_unfixed_DD9E385D, NO_CODE, __reflections_rays_weapon_unfixed_DD9E385D, NO_CODE, __reflections_metal_unfixed_DD9E385D, NO_CODE, __reflections_metal_rays_unfixed_DD9E385D, NO_CODE, __reflections_metal_rays_weapon_unfixed_DD9E385D}},
    {.hash = 0xE2279C83, .stock_size = 19664, .kind = PassKind::REFLECTION_TRACE, .codes = {__reflections_E2279C83, __reflections_motion_E2279C83}},
    {.hash = 0xF4AD2DEA, .stock_size = 6620, .kind = PassKind::REFLECTION_TRACE, .codes = {__reflections_F4AD2DEA, __reflections_motion_F4AD2DEA}},
    {.hash = 0x018B5278, .stock_size = 31510, .kind = PassKind::WATER, .codes = {__water_rays_018B5278}},
    {.hash = 0x069F59DE, .stock_size = 31138, .kind = PassKind::WATER, .codes = {__water_rays_069F59DE}},
    {.hash = 0x0EFED485, .stock_size = 10386, .kind = PassKind::WATER_RAYS, .codes = {__water_rays_0EFED485}},
    {.hash = 0x1365B1EB, .stock_size = 10454, .kind = PassKind::WATER_RAYS, .codes = {__water_rays_1365B1EB}},
    {.hash = 0x170E8FCE, .stock_size = 10766, .kind = PassKind::WATER_RAYS, .codes = {__water_rays_170E8FCE}},
    {.hash = 0x1FF87CED, .stock_size = 11402, .kind = PassKind::WATER_RAYS, .codes = {__water_rays_1FF87CED}},
    {.hash = 0x2029B128, .stock_size = 30122, .kind = PassKind::WATER, .codes = {__water_rays_2029B128}},
    {.hash = 0x3CA53F43, .stock_size = 30726, .kind = PassKind::WATER, .codes = {__water_rays_3CA53F43}},
    {.hash = 0x4692CE3C, .stock_size = 31218, .kind = PassKind::WATER, .codes = {__water_rays_4692CE3C}},
    {.hash = 0x469A08CC, .stock_size = 30342, .kind = PassKind::WATER, .codes = {__water_rays_469A08CC}},
    {.hash = 0x55803651, .stock_size = 30846, .kind = PassKind::WATER, .codes = {__water_rays_55803651}},
    {.hash = 0x57C7F7E4, .stock_size = 30838, .kind = PassKind::WATER, .codes = {__water_rays_57C7F7E4}},
    {.hash = 0x5B054785, .stock_size = 10378, .kind = PassKind::WATER_RAYS, .codes = {__water_rays_5B054785}},
    {.hash = 0x5D2AEFE0, .stock_size = 31306, .kind = PassKind::WATER, .codes = {__water_rays_5D2AEFE0}},
    {.hash = 0x682478E0, .stock_size = 10446, .kind = PassKind::WATER_RAYS, .codes = {__water_rays_682478E0}},
    {.hash = 0x6B07F324, .stock_size = 11066, .kind = PassKind::WATER_RAYS, .codes = {__water_rays_6B07F324}},
    {.hash = 0x709A1A08, .stock_size = 11002, .kind = PassKind::WATER_RAYS, .codes = {__water_rays_709A1A08}},
    {.hash = 0x73B228E1, .stock_size = 11074, .kind = PassKind::WATER_RAYS, .codes = {__water_rays_73B228E1}},
    {.hash = 0x8376AEAB, .stock_size = 30346, .kind = PassKind::WATER, .codes = {__water_rays_8376AEAB}},
    {.hash = 0x94EC706A, .stock_size = 10378, .kind = PassKind::WATER_RAYS, .codes = {__water_rays_94EC706A}},
    {.hash = 0x9ADFCA22, .stock_size = 31130, .kind = PassKind::WATER, .codes = {__water_rays_9ADFCA22}},
    {.hash = 0x9CA79BEE, .stock_size = 10386, .kind = PassKind::WATER_RAYS, .codes = {__water_rays_9CA79BEE}},
    {.hash = 0xA16EFCF0, .stock_size = 31682, .kind = PassKind::WATER, .codes = {__water_rays_A16EFCF0}},
    {.hash = 0xA722A23F, .stock_size = 30118, .kind = PassKind::WATER, .codes = {__water_rays_A722A23F}},
    {.hash = 0xB07FBDC1, .stock_size = 10994, .kind = PassKind::WATER_RAYS, .codes = {__water_rays_B07FBDC1}},
    {.hash = 0xB16AA6DE, .stock_size = 11394, .kind = PassKind::WATER_RAYS, .codes = {__water_rays_B16AA6DE}},
    {.hash = 0xB3F0143B, .stock_size = 31210, .kind = PassKind::WATER, .codes = {__water_rays_B3F0143B}},
    {.hash = 0xBA435823, .stock_size = 31314, .kind = PassKind::WATER, .codes = {__water_rays_BA435823}},
    {.hash = 0xDD76F38C, .stock_size = 30502, .kind = PassKind::WATER, .codes = {__water_rays_DD76F38C}},
    {.hash = 0xE5F3579B, .stock_size = 11002, .kind = PassKind::WATER_RAYS, .codes = {__water_rays_E5F3579B}},
    {.hash = 0xEA041225, .stock_size = 31690, .kind = PassKind::WATER, .codes = {__water_rays_EA041225}},
    {.hash = 0xEE221096, .stock_size = 10994, .kind = PassKind::WATER_RAYS, .codes = {__water_rays_EE221096}},
    {.hash = 0xF17BEB44, .stock_size = 31518, .kind = PassKind::WATER, .codes = {__water_rays_F17BEB44}},
    {.hash = 0xF359E45C, .stock_size = 30730, .kind = PassKind::WATER, .codes = {__water_rays_F359E45C}},
    {.hash = 0xFB62BD22, .stock_size = 30506, .kind = PassKind::WATER, .codes = {__water_rays_FB62BD22}},
    {.hash = 0xFDB6F79A, .stock_size = 10758, .kind = PassKind::WATER_RAYS, .codes = {__water_rays_FDB6F79A}},
    {.hash = 0x0BB11023, .stock_size = 9583, .kind = PassKind::LOCAL_LIGHTS, .codes = {__weapon_light_0BB11023, {}, {}, {}}},
}};

struct PatchedPipeline {
  PassKind kind = PassKind::GUARDED;
  uint32_t hash = 0;
  reshade::api::pipeline original = {0};
  std::array<reshade::api::pipeline, VARIANT_COUNT> variants = {};
  reshade::api::pipeline_layout layout = {0};
  // Of a light history pass: copies its motion vectors.
  reshade::api::pipeline motion_copy = {0};
  // Of a light blur pass: what there is around every pixel.
  reshade::api::pipeline level = {0};
  // Of the pass that puts the indirect light together: writes down what it reads.
  reshade::api::pipeline capture = {0};
};

struct __declspec(uuid("f2a0c1de-9b43-4c6e-8f5b-6a1f0d7e9c25")) CommandListData {
  // The bound pass when it needs work before its dispatch.
  PatchedPipeline pass;
  bool is_active = false;
  // The bound variant reads through the appended t1, which is bound just before the dispatch.
  bool reads_appended_buffer = false;
};

// The thread group size of the light history passes.
constexpr uint32_t HISTORY_GROUP_SIZE = 16;
constexpr uint64_t MOTION_HEADER_SIZE = 16;
// What is measured of the light of a thread group: four floats behind the motion vectors.
constexpr uint64_t LIGHT_CHANGE_SIZE = 16;
// And what came along from the previous frame for every pixel, behind that: light_records.hlsli.
constexpr uint64_t RECORD_BYTES = 8;
// What light_level.cs makes of it.
constexpr uint64_t LEVEL_BYTES = 8;
// Of copy_motion.cs.
constexpr uint32_t HAS_PREVIOUS = 1;
constexpr uint32_t HAS_PREVIOUS_LEVELS = 2;
constexpr uint32_t WANTS_RECORDS = 4;

struct MotionVectors {
  std::shared_mutex mutex;
  struct Buffer {
    reshade::api::resource resource = {0};
    uint64_t gpu_address = 0;
    uint64_t size = 0;
  };
  // Written in turn, as a copy reads the previous one.
  std::array<Buffer, 2> buffers;
  std::array<Buffer, 2> levels;
  // Outgrown ones, possibly still in use by the GPU.
  std::vector<reshade::api::resource> retired;
  size_t current = 0;
  size_t current_level = 0;
  uint64_t copied_frame = 0;
  uint64_t level_frame = 0;
  std::array<uint32_t, 2> size = {};
};

static renodx::utils::data::ParallelFlatHashMap<uint64_t, PatchedPipeline, std::shared_mutex> patched_pipelines;

// Built off the game's threads: compiled in its pipeline creation, they stalled loading until it crashed.
struct VariantJob {
  reshade::api::device* device = nullptr;
  reshade::api::pipeline original = {0};
  reshade::api::pipeline_layout layout = {0};
  const PatchedShader* shader = nullptr;
  bool has_injected_params = false;
};

struct VariantBuilder {
  std::mutex mutex;
  std::condition_variable wake;
  std::deque<VariantJob> jobs;
  std::thread thread;
  bool is_stopping = false;
};
static VariantBuilder variant_builder;
static MotionVectors motion_vectors;
// Command lists with is_active set. While it is zero, dispatches need no lookup.
static std::atomic<uint32_t> active_list_count = 0;

static float black_fix = 1.f;
static float bounce_fix = 1.f;
static float particle_fix = 2.f;
static float lamp_blur = 2.f;
// Not saved: which part of the indirect light is left out.
static float light_test = 0.f;
static float ssr_fix = 1.f;
static float reflection_light_fix = 1.f;
// Reflection rays hitting a back face see that side lit.
static float back_face_fix = 0.f;
// 1, 2 or 4 reflection rays per pixel, with ray reconstruction.
static float reflection_rays = 1.f;
static float glossy_fix = 1.f;
static float sparkle_fix = 1.f;
// Where screen space reflections miss, neighboring pixels pick the same fallback: ray or probe.
static float ssr_fallback = 1.f;
static float rays_first = 0.f;
static float water_fix = 1.f;
// Off, weapon or everything; also used by rt_shadows.hpp. Disabled for now.
static float screen_space_shadows = 0.f;
static float storm_fix = 1.f;
static float beam_trail_fix = 1.f;
static float fog_cells_fix = 1.f;
static float smoke_blur_fix = 1.f;

static bool IsLightTest(LightTest candidate) {
  return light_test == static_cast<float>(candidate);
}

// Whether the lamps are as the game has them.
static bool IsLampTest() {
  return light_test >= static_cast<float>(LightTest::LAMP_FIXES) && light_test <= static_cast<float>(LightTest::FILL_LAMPS);
}

// Both are done in rt_shadows.hpp, or the first one here while there are no rays.
static bool HasLampShadowsOnWeapon() {
  return screen_space_shadows != 0.f && !IsLampTest();
}

static bool HasLampShadowsOnEverything() {
  return screen_space_shadows == 2.f;
}

static void Log(const std::string& message, reshade::log::level level = reshade::log::level::info) {
  reshade::log::message(level, ("metroexoduslighting: " + message).c_str());
}

// Made by light_level.cs before the blur pass of this frame or the last.
static bool HasLevels() {
  const std::shared_lock lock(motion_vectors.mutex);
  return motion_vectors.level_frame != 0 && pipeline_tracking::frame_index.load() - motion_vectors.level_frame <= 1;
}

static bool HasMotionVectors() {
  const std::shared_lock lock(motion_vectors.mutex);
  return motion_vectors.copied_frame != 0
         && pipeline_tracking::frame_index.load() - motion_vectors.copied_frame <= 2;
}

// The variant without motion vectors that fits the settings; an empty slot is the game's own pass.
static size_t GetReflectionVariant(const PatchedPipeline& patched) {
  size_t mode = static_cast<size_t>(rays_first) * VARIANTS_PER_MODE;
  if (mode >= VARIANTS_PER_FAMILY) mode = 0;
  const bool is_fixed = ssr_fix != 0.f;
  // Their noise needs a denoiser.
  if (ray_reconstruction::UsesRawLight()) {
    const size_t metal = (is_fixed ? METAL_VARIANTS : UNFIXED_METAL_VARIANTS) + mode;
    if (patched.variants[metal].handle != 0) return metal;
  }
  const size_t family = (is_fixed ? 0 : UNFIXED_REFLECTION_VARIANTS);
  // The other screen space passes have no rays first.
  return family + (patched.variants[family + mode].handle != 0 ? mode : 0);
}

// Of what reflection rays hit, counted from the first one with the distance for those writing it down.
static size_t GetReflectionHitsVariant() {
  if (reflection_light_fix == 0.f) return 0;
  return 1 + (particle_fix == 2.f ? 1 : 0) + (lamp_blur == 2.f ? 2 : 0) + (back_face_fix != 0.f ? BACK_FACE_VARIANTS : 0);
}

// Without the guides; an empty slot is the game's own pass.
static size_t GetDepthOfFieldVariant() {
  size_t variant = DEPTH_OF_FIELD_FAMILY - 1;
  if (ray_reconstruction::UsesRawLight()) {
    variant = 1;
  } else if (smoke_blur_fix != 0.f && ray_reconstruction::is_everything_blurred.load()) {
    // Glass is in the particle layer without depth and would blur with the background.
    variant = 0;
  }
  return variant;
}

static reshade::api::pipeline SelectPipeline(const PatchedPipeline& patched) {
  reshade::api::pipeline selected = {0};
  switch (patched.kind) {
    case PassKind::GUARDED:
      if (black_fix != 0.f) {
        selected = patched.variants[0];
      }
      break;
    case PassKind::LIGHT_BLUR:
      if (ray_reconstruction::UsesRawLight()) {
        const bool is_steady = patched.variants[STEADY_BLUR_VARIANT].handle != 0 && patched.level.handle != 0 && HasMotionVectors();
        selected = patched.variants[is_steady ? STEADY_BLUR_VARIANT : RAW_BLUR_VARIANT];
      } else if (black_fix != 0.f) {
        selected = patched.variants[0];
      }
      break;
    case PassKind::LIGHT_HISTORY:
    case PassKind::PROBES:
      if (patched.kind == PassKind::LIGHT_HISTORY && ray_reconstruction::UsesRawLight()) {
        selected = patched.variants[RAW_HISTORY_VARIANT];
      } else if (bounce_fix != 0.f && !(patched.kind == PassKind::PROBES && IsLightTest(LightTest::BOUNCE_PROBE_SPEED))) {
        selected = patched.variants[1];
      } else if (black_fix != 0.f) {
        selected = patched.variants[0];
      }
      break;
    case PassKind::INDIRECT_LIGHT:
      if (IsLightTest(LightTest::BOUNCE_LIGHT)) {
        selected = patched.variants[ray_reconstruction::UsesRawLight() ? RAW_TEST_VARIANTS + 2 : NO_BOUNCE_LIGHT_VARIANT];
      } else if (IsLightTest(LightTest::ROUGH_BOUNCE_LIGHT)) {
        selected = patched.variants[ray_reconstruction::UsesRawLight() ? RAW_TEST_VARIANTS : 2];
      } else if (IsLightTest(LightTest::GLOSSY_BOUNCE_LIGHT)) {
        selected = patched.variants[ray_reconstruction::UsesRawLight() ? RAW_TEST_VARIANTS + 1 : 3];
      } else if (ray_reconstruction::UsesRawLight() && IsLightTest(LightTest::REFLECTIONS)) {
        selected = patched.variants[RAW_GLOSSY_TEST_VARIANTS];
      } else if (ray_reconstruction::UsesRawLight() && IsLightTest(LightTest::BOUNCE_HIGHLIGHT)) {
        selected = patched.variants[RAW_GLOSSY_TEST_VARIANTS + 1];
      } else if (ray_reconstruction::UsesRawLight() && IsLightTest(LightTest::CAPPED_HIGHLIGHT)) {
        selected = patched.variants[RAW_GLOSSY_TEST_VARIANTS + 2];
      } else if (ray_reconstruction::UsesRawLight()) {
        const bool is_capped = (glossy_fix != 0.f || sparkle_fix != 0.f) && patched.variants[GLOSSY_CAP_VARIANT].handle != 0
                               && HasLevels();
        selected = patched.variants[is_capped ? GLOSSY_CAP_VARIANT : RAW_COMPOSITE_VARIANT];
      } else if (bounce_fix != 0.f) {
        selected = patched.variants[1];
      } else if (black_fix != 0.f) {
        selected = patched.variants[0];
      }
      break;
    case PassKind::BOUNCE_RAYS: {
      const bool is_corrected = bounce_fix != 0.f && !IsLightTest(LightTest::BOUNCE_RAY_START);
      const auto& see_through = patched.variants[SEE_THROUGH_VARIANT + (is_corrected ? 1 : 0)];
      if (particle_fix != 0.f && see_through.handle != 0) {
        selected = see_through;
      } else if (is_corrected) {
        selected = patched.variants[0];
      }
      break;
    }
    case PassKind::BOUNCE_HITS: {
      const bool is_corrected = bounce_fix != 0.f && !IsLightTest(LightTest::BOUNCE_HIT_LIGHT);
      if (is_corrected && lamp_blur != 0.f && patched.variants[LAMP_BLUR_VARIANT].handle != 0) {
        selected = patched.variants[LAMP_BLUR_VARIANT];
      } else if (bounce_fix != 0.f || black_fix != 0.f) {
        selected = patched.variants[is_corrected ? 1 : 0];
      }
      break;
    }
    case PassKind::REFLECTION_HITS:
    case PassKind::WATER_HITS:
      if (reflection_light_fix != 0.f || black_fix != 0.f) {
        selected = patched.variants[GetReflectionHitsVariant()];
      }
      break;
    case PassKind::FOG_LIGHTING:
      if (storm_fix != 0.f || beam_trail_fix != 0.f || black_fix != 0.f) {
        selected = patched.variants[(storm_fix != 0.f ? 1 : 0) + (beam_trail_fix != 0.f ? 2 : 0)];
      }
      break;
    case PassKind::FOG_CELLS:
      if (fog_cells_fix != 0.f) {
        selected = patched.variants[0];
      }
      break;
    case PassKind::DEPTH_OF_FIELD:
      selected = patched.variants[GetDepthOfFieldVariant()];
      break;
    case PassKind::REFLECTION_TRACE: {
      const size_t first = GetReflectionVariant(patched);
      const auto& with_motion = patched.variants[first + 1];
      selected = (with_motion.handle != 0 && HasMotionVectors() ? with_motion : patched.variants[first]);
      break;
    }
    case PassKind::WATER_RAYS:
      if (water_fix != 0.f) {
        selected = patched.variants[0];
      }
      break;
    case PassKind::LOCAL_LIGHTS:
      if (IsLightTest(LightTest::LAMPS)) {
        selected = patched.variants[1];
      } else if (IsLightTest(LightTest::LAMP_OPENNESS)) {
        selected = patched.variants[2];
      } else if (IsLightTest(LightTest::FILL_LAMPS)) {
        selected = patched.variants[3];
      } else if (HasLampShadowsOnWeapon()) {
        selected = patched.variants[0];
      }
      break;
    case PassKind::SKIN:
      if (IsLightTest(LightTest::SKIN_BLUR)) {
        selected = patched.variants[1];
      } else if (ray_reconstruction::UsesRawLight()) {
        selected = patched.variants[RAW_SKIN_VARIANT];
      } else if (black_fix != 0.f) {
        selected = patched.variants[0];
      }
      break;
    case PassKind::WATER:
      if (water_fix != 0.f) {
        selected = patched.variants[0];
      }
      break;
    default:
      break;
  }
  return (selected.handle != 0 ? selected : patched.original);
}

// For code that bound something else in between; never the motion vector variant.
static reshade::api::pipeline GetBoundPipeline(reshade::api::pipeline original) {
  PatchedPipeline patched;
  if (!patched_pipelines.if_contains(original.handle, [&patched](const auto& entry) { patched = entry.second; })) {
    return original;
  }
  if (patched.kind == PassKind::REFLECTION_TRACE) {
    const auto& variant = patched.variants[GetReflectionVariant(patched)];
    return (variant.handle != 0 ? variant : original);
  }
  return SelectPipeline(patched);
}

// From the game's subobjects, with the pass's shader at shader_index.
static std::array<reshade::api::pipeline, VARIANT_COUNT> CreateVariants(
    reshade::api::device* device, reshade::api::pipeline_layout layout,
    std::span<const reshade::api::pipeline_subobject> stock_subobjects, size_t shader_index,
    const PatchedShader& patched_shader, bool has_injected_params) {
  std::array<reshade::api::pipeline, VARIANT_COUNT> variants = {};
  auto shader = *static_cast<const reshade::api::shader_desc*>(stock_subobjects[shader_index].data);
  std::vector subobjects(stock_subobjects.begin(), stock_subobjects.end());
  subobjects[shader_index].data = &shader;
  const auto kind = patched_shader.kind;
  for (size_t variant = 0; variant < VARIANT_COUNT; ++variant) {
    const auto& code = patched_shader.codes[variant];
    if (code.empty()) continue;
    // The motion vectors and the reflection distance come through appended root parameters.
    if (kind == PassKind::REFLECTION_TRACE
        && (variant % VARIANTS_PER_MODE == 1
            || (variant >= FLAGGED_REFLECTION_VARIANTS && variant < UNFIXED_REFLECTION_VARIANTS))
        && !has_injected_params) {
      continue;
    }
    if ((kind == PassKind::REFLECTION_HITS || kind == PassKind::WATER_HITS)
        && variant % BACK_FACE_VARIANTS >= REFLECTION_DISTANCE_VARIANTS
        && !has_injected_params) {
      continue;
    }
    if (kind == PassKind::LIGHT_HISTORY && !has_injected_params
        && (variant == FAST_HISTORY_VARIANT || variant == STEADY_HISTORY_VARIANT)) {
      continue;
    }
    if (kind == PassKind::LIGHT_BLUR && variant == STEADY_BLUR_VARIANT && !has_injected_params) continue;
    if (kind == PassKind::DEPTH_OF_FIELD && variant >= DEPTH_OF_FIELD_GUIDE_VARIANTS
        && variant < DEPTH_OF_FIELD_GUIDE_VARIANTS + DEPTH_OF_FIELD_FAMILY && !has_injected_params) {
      continue;
    }
    if (kind == PassKind::INDIRECT_LIGHT && variant == GLOSSY_CAP_VARIANT && !has_injected_params) continue;
    // The dumps write through them.
    const bool is_dump = (kind == PassKind::BOUNCE_RAYS && variant == RAY_DUMP_VARIANT)
                         || (kind == PassKind::BOUNCE_HITS && (variant == HIT_DUMP_VARIANT || variant == LAMP_BLUR_DUMP_VARIANT));
    if (is_dump && !has_injected_params) continue;
    shader.code = code.data();
    shader.code_size = code.size();
    if (!device->create_pipeline(layout, static_cast<uint32_t>(subobjects.size()), subobjects.data(), &variants[variant])) {
      variants[variant] = {0};
      Log(std::format("could not create variant {} of {:#010x}", variant, patched_shader.hash), reshade::log::level::error);
    }
  }
  return variants;
}

static void BuildVariants() {
  while (true) {
    VariantJob job;
    {
      std::unique_lock lock(variant_builder.mutex);
      variant_builder.wake.wait(lock, [] { return variant_builder.is_stopping || !variant_builder.jobs.empty(); });
      if (variant_builder.is_stopping) return;
      job = variant_builder.jobs.front();
      variant_builder.jobs.pop_front();
    }
    reshade::api::shader_desc shader = {};
    const reshade::api::pipeline_subobject subobject = {
        .type = reshade::api::pipeline_subobject_type::compute_shader,
        .count = 1,
        .data = &shader,
    };
    auto variants = CreateVariants(job.device, job.layout, std::span(&subobject, 1), 0, *job.shader, job.has_injected_params);
    reinterpret_cast<ID3D12RootSignature*>(job.layout.handle)->Release();
    // Not into another pass the game made at the same address meanwhile.
    bool is_stored = false;
    patched_pipelines.modify_if(job.original.handle, [&](auto& entry) {
      auto& [handle, patched] = entry;
      if (patched.hash != job.shader->hash || patched.layout.handle != job.layout.handle) return;
      patched.variants = variants;
      is_stored = true;
    });
    if (is_stored) continue;
    // The game destroyed the pass meanwhile.
    for (const auto& variant : variants) {
      if (variant.handle == 0) continue;
      job.device->destroy_pipeline(variant);
    }
  }
}

static void QueueVariants(const VariantJob& job) {
  reinterpret_cast<ID3D12RootSignature*>(job.layout.handle)->AddRef();
  const std::unique_lock lock(variant_builder.mutex);
  variant_builder.jobs.push_back(job);
  if (!variant_builder.thread.joinable()) {
    variant_builder.is_stopping = false;
    variant_builder.thread = std::thread(BuildVariants);
  }
  variant_builder.wake.notify_one();
}

// Jobs not begun are dropped. join: false when the process ends, where the thread is gone already.
static void StopBuildingVariants(bool join) {
  {
    const std::unique_lock lock(variant_builder.mutex);
    variant_builder.is_stopping = true;
    for (const auto& job : variant_builder.jobs) {
      reinterpret_cast<ID3D12RootSignature*>(job.layout.handle)->Release();
    }
    variant_builder.jobs.clear();
  }
  variant_builder.wake.notify_one();
  if (!variant_builder.thread.joinable()) return;
  if (join) {
    variant_builder.thread.join();
  } else {
    variant_builder.thread.detach();
  }
}

static void OnInitPipeline(reshade::api::device* device, reshade::api::pipeline_layout layout, uint32_t subobject_count,
                           const reshade::api::pipeline_subobject* subobjects, reshade::api::pipeline pipeline) {
  if (device->get_api() != reshade::api::device_api::d3d12) return;
  const std::span stock_subobjects(subobjects, subobject_count);
  const auto subobject = std::ranges::find_if(stock_subobjects, [](const auto& candidate) {
    return candidate.count == 1
           && (candidate.type == reshade::api::pipeline_subobject_type::pixel_shader
               || candidate.type == reshade::api::pipeline_subobject_type::compute_shader);
  });
  if (subobject == stock_subobjects.end()) return;

  const auto& shader = *static_cast<const reshade::api::shader_desc*>(subobject->data);
  if (shader.code == nullptr) return;
  if (std::ranges::find(PATCHED_SHADERS, shader.code_size, &PatchedShader::stock_size) == PATCHED_SHADERS.end()) return;
  const uint32_t hash = renodx::utils::hash::ComputeCRC32(static_cast<const uint8_t*>(shader.code), shader.code_size);
  const auto patched_shader = std::ranges::find(PATCHED_SHADERS, hash, &PatchedShader::hash);
  if (patched_shader == PATCHED_SHADERS.end()) return;

  const bool has_injected_params = pipeline_tracking::injected_layouts.contains(layout.handle);
  PatchedPipeline patched = {.kind = patched_shader->kind, .hash = hash, .original = pipeline, .layout = layout};
  // A compute pass alone is built again later from its shader.
  const bool is_queued = subobject->type == reshade::api::pipeline_subobject_type::compute_shader
                         && std::ranges::all_of(stock_subobjects, [&](const auto& candidate) {
                              return &candidate == &*subobject
                                     || (candidate.type == reshade::api::pipeline_subobject_type::dynamic_pipeline_states
                                         && candidate.count == 0);
                            });
  if (!is_queued) {
    patched.variants = CreateVariants(device, layout, stock_subobjects,
                                      static_cast<size_t>(subobject - stock_subobjects.begin()), *patched_shader,
                                      has_injected_params);
  }
  if (patched.kind == PassKind::DEPTH_OF_FIELD && !has_injected_params) {
    Log("the depth of field pass has no room for ray reconstruction's guides", reshade::log::level::warning);
  }
  if (patched.kind == PassKind::LIGHT_HISTORY && has_injected_params) {
    reshade::api::shader_desc copy_desc = {.code = __copy_motion.data(), .code_size = __copy_motion.size()};
    const reshade::api::pipeline_subobject copy_subobject = {
        .type = reshade::api::pipeline_subobject_type::compute_shader,
        .count = 1,
        .data = &copy_desc,
    };
    if (!device->create_pipeline(layout, 1, &copy_subobject, &patched.motion_copy)) {
      patched.motion_copy = {0};
      Log(std::format("could not create the motion vector copy for {:#010x}", hash), reshade::log::level::error);
    }
  }
  if (patched.kind == PassKind::LIGHT_BLUR && has_injected_params) {
    reshade::api::shader_desc level_desc = {.code = __light_level.data(), .code_size = __light_level.size()};
    const reshade::api::pipeline_subobject level_subobject = {
        .type = reshade::api::pipeline_subobject_type::compute_shader,
        .count = 1,
        .data = &level_desc,
    };
    if (!device->create_pipeline(layout, 1, &level_subobject, &patched.level)) {
      patched.level = {0};
      Log(std::format("could not create the level pass for {:#010x}", hash), reshade::log::level::error);
    }
  }
  patched_pipelines.insert_or_assign(pipeline.handle, patched);
  pipeline_tracking::Track(pipeline);
  if (is_queued) {
    QueueVariants({.device = device, .original = pipeline, .layout = layout, .shader = &*patched_shader,
                   .has_injected_params = has_injected_params});
  }
}

static void OnDestroyPipeline(reshade::api::device* device, reshade::api::pipeline pipeline) {
  if (!pipeline_tracking::MayBeTracked(pipeline)) return;
  PatchedPipeline patched;
  patched_pipelines.erase_if(pipeline.handle, [&patched](const auto& entry) {
    patched = entry.second;
    return true;
  });
  for (const auto& variant : patched.variants) {
    if (variant.handle == 0) continue;
    device->destroy_pipeline(variant);
  }
  for (const auto& added : {patched.motion_copy, patched.level, patched.capture}) {
    if (added.handle == 0) continue;
    device->destroy_pipeline(added);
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
  }
}

// Runs after the game's own bind, so this one wins.
static void OnBindPipeline(reshade::api::command_list* cmd_list, reshade::api::pipeline_stage /*stages*/,
                           reshade::api::pipeline pipeline) {
  const bool may_be_tracked = pipeline_tracking::MayBeTracked(pipeline);
  if (!may_be_tracked && active_list_count.load(std::memory_order_relaxed) == 0) return;

  PatchedPipeline patched;
  if (may_be_tracked) {
    patched_pipelines.if_contains(pipeline.handle, [&patched](const auto& entry) { patched = entry.second; });
  }
  const bool is_active = patched.original.handle != 0
                         && (patched.kind == PassKind::LIGHT_HISTORY || patched.kind == PassKind::REFLECTION_TRACE
                             || (patched.kind == PassKind::LIGHT_BLUR && patched.variants[STEADY_BLUR_VARIANT].handle != 0)
                             || (patched.kind == PassKind::INDIRECT_LIGHT && patched.variants[GLOSSY_CAP_VARIANT].handle != 0)
                             || ((patched.kind == PassKind::REFLECTION_HITS || patched.kind == PassKind::WATER_HITS)
                                 && patched.variants[REFLECTION_DISTANCE_VARIANTS].handle != 0)
                             || (patched.kind == PassKind::DEPTH_OF_FIELD
                                 && patched.variants[DEPTH_OF_FIELD_GUIDE_VARIANTS].handle != 0)
                         );
  if (auto* data = renodx::utils::data::Get<CommandListData>(cmd_list); data != nullptr) {
    SetActive(data, is_active);
    if (is_active) {
      data->pass = patched;
      data->reads_appended_buffer = false;
    }
  }
  if (patched.original.handle == 0) return;

  const auto selected = SelectPipeline(patched);
  if (selected.handle == patched.original.handle) return;
  // Bound natively: ReShade's bind would also set topology and blend state.
  reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native())
      ->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(selected.handle));
  if (patched.kind == PassKind::REFLECTION_TRACE || patched.kind == PassKind::LIGHT_BLUR
      || patched.kind == PassKind::INDIRECT_LIGHT) {
    if (auto* data = renodx::utils::data::Get<CommandListData>(cmd_list); data != nullptr) {
      size_t reading_variant = GetReflectionVariant(patched) + 1;
      if (patched.kind == PassKind::LIGHT_BLUR) {
        reading_variant = STEADY_BLUR_VARIANT;
      } else if (patched.kind == PassKind::INDIRECT_LIGHT) {
        reading_variant = GLOSSY_CAP_VARIANT;
      }
      data->reads_appended_buffer = selected.handle == patched.variants[reading_variant].handle;
    }
  }
}

// The caller holds the lock. Returns whether it is large enough now.
static bool EnsureBuffer(reshade::api::device* device, uint64_t byte_size, MotionVectors::Buffer* buffer) {
  if (buffer->size >= byte_size) return true;
  if (buffer->resource.handle != 0) {
    motion_vectors.retired.push_back(buffer->resource);
    *buffer = {};
  }
  const reshade::api::resource_desc desc(
      byte_size, reshade::api::memory_heap::gpu_only,
      reshade::api::resource_usage::shader_resource | reshade::api::resource_usage::unordered_access);
  if (!device->create_resource(desc, nullptr, reshade::api::resource_usage::general, &buffer->resource)) return false;
  buffer->gpu_address = reinterpret_cast<ID3D12Resource*>(buffer->resource.handle)->GetGPUVirtualAddress();
  buffer->size = byte_size;
  return true;
}

// A buffer decays to common between submissions; its readers may follow in the same one.
static void MakeReadable(ID3D12GraphicsCommandList* native_list, const MotionVectors::Buffer& buffer) {
  const D3D12_RESOURCE_BARRIER barrier = {
      .Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
      .Transition = {
          .pResource = reinterpret_cast<ID3D12Resource*>(buffer.resource.handle),
          .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
          .StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
          .StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
      },
  };
  native_list->ResourceBarrier(1, &barrier);
}

// Just before a light history pass, whose bindings the copy shader shares.
static void CopyMotionVectors(reshade::api::command_list* cmd_list, const PatchedPipeline& pass,
                                                uint32_t group_count_x, uint32_t group_count_y) {
  reshade::api::pipeline measured = {0};
  if (ray_reconstruction::UsesRawLight()) {
    measured = pass.variants[STEADY_HISTORY_VARIANT];
  } else if (bounce_fix != 0.f) {
    measured = pass.variants[FAST_HISTORY_VARIANT];
  }
  if (pass.motion_copy.handle == 0 || group_count_x == 0 || group_count_y == 0) return;
  if (ssr_fix == 0.f && measured.handle == 0) return;
  pipeline_tracking::InjectedParams injected;
  if (!pipeline_tracking::injected_layouts.if_contains(
          pass.layout.handle, [&injected](const auto& entry) { injected = entry.second; })) {
    return;
  }

  const uint64_t frame = pipeline_tracking::frame_index.load();
  std::array<uint32_t, 4> constants = {group_count_x * HISTORY_GROUP_SIZE, group_count_y * HISTORY_GROUP_SIZE, 0,
                                       static_cast<uint32_t>(frame)};
  const uint64_t pixel_count = static_cast<uint64_t>(constants[0]) * constants[1];
  const uint64_t byte_size = MOTION_HEADER_SIZE + (pixel_count * sizeof(uint32_t))
                             + (static_cast<uint64_t>(group_count_x) * group_count_y * LIGHT_CHANGE_SIZE)
                             + (pixel_count * RECORD_BYTES);
  MotionVectors::Buffer buffer;
  uint64_t previous_address = 0;
  uint64_t previous_levels_address = 0;
  {
    const std::unique_lock lock(motion_vectors.mutex);
    // Once per frame: afterwards the buffer is in its readable state.
    if (motion_vectors.copied_frame == frame) return;
    const size_t next = (motion_vectors.current + 1) % motion_vectors.buffers.size();
    auto& next_buffer = motion_vectors.buffers[next];
    auto& previous_buffer = motion_vectors.buffers[motion_vectors.current];
    // Another size has another layout, and root views are not checked.
    const bool has_same_size = motion_vectors.size == std::array<uint32_t, 2>{constants[0], constants[1]};
    const bool has_previous = has_same_size && previous_buffer.size >= byte_size && motion_vectors.copied_frame + 1 == frame;
    // The previous one is also bound when it is not read, as something has to be.
    if (!EnsureBuffer(cmd_list->get_device(), byte_size, &next_buffer)
        || !EnsureBuffer(cmd_list->get_device(), byte_size, &previous_buffer)) {
      return;
    }
    previous_address = previous_buffer.gpu_address;
    previous_levels_address = motion_vectors.levels[motion_vectors.current_level].gpu_address;
    if (has_previous) {
      constants[2] |= HAS_PREVIOUS;
    }
    if (has_same_size && previous_levels_address != 0 && motion_vectors.level_frame + 1 == frame) {
      constants[2] |= HAS_PREVIOUS_LEVELS;
    }
    // Not only with light without any history: that may begin between this and the pass that reads them.
    if (ray_reconstruction::mode != 0.f) {
      constants[2] |= WANTS_RECORDS;
    }
    if (previous_levels_address == 0) {
      previous_levels_address = previous_address;
    }
    motion_vectors.current = next;
    motion_vectors.copied_frame = frame;
    motion_vectors.size = {constants[0], constants[1]};
    buffer = next_buffer;
  }

  auto* native_list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  native_list->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(pass.motion_copy.handle));
  native_list->SetComputeRootUnorderedAccessView(injected.write_buffer, buffer.gpu_address);
  native_list->SetComputeRootShaderResourceView(injected.read_buffer, previous_address);
  native_list->SetComputeRootShaderResourceView(injected.acceleration_structure, previous_levels_address);
  native_list->SetComputeRoot32BitConstants(injected.constants, static_cast<UINT>(constants.size()), constants.data(), 0);
  native_list->Dispatch(group_count_x, group_count_y, 1);
  MakeReadable(native_list, buffer);
  if (measured.handle != 0) {
    native_list->SetComputeRootShaderResourceView(injected.read_buffer, buffer.gpu_address);
  }
  native_list->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>((measured.handle != 0 ? measured : SelectPipeline(pass)).handle));
}

static void BindMotionVectors(reshade::api::command_list* cmd_list, const PatchedPipeline& pass) {
  pipeline_tracking::InjectedParams injected;
  if (!pipeline_tracking::injected_layouts.if_contains(
          pass.layout.handle, [&injected](const auto& entry) { injected = entry.second; })) {
    return;
  }
  uint64_t gpu_address = 0;
  {
    const std::shared_lock lock(motion_vectors.mutex);
    gpu_address = motion_vectors.buffers[motion_vectors.current].gpu_address;
  }
  reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native())
      ->SetComputeRootShaderResourceView(injected.read_buffer, gpu_address);
}

static void BindRawBlur(reshade::api::command_list* cmd_list, const PatchedPipeline& pass) {
  const auto raw_blur = pass.variants[RAW_BLUR_VARIANT];
  reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native())
      ->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(raw_blur.handle != 0 ? raw_blur.handle : pass.original.handle));
}

// Just before a light blur pass, whose bindings the level pass shares.
static void MakeLevels(reshade::api::command_list* cmd_list, const PatchedPipeline& pass, uint32_t group_count_x,
                       uint32_t group_count_y) {
  pipeline_tracking::InjectedParams injected;
  if (!pipeline_tracking::injected_layouts.if_contains(
          pass.layout.handle, [&injected](const auto& entry) { injected = entry.second; })) {
    BindRawBlur(cmd_list, pass);
    return;
  }
  const uint64_t frame = pipeline_tracking::frame_index.load();
  MotionVectors::Buffer level;
  uint64_t motion_address = 0;
  std::array<uint32_t, 3> constants = {};
  bool is_current = false;
  bool is_same_size = false;
  {
    const std::unique_lock lock(motion_vectors.mutex);
    const auto& size = motion_vectors.size;
    is_same_size = size == std::array<uint32_t, 2>{group_count_x * HISTORY_GROUP_SIZE, group_count_y * HISTORY_GROUP_SIZE};
    is_current = is_same_size && motion_vectors.copied_frame == frame && motion_vectors.level_frame != frame;
    if (is_current) {
      const size_t next = (motion_vectors.current_level + 1) % motion_vectors.levels.size();
      auto& next_level = motion_vectors.levels[next];
      is_current = EnsureBuffer(cmd_list->get_device(),
                                MOTION_HEADER_SIZE + (static_cast<uint64_t>(size[0]) * size[1] * LEVEL_BYTES), &next_level);
      if (is_current) {
        motion_vectors.current_level = next;
        motion_vectors.level_frame = frame;
      }
    }
    level = motion_vectors.levels[motion_vectors.current_level];
    motion_address = motion_vectors.buffers[motion_vectors.current].gpu_address;
    constants = {size[0], size[1], static_cast<uint32_t>(frame)};
  }
  // Root views are not checked: one of another size must not be read.
  if (level.gpu_address == 0 || !is_same_size || level.size < MOTION_HEADER_SIZE + (static_cast<uint64_t>(constants[0]) * constants[1] * LEVEL_BYTES)) {
    BindRawBlur(cmd_list, pass);
    return;
  }
  auto* native_list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  if (is_current) {
    native_list->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(pass.level.handle));
    native_list->SetComputeRootShaderResourceView(injected.read_buffer, motion_address);
    native_list->SetComputeRootUnorderedAccessView(injected.write_buffer, level.gpu_address);
    native_list->SetComputeRoot32BitConstants(injected.constants, static_cast<UINT>(constants.size()), constants.data(), 0);
    native_list->Dispatch(group_count_x, group_count_y, 1);
    MakeReadable(native_list, level);
    native_list->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(pass.variants[STEADY_BLUR_VARIANT].handle));
  }
  native_list->SetComputeRootShaderResourceView(injected.read_buffer, level.gpu_address);
}

// Just before the pass that puts the indirect light together: the levels of this frame, or the variant without them.
static void BindLevels(reshade::api::command_list* cmd_list, const PatchedPipeline& pass) {
  pipeline_tracking::InjectedParams injected;
  const bool has_injected = pipeline_tracking::injected_layouts.if_contains(
      pass.layout.handle, [&injected](const auto& entry) { injected = entry.second; });
  uint64_t level_address = 0;
  {
    const std::shared_lock lock(motion_vectors.mutex);
    const auto& level = motion_vectors.levels[motion_vectors.current_level];
    const auto& size = motion_vectors.size;
    // The shader keeps to the size in the buffer's header.
    if (motion_vectors.level_frame == pipeline_tracking::frame_index.load()
        && level.size >= MOTION_HEADER_SIZE + (static_cast<uint64_t>(size[0]) * size[1] * LEVEL_BYTES)) {
      level_address = level.gpu_address;
    }
  }
  auto* native_list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  if (has_injected && level_address != 0) {
    // K (huge: none), the gloss where the cap fades in, the reflection filter's width (0: off), the scale of all bounce light,
    // the sparkle fix's K (0: off).
    const std::array<float, 8> constants = {(glossy_fix != 0.f ? 3.f : 1e30f), 0.3f, 0.f, 1.f,
                                            (sparkle_fix != 0.f ? SPARKLE_LIMIT : 0.f)};
    native_list->SetComputeRootShaderResourceView(injected.read_buffer, level_address);
    native_list->SetComputeRoot32BitConstants(injected.constants, static_cast<UINT>(constants.size()), constants.data(), 0);
  } else {
    native_list->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(pass.variants[RAW_COMPOSITE_VARIANT].handle));
  }
}

// Binds a variant that writes reflection distances into ray reconstruction's buffer, if there is one. b0,space77:
// width, frame, height, flags.
static void BindDistanceWriter(reshade::api::command_list* cmd_list, const PatchedPipeline& pass,
                               reshade::api::pipeline pipeline, uint32_t flags) {
  if (pipeline.handle == 0) return;
  const auto target = ray_reconstruction::GetReflectionDistance();
  if (target.gpu_address == 0) return;
  pipeline_tracking::InjectedParams injected;
  if (!pipeline_tracking::injected_layouts.if_contains(
          pass.layout.handle, [&injected](const auto& entry) { injected = entry.second; })) {
    return;
  }
  const std::array<uint32_t, 4> constants = {target.size[0], static_cast<uint32_t>(pipeline_tracking::frame_index.load()),
                                             target.size[1], flags};
  auto* native_list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  native_list->SetComputeRootUnorderedAccessView(injected.write_buffer, target.gpu_address);
  native_list->SetComputeRoot32BitConstants(injected.constants, static_cast<UINT>(constants.size()), constants.data(), 0);
  native_list->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(pipeline.handle));
}

// For ray reconstruction. Just before the rays are traced.
static void RecordReflectionDistance(reshade::api::command_list* cmd_list, const PatchedPipeline& pass) {
  if (pass.kind == PassKind::WATER_HITS && ray_reconstruction::water_reflection_distance == 0.f) return;
  BindDistanceWriter(cmd_list, pass, pass.variants[REFLECTION_DISTANCE_VARIANTS + GetReflectionHitsVariant()],
                     (1u << static_cast<uint32_t>(reflection_rays))
                         | (ray_reconstruction::missed_ray_distance != 0.f ? SKY_FOR_MISSES : 0u));
}

// With ray reconstruction, just before screen space reflections are traced: the variant that follows the settings through
// flags, bound only where a setting needs what the others cannot do.
static void ChooseFlaggedReflections(reshade::api::command_list* cmd_list, const PatchedPipeline& pass, bool has_motion) {
  const uint32_t flags = (ray_reconstruction::every_reflection_distance != 0.f ? WRITES_DISTANCE : 0u)
                         | (ssr_fallback != 0.f ? VOTES : 0u);
  if (flags == 0 || !ray_reconstruction::UsesRawLight()) return;
  const size_t mode = GetReflectionVariant(pass) % VARIANTS_PER_FAMILY;
  BindDistanceWriter(cmd_list, pass, pass.variants[FLAGGED_REFLECTION_VARIANTS + mode + (has_motion ? 1 : 0)],
                     flags | ROUGH_METAL_RAYS | (ssr_fix != 0.f ? SCREEN_SPACE_FIX : 0u));
}

// Before the depth of field pass draws: the variant writing the guides. b0,space77: width, frame, height.
static void BindGuideWriter(reshade::api::command_list* cmd_list, const PatchedPipeline& pass) {
  const auto target = ray_reconstruction::GetReflectionDistance();
  const size_t variant = GetDepthOfFieldVariant();
  // Only the first family has guide variants.
  if (target.guide_address == 0 || variant >= DEPTH_OF_FIELD_FAMILY) return;
  const auto& pipeline = pass.variants[DEPTH_OF_FIELD_GUIDE_VARIANTS + variant];
  if (pipeline.handle == 0) return;
  pipeline_tracking::InjectedParams injected;
  if (!pipeline_tracking::injected_layouts.if_contains(
          pass.layout.handle, [&injected](const auto& entry) { injected = entry.second; })) {
    return;
  }
  const std::array<uint32_t, 3> constants = {target.size[0], static_cast<uint32_t>(pipeline_tracking::frame_index.load()),
                                             target.size[1]};
  auto* native_list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  native_list->SetGraphicsRootUnorderedAccessView(injected.write_buffer, target.guide_address);
  native_list->SetGraphicsRoot32BitConstants(injected.constants, static_cast<UINT>(constants.size()), constants.data(), 0);
  native_list->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(pipeline.handle));
}

static void WriteGuides(reshade::api::command_list* cmd_list) {
  if (active_list_count.load(std::memory_order_relaxed) == 0) return;
  const auto* data = renodx::utils::data::Get<CommandListData>(cmd_list);
  if (data == nullptr || !data->is_active || data->pass.kind != PassKind::DEPTH_OF_FIELD) return;
  BindGuideWriter(cmd_list, data->pass);
}

static bool OnDraw(reshade::api::command_list* cmd_list, uint32_t vertex_count, uint32_t instance_count,
                   uint32_t first_vertex, uint32_t first_instance) {
  WriteGuides(cmd_list);
  return false;
}

static bool OnDrawIndexed(reshade::api::command_list* cmd_list, uint32_t index_count, uint32_t instance_count,
                          uint32_t first_index, int32_t vertex_offset, uint32_t first_instance) {
  WriteGuides(cmd_list);
  return false;
}

static bool OnDispatch(reshade::api::command_list* cmd_list, uint32_t group_count_x, uint32_t group_count_y,
                       uint32_t /*group_count_z*/) {
  if (active_list_count.load(std::memory_order_relaxed) == 0) return false;
  const auto* data = renodx::utils::data::Get<CommandListData>(cmd_list);
  if (data == nullptr || !data->is_active) return false;
  if (data->pass.kind == PassKind::LIGHT_HISTORY) {
    CopyMotionVectors(cmd_list, data->pass, group_count_x, group_count_y);
  } else if (data->pass.kind == PassKind::REFLECTION_HITS || data->pass.kind == PassKind::WATER_HITS) {
    RecordReflectionDistance(cmd_list, data->pass);
  } else if (data->pass.kind == PassKind::INDIRECT_LIGHT) {
    if (data->reads_appended_buffer) {
      BindLevels(cmd_list, data->pass);
    }
  } else if (data->reads_appended_buffer && data->pass.kind == PassKind::LIGHT_BLUR) {
    MakeLevels(cmd_list, data->pass, group_count_x, group_count_y);
  } else if (data->pass.kind == PassKind::REFLECTION_TRACE) {
    if (data->reads_appended_buffer) {
      BindMotionVectors(cmd_list, data->pass);
    }
    ChooseFlaggedReflections(cmd_list, data->pass, data->reads_appended_buffer);
  }
  return false;
}

static bool OnDrawOrDispatchIndirect(reshade::api::command_list* cmd_list, reshade::api::indirect_command /*type*/,
                                     reshade::api::resource /*buffer*/, uint64_t /*offset*/, uint32_t /*draw_count*/,
                                     uint32_t /*stride*/) {
  if (active_list_count.load(std::memory_order_relaxed) == 0) return false;
  const auto* data = renodx::utils::data::Get<CommandListData>(cmd_list);
  if (data == nullptr || !data->is_active) return false;
  if (data->pass.kind == PassKind::REFLECTION_HITS || data->pass.kind == PassKind::WATER_HITS) {
    RecordReflectionDistance(cmd_list, data->pass);
  } else if (data->reads_appended_buffer && data->pass.kind == PassKind::INDIRECT_LIGHT) {
    BindLevels(cmd_list, data->pass);
  } else if (data->reads_appended_buffer && data->pass.kind == PassKind::LIGHT_BLUR) {
    BindRawBlur(cmd_list, data->pass);
  } else if (data->pass.kind == PassKind::DEPTH_OF_FIELD) {
    BindGuideWriter(cmd_list, data->pass);
  } else if (data->pass.kind == PassKind::REFLECTION_TRACE) {
    if (data->reads_appended_buffer) {
      BindMotionVectors(cmd_list, data->pass);
    }
    ChooseFlaggedReflections(cmd_list, data->pass, data->reads_appended_buffer);
  }
  return false;
}

static void OnDestroyDevice(reshade::api::device* device) {
  if (device->get_api() != reshade::api::device_api::d3d12) return;
  StopBuildingVariants(true);
  const std::unique_lock lock(motion_vectors.mutex);
  for (auto* ring : {&motion_vectors.buffers, &motion_vectors.levels}) {
    for (auto& buffer : *ring) {
      if (buffer.resource.handle == 0) continue;
      device->destroy_resource(buffer.resource);
      buffer = {};
    }
  }
  for (const auto& resource : motion_vectors.retired) {
    device->destroy_resource(resource);
  }
  motion_vectors.retired.clear();
  motion_vectors.copied_frame = 0;
  motion_vectors.level_frame = 0;
}

static renodx::utils::settings::Settings settings = {
    // Screen space shadows are off for now.
#if 0
    new renodx::utils::settings::Setting{
        .key = "WeaponSelfShadows",
        .binding = &screen_space_shadows,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 1.f,
        .label = "Screen space shadows",
        .section = menu::RENDERING,
        .tooltip = "Shadows of the sun and lamps on the held weapon and hands, which are in none of the game's shadow maps,\n"
                   "approximated from what is on screen. Everything: also short sun shadows everywhere, and ray traced lamp and\n"
                   "fire shadows up to 1.6 m. The sun's need Ray traced sun shadows. Costs performance with many lamps in view.",
        .labels = {"Off", "Weapon", "Everything"},
        .is_global = true,
    },
#endif
    new renodx::utils::settings::Setting{
        .key = "RaysFirst",
        .binding = &rays_first,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 0.f,
        .label = "Prioritize ray traced reflections",
        .section = menu::RENDERING,
        .tooltip = "Uses ray tracing instead of screen space reflections wherever rays reach (96 m), so that reflections no\n"
                   "longer break at screen borders or behind objects.\n"
                   "Needs ray traced reflections in the game's settings.",
        .labels = {"Off", "On, except on the weapon", "On, weapon too"},
        .is_global = true,
    },
    new renodx::utils::settings::Setting{
        .key = "ReflectionRays",
        .binding = &reflection_rays,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 1.f,
        .label = "Reflection rays per pixel",
        .section = menu::RENDERING,
        .tooltip = "Less noisy reflections at the cost of performance. Only with ray reconstruction.",
        .labels = {"1 (game)", "2", "4"},
        .is_global = true,
    },
    new renodx::utils::settings::Setting{
        .key = "QuickLight",
        .binding = &bounce_fix,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Bounce light fix",
        .section = menu::FIXES,
        .tooltip = "Bounce light on characters and bumpy surfaces no longer comes out wrong because of the simplified ray\n"
                   "tracing geometry, and it reacts faster to changes in light.",
        .is_global = true,
    },
    new renodx::utils::settings::Setting{
        .key = "ParticleBounce",
        .binding = &particle_fix,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 2.f,
        .label = "Rays through flames and smoke",
        .section = menu::FIXES,
        .tooltip = "Flames and smoke no longer block rays or show up as bright flickering rays, in bounce light and/or\n"
                   "reflections.",
        .labels = {"Off", "Bounce light", "Bounce light and reflections"},
        .is_global = true,
    },
    new renodx::utils::settings::Setting{
        .key = "LampBlur",
        .binding = &lamp_blur,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 2.f,
        .label = "Soft light from small lamps",
        .section = menu::FIXES,
        .tooltip = "Small lamps like candles no longer cause flickering rays in the dark.",
        .labels = {"Off", "Bounce light", "Bounce light and reflections"},
        .is_global = true,
    },
    new renodx::utils::settings::Setting{
        .key = "GlossyDotFix",
        .binding = &glossy_fix,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Glossy dot fix",
        .section = menu::FIXES,
        .tooltip = "Glossy surfaces no longer get bright rays. Needs ray reconstruction to be enabled.",
        .is_global = true,
    },
    new renodx::utils::settings::Setting{
        .key = "ReflectionSparkleFix",
        .binding = &sparkle_fix,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Reflection sparkle fix",
        .section = menu::FIXES,
        .tooltip = "Rough surfaces no longer sparkle with single bright reflection pixels, such as the undersides of gas\n"
                   "cylinders or flat grass in sunlight. Needs ray reconstruction to be enabled.",
        .is_global = true,
    },
    new renodx::utils::settings::Setting{
        .key = "WeaponReflections",
        .binding = &ssr_fix,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Screen space reflection fix",
        .section = menu::FIXES,
        .tooltip = "Screen space reflections follow moving objects and fade out at the screen borders instead of turning black.",
        .is_global = true,
    },
    new renodx::utils::settings::Setting{
        .key = "ReflectionLightFix",
        .binding = &reflection_light_fix,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Reflection lighting fix",
        .section = menu::FIXES,
        .tooltip = "Lamps and the sun light surfaces seen in ray traced reflections correctly, and reflections in dark places no\n"
                   "longer glow with sky light that isn't there.\n"
                   "Rays through flames and smoke and Soft light from small lamps need it for reflections.",
        .is_global = true,
    },
    new renodx::utils::settings::Setting{
        .key = "ReflectionBackFaceFix",
        .binding = &back_face_fix,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 0.f,
        .label = "Reflections through walls fix",
        .section = menu::FIXES,
        .tooltip = "Reflection rays that reach the back of a wall show the side of it they see, not the sunlit outside: fewer\n"
                   "bright dots of sunlight in reflections in dark rooms. Needs the Reflection lighting fix.",
        .is_global = true,
    },
    new renodx::utils::settings::Setting{
        .key = "WaterReflectionFix",
        .binding = &water_fix,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Water reflection fix",
        .section = menu::FIXES,
        .tooltip = "White noise in distant water reflections. (Seen in Volga on the left of the lighthouse tower)\n"
                   "Needs ray traced reflections in the game's settings.",
        .is_global = true,
    },
    new renodx::utils::settings::Setting{
        .key = "FogShadowFix",
        .binding = &storm_fix,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Dust storm shadow fix",
        .section = menu::FIXES,
        .tooltip = "Dust storms no longer darken with the camera. (needs testing)",
        .is_global = true,
    },
    new renodx::utils::settings::Setting{
        .key = "BeamTrailFix",
        .binding = &beam_trail_fix,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Light beam trail fix",
        .section = menu::FIXES,
        .tooltip = "Moving light beams no longer leave trails in fog.",
        .is_global = true,
    },
    new renodx::utils::settings::Setting{
        .key = "FogSquaresFix",
        .binding = &fog_cells_fix,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Fog black squares fix",
        .section = menu::FIXES,
        .tooltip = "No more black squares in fog. (Mostly seen in Volga when scoping)",
        .is_global = true,
    },
    new renodx::utils::settings::Setting{
        .key = "SmokeBlurFix",
        .binding = &smoke_blur_fix,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Smoke blur fix",
        .section = menu::FIXES,
        .tooltip = "Smoke, dust and glass are blurred with the rest of the image in the menu.",
        .is_global = true,
    },
    new renodx::utils::settings::Setting{
        .key = "BlackFix",
        .binding = &black_fix,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Invalid pixel value fix",
        .section = menu::FIXES,
        .tooltip = "Rare corrupted values can no longer spread and turn the terrain or the screen black.",
        .is_global = true,
    },
};

static void Attach() {
  light_test = 0.f;
  reshade::register_event<reshade::addon_event::init_pipeline>(OnInitPipeline);
  reshade::register_event<reshade::addon_event::destroy_pipeline>(OnDestroyPipeline);
  reshade::register_event<reshade::addon_event::init_command_list>(OnInitCommandList);
  reshade::register_event<reshade::addon_event::destroy_command_list>(OnDestroyCommandList);
  reshade::register_event<reshade::addon_event::reset_command_list>(OnResetCommandList);
  reshade::register_event<reshade::addon_event::bind_pipeline>(OnBindPipeline);
  reshade::register_event<reshade::addon_event::dispatch>(OnDispatch);
  reshade::register_event<reshade::addon_event::draw_or_dispatch_indirect>(OnDrawOrDispatchIndirect);
  reshade::register_event<reshade::addon_event::draw>(OnDraw);
  reshade::register_event<reshade::addon_event::draw_indexed>(OnDrawIndexed);
  reshade::register_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
}

static void Detach() {
  // Past the device's end only when the process ends.
  StopBuildingVariants(false);
  reshade::unregister_event<reshade::addon_event::init_pipeline>(OnInitPipeline);
  reshade::unregister_event<reshade::addon_event::destroy_pipeline>(OnDestroyPipeline);
  reshade::unregister_event<reshade::addon_event::init_command_list>(OnInitCommandList);
  reshade::unregister_event<reshade::addon_event::destroy_command_list>(OnDestroyCommandList);
  reshade::unregister_event<reshade::addon_event::reset_command_list>(OnResetCommandList);
  reshade::unregister_event<reshade::addon_event::bind_pipeline>(OnBindPipeline);
  reshade::unregister_event<reshade::addon_event::dispatch>(OnDispatch);
  reshade::unregister_event<reshade::addon_event::draw_or_dispatch_indirect>(OnDrawOrDispatchIndirect);
  reshade::unregister_event<reshade::addon_event::draw>(OnDraw);
  reshade::unregister_event<reshade::addon_event::draw_indexed>(OnDrawIndexed);
  reshade::unregister_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
}

}  // namespace metroexodus::lighting_fixes
