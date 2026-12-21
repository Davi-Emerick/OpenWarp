#pragma once
// Thin wrapper around NVIDIA Reflex 2 Frame Warp ("Latewarp"), called directly through NGX on D3D12.
// (From reflex2-warp-lab, cut down to what the add-on uses.)
//
// Frame Warp ships as nvngx_latewarp.dll and is NGX feature id 15 (NVSDK_NGX_Feature_Reserved15).
// The parameter names are the ones the runtime itself looks up.
//
// Matrices are 16 floats, row-major, row-vector convention:
//   clip = worldPos * WorldToView * ViewToClip
#include <d3d12.h>
#include <cstdint>
#include <string>

struct NVSDK_NGX_Parameter;
struct NVSDK_NGX_Handle;

struct WarpInputs {
    // Inputs must be in NON_PIXEL_SHADER_RESOURCE, output in UNORDERED_ACCESS.
    ID3D12Resource* colour = nullptr;  // the picture to warp
    ID3D12Resource* depth = nullptr;   // device depth (red channel is read raw)
    ID3D12Resource* output = nullptr;  // warped result
    // Optional, both or neither: the picture with the HUD on it and the HUD's own colour and alpha (the same size as
    // `colour`, which is then the picture without the HUD). The runtime then leaves the HUD where it is:
    //   out = backbuffer(here) + (colour(warped from) - colour(here)) * (1 - ui.alpha(here))
    ID3D12Resource* backbuffer = nullptr;
    ID3D12Resource* uiColorAlpha = nullptr;
    // Optional: red above zero marks a pixel the runtime is to leave where it is (Latewarp.NoWarpMask), and the part
    // of that texture that covers the picture.
    ID3D12Resource* noWarpMask = nullptr;
    uint32_t maskWidth = 0, maskHeight = 0;
    uint32_t width = 0, height = 0;            // picture and output
    uint32_t depthWidth = 0, depthHeight = 0;  // the part of the depth texture that holds the frame
    bool depthInverted = false;
    // "rendered" = the camera the picture was drawn with, "target" = the camera to warp to.
    const float* renderedWorldToView = nullptr;
    const float* renderedViewToClip = nullptr;
    const float* targetWorldToView = nullptr;
    const float* targetViewToClip = nullptr;
    // Optional: a 128-byte buffer (Latewarp.MatrixBuffer) the card reads the two cameras from when it runs the warp,
    // in place of the four pointers above: write it with buildMatrixBuffer(), as late as you like.
    ID3D12Resource* matrixBuffer = nullptr;
};

class Latewarp {
public:
    // featureDir: folder that contains nvngx_latewarp.dll. logDir: writable folder for NGX logs.
    bool init(ID3D12Device* device, const std::wstring& featureDir, const std::wstring& logDir);
    // Records one evaluation into `list`. NGX replaces the descriptor heaps on the command list.
    bool evaluate(ID3D12GraphicsCommandList* list, const WarpInputs& in);
    void releaseFeature();  // caller must make sure the GPU is idle
    // The 32 floats of Latewarp.MatrixBuffer: [0..15] M = target clip -> rendered clip, [16..31] inverse(M).
    static void buildMatrixBuffer(float out[32], const float* targetWorldToView, const float* targetViewToClip,
                                  const float* renderedWorldToView, const float* renderedViewToClip);

    bool ready() const { return supported_; }
    bool tried() const { return tried_; }
    const std::string& status() const { return status_; }
    uint32_t lastResult() const { return lastResult_; }

private:
    bool check(uint32_t result, const char* what);
    ID3D12Device* device_ = nullptr;
    NVSDK_NGX_Parameter* params_ = nullptr;
    NVSDK_NGX_Handle* feature_ = nullptr;
    uint32_t width_ = 0, height_ = 0, frameId_ = 0, lastResult_ = 0;
    bool tried_ = false, supported_ = false;
    float mats_[4][16] = {};
    std::string status_ = "not initialised";
};

void logf(const char* fmt, ...);
