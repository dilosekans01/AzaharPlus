// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include <array>

#include "common/logging/log.h"
#include "video_core/renderer_d3d11/d3d11_device.h"

namespace D3D11 {

Device::~Device() {
    if (context) {
        context->ClearState();
        context->Flush();
    }
    secondary_backbuffer.Reset();
    backbuffer.Reset();
    secondary_swapchain.Reset();
    swapchain.Reset();
    factory.Reset();
    context.Reset();
    device.Reset();
}

bool Device::CreateSwapChainInternal(HWND hwnd, u32 width, u32 height, bool vsync,
                                     ComPtr<IDXGISwapChain1>& out_swapchain,
                                     ComPtr<ID3D11Texture2D>& out_backbuffer) {
    if (!hwnd || width == 0 || height == 0) {
        return false;
    }

    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = width;
    desc.Height = height;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.Stereo = FALSE;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    desc.AlphaMode = DXGI_ALPHA_MODE_UNSPECIFIED;
    desc.Flags = 0;

    HRESULT hr = factory->CreateSwapChainForHwnd(device.Get(), hwnd, &desc, nullptr, nullptr,
                                                 out_swapchain.GetAddressOf());
    if (FAILED(hr)) {
        LOG_ERROR(Render, "Failed to create Direct3D 11 swap chain: {:#x}", static_cast<u32>(hr));
        return false;
    }
    factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);

    hr = out_swapchain->GetBuffer(0, IID_PPV_ARGS(out_backbuffer.GetAddressOf()));
    if (FAILED(hr)) {
        LOG_ERROR(Render, "Failed to obtain Direct3D 11 back buffer: {:#x}",
                  static_cast<u32>(hr));
        return false;
    }
    return true;
}

bool Device::Create(HWND hwnd, u32 width, u32 height, bool vsync) {
    if (device) {
        return true;
    }

    D3D_FEATURE_LEVEL requested[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, requested,
                                   static_cast<UINT>(std::size(requested)), D3D11_SDK_VERSION,
                                   device.GetAddressOf(), &feature_level, context.GetAddressOf());
    if (FAILED(hr)) {
        LOG_WARNING(Render, "Failed to create Direct3D 11.1 device, retrying with 11.0: {:#x}",
                    static_cast<u32>(hr));
        const D3D_FEATURE_LEVEL fallback[] = {D3D_FEATURE_LEVEL_11_0};
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, fallback,
                               static_cast<UINT>(std::size(fallback)), D3D11_SDK_VERSION,
                               device.GetAddressOf(), &feature_level, context.GetAddressOf());
    }
    if (FAILED(hr)) {
        LOG_CRITICAL(Render, "Failed to create Direct3D 11 device: {:#x}", static_cast<u32>(hr));
        return false;
    }

    ComPtr<IDXGIDevice> dxgi_device;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory> factory0;
    hr = device.As(&dxgi_device);
    if (SUCCEEDED(hr)) {
        hr = dxgi_device->GetAdapter(adapter.GetAddressOf());
    }
    if (SUCCEEDED(hr)) {
        hr = adapter->GetParent(IID_PPV_ARGS(factory0.GetAddressOf()));
    }
    if (SUCCEEDED(hr)) {
        hr = factory0.As(&factory);
    }
    if (FAILED(hr) || !factory) {
        LOG_CRITICAL(Render, "Failed to obtain Direct3D 11 DXGI factory: {:#x}",
                     static_cast<u32>(hr));
        return false;
    }

    main_vsync = vsync;
    main_width = width;
    main_height = height;
    if (!CreateSwapChainInternal(hwnd, width, height, vsync, swapchain, backbuffer)) {
        return false;
    }
    return true;
}

bool Device::CreateSwapChain(HWND hwnd, u32 width, u32 height, bool vsync, bool secondary) {
    if (!device) {
        return false;
    }
    if (!secondary) {
        main_vsync = vsync;
        main_width = width;
        main_height = height;
        return !swapchain || CreateSwapChainInternal(hwnd, width, height, vsync, swapchain,
                                                     backbuffer);
    }
    secondary_vsync = vsync;
    secondary_width = width;
    secondary_height = height;
    return CreateSwapChainInternal(hwnd, width, height, vsync, secondary_swapchain,
                                   secondary_backbuffer);
}

void Device::AcquireBackBuffer(bool secondary) {
    ComPtr<IDXGISwapChain1>& chain = secondary ? secondary_swapchain : swapchain;
    ComPtr<ID3D11Texture2D>& buffer = secondary ? secondary_backbuffer : backbuffer;
    if (chain) {
        buffer.Reset();
        chain->GetBuffer(0, IID_PPV_ARGS(buffer.GetAddressOf()));
    }
}

void Device::ResizeSwapChain(u32 width, u32 height, bool secondary) {
    if (width == 0 || height == 0) {
        return;
    }
    if (context) {
        context->OMSetRenderTargets(0, nullptr, nullptr);
    }
    if (!secondary && swapchain && (width != main_width || height != main_height)) {
        // ResizeBuffers fails while any reference to the old back buffer exists.
        backbuffer.Reset();
        const HRESULT hr =
            swapchain->ResizeBuffers(2, width, height, DXGI_FORMAT_B8G8R8A8_UNORM, 0);
        if (SUCCEEDED(hr)) {
            main_width = width;
            main_height = height;
            AcquireBackBuffer(false);
        } else {
            AcquireBackBuffer(false);
            LOG_ERROR(Render, "Failed to resize Direct3D 11 swap chain: {:#x}", static_cast<u32>(hr));
        }
    } else if (secondary && secondary_swapchain &&
               (width != secondary_width || height != secondary_height)) {
        secondary_backbuffer.Reset();
        const HRESULT hr =
            secondary_swapchain->ResizeBuffers(2, width, height, DXGI_FORMAT_B8G8R8A8_UNORM, 0);
        if (SUCCEEDED(hr)) {
            secondary_width = width;
            secondary_height = height;
            AcquireBackBuffer(true);
        } else {
            AcquireBackBuffer(true);
            LOG_ERROR(Render, "Failed to resize Direct3D 11 secondary swap chain: {:#x}",
                      static_cast<u32>(hr));
        }
    }
}

void Device::Present(bool secondary) {
    IDXGISwapChain1* chain = secondary ? secondary_swapchain.Get() : swapchain.Get();
    if (!chain) {
        return;
    }
    const bool vsync = secondary ? secondary_vsync : main_vsync;
    chain->Present(vsync ? 1 : 0, 0);
}

void Device::Flush() {
    if (context) {
        context->Flush();
    }
}

ComPtr<ID3D11Texture2D> Device::CreateTexture2D(const D3D11_TEXTURE2D_DESC& desc,
                                                const D3D11_SUBRESOURCE_DATA* data) const {
    ComPtr<ID3D11Texture2D> texture;
    if (!device) {
        return texture;
    }
    const HRESULT hr = device->CreateTexture2D(&desc, data, texture.GetAddressOf());
    if (FAILED(hr)) {
        LOG_ERROR(Render, "Failed to create Direct3D 11 texture ({}x{}, fmt={}): {:#x}", desc.Width,
                  desc.Height, static_cast<u32>(desc.Format), static_cast<u32>(hr));
        texture.Reset();
    }
    return texture;
}

ComPtr<ID3D11Buffer> Device::CreateBuffer(const D3D11_BUFFER_DESC& desc,
                                          const D3D11_SUBRESOURCE_DATA* data) const {
    ComPtr<ID3D11Buffer> buffer;
    if (!device) {
        return buffer;
    }
    const HRESULT hr = device->CreateBuffer(&desc, data, buffer.GetAddressOf());
    if (FAILED(hr)) {
        LOG_ERROR(Render, "Failed to create Direct3D 11 buffer ({} bytes): {:#x}", desc.ByteWidth,
                  static_cast<u32>(hr));
        buffer.Reset();
    }
    return buffer;
}

} // namespace D3D11
