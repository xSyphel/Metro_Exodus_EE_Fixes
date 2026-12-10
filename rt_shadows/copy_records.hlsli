// Copies the game's per-object records into a buffer the sun shaders can read.
Buffer<uint4> game_records : register(RECORDS_REGISTER);
RWByteAddressBuffer records : register(u0, space77);

[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  uint count;
  game_records.GetDimensions(count);
  records.Store4(id.x * 16u, id.x < count ? game_records[id.x] : 0u);
}
