// Copies the game's motion vectors into a buffer the reflection pass can read, and measures the bounce light of every
// tile for the light history pass: how much it differs from the history, and how to keep it from flickering. Also averages
// the brightness and the distance of its rays over many frames, for light_level.cs. Runs with the bindings and the thread group
// count of the history pass.
Texture2D<float2> game_motion : register(t0);
Texture2D<float> game_depth : register(t2);
// View depth, with the number of frames in the low bits.
Texture2D<float> game_previous_depth : register(t3);
Texture2D<float4> game_light : register(t4);
Texture2D<float4> game_history : register(t5);
Texture2D<float4> game_history_color : register(t6);
// Of the previous frame, with the same layout.
ByteAddressBuffer previous : register(t1, space77);
// What light_level.cs made in the previous frame.
ByteAddressBuffer previous_levels : register(t0, space77);
RWByteAddressBuffer motion : register(u0, space77);

cbuffer Game : register(b0) {
  float4 game[24];
}

cbuffer Constants : register(b0, space77) {
  uint2 size;
  // HAS_PREVIOUS and so on.
  uint flags;
  uint frame;
}

static const uint HAS_PREVIOUS = 1u;
static const uint HAS_PREVIOUS_LEVELS = 2u;
static const uint WANTS_RECORDS = 4u;

static const uint HEADER_SIZE = 16u;
static const uint TILE_SIZE = 16u;
static const uint TILE_BYTES = 16u;
static const float FIXED_POINT = 65536.f;
static const float MAX_VIEW_DEPTH = 240.f;
static const float MIN_FRAMES = 4.f;
static const uint MIN_PIXELS = 48u;
// A change has to exceed what noise can be, in standard deviations, and what the blur of the history or a flickering
// fire can do.
static const float NOISE = 3.f;
static const float NOISE_VARIANCE = 0.1f;
static const float MIN_CHANGE = 0.3f;
static const float MAX_GAIN = 4.f;
// Up to this factor light only changes gradually.
static const float FLICKER = 2.f;
static const float FLICKER_RATE = 0.07f;
static const float MAX_STEADY_GAIN = 1.7f;
// A tile on things this many times as far away as others has no brightness of its own.
static const float MAX_DEPTH_RATIO = 2.f;
static const float TILE_DEPTH_TOLERANCE = 0.15f;
// Where the image moves this fast, in pixels per frame, flicker does not show, but light that stays behind does.
static const float STILL_MOTION = 1.f;
static const float MOVING_MOTION = 4.f;
static const float MOVING_FLICKER_RATE = 0.4f;
// Over how many frames a pixel is averaged. Its brightness has to follow lamps that move.
static const float MAX_DISTANCE_FRAMES = 31.f;
static const float MAX_BRIGHTNESS_FRAMES = 16.f;
static const float RECORD_DEPTH_TOLERANCE = 0.05f;
// How much of the direction of single rays is left on average.
static const float RAY_DIRECTION = 2.f / 3.f;

#include "./light_records.hlsli"

groupshared uint pixel_count;
groupshared uint light_sum;
groupshared uint light_square_sum;
groupshared uint history_sum;
groupshared uint all_count;
groupshared uint all_sum;
groupshared uint nearest;
groupshared uint farthest;

uint GetTileOffset(int2 tile) {
  return HEADER_SIZE + (size.x * size.y * 4u) + ((uint(tile.y) * (size.x / TILE_SIZE) + uint(tile.x)) * TILE_BYTES);
}

struct PreviousRecord {
  Level level;
  // No frames where there was none.
  Average average;
};

// What was averaged of this place up to the previous frame.
PreviousRecord GetPreviousRecord(float2 pixel, float view_depth) {
  const float2 position = pixel - 0.5f;
  const int2 first = int2(floor(position));
  const float2 fraction = position - float2(first);
  float3 level = 0.f;
  float4 average = 0.f;
  float weight_sum = 0.f;
  for (uint corner = 0u; corner < 4u; ++corner) {
    const int2 offset = int2(corner & 1u, corner >> 1u);
    const int2 place = first + offset;
    const float2 weights = lerp(1.f - fraction, fraction, float2(offset));
    const float weight = weights.x * weights.y;
    if (weight < 0.001f || any(place < 0) || any(place >= int2(size))) continue;
    if (!(abs(game_previous_depth[place] - view_depth) < RECORD_DEPTH_TOLERANCE * view_depth)) continue;
    const Average other = UnpackAverage(previous_levels.Load(GetLevelNormalOffset(uint2(place))));
    if (other.frames == 0.f) continue;
    const Level other_level = UnpackLevel(previous_levels.Load(GetLevelOffset(uint2(place))));
    level += float3(other_level.brightness, other_level.distance, other_level.bias) * weight;
    average += float4(other.normal, other.frames) * weight;
    weight_sum += weight;
  }
  if (weight_sum > 0.1f) {
    level /= weight_sum;
    average /= weight_sum;
  } else {
    average = 0.f;
  }
  PreviousRecord record;
  record.level.brightness = level.x;
  record.level.distance = level.y;
  record.level.bias = level.z;
  record.average.normal = average.xyz;
  record.average.frames = average.w;
  record.average.share = 1.f;
  return record;
}

// What the history pass of the game makes of a ray or of its history: the light that comes out of the stored one.
float GetExpanded(float brightness, float direction) {
  const float value = brightness * (0.5f + 0.489f * direction * direction * brightness);
  return value / max(1.f - value, 0.001f);
}

// The steady brightness of the previous frame at a place. Zero where there was none on things as far away.
float GetPreviousBrightness(float2 pixel, float nearest_depth, float farthest_depth) {
  const float2 position = pixel / float(TILE_SIZE) - 0.5f;
  const int2 first = int2(floor(position));
  const float2 fraction = position - float2(first);
  const int2 tiles = int2(size / TILE_SIZE);
  float sum = 0.f;
  float weight_sum = 0.f;
  for (uint corner = 0u; corner < 4u; ++corner) {
    const int2 offset = int2(corner & 1u, corner >> 1u);
    const int2 tile = first + offset;
    if (any(tile < 0) || any(tile >= tiles)) continue;
    const float brightness = asfloat(previous.Load(GetTileOffset(tile) + 12u));
    if (!(brightness > 0.f)) continue;
    const float previous_depth = game_previous_depth[tile * int(TILE_SIZE) + int(TILE_SIZE / 2u)];
    if (previous_depth < nearest_depth * (1.f - TILE_DEPTH_TOLERANCE)
        || previous_depth > farthest_depth * (1.f + TILE_DEPTH_TOLERANCE)) {
      continue;
    }
    const float2 weights = lerp(1.f - fraction, fraction, float2(offset));
    sum += brightness * weights.x * weights.y;
    weight_sum += weights.x * weights.y;
  }
  return weight_sum > 0.25f ? sum / weight_sum : 0.f;
}

[numthreads(16, 16, 1)]
void main(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID, uint index : SV_GroupIndex) {
  if (all(id.xy == 0u)) {
    motion.Store2(0u, size);
  }
  uint2 available;
  game_motion.GetDimensions(available.x, available.y);
  const float2 velocity = all(id.xy < available) ? game_motion[id.xy] : 0.f;
  if (all(id.xy < size)) {
    const uint2 packed_motion = f32tof16(velocity);
    motion.Store(HEADER_SIZE + ((id.y * size.x + id.x) * 4u), packed_motion.x | (packed_motion.y << 16u));
  }

  if (index == 0u) {
    pixel_count = 0u;
    light_sum = 0u;
    light_square_sum = 0u;
    history_sum = 0u;
    all_count = 0u;
    all_sum = 0u;
    nearest = 0x7F7FFFFFu;
    farthest = 0u;
  }
  GroupMemoryBarrierWithGroupSync();

  Level level = {0.f, 0.f, 1.f};
  Average average = {float3(0.f, 0.f, 0.f), 0.f, 1.f};
  const float2 uv = (float2(id.xy) + 0.5f) * game[1].xy;
  if (all(id.xy < available)) {
    const float4 position = float4(uv.x * 2.f - 1.f, 1.f - uv.y * 2.f, game_depth[id.xy], 1.f);
    const float view_depth = dot(game[19], position) / dot(game[20], position);
    const float3 light = game_light[id.xy].rgb;
    if (view_depth < MAX_VIEW_DEPTH && all(isfinite(light))) {
      // As the history holds it.
      const float brightness = dot(light, float3(0.25f, 0.5f, 0.25f)) / (1.f + dot(light, float3(0.299f, 0.587f, 0.114f)));
      InterlockedAdd(all_count, 1u);
      InterlockedAdd(all_sum, uint(saturate(brightness) * FIXED_POINT));
      InterlockedMin(nearest, asuint(view_depth));
      InterlockedMax(farthest, asuint(view_depth));
      level.brightness = saturate(brightness);
      level.distance = saturate(game_light[id.xy].a);
      average.frames = 1.f;
      if ((flags & HAS_PREVIOUS_LEVELS) != 0u && all(previous_levels.Load2(0u) == size)) {
        const PreviousRecord before = GetPreviousRecord((uv + velocity + game[6].xy) * float2(size), view_depth);
        if (before.average.frames > 0.f) {
          average.frames = min(floor(before.average.frames + 0.5f) + 1.f, MAX_DISTANCE_FRAMES);
          average.normal = before.average.normal;
          level.distance = lerp(before.level.distance, level.distance, rcp(average.frames));
          // As the history pass of the game: a ray counts less the more it differs, which takes some of the light of few
          // bright rays, or some of the dark of few dark ones.
          const float old_frames = min(average.frames, MAX_BRIGHTNESS_FRAMES) - 1.f;
          const float now = GetExpanded(level.brightness, 1.f);
          const float then = GetExpanded(before.level.brightness, RAY_DIRECTION);
          const float ratio = max(now, then) / max(min(now, then), 1e-6f);
          const float trust = lerp(1.f, rcp(1.f + 0.001f * min(ratio - 1.f, 10000.f)), sqrt(saturate(before.average.frames / MAX_DISTANCE_FRAMES)));
          const float plain = lerp(before.level.brightness / max(before.level.bias, 0.1f), level.brightness, rcp(old_frames + 1.f));
          level.brightness = lerp(before.level.brightness, level.brightness, trust / (trust + old_frames));
          level.bias = clamp(level.brightness / max(plain, 1e-5f), 0.5f, MAX_BIAS);
        }
      }

      const float2 previous_uv = uv + velocity;
      const int2 previous_id = int2(saturate(previous_uv + game[6].xy) * game[0].zw * game[2].zw);
      const float previous_depth = game_previous_depth[previous_id];
      const float4 history = game_history[previous_id];
      const float frames = float(asuint(previous_depth) & 31u);
      if (all(saturate(previous_uv) == previous_uv) && frames >= MIN_FRAMES
          && abs(previous_depth - view_depth) < 0.1f * view_depth && isfinite(history.w)) {
        const float occlusion = 0.9f * saturate(12.f * game_history_color[previous_id].z) + 0.1f;
        InterlockedAdd(pixel_count, 1u);
        InterlockedAdd(light_sum, uint(saturate(brightness) * FIXED_POINT));
        InterlockedAdd(light_square_sum, uint(saturate(brightness * brightness) * FIXED_POINT));
        InterlockedAdd(history_sum, uint(saturate(history.w / (0.282095f * occlusion)) * FIXED_POINT));
      }
    }
  }
  if ((flags & WANTS_RECORDS) != 0u && all(id.xy < size)) {
    uint seed = id.x + id.y * 8192u + frame * 0x9e3779b9u;
    seed ^= seed >> 16u; seed *= 0x7feb352du; seed ^= seed >> 15u; seed *= 0x846ca68bu; seed ^= seed >> 16u;
    const float chance = float(seed & 0xFFFFu) / 65536.f;
    motion.Store(GetRecordOffset(id.xy), PackLevel(level, chance));
    motion.Store(GetRecordNormalOffset(id.xy), PackAverage(average, chance));
  }
  GroupMemoryBarrierWithGroupSync();

  if (index == 0u) {
    float gain = 1.f;
    float weight = 0.f;
    if (pixel_count >= MIN_PIXELS) {
      const float scale = rcp(float(pixel_count) * FIXED_POINT);
      const float light_mean = float(light_sum) * scale;
      const float history_mean = float(history_sum) * scale;
      const float variance = max(float(light_square_sum) * scale - light_mean * light_mean, NOISE_VARIANCE * history_mean);
      const float change = abs(light_mean - history_mean);
      const float allowed = max(NOISE * sqrt(variance / float(pixel_count)), MIN_CHANGE * max(light_mean, history_mean));
      if (change > allowed) {
        weight = 1.f - allowed / change;
        gain = lerp(1.f, min(light_mean / max(history_mean, 0.0001f), MAX_GAIN), weight);
      }
    }

    float steady_gain = 1.f;
    float steady = 0.f;
    if (all_count >= MIN_PIXELS && asfloat(farthest) < asfloat(nearest) * MAX_DEPTH_RATIO) {
      const float mean = float(all_sum) / (float(all_count) * FIXED_POINT);
      steady = mean;
      if ((flags & HAS_PREVIOUS) != 0u && all(previous.Load2(0u) == size) && mean > 0.f) {
        const uint2 center = group.xy * TILE_SIZE + TILE_SIZE / 2u;
        const float2 center_velocity = all(center < available) ? game_motion[center] : 0.f;
        const float2 moved = center_velocity / game[1].xy;
        const float before = GetPreviousBrightness(float2(center) + moved, asfloat(nearest), asfloat(farthest));
        if (before > mean / FLICKER && before < mean * FLICKER) {
          steady = lerp(before, mean, lerp(FLICKER_RATE, MOVING_FLICKER_RATE, smoothstep(STILL_MOTION, MOVING_MOTION, length(moved))));
          steady_gain = clamp(steady / mean, rcp(MAX_STEADY_GAIN), MAX_STEADY_GAIN);
        }
      }
    }
    motion.Store4(GetTileOffset(int2(group.xy)), asuint(float4(gain, weight, steady_gain, steady)));
  }
}
