// OpenWarp — Late-Stage Rotational Frame Warp Compute Shader (HLSL SM 5.1)
// Reprojects the rendered backbuffer using fresh sub-frame mouse deltas right before Present().

cbuffer WarpConstants : register(b0)
{
    uint   gWidth;
    uint   gHeight;
    float  gShiftX;         // Pixel shift X derived from fresh yaw delta
    float  gShiftY;         // Pixel shift Y derived from fresh pitch delta
    float  gTanHalfFovX;    // tan(fovX / 2) for perspective-accurate ray rotation
    float  gTanHalfFovY;    // tan(fovY / 2)
    uint   gEnabled;        // 1 = warp active, 0 = passthrough
    uint   gShowIndicator;  // 1 = draw subtle status pill in top-left corner
};

Texture2D<float4>   gSourceTex : register(t0);
RWTexture2D<float4> gOutputTex : register(u0);

float4 SampleBilinearClamped(float2 pos, float2 dims)
{
    float2 clamped = clamp(pos, float2(0.0, 0.0), dims - float2(1.0, 1.0));
    int2 p0 = int2(floor(clamped));
    int2 p1 = min(p0 + int2(1, 1), int2(dims) - int2(1, 1));
    float2 f = frac(clamped);

    float4 c00 = gSourceTex.Load(int3(p0.x, p0.y, 0));
    float4 c10 = gSourceTex.Load(int3(p1.x, p0.y, 0));
    float4 c01 = gSourceTex.Load(int3(p0.x, p1.y, 0));
    float4 c11 = gSourceTex.Load(int3(p1.x, p1.y, 0));

    return lerp(lerp(c00, c10, f.x), lerp(c01, c11, f.x), f.y);
}

[numthreads(8, 8, 1)]
void CSMain(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= gWidth || dtid.y >= gHeight)
        return;

    float2 dims = float2(gWidth, gHeight);
    float2 pixelPos = float2(dtid.x, dtid.y);
    float4 color;

    if (gEnabled == 0 || (abs(gShiftX) < 0.05 && abs(gShiftY) < 0.05))
    {
        color = gSourceTex.Load(int3(dtid.xy, 0));
    }
    else
    {
        // Perspective-aware rotational reprojection (matches camera yaw/pitch rotation)
        float2 ndc = (pixelPos + 0.5) / dims * 2.0 - 1.0;
        float yawRad = (gShiftX / dims.x) * (2.0 * gTanHalfFovX);
        float pitchRad = (gShiftY / dims.y) * (2.0 * gTanHalfFovY);

        // Construct view ray for current pixel
        float3 ray = normalize(float3(ndc.x * gTanHalfFovX, ndc.y * gTanHalfFovY, 1.0));

        // Rotate ray back by the fresh camera delta (yaw around Y, pitch around X)
        float cy = cos(yawRad);
        float sy = sin(yawRad);
        float3 r1 = float3(ray.x * cy + ray.z * sy, ray.y, -ray.x * sy + ray.z * cy);

        float cp = cos(pitchRad);
        float sp = sin(pitchRad);
        float3 r2 = float3(r1.x, r1.y * cp - r1.z * sp, r1.y * sp + r1.z * cp);

        float2 srcNdc = float2(r2.x / (r2.z * gTanHalfFovX), r2.y / (r2.z * gTanHalfFovY));
        float2 srcPos = (srcNdc * 0.5 + 0.5) * dims - 0.5;

        bool outOfBounds = (srcPos.x < 0.0 || srcPos.x >= dims.x - 1.0 ||
                            srcPos.y < 0.0 || srcPos.y >= dims.y - 1.0);

        color = SampleBilinearClamped(srcPos, dims);

        // Subtle edge-inpaint softening on disoccluded borders (prevents harsh edge streaks)
        if (outOfBounds)
        {
            float2 edgeDist = max(float2(0.0, 0.0), max(-srcPos, srcPos - (dims - 1.0)));
            float fade = saturate(1.0 - max(edgeDist.x, edgeDist.y) / 48.0);
            float4 blur1 = SampleBilinearClamped(srcPos + float2(4.0, 0.0), dims);
            float4 blur2 = SampleBilinearClamped(srcPos - float2(4.0, 0.0), dims);
            color = lerp((blur1 + blur2) * 0.5, color, fade);
        }
    }

    // Subtle status pill in top-left corner (10x10px): Green = Active, Gold = Paused
    if (gShowIndicator != 0 && dtid.x >= 12 && dtid.x < 24 && dtid.y >= 12 && dtid.y < 24)
    {
        color = (gEnabled != 0) ? float4(0.13, 0.77, 0.37, 1.0) : float4(0.85, 0.64, 0.20, 1.0);
    }

    gOutputTex[dtid.xy] = color;
}
