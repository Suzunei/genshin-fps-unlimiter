// Native WGC BGRA UNORM is exposed to the shader in RGB order.
Texture2D<float4> image : register(t0);
RWBuffer<uint4> rgb8 : register(u0);

[numthreads(16, 16, 1)]
void PackRgb(uint3 id : SV_DispatchThreadID) {
    uint w, h;
    image.GetDimensions(w, h);
    if (id.x >= w || id.y >= h) return;
    uint3 rgb = f32tof16(image.Load(int3(id.xy,0)).rgb);
    rgb8[id.y*w + id.x] = uint4(rgb.x | (rgb.y << 16), rgb.z, 0, 0);
}

Buffer<uint4> tiles32 : register(t1);
cbuffer Dimensions : register(b0) { float2 inputSize; };

float channel(uint tile, uint index) {
    uint bits = tiles32[tile + index/8][(index/2) % 4];
    return f16tof32(bits >> ((index % 2)*16));
}

float4 UnpackRgb(float4 position : SV_Position) : SV_Target {
    uint2 p = uint2(position.xy);
    uint tile = 4*((p.y/3)*(uint(inputSize.x)/2) + p.x/3);
    uint lane = (p.y%3)*3 + p.x%3;
    return float4(channel(tile, lane), channel(tile, lane+9), channel(tile, lane+18), 1);
}
