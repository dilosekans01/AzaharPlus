// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include <algorithm>
#include <cstring>

#include "common/logging/log.h"
#include "common/settings.h"
#include "core/core.h"
#include "core/frontend/emu_window.h"
#include "core/frontend/framebuffer_layout.h"
#include "core/memory.h"
#include "video_core/pica/pica_core.h"
#include "video_core/pica/regs_external.h"
#include "video_core/rasterizer_cache/pixel_format.h"
#include "video_core/renderer_d3d11/d3d11_shader_util.h"
#include "video_core/renderer_d3d11/renderer_d3d11.h"

namespace D3D11 {

namespace {

constexpr char kPresentHLSL[] = R"(
cbuffer PresentCB : register(b0) {
    int mode;
    float opacity;
    float pad0;
    float pad1;
    float4 fill_color;
};

Texture2D<float4> tex_l : register(t0);
Texture2D<float4> tex_r : register(t1);
SamplerState samp : register(s0);

struct VSIn {
    float2 pos : POSITION;
    float2 uv : TEXCOORD0;
};

struct VSOut {
    float4 pos : SV_Position;
    float2 uv : TEXCOORD0;
};

VSOut VSMain(VSIn input) {
    VSOut o;
    o.pos = float4(input.pos, 0.0, 1.0);
    o.uv = input.uv;
    return o;
}

float4 PSMain(VSOut input) : SV_Target {
    if (mode == 4) {
        return float4(fill_color.rgb, 1.0);
    }
    float4 l = tex_l.Sample(samp, input.uv);
    if (mode == 0) {
        return float4(l.rgb, 1.0);
    }
    float4 r = tex_r.Sample(samp, input.uv);
    if (mode == 1) {
        // Anaglyph red-cyan shader based on the Dubois least-squares projection matrices.
        float3 left_color = float3(
             0.437 * l.r + 0.449 * l.g + 0.164 * l.b,
            -0.062 * l.r - 0.062 * l.g - 0.024 * l.b,
            -0.048 * l.r - 0.050 * l.g - 0.017 * l.b);
        float3 right_color = float3(
            -0.011 * r.r - 0.032 * r.g - 0.007 * r.b,
             0.377 * r.r + 0.761 * r.g + 0.009 * r.b,
            -0.026 * r.r - 0.093 * r.g + 1.234 * r.b);
        return float4(left_color + right_color, 1.0);
    }
    bool odd = (uint(input.pos.y) & 1u) != 0u;
    if (mode == 3) {
        odd = !odd;
    }
    float4 result = odd ? r : l;
    return float4(result.rgb, 1.0);
}
)";

constexpr u32 kVBBytes = 6 * 4 * 4; // 6 vertices * 4 floats

struct alignas(16) PresentConstants {
    s32 mode;
    float opacity;
    float pad0;
    float pad1;
    float fill_color[4];
};

struct PresentVertex {
    float x, y;
    float u, v;
};

Common::Rectangle<u32> NormalizeRect(const Common::Rectangle<u32>& rect) {
    return Common::Rectangle<u32>{std::min(rect.left, rect.right), std::min(rect.top, rect.bottom),
                                  std::max(rect.left, rect.right), std::max(rect.top, rect.bottom)};
}

} // Anonymous namespace

RendererD3D11::RendererD3D11(Core::System& system, Pica::PicaCore& pica_,
                             Frontend::EmuWindow& window, Frontend::EmuWindow* secondary_window)
    : VideoCore::RendererBase{system, window, secondary_window}, pica{pica_} {
    if (!InitializeShaderCompiler()) {
        LOG_CRITICAL(Render, "Failed to initialize the Direct3D 11 shader compiler");
    }

    const auto& layout = render_window.GetFramebufferLayout();
    const u32 init_width = layout.width ? layout.width : 800;
    const u32 init_height = layout.height ? layout.height : 480;
    const auto wsi = render_window.GetWindowInfo();
    HWND hwnd = static_cast<HWND>(wsi.render_surface);
    if (!device.Create(hwnd, init_width, init_height, Settings::values.use_vsync.GetValue())) {
        LOG_CRITICAL(Render, "Failed to initialize Direct3D 11 device");
        return;
    }

    rasterizer = std::make_unique<RasterizerD3D11>(system.Memory(), pica, system.CustomTexManager(),
                                                   *this, device);
    if (!InitializePresentResources()) {
        LOG_CRITICAL(Render, "Failed to initialize Direct3D 11 presentation resources");
    }
}

RendererD3D11::~RendererD3D11() = default;

bool RendererD3D11::InitializePresentResources() {
    if (present_resources_ready) {
        return true;
    }
    ID3D11Device* dev = device.GetDevice();
    auto vs_blob = CompileHLSL(kPresentHLSL, "VSMain", "vs_5_0", "d3d11_present_vs");
    auto ps_blob = CompileHLSL(kPresentHLSL, "PSMain", "ps_5_0", "d3d11_present_ps");
    if (!vs_blob || !ps_blob) {
        return false;
    }
    if (FAILED(dev->CreateVertexShader(vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(),
                                       nullptr, present_vs.GetAddressOf())) ||
        FAILED(dev->CreatePixelShader(ps_blob->GetBufferPointer(), ps_blob->GetBufferSize(), nullptr,
                                      present_ps.GetAddressOf()))) {
        return false;
    }

    const D3D11_INPUT_ELEMENT_DESC elements[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    if (FAILED(dev->CreateInputLayout(elements, 2, vs_blob->GetBufferPointer(),
                                      vs_blob->GetBufferSize(), present_layout.GetAddressOf()))) {
        return false;
    }

    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = sizeof(PresentConstants);
    desc.Usage = D3D11_USAGE_DYNAMIC;
    desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(dev->CreateBuffer(&desc, nullptr, present_cb.GetAddressOf()))) {
        return false;
    }
    desc.ByteWidth = kVBBytes;
    desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(dev->CreateBuffer(&desc, nullptr, present_vb.GetAddressOf()))) {
        return false;
    }

    D3D11_SAMPLER_DESC samp{};
    samp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    samp.AddressU = samp.AddressV = samp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    samp.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(dev->CreateSamplerState(&samp, present_sampler.GetAddressOf()))) {
        return false;
    }

    D3D11_BLEND_DESC blend{};
    blend.RenderTarget[0].BlendEnable = TRUE;
    blend.RenderTarget[0].SrcBlend = D3D11_BLEND_BLEND_FACTOR;
    blend.RenderTarget[0].DestBlend = D3D11_BLEND_INV_BLEND_FACTOR;
    blend.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    blend.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_BLEND_FACTOR;
    blend.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_BLEND_FACTOR;
    blend.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    blend.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(dev->CreateBlendState(&blend, present_blend.GetAddressOf()))) {
        return false;
    }

    D3D11_DEPTH_STENCIL_DESC ds{};
    ds.DepthEnable = FALSE;
    ds.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    ds.DepthFunc = D3D11_COMPARISON_ALWAYS;
    if (FAILED(dev->CreateDepthStencilState(&ds, present_depth.GetAddressOf()))) {
        return false;
    }

    D3D11_RASTERIZER_DESC raster{};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;
    raster.DepthClipEnable = FALSE;
    raster.ScissorEnable = FALSE;
    if (FAILED(dev->CreateRasterizerState(&raster, present_raster.GetAddressOf()))) {
        return false;
    }

    D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc{};
    srv_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srv_desc.Texture2D.MipLevels = 1;
    ComPtr<ID3D11Texture2D> null_tex;
    D3D11_TEXTURE2D_DESC tex_desc{};
    tex_desc.Width = 1;
    tex_desc.Height = 1;
    tex_desc.MipLevels = 1;
    tex_desc.ArraySize = 1;
    tex_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    tex_desc.SampleDesc.Count = 1;
    tex_desc.Usage = D3D11_USAGE_DEFAULT;
    tex_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const u32 zero = 0;
    D3D11_SUBRESOURCE_DATA init{&zero, 4, 4};
    null_tex = device.CreateTexture2D(tex_desc, &init);
    if (null_tex) {
        dev->CreateShaderResourceView(null_tex.Get(), &srv_desc, null_srv.GetAddressOf());
    }

    present_resources_ready = true;
    return true;
}

bool RendererD3D11::CreateSwapChainForWindow(Frontend::EmuWindow& window, bool secondary) {
    const auto& layout = window.GetFramebufferLayout();
    const u32 width = layout.width ? layout.width : 800;
    const u32 height = layout.height ? layout.height : 480;
    if (!secondary) {
        return true;
    }
    if (secondary_ready && device.GetSwapChain(true)) {
        device.GetContext()->OMSetRenderTargets(0, nullptr, nullptr);
        secondary_rtv.Reset();
        device.ResizeSwapChain(width, height, true);
    } else {
        const auto wsi = window.GetWindowInfo();
        HWND hwnd = static_cast<HWND>(wsi.render_surface);
        if (!device.CreateSwapChain(hwnd, width, height, Settings::values.use_vsync.GetValue(),
                                    true)) {
            return false;
        }
        secondary_ready = true;
    }
    secondary_rtv.Reset();
    if (device.GetBackBuffer(true)) {
        device.GetDevice()->CreateRenderTargetView(device.GetBackBuffer(true), nullptr,
                                                   secondary_rtv.GetAddressOf());
    }
    return secondary_rtv != nullptr;
}

void RendererD3D11::PrepareRendertarget() {
    const auto& framebuffer_config = pica.regs.framebuffer_config;
    const auto& regs_lcd = pica.regs_lcd;
    for (u32 i = 0; i < 3; ++i) {
        const u32 fb_id = i == 2 ? 1 : 0;
        const auto& framebuffer = framebuffer_config[fb_id];
        const auto color_fill = fb_id == 0 ? regs_lcd.color_fill_top : regs_lcd.color_fill_bottom;
        if (color_fill.is_enabled) {
            screen_fill_enabled[i] = true;
            screen_fill_colors[i] = color_fill.AsVector();
            screen_infos[i].display_srv.Reset();
            continue;
        }
        screen_fill_enabled[i] = false;

        bool right_eye = (i == 1);
        if (framebuffer.address_right1 == 0 || framebuffer.address_right2 == 0) {
            right_eye = false;
        }
        const PAddr framebuffer_addr =
            framebuffer.active_fb == 0
                ? (!right_eye ? framebuffer.address_left1 : framebuffer.address_right1)
                : (!right_eye ? framebuffer.address_left2 : framebuffer.address_right2);
        const int bpp = Pica::BytesPerPixel(framebuffer.color_format);
        const u32 pixel_stride = framebuffer.stride / std::max(bpp, 1);

        ScreenInfo info{};
        if (rasterizer->AllocateScreenSurface(framebuffer, framebuffer_addr, pixel_stride, info)) {
            screen_infos[i] = std::move(info);
        } else {
            screen_infos[i].display_srv.Reset();
        }
    }
}

void RendererD3D11::UpdatePresentConstants(int mode, float opacity,
                                           const Common::Vec3<u8>& fill_color) {
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(device.GetContext()->Map(present_cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0,
                                        &mapped))) {
        return;
    }
    PresentConstants constants{};
    constants.mode = mode;
    constants.opacity = opacity;
    constants.fill_color[0] = fill_color.x / 255.0f;
    constants.fill_color[1] = fill_color.y / 255.0f;
    constants.fill_color[2] = fill_color.z / 255.0f;
    constants.fill_color[3] = 1.0f;
    std::memcpy(mapped.pData, &constants, sizeof(constants));
    device.GetContext()->Unmap(present_cb.Get(), 0);
}

void RendererD3D11::BindPresentState() {
    auto* ctx = device.GetContext();
    ID3D11Buffer* cb = present_cb.Get();
    ctx->IASetInputLayout(present_layout.Get());
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(present_vs.Get(), nullptr, 0);
    ctx->PSSetShader(present_ps.Get(), nullptr, 0);
    ctx->PSSetConstantBuffers(0, 1, &cb);
    ctx->OMSetBlendState(present_blend.Get(), nullptr, 0xFFFFFFFF);
    ctx->OMSetDepthStencilState(present_depth.Get(), 0);
    ctx->RSSetState(present_raster.Get());
}

void RendererD3D11::DrawScreenQuad(const Layout::FramebufferLayout& layout, u32 x, u32 y, u32 w,
                                   u32 h, const ScreenInfo& info, bool fill,
                                   const Common::Vec3<u8>& fill_color, int mode, float opacity,
                                   bool right_eye, const ScreenInfo* right_info,
                                   float layout_width, float layout_height) {
    if (w == 0 || h == 0) {
        return;
    }
    auto* ctx = device.GetContext();
    if (layout_width <= 0.0f) {
        layout_width = static_cast<float>(layout.width);
    }
    if (layout_height <= 0.0f) {
        layout_height = static_cast<float>(layout.height);
    }

    const float x0 = static_cast<float>(x);
    const float y0 = static_cast<float>(y);
    const float x1 = static_cast<float>(x + w);
    const float y1 = static_cast<float>(y + h);
    const auto to_ndc = [&](float px, float py) {
        return std::array<float, 2>{(px / layout_width) * 2.0f - 1.0f,
                                    1.0f - (py / layout_height) * 2.0f};
    };

    const auto& t = info.display_texcoords;
    const auto orientation = layout.is_rotated ? Layout::DisplayOrientation::Landscape
                                               : Layout::DisplayOrientation::Portrait;

    // The guest framebuffer memory is transposed relative to screen space, so the texcoord
    // rectangle fields are used exactly as the OpenGL and Vulkan presenters use them.
    std::array<std::array<float, 2>, 4> uv_corners{};
    switch (orientation) {
    case Layout::DisplayOrientation::Landscape:
        uv_corners = {{{t.bottom, t.left},
                       {t.bottom, t.right},
                       {t.top, t.left},
                       {t.top, t.right}}};
        break;
    case Layout::DisplayOrientation::Portrait:
        uv_corners = {{{t.bottom, t.right},
                       {t.top, t.right},
                       {t.bottom, t.left},
                       {t.top, t.left}}};
        break;
    case Layout::DisplayOrientation::LandscapeFlipped:
        uv_corners = {{{t.top, t.right},
                       {t.top, t.left},
                       {t.bottom, t.right},
                       {t.bottom, t.left}}};
        break;
    case Layout::DisplayOrientation::PortraitFlipped:
        uv_corners = {{{t.top, t.left},
                       {t.bottom, t.left},
                       {t.top, t.right},
                       {t.bottom, t.right}}};
        break;
    }

    const auto pos_tl = to_ndc(x0, y0);
    const auto pos_tr = to_ndc(x1, y0);
    const auto pos_bl = to_ndc(x0, y1);
    const auto pos_br = to_ndc(x1, y1);
    const std::array<PresentVertex, 6> vertices = {{
        {pos_tl[0], pos_tl[1], uv_corners[0][0], uv_corners[0][1]},
        {pos_tr[0], pos_tr[1], uv_corners[1][0], uv_corners[1][1]},
        {pos_bl[0], pos_bl[1], uv_corners[2][0], uv_corners[2][1]},
        {pos_tr[0], pos_tr[1], uv_corners[1][0], uv_corners[1][1]},
        {pos_br[0], pos_br[1], uv_corners[3][0], uv_corners[3][1]},
        {pos_bl[0], pos_bl[1], uv_corners[2][0], uv_corners[2][1]},
    }};

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(ctx->Map(present_vb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        return;
    }
    std::memcpy(mapped.pData, vertices.data(), sizeof(PresentVertex) * vertices.size());
    ctx->Unmap(present_vb.Get(), 0);

    UpdatePresentConstants(fill ? 4 : mode, opacity, fill_color);
    const float blend_factor[4] = {opacity, opacity, opacity, opacity};
    ctx->OMSetBlendState(present_blend.Get(), blend_factor, 0xFFFFFFFF);

    ID3D11ShaderResourceView* srvs[2] = {fill ? null_srv.Get()
                                              : (info.display_srv ? info.display_srv.Get()
                                                                  : null_srv.Get()),
                                         fill ? null_srv.Get() : nullptr};
    if (!fill) {
        srvs[1] = (right_info && right_info->display_srv) ? right_info->display_srv.Get()
                                                          : srvs[0];
    }
    ID3D11SamplerState* sampler = present_sampler.Get();
    ctx->PSSetShaderResources(0, 2, srvs);
    ctx->PSSetSamplers(0, 1, &sampler);

    UINT stride = sizeof(PresentVertex);
    UINT offset = 0;
    ID3D11Buffer* vb = present_vb.Get();
    ctx->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
    ctx->Draw(static_cast<UINT>(vertices.size()), 0);
}

void RendererD3D11::DrawScreens(const Layout::FramebufferLayout& layout,
                                ID3D11RenderTargetView* rtv, u32 width, u32 height, bool flipped) {
    if (!present_resources_ready || !rtv) {
        return;
    }
    auto* ctx = device.GetContext();
    (void)flipped;
    const float clear_color[4] = {Settings::values.bg_red.GetValue(),
                                  Settings::values.bg_green.GetValue(),
                                  Settings::values.bg_blue.GetValue(), 1.0f};
    ctx->ClearRenderTargetView(rtv, clear_color);
    ID3D11RenderTargetView* rtvs[] = {rtv};
    ctx->OMSetRenderTargets(1, rtvs, nullptr);

    D3D11_VIEWPORT vp{};
    vp.TopLeftX = 0.0f;
    vp.TopLeftY = 0.0f;
    vp.Width = static_cast<float>(width);
    vp.Height = static_cast<float>(height);
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    ctx->RSSetViewports(1, &vp);
    BindPresentState();

    const bool swap_eyes = Settings::values.swap_eyes_3d.GetValue();
    const int left_eye = swap_eyes ? 1 : 0;
    const int right_eye = swap_eyes ? 0 : 1;
    const bool swap_screens = Settings::values.swap_screen.GetValue();
    const float top_layer_opacity = swap_screens ? layout.top_opacity : 1.0f;
    const float bottom_layer_opacity = swap_screens ? 1.0f : layout.bottom_opacity;

    const auto draw_top = [&](const Common::Rectangle<u32>& rect, bool is_additional) {
        const auto r = NormalizeRect(rect);
        const float x = static_cast<float>(r.left);
        const float y = static_cast<float>(r.top);
        const float w = static_cast<float>(r.GetWidth());
        const float h = static_cast<float>(r.GetHeight());
        const float layer_opacity = is_additional ? 1.0f : top_layer_opacity;
        const auto& l_info = screen_infos[left_eye];
        const auto& r_info = screen_infos[right_eye];
        const bool l_fill = screen_fill_enabled[left_eye];
        const bool r_fill = screen_fill_enabled[right_eye];

        switch (layout.render_3d_mode) {
        case Settings::StereoRenderOption::Off: {
            const int eye = static_cast<int>(Settings::values.mono_render_option.GetValue());
            const auto& info = screen_infos[eye];
            DrawScreenQuad(layout, r.left, r.top, r.GetWidth(), r.GetHeight(), info,
                           screen_fill_enabled[eye], screen_fill_colors[eye], 0, layer_opacity,
                           false, &info);
            break;
        }
        case Settings::StereoRenderOption::SideBySide: {
            DrawScreenQuad(layout, static_cast<u32>(x / 2), r.top, static_cast<u32>(w / 2),
                           r.GetHeight(), l_info, l_fill, screen_fill_colors[left_eye], 0,
                           layer_opacity, false, &l_info);
            DrawScreenQuad(layout, static_cast<u32>(x / 2 + layout.width / 2), r.top,
                           static_cast<u32>(w / 2), r.GetHeight(), r_info, r_fill,
                           screen_fill_colors[right_eye], 0, layer_opacity, true, &r_info);
            break;
        }
        case Settings::StereoRenderOption::CardboardVR:
        case Settings::StereoRenderOption::SideBySideFull: {
            DrawScreenQuad(layout, r.left, r.top, r.GetWidth(), r.GetHeight(), l_info, l_fill,
                           screen_fill_colors[left_eye], 0, layer_opacity, false, &l_info);
            const u32 right_x = layout.render_3d_mode == Settings::StereoRenderOption::CardboardVR
                                    ? static_cast<u32>(layout.cardboard.top_screen_right_eye +
                                                       layout.width / 2)
                                    : static_cast<u32>(r.left + layout.width / 2);
            DrawScreenQuad(layout, right_x, r.top, r.GetWidth(), r.GetHeight(), r_info, r_fill,
                           screen_fill_colors[right_eye], 0, layer_opacity, true, &r_info);
            break;
        }
        case Settings::StereoRenderOption::Anaglyph:
        case Settings::StereoRenderOption::Interlaced:
        case Settings::StereoRenderOption::ReverseInterlaced: {
            int mode = 1;
            if (layout.render_3d_mode == Settings::StereoRenderOption::Interlaced) {
                mode = 2;
            } else if (layout.render_3d_mode == Settings::StereoRenderOption::ReverseInterlaced) {
                mode = 3;
            }
            DrawScreenQuad(layout, r.left, r.top, r.GetWidth(), r.GetHeight(), l_info, l_fill,
                           screen_fill_colors[left_eye], mode, layer_opacity, false, &r_info);
            break;
        }
        }
    };

    const auto draw_bottom = [&](const Common::Rectangle<u32>& rect, bool is_additional) {
        const auto r = NormalizeRect(rect);
        const float layer_opacity = is_additional ? 1.0f : bottom_layer_opacity;
        const auto& info = screen_infos[2];
        const bool fill = screen_fill_enabled[2];
        const auto& color = screen_fill_colors[2];
        switch (layout.render_3d_mode) {
        case Settings::StereoRenderOption::Off:
            DrawScreenQuad(layout, r.left, r.top, r.GetWidth(), r.GetHeight(), info, fill, color, 0,
                           layer_opacity, false, &info);
            break;
        case Settings::StereoRenderOption::SideBySide:
            DrawScreenQuad(layout, static_cast<u32>(r.left / 2), r.top,
                           static_cast<u32>(r.GetWidth() / 2), r.GetHeight(), info, fill, color,
                           0, layer_opacity, false, &info);
            DrawScreenQuad(layout, static_cast<u32>(r.left / 2 + layout.width / 2), r.top,
                           static_cast<u32>(r.GetWidth() / 2), r.GetHeight(), info, fill, color,
                           0, layer_opacity, false, &info);
            break;
        case Settings::StereoRenderOption::CardboardVR:
        case Settings::StereoRenderOption::SideBySideFull: {
            const u32 right_x = layout.render_3d_mode == Settings::StereoRenderOption::CardboardVR
                                    ? static_cast<u32>(layout.cardboard.bottom_screen_right_eye +
                                                       layout.width / 2)
                                    : static_cast<u32>(r.left + layout.width / 2);
            DrawScreenQuad(layout, r.left, r.top, r.GetWidth(), r.GetHeight(), info, fill, color, 0,
                           layer_opacity, false, &info);
            DrawScreenQuad(layout, right_x, r.top, r.GetWidth(), r.GetHeight(), info, fill, color,
                           0, layer_opacity, false, &info);
            break;
        }
        case Settings::StereoRenderOption::Anaglyph:
        case Settings::StereoRenderOption::Interlaced:
        case Settings::StereoRenderOption::ReverseInterlaced:
            DrawScreenQuad(layout, r.left, r.top, r.GetWidth(), r.GetHeight(), info, fill, color,
                           0, layer_opacity, false, &info);
            break;
        }
    };

    if (!swap_screens) {
        if (layout.top_screen_enabled) {
            draw_top(layout.top_screen, false);
        }
        if (layout.bottom_screen_enabled) {
            draw_bottom(layout.bottom_screen, false);
        }
    } else {
        if (layout.bottom_screen_enabled) {
            draw_bottom(layout.bottom_screen, false);
        }
        if (layout.top_screen_enabled) {
            draw_top(layout.top_screen, false);
        }
    }
    if (layout.additional_screen_enabled) {
        if (!layout.additional_screen_is_bottom) {
            draw_top(layout.additional_screen, true);
        } else {
            draw_bottom(layout.additional_screen, true);
        }
    }

    ID3D11ShaderResourceView* null_srvs[2] = {nullptr, nullptr};
    ctx->PSSetShaderResources(0, 2, null_srvs);
}

void RendererD3D11::RenderScreenshot() {
    if (!settings.screenshot_requested.exchange(false)) {
        return;
    }
    const Layout::FramebufferLayout layout{settings.screenshot_framebuffer_layout};
    const u32 width = layout.width;
    const u32 height = layout.height;

    ID3D11Device* dev = device.GetDevice();
    auto* ctx = device.GetContext();

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    auto color_tex = device.CreateTexture2D(desc);
    ComPtr<ID3D11RenderTargetView> rtv;
    if (color_tex) {
        dev->CreateRenderTargetView(color_tex.Get(), nullptr, rtv.GetAddressOf());
    }
    if (!rtv) {
        settings.screenshot_complete_callback(false);
        return;
    }
    DrawScreens(layout, rtv.Get(), width, height, false);

    D3D11_TEXTURE2D_DESC staging_desc = desc;
    staging_desc.Usage = D3D11_USAGE_STAGING;
    staging_desc.BindFlags = 0;
    staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    auto staging_tex = device.CreateTexture2D(staging_desc);
    if (!staging_tex) {
        settings.screenshot_complete_callback(false);
        return;
    }
    ctx->CopyResource(staging_tex.Get(), color_tex.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (SUCCEEDED(ctx->Map(staging_tex.Get(), 0, D3D11_MAP_READ, 0, &mapped)) &&
        settings.screenshot_bits) {
        auto* out = static_cast<u8*>(settings.screenshot_bits);
        for (u32 y = 0; y < height; ++y) {
            std::memcpy(out + static_cast<std::size_t>(y) * width * 4,
                        static_cast<const u8*>(mapped.pData) + static_cast<std::size_t>(y) *
                                                                   mapped.RowPitch,
                        static_cast<std::size_t>(width) * 4);
        }
        ctx->Unmap(staging_tex.Get(), 0);
        settings.screenshot_complete_callback(false);
    } else {
        settings.screenshot_complete_callback(false);
    }
}

void RendererD3D11::SwapBuffers() {
    system.perf_stats->StartSwap();

    const auto& layout = render_window.GetFramebufferLayout();
    device.GetContext()->OMSetRenderTargets(0, nullptr, nullptr);
    main_rtv.Reset();
    device.ResizeSwapChain(layout.width, layout.height, false);
    if (device.GetBackBuffer(false)) {
        device.GetDevice()->CreateRenderTargetView(device.GetBackBuffer(false), nullptr,
                                                   main_rtv.GetAddressOf());
    }

    PrepareRendertarget();
    RenderScreenshot();

    if (main_rtv) {
        DrawScreens(layout, main_rtv.Get(), layout.width, layout.height, false);
        device.Present(false);
    }

#ifndef ANDROID
    if (Settings::values.layout_option.GetValue() == Settings::LayoutOption::SeparateWindows &&
        secondary_window) {
        const auto& secondary_layout = secondary_window->GetFramebufferLayout();
        if (CreateSwapChainForWindow(*secondary_window, true) && secondary_rtv) {
            DrawScreens(secondary_layout, secondary_rtv.Get(), secondary_layout.width,
                        secondary_layout.height, false);
            device.Present(true);
        }
        secondary_window->PollEvents();
    }
#else
    if (secondary_window) {
        const auto& secondary_layout = secondary_window->GetFramebufferLayout();
        if (CreateSwapChainForWindow(*secondary_window, true) && secondary_rtv) {
            DrawScreens(secondary_layout, secondary_rtv.Get(), secondary_layout.width,
                        secondary_layout.height, false);
            device.Present(true);
        }
        secondary_window->PollEvents();
    }
#endif

    system.perf_stats->EndSwap();
    EndFrame();
    if (rasterizer) {
        rasterizer->TickFrame();
    }
}

void RendererD3D11::TryPresent(int timeout_ms, bool is_secondary) {
    (void)timeout_ms;
    (void)is_secondary;
}

} // namespace D3D11
