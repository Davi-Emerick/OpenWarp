// OpenWarp v1.0 — GPU-Agnostic DX12 Frame Warp ReShade Add-on (RTX 20/30/40/50 & AMD)
// Inspired by chasmlol/reflex2-framewarp-reshade (MIT) and reflex2-warp-lab.
// Built with ReShade 6.8.0 Add-on API (BSD-3) and Dear ImGui 1.92.5 (MIT).

#define IMGUI_DISABLE_INCLUDE_IMCONFIG_H
#define ImTextureID ImU64
#include <imgui.h>
#include <reshade.hpp>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>
#include <string>

#include "../input/raw_mouse.h"

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "d3dcompiler.lib")

namespace {

constexpr float kPi = 3.14159265359f;

// Persistent user settings (saved in ReShade.ini under [OpenWarp])
struct AddonSettings {
    bool enabled = true;
    float draw_ahead = 0.70f;        // Prediction multiplier (PageUp / PageDown)
    float fov_degrees = 90.0f;
    float sensitivity_x = 0.85f;
    float sensitivity_y = 0.85f;
    float max_warp_px = 96.0f;
    bool invert_y = false;
    bool edge_blur = true;

    // Debug / inspection tools (inspired by reflex2-warp-lab)
    float zoom_out = 1.00f;          // 1.0 = normal fullscreen, 0.5..0.95 = zoom out to inspect warped edges
    bool freeze_frame = false;       // Freeze captured scene to test warp + edges while moving mouse
    bool highlight_oob = false;      // Tint exposed out-of-bounds strip in magenta for inspection

    // Overlay options
    bool show_small_hud = true;
    bool show_frametime_graph = true;
};

AddonSettings g_cfg;
openwarp::RawMouseTracker g_mouse;

// Rolling frametime & telemetry ring buffer (120 frames)
struct Telemetry {
    static constexpr int kHistory = 120;
    std::array<float, kHistory> frametimes_ms{};
    int cursor = 0;
    float current_ms = 16.6f;
    float avg_fps = 60.0f;
    float one_pct_low_ms = 16.6f;
    float last_shift_x = 0.0f;
    float last_shift_y = 0.0f;
    std::chrono::steady_clock::time_point last_present = std::chrono::steady_clock::now();
    bool initialized = false;
};

Telemetry g_stats;

// In-band DX12 Compute Shader (Perspective Frame Warp + Zoom-Out Inspector + Edge Inpaint)
const char* kOpenWarpCS = R"HLSL(
cbuffer OpenWarpCB : register(b0)
{
    uint   gWidth;
    uint   gHeight;
    float  gShiftX;
    float  gShiftY;
    float  gTanHalfFovX;
    float  gTanHalfFovY;
    float  gZoomScale;     // 1.0 = normal, <1.0 = zoomed out to inspect borders
    uint   gFlags;         // bit0: enabled, bit1: edge_blur, bit2: highlight_oob
};

Texture2D<float4>   gSourceTex : register(t0);
RWTexture2D<float4> gOutputTex : register(u0);

float4 SampleBilinear(float2 pos, float2 dims)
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
    bool enabled = (gFlags & 1u) != 0;
    bool edgeBlur = (gFlags & 2u) != 0;
    bool highlightOob = (gFlags & 4u) != 0;

    // Apply zoom-out around viewport center so user can inspect warped borders live
    float2 ndc = (pixelPos + 0.5) / dims * 2.0 - 1.0;
    float2 zoomedNdc = ndc / max(gZoomScale, 0.35);

    // Draw crisp gold viewport frame when zoomed out
    if (gZoomScale < 0.995)
    {
        float2 edge = abs(zoomedNdc);
        if ((edge.x > 1.0 && edge.x < 1.008 && edge.y <= 1.008) ||
            (edge.y > 1.0 && edge.y < 1.008 && edge.x <= 1.008))
        {
            gOutputTex[dtid.xy] = float4(0.82, 0.65, 0.30, 1.0);
            return;
        }
        if (edge.x > 1.008 || edge.y > 1.008)
        {
            gOutputTex[dtid.xy] = float4(0.05, 0.06, 0.09, 1.0);
            return;
        }
    }

    float2 srcPos;
    if (!enabled || (abs(gShiftX) < 0.05 && abs(gShiftY) < 0.05))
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

    float4 color = SampleBilinear(srcPos, dims);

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
            float4 b1 = SampleBilinear(srcPos + float2(6.0, 0.0), dims);
            float4 b2 = SampleBilinear(srcPos - float2(6.0, 0.0), dims);
            float4 b3 = SampleBilinear(srcPos + float2(0.0, 6.0), dims);
            float4 b4 = SampleBilinear(srcPos - float2(0.0, 6.0), dims);
            color = lerp((b1 + b2 + b3 + b4) * 0.25, color, fade);
        }
        else if (gZoomScale < 0.995)
        {
            color = float4(0.0, 0.0, 0.0, 1.0);
        }
    }

    gOutputTex[dtid.xy] = color;
}
)HLSL";

struct OpenWarpCB {
    UINT width;
    UINT height;
    float shift_x;
    float shift_y;
    float tan_half_fov_x;
    float tan_half_fov_y;
    float zoom_scale;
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
    Microsoft::WRL::ComPtr<ID3D12RootSignature> root_sig;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> pso;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> heap;
    Microsoft::WRL::ComPtr<ID3D12Resource> src_tex;
    Microsoft::WRL::ComPtr<ID3D12Resource> dst_uav;
    UINT width = 0;
    UINT height = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    bool has_frozen_frame = false;
    float frozen_accum_x = 0.0f;
    float frozen_accum_y = 0.0f;
    bool ready = false;

    bool InitPipeline(ID3D12Device* dev) {
        if (ready) return true;
        Microsoft::WRL::ComPtr<ID3DBlob> cs, err, sig;
        if (FAILED(D3DCompile(kOpenWarpCS, strlen(kOpenWarpCS), "openwarp_addon.hlsl", nullptr, nullptr,
                              "CSMain", "cs_5_1", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &cs, &err))) {
            return false;
        }
        D3D12_DESCRIPTOR_RANGE ranges[2]{
            {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0},
            {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, 1},
        };
        D3D12_ROOT_PARAMETER params[2]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[0].Constants = {0, 0, sizeof(OpenWarpCB) / 4};
        params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[1].DescriptorTable = {2, ranges};
        params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        D3D12_ROOT_SIGNATURE_DESC rs_desc{2, params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
        if (FAILED(D3D12SerializeRootSignature(&rs_desc, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &err))) return false;
        if (FAILED(dev->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&root_sig)))) return false;

        D3D12_COMPUTE_PIPELINE_STATE_DESC pso_desc{};
        pso_desc.pRootSignature = root_sig.Get();
        pso_desc.CS = {cs->GetBufferPointer(), cs->GetBufferSize()};
        if (FAILED(dev->CreateComputePipelineState(&pso_desc, IID_PPV_ARGS(&pso)))) return false;

        D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 2, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
        if (FAILED(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap)))) return false;

        ready = true;
        return true;
    }

    bool EnsureTextures(ID3D12Device* dev, ID3D12Resource* bb) {
        D3D12_RESOURCE_DESC d = bb->GetDesc();
        UINT w = static_cast<UINT>(d.Width);
        UINT h = d.Height;
        if (src_tex && dst_uav && width == w && height == h && format == d.Format) return true;

        src_tex.Reset();
        dst_uav.Reset();
        has_frozen_frame = false;

        DXGI_FORMAT res_fmt = ToTypeless(d.Format);
        DXGI_FORMAT view_fmt = ToViewCompatible(d.Format);
        D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};

        D3D12_RESOURCE_DESC sd = d;
        sd.Format = res_fmt;
        sd.MipLevels = 1;
        sd.Flags = D3D12_RESOURCE_FLAG_NONE;
        if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &sd,
                                                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(&src_tex)))) return false;

        D3D12_RESOURCE_DESC ud = sd;
        ud.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &ud,
                                                D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&dst_uav)))) return false;

        UINT inc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap->GetCPUDescriptorHandleForHeapStart();

        D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = view_fmt;
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Texture2D.MipLevels = 1;
        dev->CreateShaderResourceView(src_tex.Get(), &srv, cpu);

        cpu.ptr += inc;
        D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
        uav.Format = view_fmt;
        uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        dev->CreateUnorderedAccessView(dst_uav.Get(), nullptr, &uav, cpu);

        width = w;
        height = h;
        format = d.Format;
        return true;
    }

    void Reset() {
        dst_uav.Reset();
        src_tex.Reset();
        heap.Reset();
        pso.Reset();
        root_sig.Reset();
        ready = false;
        has_frozen_frame = false;
    }
};

D3D12AddonState g_d3d;

void LoadAddonConfig(reshade::api::effect_runtime* runtime) {
    reshade::get_config_value(runtime, "OpenWarp", "Enabled", g_cfg.enabled);
    reshade::get_config_value(runtime, "OpenWarp", "DrawAhead", g_cfg.draw_ahead);
    reshade::get_config_value(runtime, "OpenWarp", "FovDegrees", g_cfg.fov_degrees);
    reshade::get_config_value(runtime, "OpenWarp", "SensitivityX", g_cfg.sensitivity_x);
    reshade::get_config_value(runtime, "OpenWarp", "SensitivityY", g_cfg.sensitivity_y);
    reshade::get_config_value(runtime, "OpenWarp", "MaxWarpPx", g_cfg.max_warp_px);
    reshade::get_config_value(runtime, "OpenWarp", "InvertY", g_cfg.invert_y);
    reshade::get_config_value(runtime, "OpenWarp", "EdgeBlur", g_cfg.edge_blur);
    reshade::get_config_value(runtime, "OpenWarp", "ShowSmallHud", g_cfg.show_small_hud);
    reshade::get_config_value(runtime, "OpenWarp", "ShowFrametimeGraph", g_cfg.show_frametime_graph);
}

void SaveAddonConfig(reshade::api::effect_runtime* runtime) {
    reshade::set_config_value(runtime, "OpenWarp", "Enabled", g_cfg.enabled);
    reshade::set_config_value(runtime, "OpenWarp", "DrawAhead", g_cfg.draw_ahead);
    reshade::set_config_value(runtime, "OpenWarp", "FovDegrees", g_cfg.fov_degrees);
    reshade::set_config_value(runtime, "OpenWarp", "SensitivityX", g_cfg.sensitivity_x);
    reshade::set_config_value(runtime, "OpenWarp", "SensitivityY", g_cfg.sensitivity_y);
    reshade::set_config_value(runtime, "OpenWarp", "MaxWarpPx", g_cfg.max_warp_px);
    reshade::set_config_value(runtime, "OpenWarp", "InvertY", g_cfg.invert_y);
    reshade::set_config_value(runtime, "OpenWarp", "EdgeBlur", g_cfg.edge_blur);
    reshade::set_config_value(runtime, "OpenWarp", "ShowSmallHud", g_cfg.show_small_hud);
    reshade::set_config_value(runtime, "OpenWarp", "ShowFrametimeGraph", g_cfg.show_frametime_graph);
}

void PollHotkeys(reshade::api::effect_runtime* runtime) {
    static bool prev_f10 = false;
    static bool prev_pgup = false;
    static bool prev_pgdn = false;

    bool f10 = (GetAsyncKeyState(VK_F10) & 0x8000) != 0;
    bool pgup = (GetAsyncKeyState(VK_PRIOR) & 0x8000) != 0;
    bool pgdn = (GetAsyncKeyState(VK_NEXT) & 0x8000) != 0;

    if (f10 && !prev_f10) {
        g_cfg.enabled = !g_cfg.enabled;
        SaveAddonConfig(runtime);
    }
    if (pgup && !prev_pgup) {
        g_cfg.draw_ahead = std::min(2.0f, g_cfg.draw_ahead + 0.10f);
        SaveAddonConfig(runtime);
    }
    if (pgdn && !prev_pgdn) {
        g_cfg.draw_ahead = std::max(0.0f, g_cfg.draw_ahead - 0.10f);
        SaveAddonConfig(runtime);
    }
    prev_f10 = f10;
    prev_pgup = pgup;
    prev_pgdn = pgdn;
}

void UpdateTelemetry() {
    auto now = std::chrono::steady_clock::now();
    if (!g_stats.initialized) {
        g_stats.last_present = now;
        g_stats.initialized = true;
        return;
    }
    float dt_ms = std::chrono::duration<float, std::milli>(now - g_stats.last_present).count();
    g_stats.last_present = now;
    dt_ms = std::clamp(dt_ms, 0.5f, 200.0f);

    g_stats.current_ms = dt_ms;
    g_stats.frametimes_ms[g_stats.cursor] = dt_ms;
    g_stats.cursor = (g_stats.cursor + 1) % Telemetry::kHistory;

    float sum = 0.0f;
    float worst = 0.0f;
    int count = 0;
    for (float v : g_stats.frametimes_ms) {
        if (v > 0.0f) {
            sum += v;
            if (v > worst) worst = v;
            count++;
        }
    }
    if (count > 0) {
        float avg_ms = sum / static_cast<float>(count);
        g_stats.avg_fps = (avg_ms > 0.01f) ? (1000.0f / avg_ms) : 0.0f;
        g_stats.one_pct_low_ms = worst;
    }
}

void OnInitRuntime(reshade::api::effect_runtime* runtime) {
    LoadAddonConfig(runtime);
}

void OnDestroyDevice(reshade::api::device*) {
    g_d3d.Reset();
}

// Runs IN-BAND inside ReShade's own DX12 command list right before ImGui overlay!
// ZERO WaitForGpu(), ZERO sleep(), ZERO FPS locking!
void OnFinishEffects(reshade::api::effect_runtime* runtime,
                     reshade::api::command_list* cmd_list,
                     reshade::api::resource_view rtv,
                     reshade::api::resource_view) {
    UpdateTelemetry();
    PollHotkeys(runtime);

    if (!runtime || !cmd_list) return;
    auto* device = runtime->get_device();
    if (!device || device->get_api() != reshade::api::device_api::d3d12) return;

    openwarp::MouseDelta delta = g_mouse.ConsumeDelta();

    // If neither warping, zooming out, nor freezing, skip GPU work completely (0.00ms overhead)
    bool need_pass = g_cfg.enabled || g_cfg.zoom_out < 0.995f || g_cfg.freeze_frame;
    if (!need_pass) {
        g_d3d.has_frozen_frame = false;
        g_stats.last_shift_x = 0.0f;
        g_stats.last_shift_y = 0.0f;
        return;
    }

    auto* d3d_dev = reinterpret_cast<ID3D12Device*>(device->get_native());
    auto* d3d_cmd = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
    reshade::api::resource bb_res = device->get_resource_from_view(rtv);
    auto* backbuffer = reinterpret_cast<ID3D12Resource*>(bb_res.handle);
    if (!d3d_dev || !d3d_cmd || !backbuffer) return;

    if (!g_d3d.InitPipeline(d3d_dev)) return;
    if (!g_d3d.EnsureTextures(d3d_dev, backbuffer)) return;

    // 1. Copy current backbuffer -> src_tex unless user froze the frame for warp inspection
    if (!g_cfg.freeze_frame || !g_d3d.has_frozen_frame) {
        D3D12_RESOURCE_BARRIER pre_copy[2] = {
            Barrier(backbuffer, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE),
            Barrier(g_d3d.src_tex.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST),
        };
        d3d_cmd->ResourceBarrier(2, pre_copy);
        d3d_cmd->CopyResource(g_d3d.src_tex.Get(), backbuffer);

        D3D12_RESOURCE_BARRIER post_copy[2] = {
            Barrier(backbuffer, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST),
            Barrier(g_d3d.src_tex.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
        };
        d3d_cmd->ResourceBarrier(2, post_copy);

        g_d3d.has_frozen_frame = true;
        g_d3d.frozen_accum_x = 0.0f;
        g_d3d.frozen_accum_y = 0.0f;
    } else {
        auto b_bb = Barrier(backbuffer, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_DEST);
        d3d_cmd->ResourceBarrier(1, &b_bb);
    }

    // 2. Compute warp shift (in frozen mode, accumulate mouse deltas so you can pan freely around the frozen frame!)
    float scale_x = g_cfg.sensitivity_x * g_cfg.draw_ahead;
    float scale_y = g_cfg.sensitivity_y * g_cfg.draw_ahead * (g_cfg.invert_y ? -1.0f : 1.0f);
    float sx = 0.0f, sy = 0.0f;

    if (g_cfg.freeze_frame) {
        g_d3d.frozen_accum_x = std::clamp(g_d3d.frozen_accum_x + delta.dx * scale_x, -g_cfg.max_warp_px * 3.0f, g_cfg.max_warp_px * 3.0f);
        g_d3d.frozen_accum_y = std::clamp(g_d3d.frozen_accum_y + delta.dy * scale_y, -g_cfg.max_warp_px * 3.0f, g_cfg.max_warp_px * 3.0f);
        sx = g_d3d.frozen_accum_x;
        sy = g_d3d.frozen_accum_y;
    } else {
        sx = std::clamp(delta.dx * scale_x, -g_cfg.max_warp_px, g_cfg.max_warp_px);
        sy = std::clamp(delta.dy * scale_y, -g_cfg.max_warp_px, g_cfg.max_warp_px);
    }

    g_stats.last_shift_x = sx;
    g_stats.last_shift_y = sy;

    // 3. Dispatch OpenWarp Compute Shader in-band on ReShade's command list
    float fov_x_rad = g_cfg.fov_degrees * (kPi / 180.0f);
    float tan_half_x = std::tan(fov_x_rad * 0.5f);
    float aspect = static_cast<float>(g_d3d.width) / static_cast<float>(g_d3d.height > 0 ? g_d3d.height : 1);
    float tan_half_y = tan_half_x / aspect;

    OpenWarpCB cb{};
    cb.width = g_d3d.width;
    cb.height = g_d3d.height;
    cb.shift_x = sx;
    cb.shift_y = sy;
    cb.tan_half_fov_x = tan_half_x;
    cb.tan_half_fov_y = tan_half_y;
    cb.zoom_scale = g_cfg.zoom_out;
    cb.flags = (g_cfg.enabled ? 1u : 0u) | (g_cfg.edge_blur ? 2u : 0u) | (g_cfg.highlight_oob ? 4u : 0u);

    ID3D12DescriptorHeap* heaps[] = {g_d3d.heap.Get()};
    d3d_cmd->SetDescriptorHeaps(1, heaps);
    d3d_cmd->SetComputeRootSignature(g_d3d.root_sig.Get());
    d3d_cmd->SetPipelineState(g_d3d.pso.Get());
    d3d_cmd->SetComputeRoot32BitConstants(0, sizeof(OpenWarpCB) / 4, &cb, 0);
    d3d_cmd->SetComputeRootDescriptorTable(1, g_d3d.heap->GetGPUDescriptorHandleForHeapStart());
    d3d_cmd->Dispatch((g_d3d.width + 7) / 8, (g_d3d.height + 7) / 8, 1);

    // 4. Copy warped output back to backbuffer and restore states for ReShade ImGui overlay
    auto b_uav_src = Barrier(g_d3d.dst_uav.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    d3d_cmd->ResourceBarrier(1, &b_uav_src);
    d3d_cmd->CopyResource(backbuffer, g_d3d.dst_uav.Get());

    D3D12_RESOURCE_BARRIER restore[2] = {
        Barrier(backbuffer, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_RENDER_TARGET),
        Barrier(g_d3d.dst_uav.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
    };
    d3d_cmd->ResourceBarrier(2, restore);
}

// ReShade Add-ons Tab Settings UI (Dear ImGui — same HUD as OptiScaler & chasmlol FrameWarp!)
void DrawSettingsOverlay(reshade::api::effect_runtime* runtime) {
    bool changed = false;

    ImGui::TextColored(ImVec4(0.90f, 0.74f, 0.38f, 1.0f), "OpenWarp v1.0 — GPU-Agnostic DX12 Frame Warp");
    ImGui::TextDisabled("Works on RTX 20/30/40/50 & AMD | Zero FPS lock | Inspired by chasmlol/reflex2-framewarp-reshade");
    ImGui::Separator();

    changed |= ImGui::Checkbox("Enable Frame Warp (F10)", &g_cfg.enabled);
    changed |= ImGui::SliderFloat("Draw Ahead (PageUp / PageDown)", &g_cfg.draw_ahead, 0.0f, 2.0f, "%.2f");
    changed |= ImGui::SliderFloat("FOV (Degrees)", &g_cfg.fov_degrees, 60.0f, 120.0f, "%.0f deg");
    changed |= ImGui::SliderFloat("Sensitivity X", &g_cfg.sensitivity_x, 0.10f, 3.0f, "%.2f");
    changed |= ImGui::SliderFloat("Sensitivity Y", &g_cfg.sensitivity_y, 0.10f, 3.0f, "%.2f");
    changed |= ImGui::SliderFloat("Max Warp (px)", &g_cfg.max_warp_px, 16.0f, 200.0f, "%.0f px");
    changed |= ImGui::Checkbox("Invert Y", &g_cfg.invert_y);
    changed |= ImGui::Checkbox("Edge Blur / Inpaint", &g_cfg.edge_blur);

    ImGui::Separator();
    ImGui::TextColored(ImVec4(0.35f, 0.85f, 0.95f, 1.0f), "Warp Inspector & Debug Tools");
    ImGui::SliderFloat("Zoom Out (Inspect Edges)", &g_cfg.zoom_out, 0.50f, 1.00f, "%.0f%%", ImGuiSliderFlags_AlwaysClamp);
    if (ImGui::Checkbox("Freeze Frame (Pan Mouse to Test Warp)", &g_cfg.freeze_frame)) {
        if (!g_cfg.freeze_frame) {
            g_d3d.has_frozen_frame = false;
            g_d3d.frozen_accum_x = 0.0f;
            g_d3d.frozen_accum_y = 0.0f;
        }
    }
    ImGui::Checkbox("Highlight Disoccluded Edges (Magenta)", &g_cfg.highlight_oob);
    if (ImGui::Button("Reset Debug View")) {
        g_cfg.zoom_out = 1.0f;
        g_cfg.freeze_frame = false;
        g_cfg.highlight_oob = false;
        g_d3d.has_frozen_frame = false;
    }

    ImGui::Separator();
    ImGui::TextColored(ImVec4(0.35f, 0.85f, 0.95f, 1.0f), "Performance Overlay");
    changed |= ImGui::Checkbox("Show Corner FPS & Frametime HUD", &g_cfg.show_small_hud);
    changed |= ImGui::Checkbox("Show Frametime (ms) Graph", &g_cfg.show_frametime_graph);

    if (changed) {
        SaveAddonConfig(runtime);
    }
}

// Always-on lightweight corner Performance & Frametime (ms) HUD
void DrawCornerHud(reshade::api::effect_runtime*) {
    if (!g_cfg.show_small_hud) return;

    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                             ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                             ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoMove;

    ImGui::SetNextWindowPos(ImVec2(16.0f, 16.0f), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.78f);

    if (ImGui::Begin("##OpenWarpHUD", nullptr, flags)) {
        ImGui::TextColored(ImVec4(0.90f, 0.74f, 0.38f, 1.0f), "OPENWARP");
        ImGui::SameLine();
        if (g_cfg.enabled)
            ImGui::TextColored(ImVec4(0.20f, 0.90f, 0.45f, 1.0f), "ON (F10)");
        else
            ImGui::TextColored(ImVec4(0.95f, 0.60f, 0.20f, 1.0f), "OFF (F10)");

        ImGui::Text("FPS: %.0f  |  %.2f ms  (Max: %.1f ms)",
                    g_stats.avg_fps, g_stats.current_ms, g_stats.one_pct_low_ms);
        ImGui::TextDisabled("Warp: (%+.1f, %+.1f) px  |  Ahead: %.2f",
                            g_stats.last_shift_x, g_stats.last_shift_y, g_cfg.draw_ahead);

        if (g_cfg.zoom_out < 0.995f || g_cfg.freeze_frame) {
            ImGui::TextColored(ImVec4(0.35f, 0.85f, 0.95f, 1.0f), "DEBUG: Zoom %.0f%% %s",
                               g_cfg.zoom_out * 100.0f, g_cfg.freeze_frame ? "| FROZEN" : "");
        }

        if (g_cfg.show_frametime_graph) {
            ImGui::PlotLines("##ft", g_stats.frametimes_ms.data(), Telemetry::kHistory,
                             g_stats.cursor, nullptr, 0.0f, 40.0f, ImVec2(240.0f, 42.0f));
        }
    }
    ImGui::End();
}

}  // namespace

extern "C" __declspec(dllexport) const char* NAME = "OpenWarp";
extern "C" __declspec(dllexport) const char* DESCRIPTION =
    "GPU-agnostic DX12 Frame Warp with live Frametime HUD & Zoom-Out Warp Inspector (RTX 20/30/40/50 & AMD).";

BOOL APIENTRY DllMain(HMODULE hModule, DWORD fdwReason, LPVOID) {
    if (fdwReason == DLL_PROCESS_ATTACH) {
        if (!reshade::register_addon(hModule))
            return FALSE;
        g_mouse.Start();
        reshade::register_event<reshade::addon_event::init_effect_runtime>(OnInitRuntime);
        reshade::register_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
        reshade::register_event<reshade::addon_event::reshade_finish_effects>(OnFinishEffects);
        reshade::register_event<reshade::addon_event::reshade_overlay>(DrawCornerHud);
        reshade::register_overlay("OpenWarp", DrawSettingsOverlay);
    } else if (fdwReason == DLL_PROCESS_DETACH) {
        g_mouse.Stop();
        g_d3d.Reset();
        reshade::unregister_addon(hModule);
    }
    return TRUE;
}
