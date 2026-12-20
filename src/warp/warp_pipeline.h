#pragma once

#include "../common/config.h"

#include <d3d12.h>
#include <wrl/client.h>

namespace openwarp {

// OpenWarp v0.2 D3D12 Compute Pipeline:
//   1. Captures real game backbuffer into curr_tex_ (keeping prev_tex_ from previous frame)
//   2. Pass 1 (Optical Flow CS): Computes 2D block-matching motion vectors (1/8 res RG16F)
//   3. Pass 2 (MFG + Frame Warp CS): Synthesizes motion-compensated intermediate frames
//      at t in (0, 1] AND applies late-stage Reflex-2-style Frame Warp using fresh mouse deltas.
class WarpPipeline {
public:
    WarpPipeline() = default;
    ~WarpPipeline();

    bool Initialize(ID3D12Device* device, ID3D12CommandQueue* queue);
    void Shutdown();

    // Captures the newly rendered game backbuffer into curr_tex_ and computes motion vectors
    // from prev_tex_ -> curr_tex_. Returns true if prev_tex_ is valid for interpolation.
    bool CaptureAndEstimateMotion(ID3D12Resource* backbuffer);

    // Synthesizes a frame at interpolation factor `alpha` (0 < alpha <= 1.0, where 1.0 = curr_tex_)
    // with late-stage Frame Warp (shift_x, shift_y), and copies it into `target_backbuffer`.
    bool RenderOutputFrame(ID3D12Resource* target_backbuffer,
                           float alpha,
                           float shift_x,
                           float shift_y,
                           UINT base_fps,
                           UINT out_fps,
                           const WarpConfig& cfg);

    // Promotes curr_tex_ -> prev_tex_ after all frames for this cycle are presented.
    void CommitFrameHistory();

    bool HasHistory() const { return has_prev_frame_; }

private:
    bool EnsureResources(ID3D12Resource* backbuffer);
    void WaitForGpu();

    Microsoft::WRL::ComPtr<ID3D12Device> device_;
    Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue_;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> flow_root_sig_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> flow_pso_;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> mfg_root_sig_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> mfg_pso_;

    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> cmd_alloc_;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> cmd_list_;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> srv_uav_heap_;

    // GPU textures:
    // Heap slots:
    //   [0] prev_tex_ (SRV)
    //   [1] curr_tex_ (SRV)
    //   [2] flow_tex_ (SRV - RG16F motion vectors at 1/8 res)
    //   [3] flow_tex_ (UAV)
    //   [4] out_uav_  (UAV - full res synthesized + warped output)
    Microsoft::WRL::ComPtr<ID3D12Resource> prev_tex_;
    Microsoft::WRL::ComPtr<ID3D12Resource> curr_tex_;
    Microsoft::WRL::ComPtr<ID3D12Resource> flow_tex_;
    Microsoft::WRL::ComPtr<ID3D12Resource> out_uav_;

    Microsoft::WRL::ComPtr<ID3D12Fence> fence_;
    HANDLE fence_event_ = nullptr;
    UINT64 fence_value_ = 0;

    UINT width_ = 0;
    UINT height_ = 0;
    UINT flow_w_ = 0;
    UINT flow_h_ = 0;
    DXGI_FORMAT format_ = DXGI_FORMAT_UNKNOWN;
    bool initialized_ = false;
    bool has_prev_frame_ = false;
};

}  // namespace openwarp
