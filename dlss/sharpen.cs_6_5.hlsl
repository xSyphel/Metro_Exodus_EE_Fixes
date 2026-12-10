// Robust contrast adaptive sharpening (AMD FidelityFX FSR 1) of what DLSS or ray reconstruction made, which the game has
// compressed to 0..1. Edges do not overshoot what is next to them, and single pixels that stand out are sharpened less.
Texture2D<float4> source : register(t0);
RWTexture2D<float4> target : register(u0);

cbuffer Constants : register(b0) {
  uint2 size;
  float strength;
}

static const float3 LUMA = float3(0.299f, 0.587f, 0.114f);
// More than this and the filter has no solution.
static const float LIMIT = 0.25f - 1.f / 16.f;

// Contrast as it is seen.
float3 Get(int2 place) {
  return sqrt(saturate(source[clamp(place, 0, int2(size) - 1)].rgb));
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  if (any(id.xy >= size)) return;
  const int2 place = int2(id.xy);
  const float3 b = Get(place + int2(0, -1));
  const float3 d = Get(place + int2(-1, 0));
  const float3 e = Get(place);
  const float3 f = Get(place + int2(1, 0));
  const float3 h = Get(place + int2(0, 1));
  const float b_luma = dot(b, LUMA), d_luma = dot(d, LUMA), e_luma = dot(e, LUMA), f_luma = dot(f, LUMA), h_luma = dot(h, LUMA);
  const float highest = max(max(max(b_luma, d_luma), max(f_luma, h_luma)), e_luma);
  const float lowest = min(min(min(b_luma, d_luma), min(f_luma, h_luma)), e_luma);
  const float noise = saturate(abs(0.25f * (b_luma + d_luma + f_luma + h_luma) - e_luma) / max(highest - lowest, 1e-5f));

  const float3 least = min(min(b, d), min(f, h));
  const float3 most = max(max(b, d), max(f, h));
  const float3 to_black = min(least, e) / max(4.f * most, 1e-5f);
  const float3 to_white = (1.f - max(most, e)) / min(4.f * least - 4.f, -1e-5f);
  const float3 lobes = max(-to_black, to_white);
  const float calm = 1.f - 0.5f * noise;
  const float lobe = max(-LIMIT, min(max(lobes.r, max(lobes.g, lobes.b)), 0.f)) * min(strength, 1.f) * calm;
  float3 sharp = (lobe * (b + d + f + h) + e) / (4.f * lobe + 1.f);
  // Past RCAS's own limit: more of the pixel's difference to its neighbors, never beyond the darkest and brightest of them.
  const float extra = max(strength - 1.f, 0.f) * calm;
  sharp = clamp(sharp + extra * (e - 0.25f * (b + d + f + h)), min(least, e), max(most, e));
  sharp = saturate(sharp);
  target[id.xy] = float4(sharp * sharp, 1.f);
}
