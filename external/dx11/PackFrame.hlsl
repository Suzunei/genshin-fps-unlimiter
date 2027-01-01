// One keyed surface carries both planes. A single GPU ownership transfer
// covers color and geometry together. Color is SDR in display space.
cbuffer Packing : register(b0) {
    float4 transform;
    uint height;
    uint reversedZ;
    uint valid;
    uint padding;
};
Texture2D<float4> color : register(t0);
Texture2D<float> depth : register(t1);
Texture2D<float2> velocity : register(t2);

float4 PackVS(uint id : SV_VertexID) : SV_Position {
    return float4(id == 1 ? 3 : -1, id == 2 ? -3 : 1, 0, 1);
}

float4 PackFrame(float4 pos : SV_Position) : SV_Target {
    int3 p = int3(pos.xy, 0);
    [branch] if (p.y < (int)height) return color.Load(p);
    [branch] if (!valid) return 0;
    p.y -= height;
    float2 mv = velocity.Load(p) * transform.xy + transform.zw;
    float z = depth.Load(p);
    z = reversedZ ? 1 - z : z;
    if (!all(isfinite(mv)) || any(abs(mv) > 32768) || !(z >= 0 && z <= 1))
        return float4(0, 0, -1, 0);
    // Preserve fine depth differences near the far plane across FP16 storage.
    float hi = f16tof32(f32tof16(z));
    return float4(mv, hi, (z - hi) * 4096);
}
