// Compresses what ray reconstruction made to 0..1, as the game expects it from DLSS. Also steadies the held weapon, blurs
// what is near (the game leaves that to this), averages a paused image and puts the glass layer on top.
Texture2D<float4> linear_color : register(t8);
Texture2D<float> game_depth : register(t9);
// previous uv - uv
Texture2D<float2> game_motion : register(t10);
RWTexture2D<float4> game_output : register(u6);
// The average of what ray reconstruction made, while the game is paused.
RWTexture2D<float4> still_image : register(u8);
// Square roots. Not transparent where there is the weapon.
RWTexture2D<float4> weapon : register(u11);
RWTexture2D<float4> previous_weapon : register(u12);
// Premultiplied with its opacity.
RWTexture2D<float4> shown_glass : register(u15);

cbuffer Constants : register(b0) {
  uint2 size;
  uint frame;
  // Zero while the game is not paused.
  float still_weight;
  float2 view_extent;
  uint has_glass;
  uint has_glass_history;
  uint2 render_size;
  float depth_scale;
  float depth_offset;
  uint has_weapon_history;
  float2 near_blur;
  uint has_shown_glass;
  float2 jitter;
}

static const float3 LUMA = float3(0.299f, 0.587f, 0.114f);
// Meters from the camera.
static const float WEAPON_FULL = 0.85f;
static const float WEAPON_END = 1.05f;
static const float NEW_SHARE = 0.1f;
static const float SMALL_CHANGE = 0.05f;
static const float LARGE_CHANGE = 0.2f;
static const float DARK = 0.0005f;
static const float SPREAD = 0.9f;

float3 Compress(float3 color) {
  color = max(0.f, color);
  return color / (1.f + dot(color, LUMA));
}

float3 GetColor(int2 place) {
  const float3 color = max(0.f, linear_color[place].rgb);
  if (has_glass == 0u) return color;
  const float4 glass = shown_glass[place];
  return color * (1.f - glass.a) + glass.rgb;
}

// As the game's depth of field: the largest circle, in shares of the width, and how much the pixel itself counts.
static const float BLUR_RADIUS = 0.005f;
static const float OWN_SHARE = 0.3f;
static const float LEAST_BLUR = 0.03f;
static const uint RING_COUNT = 8u;
static const uint TAP_COUNT = 24u;

float GetViewDepth(int2 place) {
  return depth_scale / max(game_depth[clamp(place, 0, int2(render_size) - 1)] - depth_offset, 1e-9f);
}

// How much of the largest circle a pixel of the output is blurred with, as it is near.
float GetNearBlur(float2 pixel) {
  return saturate(1.f - saturate(near_blur.x * GetViewDepth(int2(pixel * float2(render_size) / float2(size))) - near_blur.y));
}

// What is near may reach over what is not, which itself stays sharp.
float3 BlurNear(int2 id, float3 sharp) {
  const float radius = BLUR_RADIUS * size.x;
  const float2 center = float2(id) + 0.5f;
  float widest = GetNearBlur(center);
  for (uint i = 0u; i < RING_COUNT; i++) {
    float2 direction;
    sincos(float(i) * (6.2831853f / RING_COUNT), direction.y, direction.x);
    widest = max(widest, GetNearBlur(center + direction * radius * 0.5f));
  }
  if (widest < LEAST_BLUR) return sharp;
  float4 sum = float4(sharp, 1.f) * OWN_SHARE;
  for (uint j = 0u; j < TAP_COUNT; j++) {
    const float distance = sqrt((float(j) + 0.5f) / TAP_COUNT) * widest;
    float2 direction;
    sincos(float(j) * 2.39996323f, direction.y, direction.x);
    const float2 place = center + direction * distance * radius;
    const float blur = GetNearBlur(place);
    if (blur <= distance) continue;
    const float3 color = GetColor(clamp(int2(place), 0, int2(size) - 1));
    sum += float4(color, 1.f) * (1.f - distance / blur);
  }
  // Circles of less than a pixel are none.
  return lerp(sharp, sum.rgb / sum.a, saturate(widest * radius - 0.5f));
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  if (any(id.xy >= size)) return;
  float3 color = GetColor(id.xy);
  if (still_weight > 0.f) {
    if (still_weight < 1.f) {
      color = lerp(still_image[id.xy].rgb, color, still_weight);
    }
    still_image[id.xy] = float4(color, 1.f);
  }
  float3 shown = Compress(color);
  float3 steady = shown;

  const int2 place = min(int2((float2(id.xy) + 0.5f) * render_size / size), int2(render_size) - 1);
  // The nearest around, as the edges of the weapon have pixels of both.
  int2 nearest = place;
  float depth = 0.f;
  for (uint i = 0u; i < 9u; i++) {
    const int2 other = clamp(place + int2(i % 3u, i / 3u) - 1, 0, int2(render_size) - 1);
    const float other_depth = game_depth[other];
    if (other_depth > depth) {
      depth = other_depth;
      nearest = other;
    }
  }
  const float view_depth = GetViewDepth(nearest);
  const float closeness = saturate((WEAPON_END - view_depth) / (WEAPON_END - WEAPON_FULL));
  if (closeness > 0.f) {
    float3 sum = 0.f, squares = 0.f;
    for (uint j = 0u; j < 9u; j++) {
      const float3 other = Compress(GetColor(clamp(int2(id.xy) + int2(j % 3u, j / 3u) - 1, 0, int2(size) - 1)));
      sum += other;
      squares += other * other;
    }
    const float3 mean = sum / 9.f;
    const float3 spread = sqrt(max(0.f, squares / 9.f - mean * mean)) * SPREAD;
    const float2 before = float2(id.xy) + game_motion[nearest] * size;
    const float2 corner = floor(before);
    const float2 part = before - corner;
    // Catmull-Rom over 4 x 4: bilinear softened the weapon a little more every frame it moved. Where any of them is not
    // weapon, the 2 x 2 in the middle, bilinear.
    float4 weights[2];
    for (uint axis = 0u; axis < 2u; axis++) {
      const float t = part[axis];
      weights[axis] = float4(t * (-0.5f + t * (1.f - 0.5f * t)), 1.f + t * t * (-2.5f + 1.5f * t),
                             t * (0.5f + t * (2.f - 1.5f * t)), t * t * (-0.5f + 0.5f * t));
    }
    float4 old = 0.f, near_old = 0.f;
    bool is_whole = true;
    for (uint k = 0u; k < 16u; k++) {
      const int2 offset = int2(k & 3u, k >> 2u);
      const int2 from = int2(corner) + offset - 1;
      const bool is_middle = all(offset >= 1) && all(offset <= 2);
      float4 value = 0.f;
      if (all(from >= 0) && all(from < int2(size))) value = previous_weapon[from];
      if (value.a <= 0.f) {
        is_whole = false;
        continue;
      }
      const float3 light = value.rgb * value.rgb;
      old += float4(light, 1.f) * weights[0][offset.x] * weights[1][offset.y];
      if (is_middle) {
        const float2 share = lerp(1.f - part, part, float2(offset - 1));
        near_old += float4(light, 1.f) * share.x * share.y;
      }
    }
    if (!is_whole) old = near_old;
    // Catmull-Rom undershoots next to bright edges.
    old.rgb = max(old.rgb, 0.f);
    if (has_weapon_history != 0u && old.a > 0.01f) {
      steady = lerp(clamp(old.rgb / old.a, mean - spread, mean + spread), shown, NEW_SHARE);
      const float now_light = dot(shown, LUMA), steady_light = dot(steady, LUMA);
      // Only where it comes and goes, so that nothing else becomes softer.
      const float change = abs(now_light - steady_light) / (max(now_light, steady_light) + DARK);
      shown = lerp(shown, steady, smoothstep(SMALL_CHANGE, LARGE_CHANGE, change) * closeness);
    }
  }
  weapon[id.xy] = float4(sqrt(steady), closeness > 0.f ? 1.f : 0.f);
  if (near_blur.x > 0.f) {
    const float luma = dot(shown, LUMA);
    shown = Compress(BlurNear(int2(id.xy), shown / max(1.f - luma, 1e-4f)));
  }
  game_output[id.xy] = float4(shown, 1.f);
}
