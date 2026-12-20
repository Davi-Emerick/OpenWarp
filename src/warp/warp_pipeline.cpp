#include "warp_pipeline.h"

#include "../common/logger.h"

#include <cmath>
#include <d3dcompiler.h>
#include <string>

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "d3dcompiler.lib")

namespace openwarp {

namespace {

constexpr float kPi = 3.14159265359f;

// Embedded copy of warp_shader.hlsl so dxgi.dll works standalone in any game folder
// without requiring external .hlsl files next to the game executable.
const char* kEmbeddedWarpShader = R"HLSL(
cbuffer WarpConstants : register(b0)
{
    uint   gWidth;
    uint   gHeight;
    float  gShiftX;
    float  gShiftY;
    float  gTanHalfFovX;
    float  gTanHalfFovY;
    uint   gEnabled;
    uint   gShowIndicator;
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
        float2 ndc = (pixelPos + 0.5) / dims * 2.0 - 1.0;
        float yawRad = (gShiftX / dims.x) * (2.0 * gTanHalfFovX);
        float pitchRad = (gShiftY / dims.y) * (2.0 * gTanHalfFovY);

        float3 ray = normalize(float3(ndc.x * gTanHalfFovX, ndc.y * gTanHalfFovY, 1.0));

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

        if (outOfBounds)
        {
            float2 edgeDist = max(float2(0.0, 0.0), max(-srcPos, srcPos - (dims - 1.0)));
            float fade = saturate(1.0 - max(edgeDist.x, edgeDist.y) / 48.0);
            float4 blur1 = SampleBilinearClamped(srcPos + float2(4.0, 0.0), dims);
            float4 blur2 = SampleBilinearClamped(srcPos - float2(4.0, 0.0), dims);
            color = lerp((blur1 + blur2) * 0.5, color, fade);
        }
    }

    if (gShowIndicator != 0 && dtid.x >= 12 && dtid.x < 24 && dtid.y >= 12 && dtid.y < 24)
    {
        color = (gEnabled != 0) ? float4(0.13, 0.77, 0.37, 1.0) : float4(0.85, 0.64, 0.20, 1.0);
    }

    gOutputTex[dtid.xy] = color;
}
)HLSL";

struct WarpConstants {
    UINT width;
    UINT height;
    float shift_x;
    float shift_y;
    float tan_half_fov_x;
    float tan_half_fov_y;
    UINT enabled;
    UINT show_indicator;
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

DXGI_FORMAT ToUavCompatible(DXGI_FORMAT fmt) {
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

D3D12_RESOURCE_BARRIER MakeTransition(ID3D12Resource* res,
                                      D3D12_RESOURCE_STATES before,
                                      D3D12_RESOURCE_STATES after) {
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

    // 1. Compile Compute Shader
    Microsoft::WRL::ComPtr<ID3DBlob> cs_blob, err_blob;
    HRESULT hr = D3DCompile(
        kEmbeddedWarpShader, strlen(kEmbeddedWarpShader),
        "warp_shader.hlsl", nullptr, nullptr,
        "CSMain", "cs_5_1", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
        &cs_blob, &err_blob);
    if (FAILED(hr)) {
        std::string err = err_blob ? std::string(static_cast<const char*>(err_blob->GetBufferPointer()),
                                                 err_blob->GetBufferSize())
                                   : "unknown D3DCompile error";
        Logger::Error("WarpPipeline shader compile failed: " + err);
        return false;
    }

    // 2. Root Signature: [0] 8 root 32-bit constants (b0), [1] descriptor table (t0 SRV, u0 UAV)
    D3D12_DESCRIPTOR_RANGE ranges[2]{};
    ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    ranges[0].NumDescriptors = 1;
    ranges[0].BaseShaderRegister = 0;
    ranges[0].OffsetInDescriptorsFromTableStart = 0;

    ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    ranges[1].NumDescriptors = 1;
    ranges[1].BaseShaderRegister = 0;
    ranges[1].OffsetInDescriptorsFromTableStart = 1;

    D3D12_ROOT_PARAMETER params[2]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[0].Constants.ShaderRegister = 0;
    params[0].Constants.Num32BitValues = sizeof(WarpConstants) / 4;
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[1].DescriptorTable.NumDescriptorRanges = 2;
    params[1].DescriptorTable.pDescriptorRanges = ranges;
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_ROOT_SIGNATURE_DESC rs_desc{};
    rs_desc.NumParameters = 2;
    rs_desc.pParameters = params;

    Microsoft::WRL::ComPtr<ID3DBlob> sig_blob;
    hr = D3D12SerializeRootSignature(&rs_desc, D3D_ROOT_SIGNATURE_VERSION_1, &sig_blob, &err_blob);
    if (FAILED(hr)) {
        Logger::Error("WarpPipeline: D3D12SerializeRootSignature failed.");
        return false;
    }

    hr = device_->CreateRootSignature(0, sig_blob->GetBufferPointer(), sig_blob->GetBufferSize(),
                                      IID_PPV_ARGS(&root_sig_));
    if (FAILED(hr)) {
        Logger::Error("WarpPipeline: CreateRootSignature failed.");
        return false;
    }

    // 3. Compute PSO
    D3D12_COMPUTE_PIPELINE_STATE_DESC pso_desc{};
    pso_desc.pRootSignature = root_sig_.Get();
    pso_desc.CS = {cs_blob->GetBufferPointer(), cs_blob->GetBufferSize()};

    hr = device_->CreateComputePipelineState(&pso_desc, IID_PPV_ARGS(&pso_));
    if (FAILED(hr)) {
        Logger::Error("WarpPipeline: CreateComputePipelineState failed.");
        return false;
    }

    // 4. Command Allocator, Command List, Descriptor Heap, Fence
    hr = device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&cmd_alloc_));
    if (FAILED(hr)) return false;

    hr = device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, cmd_alloc_.Get(), pso_.Get(),
                                    IID_PPV_ARGS(&cmd_list_));
    if (FAILED(hr)) return false;
    cmd_list_->Close();

    D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
    heap_desc.NumDescriptors = 2;
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    hr = device_->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&srv_uav_heap_));
    if (FAILED(hr)) return false;

    hr = device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_));
    if (FAILED(hr)) return false;
    fence_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    initialized_ = true;
    Logger::Info("WarpPipeline D3D12 Compute Pipeline initialized successfully.");
    return true;
}

bool WarpPipeline::EnsureResources(ID3D12Resource* backbuffer) {
    D3D12_RESOURCE_DESC bb_desc = backbuffer->GetDesc();
    UINT w = static_cast<UINT>(bb_desc.Width);
    UINT h = bb_desc.Height;
    DXGI_FORMAT fmt = bb_desc.Format;

    if (src_copy_ && dst_uav_ && width_ == w && height_ == h && format_ == fmt) {
        return true;
    }

    WaitForGpu();
    src_copy_.Reset();
    dst_uav_.Reset();

    DXGI_FORMAT res_fmt = ToTypeless(fmt);
    DXGI_FORMAT view_fmt = ToUavCompatible(fmt);

    D3D12_HEAP_PROPERTIES heap_props{};
    heap_props.Type = D3D12_HEAP_TYPE_DEFAULT;

    D3D12_RESOURCE_DESC src_desc = bb_desc;
    src_desc.Format = res_fmt;
    src_desc.Flags = D3D12_RESOURCE_FLAG_NONE;
    src_desc.MipLevels = 1;

    HRESULT hr = device_->CreateCommittedResource(
        &heap_props, D3D12_HEAP_FLAG_NONE, &src_desc,
        D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&src_copy_));
    if (FAILED(hr)) {
        Logger::Error("WarpPipeline: failed to create src_copy_ texture.");
        return false;
    }

    D3D12_RESOURCE_DESC dst_desc = src_desc;
    dst_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

    hr = device_->CreateCommittedResource(
        &heap_props, D3D12_HEAP_FLAG_NONE, &dst_desc,
        D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&dst_uav_));
    if (FAILED(hr)) {
        Logger::Error("WarpPipeline: failed to create dst_uav_ texture.");
        return false;
    }

    UINT inc = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    D3D12_CPU_DESCRIPTOR_HANDLE cpu = srv_uav_heap_->GetCPUDescriptorHandleForHeapStart();

    D3D12_SHADER_RESOURCE_VIEW_DESC srv_desc{};
    srv_desc.Format = view_fmt;
    srv_desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srv_desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv_desc.Texture2D.MipLevels = 1;
    device_->CreateShaderResourceView(src_copy_.Get(), &srv_desc, cpu);

    cpu.ptr += inc;
    D3D12_UNORDERED_ACCESS_VIEW_DESC uav_desc{};
    uav_desc.Format = view_fmt;
    uav_desc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    device_->CreateUnorderedAccessView(dst_uav_.Get(), nullptr, &uav_desc, cpu);

    width_ = w;
    height_ = h;
    format_ = fmt;
    Logger::Info("WarpPipeline allocated " + std::to_string(w) + "x" + std::to_string(h) +
                 " intermediate textures (DXGI_FORMAT=" + std::to_string(static_cast<int>(fmt)) + ").");
    return true;
}

bool WarpPipeline::Execute(ID3D12Resource* backbuffer, float shift_x, float shift_y, const WarpConfig& cfg) {
    if (!initialized_ || !backbuffer) return false;
    if (!EnsureResources(backbuffer)) return false;

    if (FAILED(cmd_alloc_->Reset())) return false;
    if (FAILED(cmd_list_->Reset(cmd_alloc_.Get(), pso_.Get()))) return false;

    // 1. Copy backbuffer (PRESENT -> COPY_SOURCE) into src_copy_ (COPY_DEST)
    auto b1 = MakeTransition(backbuffer, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
    cmd_list_->ResourceBarrier(1, &b1);
    cmd_list_->CopyResource(src_copy_.Get(), backbuffer);

    // 2. Transition src_copy_ to NON_PIXEL_SHADER_RESOURCE
    auto b2 = MakeTransition(src_copy_.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                             D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    cmd_list_->ResourceBarrier(1, &b2);

    // 3. Dispatch Frame Warp Compute Shader
    float fov_x_rad = cfg.fov_degrees * (kPi / 180.0f);
    float tan_half_x = std::tan(fov_x_rad * 0.5f);
    float aspect = static_cast<float>(width_) / static_cast<float>(height_ > 0 ? height_ : 1);
    float tan_half_y = tan_half_x / aspect;

    WarpConstants constants{};
    constants.width = width_;
    constants.height = height_;
    constants.shift_x = shift_x;
    constants.shift_y = shift_y;
    constants.tan_half_fov_x = tan_half_x;
    constants.tan_half_fov_y = tan_half_y;
    constants.enabled = cfg.enabled ? 1u : 0u;
    constants.show_indicator = cfg.status_indicator ? 1u : 0u;

    ID3D12DescriptorHeap* heaps[] = {srv_uav_heap_.Get()};
    cmd_list_->SetDescriptorHeaps(1, heaps);
    cmd_list_->SetComputeRootSignature(root_sig_.Get());
    cmd_list_->SetComputeRoot32BitConstants(0, sizeof(WarpConstants) / 4, &constants, 0);
    cmd_list_->SetComputeRootDescriptorTable(1, srv_uav_heap_->GetGPUDescriptorHandleForHeapStart());

    UINT gx = (width_ + 7) / 8;
    UINT gy = (height_ + 7) / 8;
    cmd_list_->Dispatch(gx, gy, 1);

    // 4. Copy warped dst_uav_ back into backbuffer
    D3D12_RESOURCE_BARRIER post_cs[2] = {
        MakeTransition(dst_uav_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE),
        MakeTransition(backbuffer, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST),
    };
    cmd_list_->ResourceBarrier(2, post_cs);
    cmd_list_->CopyResource(backbuffer, dst_uav_.Get());

    // 5. Restore all states for Present() and next frame
    D3D12_RESOURCE_BARRIER restore[3] = {
        MakeTransition(backbuffer, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT),
        MakeTransition(src_copy_.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST),
        MakeTransition(dst_uav_.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
    };
    cmd_list_->ResourceBarrier(3, restore);

    if (FAILED(cmd_list_->Close())) return false;

    ID3D12CommandList* lists[] = {cmd_list_.Get()};
    queue_->ExecuteCommandLists(1, lists);
    WaitForGpu();
    return true;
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
    dst_uav_.Reset();
    src_copy_.Reset();
    srv_uav_heap_.Reset();
    cmd_list_.Reset();
    cmd_alloc_.Reset();
    pso_.Reset();
    root_sig_.Reset();
    fence_.Reset();
    queue_.Reset();
    device_.Reset();
    initialized_ = false;
}

}  // namespace openwarp
