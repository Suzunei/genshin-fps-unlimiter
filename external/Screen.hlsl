// Input and output in display-space SDR. The capture contains HUD as well as scenery.
Texture2D<float4> src : register(t0);
Texture2D<float4> prev : register(t1);
Texture2D<float4> motion : register(t2);
SamplerState linearClamp : register(s0);
cbuffer Dimensions : register(b0) {
    float2 inputSize;
    float2 outputSize;
    float2 origin;
    float2 flowExtent;
    float phase; // fraction of the distance from the previous to the current frame
    float2 workSize; // EASU raster before the optional area resolve
    float motionScale; // map high-resolution colors to source-space flow
};

float4 Triangle(uint id : SV_VertexID) : SV_Position {
    return float4((id == 1 ? 3 : -1), (id == 2 ? -3 : 1), 0, 1);
}

// The statistics are already in output pixels, after interpolation and FSR.
float4 HudCopy(float4 pos : SV_Position) : SV_Target {
    return src.Load(int3(pos.xy, 0));
}

float4 Copy(float4 pos : SV_Position) : SV_Target {
    return float4(src.SampleLevel(linearClamp, (pos.xy - origin) / outputSize, 0).rgb, 1);
}

// Search for displacement from previous to current, centered on a mid-frame block.
// Matching symmetric neighborhoods avoids holes from forward scattering vectors.
float cost(float2 center, float2 delta, float lod) {
    float sum = 0;
    float spacing = max(2.0, exp2(lod));
    [unroll] for (int j = 0; j < 4; ++j) {
        [unroll] for (int i = 0; i < 4; ++i) {
            float2 p = center + (float2(i,j) - 1.5) * spacing;
            float3 a = prev.SampleLevel(linearClamp, (p - delta * 0.5) / inputSize, lod).rgb;
            float3 b = src.SampleLevel(linearClamp, (p + delta * 0.5) / inputSize, lod).rgb;
            sum += dot(abs(a - b), float3(.25,.5,.25));
        }
    }
    return sum / 16.0 + dot(abs(delta), float2(.00035,.00035));
}

float4 FindMotion(float4 pos : SV_Position) : SV_Target {
    float2 center = pos.xy * 8.0;
    float stationary = cost(center, 0, 0);
    [branch] if (stationary < .004) return float4(0, 0, stationary, 0);
    float2 best = 0;
    float error = 1;
    [loop] for (int level = 3; level >= 0; --level) {
        float2 base = best;
        int radius = level == 3 ? 2 : 1;
        error = cost(center, base, level);
        [loop] for (int j = -radius; j <= radius; ++j) {
            [loop] for (int i = -radius; i <= radius; ++i) {
                float2 d = base + float2(i, j) * exp2(float(level));
                float e = cost(center, d, level);
                if (e < error) { best = d; error = e; }
            }
        }
    }
    if (error >= stationary) return float4(0, 0, stationary, 0);
    return float4(best, error, saturate((stationary - error) / .035));
}

float4 Midpoint(float4 pos : SV_Position) : SV_Target {
    float2 p = pos.xy * motionScale;
    // The block matcher estimates velocity on the half-time grid.
    float2 grid = 8.0 * ceil(inputSize / 8.0);
    float4 flow = motion.SampleLevel(linearClamp, p / grid, 0);
    if (phase != .5)
        flow = motion.SampleLevel(linearClamp, (p + (.5 - phase) * flow.xy) / grid, 0);
    float3 a = prev.SampleLevel(linearClamp, (p - phase * flow.xy) / inputSize, 0).rgb;
    float3 b = src.SampleLevel(linearClamp, (p + (1 - phase) * flow.xy) / inputSize, 0).rgb;
    float3 current = src.Load(int3(pos.xy,0)).rgb;
    float3 old = prev.Load(int3(pos.xy,0)).rgb;
    // Reject disocclusions and bad matches, keep stable UI pixels in place.
    float inconsistency = dot(abs(a - b), float3(.25,.5,.25));
    float change = dot(abs(old - current), float3(.25,.5,.25));
    float trust = flow.w * (1 - smoothstep(.045,.155,flow.z)) *
        (1 - smoothstep(.06,.22,inconsistency)) * smoothstep(.002,.025,change);
    return float4(lerp(phase < .5 ? old : current, lerp(a,b,phase), trust), 1);
}

// Registered NVOFA inputs have stable roles across frames. Read the client
// textures directly, independent of the later letterboxed presentation.
float FlowLuma(float4 pos : SV_Position) : SV_Target {
    return dot(src.Load(int3(pos.xy,0)).rgb, float3(.299,.587,.114));
}

// Both fields use source-pixel units. A candidate originating at q must land
// back on q after following the opposite field at its projected endpoint.
Texture2D<float4> reverseMotion : register(t3);

float colorDistance(float3 a, float3 b) {
    return dot(abs(a-b), float3(.25,.5,.25));
}

bool inImage(float2 p) {
    return all(p >= .5) && all(p <= inputSize - .5);
}

struct Candidate {
    float3 color;
    float2 delta;
    float trust;
};

Candidate estimate(float2 p, float fraction, Texture2D<float4> direct, Texture2D<float4> opposite,
                   Texture2D<float4> start, Texture2D<float4> end) {
    // Invert q + fraction * flow(q) = p. The fields live at the two endpoints,
    // not at the requested time, especially near moving silhouettes.
    float2 q = p;
    [unroll] for (int i=0; i<2; ++i)
        q = p - fraction * direct.SampleLevel(linearClamp, q/flowExtent, 0).xy;
    float3 f = direct.SampleLevel(linearClamp, q/flowExtent, 0).xyz;
    float2 target = q + f.xy;
    float3 b = opposite.SampleLevel(linearClamp, target/flowExtent, 0).xyz;
    float2 fb = f.xy + b.xy;
    float2 residual = q + fraction * f.xy - p;
    // Permit slightly more endpoint error on fast motion. A missing reverse
    // correspondence indicates a likely occlusion or newly revealed pixel.
    float tolerance = .75 + .0025 * dot(f.xy, f.xy);
    float consistency = 1 - smoothstep(.4, 3.0, dot(fb,fb) / tolerance);
    float converged = 1 - smoothstep(.25, 4.0, dot(residual,residual));
    float reliable = 1 - smoothstep(24.0, 112.0, max(f.z,b.z));
    float3 sampleA = start.SampleLevel(linearClamp, q/inputSize, 0).rgb;
    float3 sampleB = end.SampleLevel(linearClamp, target/inputSize, 0).rgb;
    float photo = 1 - smoothstep(.045, .19, colorDistance(sampleA,sampleB));
    Candidate c;
    c.color = sampleA;
    c.delta = f.xy;
    c.trust = (inImage(q) && inImage(target)) ? consistency * converged * reliable * photo : 0;
    return c;
}

float4 OpticalMidpoint(float4 pos : SV_Position) : SV_Target {
    float2 p = pos.xy * motionScale;
    float3 current = src.Load(int3(pos.xy,0)).rgb;
    float3 old = prev.Load(int3(pos.xy,0)).rgb;
    float change = colorDistance(current,old);
    // Preserve stationary HUD pixels and avoid unnecessary work on flat areas.
    [branch] if (change < .002) return float4(current,1);
    Candidate a = estimate(p, phase, motion, reverseMotion, prev, src);
    Candidate b = estimate(p, 1 - phase, reverseMotion, motion, src, prev);
    // A divergent pair can represent two different surfaces. Only blend if
    // the paths describe the same surface. Otherwise prefer the reliable side.
    float2 disagreement = a.delta + b.delta;
    float same = (1 - smoothstep(1, 9, dot(disagreement,disagreement))) *
                 (1 - smoothstep(.045, .16, colorDistance(a.color,b.color)));
    float wa = (1 - phase) * a.trust, wb = phase * b.trust;
    float3 blend = (a.color * wa + b.color * wb) / max(.0001, wa + wb);
    float3 better = (a.trust > b.trust) ? a.color : b.color;
    float coverage = smoothstep(.12, .68, max(a.trust,b.trust)) * smoothstep(.002, .018, change);
    // On low confidence use the temporally nearer endpoint.
    return float4(lerp(phase < .5 ? old : current, lerp(better,blend,same), coverage),1);
}

// Top half of the shared texture contains the matching SDR color.
float4 SharedColor(float4 pos : SV_Position) : SV_Target {
    return float4(src.Load(int3(pos.xy,0)).rgb, 1);
}

// Geometry is defined at current-frame pixels, in pixels towards the
// previous frame. Old motion points to an even older frame and is never
// used as an invented forward field. Old depth verifies visibility.
float4 geometryAt(Texture2D<float4> field, float2 p) {
    return field.Load(int3(clamp(floor(p), 0, inputSize-1), 0));
}
float deviceDepth(float4 g) { return g.z + g.w / 4096.0; }

float4 GeometryMidpoint(float4 pos : SV_Position) : SV_Target {
    float2 p = pos.xy * motionScale;
    float3 current = src.Load(int3(pos.xy,0)).rgb;
    float3 old = prev.Load(int3(pos.xy,0)).rgb;
    float change = colorDistance(current,old);
    [branch] if (change < .002) return float4(current,1);

    // Here MV points backwards from the current image.
    float back = 1 - phase;
    float3 fallback = phase < .5 ? old : current;
    float2 q = p;
    [unroll] for (int i = 0; i < 3; ++i)
        q = p - back * geometryAt(motion,q).xy;
    float4 g = geometryAt(motion,q);
    float2 target = q + g.xy;
    float2 residual = q + back * g.xy - p;
    if (!inImage(q) || !inImage(target) || g.z < 0 || dot(residual,residual) > 1)
        return float4(fallback,1);
    float4 before = geometryAt(reverseMotion,target);
    if (before.z < 0) return float4(fallback,1);
    float z = deviceDepth(g), oldZ = deviceDepth(before);
    // Raw depth is nonlinear. Tighten the rejection range near the far
    // plane. Without camera matrices this is a conservative heuristic.
    float tolerance = .0003 + .025 * (1 - max(z,oldZ));
    float depthTrust = 1 - smoothstep(tolerance, 3*tolerance, abs(z-oldZ));
    float3 a = prev.SampleLevel(linearClamp, target/inputSize, 0).rgb;
    float3 b = src.SampleLevel(linearClamp, q/inputSize, 0).rgb;
    float trust = depthTrust * (1 - smoothstep(.045, .17, colorDistance(a,b)));
    return float4(lerp(fallback, lerp(a,b,phase), trust * smoothstep(.002,.018,change)),1);
}

#define A_GPU 1
#define A_HLSL 1
#include "fsr1/ffx_a.h"
#define FSR_EASU_F 1
#define FSR_RCAS_F 1
AF4 FsrEasuRF(AF2 p) { return src.GatherRed(linearClamp, p); }
AF4 FsrEasuGF(AF2 p) { return src.GatherGreen(linearClamp, p); }
AF4 FsrEasuBF(AF2 p) { return src.GatherBlue(linearClamp, p); }
AF4 FsrRcasLoadF(ASU2 p) { return src.Load(int3(clamp(p, 0, int2(outputSize) - 1), 0)); }
void FsrRcasInputF(inout AF1 r, inout AF1 g, inout AF1 b) {}
#include "fsr1/ffx_fsr1.h"

float4 Upscale(float4 pos : SV_Position) : SV_Target {
    uint4 c0,c1,c2,c3;
    FsrEasuCon(c0,c1,c2,c3, inputSize.x,inputSize.y, inputSize.x,inputSize.y, workSize.x,workSize.y);
    float3 rgb;
    FsrEasuF(rgb, uint2(pos.xy), c0,c1,c2,c3);
    return float4(rgb,1);
}

// Integrate the overlap with each covered texel. One bilinear sample
// combines two adjacent weights on each axis. The common 1080p path
// needs at most four fetches, including fractional 1440p -> 1080p.
float4 ResolveArea(float4 pos : SV_Position) : SV_Target {
    float2 span = workSize / outputSize;
    // Exactly 3840x2160 to 1920x1080 is one hardware-filtered 2x2 box.
    [branch] if (all(workSize == 2 * outputSize))
        return float4(src.SampleLevel(linearClamp, pos.xy / outputSize, 0).rgb, 1);
    float2 lo = floor(pos.xy) * span;
    float2 hi = lo + span;
    float2 base = floor(lo);
    float3 result = 0;
    [loop] for (float y = base.y; y < hi.y; y += 2) {
        float wy = max(0, min(hi.y,y+2) - max(lo.y,y));
        float v = y + .5 + saturate((min(hi.y,y+2) - y - 1) / max(wy,1e-6));
        [loop] for (float x = base.x; x < hi.x; x += 2) {
            float wx = max(0, min(hi.x,x+2) - max(lo.x,x));
            float u = x + .5 + saturate((min(hi.x,x+2) - x - 1) / max(wx,1e-6));
            result += src.SampleLevel(linearClamp, float2(u,v) / workSize, 0).rgb * (wx * wy);
        }
    }
    return float4(result / (span.x * span.y), 1);
}

float4 Sharpen(float4 pos : SV_Position) : SV_Target {
    uint4 config;
    FsrRcasCon(config, .65);
    float r,g,b;
    FsrRcasF(r,g,b, uint2(pos.xy - origin),config);
    return float4(r,g,b,1);
}
