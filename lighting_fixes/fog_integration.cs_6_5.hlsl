// What the fog between the camera and every cell of its volume does: the light it adds, and how much it lets through.
//
// As the game's 0x3486E040. That stops where the opaque surfaces end and leaves what is behind as it was, possibly empty.
// Something see-through that looks it up there turned black, in blocks, mostly seen through binoculars.

// Light, and density. Negative where nothing was lit because it is hidden.
Texture3D<float4> fog_light : register(t0);
RWTexture3D<float4> fog : register(u0);

cbuffer Game : register(b0) {
  float4 game[58];
}

static const uint3 VOLUME_SIZE = uint3(320u, 192u, 128u);
// Slice n begins at exp2(n * this) - 1 meters.
static const float SLICE_SCALE = 0.0781360045f;
static const float DENSITY_SCALE = 1.44269502f;
static const float MIN_DENSITY = 1e-5f;
static const float HIDDEN_DENSITY = -1.f;

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  if (any(id >= VOLUME_SIZE)) return;
  float4 result = float4(0.f, 0.f, 0.f, 1.f);
  bool is_hidden = false;
  for (uint slice = 0u; slice < VOLUME_SIZE.z; slice++) {
    if (!is_hidden) {
      const float4 cell = fog_light[uint3(id.xy, slice)];
      is_hidden = cell.a < HIDDEN_DENSITY;
      if (!is_hidden && all(isfinite(cell))) {
        const float density = max(cell.a, MIN_DENSITY);
        const float thickness = exp2((slice + 1u) * SLICE_SCALE) - exp2(slice * SLICE_SCALE);
        const float through = exp2(-DENSITY_SCALE * thickness * density);
        result.rgb += cell.rgb * game[57].rgb * (1.f - through) * result.a;
        result.a *= through;
      }
    }
    fog[uint3(id.xy, slice)] = result;
  }
}
