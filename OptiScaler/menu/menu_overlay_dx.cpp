#include "pch.h"
#include "menu_overlay_base.h"
#include "menu_overlay_dx.h"

#include <Util.h>
#include <Logger.h>
#include <Config.h>

#include <imgui/imgui_impl_dx11.h>
#include <imgui/imgui_impl_dx12.h>
#include <imgui/imgui_impl_win32.h>

#include "menu_common.h"
#include <shaders/menu_blur/MenuBlur_Dx11.h>
#include <shaders/menu_blur/MenuBlur_Dx12.h>

// menu
// Sized for the largest swapchain DXGI allows, the menu can draw on chains created by other layers
static int const NUM_BACK_BUFFERS = 16; // DXGI_MAX_SWAP_CHAIN_BUFFERS
static int const SRV_HEAP_SIZE = 64;
static bool _dx11Device = false;
static bool _dx12Device = false;

// for dx11
static ID3D11Device* g_pd3dDevice = nullptr;
static ID3D11DeviceContext* g_pd3dDeviceContext = nullptr;
static ID3D11RenderTargetView* g_pd3dRenderTarget = nullptr;
static std::unique_ptr<MenuBlur_Dx11> g_menuBlurDx11;

// for dx12
static ID3D12Device* g_pd3dDeviceParam = nullptr;
static ID3D12DescriptorHeap* g_pd3dRtvDescHeap = nullptr;
static ID3D12DescriptorHeap* g_pd3dSrvDescHeap = nullptr;
static DescriptorHeapAllocator g_pd3dSrvDescHeapAlloc;
static ID3D12CommandQueue* g_pd3dCommandQueue = nullptr;
static ID3D12GraphicsCommandList* g_pd3dCommandList = nullptr;
static ID3D12CommandAllocator* g_commandAllocators[NUM_BACK_BUFFERS] = {};
static ID3D12Resource* g_mainRenderTargetResource[NUM_BACK_BUFFERS] = {};
static ID3D12Resource* g_shadowCopyTarget[NUM_BACK_BUFFERS] = {};
static D3D12_CPU_DESCRIPTOR_HANDLE g_mainRenderTargetDescriptor[NUM_BACK_BUFFERS] = {};
static std::unique_ptr<MenuBlur_Dx12> g_menuBlur;

// Tracks GPU completion of menu command lists so an allocator is never reset while still executing
static ID3D12Fence* g_menuFence = nullptr;
static HANDLE g_menuFenceEvent = nullptr;
static UINT64 g_menuFenceValue = 0;
static UINT64 g_allocatorFenceValues[NUM_BACK_BUFFERS] = {};
// WrongGPU edition: the fence each allocator's value belongs to (the menu fence, or the overlay layer's fence when
// the plugin interface 7 layer path recorded with it on the plugin's queue)
static ID3D12Fence* g_allocatorFence[NUM_BACK_BUFFERS] = {};
static ID3D12Fence* g_layerFence = nullptr;
static UINT64 g_layerFenceValue = 0;
static ID3D12DescriptorHeap* g_layerRtvHeap = nullptr;
static bool g_layerUsed = false;
static UINT g_allocatorRing = 0;

// current command queue for dx12 swapchain
static IUnknown* currentSCCommandQueue = nullptr;

// status
static bool _isInited = false;
static bool _d3d12Captured = false;

// for showing
static bool _showRenderImGuiDebugOnce = true;

static IID streamlineRiid {};
static bool CheckForRealObject(std::string functionName, IUnknown* pObject, IUnknown** ppRealObject)
{
    if (streamlineRiid.Data1 == 0)
    {
        auto iidResult = IIDFromString(L"{ADEC44E2-61F0-45C3-AD9F-1B37379284FF}", &streamlineRiid);

        if (iidResult != S_OK)
            return false;
    }

    auto qResult = pObject->QueryInterface(streamlineRiid, (void**) ppRealObject);

    if (qResult == S_OK && *ppRealObject != nullptr)
    {
        LOG_INFO("{} Streamline proxy found!", functionName);
        (*ppRealObject)->Release();
        return true;
    }

    return false;
}

static int GetCorrectDXGIFormat(int eCurrentFormat)
{
    switch (eCurrentFormat)
    {
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    }

    return eCurrentFormat;
}

static void CreateRenderTargetDx12(ID3D12Device* device, IDXGISwapChain* pSwapChain,
                                   ID3D12Resource* const* shadowBuffers, UINT shadowBufferCount)
{
    LOG_FUNC();

    DXGI_SWAP_CHAIN_DESC sd;
    HRESULT hr = pSwapChain->GetDesc(&sd);

    if (hr != S_OK)
    {
        LOG_ERROR("pSwapChain->GetDesc: {0:X}", (unsigned long) hr);
        return;
    }

    if (sd.BufferCount > NUM_BACK_BUFFERS)
    {
        LOG_ERROR("Swapchain has {} buffers, menu supports {}", sd.BufferCount, NUM_BACK_BUFFERS);
        return;
    }

    const bool useShadow = (shadowBuffers != nullptr && shadowBufferCount >= sd.BufferCount);

    for (UINT i = 0; i < sd.BufferCount; ++i)
    {
        ID3D12Resource* pBackBuffer = nullptr;
        auto result = pSwapChain->GetBuffer(i, IID_PPV_ARGS(&pBackBuffer));

        if (result != S_OK)
        {
            LOG_ERROR("pSwapChain->GetBuffer: {:X}", (unsigned long) result);
            return;
        }

        if (pBackBuffer != nullptr)
        {
            ID3D12Resource* renderTarget = pBackBuffer;
            if (useShadow && shadowBuffers[i] != nullptr)
            {
                g_shadowCopyTarget[i] = pBackBuffer;
                shadowBuffers[i]->AddRef();
                renderTarget = shadowBuffers[i];
            }
            else
            {
                g_shadowCopyTarget[i] = nullptr;
            }

            D3D12_RENDER_TARGET_VIEW_DESC desc = {};
            desc.Format = static_cast<DXGI_FORMAT>(GetCorrectDXGIFormat(sd.BufferDesc.Format));
            desc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;

            device->CreateRenderTargetView(renderTarget, &desc, g_mainRenderTargetDescriptor[i]);
            g_mainRenderTargetResource[i] = renderTarget;
        }
    }

    LOG_INFO("done! (shadow: {})", useShadow);
}

static void CleanupRenderTargetDx12(bool clearQueue)
{
    if (!_isInited || !_dx12Device || State::Instance().isShuttingDown)
        return;

    if (g_menuFence != nullptr && g_menuFenceEvent != nullptr && g_menuFence->GetCompletedValue() < g_menuFenceValue)
    {
        if (g_menuFence->SetEventOnCompletion(g_menuFenceValue, g_menuFenceEvent) == S_OK)
            WaitForSingleObject(g_menuFenceEvent, 2000);
    }

    if (g_layerFence != nullptr && g_menuFenceEvent != nullptr && g_layerFence->GetCompletedValue() < g_layerFenceValue)
    {
        if (g_layerFence->SetEventOnCompletion(g_layerFenceValue, g_menuFenceEvent) == S_OK)
            WaitForSingleObject(g_menuFenceEvent, 2000);
    }

    for (UINT i = 0; i < NUM_BACK_BUFFERS; ++i)
    {
        SAFE_RELEASE(g_mainRenderTargetResource[i]);
        SAFE_RELEASE(g_shadowCopyTarget[i]);
    }

    LOG_TRACE("clearQueue: {}", clearQueue);

    if (clearQueue)
    {
        // Uses a descriptor from the ImGui heap, needs to go before it
        MenuCommon::SetBackgroundBlur(ImTextureID_Invalid);
        g_menuBlur.reset();

        if (MenuOverlayBase::IsInited() && g_pd3dDeviceParam != nullptr && g_pd3dSrvDescHeap != nullptr &&
            ImGui::GetIO().BackendRendererUserData)
        {
            // std::this_thread::sleep_for(std::chrono::milliseconds(500));
            ImGui_ImplDX12_Shutdown(false);
        }

        SAFE_RELEASE(g_pd3dRtvDescHeap);
        SAFE_RELEASE(g_pd3dSrvDescHeap);

        for (UINT i = 0; i < NUM_BACK_BUFFERS; ++i)
        {
            SAFE_RELEASE(g_commandAllocators[i]);
        }

        SAFE_RELEASE(g_pd3dCommandList);

        SAFE_RELEASE(g_menuFence);
        SAFE_RELEASE(g_layerFence);
        SAFE_RELEASE(g_layerRtvHeap);
        g_layerFenceValue = 0;
        memset(g_allocatorFence, 0, sizeof(g_allocatorFence));

        if (g_menuFenceEvent != nullptr)
        {
            CloseHandle(g_menuFenceEvent);
            g_menuFenceEvent = nullptr;
        }

        g_menuFenceValue = 0;
        memset(g_allocatorFenceValues, 0, sizeof(g_allocatorFenceValues));
        g_allocatorRing = 0;

        if (g_pd3dCommandQueue != nullptr)
            g_pd3dCommandQueue = nullptr;

        g_pd3dSrvDescHeapAlloc.Destroy();

        // SAFE_RELEASE(g_pd3dDeviceParam);

        _dx12Device = false;
        _isInited = false;
    }
}

static void CreateRenderTargetDx11(IDXGISwapChain* pSwapChain)
{
    ID3D11Texture2D* pBackBuffer = NULL;
    pSwapChain->GetBuffer(0, IID_PPV_ARGS(&pBackBuffer));

    if (pBackBuffer)
    {
        DXGI_SWAP_CHAIN_DESC sd;
        pSwapChain->GetDesc(&sd);

        D3D11_RENDER_TARGET_VIEW_DESC desc = {};
        desc.Format = static_cast<DXGI_FORMAT>(GetCorrectDXGIFormat(sd.BufferDesc.Format));
        desc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;

        g_pd3dDevice->CreateRenderTargetView(pBackBuffer, &desc, &g_pd3dRenderTarget);
        pBackBuffer->Release();
    }
}

static void CleanupRenderTargetDx11(bool shutDown)
{
    if (!_isInited || !_dx11Device || State::Instance().isShuttingDown)
        return;

    if (!shutDown)
        LOG_FUNC();

    SAFE_RELEASE(g_pd3dRenderTarget);

    MenuCommon::SetBackgroundBlur(ImTextureID_Invalid);
    g_menuBlurDx11.reset();

    if (g_pd3dDevice != nullptr)
        g_pd3dDevice = nullptr;

    _dx11Device = false;
    _isInited = false;
}

static void RenderImGui_DX11(IDXGISwapChain* pSwapChain)
{
    bool drawMenu = false;

    do
    {
        if (!MenuOverlayBase::IsInited())
            break;

        // Draw only when menu activated
        // if (!MenuOverlayBase::IsVisible())
        //    break;

        if (!_dx11Device || g_pd3dDevice == nullptr)
            break;

        drawMenu = true;

    } while (false);

    if (!drawMenu)
    {
        MenuOverlayBase::HideMenu();
        return;
    }

    LOG_FUNC();

    ImGuiIO& io = ImGui::GetIO();
    (void) io;

    if (io.BackendRendererUserData == nullptr)
    {
        if (pSwapChain->GetDevice(IID_PPV_ARGS(&g_pd3dDevice)) == S_OK)
        {
            g_pd3dDevice->Release();
            g_pd3dDevice->GetImmediateContext(&g_pd3dDeviceContext);
            g_pd3dDeviceContext->Release();
            ImGui_ImplDX11_Init(g_pd3dDevice, g_pd3dDeviceContext);
        }
    }

    if (_isInited)
    {
        if (!g_pd3dRenderTarget)
            CreateRenderTargetDx11(pSwapChain);

        if (ImGui::GetCurrentContext() && g_pd3dRenderTarget)
        {
            ImGui_ImplDX11_NewFrame();
            ImGui_ImplWin32_NewFrame();

            ID3D11Texture2D* backBuffer = nullptr;
            pSwapChain->GetBuffer(0, IID_PPV_ARGS(&backBuffer));

            // Blur textures are only created once the menu is opened, menu decides if they are used
            bool blurReady = false;
            if (backBuffer != nullptr && (g_menuBlurDx11 || MenuOverlayBase::IsVisible()))
            {
                if (!g_menuBlurDx11)
                    g_menuBlurDx11 = std::make_unique<MenuBlur_Dx11>("MenuBlur", g_pd3dDevice);

                blurReady = g_menuBlurDx11->Prepare(backBuffer);
            }

            if (blurReady)
                MenuCommon::SetBackgroundBlur(g_menuBlurDx11->TextureId(), g_menuBlurDx11->UVScale());
            else
                MenuCommon::SetBackgroundBlur(ImTextureID_Invalid);

            if (MenuOverlayBase::RenderMenu())
            {
                ImGui::Render();

                if (blurReady && MenuCommon::BackgroundBlurUsed())
                    g_menuBlurDx11->Dispatch(g_pd3dDeviceContext, backBuffer);

                g_pd3dDeviceContext->OMSetRenderTargets(1, &g_pd3dRenderTarget, NULL);
                ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
            }

            if (backBuffer != nullptr)
                backBuffer->Release();
        }
    }
}

// Waits until the command list last recorded with allocator idx finished (on the queue it ran on). false: timed out.
static bool WaitMenuAllocator(UINT idx)
{
    ID3D12Fence* fence = g_allocatorFence[idx] != nullptr ? g_allocatorFence[idx] : g_menuFence;
    const UINT64 waitValue = g_allocatorFenceValues[idx];
    if (fence == nullptr || fence->GetCompletedValue() >= waitValue)
        return true;

    DWORD waitResult = WAIT_FAILED;
    if (g_menuFenceEvent != nullptr && fence->SetEventOnCompletion(waitValue, g_menuFenceEvent) == S_OK)
        waitResult = WaitForSingleObject(g_menuFenceEvent, 2000);

    if (waitResult != WAIT_OBJECT_0)
    {
        LOG_ERROR("Menu fence wait failed: {:X}", waitResult);
        return false;
    }
    return true;
}

// Creates the menu's D3D12 objects (descriptor heaps, command allocators and list, fence) and the ImGui DX12 backend
// for render targets of rtvFormat. false: nothing usable was created (cleaned up).
static bool InitImGuiDx12(ID3D12Device* device, DXGI_FORMAT rtvFormat)
{
    LOG_DEBUG("ImGui::GetIO().BackendRendererUserData == nullptr");

    HRESULT result;

    {
        D3D12_DESCRIPTOR_HEAP_DESC desc = {};
        desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        desc.NumDescriptors = NUM_BACK_BUFFERS;
        desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
        desc.NodeMask = 1;

        {
            ScopedSkipHeapCapture skipHeapCapture {};
            result = device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&g_pd3dRtvDescHeap));
        }

        if (result != S_OK)
        {
            LOG_ERROR("CreateDescriptorHeap(g_pd3dRtvDescHeap): {0:X}", (unsigned long) result);
            MenuOverlayBase::HideMenu();
            CleanupRenderTargetDx12(true);
            return false;
        }

        SIZE_T rtvDescriptorSize = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        D3D12_CPU_DESCRIPTOR_HANDLE rtvHandle = g_pd3dRtvDescHeap->GetCPUDescriptorHandleForHeapStart();

        for (UINT i = 0; i < NUM_BACK_BUFFERS; ++i)
        {
            g_mainRenderTargetDescriptor[i] = rtvHandle;
            rtvHandle.ptr += rtvDescriptorSize;
        }
    }

    {
        D3D12_DESCRIPTOR_HEAP_DESC desc = {};
        desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        desc.NumDescriptors = SRV_HEAP_SIZE;
        desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;

        {
            ScopedSkipHeapCapture skipHeapCapture {};
            result = device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&g_pd3dSrvDescHeap));
        }

        if (result != S_OK)
        {
            LOG_ERROR("CreateDescriptorHeap(g_pd3dSrvDescHeap): {0:X}", (unsigned long) result);
            MenuOverlayBase::HideMenu();
            CleanupRenderTargetDx12(true);
            return false;
        }

        g_pd3dSrvDescHeapAlloc.Create(device, g_pd3dSrvDescHeap);
    }

    for (UINT i = 0; i < NUM_BACK_BUFFERS; ++i)
    {
        result =
            device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&g_commandAllocators[i]));

        if (result != S_OK)
        {
            LOG_ERROR("CreateCommandAllocator[{0}]: {1:X}", i, (unsigned long) result);
            MenuOverlayBase::HideMenu();
            CleanupRenderTargetDx12(true);
            return false;
        }
    }

    result = device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_commandAllocators[0], NULL,
                                       IID_PPV_ARGS(&g_pd3dCommandList));
    if (result != S_OK)
    {
        LOG_ERROR("CreateCommandList: {0:X}", (unsigned long) result);
        MenuOverlayBase::HideMenu();
        CleanupRenderTargetDx12(true);
        return false;
    }

    result = g_pd3dCommandList->Close();
    if (result != S_OK)
    {
        LOG_ERROR("g_pd3dCommandList->Close: {0:X}", (unsigned long) result);
        MenuOverlayBase::HideMenu();
        CleanupRenderTargetDx12(false);
        return false;
    }

    result = device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_menuFence));
    g_menuFenceEvent = CreateEvent(nullptr, FALSE, FALSE, nullptr);
    if (result != S_OK || g_menuFenceEvent == nullptr)
    {
        LOG_ERROR("CreateFence: {0:X}, event: {1:X}", (unsigned long) result, (size_t) g_menuFenceEvent);
        MenuOverlayBase::HideMenu();
        CleanupRenderTargetDx12(true);
        return false;
    }

    g_menuFence->SetName(L"MenuFence");
    g_menuFenceValue = 0;
    memset(g_allocatorFenceValues, 0, sizeof(g_allocatorFenceValues));
    g_allocatorRing = 0;

    ImGui_ImplDX12_InitInfo initInfo {};
    initInfo.Device = device;
    initInfo.CommandQueue = (ID3D12CommandQueue*) currentSCCommandQueue;
    initInfo.NumFramesInFlight = NUM_BACK_BUFFERS;
    initInfo.RTVFormat = rtvFormat;
    initInfo.DSVFormat = DXGI_FORMAT_UNKNOWN;
    initInfo.SrvDescriptorHeap = g_pd3dSrvDescHeap;
    initInfo.SrvDescriptorAllocFn = [](ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE* out_cpu_handle,
                                       D3D12_GPU_DESCRIPTOR_HANDLE* out_gpu_handle)
    { return g_pd3dSrvDescHeapAlloc.Alloc(out_cpu_handle, out_gpu_handle); };
    initInfo.SrvDescriptorFreeFn =
        [](ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE cpu_handle, D3D12_GPU_DESCRIPTOR_HANDLE gpu_handle)
    { return g_pd3dSrvDescHeapAlloc.Free(cpu_handle, gpu_handle); };

    ImGui_ImplDX12_Init(&initInfo);
    return true;
}

static bool RenderImGui_DX12(IDXGISwapChain* pSwapChainPlain, ID3D12Resource* const* shadowBuffers,
                             UINT shadowBufferCount)
{
    bool drawMenu = false;
    bool copiedShadow = false;
    IDXGISwapChain3* pSwapChain = nullptr;

    do
    {
        if (pSwapChainPlain->QueryInterface(IID_PPV_ARGS(&pSwapChain)) != S_OK || pSwapChain == nullptr)
            return false;

        if (!MenuOverlayBase::IsInited())
            break;

        // Draw only when menu activated
        // if (!MenuOverlayBase::IsVisible())
        //    break;

        if (!_dx12Device || currentSCCommandQueue == nullptr || g_pd3dDeviceParam == nullptr)
            break;

        drawMenu = true;

    } while (false);

    if (!drawMenu)
    {
        MenuOverlayBase::HideMenu();
        auto releaseResult = pSwapChain->Release();
        return false;
    }

    LOG_FUNC();

    // Get device from swapchain
    ID3D12Device* device = g_pd3dDeviceParam;

    ImGuiIO& io = ImGui::GetIO();
    (void) io;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

    // Generate ImGui resources
    if (!io.BackendRendererUserData && currentSCCommandQueue != nullptr)
    {
        DXGI_SWAP_CHAIN_DESC scDesc;
        pSwapChain->GetDesc(&scDesc);
        InitImGuiDx12(device, scDesc.BufferDesc.Format);

        pSwapChain->Release();
        return false;
    }

    if (_isInited && currentSCCommandQueue != nullptr)
    {
        const bool wantShadow = (shadowBuffers != nullptr && shadowBufferCount > 0 && shadowBuffers[0] != nullptr);
        const bool haveShadow = (g_shadowCopyTarget[0] != nullptr);
        const bool shadowMismatch =
            (wantShadow != haveShadow) || (wantShadow && g_mainRenderTargetResource[0] != shadowBuffers[0]);

        // Generate render targets
        if (!g_mainRenderTargetResource[0] || shadowMismatch)
        {
            if (g_mainRenderTargetResource[0])
                CleanupRenderTargetDx12(false);

            CreateRenderTargetDx12(device, pSwapChain, shadowBuffers, shadowBufferCount);
            if (!g_mainRenderTargetResource[0])
            {
                pSwapChain->Release();
                return false;
            }
        }

        // If everything is ready render the frame
        if (ImGui::GetCurrentContext() && g_mainRenderTargetResource[0])
        {
            _showRenderImGuiDebugOnce = true;

            UINT backBufferIdx = pSwapChain->GetCurrentBackBufferIndex();

            if (backBufferIdx >= NUM_BACK_BUFFERS || !g_mainRenderTargetResource[backBufferIdx])
            {
                pSwapChain->Release();
                return false;
            }

            // WrongGPU edition: the overlay layer path may have switched the pipeline to the layer's format
            if (g_layerUsed)
            {
                DXGI_SWAP_CHAIN_DESC scd {};
                if (pSwapChain->GetDesc(&scd) == S_OK)
                    ImGui_ImplDX12_SelectRenderTargetFormat(scd.BufferDesc.Format);
            }

            ImGui_ImplDX12_NewFrame();

            // Blur textures are only created once the menu is opened, menu decides if they are used
            bool blurReady = false;
            if (g_menuBlur || MenuOverlayBase::IsVisible())
            {
                if (!g_menuBlur)
                    g_menuBlur = std::make_unique<MenuBlur_Dx12>("MenuBlur", device, &g_pd3dSrvDescHeapAlloc);

                blurReady = g_menuBlur->Prepare(g_mainRenderTargetResource[backBufferIdx]);
            }

            if (blurReady)
                MenuCommon::SetBackgroundBlur(g_menuBlur->TextureId(), g_menuBlur->UVScale());
            else
                MenuCommon::SetBackgroundBlur(ImTextureID_Invalid);

            const bool menuRendered = MenuOverlayBase::RenderMenu();
            ID3D12Resource* const copyTarget = g_shadowCopyTarget[backBufferIdx];

            if (menuRendered || copyTarget != nullptr)
            {
                if (menuRendered)
                    ImGui::Render();

                const bool blurMenu = menuRendered && blurReady && MenuCommon::BackgroundBlurUsed();
                const UINT allocatorIdx = g_allocatorRing;
                ID3D12CommandAllocator* commandAllocator = g_commandAllocators[allocatorIdx];

                // Previous command list recorded with this allocator might still be executing.
                // Rotating through all NUM_BACK_BUFFERS allocators keeps small swapchains (e.g. 3 buffers)
                // from stalling on GPU work queued behind a producer fence on the present queue.
                if (!WaitMenuAllocator(allocatorIdx))
                {
                    pSwapChain->Release();
                    return false;
                }

                auto result = commandAllocator->Reset();
                if (result != S_OK)
                {
                    LOG_ERROR("commandAllocator->Reset: {0:X}", (unsigned long) result);
                    CleanupRenderTargetDx12(false);
                    pSwapChain->Release();
                    return false;
                }

                result = g_pd3dCommandList->Reset(commandAllocator, nullptr);
                if (result != S_OK)
                {
                    LOG_ERROR("g_pd3dCommandList->Reset: {0:X}", (unsigned long) result);
                    pSwapChain->Release();
                    return false;
                }

                if (menuRendered)
                {
                    D3D12_RESOURCE_BARRIER barrier = {};
                    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    barrier.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
                    barrier.Transition.pResource = g_mainRenderTargetResource[backBufferIdx];
                    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
                    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;

                    if (blurMenu)
                    {
                        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
                        g_pd3dCommandList->ResourceBarrier(1, &barrier);

                        g_menuBlur->Dispatch(g_pd3dCommandList, g_mainRenderTargetResource[backBufferIdx],
                                             allocatorIdx);

                        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
                        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
                    }

                    g_pd3dCommandList->ResourceBarrier(1, &barrier);
                    g_pd3dCommandList->OMSetRenderTargets(1, &g_mainRenderTargetDescriptor[backBufferIdx], FALSE, NULL);
                    g_pd3dCommandList->SetDescriptorHeaps(1, &g_pd3dSrvDescHeap);

                    ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), g_pd3dCommandList);

                    if (copyTarget != nullptr)
                    {
                        // Atomically copy the composited shadow image to the live swapchain back buffer so the
                        // back buffer never holds an un-overlaid frame under DXGI_PRESENT_ALLOW_TEARING.
                        D3D12_RESOURCE_BARRIER preCopy[2] = {};
                        preCopy[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                        preCopy[0].Transition = { g_mainRenderTargetResource[backBufferIdx],
                                                  D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                                  D3D12_RESOURCE_STATE_RENDER_TARGET,
                                                  D3D12_RESOURCE_STATE_COPY_SOURCE };
                        preCopy[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                        preCopy[1].Transition = { copyTarget, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                                  D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST };
                        g_pd3dCommandList->ResourceBarrier(2, preCopy);

                        g_pd3dCommandList->CopyResource(copyTarget, g_mainRenderTargetResource[backBufferIdx]);

                        D3D12_RESOURCE_BARRIER postCopy[2] = {};
                        postCopy[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                        postCopy[0].Transition = { g_mainRenderTargetResource[backBufferIdx],
                                                   D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                                   D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT };
                        postCopy[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                        postCopy[1].Transition = { copyTarget, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                                   D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT };
                        g_pd3dCommandList->ResourceBarrier(2, postCopy);
                    }
                    else
                    {
                        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
                        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
                        g_pd3dCommandList->ResourceBarrier(1, &barrier);
                    }
                }
                else
                {
                    D3D12_RESOURCE_BARRIER preCopy[2] = {};
                    preCopy[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    preCopy[0].Transition = { g_mainRenderTargetResource[backBufferIdx],
                                              D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_PRESENT,
                                              D3D12_RESOURCE_STATE_COPY_SOURCE };
                    preCopy[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    preCopy[1].Transition = { copyTarget, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                              D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST };
                    g_pd3dCommandList->ResourceBarrier(2, preCopy);

                    g_pd3dCommandList->CopyResource(copyTarget, g_mainRenderTargetResource[backBufferIdx]);

                    D3D12_RESOURCE_BARRIER postCopy[2] = {};
                    postCopy[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    postCopy[0].Transition = { g_mainRenderTargetResource[backBufferIdx],
                                               D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                               D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT };
                    postCopy[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    postCopy[1].Transition = { copyTarget, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                               D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT };
                    g_pd3dCommandList->ResourceBarrier(2, postCopy);
                }

                result = g_pd3dCommandList->Close();
                if (result != S_OK)
                {
                    LOG_ERROR("g_pd3dCommandList->Close: {0:X}", (unsigned long) result);
                    CleanupRenderTargetDx12(true);
                    pSwapChain->Release();
                    return false;
                }

                ID3D12CommandList* ppCommandLists[] = { g_pd3dCommandList };
                ((ID3D12CommandQueue*) currentSCCommandQueue)->ExecuteCommandLists(1, ppCommandLists);

                if (g_menuFence != nullptr)
                {
                    result = ((ID3D12CommandQueue*) currentSCCommandQueue)->Signal(g_menuFence, ++g_menuFenceValue);

                    if (result == S_OK)
                    {
                        g_allocatorFenceValues[allocatorIdx] = g_menuFenceValue;
                        g_allocatorFence[allocatorIdx] = g_menuFence;
                    }
                    else
                        LOG_ERROR("Menu fence Signal: {:X}", (unsigned long) result);
                }

                g_allocatorRing = (allocatorIdx + 1) % NUM_BACK_BUFFERS;
                if (copyTarget != nullptr)
                    copiedShadow = true;
            }
        }
        else
        {
            if (_showRenderImGuiDebugOnce)
                LOG_INFO("!(ImGui::GetCurrentContext() && currentSCCommandQueue && g_mainRenderTargetResource[0])");

            MenuOverlayBase::HideMenu();
            _showRenderImGuiDebugOnce = false;
        }
    }

    pSwapChain->Release();
    return copiedShadow;
}

ID3D12GraphicsCommandList* MenuOverlayDx::MenuCommandList() { return g_pd3dCommandList; }

void MenuOverlayDx::CleanupRenderTarget(bool clearQueue, HWND hWnd)
{
    LOG_FUNC();

    auto fg = State::Instance().currentFG;
    if (fg != nullptr && fg->FrameGenerationContext() != nullptr && fg->IsActive())
    {
        State::Instance().fgChanged = true;
        fg->UpdateTarget();
        fg->Deactivate();
    }

    if (_dx11Device)
        CleanupRenderTargetDx11(false);
    else
        CleanupRenderTargetDx12(clearQueue);
}

bool MenuOverlayDx::Present(IDXGISwapChain* pSwapChain, UINT SyncInterval, UINT Flags,
                            const DXGI_PRESENT_PARAMETERS* pPresentParameters, IUnknown* pDevice, HWND hWnd, bool isUWP,
                            ID3D12Resource* const* shadowBuffers, UINT shadowBufferCount)
{
    if (!Config::Instance()->OverlayMenu.value_or_default())
    {
        MenuOverlayBase::Present();
        return false;
    }

    LOG_DEBUG("");

    bool copiedShadow = false;
    ID3D12CommandQueue* cq = nullptr;
    ID3D11Device* device = nullptr;
    ID3D12Device* device12 = nullptr;

    // try to obtain directx objects and find the path
    if (pDevice->QueryInterface(IID_PPV_ARGS(&device)) == S_OK)
    {
        if (!_dx11Device)
            LOG_DEBUG("D3D11Device captured");

        _dx11Device = true;
    }
    else if (pDevice->QueryInterface(IID_PPV_ARGS(&cq)) == S_OK)
    {
        if (!_dx12Device)
            LOG_DEBUG("D3D12CommandQueue captured");

        if (!CheckForRealObject(__FUNCTION__, pDevice, &currentSCCommandQueue))
            currentSCCommandQueue = pDevice;

        if (((ID3D12CommandQueue*) currentSCCommandQueue)->GetDevice(IID_PPV_ARGS(&device12)) == S_OK)
        {
            if (!_dx12Device)
                LOG_DEBUG("D3D12Device captured");

            _dx12Device = true;
        }
    }

    // Process window handle changed, update base
    if (MenuOverlayBase::Handle() != hWnd)
    {
        LOG_DEBUG("Handle changed {:X} -> {:X}", (size_t) MenuOverlayBase::Handle(), (size_t) hWnd);

        if (MenuOverlayBase::IsInited())
            MenuOverlayBase::Shutdown();

        MenuOverlayBase::Init(hWnd, isUWP);

        _isInited = false;
    }

    // Init
    if (!_isInited)
    {
        if (_dx11Device)
        {
            CleanupRenderTargetDx11(false);

            g_pd3dDevice = device;

            CreateRenderTargetDx11(pSwapChain);
            MenuOverlayBase::Dx11Ready();
            _isInited = true;
        }
        else if (_dx12Device && (g_pd3dDeviceParam != nullptr || device12 != nullptr))
        {
            if (g_pd3dDeviceParam != nullptr && device12 == nullptr)
                device12 = g_pd3dDeviceParam;

            CleanupRenderTargetDx12(true);

            g_pd3dCommandQueue = cq;
            g_pd3dDeviceParam = device12;

            MenuOverlayBase::Dx12Ready();
            _isInited = true;
        }
    }

    {
        ScopedSkipHeapCapture skipHeapCapture {};

        // Render menu
        if (_dx11Device)
            RenderImGui_DX11(pSwapChain);
        else if (_dx12Device)
            copiedShadow = RenderImGui_DX12(pSwapChain, shadowBuffers, shadowBufferCount);
    }

    // release used objects
    if (cq != nullptr)
        cq->Release();

    if (device != nullptr)
        device->Release();

    if (device12 != nullptr)
        device12->Release();

    return copiedShadow;
}

// WrongGPU edition, plugin interface 7 (RenderOverlayLayer): one overlay frame for a plugin that shows the images
// itself. Runs the menu's frame (menu key and input, FPS overlay, notifications) and draws the result into the plugin's
// texture on the menu's command list, executed on the plugin's queue. The menu blur needs the game's image, which the
// layer does not have, so it is off here.
int32_t MenuOverlayDx::RenderLayer(OptiOverlayLayerTarget& target)
{
    if (!Config::Instance()->OverlayMenu.value_or_default() || _dx11Device || State::Instance().isShuttingDown)
        return OptiOverlayLayer_Failed;

    auto* queue = static_cast<ID3D12CommandQueue*>(target.queue);
    auto* texture = static_cast<ID3D12Resource*>(target.texture);
    auto* pluginFence = static_cast<ID3D12Fence*>(target.fence);
    const HWND hWnd = static_cast<HWND>(target.hwnd);
    const auto format = static_cast<DXGI_FORMAT>(target.format);
    if (queue == nullptr || texture == nullptr || pluginFence == nullptr || hWnd == nullptr || target.width == 0 ||
        target.height == 0 ||
        (format != DXGI_FORMAT_R8G8B8A8_UNORM && format != DXGI_FORMAT_B8G8R8A8_UNORM &&
         format != DXGI_FORMAT_R16G16B16A16_FLOAT))
    {
        return OptiOverlayLayer_Failed;
    }

    ScopedSkipHeapCapture skipHeapCapture {};

    ID3D12Device* device = nullptr;
    if (queue->GetDevice(IID_PPV_ARGS(&device)) != S_OK || device == nullptr)
        return OptiOverlayLayer_Failed;
    device->Release(); // the game's device outlives the menu (as in Present)

    _dx12Device = true;
    g_layerUsed = true;

    if (MenuOverlayBase::Handle() != hWnd)
    {
        LOG_DEBUG("Handle changed {:X} -> {:X} (overlay layer)", (size_t) MenuOverlayBase::Handle(), (size_t) hWnd);

        if (MenuOverlayBase::IsInited())
            MenuOverlayBase::Shutdown();

        MenuOverlayBase::Init(hWnd, false);
        _isInited = false;
    }

    if (!_isInited)
    {
        CleanupRenderTargetDx12(true);
        g_pd3dDeviceParam = device;
        MenuOverlayBase::Dx12Ready();
        _isInited = true;
    }

    if (currentSCCommandQueue == nullptr)
        currentSCCommandQueue = queue;

    if (!MenuOverlayBase::IsInited() || ImGui::GetCurrentContext() == nullptr)
        return OptiOverlayLayer_Failed;

    ImGuiIO& io = ImGui::GetIO();
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

    if (!io.BackendRendererUserData && !InitImGuiDx12(device, format))
        return OptiOverlayLayer_Failed;

    if (g_pd3dCommandList == nullptr || g_pd3dSrvDescHeap == nullptr)
        return OptiOverlayLayer_Failed;

    if (g_layerFence == nullptr)
    {
        if (device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_layerFence)) != S_OK)
        {
            g_layerFence = nullptr;
            return OptiOverlayLayer_Failed;
        }
        g_layerFence->SetName(L"MenuLayerFence");
        g_layerFenceValue = 0;
    }

    if (g_layerRtvHeap == nullptr)
    {
        D3D12_DESCRIPTOR_HEAP_DESC desc = {};
        desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        desc.NumDescriptors = 1;
        desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
        desc.NodeMask = 1;
        if (device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&g_layerRtvHeap)) != S_OK)
        {
            g_layerRtvHeap = nullptr;
            return OptiOverlayLayer_Failed;
        }
    }

    if (!ImGui_ImplDX12_SelectRenderTargetFormat(format))
        return OptiOverlayLayer_Failed;

    ImGui_ImplDX12_NewFrame();
    MenuCommon::SetBackgroundBlur(ImTextureID_Invalid);

    MenuCommon::SetOverlayLayerFrame(true);
    const bool rendered = MenuOverlayBase::RenderMenu();
    MenuCommon::SetOverlayLayerFrame(false);
    if (!rendered)
        return OptiOverlayLayer_Empty;

    ImGui::Render();
    ImDrawData* drawData = ImGui::GetDrawData();
    if (drawData == nullptr || drawData->CmdListsCount == 0 || drawData->TotalVtxCount == 0)
        return OptiOverlayLayer_Empty;

    // The part of the texture with content: the union of every draw's clip rectangle, in texture pixels
    float minX = 1e30f, minY = 1e30f, maxX = -1e30f, maxY = -1e30f;
    for (int n = 0; n < drawData->CmdListsCount; n++)
    {
        const ImDrawList* list = drawData->CmdLists[n];
        for (const ImDrawCmd& cmd : list->CmdBuffer)
        {
            if (cmd.UserCallback != nullptr || cmd.ElemCount == 0)
                continue;
            minX = (std::min)(minX, cmd.ClipRect.x - drawData->DisplayPos.x);
            minY = (std::min)(minY, cmd.ClipRect.y - drawData->DisplayPos.y);
            maxX = (std::max)(maxX, cmd.ClipRect.z - drawData->DisplayPos.x);
            maxY = (std::max)(maxY, cmd.ClipRect.w - drawData->DisplayPos.y);
        }
    }

    const float sx = drawData->FramebufferScale.x > 0.0f ? drawData->FramebufferScale.x : 1.0f;
    const float sy = drawData->FramebufferScale.y > 0.0f ? drawData->FramebufferScale.y : 1.0f;
    const auto clampTo = [](float v, UINT limit)
    { return static_cast<LONG>((std::max)(0.0f, (std::min)(v, static_cast<float>(limit)))); };
    D3D12_RECT content = { clampTo(std::floor(minX * sx) - 1.0f, target.width),
                           clampTo(std::floor(minY * sy) - 1.0f, target.height),
                           clampTo(std::ceil(maxX * sx) + 1.0f, target.width),
                           clampTo(std::ceil(maxY * sy) + 1.0f, target.height) };
    if (content.right <= content.left || content.bottom <= content.top)
        return OptiOverlayLayer_Empty;

    const UINT allocatorIdx = g_allocatorRing;
    if (!WaitMenuAllocator(allocatorIdx))
        return OptiOverlayLayer_Failed;

    ID3D12CommandAllocator* commandAllocator = g_commandAllocators[allocatorIdx];
    if (commandAllocator == nullptr || commandAllocator->Reset() != S_OK ||
        g_pd3dCommandList->Reset(commandAllocator, nullptr) != S_OK)
    {
        LOG_ERROR("Overlay layer: command list reset failed");
        return OptiOverlayLayer_Failed;
    }

    D3D12_RENDER_TARGET_VIEW_DESC rtvDesc = {};
    rtvDesc.Format = format;
    rtvDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = g_layerRtvHeap->GetCPUDescriptorHandleForHeapStart();
    device->CreateRenderTargetView(texture, &rtvDesc, rtv);

    D3D12_RESOURCE_BARRIER barrier = {};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = { texture, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COMMON,
                           D3D12_RESOURCE_STATE_RENDER_TARGET };
    g_pd3dCommandList->ResourceBarrier(1, &barrier);

    // Only the content rectangle is read by the plugin, so only it is cleared
    const float transparent[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    g_pd3dCommandList->ClearRenderTargetView(rtv, transparent, 1, &content);
    g_pd3dCommandList->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    g_pd3dCommandList->SetDescriptorHeaps(1, &g_pd3dSrvDescHeap);

    // ImGui's pipeline blends colour with SrcAlpha / InvSrcAlpha and alpha with One / InvSrcAlpha, so drawing onto a
    // transparent target leaves premultiplied colour and the coverage in alpha
    ImGui_ImplDX12_RenderDrawData(drawData, g_pd3dCommandList);

    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
    g_pd3dCommandList->ResourceBarrier(1, &barrier);

    if (g_pd3dCommandList->Close() != S_OK)
    {
        LOG_ERROR("Overlay layer: command list close failed");
        return OptiOverlayLayer_Failed;
    }

    ID3D12CommandList* lists[] = { g_pd3dCommandList };
    queue->ExecuteCommandLists(1, lists);

    if (queue->Signal(g_layerFence, ++g_layerFenceValue) == S_OK)
    {
        g_allocatorFenceValues[allocatorIdx] = g_layerFenceValue;
        g_allocatorFence[allocatorIdx] = g_layerFence;
    }
    g_allocatorRing = (allocatorIdx + 1) % NUM_BACK_BUFFERS;

    if (queue->Signal(pluginFence, target.fenceValue) != S_OK)
        return OptiOverlayLayer_Failed;

    target.contentLeft = content.left;
    target.contentTop = content.top;
    target.contentRight = content.right;
    target.contentBottom = content.bottom;
    return OptiOverlayLayer_Drawn;
}

void MenuOverlayDx::ApplyThemeStyle() { MenuOverlayBase::ApplyThemeStyle(); }
