// Turns surface normals that face away from the camera toward it.
//
// Thin metal sheets are two layers in the same place that face opposite ways. Which one is in front changes from pixel
// to pixel and frame to frame, and the one that faces away gets no light: dark triangles that flicker.

// A copy of the normals, which are drawn to: rows of packed R10G10B10A2. The game's root signature with the add-on's
// parameters in space77.
ByteAddressBuffer surface_normal : register(t1, space77);

cbuffer Constants : register(b0, space77) {
  float2 inverse_size;
  // Of the view at a distance of one: 1 / projection scale.
  float2 view_extent;
  // In bytes.
  uint row_pitch;
}

// Of the normal along the view ray. Normal maps tilt some normals slightly away.
static const float MIN_FACING_AWAY = 0.2f;
// What kind of surface it is, beside the normal: hair keeps something else there.
static const uint HAIR = 2u;

float4 main(float4 position : SV_Position) : SV_Target {
  const uint2 pixel = uint2(position.xy);
  const uint packed = surface_normal.Load(pixel.y * row_pitch + pixel.x * 4u);
  if (packed >> 30 == HAIR) discard;
  const float3 stored = float3(packed & 1023u, (packed >> 10) & 1023u, (packed >> 20) & 1023u) / 1023.f;
  const float2 clip = position.xy * inverse_size * float2(2.f, -2.f) + float2(-1.f, 1.f);
  const float3 direction = normalize(float3(clip * view_extent, 1.f));
  const float3 normal = stored * 2.f - 1.f;
  if (dot(normal, direction) <= MIN_FACING_AWAY * length(normal)) discard;
  // Stored as 0..1, so the opposite is exact.
  return float4(1.f - stored, float(packed >> 30) / 3.f);
}
