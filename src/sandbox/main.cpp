// OpenWarpSandbox — Lightweight 0.5-second-boot DirectX 12 Test App
// Renders a crisp first-person procedural 3D cyber-grid horizon with mouse-look
// and a toggleable artificial render delay (F8: 0ms / 35ms / 65ms) so you can
// A/B test OpenWarp's dxgi.dll Frame Warp latency reduction instantly!

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <chrono>
#include <cmath>
#include <string>
#include <thread>

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")

using Microsoft::WRL::ComPtr;

namespace {

constexpr UINT kWidth = 1280;
constexpr UINT kHeight = 720;
constexpr UINT kFrameCount = 2;

const char* kSandboxShader = R"HLSL(
cbuffer SceneCB : register(b0)
{
    float gYaw;
    float gPitch;
    float gTime;
    float gAspect;
};

struct VSOut {
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};

VSOut VSMain(uint vid : SV_VertexID)
{
    float2 verts[3] = { float2(-1.0, -1.0), float2(-1.0, 3.0), float2(3.0, -1.0) };
    VSOut o;
    o.pos = float4(verts[vid], 0.0, 1.0);
    o.uv  = verts[vid] * 0.5 + 0.5;
    return o;
}

float4 PSMain(VSOut i) : SV_TARGET
{
    float2 ndc = i.uv * 2.0 - 1.0;
    float3 dir = normalize(float3(ndc.x * gAspect * 0.8, -ndc.y * 0.8, 1.0));

    // Rotate ray by camera pitch & yaw
    float cp = cos(gPitch), sp = sin(gPitch);
    float3 d1 = float3(dir.x, dir.y * cp - dir.z * sp, dir.y * sp + dir.z * cp);
    float cy = cos(gYaw), sy = sin(gYaw);
    float3 r  = float3(d1.x * cy + d1.z * sy, d1.y, -d1.x * sy + d1.z * cy);

    // Sky gradient
    float3 sky = lerp(float3(0.08, 0.10, 0.16), float3(0.02, 0.03, 0.06), saturate(r.y * 2.0 + 0.2));
    float3 col = sky;

    // Procedural ground grid (y = -1.5)
    if (r.y < -0.005)
    {
        float t = -1.5 / r.y;
        float2 p = r.xz * t;
        float2 g = abs(frac(p * 0.5 - 0.5) - 0.5) / max(fwidth(p * 0.5), 0.002);
        float lineVal = 1.0 - min(min(g.x, g.y), 1.0);
        float fog = exp(-t * 0.035);
        float3 gridCol = lerp(float3(0.06, 0.08, 0.12), float3(0.79, 0.64, 0.32), lineVal);
        col = lerp(sky, gridCol, fog);
    }

    // Floating reference pillars at compass directions (great for judging warp smoothness)
    float angle = atan2(r.x, r.z);
    float pillarBand = abs(frac(angle / 0.785398 + 0.5) - 0.5);
    if (pillarBand < 0.045 && abs(r.y) < 0.28)
    {
        float glow = smoothstep(0.045, 0.0, pillarBand);
        col = lerp(col, float3(0.15, 0.82, 0.75), glow * 0.85);
    }

    // Center crosshair
    float2 px = abs(ndc * float2(640.0, 360.0));
    if ((px.x < 1.5 && px.y < 10.0) || (px.y < 1.5 && px.x < 10.0))
        col = float3(1.0, 0.92, 0.65);

    return float4(col, 1.0);
}
)HLSL";

struct SceneCB {
    float yaw;
    float pitch;
    float time;
    float aspect;
};

float g_yaw = 0.0f;
float g_pitch = 0.0f;
int g_sim_lag_ms = 35;  // Start with 35ms simulated heavy GPU lag so OpenWarp effect is obvious
bool g_mouse_captured = true;

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        case WM_KEYDOWN:
            if (wParam == VK_ESCAPE) {
                PostQuitMessage(0);
            } else if (wParam == VK_F8) {
                if (g_sim_lag_ms == 0) g_sim_lag_ms = 35;
                else if (g_sim_lag_ms == 35) g_sim_lag_ms = 65;
                else g_sim_lag_ms = 0;
            }
            return 0;
        case WM_INPUT: {
            UINT size = 0;
            if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lParam), RID_INPUT, nullptr, &size, sizeof(RAWINPUTHEADER)) == 0 && size <= 512) {
                BYTE buf[512];
                if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lParam), RID_INPUT, buf, &size, sizeof(RAWINPUTHEADER)) == size) {
                    auto* raw = reinterpret_cast<RAWINPUT*>(buf);
                    if (raw->header.dwType == RIM_TYPEMOUSE) {
                        g_yaw += static_cast<float>(raw->data.mouse.lLastX) * 0.0025f;
                        g_pitch += static_cast<float>(raw->data.mouse.lLastY) * 0.0025f;
                        if (g_pitch > 1.2f) g_pitch = 1.2f;
                        if (g_pitch < -1.2f) g_pitch = -1.2f;
                    }
                }
            }
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE hinst, HINSTANCE, LPWSTR, int nCmdShow) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hinst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = L"OpenWarpSandboxWnd";
    RegisterClassExW(&wc);

    RECT rc = {0, 0, kWidth, kHeight};
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
    HWND hwnd = CreateWindowExW(
        0, wc.lpszClassName,
        L"OpenWarp DX12 Sandbox | F8: Cycle Lag (0/35/65ms) | F9: Toggle Frame Warp | ESC: Quit",
        WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
        rc.right - rc.left, rc.bottom - rc.top, nullptr, nullptr, hinst, nullptr);

    ShowWindow(hwnd, nCmdShow);

    RAWINPUTDEVICE rid{};
    rid.usUsagePage = 0x01;
    rid.usUsage = 0x02;
    rid.hwndTarget = hwnd;
    RegisterRawInputDevices(&rid, 1, sizeof(rid));

    ComPtr<IDXGIFactory4> factory;
    CreateDXGIFactory1(IID_PPV_ARGS(&factory));

    ComPtr<ID3D12Device> device;
    D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device));

    D3D12_COMMAND_QUEUE_DESC qdesc{};
    qdesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    ComPtr<ID3D12CommandQueue> queue;
    device->CreateCommandQueue(&qdesc, IID_PPV_ARGS(&queue));

    DXGI_SWAP_CHAIN_DESC1 sc_desc{};
    sc_desc.BufferCount = kFrameCount;
    sc_desc.Width = kWidth;
    sc_desc.Height = kHeight;
    sc_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sc_desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sc_desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sc_desc.SampleDesc.Count = 1;

    ComPtr<IDXGISwapChain1> sc1;
    factory->CreateSwapChainForHwnd(queue.Get(), hwnd, &sc_desc, nullptr, nullptr, &sc1);
    ComPtr<IDXGISwapChain3> swapchain;
    sc1.As(&swapchain);

    D3D12_DESCRIPTOR_HEAP_DESC rtv_heap_desc{};
    rtv_heap_desc.NumDescriptors = kFrameCount;
    rtv_heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    ComPtr<ID3D12DescriptorHeap> rtv_heap;
    device->CreateDescriptorHeap(&rtv_heap_desc, IID_PPV_ARGS(&rtv_heap));
    UINT rtv_inc = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

    ComPtr<ID3D12Resource> targets[kFrameCount];
    D3D12_CPU_DESCRIPTOR_HANDLE rtv_handle = rtv_heap->GetCPUDescriptorHandleForHeapStart();
    for (UINT i = 0; i < kFrameCount; ++i) {
        swapchain->GetBuffer(i, IID_PPV_ARGS(&targets[i]));
        device->CreateRenderTargetView(targets[i].Get(), nullptr, rtv_handle);
        rtv_handle.ptr += rtv_inc;
    }

    ComPtr<ID3DBlob> vs, ps;
    D3DCompile(kSandboxShader, strlen(kSandboxShader), "sandbox.hlsl", nullptr, nullptr, "VSMain", "vs_5_0", 0, 0, &vs, nullptr);
    D3DCompile(kSandboxShader, strlen(kSandboxShader), "sandbox.hlsl", nullptr, nullptr, "PSMain", "ps_5_0", 0, 0, &ps, nullptr);

    D3D12_ROOT_PARAMETER param{};
    param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    param.Constants.ShaderRegister = 0;
    param.Constants.Num32BitValues = 4;
    param.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

    D3D12_ROOT_SIGNATURE_DESC rs_desc{};
    rs_desc.NumParameters = 1;
    rs_desc.pParameters = &param;

    ComPtr<ID3DBlob> sig;
    D3D12SerializeRootSignature(&rs_desc, D3D_ROOT_SIGNATURE_VERSION_1, &sig, nullptr);
    ComPtr<ID3D12RootSignature> root_sig;
    device->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&root_sig));

    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso_desc{};
    pso_desc.pRootSignature = root_sig.Get();
    pso_desc.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
    pso_desc.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
    pso_desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pso_desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pso_desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    pso_desc.SampleMask = UINT_MAX;
    pso_desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pso_desc.NumRenderTargets = 1;
    pso_desc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    pso_desc.SampleDesc.Count = 1;

    ComPtr<ID3D12PipelineState> pso;
    device->CreateGraphicsPipelineState(&pso_desc, IID_PPV_ARGS(&pso));

    ComPtr<ID3D12CommandAllocator> alloc;
    device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc));
    ComPtr<ID3D12GraphicsCommandList> cmd;
    device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), pso.Get(), IID_PPV_ARGS(&cmd));
    cmd->Close();

    ComPtr<ID3D12Fence> fence;
    device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
    HANDLE fence_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    UINT64 fence_val = 0;

    auto start_time = std::chrono::steady_clock::now();
    MSG msg{};
    while (msg.message != WM_QUIT) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        // Snapshot camera at start of frame, then simulate heavy render lag
        SceneCB cb{
            g_yaw, g_pitch,
            std::chrono::duration<float>(std::chrono::steady_clock::now() - start_time).count(),
            static_cast<float>(kWidth) / static_cast<float>(kHeight)
        };

        if (g_sim_lag_ms > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(g_sim_lag_ms));
        }

        UINT idx = swapchain->GetCurrentBackBufferIndex();
        alloc->Reset();
        cmd->Reset(alloc.Get(), pso.Get());

        D3D12_RESOURCE_BARRIER b1{};
        b1.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b1.Transition.pResource = targets[idx].Get();
        b1.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
        b1.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
        cmd->ResourceBarrier(1, &b1);

        D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
        rtv.ptr += idx * rtv_inc;
        cmd->OMSetRenderTargets(1, &rtv, FALSE, nullptr);

        D3D12_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(kWidth), static_cast<float>(kHeight), 0.0f, 1.0f};
        D3D12_RECT scissor{0, 0, static_cast<LONG>(kWidth), static_cast<LONG>(kHeight)};
        cmd->RSSetViewports(1, &vp);
        cmd->RSSetScissorRects(1, &scissor);
        cmd->SetGraphicsRootSignature(root_sig.Get());
        cmd->SetGraphicsRoot32BitConstants(0, 4, &cb, 0);
        cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        cmd->DrawInstanced(3, 1, 0, 0);

        D3D12_RESOURCE_BARRIER b2 = b1;
        b2.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        b2.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
        cmd->ResourceBarrier(1, &b2);

        cmd->Close();
        ID3D12CommandList* lists[] = {cmd.Get()};
        queue->ExecuteCommandLists(1, lists);
        swapchain->Present(0, 0);

        fence_val++;
        queue->Signal(fence.Get(), fence_val);
        if (fence->GetCompletedValue() < fence_val) {
            fence->SetEventOnCompletion(fence_val, fence_event);
            WaitForSingleObject(fence_event, INFINITE);
        }

        std::wstring title = L"OpenWarp DX12 Sandbox | Simulated Render Lag: " +
                             std::to_wstring(g_sim_lag_ms) +
                             L"ms (F8 cycle) | F9: Toggle Frame Warp | ESC: Quit";
        SetWindowTextW(hwnd, title.c_str());
    }

    CloseHandle(fence_event);
    return 0;
}
