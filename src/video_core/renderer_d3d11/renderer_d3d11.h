// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <d3d11.h>
#include <wrl/client.h>

#include <array>
#include <memory>

#include "common/vector_math.h"
#include "video_core/pica/regs_lcd.h"
#include "video_core/renderer_base.h"
#include "video_core/renderer_d3d11/d3d11_device.h"
#include "video_core/renderer_d3d11/d3d11_rasterizer.h"

namespace Layout {
struct FramebufferLayout;
}

namespace Core {
class System;
}

namespace Pica {
class PicaCore;
struct FramebufferConfig;
} // namespace Pica

namespace Frontend {
class EmuWindow;
}

namespace D3D11 {

class RendererD3D11 : public VideoCore::RendererBase {
public:
    RendererD3D11(Core::System& system, Pica::PicaCore& pica, Frontend::EmuWindow& window,
                  Frontend::EmuWindow* secondary_window);
    ~RendererD3D11() override;

    [[nodiscard]] VideoCore::RasterizerInterface* Rasterizer() override {
        return rasterizer.get();
    }

    void SwapBuffers() override;
    void TryPresent(int timeout_ms, bool is_secondary) override;

private:
    bool InitializePresentResources();
    bool CreateSwapChainForWindow(Frontend::EmuWindow& window, bool secondary);
    void PrepareRendertarget();
    void RenderScreenshot();
    void DrawScreens(const Layout::FramebufferLayout& layout, ID3D11RenderTargetView* rtv,
                     u32 width, u32 height, bool flipped = false);
    void DrawScreenQuad(const Layout::FramebufferLayout& layout, u32 x, u32 y, u32 w, u32 h,
                        const ScreenInfo& info, bool fill, const Common::Vec3<u8>& fill_color,
                        int mode, float opacity, bool right_eye = false,
                        const ScreenInfo* right_info = nullptr, float layout_width = 0,
                        float layout_height = 0);
    void UpdatePresentConstants(int mode, float opacity, const Common::Vec3<u8>& fill_color);
    void BindPresentState();

    Pica::PicaCore& pica;
    Device device;
    std::unique_ptr<RasterizerD3D11> rasterizer;

    std::array<ScreenInfo, 3> screen_infos{};
    std::array<bool, 3> screen_fill_enabled{};
    std::array<Common::Vec3<u8>, 3> screen_fill_colors{};

    ComPtr<ID3D11VertexShader> present_vs;
    ComPtr<ID3D11PixelShader> present_ps;
    ComPtr<ID3D11InputLayout> present_layout;
    ComPtr<ID3D11Buffer> present_cb;
    ComPtr<ID3D11Buffer> present_vb;
    ComPtr<ID3D11SamplerState> present_sampler;
    ComPtr<ID3D11BlendState> present_blend;
    ComPtr<ID3D11DepthStencilState> present_depth;
    ComPtr<ID3D11RasterizerState> present_raster;
    ComPtr<ID3D11RenderTargetView> main_rtv;
    ComPtr<ID3D11RenderTargetView> secondary_rtv;
    ComPtr<ID3D11ShaderResourceView> null_srv;

    bool present_resources_ready{};
    bool secondary_ready{};
};

} // namespace D3D11
