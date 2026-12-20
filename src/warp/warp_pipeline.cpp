#include "warp_pipeline.h"

#include "../common/logger.h"

#include <algorithm>
#include <cmath>
#include <d3dcompiler.h>
#include <string>

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "d3dcompiler.lib")

namespace openwarp {

namespace {

constexpr float kPi = 3.14159265359f;

// Pass 1: Fast GPU Block-Matching Optical Flow Compute Shader (1/8 resolution)
const char* kFlowShader = R"HLSL(
cbuffer FlowCB : register(b0)
{
    uint gWidth;
    uint gHeight;
    uint gFlowW;
    uint gFlowH;
};

Texture2D<float4>   gPrevTex : register(t0);
Texture2D<float4>   gCurrTex : register(t1);
RWTexture2D<float2> gFlowOut : register(u0);

float Luma(float4 c) { return dot(c.rgb, float3(0.299, 0.587, 0.114)); }

float SampleLuma(Texture2D<float4> tex, int2 p, int2 maxP)
{
    int2 c = clamp(p, int2(0, 0), maxP);
    return Luma(tex.Load(int3(c, 0)));
}

[numthreads(8, 8, 1)]
void FlowCS(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= gFlowW || dtid.y >= gFlowH)
        return;

    int2 maxP = int2(gWidth - 1, gHeight - 1);
    int2 center = int2(dtid.x * 8 + 4, dtid.y * 8 + 4);

    float p0 = SampleLuma(gPrevTex, center, maxP);
    float p1 = SampleLuma(gPrevTex, center + int2(-3, -3), maxP);
    float p2 = SampleLuma(gPrevTex, center + int2( 3, -3), maxP);
    float p3 = SampleLuma(gPrevTex, center + int2(-3,  3), maxP);
    float p4 = SampleLuma(gPrevTex, center + int2( 3,  3), maxP);

    float bestSad = 1e9;
    float2 bestMv = float2(0.0, 0.0);

    for (int dy = -18; dy <= 18; dy += 6)
    {
        for (int dx = -18; dx <= 18; dx += 6)
        {
            int2 q = center + int2(dx, dy);
            float sad =
                abs(p0 - SampleLuma(gCurrTex, q, maxP)) +
                abs(p1 - SampleLuma(gCurrTex, q + int2(-3, -3), maxP)) +
                abs(p2 - SampleLuma(gCurrTex, q + int2( 3, -3), maxP)) +
                abs(p3 - SampleLuma(gCurrTex, q + int2(-3,  3), maxP)) +
                abs(p4 - SampleLuma(gCurrTex, q + int2( 3,  3), maxP));
            sad += (abs(dx) + abs(dy)) * 0.0005;
            if (sad < bestSad)
            {
                bestSad = sad;
                bestMv = float2(dx, dy);
            }
        }
    }

    float2 coarse = bestMv;
    for (int fy = -2; fy <= 2; fy += 2)
    {
        for (int fx = -2; fx <= 2; fx += 2)
        {
            float2 cand = coarse + float2(fx, fy);
            int2 q = center + int2(cand);
            float sad =
                abs(p0 - SampleLuma(gCurrTex, q, maxP)) +
                abs(p1 - SampleLuma(gCurrTex, q + int2(-3, -3), maxP)) +
                abs(p2 - SampleLuma(gCurrTex, q + int2( 3, -3), maxP)) +
                abs(p3 - SampleLuma(gCurrTex, q + int2(-3,  3), maxP)) +
                abs(p4 - SampleLuma(gCurrTex, q + int2( 3,  3), maxP));
            if (sad < bestSad)
            {
                bestSad = sad;
                bestMv = cand;
            }
        }
    }

    gFlowOut[dtid.xy] = bestMv;
}
)HLSL";

// Pass 2: Multi Frame Generation + Reflex-2 Frame Warp + Live On-Screen Text HUD
const char* kMfgWarpShader = R"HLSL(
cbuffer MfgWarpCB : register(b0)
{
    uint   gWidth;
    uint   gHeight;
    uint   gFlowW;
    uint   gFlowH;
    float  gAlpha;
    float  gShiftX;
    float  gShiftY;
    float  gTanHalfFovX;
    float  gTanHalfFovY;
    uint   gWarpEnabled;
    uint   gMfgMultiplier;
    uint   gShowIndicator;
    uint   gBaseFps;
    uint   gOutFps;
};

Texture2D<float4>   gPrevTex : register(t0);
Texture2D<float4>   gCurrTex : register(t1);
Texture2D<float2>   gFlowTex : register(t2);
RWTexture2D<float4> gOutTex  : register(u0);

float4 SampleBilinear(Texture2D<float4> tex, float2 pos, float2 dims)
{
    float2 clamped = clamp(pos, float2(0.0, 0.0), dims - float2(1.0, 1.0));
    int2 p0 = int2(floor(clamped));
    int2 p1 = min(p0 + int2(1, 1), int2(dims) - int2(1, 1));
    float2 f = frac(clamped);

    float4 c00 = tex.Load(int3(p0.x, p0.y, 0));
    float4 c10 = tex.Load(int3(p1.x, p0.y, 0));
    float4 c01 = tex.Load(int3(p0.x, p1.y, 0));
    float4 c11 = tex.Load(int3(p1.x, p1.y, 0));
    return lerp(lerp(c00, c10, f.x), lerp(c01, c11, f.x), f.y);
}

float2 SampleFlowBilinear(float2 pos, float2 flowDims)
{
    float2 fp = clamp(pos / 8.0 - 0.5, float2(0.0, 0.0), flowDims - float2(1.0, 1.0));
    int2 p0 = int2(floor(fp));
    int2 p1 = min(p0 + int2(1, 1), int2(flowDims) - int2(1, 1));
    float2 f = frac(fp);

    float2 v00 = gFlowTex.Load(int3(p0.x, p0.y, 0));
    float2 v10 = gFlowTex.Load(int3(p1.x, p0.y, 0));
    float2 v01 = gFlowTex.Load(int3(p0.x, p1.y, 0));
    float2 v11 = gFlowTex.Load(int3(p1.x, p1.y, 0));
    return lerp(lerp(v00, v10, f.x), lerp(v01, v11, f.x), f.y);
}

// Compact 3x5 bitmap font packed into 15 bits (row-major, bit 14 = top-left)
uint GlyphBits(uint c)
{
    if (c == 0)  return 0x7B6F; // 0
    if (c == 1)  return 0x2492; // 1
    if (c == 2)  return 0x73E7; // 2
    if (c == 3)  return 0x73CF; // 3
    if (c == 4)  return 0x5BC9; // 4
    if (c == 5)  return 0x79CF; // 5
    if (c == 6)  return 0x79EF; // 6
    if (c == 7)  return 0x7249; // 7
    if (c == 8)  return 0x7BEF; // 8
    if (c == 9)  return 0x7BCF; // 9
    if (c == 10) return 0x2BED; // A
    if (c == 11) return 0x6BEF; // B
    if (c == 12) return 0x7927; // C
    if (c == 13) return 0x6B6E; // D
    if (c == 14) return 0x79E7; // E
    if (c == 15) return 0x79E4; // F
    if (c == 16) return 0x796F; // G
    if (c == 17) return 0x5BED; // H
    if (c == 18) return 0x7497; // I
    if (c == 19) return 0x4927; // L
    if (c == 20) return 0x5F6D; // M
    if (c == 21) return 0x7B6D; // N
    if (c == 22) return 0x7B6F; // O
    if (c == 23) return 0x7BE4; // P
    if (c == 24) return 0x7BED; // R
    if (c == 25) return 0x79CF; // S
    if (c == 26) return 0x7492; // T
    if (c == 27) return 0x5B6F; // U
    if (c == 28) return 0x5B6A; // V
    if (c == 29) return 0x5B7D; // W
    if (c == 30) return 0x5AAD; // X
    if (c == 31) return 0x0410; // :
    if (c == 32) return 0x01C0; // -
    if (c == 33) return 0x4544; // >
    if (c == 34) return 0x2924; // (
    if (c == 35) return 0x492A; // )
    return 0; // space (99)
}

bool SampleChar(uint ch, uint lx, uint ly)
{
    if (lx >= 3 || ly >= 5 || ch == 99) return false;
    uint bits = GlyphBits(ch);
    uint shift = (4 - ly) * 3 + (2 - lx);
    return ((bits >> shift) & 1u) != 0;
}

uint DigitOrSpace(uint val, uint place)
{
    if (place == 100) return (val >= 100) ? ((val / 100) % 10) : 99;
    if (place == 10)  return (val >= 10)  ? ((val / 10) % 10)  : 99;
    return val % 10;
}

float4 DrawHud(uint2 px, float4 bg)
{
    // HUD box: x in [16..316], y in [16..126]
    if (px.x < 16 || px.x >= 316 || px.y < 16 || px.y >= 126)
        return bg;

    uint hx = px.x - 16;
    uint hy = px.y - 16;

    // 3px warm gold left accent bar
    if (hx < 3)
        return float4(0.79, 0.64, 0.32, 1.0);

    // Dark charcoal translucent background
    float4 col = lerp(bg, float4(0.08, 0.10, 0.14, 1.0), 0.84);

    // Subtle 1px top/bottom/right border
    if (hy == 0 || hy == 109 || hx == 299)
        return float4(0.22, 0.27, 0.36, 1.0);

    // 5 text rows, each 20px tall starting at y=10, 2x pixel scale (each char cell = 8px wide: 6px glyph + 2px gap)
    if (hy >= 10 && hx >= 14)
    {
        uint row = (hy - 10) / 20;
        uint ry = (hy - 10) % 20;
        uint colIdx = (hx - 14) / 8;
        uint rx = (hx - 14) % 8;

        if (ry < 10 && rx < 6)
        {
            uint lx = rx / 2;
            uint ly = ry / 2;
            uint ch = 99;
            float4 textCol = float4(0.95, 0.96, 0.98, 1.0);

            if (row == 0)
            {
                // "OPENWARP  V03" (Gold header)
                textCol = float4(0.90, 0.74, 0.38, 1.0);
                uint line0[14] = {22,23,14,21,29,10,24,23,99,99,28,0,3,99};
                if (colIdx < 14) ch = line0[colIdx];
            }
            else if (row == 1)
            {
                // "FPS: 030 -> 090"
                uint b0 = DigitOrSpace(gBaseFps, 100), b1 = DigitOrSpace(gBaseFps, 10), b2 = DigitOrSpace(gBaseFps, 1);
                uint o0 = DigitOrSpace(gOutFps, 100),  o1 = DigitOrSpace(gOutFps, 10),  o2 = DigitOrSpace(gOutFps, 1);
                uint line1[16] = {15,23,25,31,99,b0,b1,b2,99,32,33,99,o0,o1,o2,99};
                if (colIdx < 16) ch = line1[colIdx];
                if (colIdx >= 12) textCol = float4(0.20, 0.90, 0.55, 1.0);
            }
            else if (row == 2)
            {
                // "MFG: 3X" (left) and "(F7)" (right, colIdx 24..27)
                uint line2a[8] = {20,15,16,31,99,gMfgMultiplier,30,99};
                if (colIdx < 8) { ch = line2a[colIdx]; if (colIdx == 5 || colIdx == 6) textCol = float4(0.95, 0.80, 0.35, 1.0); }
                else if (colIdx >= 23 && colIdx < 27)
                {
                    uint key7[4] = {34,15,7,35};
                    ch = key7[colIdx - 23];
                    textCol = float4(0.65, 0.70, 0.78, 1.0);
                }
            }
            else if (row == 3)
            {
                // "WARP: ON " or "WARP: OFF" + "(F9)"
                uint line3On[10]  = {29,10,24,23,31,99,22,21,99,99};
                uint line3Off[10] = {29,10,24,23,31,99,22,15,15,99};
                if (colIdx < 10)
                {
                    ch = (gWarpEnabled != 0) ? line3On[colIdx] : line3Off[colIdx];
                    if (colIdx >= 6) textCol = (gWarpEnabled != 0) ? float4(0.18, 0.88, 0.48, 1.0) : float4(0.95, 0.65, 0.22, 1.0);
                }
                else if (colIdx >= 23 && colIdx < 27)
                {
                    uint key9[4] = {34,15,9,35};
                    ch = key9[colIdx - 23];
                    textCol = float4(0.65, 0.70, 0.78, 1.0);
                }
            }
            else if (row == 4)
            {
                // "HUD: F10   BASE: F6"
                textCol = float4(0.62, 0.67, 0.75, 1.0);
                uint line4[20] = {17,27,13,31,99,15,1,0,99,99,11,10,25,14,31,99,15,6,99,99};
                if (colIdx < 20) ch = line4[colIdx];
            }

            if (SampleChar(ch, lx, ly))
                return textCol;
        }
    }

    return col;
}

[numthreads(8, 8, 1)]
void MfgWarpCS(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= gWidth || dtid.y >= gHeight)
        return;

    float2 dims = float2(gWidth, gHeight);
    float2 flowDims = float2(gFlowW, gFlowH);
    float2 samplePos = float2(dtid.x, dtid.y);

    bool outOfBounds = false;
    if (gWarpEnabled != 0 && (abs(gShiftX) > 0.05 || abs(gShiftY) > 0.05))
    {
        float2 ndc = (samplePos + 0.5) / dims * 2.0 - 1.0;
        float yawRad = (gShiftX / dims.x) * (2.0 * gTanHalfFovX);
        float pitchRad = (gShiftY / dims.y) * (2.0 * gTanHalfFovY);

        float3 ray = normalize(float3(ndc.x * gTanHalfFovX, ndc.y * gTanHalfFovY, 1.0));
        float cy = cos(yawRad), sy = sin(yawRad);
        float3 r1 = float3(ray.x * cy + ray.z * sy, ray.y, -ray.x * sy + ray.z * cy);
        float cp = cos(pitchRad), sp = sin(pitchRad);
        float3 r2 = float3(r1.x, r1.y * cp - r1.z * sp, r1.y * sp + r1.z * cp);

        float2 srcNdc = float2(r2.x / (r2.z * gTanHalfFovX), r2.y / (r2.z * gTanHalfFovY));
        samplePos = (srcNdc * 0.5 + 0.5) * dims - 0.5;
        outOfBounds = (samplePos.x < 0.0 || samplePos.x >= dims.x - 1.0 ||
                       samplePos.y < 0.0 || samplePos.y >= dims.y - 1.0);
    }

    float4 color;
    if (gAlpha >= 0.999)
    {
        color = SampleBilinear(gCurrTex, samplePos, dims);
    }
    else
    {
        float2 mv = SampleFlowBilinear(samplePos, flowDims);
        float4 cPrev = SampleBilinear(gPrevTex, samplePos - mv * gAlpha, dims);
        float4 cCurr = SampleBilinear(gCurrTex, samplePos + mv * (1.0 - gAlpha), dims);
        color = lerp(cPrev, cCurr, gAlpha);
    }

    if (outOfBounds)
    {
        float2 edgeDist = max(float2(0.0, 0.0), max(-samplePos, samplePos - (dims - 1.0)));
        float fade = saturate(1.0 - max(edgeDist.x, edgeDist.y) / 48.0);
        float4 b1 = SampleBilinear(gCurrTex, samplePos + float2(4.0, 0.0), dims);
        float4 b2 = SampleBilinear(gCurrTex, samplePos - float2(4.0, 0.0), dims);
        color = lerp((b1 + b2) * 0.5, color, fade);
    }

    if (gShowIndicator != 0)
    {
        color = DrawHud(dtid.xy, color);
    }

    gOutTex[dtid.xy] = color;
}
)HLSL";

struct FlowCB {
    UINT width;
    UINT height;
    UINT flow_w;
    UINT flow_h;
};

struct MfgWarpCB {
    UINT width;
    UINT height;
    UINT flow_w;
    UINT flow_h;
    float alpha;
    float shift_x;
    float shift_y;
    float tan_half_fov_x;
    float tan_half_fov_y;
    UINT warp_enabled;
    UINT mfg_multiplier;
    UINT show_indicator;
    UINT base_fps;
    UINT out_fps;
};

DXGI_FORMAT ToTypeless(DXGI_FORMAT fmt) {
    switch (fmt) {
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_R8G8B8A8_UNORM:
            return DXGI_FORMAT_R8G8B8A8_TYPELESS;
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8A8_UNORM:
            return DXGI_FORMAT_B8G8R8A8_TYPELESS;
        case DXGI_FORMAT_R10G10B10A2_UNORM:
            return DXGI_FORMAT_R10G10B10A2_TYPELESS;
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
            return DXGI_FORMAT_R16G16B16A16_TYPELESS;
        default:
            return fmt;
    }
}

DXGI_FORMAT ToViewCompatible(DXGI_FORMAT fmt) {
    switch (fmt) {
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
            return DXGI_FORMAT_R8G8B8A8_UNORM;
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:
            return DXGI_FORMAT_B8G8R8A8_UNORM;
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:
            return DXGI_FORMAT_R10G10B10A2_UNORM;
        case DXGI_FORMAT_R16G16B16A16_TYPELESS:
            return DXGI_FORMAT_R16G16B16A16_FLOAT;
        default:
            return fmt;
    }
}

D3D12_RESOURCE_BARRIER Barrier(ID3D12Resource* res, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = res;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = before;
    b.Transition.StateAfter = after;
    return b;
}

}  // namespace

WarpPipeline::~WarpPipeline() {
    Shutdown();
}

bool WarpPipeline::Initialize(ID3D12Device* device, ID3D12CommandQueue* queue) {
    if (initialized_) return true;
    if (!device || !queue) return false;

    device_ = device;
    queue_ = queue;

    Microsoft::WRL::ComPtr<ID3DBlob> flow_blob, mfg_blob, err_blob;
    HRESULT hr = D3DCompile(kFlowShader, strlen(kFlowShader), "flow.hlsl", nullptr, nullptr,
                            "FlowCS", "cs_5_1", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &flow_blob, &err_blob);
    if (FAILED(hr)) {
        std::string err = err_blob ? std::string(static_cast<const char*>(err_blob->GetBufferPointer()), err_blob->GetBufferSize()) : "unknown";
        Logger::Error("FlowCS compile failed: " + err);
        return false;
    }

    hr = D3DCompile(kMfgWarpShader, strlen(kMfgWarpShader), "mfg_warp.hlsl", nullptr, nullptr,
                    "MfgWarpCS", "cs_5_1", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &mfg_blob, &err_blob);
    if (FAILED(hr)) {
        std::string err = err_blob ? std::string(static_cast<const char*>(err_blob->GetBufferPointer()), err_blob->GetBufferSize()) : "unknown";
        Logger::Error("MfgWarpCS compile failed: " + err);
        return false;
    }

    {
        D3D12_DESCRIPTOR_RANGE r_srv{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 0, 0, 0};
        D3D12_DESCRIPTOR_RANGE r_uav{D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, 0};

        D3D12_ROOT_PARAMETER params[3]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[0].Constants = {0, 0, sizeof(FlowCB) / 4};
        params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[1].DescriptorTable = {1, &r_srv};
        params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[2].DescriptorTable = {1, &r_uav};
        params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        D3D12_ROOT_SIGNATURE_DESC desc{3, params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
        Microsoft::WRL::ComPtr<ID3DBlob> sig;
        if (FAILED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &err_blob))) return false;
        if (FAILED(device_->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&flow_root_sig_)))) return false;

        D3D12_COMPUTE_PIPELINE_STATE_DESC pso_desc{};
        pso_desc.pRootSignature = flow_root_sig_.Get();
        pso_desc.CS = {flow_blob->GetBufferPointer(), flow_blob->GetBufferSize()};
        if (FAILED(device_->CreateComputePipelineState(&pso_desc, IID_PPV_ARGS(&flow_pso_)))) return false;
    }

    {
        D3D12_DESCRIPTOR_RANGE r_srv{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 3, 0, 0, 0};
        D3D12_DESCRIPTOR_RANGE r_uav{D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, 0};

        D3D12_ROOT_PARAMETER params[3]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[0].Constants = {0, 0, sizeof(MfgWarpCB) / 4};
        params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[1].DescriptorTable = {1, &r_srv};
        params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[2].DescriptorTable = {1, &r_uav};
        params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        D3D12_ROOT_SIGNATURE_DESC desc{3, params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
        Microsoft::WRL::ComPtr<ID3DBlob> sig;
        if (FAILED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &err_blob))) return false;
        if (FAILED(device_->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&mfg_root_sig_)))) return false;

        D3D12_COMPUTE_PIPELINE_STATE_DESC pso_desc{};
        pso_desc.pRootSignature = mfg_root_sig_.Get();
        pso_desc.CS = {mfg_blob->GetBufferPointer(), mfg_blob->GetBufferSize()};
        if (FAILED(device_->CreateComputePipelineState(&pso_desc, IID_PPV_ARGS(&mfg_pso_)))) return false;
    }

    if (FAILED(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&cmd_alloc_)))) return false;
    if (FAILED(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, cmd_alloc_.Get(), flow_pso_.Get(), IID_PPV_ARGS(&cmd_list_)))) return false;
    cmd_list_->Close();

    D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
    heap_desc.NumDescriptors = 5;
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(device_->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&srv_uav_heap_)))) return false;

    if (FAILED(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)))) return false;
    fence_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    initialized_ = true;
    Logger::Info("OpenWarp v0.3 Pipeline initialized (Optical Flow + MFG + Frame Warp + Live HUD).");
    return true;
}

bool WarpPipeline::EnsureResources(ID3D12Resource* backbuffer) {
    D3D12_RESOURCE_DESC bb = backbuffer->GetDesc();
    UINT w = static_cast<UINT>(bb.Width);
    UINT h = bb.Height;
    DXGI_FORMAT fmt = bb.Format;

    if (prev_tex_ && curr_tex_ && flow_tex_ && out_uav_ && width_ == w && height_ == h && format_ == fmt) {
        return true;
    }

    WaitForGpu();
    prev_tex_.Reset();
    curr_tex_.Reset();
    flow_tex_.Reset();
    out_uav_.Reset();
    has_prev_frame_ = false;

    DXGI_FORMAT res_fmt = ToTypeless(fmt);
    DXGI_FORMAT view_fmt = ToViewCompatible(fmt);
    D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};

    D3D12_RESOURCE_DESC tex_desc = bb;
    tex_desc.Format = res_fmt;
    tex_desc.MipLevels = 1;
    tex_desc.Flags = D3D12_RESOURCE_FLAG_NONE;

    if (FAILED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &tex_desc,
                                                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(&prev_tex_)))) return false;
    if (FAILED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &tex_desc,
                                                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(&curr_tex_)))) return false;

    D3D12_RESOURCE_DESC out_desc = tex_desc;
    out_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    if (FAILED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &out_desc,
                                                D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&out_uav_)))) return false;

    flow_w_ = std::max(1u, (w + 7) / 8);
    flow_h_ = std::max(1u, (h + 7) / 8);
    D3D12_RESOURCE_DESC flow_desc{};
    flow_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    flow_desc.Width = flow_w_;
    flow_desc.Height = flow_h_;
    flow_desc.DepthOrArraySize = 1;
    flow_desc.MipLevels = 1;
    flow_desc.Format = DXGI_FORMAT_R16G16_FLOAT;
    flow_desc.SampleDesc.Count = 1;
    flow_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    if (FAILED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &flow_desc,
                                                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(&flow_tex_)))) return false;

    UINT inc = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    D3D12_CPU_DESCRIPTOR_HANDLE cpu = srv_uav_heap_->GetCPUDescriptorHandleForHeapStart();

    D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Format = view_fmt;
    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Texture2D.MipLevels = 1;

    device_->CreateShaderResourceView(prev_tex_.Get(), &srv, cpu);
    cpu.ptr += inc;
    device_->CreateShaderResourceView(curr_tex_.Get(), &srv, cpu);
    cpu.ptr += inc;
    D3D12_SHADER_RESOURCE_VIEW_DESC flow_srv = srv;
    flow_srv.Format = DXGI_FORMAT_R16G16_FLOAT;
    device_->CreateShaderResourceView(flow_tex_.Get(), &flow_srv, cpu);
    cpu.ptr += inc;
    D3D12_UNORDERED_ACCESS_VIEW_DESC flow_uav{};
    flow_uav.Format = DXGI_FORMAT_R16G16_FLOAT;
    flow_uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    device_->CreateUnorderedAccessView(flow_tex_.Get(), nullptr, &flow_uav, cpu);
    cpu.ptr += inc;
    D3D12_UNORDERED_ACCESS_VIEW_DESC out_uav_desc{};
    out_uav_desc.Format = view_fmt;
    out_uav_desc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    device_->CreateUnorderedAccessView(out_uav_.Get(), nullptr, &out_uav_desc, cpu);

    width_ = w;
    height_ = h;
    format_ = fmt;
    return true;
}

bool WarpPipeline::CaptureAndEstimateMotion(ID3D12Resource* backbuffer) {
    if (!initialized_ || !backbuffer) return false;
    if (!EnsureResources(backbuffer)) return false;

    if (FAILED(cmd_alloc_->Reset())) return false;
    if (FAILED(cmd_list_->Reset(cmd_alloc_.Get(), flow_pso_.Get()))) return false;

    D3D12_RESOURCE_BARRIER pre[2] = {
        Barrier(backbuffer, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE),
        Barrier(curr_tex_.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST),
    };
    cmd_list_->ResourceBarrier(2, pre);
    cmd_list_->CopyResource(curr_tex_.Get(), backbuffer);

    D3D12_RESOURCE_BARRIER post_copy[2] = {
        Barrier(backbuffer, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT),
        Barrier(curr_tex_.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
    };
    cmd_list_->ResourceBarrier(2, post_copy);

    if (has_prev_frame_) {
        auto b_flow_uav = Barrier(flow_tex_.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                  D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        cmd_list_->ResourceBarrier(1, &b_flow_uav);

        UINT inc = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        D3D12_GPU_DESCRIPTOR_HANDLE gpu = srv_uav_heap_->GetGPUDescriptorHandleForHeapStart();
        D3D12_GPU_DESCRIPTOR_HANDLE gpu_flow_uav = gpu;
        gpu_flow_uav.ptr += 3 * inc;

        ID3D12DescriptorHeap* heaps[] = {srv_uav_heap_.Get()};
        cmd_list_->SetDescriptorHeaps(1, heaps);
        cmd_list_->SetComputeRootSignature(flow_root_sig_.Get());
        FlowCB fcb{width_, height_, flow_w_, flow_h_};
        cmd_list_->SetComputeRoot32BitConstants(0, sizeof(FlowCB) / 4, &fcb, 0);
        cmd_list_->SetComputeRootDescriptorTable(1, gpu);
        cmd_list_->SetComputeRootDescriptorTable(2, gpu_flow_uav);
        cmd_list_->Dispatch((flow_w_ + 7) / 8, (flow_h_ + 7) / 8, 1);

        auto b_flow_srv = Barrier(flow_tex_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                  D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        cmd_list_->ResourceBarrier(1, &b_flow_srv);
    }

    if (FAILED(cmd_list_->Close())) return false;
    ID3D12CommandList* lists[] = {cmd_list_.Get()};
    queue_->ExecuteCommandLists(1, lists);
    WaitForGpu();
    return has_prev_frame_;
}

bool WarpPipeline::RenderOutputFrame(ID3D12Resource* target_backbuffer,
                                     float alpha,
                                     float shift_x,
                                     float shift_y,
                                     UINT base_fps,
                                     UINT out_fps,
                                     const WarpConfig& cfg) {
    if (!initialized_ || !target_backbuffer) return false;

    if (FAILED(cmd_alloc_->Reset())) return false;
    if (FAILED(cmd_list_->Reset(cmd_alloc_.Get(), mfg_pso_.Get()))) return false;

    UINT inc = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    D3D12_GPU_DESCRIPTOR_HANDLE gpu_srv = srv_uav_heap_->GetGPUDescriptorHandleForHeapStart();
    D3D12_GPU_DESCRIPTOR_HANDLE gpu_out_uav = gpu_srv;
    gpu_out_uav.ptr += 4 * inc;

    float fov_x_rad = cfg.fov_degrees * (kPi / 180.0f);
    float tan_half_x = std::tan(fov_x_rad * 0.5f);
    float aspect = static_cast<float>(width_) / static_cast<float>(height_ > 0 ? height_ : 1);
    float tan_half_y = tan_half_x / aspect;

    MfgWarpCB cb{};
    cb.width = width_;
    cb.height = height_;
    cb.flow_w = flow_w_;
    cb.flow_h = flow_h_;
    cb.alpha = alpha;
    cb.shift_x = shift_x;
    cb.shift_y = shift_y;
    cb.tan_half_fov_x = tan_half_x;
    cb.tan_half_fov_y = tan_half_y;
    cb.warp_enabled = cfg.enabled ? 1u : 0u;
    cb.mfg_multiplier = static_cast<UINT>(cfg.mfg_multiplier);
    cb.show_indicator = cfg.status_indicator ? 1u : 0u;
    cb.base_fps = base_fps;
    cb.out_fps = out_fps;

    ID3D12DescriptorHeap* heaps[] = {srv_uav_heap_.Get()};
    cmd_list_->SetDescriptorHeaps(1, heaps);
    cmd_list_->SetComputeRootSignature(mfg_root_sig_.Get());
    cmd_list_->SetComputeRoot32BitConstants(0, sizeof(MfgWarpCB) / 4, &cb, 0);
    cmd_list_->SetComputeRootDescriptorTable(1, gpu_srv);
    cmd_list_->SetComputeRootDescriptorTable(2, gpu_out_uav);
    cmd_list_->Dispatch((width_ + 7) / 8, (height_ + 7) / 8, 1);

    D3D12_RESOURCE_BARRIER copy_barriers[2] = {
        Barrier(out_uav_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE),
        Barrier(target_backbuffer, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST),
    };
    cmd_list_->ResourceBarrier(2, copy_barriers);
    cmd_list_->CopyResource(target_backbuffer, out_uav_.Get());

    D3D12_RESOURCE_BARRIER restore[2] = {
        Barrier(target_backbuffer, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT),
        Barrier(out_uav_.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
    };
    cmd_list_->ResourceBarrier(2, restore);

    if (FAILED(cmd_list_->Close())) return false;
    ID3D12CommandList* lists[] = {cmd_list_.Get()};
    queue_->ExecuteCommandLists(1, lists);
    WaitForGpu();
    return true;
}

void WarpPipeline::CommitFrameHistory() {
    if (!initialized_ || !prev_tex_ || !curr_tex_) return;
    if (FAILED(cmd_alloc_->Reset())) return;
    if (FAILED(cmd_list_->Reset(cmd_alloc_.Get(), nullptr))) return;

    D3D12_RESOURCE_BARRIER pre[2] = {
        Barrier(curr_tex_.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE),
        Barrier(prev_tex_.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST),
    };
    cmd_list_->ResourceBarrier(2, pre);
    cmd_list_->CopyResource(prev_tex_.Get(), curr_tex_.Get());

    D3D12_RESOURCE_BARRIER post[2] = {
        Barrier(curr_tex_.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
        Barrier(prev_tex_.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
    };
    cmd_list_->ResourceBarrier(2, post);

    if (FAILED(cmd_list_->Close())) return;
    ID3D12CommandList* lists[] = {cmd_list_.Get()};
    queue_->ExecuteCommandLists(1, lists);
    WaitForGpu();
    has_prev_frame_ = true;
}

void WarpPipeline::WaitForGpu() {
    if (!queue_ || !fence_ || !fence_event_) return;
    fence_value_++;
    if (SUCCEEDED(queue_->Signal(fence_.Get(), fence_value_))) {
        if (fence_->GetCompletedValue() < fence_value_) {
            fence_->SetEventOnCompletion(fence_value_, fence_event_);
            WaitForSingleObject(fence_event_, 2000);
        }
    }
}

void WarpPipeline::Shutdown() {
    WaitForGpu();
    if (fence_event_) {
        CloseHandle(fence_event_);
        fence_event_ = nullptr;
    }
    out_uav_.Reset();
    flow_tex_.Reset();
    curr_tex_.Reset();
    prev_tex_.Reset();
    srv_uav_heap_.Reset();
    cmd_list_.Reset();
    cmd_alloc_.Reset();
    mfg_pso_.Reset();
    mfg_root_sig_.Reset();
    flow_pso_.Reset();
    flow_root_sig_.Reset();
    fence_.Reset();
    queue_.Reset();
    device_.Reset();
    initialized_ = false;
    has_prev_frame_ = false;
}

}  // namespace openwarp
