// NVIDIA stores displacement in signed S10.5 source pixels. Decode once per
// grid point so the interpolation shader can use bilinear texture filtering.
Texture2D<int2> packedVector : register(t0);
Texture2D<uint> matchCost : register(t1);

float4 DecodeFlow(float4 pos : SV_Position) : SV_Target {
    int3 index = int3(pos.xy, 0);
    return float4(float2(packedVector.Load(index)) / 32.0, float(matchCost.Load(index)), 0);
}
