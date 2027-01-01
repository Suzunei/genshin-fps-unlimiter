// Both buffers are GPU snapshots of the actual constant buffers at draw
// time. Normalize their packing to clip = mul(VP, world).
Buffer<float4> currentCB : register(t0);
Buffer<float4> previousCB : register(t1);
Texture2D<float> deviceDepth : register(t2);
cbuffer Reprojection : register(b0) {
    uint currentRow, previousRow, transposeCurrent, transposePrevious;
    float2 size, jitterDelta;
};

float4 minors(float4 a, float4 b, float4 c) {
    return float4(dot(a.yzw,cross(b.yzw,c.yzw)), -dot(a.xzw,cross(b.xzw,c.xzw)),
                  dot(a.xyw,cross(b.xyw,c.xyw)), -dot(a.xyz,cross(b.xyz,c.xyz)));
}

struct Vertex {
    float4 position : SV_Position;
    nointerpolation float4 x : TEXCOORD0;
    nointerpolation float4 y : TEXCOORD1;
    nointerpolation float4 z : TEXCOORD2;
    nointerpolation float4 w : TEXCOORD3;
};

Vertex ReprojectVS(uint id : SV_VertexID) {
    uint i = currentRow, j = previousRow;
    float4x4 a = float4x4(currentCB[i], currentCB[i+1], currentCB[i+2], currentCB[i+3]);
    float4x4 b = float4x4(previousCB[j], previousCB[j+1], previousCB[j+2], previousCB[j+3]);
    if (transposeCurrent) a = transpose(a);
    if (transposePrevious) b = transpose(b);
    // Invert only at the three fullscreen vertices, never per pixel.
    float4x4 co = float4x4(minors(a[1],a[2],a[3]), -minors(a[0],a[2],a[3]),
                          minors(a[0],a[1],a[3]), -minors(a[0],a[1],a[2]));
    float det = dot(a[0],co[0]);
    float oldDet = determinant(b);
    bool valid = isfinite(det) && isfinite(oldDet) && abs(det)>1e-12 && abs(oldDet)>1e-12;
    float4x4 transform = mul(b,transpose(co)) / (valid ? det : 1);
    Vertex result;
    result.position = float4(id == 1 ? 3 : -1, id == 2 ? -3 : 1, 0, 1);
    result.x = transform[0];
    result.y = transform[1];
    result.z = transform[2];
    result.w = valid ? transform[3] : 0;
    return result;
}

float2 ReprojectPS(Vertex input) : SV_Target {
    float2 p = input.position.xy;
    float depth = deviceDepth.Load(int3(p,0));
    // D3D NDC z already matches the projection, including reversed Z.
    float4 clip = float4(p / size * float2(2,-2) + float2(-1,1), depth, 1);
    float4 old = float4(dot(input.x,clip),dot(input.y,clip),dot(input.z,clip),dot(input.w,clip));
    // PackFrame converts this out-of-range vector to its invalid marker.
    if (!all(isfinite(old)) || old.w <= 1e-7 || old.z < 0 || old.z > old.w) return 65536;
    // Subtract in clip space before scaling to pixels. Subtracting two
    // absolute screen positions loses precision for subpixel movement.
    float2 mv = (old.xy - clip.xy * old.w) * float2(.5,-.5) * size / old.w + jitterDelta;
    if (any(p+mv < 0) || any(p+mv >= size)) return 65536;
    return mv;
}
