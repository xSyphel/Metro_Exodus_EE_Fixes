// Motion vectors without the shake of skinned meshes, whose previous places the game rounds coarsely far from the origin
// of the level. Averages pairs of opposite places on the same surface.
//
// The shader that includes this has GetRawMotion(int2), in pixels, and GetViewDepth(int2).

static const uint STEADY_PAIRS = 10u;
static const float STEADY_RADIUS = 16.f;
// Smaller errors, in pixels, do not show.
static const float LEAST_ERROR = 0.015f;
static const float FULL_ERROR = 0.03f;
static const float ERRORS_APART = 4.f;
static const float DEPTH_APART = 0.15f;
static const float DEPTH_BENT = 0.05f;

// error_scale: the error in pixels at a distance of one meter.
float2 GetSteadyMotion(int2 pixel, int2 last, float error_scale) {
  const float2 center = GetRawMotion(pixel);
  const float depth = GetViewDepth(pixel);
  const float error = error_scale / depth;
  if (!(error > LEAST_ERROR)) return center;
  float2 sum = center;
  float count = 1.f;
  for (uint index = 0u; index < STEADY_PAIRS; index++) {
    const float angle = index * 2.39996323f;
    const int2 offset = int2(round(STEADY_RADIUS * sqrt((index + 0.5f) / STEADY_PAIRS) * float2(cos(angle), sin(angle))));
    const int2 first = pixel + offset;
    const int2 second = pixel - offset;
    if (any(min(first, second) < 0) || any(max(first, second) > last)) continue;
    const float first_depth = GetViewDepth(first);
    const float second_depth = GetViewDepth(second);
    if (max(abs(first_depth - depth), abs(second_depth - depth)) > DEPTH_APART * depth) continue;
    if (abs(first_depth + second_depth - 2.f * depth) > DEPTH_BENT * depth) continue;
    const float2 mean = (GetRawMotion(first) + GetRawMotion(second)) * 0.5f;
    const float2 apart = abs(mean - center);
    if (!(max(apart.x, apart.y) < ERRORS_APART * error)) continue;
    sum += mean;
    count += 1.f;
  }
  return lerp(center, sum / count, saturate((error - LEAST_ERROR) / (FULL_ERROR - LEAST_ERROR)));
}
