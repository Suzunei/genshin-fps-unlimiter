// Test scene rendered offscreen. The object moved eight pixels to the right
// and four up. This host writes UV deltas with the opposite sign to pixels.
cbuffer Scene : register(b0) {
    float4 motionTransform;
    uint reversedZ;
    float2 size;
    uint packedUV;
};

float4 Triangle(uint id : SV_VertexID) : SV_Position {
    return float4(id == 1 ? 3 : -1, id == 2 ? -3 : 1, 0, 1);
}

struct Targets {
    float2 unrelated : SV_Target0;
    float2 velocity : SV_Target1;
    float depth : SV_Depth;
};

Targets ScenePS(float4 pos : SV_Position) {
    bool object = all(abs(pos.xy - size * .5) < size * .25);
    Targets result;
    result.unrelated = float2(.6, .4);
    result.velocity = object ? float2(8, -4) / size : 0;
    if (packedUV) result.velocity += .5;
    float z = object ? .25 : .875;
    result.depth = reversedZ ? 1 - z : z;
    return result;
}

Texture2D<float> depth : register(t0);
Texture2D<float2> motion : register(t1);

float4 InspectPS(float4 pos : SV_Position) : SV_Target {
    int3 p = int3(pos.xy, 0);
    float z = depth.Load(p);
    float2 pixels = motion.Load(p) * motionTransform.xy + motionTransform.zw;
    return float4(reversedZ ? 1 - z : z, pixels, 1);
}
