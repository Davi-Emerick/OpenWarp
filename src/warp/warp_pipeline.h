#pragma once

#include "../common/config.h"

#include <d3d12.h>
#include <wrl/client.h>

namespace openwarp {

// Self-contained D3D12 Compute Pipeline that intercepts a swapchain backbuffer
// right before Present(), runs the HLSL Frame Warp compute shader, and writes
// the warped result back to the backbuffer.
class WarpPipeline {
public:
    WarpPipeline() = default;
    ~WarpPipeline();

    bool Initialize(ID3D12Device* device, ID3D12CommandQueue* queue);
    void Shutdown();

    // Runs Frame Warp on the given backbuffer (assumed in D3D12_RESOURCE_STATE_PRESENT).
    bool Execute(ID3D12Resource* backbuffer, float shift_x, float shift_y, const WarpConfig& cfg);

private:
    bool EnsureResources(ID3D12Resource* backbuffer);
    void WaitForGpu();

    Microsoft::WRL::ComPtr<ID3D12Device> device_;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue_;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> root_sig_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> pso_;
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> cmd_alloc_;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> cmd_list_;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> srv_uav_heap_;
    Microsoft::WRL::ComPtr<ID3D12Resource> src_copy_;
    Microsoft::WRL::ComPtr<ID3D12Resource> dst_uav_;
    Microsoft::WRL::ComPtr<ID3D12Fence> fence_;
    HANDLE fence_event_ = nullptr;
    UINT64 fence_value_ = 0;

    UINT width_ = 0;
    UINT height_ = 0;
    DXGI_FORMAT format_ = DXGI_FORMAT_UNKNOWN;
    bool initialized_ = false;
};

}  // namespace openwarp
