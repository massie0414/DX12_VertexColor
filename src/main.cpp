// DirectX 12 頂点カラーサンプル
// テクスチャ・ライティング・定数バッファを使わず、頂点カラーだけで三角形を描画する最小構成のプログラム。

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <utility>
#include <stdexcept>
#include <string>

// ビルド時に FXC でコンパイルされたシェーダーのバイトコード (g_VS / g_PS)
#include "VertexShader.h"
#include "PixelShader.h"

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")

using Microsoft::WRL::ComPtr;

namespace
{
    constexpr UINT kWidth = 1280;
    constexpr UINT kHeight = 720;
    constexpr UINT kFrameCount = 2; // ダブルバッファ
    constexpr wchar_t kWindowClass[] = L"DX12VertexColorWindow";
    constexpr wchar_t kWindowTitle[] = L"DirectX 12 - Vertex Color";

    // 頂点フォーマット: 位置 + カラーのみ
    struct Vertex
    {
        float position[3];
        float color[4];
    };

    void ThrowIfFailed(HRESULT hr, const char* what)
    {
        if (FAILED(hr))
        {
            char buf[256];
            sprintf_s(buf, "%s failed (HRESULT = 0x%08X)", what, static_cast<unsigned>(hr));
            throw std::runtime_error(buf);
        }
    }

    class Renderer
    {
    public:
        void Initialize(HWND hwnd)
        {
            CreateDeviceAndSwapChain(hwnd);
            CreateRenderTargets();
            CreatePipeline();
            CreateVertexBuffer();
            CreateSyncObjects();
        }

        void Render()
        {
            // コマンドの記録
            ThrowIfFailed(m_commandAllocators[m_frameIndex]->Reset(), "CommandAllocator::Reset");
            ThrowIfFailed(m_commandList->Reset(m_commandAllocators[m_frameIndex].Get(), m_pipelineState.Get()),
                          "CommandList::Reset");

            m_commandList->SetGraphicsRootSignature(m_rootSignature.Get());
            m_commandList->RSSetViewports(1, &m_viewport);
            m_commandList->RSSetScissorRects(1, &m_scissorRect);

            // Present → RenderTarget
            D3D12_RESOURCE_BARRIER barrier = {};
            barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            barrier.Transition.pResource = m_renderTargets[m_frameIndex].Get();
            barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
            barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
            m_commandList->ResourceBarrier(1, &barrier);

            D3D12_CPU_DESCRIPTOR_HANDLE rtv = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
            rtv.ptr += static_cast<SIZE_T>(m_frameIndex) * m_rtvDescriptorSize;
            m_commandList->OMSetRenderTargets(1, &rtv, FALSE, nullptr);

            const float clearColor[] = { 0.1f, 0.1f, 0.15f, 1.0f };
            m_commandList->ClearRenderTargetView(rtv, clearColor, 0, nullptr);

            m_commandList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            m_commandList->IASetVertexBuffers(0, 1, &m_vertexBufferView);
            m_commandList->DrawInstanced(3, 1, 0, 0);

            // RenderTarget → Present
            std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
            m_commandList->ResourceBarrier(1, &barrier);

            ThrowIfFailed(m_commandList->Close(), "CommandList::Close");

            // 実行と表示
            ID3D12CommandList* lists[] = { m_commandList.Get() };
            m_commandQueue->ExecuteCommandLists(1, lists);
            ThrowIfFailed(m_swapChain->Present(1, 0), "SwapChain::Present");

            MoveToNextFrame();
        }

        void Shutdown()
        {
            if (m_commandQueue && m_fence)
            {
                WaitForGpu();
            }
            if (m_fenceEvent)
            {
                CloseHandle(m_fenceEvent);
                m_fenceEvent = nullptr;
            }
        }

    private:
        void CreateDeviceAndSwapChain(HWND hwnd)
        {
            UINT factoryFlags = 0;
#if defined(_DEBUG)
            // デバッグレイヤーの有効化 (Graphics Tools がインストールされている場合のみ)
            ComPtr<ID3D12Debug> debug;
            if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug))))
            {
                debug->EnableDebugLayer();
                factoryFlags |= DXGI_CREATE_FACTORY_DEBUG;
            }
#endif
            ComPtr<IDXGIFactory6> factory;
            ThrowIfFailed(CreateDXGIFactory2(factoryFlags, IID_PPV_ARGS(&factory)), "CreateDXGIFactory2");

            // 高パフォーマンスなハードウェアアダプタを優先して選択
            ComPtr<IDXGIAdapter1> adapter;
            for (UINT i = 0;
                 factory->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                                                     IID_PPV_ARGS(&adapter)) != DXGI_ERROR_NOT_FOUND;
                 ++i)
            {
                DXGI_ADAPTER_DESC1 desc;
                adapter->GetDesc1(&desc);
                if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
                {
                    continue;
                }
                if (SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&m_device))))
                {
                    break;
                }
            }
            if (!m_device)
            {
                // ハードウェアが使えない場合は WARP (ソフトウェアラスタライザ) にフォールバック
                ComPtr<IDXGIAdapter> warp;
                ThrowIfFailed(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)), "EnumWarpAdapter");
                ThrowIfFailed(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&m_device)),
                              "D3D12CreateDevice (WARP)");
            }

            D3D12_COMMAND_QUEUE_DESC queueDesc = {};
            queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
            ThrowIfFailed(m_device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&m_commandQueue)),
                          "CreateCommandQueue");

            DXGI_SWAP_CHAIN_DESC1 scDesc = {};
            scDesc.Width = kWidth;
            scDesc.Height = kHeight;
            scDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            scDesc.SampleDesc.Count = 1;
            scDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            scDesc.BufferCount = kFrameCount;
            scDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;

            ComPtr<IDXGISwapChain1> swapChain1;
            ThrowIfFailed(factory->CreateSwapChainForHwnd(m_commandQueue.Get(), hwnd, &scDesc, nullptr, nullptr,
                                                          &swapChain1),
                          "CreateSwapChainForHwnd");
            factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
            ThrowIfFailed(swapChain1.As(&m_swapChain), "IDXGISwapChain3 query");
            m_frameIndex = m_swapChain->GetCurrentBackBufferIndex();

            m_viewport = { 0.0f, 0.0f, static_cast<float>(kWidth), static_cast<float>(kHeight), 0.0f, 1.0f };
            m_scissorRect = { 0, 0, static_cast<LONG>(kWidth), static_cast<LONG>(kHeight) };
        }

        void CreateRenderTargets()
        {
            D3D12_DESCRIPTOR_HEAP_DESC heapDesc = {};
            heapDesc.NumDescriptors = kFrameCount;
            heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
            ThrowIfFailed(m_device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&m_rtvHeap)), "CreateDescriptorHeap");
            m_rtvDescriptorSize = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

            D3D12_CPU_DESCRIPTOR_HANDLE handle = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
            for (UINT i = 0; i < kFrameCount; ++i)
            {
                ThrowIfFailed(m_swapChain->GetBuffer(i, IID_PPV_ARGS(&m_renderTargets[i])), "SwapChain::GetBuffer");
                m_device->CreateRenderTargetView(m_renderTargets[i].Get(), nullptr, handle);
                handle.ptr += m_rtvDescriptorSize;

                ThrowIfFailed(m_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                               IID_PPV_ARGS(&m_commandAllocators[i])),
                              "CreateCommandAllocator");
            }
        }

        void CreatePipeline()
        {
            // ルートシグネチャ: パラメータ無し (入力アセンブラのみ許可)
            D3D12_ROOT_SIGNATURE_DESC rsDesc = {};
            rsDesc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;

            ComPtr<ID3DBlob> signature;
            ComPtr<ID3DBlob> error;
            HRESULT hr = D3D12SerializeRootSignature(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1, &signature, &error);
            if (FAILED(hr) && error)
            {
                OutputDebugStringA(static_cast<const char*>(error->GetBufferPointer()));
            }
            ThrowIfFailed(hr, "D3D12SerializeRootSignature");
            ThrowIfFailed(m_device->CreateRootSignature(0, signature->GetBufferPointer(), signature->GetBufferSize(),
                                                        IID_PPV_ARGS(&m_rootSignature)),
                          "CreateRootSignature");

            // 入力レイアウト: POSITION (float3) + COLOR (float4)
            const D3D12_INPUT_ELEMENT_DESC inputLayout[] = {
                { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, position),
                  D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
                { "COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(Vertex, color),
                  D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
            };

            D3D12_GRAPHICS_PIPELINE_STATE_DESC psoDesc = {};
            psoDesc.InputLayout = { inputLayout, _countof(inputLayout) };
            psoDesc.pRootSignature = m_rootSignature.Get();
            psoDesc.VS = { g_VS, sizeof(g_VS) };
            psoDesc.PS = { g_PS, sizeof(g_PS) };

            // ラスタライザ: カリング無し
            psoDesc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
            psoDesc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
            psoDesc.RasterizerState.DepthClipEnable = TRUE;

            // ブレンド: 無効 (書き込みのみ)
            psoDesc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;

            // 深度・ステンシル: 使用しない
            psoDesc.DepthStencilState.DepthEnable = FALSE;
            psoDesc.DepthStencilState.StencilEnable = FALSE;

            psoDesc.SampleMask = UINT_MAX;
            psoDesc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
            psoDesc.NumRenderTargets = 1;
            psoDesc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
            psoDesc.SampleDesc.Count = 1;

            ThrowIfFailed(m_device->CreateGraphicsPipelineState(&psoDesc, IID_PPV_ARGS(&m_pipelineState)),
                          "CreateGraphicsPipelineState");

            ThrowIfFailed(m_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                      m_commandAllocators[m_frameIndex].Get(), m_pipelineState.Get(),
                                                      IID_PPV_ARGS(&m_commandList)),
                          "CreateCommandList");
            ThrowIfFailed(m_commandList->Close(), "CommandList::Close");
        }

        void CreateVertexBuffer()
        {
            // 赤・緑・青の頂点カラーを持つ三角形 (座標はクリップ空間)
            const float aspect = static_cast<float>(kWidth) / static_cast<float>(kHeight);
            const Vertex vertices[] = {
                { { 0.0f, 0.5f * aspect * 0.75f, 0.0f }, { 1.0f, 0.0f, 0.0f, 1.0f } },   // 上: 赤
                { { 0.5f * 0.75f, -0.5f * aspect * 0.75f, 0.0f }, { 0.0f, 1.0f, 0.0f, 1.0f } }, // 右下: 緑
                { { -0.5f * 0.75f, -0.5f * aspect * 0.75f, 0.0f }, { 0.0f, 0.0f, 1.0f, 1.0f } }, // 左下: 青
            };
            const UINT bufferSize = sizeof(vertices);

            // 簡単のため UPLOAD ヒープに直接置く (頻繁に更新しない静的データでもこの規模なら問題ない)
            D3D12_HEAP_PROPERTIES heapProps = {};
            heapProps.Type = D3D12_HEAP_TYPE_UPLOAD;

            D3D12_RESOURCE_DESC desc = {};
            desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            desc.Width = bufferSize;
            desc.Height = 1;
            desc.DepthOrArraySize = 1;
            desc.MipLevels = 1;
            desc.SampleDesc.Count = 1;
            desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

            ThrowIfFailed(m_device->CreateCommittedResource(&heapProps, D3D12_HEAP_FLAG_NONE, &desc,
                                                            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                            IID_PPV_ARGS(&m_vertexBuffer)),
                          "CreateCommittedResource (vertex buffer)");

            void* mapped = nullptr;
            D3D12_RANGE readRange = { 0, 0 }; // CPU からは読まない
            ThrowIfFailed(m_vertexBuffer->Map(0, &readRange, &mapped), "VertexBuffer::Map");
            std::memcpy(mapped, vertices, bufferSize);
            m_vertexBuffer->Unmap(0, nullptr);

            m_vertexBufferView.BufferLocation = m_vertexBuffer->GetGPUVirtualAddress();
            m_vertexBufferView.StrideInBytes = sizeof(Vertex);
            m_vertexBufferView.SizeInBytes = bufferSize;
        }

        void CreateSyncObjects()
        {
            ThrowIfFailed(m_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_fence)), "CreateFence");
            m_fenceValues[m_frameIndex] = 1;
            m_fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (!m_fenceEvent)
            {
                ThrowIfFailed(HRESULT_FROM_WIN32(GetLastError()), "CreateEvent");
            }
        }

        // GPU の処理がすべて終わるまで待つ
        void WaitForGpu()
        {
            const UINT64 value = m_fenceValues[m_frameIndex];
            ThrowIfFailed(m_commandQueue->Signal(m_fence.Get(), value), "CommandQueue::Signal");
            ThrowIfFailed(m_fence->SetEventOnCompletion(value, m_fenceEvent), "Fence::SetEventOnCompletion");
            WaitForSingleObject(m_fenceEvent, INFINITE);
            m_fenceValues[m_frameIndex]++;
        }

        // 次のフレームのバックバッファが使えるようになるまで待つ
        void MoveToNextFrame()
        {
            const UINT64 currentValue = m_fenceValues[m_frameIndex];
            ThrowIfFailed(m_commandQueue->Signal(m_fence.Get(), currentValue), "CommandQueue::Signal");

            m_frameIndex = m_swapChain->GetCurrentBackBufferIndex();
            if (m_fence->GetCompletedValue() < m_fenceValues[m_frameIndex])
            {
                ThrowIfFailed(m_fence->SetEventOnCompletion(m_fenceValues[m_frameIndex], m_fenceEvent),
                              "Fence::SetEventOnCompletion");
                WaitForSingleObject(m_fenceEvent, INFINITE);
            }
            m_fenceValues[m_frameIndex] = currentValue + 1;
        }

        ComPtr<ID3D12Device> m_device;
        ComPtr<ID3D12CommandQueue> m_commandQueue;
        ComPtr<IDXGISwapChain3> m_swapChain;
        ComPtr<ID3D12DescriptorHeap> m_rtvHeap;
        ComPtr<ID3D12Resource> m_renderTargets[kFrameCount];
        ComPtr<ID3D12CommandAllocator> m_commandAllocators[kFrameCount];
        ComPtr<ID3D12GraphicsCommandList> m_commandList;
        ComPtr<ID3D12RootSignature> m_rootSignature;
        ComPtr<ID3D12PipelineState> m_pipelineState;
        ComPtr<ID3D12Resource> m_vertexBuffer;
        D3D12_VERTEX_BUFFER_VIEW m_vertexBufferView = {};

        ComPtr<ID3D12Fence> m_fence;
        UINT64 m_fenceValues[kFrameCount] = {};
        HANDLE m_fenceEvent = nullptr;

        D3D12_VIEWPORT m_viewport = {};
        D3D12_RECT m_scissorRect = {};
        UINT m_rtvDescriptorSize = 0;
        UINT m_frameIndex = 0;
    };

    LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
    {
        switch (msg)
        {
        case WM_KEYDOWN:
            if (wParam == VK_ESCAPE)
            {
                DestroyWindow(hwnd);
            }
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wParam, lParam);
        }
    }

    HWND CreateMainWindow(HINSTANCE hInstance, int nCmdShow)
    {
        WNDCLASSEXW wc = {};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = WndProc;
        wc.hInstance = hInstance;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kWindowClass;
        RegisterClassExW(&wc);

        // サイズ変更不可のウィンドウ (スワップチェーンのリサイズ処理を省略するため)
        const DWORD style = WS_OVERLAPPEDWINDOW & ~(WS_THICKFRAME | WS_MAXIMIZEBOX);
        RECT rect = { 0, 0, static_cast<LONG>(kWidth), static_cast<LONG>(kHeight) };
        AdjustWindowRect(&rect, style, FALSE);

        HWND hwnd = CreateWindowExW(0, kWindowClass, kWindowTitle, style, CW_USEDEFAULT, CW_USEDEFAULT,
                                    rect.right - rect.left, rect.bottom - rect.top, nullptr, nullptr, hInstance,
                                    nullptr);
        if (hwnd)
        {
            ShowWindow(hwnd, nCmdShow);
        }
        return hwnd;
    }
} // namespace

int WINAPI wWinMain(_In_ HINSTANCE hInstance, _In_opt_ HINSTANCE, _In_ LPWSTR, _In_ int nCmdShow)
{
    Renderer renderer;
    try
    {
        HWND hwnd = CreateMainWindow(hInstance, nCmdShow);
        if (!hwnd)
        {
            throw std::runtime_error("CreateWindow failed");
        }
        renderer.Initialize(hwnd);

        MSG msg = {};
        while (msg.message != WM_QUIT)
        {
            if (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
            {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            else
            {
                renderer.Render();
            }
        }
        renderer.Shutdown();
        return static_cast<int>(msg.wParam);
    }
    catch (const std::exception& e)
    {
        renderer.Shutdown();
        MessageBoxA(nullptr, e.what(), "Error", MB_OK | MB_ICONERROR);
        return 1;
    }
}
