// For the blur pass of light without any history: how bright and how far away what the rays of a pixel's surroundings
// meet is on average, and how much the game's history would leave of it, worked out with the normals. Runs with the
// bindings and the thread group count of the blur pass.
// View space, as 0..1.
Texture2D<float4> game_normal : register(t1);
Texture2D<float> game_depth : register(t2);
// Of the motion vectors.
ByteAddressBuffer motion : register(t1, space77);
RWByteAddressBuffer levels : register(u0, space77);

cbuffer Game : register(b0) {
  float4 game[24];
}

cbuffer Constants : register(b0, space77) {
  uint2 size;
  uint frame;
}

#include "./light_records.hlsli"

static const float MAX_VIEW_DEPTH = 240.f;
// As in the game's blur pass. The last is how sure it usually is of its history.
static const float RADIUS = 0.114f;
static const float PLANE_TOLERANCE = 1.f / 500.f;
static const float UNSURE = 0.05f;
static const float MAX_FRAMES = 31.f;
static const float RAY_DIRECTION = 2.f / 3.f;
// Of the distance, the game takes as good as nothing from around.
static const float DISTANCE_SHARE = 0.1f;
static const uint TAP_COUNT = 8u;
static const float2 TAPS[TAP_COUNT] = {
  float2(0.125f, 0.f), float2(-0.1768f, -0.1768f), float2(0.f, 0.375f), float2(0.3535f, -0.3535f),
  float2(-0.625f, 0.f), float2(0.53f, 0.53f), float2(0.f, -0.875f), float2(-0.707f, 0.707f),
};

float3 GetRay(float2 pixel) {
  const float2 clip = pixel * game[1].xy * 2.f - 1.f;
  const float4 place = float4(clip.x, -clip.y, 1.f, 1.f);
  const float3 position = float3(dot(game[17], place), dot(game[18], place), dot(game[19], place));
  return position / position.z;
}

float3 ToWorld(float3 direction) {
  return float3(dot(game[10].xyz, direction), dot(game[11].xyz, direction), dot(game[12].xyz, direction));
}

uint Hash(uint n) {
  n ^= n >> 16u; n *= 0x7feb352du; n ^= n >> 15u; n *= 0x846ca68bu; n ^= n >> 16u;
  return n;
}

// With what is new in this frame.
float3 GetNormal(Average average, float3 view_normal) {
  const float3 normal = ToWorld(view_normal);
  return average.frames > 1.f ? lerp(average.normal, normal, rcp(average.frames)) : normal;
}

[numthreads(16, 16, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  if (all(id.xy == 0u)) {
    levels.Store2(0u, size);
  }
  if (any(id.xy >= size)) return;
  const float view_depth = game_depth[id.xy];
  if (!(view_depth < MAX_VIEW_DEPTH)) {
    const Level no_level = {0.f, 1.f, 1.f};
    const Average no_average = {float3(0.f, 0.f, 0.f), 0.f, 1.f};
    levels.Store(GetLevelOffset(id.xy), PackLevel(no_level, 0.5f));
    levels.Store(GetLevelNormalOffset(id.xy), PackAverage(no_average, 0.5f));
    return;
  }
  const float3 position = GetRay(float2(id.xy) + 0.5f) * view_depth;
  const float3 normal = normalize(game_normal[id.xy].xyz * 2.f - 1.f);
  const float3 side = normalize(abs(normal.z) < 0.9f ? cross(normal, float3(0.f, 0.f, 1.f)) : cross(normal, float3(0.f, 1.f, 0.f)));
  const float3 up = cross(normal, side);
  const Level own = UnpackLevel(motion.Load(GetRecordOffset(id.xy)));
  Average average = UnpackAverage(motion.Load(GetRecordNormalOffset(id.xy)));
  const float frames = clamp(average.frames, 1.f, MAX_FRAMES);
  const float settled = frames / MAX_FRAMES;
  const float radius = RADIUS * view_depth * lerp(rcp(frames + 1.f), 1.f, UNSURE);
  const uint seed = Hash(id.x + id.y * 8192u + frame * 0x9e3779b9u);
  float2 turn;
  sincos(float(seed >> 16u) * (6.2831853f / 65536.f), turn.y, turn.x);

  float3 normal_sum = GetNormal(average, normal) * settled;
  // Brightness, distance, and the brightness of a plain average.
  float3 sum = float3(own.brightness, own.distance, own.brightness / max(own.bias, 0.1f)) * settled;
  float weight_sum = settled;
  for (uint i = 0u; i < TAP_COUNT; i++) {
    const float2 tap = float2(TAPS[i].x * turn.x - TAPS[i].y * turn.y, TAPS[i].x * turn.y + TAPS[i].y * turn.x) * radius;
    const float3 target = position + side * tap.x + up * tap.y;
    const float4 projected = float4(target, 1.f);
    const float2 clip = float2(dot(game[13], projected), dot(game[14], projected)) / dot(game[16], projected);
    const int2 place = int2(floor((clip * float2(0.5f, -0.5f) + 0.5f) * float2(size)));
    if (any(place < 0) || any(place >= int2(size))) continue;
    // As the game stores it.
    const float other_depth = f16tof32(f32tof16(game_depth[place]));
    if (!(other_depth < MAX_VIEW_DEPTH)) continue;
    const float off = abs(dot(normal, target * (other_depth / target.z) - position));
    const float weight = saturate(1.f - off * settled / (PLANE_TOLERANCE * view_depth));
    if (weight == 0.f) continue;
    const Level other = UnpackLevel(motion.Load(GetRecordOffset(uint2(place))));
    const Average other_average = UnpackAverage(motion.Load(GetRecordNormalOffset(uint2(place))));
    const float other_weight = weight * max(other_average.frames / MAX_FRAMES, 0.05f);
    normal_sum += GetNormal(other_average, normalize(game_normal[place].xyz * 2.f - 1.f)) * other_weight;
    sum += float3(other.brightness, other.distance, other.brightness / max(other.bias, 0.1f)) * other_weight;
    weight_sum += other_weight;
  }
  sum /= weight_sum;
  Level level;
  level.brightness = sum.x;
  level.distance = lerp(own.distance, sum.y, max(DISTANCE_SHARE, rcp(frames + 1.f)));
  level.bias = clamp(sum.x / max(sum.z, 1e-5f), 0.5f, MAX_BIAS);
  average.normal = normal_sum / weight_sum;
  // Light that comes evenly from above a surface is half in its direction, which is then compared with the normal.
  average.share = (0.5f + RAY_DIRECTION * saturate(dot(ToWorld(normal), average.normal))) / (0.5f + RAY_DIRECTION) * level.bias;
  const float chance = float(seed & 0xFFFFu) / 65536.f;
  levels.Store(GetLevelOffset(id.xy), PackLevel(level, chance));
  levels.Store(GetLevelNormalOffset(id.xy), PackAverage(average, chance));
}
