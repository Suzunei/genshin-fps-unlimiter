// Public host bindings queried by the add-on. This pass only touches a
// private 1x1 texture and never writes to the display or the source views.
texture2D FpsBridgeDepth : DEPTH;
texture2D FpsBridgeMotion : FPS_MV_PIXELS;
sampler2D FpsDepthSampler { Texture = FpsBridgeDepth; };
sampler2D FpsMotionSampler { Texture = FpsBridgeMotion; };
texture2D FpsProbe { Width = 1; Height = 1; Format = RGBA8; };

void FpsVertex(uint id : SV_VertexID, out float4 pos : SV_Position) {
    pos = float4(id == 1 ? 3.0 : -1.0, id == 2 ? -3.0 : 1.0, 0.0, 1.0);
}
float4 FpsPixel(float4 pos : SV_Position) : SV_Target {
    return float4(tex2D(FpsDepthSampler, pos.xy).r, tex2D(FpsMotionSampler, pos.xy).rg, 1.0);
}
technique FrameBridge {
    pass {
        VertexShader = FpsVertex;
        PixelShader = FpsPixel;
        RenderTarget = FpsProbe;
    }
}
