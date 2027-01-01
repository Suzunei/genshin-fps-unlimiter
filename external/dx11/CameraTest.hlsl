// The resource objects have no tags. Only the shader binding table
// identifies the two camera inputs, with another RG16F texture in between.
Texture2D<float> _CameraDepthTexture : register(t5);
Texture2D<float2> normals : register(t6);
Texture2D<float2> _CameraMotionVectorsTexture : register(t11);
RWTexture2D<float4> output : register(u0);

float4 sampleInputs(int3 p) {
    return float4(_CameraMotionVectorsTexture.Load(p), _CameraDepthTexture.Load(p), normals.Load(p).x);
}
float4 CameraPS(float4 pos : SV_Position) : SV_Target {
    return sampleInputs(int3(pos.xy, 0));
}
[numthreads(1,1,1)]
void CameraCS(uint3 id : SV_DispatchThreadID) {
    output[id.xy] = sampleInputs(int3(id));
}
