// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include "common/common_types.h"

namespace D3D11 {

using Microsoft::WRL::ComPtr;

/// Owns the Direct3D 11 device, immediate context and presentation swap chains.
class Device {
public:
    Device() = default;
    ~Device();

    Device(const Device&) = delete;
    Device& operator=(const Device&) = delete;

    /// Creates the device and the main swap chain for the given native window handle.
    bool Create(HWND hwnd, u32 width, u32 height, bool vsync);
    /// Creates an additional swap chain (secondary window) on the same device.
    bool CreateSwapChain(HWND hwnd, u32 width, u32 height, bool vsync, bool secondary);
    void ResizeSwapChain(u32 width, u32 height, bool secondary = false);
    void Present(bool secondary = false);
    void Flush();

    [[nodiscard]] bool IsValid() const noexcept {
        return device != nullptr;
    }

    [[nodiscard]] ID3D11Device* GetDevice() const noexcept {
        return device.Get();
    }

    [[nodiscard]] ID3D11DeviceContext* GetContext() const noexcept {
        return context.Get();
    }

    [[nodiscard]] IDXGISwapChain1* GetSwapChain(bool secondary = false) const noexcept {
        return secondary ? secondary_swapchain.Get() : swapchain.Get();
    }

    [[nodiscard]] ID3D11Texture2D* GetBackBuffer(bool secondary = false) const noexcept {
        return secondary ? secondary_backbuffer.Get() : backbuffer.Get();
    }

    [[nodiscard]] u32 GetFeatureLevel() const noexcept {
        return static_cast<u32>(feature_level);
    }

    ComPtr<ID3D11Texture2D> CreateTexture2D(const D3D11_TEXTURE2D_DESC& desc,
                                            const D3D11_SUBRESOURCE_DATA* data = nullptr) const;
    ComPtr<ID3D11Buffer> CreateBuffer(const D3D11_BUFFER_DESC& desc,
                                      const D3D11_SUBRESOURCE_DATA* data = nullptr) const;

private:
    bool CreateSwapChainInternal(HWND hwnd, u32 width, u32 height, bool vsync,
                                 ComPtr<IDXGISwapChain1>& out_swapchain,
                                 ComPtr<ID3D11Texture2D>& out_backbuffer);
    void AcquireBackBuffer(bool secondary);

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGIFactory2> factory;

    ComPtr<IDXGISwapChain1> swapchain;
    ComPtr<IDXGISwapChain1> secondary_swapchain;
    ComPtr<ID3D11Texture2D> backbuffer;
    ComPtr<ID3D11Texture2D> secondary_backbuffer;

    D3D_FEATURE_LEVEL feature_level = D3D_FEATURE_LEVEL_11_0;
    u32 main_width = 0;
    u32 main_height = 0;
    u32 secondary_width = 0;
    u32 secondary_height = 0;
    bool main_vsync = true;
    bool secondary_vsync = true;
};

} // namespace D3D11
