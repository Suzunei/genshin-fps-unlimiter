cbuffer TestInputs : register(b0) {
    float2 displacement;
    float z, offset;
    float flat;
};
struct Scene {
    float4 color : SV_Target0;
    float2 decoy : SV_Target1;
    float2 velocity : SV_Target2;
    float depth : SV_Depth;
};
Scene NativeScene(float4 pos : SV_Position) {
    Scene result;
    float c = flat < 0 ? saturate((floor(pos.x) - offset) / 255.0) : flat;
    result.color = float4(c,c,c,1);
    result.decoy = float2(.375,-.75);
    result.velocity = displacement;
    result.depth = z;
    return result;
}

cbuffer TestView : register(b3) {
    float4 header;
    row_major float4x4 unity_MatrixVP;
};
Texture2D<float> _CameraDepthTexture : register(t5);
float4 CameraDepthPS(float4 pos : SV_Position) : SV_Target {
    float depth = _CameraDepthTexture.Load(int3(pos.xy,0));
    return mul(unity_MatrixVP,float4(pos.xy,depth,1));
}
