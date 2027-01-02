// RIFE estimates inverse motion on a fixed analysis grid. Warp the original
// color endpoints (QuickSR textures when enabled) in normalized coordinates.
Texture2D<float4> first : register(t0);
Texture2D<float4> second : register(t1);
RWBuffer<uint4> pairs : register(u0);
Buffer<uint4> fields : register(t2);
SamplerState linearClamp : register(s0);
static const uint2 grid = uint2(512,288);

[numthreads(16,16,1)]
void PackPair(uint3 id : SV_DispatchThreadID) {
    float2 uv = (id.xy+.5)/grid;
    uint3 a = f32tof16(first.SampleLevel(linearClamp,uv,0).rgb);
    uint3 b = f32tof16(second.SampleLevel(linearClamp,uv,0).rgb);
    pairs[id.y*grid.x+id.x] = uint4(a.r | (a.g<<16), a.b | (b.r<<16),
                                    b.g | (b.b<<16), f32tof16(.5));
}

struct Motion { float4 uv; float mask; };
Motion getField(int2 p) {
    p = clamp(p,0,int2(grid)-1);
    uint4 raw = fields[p.y*grid.x+p.x];
    Motion m;
    m.uv = f16tof32(uint4(raw.x,raw.x>>16,raw.y,raw.y>>16));
    m.mask = f16tof32(raw.z);
    return m;
}
Motion mixField(Motion a, Motion b, float f) {
    Motion m;
    m.uv = lerp(a.uv,b.uv,f);
    m.mask = lerp(a.mask,b.mask,f);
    return m;
}
float4 RifeMidpoint(float4 pos : SV_Position) : SV_Target {
    uint w,h;
    first.GetDimensions(w,h);
    float2 uv = pos.xy/float2(w,h);
    float3 a = first.Load(int3(pos.xy,0)).rgb;
    float3 b = second.Load(int3(pos.xy,0)).rgb;
    // Preserve unchanged text and icons exactly.
    [branch] if (all(a==b)) return float4(a,1);
    float2 p = uv*grid-.5;
    int2 q = int2(floor(p));
    float2 t = frac(p);
    Motion m = mixField(mixField(getField(q),getField(q+int2(1,0)),t.x),
                        mixField(getField(q+int2(0,1)),getField(q+1),t.x),t.y);
    float3 left = first.SampleLevel(linearClamp,uv+m.uv.xy/grid,0).rgb;
    float3 right = second.SampleLevel(linearClamp,uv+m.uv.zw/grid,0).rgb;
    return float4(lerp(right,left,m.mask),1);
}
cbuffer Dimensions : register(b0) { float2 inputSize; };
float4 ReduceCenter(float4 pos : SV_Position) : SV_Target {
    return float4(first.SampleLevel(linearClamp,pos.xy/inputSize,0).rgb,1);
}
