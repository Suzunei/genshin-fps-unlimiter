// Exact RGB equality for WGC frames. Ignore the composition surface's alpha.
// One thread per 8x8 tile. Texture2D.Load returns zero outside either texture,
// so a partial right/bottom tile needs no padding or special-size dispatch.
Texture2D<float4> incoming : register(t0);
Texture2D<float4> preceding : register(t1);
RWBuffer<uint> changed : register(u0);

[numthreads(8, 8, 1)]
void CheckFrame(uint3 tid : SV_DispatchThreadID) {
    [loop] for (uint y = 0; y < 8; ++y) {
        [loop] for (uint x = 0; x < 8; ++x) {
            int3 p = int3(tid.xy * 8 + uint2(x, y), 0);
            if (any(incoming.Load(p).rgb != preceding.Load(p).rgb)) {
                InterlockedOr(changed[0], 1u);
                return;
            }
        }
    }
}
