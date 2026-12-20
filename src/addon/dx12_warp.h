#pragma once

#include "settings.h"
#include "../latewarp/latewarp.h"

#include <d3d12.h>
#include <dxgi1_6.h>
#include <string>
#include <wrl/client.h>

namespace openwarp {

// Hybrid DX12 Frame Warp Engine:
//   - Primary backend: Real NVIDIA Reflex 2 (nvngx_latewarp.dll) on RTX 20/30/40/50!
//   - Fallback backend: Open-source HLSL Compute Shader (AMD / Intel / Magenta OOB debug).
class Dx12WarpEngine {
public:
    Dx12WarpEngine() = default;
    ~Dx12WarpEngine() { Reset(); }

    void SetFeatureDirectory(const std::wstring& dir) { feature_dir_ = dir; }

    bool ExecuteOnBackbuffer(ID3D12Device* dev,
                             ID3D12CommandQueue* queue,
                             ID3D12Resource* backbuffer,
                             ID3D12Resource* scene_depth_nullable,
                             float raw_dx,
                             float raw_dy,
                             const AddonSettings& cfg,
                             Telemetry& stats);

    void ClearFrozenState() {
        has_frozen_ = false;
        frozen_accum_x_ = 0.0f;
        frozen_accum_y_ = 0.0f;
    }

    void Reset();

private:
    bool InitPipeline(ID3D12Device* dev, Telemetry& stats);
    bool EnsureTextures(ID3D12Device* dev, ID3D12Resource* bb, Telemetry& stats);
    void InitLatewarpIfAvailable(ID3D12Device* dev, Telemetry& stats);

    static constexpr UINT kRingSize = 3;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> root_sig_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> pso_;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> heap_;
    Microsoft::WRL::ComPtr<ID3D12Resource> src_tex_;
    Microsoft::WRL::ComPtr<ID3D12Resource> dst_uav_;
    Microsoft::WRL::ComPtr<ID3D12Resource> flat_depth_tex_;
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocs_[kRingSize];
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> cmd_list_;
    Microsoft::WRL::ComPtr<ID3D12Fence> fence_;
    HANDLE fence_event_ = nullptr;
    UINT64 fence_vals_[kRingSize]{};
    UINT64 next_fence_ = 1;
    UINT ring_idx_ = 0;

    Latewarp latewarp_;
    bool latewarp_attempted_ = false;
    std::wstring feature_dir_;

    UINT width_ = 0;
    UINT height_ = 0;
    DXGI_FORMAT format_ = DXGI_FORMAT_UNKNOWN;
    bool ready_ = false;
    bool has_frozen_ = false;
    float frozen_accum_x_ = 0.0f;
    float frozen_accum_y_ = 0.0f;
};

}  // namespace openwarp
