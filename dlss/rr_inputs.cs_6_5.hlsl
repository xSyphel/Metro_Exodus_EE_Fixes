Texture2D<float4> game_albedo : register(t0);
// View space, as 0..1.
Texture2D<float4> game_normal : register(t1);
// Gloss and specular color.
Texture2D<float4> game_material : register(t2);
Texture2D<float4> game_color : register(t3);
// How far heat haze and wavy glass shift the image.
Texture2D<float4> game_distortion : register(t4);
// Moving glass, premultiplied by opacity; drawn with the smoke.
Texture2D<float4> game_glass : register(t5);
// Exposure applied before compression.
Texture2D<float> game_exposure : register(t6);
// previous uv - uv
Texture2D<float2> game_glass_motion : register(t7);
// Inverted: the sky is at 0.
Texture2D<float> game_depth : register(t9);
RWTexture2D<float4> diffuse_albedo : register(u0);
RWTexture2D<float4> specular_albedo : register(u1);
RWTexture2D<float4> normal_roughness : register(u2);
RWTexture2D<float4> linear_color : register(u3);
RWTexture2D<float> reflection_distance : register(u4);
RWTexture2D<float4> glass_layer : register(u5);
// Glass color per opacity averaged over time with its frame count, and a second average.
RWTexture2D<float4> glass_history : register(u9);
RWTexture2D<float4> previous_glass : register(u10);
RWTexture2D<float4> steady_glass : register(u13);
RWTexture2D<float4> previous_steady_glass : register(u14);
// From the reflection rays: distance as 16 bit float, frame number above it.
RWByteAddressBuffer game_reflection_distance : register(u7);
RWTexture2D<float4> color_before_transparency : register(u17);
RWTexture2D<float> depth_of_field_guide : register(u18);
// From the depth of field pass: frame number, then per pixel the image before particles (red < 0: none) and the guide.
RWByteAddressBuffer game_guides : register(u19);

cbuffer Constants : register(b0) {
  uint2 size;
  uint frame;
  float still_weight;
  // Tangents of half the field of view.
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
  // Reflection distance of the sky, or zero.
  float sky_reflection_distance;
  // A bit per guide to write: the image before particles, the depth of field.
  uint guides;
  // Rows that turn a view space normal into the space of the normals given to ray reconstruction.
  float4 normal_to_world[3];
  uint has_specular_fit;
}

// From the pass that applies the haze.
static const float HAZE_SCALE = 0.035f;
// Surface kind, stored beside the normal.
static const uint HAIR = 2u;
static const float HAIR_SPECULAR = 0.05f;
static const float3 LUMA = float3(0.299f, 0.587f, 0.114f);
static const float MAX_BRIGHTNESS = 0.9995f;
// Behind glass more opaque than this, nothing can be recovered.
static const float MIN_TRANSPARENCY = 0.05f;
// Below this, taken from clearer glass nearby.
static const float FILL_TRANSPARENCY = 0.25f;
static const int GLASS_RADIUS = 2;
static const float GLASS_FALLOFF = 0.25f;
static const float MAX_GLASS_FRAMES = 12.f;
// Largest difference between the second average and the faster first one.
static const float LARGEST_GLASS_CHANGE = 0.5f;
// Brighter than this times the average: a spark or flash, not averaged.
static const float LARGEST_GLASS_LIGHT = 10.f;
// Glass ends where less of it is around.
static const float GLASS_END = 0.9f;
// Below this opacity, glass is mostly reflection.
static const float MIRRORING_OPACITY = 0.05f;

// Specular albedo: Karis, "Physically Based Shading on Mobile".
float3 GetSpecularAlbedo(float3 specular, float roughness, float n_dot_v) {
  if (has_specular_fit != 0u) {
    // EnvBRDFApprox2, alpha = roughness squared.
    const float a = roughness * roughness;
    const float4 x = float4(1.f, n_dot_v, n_dot_v * n_dot_v, n_dot_v * n_dot_v * n_dot_v);
    const float4 y = float4(1.f, a, a * a, a * a * a);
    const float2x2 m1 = float2x2(0.99044f, -1.28514f, 1.29678f, -0.755907f);
    const float3x3 m2 = float3x3(1.f, 2.92338f, 59.4188f, 20.3225f, -27.0302f, 222.592f, 121.563f, 626.13f, 316.627f);
    const float2x2 m3 = float2x2(0.0365463f, 3.32707f, 9.0632f, -9.04756f);
    const float3x3 m4 = float3x3(1.f, 3.59685f, -1.36772f, 9.04401f, -16.3174f, 9.22949f, 5.56589f, 19.7886f, -20.2123f);
    const float bias = dot(mul(m1, x.xy), y.xy) * rcp(dot(mul(m2, x.xyw), y.xyw)) * saturate(specular.g * 50.f);
    const float scale = dot(mul(m3, x.xy), y.xy) * rcp(dot(mul(m4, x.xzw), y.xyw));
    return saturate(specular * max(0.f, scale) + max(0.f, bias));
  }
  const float4 r = roughness * float4(-1.f, -0.0275f, -0.572f, 0.022f) + float4(1.f, 0.0425f, 1.04f, -0.04f);
  const float a004 = min(r.x * r.x, exp2(-9.28f * n_dot_v)) * r.x + r.y;
  const float2 ab = float2(-1.04f, 1.04f) * a004 + r.zw;
  // The fit is slightly below zero for rough, dark surfaces.
  return saturate(specular * ab.x + ab.y);
}

float3 ToGuideSpace(float3 normal) {
  return float3(dot(normal_to_world[0].xyz, normal), dot(normal_to_world[1].xyz, normal), dot(normal_to_world[2].xyz, normal));
}

float3 Expand(float3 color) {
  color = max(0.f, color);
  return all(isfinite(color)) ? color / (1.f - min(dot(color, LUMA), MAX_BRIGHTNESS)) : 0.f;
}

// Haze does not shift it.
float4 GetGlass(int2 place) {
  const float4 glass = game_glass[place];
  return all(isfinite(glass)) ? float4(max(0.f, glass.rgb), saturate(glass.a)) : 0.f;
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  if (any(id.xy >= size)) return;
  uint2 distortion_size;
  game_distortion.GetDimensions(distortion_size.x, distortion_size.y);
  const float2 shift = game_distortion[(id.xy * distortion_size) / size].xy * HAZE_SCALE * size;
  const float2 shifted = float2(id.xy) + (all(isfinite(shift)) ? shift : 0.f);
  const int2 source = int2(clamp(round(shifted), 0.f, float2(size) - 1.f));

  const float2 clip = (float2(source) + 0.5f) / size * float2(2.f, -2.f) + float2(-1.f, 1.f);
  const float3 direction = normalize(float3(clip * view_extent, 1.f));
  const bool is_sky = game_depth[source] == 0.f;
  if (is_sky) {
    // The game never clears its surfaces under the sky.
    specular_albedo[id.xy] = float4(0.f, 0.f, 0.f, 1.f);
    normal_roughness[id.xy] = float4(ToGuideSpace(-direction), 1.f);
  } else {
    const float4 surface = game_normal[source];
    const float3 stored_normal = surface.xyz * 2.f - 1.f;
    const float length_squared = dot(stored_normal, stored_normal);
    const float3 normal = length_squared > 1e-6f ? stored_normal * rsqrt(length_squared) : -direction;
    const float4 material = game_material[source];
    const float roughness = saturate(1.f - material.r);
    // As the game's indirect light combine: hair stores something else there.
    const float3 specular = uint(surface.w * 3.001f) == HAIR ? HAIR_SPECULAR : material.gba;
    diffuse_albedo[id.xy] = float4(game_albedo[source].rgb, 1.f);
    specular_albedo[id.xy] = float4(GetSpecularAlbedo(specular, roughness, saturate(-dot(normal, direction))), 1.f);
    normal_roughness[id.xy] = float4(ToGuideSpace(normal), roughness);
  }

  const uint reflected = game_reflection_distance.Load((source.y * size.x + source.x) * 4u);
  // Recorded on another thread, maybe just before the number changed.
  const uint age = (frame - (reflected >> 16u) + 1u) & 0xFFFFu;
  reflection_distance[id.xy] = is_sky ? sky_reflection_distance : (age <= 2u ? f16tof32(reflected & 0xFFFFu) : 0.f);

  float3 linear_result = Expand(game_color[id.xy].rgb);
  if (has_glass != 0u) {
    const float exposure = game_exposure[int2(0, 0)];
    const float4 glass = GetGlass(id.xy);
    const float transparency = 1.f - glass.a;
    const float3 exposed_glass = glass.rgb * exposure;
    // Without the glass, still as dark as it makes it.
    const float3 rest = linear_result - exposed_glass;
    const float3 image = linear_result;
    linear_result = max(0.f, rest) / max(transparency, MIN_TRANSPARENCY);
    float3 shown = exposed_glass;
    float3 glass_color = 0.f;
    float3 steady_color = 0.f;
    float frames = 0.f;
    if (glass.a > 0.f) {
      // Averaged twice over time against the 8-frame shadow texel cycle on glass.
      float4 sum = 0.f;
      float4 behind = 0.f;
      float3 least = 1e6f, most = 0.f;
      float glass_count = 0.f;
      for (int y = -GLASS_RADIUS; y <= GLASS_RADIUS; y++) {
        for (int x = -GLASS_RADIUS; x <= GLASS_RADIUS; x++) {
          const int2 place = clamp(int2(id.xy) + int2(x, y), 0, int2(size) - 1);
          const float4 other = GetGlass(place);
          glass_count += other.a > 0.f ? 1.f : 0.f;
          const float weight = exp2(-float(x * x + y * y) * GLASS_FALLOFF);
          if (transparency < FILL_TRANSPARENCY) {
            behind += float4(max(0.f, Expand(game_color[place].rgb) - other.rgb * exposure), 1.f - other.a) * weight;
          }
          sum += other * weight;
        }
      }
      if (transparency < FILL_TRANSPARENCY) {
        const float3 filled = behind.a > MIN_TRANSPARENCY ? behind.rgb / behind.a : image;
        linear_result = lerp(filled, linear_result, smoothstep(0.f, FILL_TRANSPARENCY, transparency));
      }
      if (glass_count < GLASS_END * float((2 * GLASS_RADIUS + 1) * (2 * GLASS_RADIUS + 1))) {
        // Where the glass ends, what is behind is no brighter and no darker than beside.
        for (uint i = 0u; i < 9u; i++) {
          if (i == 4u) continue;
          const int2 place = clamp(int2(id.xy) + int2(i % 3u, i / 3u) - 1, 0, int2(size) - 1);
          const float4 other = GetGlass(place);
          const float3 other_behind = max(0.f, Expand(game_color[place].rgb) - other.rgb * exposure)
                                      / max(1.f - other.a, FILL_TRANSPARENCY);
          least = min(least, other_behind);
          most = max(most, other_behind);
        }
        linear_result = clamp(linear_result, least, most);
      }
      if (sum.a > 1e-5f) {
        glass_color = sum.rgb / sum.a;
        steady_color = glass_color;
        float3 flash = 0.f;
        frames = 1.f;
        if (has_glass_history != 0u) {
          const float2 before = float2(id.xy) + game_glass_motion[id.xy] * size;
          const float2 corner = floor(before);
          const float2 part = before - corner;
          float4 old = 0.f;
          float3 old_steady = 0.f;
          float old_weight = 0.f;
          for (uint i = 0u; i < 4u; i++) {
            const int2 offset = int2(i & 1u, i >> 1u);
            const int2 place = int2(corner) + offset;
            if (any(place < 0) || any(place >= int2(size))) continue;
            const float4 value = previous_glass[place];
            const float3 steady_value = previous_steady_glass[place].rgb;
            if (value.a <= 0.f || !all(isfinite(value)) || !all(isfinite(steady_value))) continue;
            const float2 share = lerp(1.f - part, part, float2(offset));
            old += value * share.x * share.y;
            old_steady += steady_value * share.x * share.y;
            old_weight += share.x * share.y;
          }
          if (old_weight > 0.01f) {
            old /= old_weight;
            old_steady /= old_weight;
            frames = min(old.a + 1.f, MAX_GLASS_FRAMES);
            const float3 averaged = glass_color * min(1.f, LARGEST_GLASS_LIGHT * dot(old.rgb, LUMA) / max(dot(glass_color, LUMA), 1e-6f));
            flash = glass_color - averaged;
            glass_color = lerp(old.rgb, averaged, 1.f / frames);
            const float light = dot(glass_color, LUMA);
            const float steady_light = max(dot(old_steady, LUMA), 1e-6f);
            old_steady *= clamp(steady_light, light * (1.f - LARGEST_GLASS_CHANGE), light * (1.f + LARGEST_GLASS_CHANGE)) / steady_light;
            steady_color = lerp(old_steady, glass_color, 1.f / frames);
          }
        }
        shown = lerp(shown, (steady_color + flash) * exposure * glass.a, saturate(glass.a / MIRRORING_OPACITY));
      }
      // Dust in front: what it hides of the glass, or the dust itself where the glass is opaque.
      const float3 dust = max(0.f, rest - transparency * linear_result) * (1.f - smoothstep(0.f, FILL_TRANSPARENCY, transparency));
      shown = max(0.f, shown + min(0.f, rest) + dust);
    }
    glass_history[id.xy] = float4(glass_color, frames);
    steady_glass[id.xy] = float4(steady_color, 1.f);
    glass_layer[id.xy] = float4(shown, glass.a);
  }
  linear_color[id.xy] = float4(linear_result, 1.f);
  if (guides != 0u) {
    // Where nothing is drawn over the image, the same color as the input.
    float3 before = linear_result;
    float guide = 0.f;
    if (game_guides.Load(0u) == frame) {
      const uint2 value = game_guides.Load2(16u + (id.y * size.x + id.x) * 8u);
      const float red = f16tof32(value.x & 0xFFFFu);
      if (red >= 0.f) {
        before = Expand(float3(red, f16tof32(value.x >> 16u), f16tof32(value.y & 0xFFFFu)));
      }
      guide = f16tof32(value.y >> 16u);
    }
    if ((guides & 1u) != 0u) color_before_transparency[id.xy] = float4(before, 1.f);
    if ((guides & 2u) != 0u) depth_of_field_guide[id.xy] = isfinite(guide) ? guide : 0.f;
  }
  // The sky's color as its albedo, so stars and clouds stay detail.
  if (is_sky) {
    diffuse_albedo[id.xy] = float4(linear_result / (1.f + max(linear_result.r, max(linear_result.g, linear_result.b))), 1.f);
  }
}
