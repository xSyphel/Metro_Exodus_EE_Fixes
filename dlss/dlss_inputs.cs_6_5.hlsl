// The motion vectors DLSS gets where the game's do not fit.
//
// Heat haze and wavy glass show a pixel what lies next to it. The motion vector is taken from there, and leads to the
// place that showed the same thing in the previous frame.

// previous uv - uv
Texture2D<float2> game_motion : register(t0);
Texture2D<float4> game_distortion : register(t1);
Texture2D<float> game_depth : register(t2);
RWTexture2D<float2> motion : register(u0);

cbuffer Constants : register(b0) {
  uint2 size;
  // Of the motion vectors at a distance of one meter, in pixels.
  float motion_error;
  // View depth = depth_scale / (depth - depth_offset)
  float depth_scale;
  float depth_offset;
}

// From the pass that applies the haze.
static const float HAZE_SCALE = 0.035f;

float2 GetRawMotion(int2 pixel) {
  return game_motion[pixel] * size;
}

float GetViewDepth(int2 pixel) {
  return depth_scale / max(game_depth[pixel] - depth_offset, 1e-9f);
}

#include "./steady_motion.hlsli"

// In pixels.
float2 GetShift(int2 pixel) {
  uint2 distortion_size;
  game_distortion.GetDimensions(distortion_size.x, distortion_size.y);
  float2 shift = game_distortion[(pixel * int2(distortion_size)) / int2(size)].xy * HAZE_SCALE * size;
  return all(isfinite(shift)) ? shift : 0.f;
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  int2 pixel = int2(id.xy);
  if (any(id.xy >= size)) return;
  int2 last = int2(size) - 1;

  float2 pixel_motion = GetSteadyMotion(pixel, last, motion_error) / size;
  float2 shift = GetShift(pixel);
  if (any(shift != 0.f)) {
    float2 source = clamp(pixel + shift, 0.f, last);
    float2 source_before = source + (game_motion[int2(round(source))] * size);
    // The distortion is taken to stay in place, so it shifted the previous place by what is there now.
    float2 before = source_before - shift;
    for (uint step = 0u; step < 3u; step++) {
      before = source_before - GetShift(clamp(int2(round(before)), 0, last));
    }
    pixel_motion = (before - pixel) / size;
  }
  motion[pixel] = all(isfinite(pixel_motion)) ? pixel_motion : 0.f;
}
