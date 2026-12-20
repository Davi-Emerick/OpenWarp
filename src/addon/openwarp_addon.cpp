// OpenWarp v1.1 — GPU-Agnostic DX12 Frame Warp + Multi Frame Gen ReShade Add-on
// Works on RTX 20 / 30 / 40 / 50 & AMD GPUs.
// Credits: Inspired by chasmlol/reflex2-framewarp-reshade (MIT) & reflex2-warp-lab.
// Built with ReShade 6.8.0 Add-on API (BSD-3) and Dear ImGui 1.92.5 (MIT).

#define IMGUI_DISABLE_INCLUDE_IMCONFIG_H
#define ImTextureID ImU64
#include <imgui.h>
#include <reshade.hpp>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <string>

#include "../input/raw_mouse.h"

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "d3dcompiler.lib")

namespace {

constexpr float kPi = 3.14159265359f;

struct AddonSettings {
    // Frame Warp
    bool enabled = true;
    float draw_ahead = 0.70f;
    float fov_degrees = 90.0f;
    float sensitivity_x = 0.85f;
    float sensitivity_y = 0.85f;
    float max_warp_px = 96.0f;
    bool invert_y = false;
    bool edge_blur = true;

    // Multi Frame Generation (GPU Optical Flow, RTX 20/30/40/50 & AMD)
    bool fg_enabled = false;
    int fg_multiplier = 2;           // 2 = 2x, 3 = 3x, 4 = 4x

    // Debug / Warp Inspector
    float zoom_out = 1.00f;          // 0.50 .. 1.00
    bool freeze_frame = false;
    bool highlight_oob = false;

    // In-Game OSD Overlay (visible without pressing Home when checked!)
    bool show_osd = true;
    bool show_frametime_graph = true;
};

AddonSettings g_cfg;
openwarp::RawMouseTracker g_mouse;
std::atomic<bool> g_overlay_open{false};
std::atomic<bool> g_in_generated_present{false};

struct Telemetry {
    static constexpr int kHistory = 140;
    std::array<float, kHistory> frametimes_ms{};
    int cursor = 0;
    float current_ms = 16.6f;
    float base_fps = 60.0f;
    float shown_fps = 60.0f;
    float max_spike_ms = 16.6f;
    float last_shift_x = 0.0f;
    float last_shift_y = 0.0f;
    std::chrono::steady_clock::time_point last_present = std::chrono::steady_clock::now();
    bool initialized = false;
};

Telemetry g_stats;

// Pass 1: Fast 1/8-res GPU Optical Flow Compute Shader (used only when Frame Gen is ON)
const char* kFlowCS = R"HLSL(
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

    for (int dy = -16; dy <= 16; dy += 8)
    {
        for (int dx = -16; dx <= 16; dx += 8)
        {
            int2 q = center + int2(dx, dy);
            float sad =
                abs(p0 - SampleLuma(gCurrTex, q, maxP)) +
                abs(p1 - SampleLuma(gCurrTex, q + int2(-3, -3), maxP)) +
                abs(p2 - SampleLuma(gCurrTex, q + int2( 3, -3), maxP)) +
                abs(p3 - SampleLuma(gCurrTex, q + int2(-3,  3), maxP)) +
                abs(p4 - SampleLuma(gCurrTex, q + int2( 3,  3), maxP));
            sad += (abs(dx) + abs(dy)) * 0.0005;
            if (sad < bestSad) { bestSad = sad; bestMv = float2(dx, dy); }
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
            if (sad < bestSad) { bestSad = sad; bestMv = cand; }
        }
    }

    gFlowOut[dtid.xy] = bestMv;
}
)HLSL";

// Pass 2: Perspective Frame Warp + Motion-Compensated Frame Gen + Zoom-Out Inspector
const char* kOpenWarpCS = R"HLSL(
cbuffer OpenWarpCB : register(b0)
{
    uint   gWidth;
    uint   gHeight;
    uint   gFlowW;
    uint   gFlowH;
    float  gAlpha;         // 1.0 = real frame, (0,1) = generated intermediate frame
    float  gShiftX;
    float  gShiftY;
    float  gTanHalfFovX;
    float  gTanHalfFovY;
    float  gZoomScale;
    uint   gFlags;         // bit0: warp_enabled, bit1: edge_blur, bit2: highlight_oob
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

float2 SampleFlow(float2 pos, float2 flowDims)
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

[numthreads(8, 8, 1)]
void CSMain(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= gWidth || dtid.y >= gHeight)
        return;

    float2 dims = float2(gWidth, gHeight);
    float2 flowDims = float2(gFlowW, gFlowH);
    float2 pixelPos = float2(dtid.x, dtid.y);
    bool warpOn = (gFlags & 1u) != 0;
    bool edgeBlur = (gFlags & 2u) != 0;
    bool highlightOob = (gFlags & 4u) != 0;

    float2 ndc = (pixelPos + 0.5) / dims * 2.0 - 1.0;
    float2 zoomedNdc = ndc / max(gZoomScale, 0.35);

    if (gZoomScale < 0.995)
    {
        float2 edge = abs(zoomedNdc);
        if ((edge.x > 1.0 && edge.x < 1.008 && edge.y <= 1.008) ||
            (edge.y > 1.0 && edge.y < 1.008 && edge.x <= 1.008))
        {
            gOutTex[dtid.xy] = float4(0.82, 0.65, 0.30, 1.0);
            return;
        }
        if (edge.x > 1.008 || edge.y > 1.008)
        {
            gOutTex[dtid.xy] = float4(0.05, 0.06, 0.09, 1.0);
            return;
        }
    }

    float2 srcPos;
    if (!warpOn || (abs(gShiftX) < 0.05 && abs(gShiftY) < 0.05))
    {
        srcPos = (zoomedNdc * 0.5 + 0.5) * dims - 0.5;
    }
    else
    {
        float yawRad = (gShiftX / dims.x) * (2.0 * gTanHalfFovX);
        float pitchRad = (gShiftY / dims.y) * (2.0 * gTanHalfFovY);

        float3 ray = normalize(float3(zoomedNdc.x * gTanHalfFovX, zoomedNdc.y * gTanHalfFovY, 1.0));
        float cy = cos(yawRad), sy = sin(yawRad);
        float3 r1 = float3(ray.x * cy + ray.z * sy, ray.y, -ray.x * sy + ray.z * cy);
        float cp = cos(pitchRad), sp = sin(pitchRad);
        float3 r2 = float3(r1.x, r1.y * cp - r1.z * sp, r1.y * sp + r1.z * cp);

        float2 srcNdc = float2(r2.x / (r2.z * gTanHalfFovX), r2.y / (r2.z * gTanHalfFovY));
        srcPos = (srcNdc * 0.5 + 0.5) * dims - 0.5;
    }

    bool outOfBounds = (srcPos.x < 0.0 || srcPos.x >= dims.x - 1.0 ||
                        srcPos.y < 0.0 || srcPos.y >= dims.y - 1.0);

    float4 color;
    if (gAlpha >= 0.999)
    {
        color = SampleBilinear(gCurrTex, srcPos, dims);
    }
    else
    {
        float2 mv = SampleFlow(srcPos, flowDims);
        float4 cPrev = SampleBilinear(gPrevTex, srcPos - mv * gAlpha, dims);
        float4 cCurr = SampleBilinear(gCurrTex, srcPos + mv * (1.0 - gAlpha), dims);
        color = lerp(cPrev, cCurr, gAlpha);
    }

    if (outOfBounds)
    {
        if (highlightOob)
        {
            color = lerp(color, float4(0.95, 0.15, 0.55, 1.0), 0.72);
        }
        else if (edgeBlur)
        {
            float2 edgeDist = max(float2(0.0, 0.0), max(-srcPos, srcPos - (dims - 1.0)));
            float fade = saturate(1.0 - max(edgeDist.x, edgeDist.y) / 48.0);
            float4 b1 = SampleBilinear(gCurrTex, srcPos + float2(6.0, 0.0), dims);
            float4 b2 = SampleBilinear(gCurrTex, srcPos - float2(6.0, 0.0), dims);
            float4 b3 = SampleBilinear(gCurrTex, srcPos + float2(0.0, 6.0), dims);
            float4 b4 = SampleBilinear(gCurrTex, srcPos - float2(0.0, 6.0), dims);
            color = lerp((b1 + b2 + b3 + b4) * 0.25, color, fade);
        }
        else if (gZoomScale < 0.995)
        {
            color = float4(0.0, 0.0, 0.0, 1.0);
        }
    }

    gOutTex[dtid.xy] = color;
}
)HLSL";

struct FlowCB { UINT width, height, flow_w, flow_h; };
struct OpenWarpCB {
    UINT width, height, flow_w, flow_h;
    float alpha, shift_x, shift_y, tan_half_fov_x, tan_half_fov_y, zoom_scale;
    UINT flags;
};

DXGI_FORMAT ToTypeless(DXGI_FORMAT fmt) {
    switch (fmt) {
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_R8G8B8A8_UNORM: return DXGI_FORMAT_R8G8B8A8_TYPELESS;
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8A8_UNORM: return DXGI_FORMAT_B8G8R8A8_TYPELESS;
        case DXGI_FORMAT_R10G10B10A2_UNORM: return DXGI_FORMAT_R10G10B10A2_TYPELESS;
        case DXGI_FORMAT_R16G16B16A16_FLOAT: return DXGI_FORMAT_R16G16B16A16_TYPELESS;
        default: return fmt;
    }
}

DXGI_FORMAT ToViewCompatible(DXGI_FORMAT fmt) {
    switch (fmt) {
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_R8G8B8A8_TYPELESS: return DXGI_FORMAT_R8G8B8A8_UNORM;
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8A8_TYPELESS: return DXGI_FORMAT_B8G8R8A8_UNORM;
        case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UNORM;
        case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
        default: return fmt;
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

struct D3D12AddonState {
    static constexpr UINT kRingSize = 6;  // Plenty for 4x MFG without stalling
    Microsoft::WRL::ComPtr<ID3D12RootSignature> flow_rs, warp_rs;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> flow_pso, warp_pso;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> heap;
    Microsoft::WRL::ComPtr<ID3D12Resource> prev_tex, curr_tex, flow_tex, dst_uav;
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocs[kRingSize];
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> cmd_list;
    Microsoft::WRL::ComPtr<ID3D12Fence> fence;
    HANDLE fence_event = nullptr;
    UINT64 fence_vals[kRingSize]{};
    UINT64 next_fence = 1;
    UINT ring_idx = 0;

    UINT width = 0, height = 0, flow_w = 0, flow_h = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    bool has_prev = false;
    bool has_frozen = false;
    float frozen_accum_x = 0.0f, frozen_accum_y = 0.0f;
    bool ready = false;

    bool InitPipeline(ID3D12Device* dev) {
        if (ready) return true;
        Microsoft::WRL::ComPtr<ID3DBlob> flow_cs, warp_cs, err, sig;
        if (FAILED(D3DCompile(kFlowCS, strlen(kFlowCS), "flow.hlsl", nullptr, nullptr,
                              "FlowCS", "cs_5_1", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &flow_cs, &err))) return false;
        if (FAILED(D3DCompile(kOpenWarpCS, strlen(kOpenWarpCS), "openwarp.hlsl", nullptr, nullptr,
                              "CSMain", "cs_5_1", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &warp_cs, &err))) return false;

        // Flow RS: b0 (4), t0-t1, u0
        {
            D3D12_DESCRIPTOR_RANGE r_srv{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 0, 0, 0};
            D3D12_DESCRIPTOR_RANGE r_uav{D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, 0};
            D3D12_ROOT_PARAMETER p[3]{};
            p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; p[0].Constants = {0, 0, sizeof(FlowCB) / 4};
            p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p[1].DescriptorTable = {1, &r_srv};
            p[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p[2].DescriptorTable = {1, &r_uav};
            D3D12_ROOT_SIGNATURE_DESC d{3, p, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
            if (FAILED(D3D12SerializeRootSignature(&d, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &err))) return false;
            if (FAILED(dev->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&flow_rs)))) return false;
            D3D12_COMPUTE_PIPELINE_STATE_DESC pd{}; pd.pRootSignature = flow_rs.Get();
            pd.CS = {flow_cs->GetBufferPointer(), flow_cs->GetBufferSize()};
            if (FAILED(dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&flow_pso)))) return false;
        }

        // Warp + MFG RS: b0 (11), t0-t2, u0
        {
            D3D12_DESCRIPTOR_RANGE r_srv{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 3, 0, 0, 0};
            D3D12_DESCRIPTOR_RANGE r_uav{D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, 0};
            D3D12_ROOT_PARAMETER p[3]{};
            p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; p[0].Constants = {0, 0, sizeof(OpenWarpCB) / 4};
            p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p[1].DescriptorTable = {1, &r_srv};
            p[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p[2].DescriptorTable = {1, &r_uav};
            D3D12_ROOT_SIGNATURE_DESC d{3, p, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
            if (FAILED(D3D12SerializeRootSignature(&d, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &err))) return false;
            if (FAILED(dev->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&warp_rs)))) return false;
            D3D12_COMPUTE_PIPELINE_STATE_DESC pd{}; pd.pRootSignature = warp_rs.Get();
            pd.CS = {warp_cs->GetBufferPointer(), warp_cs->GetBufferSize()};
            if (FAILED(dev->CreateComputePipelineState(&pd, IID_PPV_ARGS(&warp_pso)))) return false;
        }

        D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 5, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
        if (FAILED(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap)))) return false;

        for (UINT i = 0; i < kRingSize; ++i) {
            if (FAILED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocs[i])))) return false;
            fence_vals[i] = 0;
        }
        if (FAILED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocs[0].Get(), warp_pso.Get(), IID_PPV_ARGS(&cmd_list)))) return false;
        cmd_list->Close();

        if (FAILED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) return false;
        fence_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        ready = true;
        return true;
    }

    bool EnsureTextures(ID3D12Device* dev, ID3D12Resource* bb) {
        D3D12_RESOURCE_DESC d = bb->GetDesc();
        UINT w = static_cast<UINT>(d.Width);
        UINT h = d.Height;
        if (prev_tex && curr_tex && flow_tex && dst_uav && width == w && height == h && format == d.Format) return true;

        prev_tex.Reset(); curr_tex.Reset(); flow_tex.Reset(); dst_uav.Reset();
        has_prev = false; has_frozen = false;

        DXGI_FORMAT res_fmt = ToTypeless(d.Format);
        DXGI_FORMAT view_fmt = ToViewCompatible(d.Format);
        D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};

        D3D12_RESOURCE_DESC sd = d;
        sd.Format = res_fmt; sd.MipLevels = 1; sd.Flags = D3D12_RESOURCE_FLAG_NONE;
        if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &sd,
                                                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(&prev_tex)))) return false;
        if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &sd,
                                                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(&curr_tex)))) return false;

        D3D12_RESOURCE_DESC ud = sd; ud.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &ud,
                                                D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&dst_uav)))) return false;

        flow_w = std::max(1u, (w + 7) / 8);
        flow_h = std::max(1u, (h + 7) / 8);
        D3D12_RESOURCE_DESC fd{};
        fd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        fd.Width = flow_w; fd.Height = flow_h; fd.DepthOrArraySize = 1; fd.MipLevels = 1;
        fd.Format = DXGI_FORMAT_R16G16_FLOAT; fd.SampleDesc.Count = 1;
        fd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &fd,
                                                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(&flow_tex)))) return false;

        UINT inc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap->GetCPUDescriptorHandleForHeapStart();

        D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = view_fmt; srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; srv.Texture2D.MipLevels = 1;
        dev->CreateShaderResourceView(prev_tex.Get(), &srv, cpu); cpu.ptr += inc;
        dev->CreateShaderResourceView(curr_tex.Get(), &srv, cpu); cpu.ptr += inc;

        D3D12_SHADER_RESOURCE_VIEW_DESC fsrv = srv; fsrv.Format = DXGI_FORMAT_R16G16_FLOAT;
        dev->CreateShaderResourceView(flow_tex.Get(), &fsrv, cpu); cpu.ptr += inc;

        D3D12_UNORDERED_ACCESS_VIEW_DESC fuav{}; fuav.Format = DXGI_FORMAT_R16G16_FLOAT; fuav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        dev->CreateUnorderedAccessView(flow_tex.Get(), nullptr, &fuav, cpu); cpu.ptr += inc;

        D3D12_UNORDERED_ACCESS_VIEW_DESC ouav{}; ouav.Format = view_fmt; ouav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        dev->CreateUnorderedAccessView(dst_uav.Get(), nullptr, &ouav, cpu);

        width = w; height = h; format = d.Format;
        return true;
    }

    ID3D12GraphicsCommandList* BeginCmd(UINT& out_slot, ID3D12PipelineState* initial_pso) {
        out_slot = ring_idx;
        ring_idx = (ring_idx + 1) % kRingSize;
        if (fence_vals[out_slot] != 0 && fence->GetCompletedValue() < fence_vals[out_slot]) {
            fence->SetEventOnCompletion(fence_vals[out_slot], fence_event);
            WaitForSingleObject(fence_event, 500);
        }
        if (FAILED(allocs[out_slot]->Reset())) return nullptr;
        if (FAILED(cmd_list->Reset(allocs[out_slot].Get(), initial_pso))) return nullptr;
        return cmd_list.Get();
    }

    void SubmitCmd(ID3D12CommandQueue* q, UINT slot) {
        if (SUCCEEDED(cmd_list->Close())) {
            ID3D12CommandList* lists[] = {cmd_list.Get()};
            q->ExecuteCommandLists(1, lists);
            UINT64 fv = next_fence++;
            q->Signal(fence.Get(), fv);
            fence_vals[slot] = fv;
        }
    }

    void Reset() {
        if (fence_event) { CloseHandle(fence_event); fence_event = nullptr; }
        fence.Reset(); cmd_list.Reset();
        for (UINT i = 0; i < kRingSize; ++i) { allocs[i].Reset(); fence_vals[i] = 0; }
        dst_uav.Reset(); flow_tex.Reset(); curr_tex.Reset(); prev_tex.Reset();
        heap.Reset(); warp_pso.Reset(); warp_rs.Reset(); flow_pso.Reset(); flow_rs.Reset();
        width = 0; height = 0; ready = false; has_prev = false; has_frozen = false;
    }
};

D3D12AddonState g_d3d;

bool OnOpenOverlay(reshade::api::effect_runtime*, bool open, reshade::api::input_source) {
    g_overlay_open.store(open, std::memory_order_relaxed);
    return false;
}

void LoadAddonConfig(reshade::api::effect_runtime* rt) {
    reshade::get_config_value(rt, "OpenWarp", "Enabled", g_cfg.enabled);
    reshade::get_config_value(rt, "OpenWarp", "DrawAhead", g_cfg.draw_ahead);
    reshade::get_config_value(rt, "OpenWarp", "FovDegrees", g_cfg.fov_degrees);
    reshade::get_config_value(rt, "OpenWarp", "SensitivityX", g_cfg.sensitivity_x);
    reshade::get_config_value(rt, "OpenWarp", "SensitivityY", g_cfg.sensitivity_y);
    reshade::get_config_value(rt, "OpenWarp", "MaxWarpPx", g_cfg.max_warp_px);
    reshade::get_config_value(rt, "OpenWarp", "InvertY", g_cfg.invert_y);
    reshade::get_config_value(rt, "OpenWarp", "EdgeBlur", g_cfg.edge_blur);
    reshade::get_config_value(rt, "OpenWarp", "FgEnabled", g_cfg.fg_enabled);
    reshade::get_config_value(rt, "OpenWarp", "FgMultiplier", g_cfg.fg_multiplier);
    reshade::get_config_value(rt, "OpenWarp", "ShowOsd", g_cfg.show_osd);
    reshade::get_config_value(rt, "OpenWarp", "ShowFrametimeGraph", g_cfg.show_frametime_graph);
    g_cfg.fg_multiplier = std::clamp(g_cfg.fg_multiplier, 2, 4);
}

void SaveAddonConfig(reshade::api::effect_runtime* rt) {
    reshade::set_config_value(rt, "OpenWarp", "Enabled", g_cfg.enabled);
    reshade::set_config_value(rt, "OpenWarp", "DrawAhead", g_cfg.draw_ahead);
    reshade::set_config_value(rt, "OpenWarp", "FovDegrees", g_cfg.fov_degrees);
    reshade::set_config_value(rt, "OpenWarp", "SensitivityX", g_cfg.sensitivity_x);
    reshade::set_config_value(rt, "OpenWarp", "SensitivityY", g_cfg.sensitivity_y);
    reshade::set_config_value(rt, "OpenWarp", "MaxWarpPx", g_cfg.max_warp_px);
    reshade::set_config_value(rt, "OpenWarp", "InvertY", g_cfg.invert_y);
    reshade::set_config_value(rt, "OpenWarp", "EdgeBlur", g_cfg.edge_blur);
    reshade::set_config_value(rt, "OpenWarp", "FgEnabled", g_cfg.fg_enabled);
    reshade::set_config_value(rt, "OpenWarp", "FgMultiplier", g_cfg.fg_multiplier);
    reshade::set_config_value(rt, "OpenWarp", "ShowOsd", g_cfg.show_osd);
    reshade::set_config_value(rt, "OpenWarp", "ShowFrametimeGraph", g_cfg.show_frametime_graph);
}

void PollHotkeys() {
    static bool prev_f10 = false, prev_pgup = false, prev_pgdn = false;
    bool f10 = (GetAsyncKeyState(VK_F10) & 0x8000) != 0;
    bool pgup = (GetAsyncKeyState(VK_PRIOR) & 0x8000) != 0;
    bool pgdn = (GetAsyncKeyState(VK_NEXT) & 0x8000) != 0;
    if (f10 && !prev_f10) { g_cfg.enabled = !g_cfg.enabled; SaveAddonConfig(nullptr); }
    if (pgup && !prev_pgup) { g_cfg.draw_ahead = std::min(2.0f, g_cfg.draw_ahead + 0.10f); SaveAddonConfig(nullptr); }
    if (pgdn && !prev_pgdn) { g_cfg.draw_ahead = std::max(0.0f, g_cfg.draw_ahead - 0.10f); SaveAddonConfig(nullptr); }
    prev_f10 = f10; prev_pgup = pgup; prev_pgdn = pgdn;
}

void UpdateTelemetry(int mult) {
    auto now = std::chrono::steady_clock::now();
    if (!g_stats.initialized) { g_stats.last_present = now; g_stats.initialized = true; return; }
    float dt_ms = std::clamp(std::chrono::duration<float, std::milli>(now - g_stats.last_present).count(), 0.5f, 200.0f);
    g_stats.last_present = now;

    float effective_ms = dt_ms / static_cast<float>(std::max(1, mult));
    g_stats.current_ms = effective_ms;
    g_stats.frametimes_ms[g_stats.cursor] = effective_ms;
    g_stats.cursor = (g_stats.cursor + 1) % Telemetry::kHistory;

    float sum = 0.0f, worst = 0.0f;
    int count = 0;
    for (float v : g_stats.frametimes_ms) {
        if (v > 0.0f) { sum += v; if (v > worst) worst = v; count++; }
    }
    if (count > 0) {
        float avg_eff_ms = sum / static_cast<float>(count);
        g_stats.shown_fps = (avg_eff_ms > 0.01f) ? (1000.0f / avg_eff_ms) : 0.0f;
        g_stats.base_fps = g_stats.shown_fps / static_cast<float>(std::max(1, mult));
        g_stats.max_spike_ms = worst;
    }
}

void DispatchWarpPass(ID3D12Device* dev, ID3D12CommandQueue* q, ID3D12Resource* bb,
                      float alpha, float sx, float sy) {
    UINT slot = 0;
    auto* cmd = g_d3d.BeginCmd(slot, g_d3d.warp_pso.Get());
    if (!cmd) return;

    UINT inc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    D3D12_GPU_DESCRIPTOR_HANDLE gpu_srv = g_d3d.heap->GetGPUDescriptorHandleForHeapStart();
    D3D12_GPU_DESCRIPTOR_HANDLE gpu_uav = gpu_srv; gpu_uav.ptr += 4 * inc;

    float fov_x_rad = g_cfg.fov_degrees * (kPi / 180.0f);
    float tan_x = std::tan(fov_x_rad * 0.5f);
    float aspect = static_cast<float>(g_d3d.width) / static_cast<float>(g_d3d.height > 0 ? g_d3d.height : 1);

    OpenWarpCB cb{
        g_d3d.width, g_d3d.height, g_d3d.flow_w, g_d3d.flow_h,
        alpha, sx, sy, tan_x, tan_x / aspect, g_cfg.zoom_out,
        (g_cfg.enabled ? 1u : 0u) | (g_cfg.edge_blur ? 2u : 0u) | (g_cfg.highlight_oob ? 4u : 0u)
    };

    ID3D12DescriptorHeap* heaps[] = {g_d3d.heap.Get()};
    cmd->SetDescriptorHeaps(1, heaps);
    cmd->SetComputeRootSignature(g_d3d.warp_rs.Get());
    cmd->SetComputeRoot32BitConstants(0, sizeof(OpenWarpCB) / 4, &cb, 0);
    cmd->SetComputeRootDescriptorTable(1, gpu_srv);
    cmd->SetComputeRootDescriptorTable(2, gpu_uav);
    cmd->Dispatch((g_d3d.width + 7) / 8, (g_d3d.height + 7) / 8, 1);

    D3D12_RESOURCE_BARRIER copy_b[2] = {
        Barrier(g_d3d.dst_uav.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE),
        Barrier(bb, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST),
    };
    cmd->ResourceBarrier(2, copy_b);
    cmd->CopyResource(bb, g_d3d.dst_uav.Get());

    D3D12_RESOURCE_BARRIER post_b[2] = {
        Barrier(bb, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT),
        Barrier(g_d3d.dst_uav.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
    };
    cmd->ResourceBarrier(2, post_b);
    g_d3d.SubmitCmd(q, slot);
}

void OnInitRuntime(reshade::api::effect_runtime* rt) { LoadAddonConfig(rt); }
void OnDestroyDevice(reshade::api::device*) { g_d3d.Reset(); }

void OnPresent(reshade::api::command_queue* queue,
               reshade::api::swapchain* swapchain,
               const reshade::api::rect*, const reshade::api::rect*, uint32_t, const reshade::api::rect*) {
    if (g_in_generated_present.load(std::memory_order_relaxed)) return;

    PollHotkeys();
    int active_mult = (g_cfg.fg_enabled && !g_cfg.freeze_frame) ? std::clamp(g_cfg.fg_multiplier, 2, 4) : 1;
    UpdateTelemetry(active_mult);

    if (!queue || !swapchain) return;
    auto* device = swapchain->get_device();
    if (!device || device->get_api() != reshade::api::device_api::d3d12) return;

    openwarp::MouseDelta delta = g_mouse.ConsumeDelta();
    bool need_pass = g_cfg.enabled || g_cfg.fg_enabled || g_cfg.zoom_out < 0.995f || g_cfg.freeze_frame;
    if (!need_pass) {
        g_d3d.has_frozen = false;
        g_stats.last_shift_x = 0.0f; g_stats.last_shift_y = 0.0f;
        return;
    }

    auto* d3d_dev = reinterpret_cast<ID3D12Device*>(device->get_native());
    auto* d3d_q = reinterpret_cast<ID3D12CommandQueue*>(queue->get_native());
    auto* dxgi_sc = reinterpret_cast<IDXGISwapChain*>(swapchain->get_native());
    auto* bb = reinterpret_cast<ID3D12Resource*>(swapchain->get_current_back_buffer().handle);
    if (!d3d_dev || !d3d_q || !bb) return;

    if (!g_d3d.InitPipeline(d3d_dev)) return;
    if (!g_d3d.EnsureTextures(d3d_dev, bb)) return;

    // 1. Capture backbuffer -> curr_tex (+ run optical flow if Frame Gen is ON)
    if (!g_cfg.freeze_frame || !g_d3d.has_frozen) {
        UINT slot = 0;
        auto* cmd = g_d3d.BeginCmd(slot, g_d3d.flow_pso.Get());
        if (!cmd) return;

        D3D12_RESOURCE_BARRIER pre[2] = {
            Barrier(bb, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE),
            Barrier(g_d3d.curr_tex.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST),
        };
        cmd->ResourceBarrier(2, pre);
        cmd->CopyResource(g_d3d.curr_tex.Get(), bb);

        D3D12_RESOURCE_BARRIER post[2] = {
            Barrier(bb, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT),
            Barrier(g_d3d.curr_tex.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
        };
        cmd->ResourceBarrier(2, post);

        if (active_mult > 1 && g_d3d.has_prev) {
            auto b_fuav = Barrier(g_d3d.flow_tex.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            cmd->ResourceBarrier(1, &b_fuav);
            UINT inc = d3d_dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
            D3D12_GPU_DESCRIPTOR_HANDLE gpu = g_d3d.heap->GetGPUDescriptorHandleForHeapStart();
            D3D12_GPU_DESCRIPTOR_HANDLE gpu_fuav = gpu; gpu_fuav.ptr += 3 * inc;
            ID3D12DescriptorHeap* heaps[] = {g_d3d.heap.Get()};
            cmd->SetDescriptorHeaps(1, heaps);
            cmd->SetComputeRootSignature(g_d3d.flow_rs.Get());
            FlowCB fcb{g_d3d.width, g_d3d.height, g_d3d.flow_w, g_d3d.flow_h};
            cmd->SetComputeRoot32BitConstants(0, 4, &fcb, 0);
            cmd->SetComputeRootDescriptorTable(1, gpu);
            cmd->SetComputeRootDescriptorTable(2, gpu_fuav);
            cmd->Dispatch((g_d3d.flow_w + 7) / 8, (g_d3d.flow_h + 7) / 8, 1);
            auto b_fsrv = Barrier(g_d3d.flow_tex.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            cmd->ResourceBarrier(1, &b_fsrv);
        }
        g_d3d.SubmitCmd(d3d_q, slot);
        g_d3d.has_frozen = true;
        g_d3d.frozen_accum_x = 0.0f; g_d3d.frozen_accum_y = 0.0f;
    }

    float scale_x = g_cfg.sensitivity_x * g_cfg.draw_ahead;
    float scale_y = g_cfg.sensitivity_y * g_cfg.draw_ahead * (g_cfg.invert_y ? -1.0f : 1.0f);
    float sx = 0.0f, sy = 0.0f;

    if (g_cfg.freeze_frame) {
        g_d3d.frozen_accum_x = std::clamp(g_d3d.frozen_accum_x + delta.dx * scale_x, -g_cfg.max_warp_px * 3.0f, g_cfg.max_warp_px * 3.0f);
        g_d3d.frozen_accum_y = std::clamp(g_d3d.frozen_accum_y + delta.dy * scale_y, -g_cfg.max_warp_px * 3.0f, g_cfg.max_warp_px * 3.0f);
        sx = g_d3d.frozen_accum_x; sy = g_d3d.frozen_accum_y;
    } else {
        sx = std::clamp(delta.dx * scale_x, -g_cfg.max_warp_px, g_cfg.max_warp_px);
        sy = std::clamp(delta.dy * scale_y, -g_cfg.max_warp_px, g_cfg.max_warp_px);
    }
    g_stats.last_shift_x = sx; g_stats.last_shift_y = sy;

    // 2. Multi Frame Gen: synthesize & present (active_mult - 1) intermediate frames
    if (active_mult > 1 && g_d3d.has_prev && dxgi_sc) {
        g_in_generated_present.store(true, std::memory_order_relaxed);
        for (int step = 1; step < active_mult; ++step) {
            float alpha = static_cast<float>(step) / static_cast<float>(active_mult);
            auto* gen_bb = reinterpret_cast<ID3D12Resource*>(swapchain->get_current_back_buffer().handle);
            if (gen_bb) {
                openwarp::MouseDelta sub = g_mouse.ConsumeDelta();
                float sub_sx = std::clamp(sx + sub.dx * scale_x, -g_cfg.max_warp_px, g_cfg.max_warp_px);
                float sub_sy = std::clamp(sy + sub.dy * scale_y, -g_cfg.max_warp_px, g_cfg.max_warp_px);
                DispatchWarpPass(d3d_dev, d3d_q, gen_bb, alpha, sub_sx, sub_sy);
                dxgi_sc->Present(0, 0);
            }
        }
        g_in_generated_present.store(false, std::memory_order_relaxed);
    }

    // 3. Present the real warped frame
    auto* final_bb = reinterpret_cast<ID3D12Resource*>(swapchain->get_current_back_buffer().handle);
    if (final_bb) {
        DispatchWarpPass(d3d_dev, d3d_q, final_bb, 1.0f, sx, sy);
    }

    // 4. Commit curr_tex -> prev_tex for next frame's optical flow
    if (active_mult > 1 && !g_cfg.freeze_frame) {
        UINT slot = 0;
        auto* cmd = g_d3d.BeginCmd(slot, nullptr);
        if (cmd) {
            D3D12_RESOURCE_BARRIER b1[2] = {
                Barrier(g_d3d.curr_tex.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE),
                Barrier(g_d3d.prev_tex.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST),
            };
            cmd->ResourceBarrier(2, b1);
            cmd->CopyResource(g_d3d.prev_tex.Get(), g_d3d.curr_tex.Get());
            D3D12_RESOURCE_BARRIER b2[2] = {
                Barrier(g_d3d.curr_tex.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                Barrier(g_d3d.prev_tex.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
            };
            cmd->ResourceBarrier(2, b2);
            g_d3d.SubmitCmd(d3d_q, slot);
            g_d3d.has_prev = true;
        }
    }
}

void DrawSettingsOverlay(reshade::api::effect_runtime* runtime) {
    bool changed = false;

    ImGui::TextColored(ImVec4(0.90f, 0.74f, 0.38f, 1.0f), "OpenWarp v1.1 — DX12 Frame Warp + Multi Frame Gen");
    ImGui::TextDisabled("RTX 20/30/40/50 & AMD | Credits: chasmlol/reflex2-framewarp-reshade");
    ImGui::Separator();

    // Frame Warp section
    changed |= ImGui::Checkbox("Enable Frame Warp (F10)", &g_cfg.enabled);
    changed |= ImGui::SliderFloat("Draw Ahead (PgUp/PgDn)", &g_cfg.draw_ahead, 0.0f, 2.0f, "%.2f");
    changed |= ImGui::SliderFloat("FOV (Degrees)", &g_cfg.fov_degrees, 60.0f, 120.0f, "%.0f deg");
    changed |= ImGui::SliderFloat("Sensitivity X", &g_cfg.sensitivity_x, 0.10f, 3.0f, "%.2f");
    changed |= ImGui::SliderFloat("Sensitivity Y", &g_cfg.sensitivity_y, 0.10f, 3.0f, "%.2f");
    changed |= ImGui::SliderFloat("Max Warp (px)", &g_cfg.max_warp_px, 16.0f, 200.0f, "%.0f px");
    changed |= ImGui::Checkbox("Invert Y", &g_cfg.invert_y);
    changed |= ImGui::Checkbox("Edge Blur / Inpaint", &g_cfg.edge_blur);

    // Multi Frame Generation section (right below Frame Warp!)
    ImGui::Separator();
    ImGui::TextColored(ImVec4(0.25f, 0.90f, 0.55f, 1.0f), "Multi Frame Generation (GPU Optical Flow)");
    changed |= ImGui::Checkbox("Enable Frame Generation (2x - 4x)", &g_cfg.fg_enabled);
    if (g_cfg.fg_enabled) {
        ImGui::Text("Multiplier:");
        ImGui::SameLine();
        if (ImGui::RadioButton("2x", g_cfg.fg_multiplier == 2)) { g_cfg.fg_multiplier = 2; changed = true; }
        ImGui::SameLine();
        if (ImGui::RadioButton("3x", g_cfg.fg_multiplier == 3)) { g_cfg.fg_multiplier = 3; changed = true; }
        ImGui::SameLine();
        if (ImGui::RadioButton("4x", g_cfg.fg_multiplier == 4)) { g_cfg.fg_multiplier = 4; changed = true; }
    }

    // Debug / Warp Inspector
    ImGui::Separator();
    ImGui::TextColored(ImVec4(0.35f, 0.85f, 0.95f, 1.0f), "Warp Inspector & Debug Tools");
    ImGui::SliderFloat("Zoom Out (Inspect Edges)", &g_cfg.zoom_out, 0.50f, 1.00f, "%.0f%%", ImGuiSliderFlags_AlwaysClamp);
    if (ImGui::Checkbox("Freeze Frame (Pan Mouse to Test Warp)", &g_cfg.freeze_frame)) {
        if (!g_cfg.freeze_frame) { g_d3d.has_frozen = false; g_d3d.frozen_accum_x = 0.0f; g_d3d.frozen_accum_y = 0.0f; }
    }
    ImGui::Checkbox("Highlight Disoccluded Edges (Magenta)", &g_cfg.highlight_oob);
    if (ImGui::Button("Reset Debug View")) {
        g_cfg.zoom_out = 1.0f; g_cfg.freeze_frame = false; g_cfg.highlight_oob = false; g_d3d.has_frozen = false;
    }

    // In-Game OSD Overlay
    ImGui::Separator();
    ImGui::TextColored(ImVec4(0.35f, 0.85f, 0.95f, 1.0f), "In-Game Performance HUD (Always-On OSD)");
    changed |= ImGui::Checkbox("Show In-Game HUD (without pressing Home)", &g_cfg.show_osd);
    changed |= ImGui::Checkbox("Show Frametime (ms) Graph", &g_cfg.show_frametime_graph);

    if (changed) SaveAddonConfig(runtime);
}

// Always-on In-Game OSD (registered as "OSD" so it renders during gameplay WITHOUT pressing Home!)
void DrawAlwaysOnOsd(reshade::api::effect_runtime* runtime) {
    // Floating Control Panel ONLY when Home menu is open
    if (g_overlay_open.load(std::memory_order_relaxed)) {
        ImGui::SetNextWindowPos(ImVec2(520.0f, 40.0f), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(ImVec2(430.0f, 520.0f), ImGuiCond_FirstUseEver);
        if (ImGui::Begin("OpenWarp Control Panel")) {
            DrawSettingsOverlay(runtime);
        }
        ImGui::End();
    }

    // If user unchecked "Show In-Game HUD", render nothing at all during gameplay!
    if (!g_cfg.show_osd) return;

    // Sleek custom-drawn Frametime & FPS Card (MSI Afterburner / Special K style)
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    const float x = 18.0f;
    const float y = 18.0f;
    const float w = 274.0f;
    const float h = g_cfg.show_frametime_graph ? 132.0f : 66.0f;

    // Dark rounded card + gold left accent + crisp border
    dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + h), IM_COL32(14, 18, 26, 215), 8.0f);
    dl->AddRectFilled(ImVec2(x, y), ImVec2(x + 3.5f, y + h), IM_COL32(205, 165, 82, 255), 8.0f, ImDrawFlags_RoundCornersLeft);
    dl->AddRect(ImVec2(x, y), ImVec2(x + w, y + h), IM_COL32(48, 58, 76, 220), 8.0f, 0, 1.0f);

    // Header text
    dl->AddText(ImVec2(x + 12.0f, y + 8.0f), IM_COL32(230, 190, 96, 255), "OPENWARP");
    const char* warp_lbl = g_cfg.enabled ? "WARP ON" : "WARP OFF";
    ImU32 warp_col = g_cfg.enabled ? IM_COL32(46, 224, 118, 255) : IM_COL32(240, 155, 55, 255);
    dl->AddText(ImVec2(x + 90.0f, y + 8.0f), warp_col, warp_lbl);

    if (g_cfg.fg_enabled) {
        char fg_buf[24];
        snprintf(fg_buf, sizeof(fg_buf), "FG %dX", g_cfg.fg_multiplier);
        dl->AddText(ImVec2(x + 168.0f, y + 8.0f), IM_COL32(80, 215, 245, 255), fg_buf);
    }

    // FPS & Frametime readout
    char fps_buf[96];
    if (g_cfg.fg_enabled) {
        snprintf(fps_buf, sizeof(fps_buf), "%.0f -> %.0f FPS   |   %.2f ms",
                 g_stats.base_fps, g_stats.shown_fps, g_stats.current_ms);
    } else {
        snprintf(fps_buf, sizeof(fps_buf), "%.0f FPS   |   %.2f ms  (Max %.1f)",
                 g_stats.shown_fps, g_stats.current_ms, g_stats.max_spike_ms);
    }
    dl->AddText(ImVec2(x + 12.0f, y + 27.0f), IM_COL32(242, 245, 250, 255), fps_buf);

    char warp_buf[96];
    snprintf(warp_buf, sizeof(warp_buf), "Shift: (%+.1f, %+.1f) px  |  Ahead %.2f",
             g_stats.last_shift_x, g_stats.last_shift_y, g_cfg.draw_ahead);
    dl->AddText(ImVec2(x + 12.0f, y + 45.0f), IM_COL32(150, 162, 180, 255), warp_buf);

    // Custom Anti-Aliased Glowing Frametime (ms) Graph with 16.6ms (60fps) & 8.3ms (120fps) guides
    if (g_cfg.show_frametime_graph) {
        const float gx = x + 12.0f;
        const float gy = y + 66.0f;
        const float gw = w - 24.0f;
        const float gh = 54.0f;
        const float max_ms = 33.3f;  // 30 FPS ceiling

        dl->AddRectFilled(ImVec2(gx, gy), ImVec2(gx + gw, gy + gh), IM_COL32(10, 13, 20, 230), 4.0f);
        dl->AddRect(ImVec2(gx, gy), ImVec2(gx + gw, gy + gh), IM_COL32(38, 46, 62, 200), 4.0f);

        // Reference lines: 16.6ms (60 FPS) & 8.3ms (120 FPS)
        float y60 = gy + gh * (1.0f - 16.66f / max_ms);
        float y120 = gy + gh * (1.0f - 8.33f / max_ms);
        dl->AddLine(ImVec2(gx + 1, y60), ImVec2(gx + gw - 1, y60), IM_COL32(205, 165, 82, 70), 1.0f);
        dl->AddLine(ImVec2(gx + 1, y120), ImVec2(gx + gw - 1, y120), IM_COL32(46, 224, 118, 60), 1.0f);
        dl->AddText(ImVec2(gx + gw - 34.0f, y60 - 12.0f), IM_COL32(205, 165, 82, 130), "16ms");
        dl->AddText(ImVec2(gx + gw - 28.0f, y120 - 12.0f), IM_COL32(46, 224, 118, 120), "8ms");

        // Draw smooth frametime curve + translucent gradient fill
        ImVec2 prev_pt{};
        for (int i = 0; i < Telemetry::kHistory; ++i) {
            int idx = (g_stats.cursor + i) % Telemetry::kHistory;
            float ms = std::clamp(g_stats.frametimes_ms[idx], 0.0f, max_ms);
            float px = gx + (static_cast<float>(i) / static_cast<float>(Telemetry::kHistory - 1)) * gw;
            float py = gy + gh - (ms / max_ms) * (gh - 4.0f) - 2.0f;
            ImVec2 pt(px, py);

            if (i > 0) {
                ImU32 line_col = (ms < 12.0f) ? IM_COL32(46, 224, 118, 255)
                               : (ms < 20.0f) ? IM_COL32(235, 190, 75, 255)
                                              : IM_COL32(240, 78, 78, 255);
                ImU32 fill_col = (line_col & 0x00FFFFFF) | (38u << 24);
                dl->AddQuadFilled(prev_pt, pt, ImVec2(pt.x, gy + gh - 1.0f), ImVec2(prev_pt.x, gy + gh - 1.0f), fill_col);
                dl->AddLine(prev_pt, pt, line_col, 1.8f);
            }
            prev_pt = pt;
        }
    }
}

}  // namespace

extern "C" __declspec(dllexport) const char* NAME = "OpenWarp";
extern "C" __declspec(dllexport) const char* DESCRIPTION =
    "GPU-agnostic DX12 Frame Warp + Multi Frame Gen (2x-4x) with Always-On Frametime OSD & Zoom-Out Inspector.";

BOOL APIENTRY DllMain(HMODULE hModule, DWORD fdwReason, LPVOID) {
    if (fdwReason == DLL_PROCESS_ATTACH) {
        if (!reshade::register_addon(hModule))
            return FALSE;
        g_mouse.Start();
        reshade::register_event<reshade::addon_event::init_effect_runtime>(OnInitRuntime);
        reshade::register_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
        reshade::register_event<reshade::addon_event::present>(OnPresent);
        reshade::register_event<reshade::addon_event::reshade_open_overlay>(OnOpenOverlay);
        reshade::register_overlay("OSD", DrawAlwaysOnOsd);
        reshade::register_overlay(nullptr, DrawSettingsOverlay);
    } else if (fdwReason == DLL_PROCESS_DETACH) {
        g_mouse.Stop();
        g_d3d.Reset();
        reshade::unregister_addon(hModule);
    }
    return TRUE;
}
