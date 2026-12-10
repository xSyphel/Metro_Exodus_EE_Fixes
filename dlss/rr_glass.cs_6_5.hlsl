// The glass that goes on top of what ray reconstruction made, at the resolution of the output.
//
// Every frame the camera is shifted by another part of a pixel. What each frame sees of the glass is put together along the
// glass's own motion vectors, as DLSS does it with the image.
RWTexture2D<float4> glass_layer : register(u5);
// previous uv - uv
Texture2D<float2> game_glass_motion : register(t7);
RWTexture2D<float4> shown_glass : register(u15);
RWTexture2D<float4> previous_shown_glass : register(u16);

cbuffer Constants : register(b0) {
  uint2 size;
  uint frame;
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
  // In pixels of what was drawn.
  float2 jitter;
}

// How much a frame counts that saw the middle of the pixel.
static const float LARGEST_SHARE = 0.2f;
// Of the weights around what a frame saw, per pixel of the output and, as long as there is nothing better, of what was drawn.
static const float NARROW_FALLOFF = 2.f;
static const float WIDE_FALLOFF = 1.5f;

// Catmull-Rom: what moves by parts of a pixel stays sharp.
float4 GetWeights(float t) {
  const float t2 = t * t;
  const float t3 = t2 * t;
  return float4(-0.5f * t3 + t2 - 0.5f * t, 1.5f * t3 - 2.5f * t2 + 1.f, -1.5f * t3 + 2.f * t2 + 0.5f * t, 0.5f * t3 - 0.5f * t2);
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  if (any(id.xy >= size)) return;
  const float2 scale = float2(size) / float2(render_size);
  const float2 position = (float2(id.xy) + 0.5f) / scale + jitter;
  const int2 nearest = int2(floor(position));
  float4 narrow = 0.f, wide = 0.f;
  float narrow_weight = 0.f, wide_weight = 0.f;
  float4 least = 1e6f, most = 0.f;
  float2 motion = 0.f;
  float motion_distance = 1e6f;
  for (int i = 0; i < 9; i++) {
    const int2 place = clamp(nearest + int2(i % 3, i / 3) - 1, 0, int2(render_size) - 1);
    const float4 value = glass_layer[place];
    const float2 off = float2(place) + 0.5f - position;
    const float distance = dot(off, off);
    const float near = exp2(-dot(off * scale, off * scale) * NARROW_FALLOFF);
    const float far = exp2(-distance * WIDE_FALLOFF);
    narrow += value * near;
    narrow_weight += near;
    wide += value * far;
    wide_weight += far;
    least = min(least, value);
    most = max(most, value);
    if (value.a > 0.f && distance < motion_distance) {
      motion_distance = distance;
      motion = game_glass_motion[place];
    }
  }
  if (most.a <= 0.f) {
    shown_glass[id.xy] = 0.f;
    return;
  }
  const float4 seen = wide / wide_weight;
  float4 result = seen;
  const float2 before = float2(id.xy) + motion * float2(size);
  if (has_shown_glass != 0u && all(before >= 0.f) && all(before <= float2(size) - 1.f)) {
    const float2 corner = floor(before);
    const float4 x = GetWeights(before.x - corner.x);
    const float4 y = GetWeights(before.y - corner.y);
    float4 old = 0.f;
    for (int j = 0; j < 16; j++) {
      const int2 offset = int2(j % 4, j / 4);
      const float weight = x[offset.x] * y[offset.y];
      if (weight == 0.f) continue;
      old += previous_shown_glass[clamp(int2(corner) + offset - 1, 0, int2(size) - 1)] * weight;
    }
    if (all(isfinite(old))) {
      const float share = LARGEST_SHARE * min(1.f, narrow_weight);
      result = lerp(clamp(old, least, most), narrow_weight > 1e-4f ? narrow / narrow_weight : seen, share);
    }
  }
  shown_glass[id.xy] = float4(max(0.f, result.rgb), saturate(result.a));
}
