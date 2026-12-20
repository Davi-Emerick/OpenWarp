#include "dx12_warp.h"

#include <algorithm>
#include <cmath>
#include <d3dcompiler.h>
#include <string>

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "d3dcompiler.lib")

namespace openwarp {

namespace {

constexpr float kPi = 3.14159265359f;

const char* kWarpShaderHLSL = R"HLSL(
cbuffer OpenWarpCB : register(b0)
{
    uint   gWidth;
    uint   gHeight;
    float  gShiftX;
    float  gShiftY;
    float  gTanHalfFovX;
    float  gTanHalfFovY;
    float  gZoomScale;     // 1.0 = fullscreen, 0.5..0.95 = zoom out to inspect edges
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
    bool warpOn = (gFlags & 1u) != 0;
    bool edgeBlur = (gFlags & 2u) != 0;
    bool highlightOob = (gFlags & 4u) != 0;

    float2 ndc = (pixelPos + 0.5) / dims * 2.0 - 1.0;
    float2 zoomedNdc = ndc / max(gZoomScale, 0.40);

    // Draw crisp gold viewport frame when zoomed out so warped boundaries are unmistakable
    if (gZoomScale < 0.995)
    {
        float2 edge = abs(zoomedNdc);
        if ((edge.x > 1.0 && edge.x < 1.007 && edge.y <= 1.007) ||
            (edge.y > 1.0 && edge.y < 1.007 && edge.x <= 1.007))
        {
            gOutputTex[dtid.xy] = float4(0.84, 0.67, 0.30, 1.0);
            return;
        }
        if (edge.x > 1.007 || edge.y > 1.007)
        {
            gOutputTex[dtid.xy] = float4(0.04, 0.05, 0.08, 1.0);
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

    float4 color = SampleBilinear(srcPos, dims);

    if (outOfBounds)
    {
        if (highlightOob)
        {
            color = lerp(color, float4(0.95, 0.14, 0.52, 1.0), 0.78);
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

}  // namespace

bool Dx12WarpEngine::InitPipeline(ID3D12Device* dev, Telemetry& stats) {
    if (ready_) return true;

    Microsoft::WRL::ComPtr<ID3DBlob> cs, err, sig;
    if (FAILED(D3DCompile(kWarpShaderHLSL, strlen(kWarpShaderHLSL), "openwarp_v2.hlsl", nullptr, nullptr,
                          "CSMain", "cs_5_1", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &cs, &err))) {
        stats.gpu_status = "ERROR: HLSL compile failed";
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
    if (FAILED(D3D12SerializeRootSignature(&rs_desc, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &err))) {
        stats.gpu_status = "ERROR: RootSignature serialize failed";
        return false;
    }
    if (FAILED(dev->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&root_sig_)))) {
        stats.gpu_status = "ERROR: CreateRootSignature failed";
        return false;
    }

    D3D12_COMPUTE_PIPELINE_STATE_DESC pso_desc{};
    pso_desc.pRootSignature = root_sig_.Get();
    pso_desc.CS = {cs->GetBufferPointer(), cs->GetBufferSize()};
    if (FAILED(dev->CreateComputePipelineState(&pso_desc, IID_PPV_ARGS(&pso_)))) {
        stats.gpu_status = "ERROR: CreateComputePipelineState failed";
        return false;
    }

    D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 2, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    if (FAILED(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap_)))) {
        stats.gpu_status = "ERROR: CreateDescriptorHeap failed";
        return false;
    }

    for (UINT i = 0; i < kRingSize; ++i) {
        if (FAILED(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocs_[i])))) return false;
        fence_vals_[i] = 0;
    }
    if (FAILED(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocs_[0].Get(), pso_.Get(), IID_PPV_ARGS(&cmd_list_)))) return false;
    cmd_list_->Close();

    if (FAILED(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)))) return false;
    fence_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    ready_ = true;
    return true;
}

bool Dx12WarpEngine::EnsureTextures(ID3D12Device* dev, ID3D12Resource* bb, Telemetry& stats) {
    D3D12_RESOURCE_DESC d = bb->GetDesc();
    UINT w = static_cast<UINT>(d.Width);
    UINT h = d.Height;
    if (src_tex_ && dst_uav_ && width_ == w && height_ == h && format_ == d.Format) {
        return true;
    }

    src_tex_.Reset();
    dst_uav_.Reset();
    ClearFrozenState();

    DXGI_FORMAT res_fmt = ToTypeless(d.Format);
    DXGI_FORMAT view_fmt = ToViewCompatible(d.Format);
    D3D12_HEAP_PROPERTIES hp{D3D12_HEAP_TYPE_DEFAULT};

    D3D12_RESOURCE_DESC sd = d;
    sd.Format = res_fmt;
    sd.MipLevels = 1;
    sd.Flags = D3D12_RESOURCE_FLAG_NONE;
    if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &sd,
                                            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(&src_tex_)))) {
        stats.gpu_status = "ERROR: src_tex creation failed";
        return false;
    }

    D3D12_RESOURCE_DESC ud = sd;
    ud.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &ud,
                                            D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&dst_uav_)))) {
        stats.gpu_status = "ERROR: dst_uav creation failed";
        return false;
    }

    UINT inc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap_->GetCPUDescriptorHandleForHeapStart();

    D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Format = view_fmt;
    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Texture2D.MipLevels = 1;
    dev->CreateShaderResourceView(src_tex_.Get(), &srv, cpu);

    cpu.ptr += inc;
    D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
    uav.Format = view_fmt;
    uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    dev->CreateUnorderedAccessView(dst_uav_.Get(), nullptr, &uav, cpu);

    width_ = w;
    height_ = h;
    format_ = d.Format;
    stats.gpu_status = "ACTIVE (" + std::to_string(w) + "x" + std::to_string(h) + " DX12)";
    return true;
}

bool Dx12WarpEngine::ExecuteOnBackbuffer(ID3D12Device* dev,
                                         ID3D12CommandQueue* queue,
                                         ID3D12Resource* backbuffer,
                                         float raw_dx,
                                         float raw_dy,
                                         const AddonSettings& cfg,
                                         Telemetry& stats) {
    if (!dev || !queue || !backbuffer) return false;
    if (!InitPipeline(dev, stats)) return false;
    if (!EnsureTextures(dev, backbuffer, stats)) return false;

    // Wait only on the allocator from 3 frames ago (already done -> 0.00ms GPU stall!)
    UINT slot = ring_idx_;
    ring_idx_ = (ring_idx_ + 1) % kRingSize;
    if (fence_vals_[slot] != 0 && fence_->GetCompletedValue() < fence_vals_[slot]) {
        fence_->SetEventOnCompletion(fence_vals_[slot], fence_event_);
        WaitForSingleObject(fence_event_, 500);
    }

    if (FAILED(allocs_[slot]->Reset())) return false;
    if (FAILED(cmd_list_->Reset(allocs_[slot].Get(), pso_.Get()))) return false;

    // 1. Copy backbuffer (PRESENT -> COPY_SOURCE) into src_tex_ unless frozen
    if (!cfg.freeze_frame || !has_frozen_) {
        D3D12_RESOURCE_BARRIER pre[2] = {
            Barrier(backbuffer, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE),
            Barrier(src_tex_.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST),
        };
        cmd_list_->ResourceBarrier(2, pre);
        cmd_list_->CopyResource(src_tex_.Get(), backbuffer);

        D3D12_RESOURCE_BARRIER post[2] = {
            Barrier(backbuffer, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST),
            Barrier(src_tex_.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
        };
        cmd_list_->ResourceBarrier(2, post);

        has_frozen_ = true;
        frozen_accum_x_ = 0.0f;
        frozen_accum_y_ = 0.0f;
    } else {
        auto b = Barrier(backbuffer, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
        cmd_list_->ResourceBarrier(1, &b);
    }

    // 2. Compute resolution-normalized warp shift
    float res_scale = static_cast<float>(width_) / 1920.0f;
    float scale_x = cfg.sensitivity_x * cfg.draw_ahead * res_scale;
    float scale_y = cfg.sensitivity_y * cfg.draw_ahead * res_scale * (cfg.invert_y ? -1.0f : 1.0f);

    float sx = 0.0f, sy = 0.0f;
    if (cfg.freeze_frame) {
        frozen_accum_x_ = std::clamp(frozen_accum_x_ + raw_dx * scale_x, -cfg.max_warp_px * 3.0f, cfg.max_warp_px * 3.0f);
        frozen_accum_y_ = std::clamp(frozen_accum_y_ + raw_dy * scale_y, -cfg.max_warp_px * 3.0f, cfg.max_warp_px * 3.0f);
        sx = frozen_accum_x_;
        sy = frozen_accum_y_;
    } else {
        sx = std::clamp(raw_dx * scale_x, -cfg.max_warp_px, cfg.max_warp_px);
        sy = std::clamp(raw_dy * scale_y, -cfg.max_warp_px, cfg.max_warp_px);
    }
    stats.last_shift_x = sx;
    stats.last_shift_y = sy;

    // 3. Dispatch Frame Warp Compute Shader
    float fov_rad = cfg.fov_degrees * (kPi / 180.0f);
    float tan_x = std::tan(fov_rad * 0.5f);
    float aspect = static_cast<float>(width_) / static_cast<float>(height_ > 0 ? height_ : 1);

    OpenWarpCB cb{};
    cb.width = width_;
    cb.height = height_;
    cb.shift_x = sx;
    cb.shift_y = sy;
    cb.tan_half_fov_x = tan_x;
    cb.tan_half_fov_y = tan_x / aspect;
    cb.zoom_scale = cfg.zoom_out;
    cb.flags = (cfg.enabled ? 1u : 0u) | (cfg.edge_blur ? 2u : 0u) | (cfg.highlight_oob ? 4u : 0u);

    ID3D12DescriptorHeap* heaps[] = {heap_.Get()};
    cmd_list_->SetDescriptorHeaps(1, heaps);
    cmd_list_->SetComputeRootSignature(root_sig_.Get());
    cmd_list_->SetComputeRoot32BitConstants(0, sizeof(OpenWarpCB) / 4, &cb, 0);
    cmd_list_->SetComputeRootDescriptorTable(1, heap_->GetGPUDescriptorHandleForHeapStart());
    cmd_list_->Dispatch((width_ + 7) / 8, (height_ + 7) / 8, 1);

    // 4. Copy warped output back to backbuffer and restore states
    auto b_uav = Barrier(dst_uav_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    cmd_list_->ResourceBarrier(1, &b_uav);
    cmd_list_->CopyResource(backbuffer, dst_uav_.Get());

    D3D12_RESOURCE_BARRIER restore[2] = {
        Barrier(backbuffer, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT),
        Barrier(dst_uav_.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
    };
    cmd_list_->ResourceBarrier(2, restore);

    if (FAILED(cmd_list_->Close())) return false;
    ID3D12CommandList* lists[] = {cmd_list_.Get()};
    queue->ExecuteCommandLists(1, lists);
    UINT64 fv = next_fence_++;
    queue->Signal(fence_.Get(), fv);
    fence_vals_[slot] = fv;

    stats.frames_warped++;
    return true;
}

void Dx12WarpEngine::Reset() {
    if (fence_event_) {
        CloseHandle(fence_event_);
        fence_event_ = nullptr;
    }
    fence_.Reset();
    cmd_list_.Reset();
    for (UINT i = 0; i < kRingSize; ++i) {
        allocs_[i].Reset();
        fence_vals_[i] = 0;
    }
    dst_uav_.Reset();
    src_tex_.Reset();
    heap_.Reset();
    pso_.Reset();
    root_sig_.Reset();
    width_ = 0;
    height_ = 0;
    ready_ = false;
    ClearFrozenState();
}

}  // namespace openwarp
