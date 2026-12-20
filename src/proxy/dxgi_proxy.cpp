#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <mutex>
#include <string>

#include "../common/config.h"
#include "../common/logger.h"
#include "../input/raw_mouse.h"
#include "../warp/warp_pipeline.h"

namespace openwarp {

namespace {

HMODULE g_real_dxgi = nullptr;
std::once_flag g_init_once;
WarpConfig g_config;
RawMouseTracker g_mouse;
std::wstring g_module_dir;

using PFN_CreateDXGIFactory = HRESULT(WINAPI*)(REFIID, void**);
using PFN_CreateDXGIFactory1 = HRESULT(WINAPI*)(REFIID, void**);
using PFN_CreateDXGIFactory2 = HRESULT(WINAPI*)(UINT, REFIID, void**);
using PFN_DXGIDeclareAdapterRemovalSupport = HRESULT(WINAPI*)();
using PFN_DXGIGetDebugInterface1 = HRESULT(WINAPI*)(UINT, REFIID, void**);

PFN_CreateDXGIFactory g_CreateDXGIFactory = nullptr;
PFN_CreateDXGIFactory1 g_CreateDXGIFactory1 = nullptr;
PFN_CreateDXGIFactory2 g_CreateDXGIFactory2 = nullptr;
PFN_DXGIDeclareAdapterRemovalSupport g_DXGIDeclareAdapterRemovalSupport = nullptr;
PFN_DXGIGetDebugInterface1 g_DXGIGetDebugInterface1 = nullptr;

std::wstring GetCurrentModuleDir(HMODULE mod) {
    wchar_t buf[MAX_PATH]{};
    GetModuleFileNameW(mod, buf, MAX_PATH);
    std::wstring full(buf);
    auto slash = full.find_last_of(L"\\/");
    return (slash != std::wstring::npos) ? full.substr(0, slash) : L".";
}

void EnsureRealDxgiLoaded() {
    std::call_once(g_init_once, []() {
        wchar_t sys_dir[MAX_PATH]{};
        GetSystemDirectoryW(sys_dir, MAX_PATH);
        std::wstring real_path = std::wstring(sys_dir) + L"\\dxgi.dll";
        g_real_dxgi = LoadLibraryW(real_path.c_str());

        if (g_real_dxgi) {
            g_CreateDXGIFactory = reinterpret_cast<PFN_CreateDXGIFactory>(
                GetProcAddress(g_real_dxgi, "CreateDXGIFactory"));
            g_CreateDXGIFactory1 = reinterpret_cast<PFN_CreateDXGIFactory1>(
                GetProcAddress(g_real_dxgi, "CreateDXGIFactory1"));
            g_CreateDXGIFactory2 = reinterpret_cast<PFN_CreateDXGIFactory2>(
                GetProcAddress(g_real_dxgi, "CreateDXGIFactory2"));
            g_DXGIDeclareAdapterRemovalSupport = reinterpret_cast<PFN_DXGIDeclareAdapterRemovalSupport>(
                GetProcAddress(g_real_dxgi, "DXGIDeclareAdapterRemovalSupport"));
            g_DXGIGetDebugInterface1 = reinterpret_cast<PFN_DXGIGetDebugInterface1>(
                GetProcAddress(g_real_dxgi, "DXGIGetDebugInterface1"));
        }

        g_config = LoadConfig(g_module_dir);
        Logger::Init(g_module_dir, g_config.verbose_logging);
        Logger::Info("OpenWarp dxgi.dll proxy loaded. Real System32\\dxgi.dll = " +
                     std::string(g_real_dxgi ? "OK" : "FAILED"));
        g_mouse.Start();
    });
}

void PollHotkeys() {
    static bool prev_f9 = false;
    static bool prev_f10 = false;
    static bool prev_pgup = false;
    static bool prev_pgdn = false;

    bool f9 = (GetAsyncKeyState(VK_F9) & 0x8000) != 0;
    bool f10 = (GetAsyncKeyState(VK_F10) & 0x8000) != 0;
    bool pgup = (GetAsyncKeyState(VK_PRIOR) & 0x8000) != 0;
    bool pgdn = (GetAsyncKeyState(VK_NEXT) & 0x8000) != 0;

    if (f9 && !prev_f9) {
        g_config.enabled = !g_config.enabled;
        Logger::Info(std::string("Hotkey F9 -> Frame Warp ") + (g_config.enabled ? "ENABLED" : "PAUSED"));
    }
    if (f10 && !prev_f10) {
        g_config.status_indicator = !g_config.status_indicator;
        Logger::Info(std::string("Hotkey F10 -> Status Indicator ") +
                     (g_config.status_indicator ? "ON" : "OFF"));
    }
    if (pgup && !prev_pgup) {
        g_config.sensitivity_x = std::min(5.0f, g_config.sensitivity_x + 0.1f);
        g_config.sensitivity_y = g_config.sensitivity_x;
        Logger::Info("Hotkey PageUp -> sensitivity = " + std::to_string(g_config.sensitivity_x));
    }
    if (pgdn && !prev_pgdn) {
        g_config.sensitivity_x = std::max(0.05f, g_config.sensitivity_x - 0.1f);
        g_config.sensitivity_y = g_config.sensitivity_x;
        Logger::Info("Hotkey PageDown -> sensitivity = " + std::to_string(g_config.sensitivity_x));
    }

    prev_f9 = f9;
    prev_f10 = f10;
    prev_pgup = pgup;
    prev_pgdn = pgdn;
}

// COM wrapper around IDXGISwapChain4 that executes Frame Warp right before Present()
class OpenWarpSwapChain final : public IDXGISwapChain4 {
public:
    OpenWarpSwapChain(IDXGISwapChain* real, ID3D12CommandQueue* queue)
        : real_(real), queue_(queue) {
        if (real_) real_->AddRef();
        if (queue_) {
            queue_->AddRef();
            real_->QueryInterface(IID_PPV_ARGS(&sc3_));
            real_->QueryInterface(IID_PPV_ARGS(&sc4_));
            Microsoft::WRL::ComPtr<ID3D12Device> device;
            if (SUCCEEDED(queue_->GetDevice(IID_PPV_ARGS(&device)))) {
                pipeline_.Initialize(device.Get(), queue_);
            }
        }
        Logger::Info("OpenWarpSwapChain attached to DX12 swapchain.");
    }

    ~OpenWarpSwapChain() {
        pipeline_.Shutdown();
        sc4_.Reset();
        sc3_.Reset();
        if (queue_) queue_->Release();
        if (real_) real_->Release();
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override {
        if (!ppvObject) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IDXGIObject) ||
            riid == __uuidof(IDXGIDeviceSubObject) || riid == __uuidof(IDXGISwapChain) ||
            riid == __uuidof(IDXGISwapChain1) || riid == __uuidof(IDXGISwapChain2) ||
            riid == __uuidof(IDXGISwapChain3) || riid == __uuidof(IDXGISwapChain4)) {
            if (riid == __uuidof(IDXGISwapChain3) && !sc3_) return E_NOINTERFACE;
            if (riid == __uuidof(IDXGISwapChain4) && !sc4_) return E_NOINTERFACE;
            AddRef();
            *ppvObject = this;
            return S_OK;
        }
        return real_->QueryInterface(riid, ppvObject);
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_count_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --ref_count_;
        if (r == 0) delete this;
        return r;
    }

    // IDXGIObject
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID n, UINT s, const void* d) override { return real_->SetPrivateData(n, s, d); }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID n, const IUnknown* u) override { return real_->SetPrivateDataInterface(n, u); }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID n, UINT* s, void* d) override { return real_->GetPrivateData(n, s, d); }
    HRESULT STDMETHODCALLTYPE GetParent(REFIID riid, void** p) override { return real_->GetParent(riid, p); }

    // IDXGIDeviceSubObject
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID riid, void** d) override { return real_->GetDevice(riid, d); }

    // IDXGISwapChain
    HRESULT STDMETHODCALLTYPE Present(UINT SyncInterval, UINT Flags) override {
        if ((Flags & DXGI_PRESENT_TEST) == 0) {
            ApplyFrameWarp();
        }
        return real_->Present(SyncInterval, Flags);
    }

    HRESULT STDMETHODCALLTYPE GetBuffer(UINT Buffer, REFIID riid, void** ppSurface) override {
        return real_->GetBuffer(Buffer, riid, ppSurface);
    }
    HRESULT STDMETHODCALLTYPE SetFullscreenState(BOOL Fullscreen, IDXGIOutput* pTarget) override {
        return real_->SetFullscreenState(Fullscreen, pTarget);
    }
    HRESULT STDMETHODCALLTYPE GetFullscreenState(BOOL* pFullscreen, IDXGIOutput** ppTarget) override {
        return real_->GetFullscreenState(pFullscreen, ppTarget);
    }
    HRESULT STDMETHODCALLTYPE GetDesc(DXGI_SWAP_CHAIN_DESC* pDesc) override { return real_->GetDesc(pDesc); }
    HRESULT STDMETHODCALLTYPE ResizeBuffers(UINT BufferCount, UINT Width, UINT Height, DXGI_FORMAT NewFormat, UINT SwapChainFlags) override {
        return real_->ResizeBuffers(BufferCount, Width, Height, NewFormat, SwapChainFlags);
    }
    HRESULT STDMETHODCALLTYPE ResizeTarget(const DXGI_MODE_DESC* pNewTargetParameters) override {
        return real_->ResizeTarget(pNewTargetParameters);
    }
    HRESULT STDMETHODCALLTYPE GetContainingOutput(IDXGIOutput** ppOutput) override { return real_->GetContainingOutput(ppOutput); }
    HRESULT STDMETHODCALLTYPE GetFrameStatistics(DXGI_FRAME_STATISTICS* pStats) override { return real_->GetFrameStatistics(pStats); }
    HRESULT STDMETHODCALLTYPE GetLastPresentCount(UINT* pLastPresentCount) override { return real_->GetLastPresentCount(pLastPresentCount); }

    // IDXGISwapChain1
    HRESULT STDMETHODCALLTYPE GetDesc1(DXGI_SWAP_CHAIN_DESC1* pDesc) override { return sc3_->GetDesc1(pDesc); }
    HRESULT STDMETHODCALLTYPE GetFullscreenDesc(DXGI_SWAP_CHAIN_FULLSCREEN_DESC* pDesc) override { return sc3_->GetFullscreenDesc(pDesc); }
    HRESULT STDMETHODCALLTYPE GetHwnd(HWND* pHwnd) override { return sc3_->GetHwnd(pHwnd); }
    HRESULT STDMETHODCALLTYPE GetCoreWindow(REFIID refiid, void** ppUnk) override { return sc3_->GetCoreWindow(refiid, ppUnk); }
    HRESULT STDMETHODCALLTYPE Present1(UINT SyncInterval, UINT PresentFlags, const DXGI_PRESENT_PARAMETERS* pPresentParameters) override {
        if ((PresentFlags & DXGI_PRESENT_TEST) == 0) {
            ApplyFrameWarp();
        }
        return sc3_->Present1(SyncInterval, PresentFlags, pPresentParameters);
    }
    BOOL STDMETHODCALLTYPE IsTemporaryMonoSupported() override { return sc3_->IsTemporaryMonoSupported(); }
    HRESULT STDMETHODCALLTYPE GetRestrictToOutput(IDXGIOutput** ppRestrictToOutput) override { return sc3_->GetRestrictToOutput(ppRestrictToOutput); }
    HRESULT STDMETHODCALLTYPE SetBackgroundColor(const DXGI_RGBA* pColor) override { return sc3_->SetBackgroundColor(pColor); }
    HRESULT STDMETHODCALLTYPE GetBackgroundColor(DXGI_RGBA* pColor) override { return sc3_->GetBackgroundColor(pColor); }
    HRESULT STDMETHODCALLTYPE SetRotation(DXGI_MODE_ROTATION Rotation) override { return sc3_->SetRotation(Rotation); }
    HRESULT STDMETHODCALLTYPE GetRotation(DXGI_MODE_ROTATION* pRotation) override { return sc3_->GetRotation(pRotation); }

    // IDXGISwapChain2
    HRESULT STDMETHODCALLTYPE SetSourceSize(UINT Width, UINT Height) override { return sc3_->SetSourceSize(Width, Height); }
    HRESULT STDMETHODCALLTYPE GetSourceSize(UINT* pWidth, UINT* pHeight) override { return sc3_->GetSourceSize(pWidth, pHeight); }
    HRESULT STDMETHODCALLTYPE SetMaximumFrameLatency(UINT MaxLatency) override { return sc3_->SetMaximumFrameLatency(MaxLatency); }
    HRESULT STDMETHODCALLTYPE GetMaximumFrameLatency(UINT* pMaxLatency) override { return sc3_->GetMaximumFrameLatency(pMaxLatency); }
    HANDLE STDMETHODCALLTYPE GetFrameLatencyWaitableObject() override { return sc3_->GetFrameLatencyWaitableObject(); }
    HRESULT STDMETHODCALLTYPE SetMatrixTransform(const DXGI_MATRIX_3X2_F* pMatrix) override { return sc3_->SetMatrixTransform(pMatrix); }
    HRESULT STDMETHODCALLTYPE GetMatrixTransform(DXGI_MATRIX_3X2_F* pMatrix) override { return sc3_->GetMatrixTransform(pMatrix); }

    // IDXGISwapChain3
    UINT STDMETHODCALLTYPE GetCurrentBackBufferIndex() override { return sc3_->GetCurrentBackBufferIndex(); }
    HRESULT STDMETHODCALLTYPE CheckColorSpaceSupport(DXGI_COLOR_SPACE_TYPE ColorSpace, UINT* pColorSpaceSupport) override {
        return sc3_->CheckColorSpaceSupport(ColorSpace, pColorSpaceSupport);
    }
    HRESULT STDMETHODCALLTYPE SetColorSpace1(DXGI_COLOR_SPACE_TYPE ColorSpace) override { return sc3_->SetColorSpace1(ColorSpace); }
    HRESULT STDMETHODCALLTYPE ResizeBuffers1(UINT BufferCount, UINT Width, UINT Height, DXGI_FORMAT Format, UINT SwapChainFlags, const UINT* pCreationNodeMask, IUnknown* const* ppPresentQueue) override {
        return sc3_->ResizeBuffers1(BufferCount, Width, Height, Format, SwapChainFlags, pCreationNodeMask, ppPresentQueue);
    }

    // IDXGISwapChain4
    HRESULT STDMETHODCALLTYPE SetHDRMetaData(DXGI_HDR_METADATA_TYPE Type, UINT Size, void* pMetaData) override {
        return sc4_ ? sc4_->SetHDRMetaData(Type, Size, pMetaData) : E_NOINTERFACE;
    }

private:
    void ApplyFrameWarp() {
        PollHotkeys();
        MouseDelta delta = g_mouse.ConsumeDelta();
        if (!sc3_) return;

        float sx = std::clamp(delta.dx * g_config.sensitivity_x, -g_config.max_warp_pixels, g_config.max_warp_pixels);
        float sy = std::clamp(delta.dy * g_config.sensitivity_y * (g_config.invert_y ? -1.0f : 1.0f),
                              -g_config.max_warp_pixels, g_config.max_warp_pixels);

        UINT idx = sc3_->GetCurrentBackBufferIndex();
        Microsoft::WRL::ComPtr<ID3D12Resource> backbuffer;
        if (SUCCEEDED(sc3_->GetBuffer(idx, IID_PPV_ARGS(&backbuffer)))) {
            pipeline_.Execute(backbuffer.Get(), sx, sy, g_config);
        }
    }

    std::atomic<ULONG> ref_count_{1};
    IDXGISwapChain* real_ = nullptr;
    Microsoft::WRL::ComPtr<IDXGISwapChain3> sc3_;
    Microsoft::WRL::ComPtr<IDXGISwapChain4> sc4_;
    ID3D12CommandQueue* queue_ = nullptr;
    WarpPipeline pipeline_;
};

// COM wrapper around IDXGIFactory7 to intercept DX12 SwapChain creation
class OpenWarpFactory final : public IDXGIFactory7 {
public:
    explicit OpenWarpFactory(IDXGIFactory* real) : real_(real) {
        if (real_) {
            real_->AddRef();
            real_->QueryInterface(IID_PPV_ARGS(&f2_));
            real_->QueryInterface(IID_PPV_ARGS(&f4_));
            real_->QueryInterface(IID_PPV_ARGS(&f6_));
            real_->QueryInterface(IID_PPV_ARGS(&f7_));
        }
    }

    ~OpenWarpFactory() {
        f7_.Reset();
        f6_.Reset();
        f4_.Reset();
        f2_.Reset();
        if (real_) real_->Release();
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override {
        if (!ppvObject) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IDXGIObject) ||
            riid == __uuidof(IDXGIFactory) || riid == __uuidof(IDXGIFactory1) ||
            riid == __uuidof(IDXGIFactory2) || riid == __uuidof(IDXGIFactory3) ||
            riid == __uuidof(IDXGIFactory4) || riid == __uuidof(IDXGIFactory5) ||
            riid == __uuidof(IDXGIFactory6) || riid == __uuidof(IDXGIFactory7)) {
            if (riid == __uuidof(IDXGIFactory2) && !f2_) return E_NOINTERFACE;
            if (riid == __uuidof(IDXGIFactory4) && !f4_) return E_NOINTERFACE;
            if (riid == __uuidof(IDXGIFactory6) && !f6_) return E_NOINTERFACE;
            if (riid == __uuidof(IDXGIFactory7) && !f7_) return E_NOINTERFACE;
            AddRef();
            *ppvObject = this;
            return S_OK;
        }
        return real_->QueryInterface(riid, ppvObject);
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++ref_count_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --ref_count_;
        if (r == 0) delete this;
        return r;
    }

    // IDXGIObject
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID n, UINT s, const void* d) override { return real_->SetPrivateData(n, s, d); }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID n, const IUnknown* u) override { return real_->SetPrivateDataInterface(n, u); }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID n, UINT* s, void* d) override { return real_->GetPrivateData(n, s, d); }
    HRESULT STDMETHODCALLTYPE GetParent(REFIID riid, void** p) override { return real_->GetParent(riid, p); }

    // IDXGIFactory
    HRESULT STDMETHODCALLTYPE EnumAdapters(UINT Adapter, IDXGIAdapter** ppAdapter) override { return real_->EnumAdapters(Adapter, ppAdapter); }
    HRESULT STDMETHODCALLTYPE MakeWindowAssociation(HWND WindowHandle, UINT Flags) override { return real_->MakeWindowAssociation(WindowHandle, Flags); }
    HRESULT STDMETHODCALLTYPE GetWindowAssociation(HWND* pWindowHandle) override { return real_->GetWindowAssociation(pWindowHandle); }
    HRESULT STDMETHODCALLTYPE CreateSwapChain(IUnknown* pDevice, DXGI_SWAP_CHAIN_DESC* pDesc, IDXGISwapChain** ppSwapChain) override {
        HRESULT hr = real_->CreateSwapChain(pDevice, pDesc, ppSwapChain);
        if (SUCCEEDED(hr) && ppSwapChain && *ppSwapChain && pDevice) {
            Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
            if (SUCCEEDED(pDevice->QueryInterface(IID_PPV_ARGS(&queue)))) {
                auto* wrapped = new OpenWarpSwapChain(*ppSwapChain, queue.Get());
                (*ppSwapChain)->Release();
                *ppSwapChain = wrapped;
            }
        }
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CreateSoftwareAdapter(HMODULE Module, IDXGIAdapter** ppAdapter) override { return real_->CreateSoftwareAdapter(Module, ppAdapter); }

    // IDXGIFactory1
    HRESULT STDMETHODCALLTYPE EnumAdapters1(UINT Adapter, IDXGIAdapter1** ppAdapter) override { return f2_->EnumAdapters1(Adapter, ppAdapter); }
    BOOL STDMETHODCALLTYPE IsCurrent() override { return f2_->IsCurrent(); }

    // IDXGIFactory2
    BOOL STDMETHODCALLTYPE IsWindowedStereoEnabled() override { return f2_->IsWindowedStereoEnabled(); }
    HRESULT STDMETHODCALLTYPE CreateSwapChainForHwnd(IUnknown* pDevice, HWND hWnd, const DXGI_SWAP_CHAIN_DESC1* pDesc,
                                                     const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* pFullscreenDesc,
                                                     IDXGIOutput* pRestrictToOutput, IDXGISwapChain1** ppSwapChain) override {
        HRESULT hr = f2_->CreateSwapChainForHwnd(pDevice, hWnd, pDesc, pFullscreenDesc, pRestrictToOutput, ppSwapChain);
        if (SUCCEEDED(hr) && ppSwapChain && *ppSwapChain && pDevice) {
            Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue;
            if (SUCCEEDED(pDevice->QueryInterface(IID_PPV_ARGS(&queue)))) {
                auto* wrapped = new OpenWarpSwapChain(*ppSwapChain, queue.Get());
                (*ppSwapChain)->Release();
                *ppSwapChain = wrapped;
            }
        }
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CreateSwapChainForCoreWindow(IUnknown* pDevice, IUnknown* pWindow, const DXGI_SWAP_CHAIN_DESC1* pDesc,
                                                           IDXGIOutput* pRestrictToOutput, IDXGISwapChain1** ppSwapChain) override {
        return f2_->CreateSwapChainForCoreWindow(pDevice, pWindow, pDesc, pRestrictToOutput, ppSwapChain);
    }
    HRESULT STDMETHODCALLTYPE GetSharedResourceAdapterLuid(HANDLE hResource, LUID* pLuid) override { return f2_->GetSharedResourceAdapterLuid(hResource, pLuid); }
    HRESULT STDMETHODCALLTYPE RegisterStereoStatusWindow(HWND WindowHandle, UINT wMsg, DWORD* pdwCookie) override { return f2_->RegisterStereoStatusWindow(WindowHandle, wMsg, pdwCookie); }
    HRESULT STDMETHODCALLTYPE RegisterStereoStatusEvent(HANDLE hEvent, DWORD* pdwCookie) override { return f2_->RegisterStereoStatusEvent(hEvent, pdwCookie); }
    void STDMETHODCALLTYPE UnregisterStereoStatus(DWORD dwCookie) override { f2_->UnregisterStereoStatus(dwCookie); }
    HRESULT STDMETHODCALLTYPE RegisterOcclusionStatusWindow(HWND WindowHandle, UINT wMsg, DWORD* pdwCookie) override { return f2_->RegisterOcclusionStatusWindow(WindowHandle, wMsg, pdwCookie); }
    HRESULT STDMETHODCALLTYPE RegisterOcclusionStatusEvent(HANDLE hEvent, DWORD* pdwCookie) override { return f2_->RegisterOcclusionStatusEvent(hEvent, pdwCookie); }
    void STDMETHODCALLTYPE UnregisterOcclusionStatus(DWORD dwCookie) override { f2_->UnregisterOcclusionStatus(dwCookie); }
    HRESULT STDMETHODCALLTYPE CreateSwapChainForComposition(IUnknown* pDevice, const DXGI_SWAP_CHAIN_DESC1* pDesc,
                                                            IDXGIOutput* pRestrictToOutput, IDXGISwapChain1** ppSwapChain) override {
        return f2_->CreateSwapChainForComposition(pDevice, pDesc, pRestrictToOutput, ppSwapChain);
    }

    // IDXGIFactory3
    UINT STDMETHODCALLTYPE GetCreationFlags() override { return f4_->GetCreationFlags(); }

    // IDXGIFactory4
    HRESULT STDMETHODCALLTYPE EnumAdapterByLuid(LUID AdapterLuid, REFIID riid, void** ppvAdapter) override { return f4_->EnumAdapterByLuid(AdapterLuid, riid, ppvAdapter); }
    HRESULT STDMETHODCALLTYPE EnumWarpAdapter(REFIID riid, void** ppvAdapter) override { return f4_->EnumWarpAdapter(riid, ppvAdapter); }

    // IDXGIFactory5
    HRESULT STDMETHODCALLTYPE CheckFeatureSupport(DXGI_FEATURE Feature, void* pFeatureSupportData, UINT FeatureSupportDataSize) override {
        Microsoft::WRL::ComPtr<IDXGIFactory5> f5;
        if (SUCCEEDED(real_->QueryInterface(IID_PPV_ARGS(&f5)))) {
            return f5->CheckFeatureSupport(Feature, pFeatureSupportData, FeatureSupportDataSize);
        }
        return E_NOINTERFACE;
    }

    // IDXGIFactory6
    HRESULT STDMETHODCALLTYPE EnumAdapterByGpuPreference(UINT Adapter, DXGI_GPU_PREFERENCE GpuPreference, REFIID riid, void** ppvAdapter) override {
        return f6_ ? f6_->EnumAdapterByGpuPreference(Adapter, GpuPreference, riid, ppvAdapter) : E_NOINTERFACE;
    }

    // IDXGIFactory7
    HRESULT STDMETHODCALLTYPE RegisterAdaptersChangedEvent(HANDLE hEvent, DWORD* pdwCookie) override {
        return f7_ ? f7_->RegisterAdaptersChangedEvent(hEvent, pdwCookie) : E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE UnregisterAdaptersChangedEvent(DWORD dwCookie) override {
        return f7_ ? f7_->UnregisterAdaptersChangedEvent(dwCookie) : E_NOINTERFACE;
    }

private:
    std::atomic<ULONG> ref_count_{1};
    IDXGIFactory* real_ = nullptr;
    Microsoft::WRL::ComPtr<IDXGIFactory2> f2_;
    Microsoft::WRL::ComPtr<IDXGIFactory4> f4_;
    Microsoft::WRL::ComPtr<IDXGIFactory6> f6_;
    Microsoft::WRL::ComPtr<IDXGIFactory7> f7_;
};

HRESULT WrapFactoryIfRequested(HRESULT hr, REFIID riid, void** ppFactory) {
    if (FAILED(hr) || !ppFactory || !*ppFactory) return hr;
    IUnknown* unk = static_cast<IUnknown*>(*ppFactory);
    Microsoft::WRL::ComPtr<IDXGIFactory> base;
    if (SUCCEEDED(unk->QueryInterface(IID_PPV_ARGS(&base)))) {
        auto* wrapped = new OpenWarpFactory(base.Get());
        void* out = nullptr;
        if (SUCCEEDED(wrapped->QueryInterface(riid, &out))) {
            unk->Release();
            wrapped->Release();
            *ppFactory = out;
        } else {
            wrapped->Release();
        }
    }
    return hr;
}

}  // namespace
}  // namespace openwarp

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hinst);
        openwarp::g_module_dir = openwarp::GetCurrentModuleDir(hinst);
    } else if (reason == DLL_PROCESS_DETACH) {
        openwarp::g_mouse.Stop();
        openwarp::Logger::Shutdown();
    }
    return TRUE;
}

extern "C" {

HRESULT WINAPI CreateDXGIFactory(REFIID riid, void** ppFactory) {
    openwarp::EnsureRealDxgiLoaded();
    if (!openwarp::g_CreateDXGIFactory) return E_FAIL;
    return openwarp::WrapFactoryIfRequested(openwarp::g_CreateDXGIFactory(riid, ppFactory), riid, ppFactory);
}

HRESULT WINAPI CreateDXGIFactory1(REFIID riid, void** ppFactory) {
    openwarp::EnsureRealDxgiLoaded();
    if (!openwarp::g_CreateDXGIFactory1) return E_FAIL;
    return openwarp::WrapFactoryIfRequested(openwarp::g_CreateDXGIFactory1(riid, ppFactory), riid, ppFactory);
}

HRESULT WINAPI CreateDXGIFactory2(UINT Flags, REFIID riid, void** ppFactory) {
    openwarp::EnsureRealDxgiLoaded();
    if (!openwarp::g_CreateDXGIFactory2) return E_FAIL;
    return openwarp::WrapFactoryIfRequested(openwarp::g_CreateDXGIFactory2(Flags, riid, ppFactory), riid, ppFactory);
}

HRESULT WINAPI DXGIDeclareAdapterRemovalSupport() {
    openwarp::EnsureRealDxgiLoaded();
    return openwarp::g_DXGIDeclareAdapterRemovalSupport ? openwarp::g_DXGIDeclareAdapterRemovalSupport() : S_OK;
}

HRESULT WINAPI DXGIGetDebugInterface1(UINT Flags, REFIID riid, void** pDebug) {
    openwarp::EnsureRealDxgiLoaded();
    return openwarp::g_DXGIGetDebugInterface1 ? openwarp::g_DXGIGetDebugInterface1(Flags, riid, pDebug) : E_NOINTERFACE;
}

}  // extern "C"
