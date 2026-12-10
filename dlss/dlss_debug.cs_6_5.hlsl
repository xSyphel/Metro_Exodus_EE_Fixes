// Draws one of the DLSS inputs, or what DLSS made of them, over its output.
// The image is compressed to 0..1 here and expanded by the game afterwards.

Texture2D<float4> game_color : register(t0);
// previous uv - uv
Texture2D<float2> motion : register(t1);
Texture2D<float> depth : register(t2);
Texture2D<float4> distortion : register(t3);
// Before it is compressed for DLSS.
Texture2D<float4> scene_color : register(t4);
// weapon_shadow.hpp: the held weapon's own sun shadow map, and its constants as float4 rows: view to map (0-3), the
// camera's projection with the jitter (4-7), then is valid, map size, half width and half depth in meters.
Texture2D<float> weapon_map : register(t5);
Buffer<float4> weapon_constants : register(t6);
RWTexture2D<float4> output : register(u0);
SamplerState linear_sampler : register(s0);

cbuffer Constants : register(b0) {
  uint2 output_size;
  uint2 render_size;
  // From clip space with jitter to clip space without, of this and of the previous frame. Row vectors.
  row_major float4x4 clip_to_current;
  row_major float4x4 clip_to_previous;
  uint view;
  uint has_previous;
}

static const uint VIEW_INPUT = 1u;
static const uint VIEW_MOTION = 2u;
static const uint VIEW_OBJECT_MOTION = 3u;
static const uint VIEW_HISTORY = 4u;
static const uint VIEW_DISTORTION = 5u;
static const uint VIEW_INVALID = 6u;
static const uint VIEW_WEAPON_SHADOW = 8u;
static const uint VIEW_WEAPON_SHADOW_AND_MAP = 9u;
static const uint WEAPON_INSET_SIZE = 384u;
// How much nearer the sun the map must be than a surface to shade it.
static const float WEAPON_BIAS_METERS = 0.004f;

float3 HueToColor(float hue) {
  return saturate(abs((frac(hue + float3(0.f, 2.f / 3.f, 1.f / 3.f)) * 6.f) - 3.f) - 1.f);
}

// Direction as hue, length as brightness.
float3 VectorToColor(float2 pixels) {
  float hue = atan2(pixels.y, pixels.x) / 6.2831853f;
  return HueToColor(hue) * 0.6f * saturate(sqrt(length(pixels) / 30.f));
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  if (any(id.xy >= output_size)) return;
  float2 uv = (id.xy + 0.5f) / output_size;
  int2 pixel = min(int2(uv * render_size), int2(render_size) - 1);
  float3 input_color = game_color[pixel].rgb;
  float gray = dot(input_color, 1.f / 3.f) * 0.35f;
  float3 result = gray;

  if (view == VIEW_INPUT) {
    result = game_color.SampleLevel(linear_sampler, uv, 0.f).rgb;
  } else if (view == VIEW_MOTION) {
    result = (gray * 0.4f) + VectorToColor(motion[pixel] * output_size);
  } else if (view == VIEW_OBJECT_MOTION) {
    if (has_previous != 0u) {
      float2 render_uv = (pixel + 0.5f) / render_size;
      float4 clip = float4((render_uv.x * 2.f) - 1.f, 1.f - (render_uv.y * 2.f), depth[pixel], 1.f);
      float4 current = mul(clip, clip_to_current);
      float4 previous = mul(clip, clip_to_previous);
      float2 camera_motion = ((previous.xy / previous.w) - (current.xy / current.w)) * float2(0.5f, -0.5f);
      float2 own_motion = (motion[pixel] - camera_motion) * output_size;
      // Below this it is rounding.
      if (length(own_motion) > 0.75f) {
        result = (gray * 0.4f) + max(VectorToColor(own_motion), HueToColor(atan2(own_motion.y, own_motion.x) / 6.2831853f) * 0.1f);
      }
    }
  } else if (view == VIEW_HISTORY) {
    // What is not in this frame's neighborhood can only come from earlier ones.
    float3 low = input_color;
    float3 high = input_color;
    for (int y = -2; y <= 2; y++) {
      for (int x = -2; x <= 2; x++) {
        float3 neighbor = game_color[clamp(pixel + int2(x, y), 0, int2(render_size) - 1)].rgb;
        low = min(low, neighbor);
        high = max(high, neighbor);
      }
    }
    float3 drawn = output[id.xy].rgb;
    float3 outside = max(max(low - drawn, drawn - high), 0.f);
    result = gray + float3(saturate(max(outside.r, max(outside.g, outside.b)) * 8.f), 0.f, 0.f) * 0.8f;
  } else if (view == VIEW_DISTORTION) {
    uint2 distortion_size;
    distortion.GetDimensions(distortion_size.x, distortion_size.y);
    // As far as the pass that applies it shifts the image.
    float2 shift = distortion[min(uint2(uv * distortion_size), distortion_size - 1u)].xy * 0.035f;
    result = (gray * 0.4f) + VectorToColor(shift * output_size * 4.f);
  } else if (view == VIEW_WEAPON_SHADOW || view == VIEW_WEAPON_SHADOW_AND_MAP) {
    result = output[id.xy].rgb;
    float4 weapon = weapon_constants[8];
    uint map_size = uint(weapon.y);
    if (view == VIEW_WEAPON_SHADOW_AND_MAP && id.x + WEAPON_INSET_SIZE >= output_size.x && id.y < WEAPON_INSET_SIZE) {
      // Each pixel shows the nearest to the sun of the texels it covers, so that thin parts stay.
      uint step = (map_size + WEAPON_INSET_SIZE - 1u) / WEAPON_INSET_SIZE;
      uint2 first = uint2(id.x + WEAPON_INSET_SIZE - output_size.x, id.y) * map_size / WEAPON_INSET_SIZE;
      float nearest = 0.f;
      for (uint y = 0u; y < step; y++) {
        for (uint x = 0u; x < step; x++) {
          nearest = max(nearest, weapon_map[min(first + uint2(x, y), map_size - 1u)]);
        }
      }
      result = (nearest > 0.f) ? lerp(0.2f, 1.f, saturate(((nearest - 0.5f) * 4.f) + 0.5f)) : float3(0.f, 0.f, 0.15f);
    } else if (weapon.x != 0.f && depth[pixel] > 0.f) {
      // The view position as the light shaders rebuild it: a reversed infinite projection, depth = p22 + p23 / z.
      float4 x_row = weapon_constants[4];
      float4 y_row = weapon_constants[5];
      float4 z_row = weapon_constants[6];
      float2 render_uv = (pixel + 0.5f) / render_size;
      float2 ndc = float2((render_uv.x * 2.f) - 1.f, 1.f - (render_uv.y * 2.f));
      float z = z_row.w / (depth[pixel] - z_row.z);
      float4 view_position = float4((ndc.x - x_row.z) * z / x_row.x, (ndc.y - y_row.z) * z / y_row.y, z, 1.f);
      float3 map_position = float3(dot(weapon_constants[0], view_position), dot(weapon_constants[1], view_position),
                                   dot(weapon_constants[2], view_position));
      float2 map_uv = float2((map_position.x * 0.5f) + 0.5f, 0.5f - (map_position.y * 0.5f));
      if (all(map_uv >= 0.f) && all(map_uv <= 1.f)) {
        float receiver = saturate(map_position.z) + (WEAPON_BIAS_METERS / (2.f * weapon.w));
        int2 center = int2(map_uv * map_size);
        float shadow = 0.f;
        for (int y = -1; y <= 1; y++) {
          for (int x = -1; x <= 1; x++) {
            shadow += (weapon_map[clamp(center + int2(x, y), 0, int(map_size) - 1)] > receiver) ? 1.f : 0.f;
          }
        }
        result = lerp(result, (result * float3(1.f, 0.15f, 0.15f)) + float3(0.12f, 0.f, 0.f), shadow / 9.f);
      }
    }
  } else if (view == VIEW_INVALID) {
    float4 scene = scene_color[pixel];
    if (any(isnan(scene.rgb))) {
      result = float3(0.7f, 0.f, 0.f);
    } else if (any(isinf(scene.rgb))) {
      result = float3(0.7f, 0.6f, 0.f);
    } else if (any(scene.rgb < 0.f)) {
      result = float3(0.f, 0.f, 0.7f);
    } else if (!all(isfinite(motion[pixel]))) {
      result = float3(0.f, 0.7f, 0.f);
    }
  }
  output[id.xy] = float4(result, 1.f);
}
