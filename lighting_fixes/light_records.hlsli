// What is kept of the surroundings of every pixel, for light without any history. Two buffers, both with the size of the image
// in front:
// The one of the motion vectors: behind those and the tiles (16 x 16 pixels, 16 bytes), what came along from the previous frame.
// The one of the levels: what light_level.cs made of it.
// Needs size.

static const uint RECORD_HEADER = 16u;

uint GetPixelOffset(uint2 pixel) {
  return (pixel.y * size.x + pixel.x) * 4u;
}

uint GetRecordOffset(uint2 pixel) {
  return RECORD_HEADER + size.x * size.y * 4u + (size.x / 16u) * (size.y / 16u) * 16u + GetPixelOffset(pixel);
}

uint GetRecordNormalOffset(uint2 pixel) {
  return GetRecordOffset(pixel) + size.x * size.y * 4u;
}

uint GetLevelOffset(uint2 pixel) {
  return RECORD_HEADER + GetPixelOffset(pixel);
}

uint GetLevelNormalOffset(uint2 pixel) {
  return GetLevelOffset(pixel) + size.x * size.y * 4u;
}

struct Level {
  // Of the rays, compressed, as the game averages it.
  float brightness;
  // Of what they meet, as a share of 48 m.
  float distance;
  // The brightness against that of a plain average.
  float bias;
};

struct Average {
  // No longer than one.
  float3 normal;
  float frames;
  // What the surroundings leave of the light.
  float share;
};

static const float MAX_BIAS = 2.f;
static const float MAX_SHARE = 1.25f;

// Rounds up or down by chance, so that small steps are not lost: what is stored changes by as little as a 32nd per frame.
uint Round(float value, float most, float chance) {
  return uint(min(floor(saturate(value) * most + chance), most));
}

uint PackLevel(Level level, float chance) {
  return Round(level.brightness, 1023.f, chance) | (Round(sqrt(max(0.f, level.distance)), 4095.f, frac(chance * 7.31f)) << 10u)
         | (Round(level.bias / MAX_BIAS, 1023.f, frac(chance * 13.17f)) << 22u);
}

Level UnpackLevel(uint packed) {
  const float root = float((packed >> 10u) & 4095u) / 4095.f;
  Level level;
  level.brightness = float(packed & 1023u) / 1023.f;
  level.distance = root * root;
  level.bias = float(packed >> 22u) / 1023.f * MAX_BIAS;
  return level;
}

uint PackAverage(Average average, float chance) {
  const float3 octahedron = average.normal / max(abs(average.normal.x) + abs(average.normal.y) + abs(average.normal.z), 1e-6f);
  float2 folded = octahedron.xy;
  if (octahedron.z < 0.f) {
    folded = (1.f - abs(octahedron.yx)) * float2(octahedron.x >= 0.f ? 1.f : -1.f, octahedron.y >= 0.f ? 1.f : -1.f);
  }
  return Round(folded.x * 0.5f + 0.5f, 255.f, chance) | (Round(folded.y * 0.5f + 0.5f, 255.f, frac(chance * 7.31f)) << 8u)
         | (Round(length(average.normal), 31.f, frac(chance * 13.17f)) << 16u) | (uint(min(average.frames, 31.f)) << 21u)
         | (Round(average.share / MAX_SHARE, 63.f, frac(chance * 29.71f)) << 26u);
}

Average UnpackAverage(uint packed) {
  const float2 folded = float2(packed & 255u, (packed >> 8u) & 255u) / 255.f * 2.f - 1.f;
  float3 normal = float3(folded, 1.f - abs(folded.x) - abs(folded.y));
  if (normal.z < 0.f) {
    normal.xy = (1.f - abs(normal.yx)) * float2(normal.x >= 0.f ? 1.f : -1.f, normal.y >= 0.f ? 1.f : -1.f);
  }
  Average average;
  average.normal = normalize(normal) * (float((packed >> 16u) & 31u) / 31.f);
  average.frames = float((packed >> 21u) & 31u);
  average.share = float(packed >> 26u) / 63.f * MAX_SHARE;
  return average;
}
