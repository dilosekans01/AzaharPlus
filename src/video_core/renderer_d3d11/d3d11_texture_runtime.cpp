// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include <algorithm>
#include <bit>
#include <cstring>
#include <d3d11_1.h>

#include "common/logging/log.h"
#include "common/settings.h"
#include "video_core/custom_textures/material.h"
#include "video_core/pica/regs_texturing.h"
#include "video_core/rasterizer_cache/pixel_format.h"
#include "video_core/renderer_base.h"
#include "video_core/renderer_d3d11/d3d11_blit_helper.h"
#include "video_core/renderer_d3d11/d3d11_device.h"
#include "video_core/renderer_d3d11/d3d11_texture_runtime.h"

namespace D3D11 {

using VideoCore::PixelFormat;
using VideoCore::SurfaceFlagBits;
using VideoCore::SurfaceType;
using VideoCore::TextureType;

namespace {

DXGI_FORMAT ToSRVFormat(PixelFormat format) {
    switch (format) {
    case PixelFormat::D16:
        return DXGI_FORMAT_R16_UNORM;
    case PixelFormat::D24:
        return DXGI_FORMAT_R32_FLOAT;
    case PixelFormat::D24S8:
        return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    default:
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    }
}

DXGI_FORMAT ToResourceFormat(PixelFormat format) {
    switch (format) {
    case PixelFormat::D16:
        return DXGI_FORMAT_R16_TYPELESS;
    case PixelFormat::D24:
        return DXGI_FORMAT_R32_TYPELESS;
    case PixelFormat::D24S8:
        return DXGI_FORMAT_R24G8_TYPELESS;
    default:
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    }
}

DXGI_FORMAT ToDSVFormat(PixelFormat format) {
    switch (format) {
    case PixelFormat::D16:
        return DXGI_FORMAT_D16_UNORM;
    case PixelFormat::D24:
        return DXGI_FORMAT_D32_FLOAT;
    case PixelFormat::D24S8:
        return DXGI_FORMAT_D24_UNORM_S8_UINT;
    default:
        return DXGI_FORMAT_UNKNOWN;
    }
}

u32 InternalBytesPerPixel(PixelFormat format) {
    switch (format) {
    case PixelFormat::D16:
        return 2;
    case PixelFormat::D24:
    case PixelFormat::D24S8:
        return 4;
    default:
        return 4;
    }
}

} // Anonymous namespace

TextureRuntime::TextureRuntime(Device& device_, VideoCore::RendererBase& renderer_)
    : device{device_}, renderer{renderer_}, blit_helper{new BlitHelper(*this)} {}

TextureRuntime::~TextureRuntime() {
    delete blit_helper;
    blit_helper = nullptr;
}

u64 TextureRuntime::GetResourceTick() {
    return renderer.GetCurrentFrame();
}

void TextureRuntime::Finish() {
    device.Flush();
}

bool TextureRuntime::NeedsConversion(const Surface& surface) const {
    const auto format = surface.pixel_format;
    // Color and texture formats are always stored as RGBA8 internally.
    if (format != PixelFormat::D16 && format != PixelFormat::D24 && format != PixelFormat::D24S8) {
        return true;
    }
    // D24 is stored as R32_FLOAT, which needs conversion by TextureCodec.
    return format == PixelFormat::D24;
}

VideoCore::StagingData TextureRuntime::FindStaging(u32 size, bool upload) {
    if (size > staging_buffer.size()) {
        staging_buffer.resize(size);
    }
    return VideoCore::StagingData{
        .size = size,
        .offset = 0,
        .mapped = std::span{staging_buffer.data(), size},
    };
}

bool TextureRuntime::SupportsCustomFormat(VideoCore::CustomPixelFormat pixel_format) const {
    return pixel_format == VideoCore::CustomPixelFormat::RGBA8;
}

bool TextureRuntime::Reinterpret(Surface& source, Surface& dest,
                                 const VideoCore::TextureCopy& copy) {
    if (source.pixel_format == dest.pixel_format) {
        return CopyTextures(source, dest, copy);
    }
    // Rare cross-format reinterpretation falls back to the generic cache path.
    return false;
}

void TextureRuntime::ClearTexture(Surface& surface, const VideoCore::TextureClear& clear) {
    ID3D11DeviceContext* ctx = device.GetContext();
    const u32 level = clear.texture_level;
    const u32 layer = clear.texture_layer;
    const auto rect = clear.texture_rect;

    const u32 primary_slot = surface.res_scale > 1 ? 1 : 0;
    u32 target_slots[2] = {primary_slot, 0};
    u32 num_slots = 1;
    if (surface.sample_count > 1) {
        target_slots[num_slots++] = 3;
    }

    for (u32 i = 0; i < num_slots; ++i) {
        const u32 slot = target_slots[i];
        if (surface.IsDepth()) {
            auto dsv = surface.CreateDSV(slot, level, layer);
            if (!dsv) {
                continue;
            }
            const UINT flags = D3D11_CLEAR_DEPTH |
                               (surface.pixel_format == PixelFormat::D24S8
                                    ? D3D11_CLEAR_STENCIL
                                    : 0);
            ctx->ClearDepthStencilView(dsv.Get(), flags,
                                       std::clamp(clear.value.depth, 0.0f, 1.0f),
                                       clear.value.stencil);
            continue;
        }

        auto rtv = surface.CreateRTV(slot, level, layer);
        if (!rtv) {
            continue;
        }
        const FLOAT color[4] = {clear.value.color.x, clear.value.color.y, clear.value.color.z,
                                clear.value.color.w};
        const u32 tex_width = surface.width * surface.res_scale;
        const u32 tex_height = surface.height * surface.res_scale;
        const u32 x0 = rect.left;
        const u32 y0 = rect.bottom;
        const u32 width = rect.GetWidth();
        const u32 height = rect.GetHeight();
        if (x0 == 0 && y0 == 0 && width >= tex_width && height >= tex_height) {
            ctx->ClearRenderTargetView(rtv.Get(), color);
        } else {
            D3D11_RECT d3d_rect{static_cast<LONG>(x0), static_cast<LONG>(y0),
                                static_cast<LONG>(x0 + width), static_cast<LONG>(y0 + height)};
            ComPtr<ID3D11DeviceContext1> ctx1;
            if (SUCCEEDED(ctx->QueryInterface(IID_PPV_ARGS(&ctx1)))) {
                ctx1->ClearView(rtv.Get(), color, &d3d_rect, 1);
            } else {
                ctx->ClearRenderTargetView(rtv.Get(), color);
            }
        }
    }

    if (!surface.IsDepth() && level == 0) {
        const u32 tex_width = surface.width * surface.res_scale;
        const u32 tex_height = surface.height * surface.res_scale;
        if (rect.left == 0 && rect.bottom == 0 && rect.GetWidth() >= tex_width &&
            rect.GetHeight() >= tex_height) {
            surface.ClearShadowBuffer(clear.value.color);
        }
    }
}

bool TextureRuntime::CopyTextures(Surface& source, Surface& dest,
                                  std::span<const VideoCore::TextureCopy> copies) {
    ID3D11DeviceContext* ctx = device.GetContext();
    if (!ctx || copies.empty()) {
        return false;
    }

    if (source.sample_count > 1 || dest.sample_count > 1 ||
        source.res_scale != dest.res_scale) {
        for (const auto& copy : copies) {
            const VideoCore::TextureBlit blit = {
                .src_level = copy.src_level,
                .dst_level = copy.dst_level,
                .src_layer = copy.src_layer,
                .dst_layer = copy.dst_layer,
                .src_rect = Common::Rectangle<u32>{copy.src_offset.x,
                                                   copy.src_offset.y + copy.extent.height,
                                                   copy.src_offset.x + copy.extent.width,
                                                   copy.src_offset.y},
                .dst_rect = Common::Rectangle<u32>{copy.dst_offset.x,
                                                   copy.dst_offset.y + copy.extent.height,
                                                   copy.dst_offset.x + copy.extent.width,
                                                   copy.dst_offset.y},
            };
            if (!BlitTextures(source, dest, blit)) {
                return false;
            }
        }
        return true;
    }

    const u32 src_slot = source.SampleSlot();
    const u32 dst_slot = dest.SampleSlot();
    ID3D11Texture2D* src_tex = source.GetTexture(src_slot);
    ID3D11Texture2D* dst_tex = dest.GetTexture(dst_slot);
    if (!src_tex || !dst_tex) {
        return false;
    }

    for (const auto& copy : copies) {
        const u32 src_sub = D3D11CalcSubresource(copy.src_level, copy.src_layer, source.levels);
        const u32 dst_sub = D3D11CalcSubresource(copy.dst_level, copy.dst_layer, dest.levels);
        D3D11_BOX box{};
        box.left = copy.src_offset.x;
        box.top = copy.src_offset.y;
        box.front = 0;
        box.right = copy.src_offset.x + copy.extent.width;
        box.bottom = copy.src_offset.y + copy.extent.height;
        box.back = 1;
        ctx->CopySubresourceRegion(dst_tex, dst_sub, copy.dst_offset.x, copy.dst_offset.y, 0,
                                   src_tex, src_sub, &box);
    }
    return true;
}

bool TextureRuntime::BlitTextures(Surface& source, Surface& dest,
                                  const VideoCore::TextureBlit& blit) {
    if (source.sample_count > 1) {
        ResolveTexture(source, blit.src_level, blit.src_layer);
    }
    if (!blit_helper->BlitTexture(source, dest, blit, false)) {
        return false;
    }
    if (dest.sample_count > 1 && !(&source == &dest && blit.src_level != blit.dst_level)) {
        ResolveTexture(dest, blit.dst_level, blit.dst_layer);
    }
    return true;
}

void TextureRuntime::GenerateMipmaps(Surface& surface) {
    if (surface.levels <= 1) {
        return;
    }
    const u32 layers = surface.texture_type == TextureType::CubeMap ? 6 : 1;
    for (u32 layer = 0; layer < layers; ++layer) {
        for (u32 level = 1; level < surface.levels; ++level) {
            const u32 src_level = level - 1;
            const u32 src_width = std::max(1u, surface.width >> src_level) * surface.res_scale;
            const u32 src_height = std::max(1u, surface.height >> src_level) * surface.res_scale;
            const u32 dst_width = std::max(1u, surface.width >> level) * surface.res_scale;
            const u32 dst_height = std::max(1u, surface.height >> level) * surface.res_scale;
            VideoCore::TextureBlit blit{};
            blit.src_level = src_level;
            blit.dst_level = level;
            blit.src_layer = layer;
            blit.dst_layer = layer;
            blit.src_rect = {0, src_height, src_width, 0};
            blit.dst_rect = {0, dst_height, dst_width, 0};
            blit_helper->BlitTexture(surface, surface, blit, true);
        }
    }
}

void TextureRuntime::ResolveTexture(Surface& surface, u32 level, u32 layer) {
    if (surface.sample_count <= 1) {
        return;
    }
    ID3D11DeviceContext* ctx = device.GetContext();
    ID3D11Texture2D* src_tex = surface.GetTexture(3);
    u32 dst_slot = surface.res_scale > 1 ? 1 : 0;
    ID3D11Texture2D* dst_tex = surface.GetTexture(dst_slot);
    if (!ctx || !src_tex || !dst_tex) {
        return;
    }
    if (surface.IsDepth()) {
        // Depth resolve is not supported directly by ResolveSubresource. Keep the previous
        // resolved depth copy; games mostly use MSAA on color attachments.
        return;
    }
    if (level != 0) {
        // The multisampled slot only stores level 0.
        return;
    }
    const u32 dst_sub = D3D11CalcSubresource(level, layer, surface.levels);
    const u32 src_sub = D3D11CalcSubresource(0, layer, 1);
    ctx->ResolveSubresource(dst_tex, dst_sub, src_tex, src_sub, surface.GetDXGIFormat());
}

DXGI_FORMAT Surface::GetDXGIFormat() const noexcept {
    return srv_format;
}

Surface::Surface(TextureRuntime& runtime_, const VideoCore::SurfaceParams& params,
                 const SurfaceFlagBits& initial_flag_bits)
    : VideoCore::SurfaceBase{params, initial_flag_bits}, runtime{runtime_} {
    resource_format = ToResourceFormat(pixel_format);
    srv_format = ToSRVFormat(pixel_format);
    dsv_format = ToDSVFormat(pixel_format);

    const u32 scaled_width = GetScaledWidth();
    const u32 scaled_height = GetScaledHeight();
    CreateSlot(0, width, height, 1);
    if (res_scale > 1) {
        CreateSlot(1, scaled_width, scaled_height, 1);
    }
    if (sample_count > 1) {
        CreateSlot(3, scaled_width, scaled_height, sample_count);
    }
    if (!slots[0].texture) {
        LOG_WARNING(Render, "Failed to allocate Direct3D 11 surface {}x{} format {}",
                    scaled_width, scaled_height, static_cast<u32>(pixel_format));
    }
}

Surface::Surface(TextureRuntime& runtime_, const VideoCore::SurfaceBase& surface,
                 const VideoCore::Material* material)
    : Surface{runtime_, static_cast<const VideoCore::SurfaceParams&>(surface),
              SurfaceFlagBits::Custom} {
    if (material) {
        UploadCustom(material, 0);
    }
}

void Surface::CreateSlot(u32 slot, u32 w, u32 h, u32 samples) {
    if (slot >= slots.size() || w == 0 || h == 0) {
        return;
    }
    // Release any previous texture and views in this slot before recreating it.
    slots[slot].texture.Reset();
    slots[slot].srv.Reset();
    slots[slot].rtv.Reset();
    slots[slot].dsv.Reset();
    slots[slot].uav.Reset();
    slots[slot].depth_srv.Reset();
    slots[slot].stencil_srv.Reset();

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = w;
    desc.Height = h;
    desc.MipLevels = samples > 1 ? 1 : levels;
    desc.ArraySize = texture_type == TextureType::CubeMap ? 6 : 1;
    desc.Format = resource_format;
    desc.SampleDesc.Count = samples;
    desc.SampleDesc.Quality = 0;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (IsDepth()) {
        desc.BindFlags |= D3D11_BIND_DEPTH_STENCIL;
    } else {
        desc.BindFlags |= D3D11_BIND_RENDER_TARGET;
        if (pixel_format == PixelFormat::RGBA8) {
            desc.BindFlags |= D3D11_BIND_UNORDERED_ACCESS;
        }
    }
    desc.CPUAccessFlags = 0;
    desc.MiscFlags = texture_type == TextureType::CubeMap ? D3D11_RESOURCE_MISC_TEXTURECUBE : 0;

    slots[slot].texture = runtime.GetDevice().CreateTexture2D(desc);
    if (!slots[slot].texture) {
        return;
    }

    D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc{};
    srv_desc.Format = srv_format;
    if (samples > 1) {
        if (texture_type == TextureType::CubeMap) {
            srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMSARRAY;
            srv_desc.Texture2DMSArray.FirstArraySlice = 0;
            srv_desc.Texture2DMSArray.ArraySize = 6;
        } else {
            srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMS;
        }
    } else if (texture_type == TextureType::CubeMap) {
        srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE;
        srv_desc.TextureCube.MostDetailedMip = 0;
        srv_desc.TextureCube.MipLevels = levels;
    } else {
        srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        srv_desc.Texture2D.MostDetailedMip = 0;
        srv_desc.Texture2D.MipLevels = levels;
    }
    runtime.GetDevice().GetDevice()->CreateShaderResourceView(slots[slot].texture.Get(),
                                                              &srv_desc,
                                                              slots[slot].srv.GetAddressOf());

    if (IsDepth()) {
        if (pixel_format == PixelFormat::D24S8) {
            D3D11_SHADER_RESOURCE_VIEW_DESC stencil_desc = srv_desc;
            stencil_desc.Format = DXGI_FORMAT_X24_TYPELESS_G8_UINT;
            runtime.GetDevice().GetDevice()->CreateShaderResourceView(
                slots[slot].texture.Get(), &stencil_desc,
                slots[slot].stencil_srv.GetAddressOf());
        }
        D3D11_DEPTH_STENCIL_VIEW_DESC dsv_desc{};
        dsv_desc.Format = dsv_format;
        if (samples > 1) {
            if (texture_type == TextureType::CubeMap) {
                dsv_desc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DMSARRAY;
                dsv_desc.Texture2DMSArray.FirstArraySlice = 0;
                dsv_desc.Texture2DMSArray.ArraySize = 6;
            } else {
                dsv_desc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DMS;
            }
        } else {
            dsv_desc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
            dsv_desc.Texture2D.MipSlice = 0;
        }
        runtime.GetDevice().GetDevice()->CreateDepthStencilView(
            slots[slot].texture.Get(), &dsv_desc, slots[slot].dsv.GetAddressOf());
    } else {
        D3D11_RENDER_TARGET_VIEW_DESC rtv_desc{};
        rtv_desc.Format = srv_format;
        if (samples > 1) {
            if (texture_type == TextureType::CubeMap) {
                rtv_desc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DMSARRAY;
                rtv_desc.Texture2DMSArray.FirstArraySlice = 0;
                rtv_desc.Texture2DMSArray.ArraySize = 6;
            } else {
                rtv_desc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DMS;
            }
        } else {
            rtv_desc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
            rtv_desc.Texture2D.MipSlice = 0;
        }
        runtime.GetDevice().GetDevice()->CreateRenderTargetView(
            slots[slot].texture.Get(), &rtv_desc, slots[slot].rtv.GetAddressOf());
    }
}

ComPtr<ID3D11ShaderResourceView> Surface::CreateSRV(u32 slot, u32 level, u32 layer,
                                                    bool all_layers) {
    ComPtr<ID3D11ShaderResourceView> view;
    if (slot >= slots.size() || !slots[slot].texture) {
        return view;
    }
    const bool multisampled = slot == 3 && sample_count > 1;
    const u32 remaining_mips = levels > level ? levels - level : 1;
    D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
    desc.Format = srv_format;
    if (multisampled) {
        if (texture_type == TextureType::CubeMap) {
            desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMSARRAY;
            desc.Texture2DMSArray.FirstArraySlice =
                (layer == 0xFFFFFFFF || all_layers) ? 0 : layer;
            desc.Texture2DMSArray.ArraySize = (layer == 0xFFFFFFFF || all_layers) ? 6 : 1;
        } else if (layer != 0xFFFFFFFF && !all_layers) {
            desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMSARRAY;
            desc.Texture2DMSArray.FirstArraySlice = layer;
            desc.Texture2DMSArray.ArraySize = 1;
        } else {
            desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMS;
        }
    } else if (all_layers && texture_type == TextureType::CubeMap) {
        desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE;
        desc.TextureCube.MostDetailedMip = level;
        desc.TextureCube.MipLevels = remaining_mips;
    } else if (layer != 0xFFFFFFFF && !all_layers) {
        desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
        desc.Texture2DArray.MostDetailedMip = level;
        desc.Texture2DArray.MipLevels = remaining_mips;
        desc.Texture2DArray.FirstArraySlice = layer;
        desc.Texture2DArray.ArraySize = 1;
    } else {
        desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        desc.Texture2D.MostDetailedMip = level;
        desc.Texture2D.MipLevels = remaining_mips;
    }
    runtime.GetDevice().GetDevice()->CreateShaderResourceView(slots[slot].texture.Get(), &desc,
                                                              view.GetAddressOf());
    return view;
}

ComPtr<ID3D11RenderTargetView> Surface::CreateRTV(u32 slot, u32 level, u32 layer) {
    ComPtr<ID3D11RenderTargetView> view;
    if (slot >= slots.size() || !slots[slot].texture || IsDepth()) {
        return view;
    }
    const bool multisampled = slot == 3 && sample_count > 1;
    D3D11_RENDER_TARGET_VIEW_DESC desc{};
    desc.Format = srv_format;
    if (multisampled) {
        if (texture_type == TextureType::CubeMap || layer != 0) {
            desc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DMSARRAY;
            desc.Texture2DMSArray.FirstArraySlice = layer;
            desc.Texture2DMSArray.ArraySize = 1;
        } else {
            desc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DMS;
        }
    } else if (texture_type == TextureType::CubeMap || layer != 0) {
        desc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
        desc.Texture2DArray.MipSlice = level;
        desc.Texture2DArray.FirstArraySlice = layer;
        desc.Texture2DArray.ArraySize = 1;
    } else {
        desc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        desc.Texture2D.MipSlice = level;
    }
    runtime.GetDevice().GetDevice()->CreateRenderTargetView(slots[slot].texture.Get(), &desc,
                                                            view.GetAddressOf());
    return view;
}

ComPtr<ID3D11DepthStencilView> Surface::CreateDSV(u32 slot, u32 level, u32 layer) {
    ComPtr<ID3D11DepthStencilView> view;
    if (slot >= slots.size() || !slots[slot].texture || !IsDepth()) {
        return view;
    }
    const bool multisampled = slot == 3 && sample_count > 1;
    D3D11_DEPTH_STENCIL_VIEW_DESC desc{};
    desc.Format = dsv_format;
    if (multisampled) {
        if (texture_type == TextureType::CubeMap || layer != 0) {
            desc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DMSARRAY;
            desc.Texture2DMSArray.FirstArraySlice = layer;
            desc.Texture2DMSArray.ArraySize = 1;
        } else {
            desc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DMS;
        }
    } else if (texture_type == TextureType::CubeMap || layer != 0) {
        desc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
        desc.Texture2DArray.MipSlice = level;
        desc.Texture2DArray.FirstArraySlice = layer;
        desc.Texture2DArray.ArraySize = 1;
    } else {
        desc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
        desc.Texture2D.MipSlice = level;
    }
    runtime.GetDevice().GetDevice()->CreateDepthStencilView(slots[slot].texture.Get(), &desc,
                                                            view.GetAddressOf());
    return view;
}

ComPtr<ID3D11ShaderResourceView> Surface::CreateDepthSRV(u32 slot, u32 level, u32 layer) {
    if (slot >= slots.size() || !slots[slot].texture || !IsDepth()) {
        return {};
    }
    const bool multisampled = slot == 3 && sample_count > 1;
    D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
    desc.Format = srv_format;
    if (multisampled) {
        if (layer != 0xFFFFFFFF) {
            desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMSARRAY;
            desc.Texture2DMSArray.FirstArraySlice = layer;
            desc.Texture2DMSArray.ArraySize = 1;
        } else {
            desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMS;
        }
    } else if (layer != 0xFFFFFFFF) {
        desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
        desc.Texture2DArray.MostDetailedMip = level;
        desc.Texture2DArray.MipLevels = 1;
        desc.Texture2DArray.FirstArraySlice = layer;
        desc.Texture2DArray.ArraySize = 1;
    } else {
        desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        desc.Texture2D.MostDetailedMip = level;
        desc.Texture2D.MipLevels = 1;
    }
    ComPtr<ID3D11ShaderResourceView> view;
    runtime.GetDevice().GetDevice()->CreateShaderResourceView(slots[slot].texture.Get(), &desc,
                                                              view.GetAddressOf());
    return view;
}

ComPtr<ID3D11ShaderResourceView> Surface::CreateStencilSRV(u32 slot, u32 level, u32 layer) {
    if (slot >= slots.size() || !slots[slot].texture || !IsDepth()) {
        return {};
    }
    const bool multisampled = slot == 3 && sample_count > 1;
    D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
    desc.Format = pixel_format == PixelFormat::D24S8 ? DXGI_FORMAT_X24_TYPELESS_G8_UINT : srv_format;
    if (multisampled) {
        if (layer != 0xFFFFFFFF) {
            desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMSARRAY;
            desc.Texture2DMSArray.FirstArraySlice = layer;
            desc.Texture2DMSArray.ArraySize = 1;
        } else {
            desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMS;
        }
    } else if (layer != 0xFFFFFFFF) {
        desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
        desc.Texture2DArray.MostDetailedMip = level;
        desc.Texture2DArray.MipLevels = 1;
        desc.Texture2DArray.FirstArraySlice = layer;
        desc.Texture2DArray.ArraySize = 1;
    } else {
        desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        desc.Texture2D.MostDetailedMip = level;
        desc.Texture2D.MipLevels = 1;
    }
    ComPtr<ID3D11ShaderResourceView> view;
    runtime.GetDevice().GetDevice()->CreateShaderResourceView(slots[slot].texture.Get(), &desc,
                                                              view.GetAddressOf());
    return view;
}

ID3D11UnorderedAccessView* Surface::EnsureShadowUAV(u32 level) {
    if (!slots[0].texture) {
        return nullptr;
    }
    if (!shadow_slot.texture) {
        shadow_slot.texture.Reset();
        shadow_slot.srv.Reset();
        shadow_slot.rtv.Reset();
        shadow_slot.dsv.Reset();
        shadow_slot.uav.Reset();
        shadow_slot.depth_srv.Reset();
        shadow_slot.stencil_srv.Reset();
        for (auto& face_srv : shadow_face_srvs) {
            face_srv.Reset();
        }
        shadow_width = std::max(1u, width * res_scale);
        shadow_height = std::max(1u, height * res_scale);
        shadow_levels = levels;
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = shadow_width;
        desc.Height = shadow_height;
        desc.MipLevels = levels;
        desc.ArraySize = texture_type == TextureType::CubeMap ? 6 : 1;
        desc.Format = DXGI_FORMAT_R32_UINT;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET |
                         D3D11_BIND_UNORDERED_ACCESS;
        shadow_slot.texture = runtime.GetDevice().CreateTexture2D(desc);
        if (!shadow_slot.texture) {
            return nullptr;
        }
        D3D11_UNORDERED_ACCESS_VIEW_DESC uav_desc{};
        uav_desc.Format = DXGI_FORMAT_R32_UINT;
        uav_desc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
        uav_desc.Texture2D.MipSlice = 0;
        runtime.GetDevice().GetDevice()->CreateUnorderedAccessView(
            shadow_slot.texture.Get(), &uav_desc, shadow_slot.uav.GetAddressOf());
        if (shadow_slot.uav && shadow_clear_pending) {
            ClearShadowBuffer(shadow_clear_value);
        }
    }
    if (!shadow_slot.uav) {
        return nullptr;
    }
    // Shadow rendering writes level 0 only for now.
    (void)level;
    return shadow_slot.uav.Get();
}

void Surface::ClearShadowBuffer(const Common::Vec4f& color) {
    shadow_clear_value = color;
    shadow_clear_pending = true;
    if (!shadow_slot.uav) {
        return;
    }
    auto to_byte = [](float value) -> u32 {
        return static_cast<u32>(std::clamp(value, 0.0f, 1.0f) * 255.0f + 0.5f);
    };
    const u32 packed = to_byte(color.x) | (to_byte(color.y) << 8) | (to_byte(color.z) << 16) |
                       (to_byte(color.w) << 24);
    const UINT values[4] = {packed, packed, packed, packed};
    runtime.GetDevice().GetContext()->ClearUnorderedAccessViewUint(shadow_slot.uav.Get(),
                                                                   values);
    shadow_clear_pending = false;
}

ComPtr<ID3D11ShaderResourceView> Surface::EnsureFeedbackSRV(u32 level) {
    ComPtr<ID3D11ShaderResourceView> view;
    if (!slots[0].texture || level >= levels) {
        return view;
    }
    if (!slots[2].texture) {
        CreateSlot(2, GetScaledWidth(), GetScaledHeight(), 1);
    }
    if (!slots[2].texture) {
        return view;
    }
    const u32 src_slot = res_scale > 1 ? 1 : 0;
    ID3D11Texture2D* src = slots[src_slot].texture.Get();
    ID3D11DeviceContext* ctx = runtime.GetDevice().GetContext();
    if (!src || !ctx) {
        return view;
    }
    // The source may still be bound as the render target of the previous draw.
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    const u32 layers = texture_type == TextureType::CubeMap ? 6 : 1;
    for (u32 layer = 0; layer < layers; ++layer) {
        for (u32 lv = 0; lv < levels; ++lv) {
            const u32 sub = D3D11CalcSubresource(lv, layer, levels);
            ctx->CopySubresourceRegion(slots[2].texture.Get(), sub, 0, 0, 0, src, sub, nullptr);
        }
    }
    view = CreateSRV(2, level, 0xFFFFFFFF, false);
    return view;
}

ID3D11ShaderResourceView* Surface::EnsureShadowSRV(u32 layer) {
    if (!EnsureShadowUAV(0)) {
        return nullptr;
    }
    if (!shadow_slot.srv) {
        D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
        desc.Format = DXGI_FORMAT_R32_UINT;
        desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        desc.Texture2D.MostDetailedMip = 0;
        desc.Texture2D.MipLevels = shadow_levels;
        runtime.GetDevice().GetDevice()->CreateShaderResourceView(
            shadow_slot.texture.Get(), &desc, shadow_slot.srv.GetAddressOf());
    }
    if (layer == 0xFFFFFFFF || texture_type != TextureType::CubeMap ||
        layer >= shadow_face_srvs.size()) {
        return shadow_slot.srv.Get();
    }
    // Per-face/cube shadow sources need an array view; cache it to avoid leaking a view per draw.
    if (!shadow_face_srvs[layer]) {
        D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
        desc.Format = DXGI_FORMAT_R32_UINT;
        desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
        desc.Texture2DArray.MostDetailedMip = 0;
        desc.Texture2DArray.MipLevels = 1;
        desc.Texture2DArray.FirstArraySlice = layer;
        desc.Texture2DArray.ArraySize = 1;
        runtime.GetDevice().GetDevice()->CreateShaderResourceView(
            shadow_slot.texture.Get(), &desc, shadow_face_srvs[layer].GetAddressOf());
    }
    return shadow_face_srvs[layer].Get();
}

void Surface::UploadRaw(const VideoCore::BufferTextureCopy& upload,
                        const VideoCore::StagingData& staging) {
    ID3D11DeviceContext* ctx = runtime.GetDevice().GetContext();
    if (!ctx || !slots[0].texture || staging.mapped.empty()) {
        return;
    }
    const auto rect = upload.texture_rect;
    const u32 w = rect.GetWidth();
    const u32 h = rect.GetHeight();
    const u32 bpp = GetInternalBytesPerPixel();
    if (w == 0 || h == 0) {
        return;
    }
    D3D11_BOX box{};
    box.left = rect.left;
    box.top = rect.bottom;
    box.front = 0;
    box.right = rect.left + w;
    box.bottom = rect.bottom + h;
    box.back = 1;
    const u8* upload_data = staging.mapped.data();
    std::vector<u32> rotated;
    if (pixel_format == PixelFormat::D24S8) {
        // Guest and TextureCodec staging use depth in the high 24 bits while D3D11 expects
        // depth in the low 24 bits and stencil in the high 8 bits.
        const std::size_t pixel_count = static_cast<std::size_t>(w) * h;
        rotated.resize(pixel_count);
        const auto* source = reinterpret_cast<const u32*>(upload_data);
        for (std::size_t i = 0; i < pixel_count; ++i) {
            rotated[i] = std::rotr(source[i], 8);
        }
        upload_data = reinterpret_cast<const u8*>(rotated.data());
    }
    const u32 sub = D3D11CalcSubresource(upload.texture_level, 0, levels);
    ctx->UpdateSubresource(slots[0].texture.Get(), sub, &box, upload_data, w * bpp, w * bpp * h);
}

void Surface::Upload(const VideoCore::BufferTextureCopy& upload,
                     const VideoCore::StagingData& staging) {
    UploadRaw(upload, staging);
    if (res_scale > 1) {
        const VideoCore::TextureBlit blit = {
            .src_level = upload.texture_level,
            .dst_level = upload.texture_level,
            .src_rect = upload.texture_rect,
            .dst_rect = upload.texture_rect * res_scale,
        };
        runtime.blit_helper->BlitTexture(*this, *this, blit, true);
    }
}

void Surface::UploadCustom(const VideoCore::Material* material, u32 level) {
    if (!material || !slots[0].texture) {
        return;
    }
    ID3D11DeviceContext* ctx = runtime.GetDevice().GetContext();
    const auto* color = material->textures[0];
    if (!color) {
        return;
    }
    const u32 w = material->width;
    const u32 h = material->height;
    const u32 bpp = 4;
    const u32 row_pitch = w * bpp;
    if (color->data.size() < static_cast<std::size_t>(row_pitch) * h) {
        return;
    }
    const u32 sub = D3D11CalcSubresource(level, 0, levels);
    ctx->UpdateSubresource(slots[0].texture.Get(), sub, nullptr, color->data.data(), row_pitch,
                           row_pitch * h);
    if (res_scale > 1) {
        const Common::Rectangle<u32> rect{0, h, w, 0};
        const VideoCore::TextureBlit blit = {
            .src_level = level,
            .dst_level = level,
            .src_rect = rect,
            .dst_rect = rect * res_scale,
        };
        runtime.blit_helper->BlitTexture(*this, *this, blit, true);
    }
}

void Surface::Download(const VideoCore::BufferTextureCopy& download,
                       const VideoCore::StagingData& staging) {
    ID3D11DeviceContext* ctx = runtime.GetDevice().GetContext();
    if (!ctx || !slots[0].texture || staging.mapped.empty()) {
        return;
    }
    if (sample_count > 1) {
        runtime.ResolveTexture(*this, download.texture_level, 0);
    }
    if (res_scale > 1) {
        const VideoCore::TextureBlit blit = {
            .src_level = download.texture_level,
            .dst_level = download.texture_level,
            .src_rect = download.texture_rect * res_scale,
            .dst_rect = download.texture_rect,
        };
        runtime.blit_helper->BlitTexture(*this, *this, blit, false);
    }

    const auto rect = download.texture_rect;
    const u32 w = rect.GetWidth();
    const u32 h = rect.GetHeight();
    const u32 bpp = GetInternalBytesPerPixel();
    if (w == 0 || h == 0) {
        return;
    }

    const DXGI_FORMAT staging_format = IsDepth() ? dsv_format : srv_format;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = w;
    desc.Height = h;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = staging_format;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    auto staging_tex = runtime.GetDevice().CreateTexture2D(desc);
    if (!staging_tex) {
        return;
    }

    const u32 src_sub = D3D11CalcSubresource(download.texture_level, 0, levels);
    D3D11_BOX box{};
    box.left = rect.left;
    box.top = rect.bottom;
    box.front = 0;
    box.right = rect.left + w;
    box.bottom = rect.bottom + h;
    box.back = 1;
    ctx->CopySubresourceRegion(staging_tex.Get(), 0, 0, 0, 0, slots[0].texture.Get(), src_sub,
                               &box);

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(ctx->Map(staging_tex.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
        return;
    }
    const u32 tight_pitch = w * bpp;
    for (u32 y = 0; y < h; ++y) {
        const u8* src_row = static_cast<const u8*>(mapped.pData) + y * mapped.RowPitch;
        u8* dst_row = staging.mapped.data() + y * tight_pitch;
        std::memcpy(dst_row, src_row, tight_pitch);
        if (pixel_format == PixelFormat::D24S8) {
            // Convert D3D11's stencil-high D24S8 layout back to the TextureCodec staging layout.
            auto* pixels = reinterpret_cast<u32*>(dst_row);
            for (u32 x = 0; x < w; ++x) {
                pixels[x] = std::rotl(pixels[x], 8);
            }
        }
    }
    ctx->Unmap(staging_tex.Get(), 0);
}

void Surface::ScaleUp(u32 new_scale, u8 new_sample_count) {
    const bool scale_modified = res_scale != new_scale;
    if (scale_modified && new_scale > 1) {
        res_scale = new_scale;
        CreateSlot(1, GetScaledWidth(), GetScaledHeight(), 1);
        for (u32 level = 0; level < levels; ++level) {
            const VideoCore::TextureBlit blit = {
                .src_level = level,
                .dst_level = level,
                .src_rect = GetRect(level),
                .dst_rect = GetScaledRect(level),
            };
            runtime.blit_helper->BlitTexture(*this, *this, blit, true);
        }
    }
    if ((scale_modified || sample_count != new_sample_count) && new_sample_count > 1) {
        sample_count = new_sample_count;
        CreateSlot(3, GetScaledWidth(), GetScaledHeight(), sample_count);
    }
}

u32 Surface::GetInternalBytesPerPixel() const {
    return InternalBytesPerPixel(pixel_format);
}

void Surface::BlitScale(const VideoCore::TextureBlit& blit, bool up_scale) {
    runtime.blit_helper->BlitTexture(*this, *this, blit, up_scale);
}

Framebuffer::Framebuffer(TextureRuntime& runtime, const VideoCore::FramebufferParams& params,
                         Surface* color, Surface* depth)
    : VideoCore::FramebufferParams{params}, color_surface{color}, depth_surface{depth},
      color_level{params.color_level}, depth_level{params.depth_level} {
    res_scale = color ? color->res_scale : (depth ? depth->res_scale : 1u);
    sample_count = color ? color->sample_count : (depth ? depth->sample_count : 1u);
    const Surface* extent_surface = color ? color : depth;
    if (extent_surface) {
        width = extent_surface->width * res_scale;
        height = extent_surface->height * res_scale;
    }

    if (shadow_rendering && !color) {
        return;
    }
    if (shadow_rendering && color) {
        shadow_uav = color->EnsureShadowUAV(color_level);
        return;
    }
    if (color) {
        const u32 slot = color->RenderSlot();
        rtv = color->CreateRTV(slot, color_level, 0);
    }
    if (depth) {
        const u32 slot = depth->RenderSlot();
        dsv = depth->CreateDSV(slot, depth_level, 0);
    }
}

Framebuffer::~Framebuffer() = default;

Sampler::Sampler(TextureRuntime& runtime, const VideoCore::SamplerParams& params) {
    D3D11_SAMPLER_DESC desc{};
    using TextureFilter = Pica::TexturingRegs::TextureConfig::TextureFilter;
    const bool mag_linear = params.mag_filter == TextureFilter::Linear;
    const bool min_linear = params.min_filter == TextureFilter::Linear;
    const bool mip_linear = params.mip_filter == TextureFilter::Linear;
    const u32 filter_index = (min_linear ? 4u : 0u) | (mag_linear ? 2u : 0u) |
                             (mip_linear ? 1u : 0u);
    static constexpr std::array<D3D11_FILTER, 8> kFilters{{
        D3D11_FILTER_MIN_MAG_MIP_POINT,
        D3D11_FILTER_MIN_MAG_POINT_MIP_LINEAR,
        D3D11_FILTER_MIN_POINT_MAG_LINEAR_MIP_POINT,
        D3D11_FILTER_MIN_POINT_MAG_MIP_LINEAR,
        D3D11_FILTER_MIN_LINEAR_MAG_MIP_POINT,
        D3D11_FILTER_MIN_LINEAR_MAG_POINT_MIP_LINEAR,
        D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT,
        D3D11_FILTER_MIN_MAG_MIP_LINEAR,
    }};
    desc.Filter = kFilters[filter_index];
    const auto to_address = [](Pica::TexturingRegs::TextureConfig::WrapMode mode) {
        switch (mode) {
        case Pica::TexturingRegs::TextureConfig::WrapMode::ClampToEdge:
        case Pica::TexturingRegs::TextureConfig::WrapMode::ClampToEdge2:
            return D3D11_TEXTURE_ADDRESS_CLAMP;
        case Pica::TexturingRegs::TextureConfig::WrapMode::MirroredRepeat:
            return D3D11_TEXTURE_ADDRESS_MIRROR;
        case Pica::TexturingRegs::TextureConfig::WrapMode::ClampToBorder:
        case Pica::TexturingRegs::TextureConfig::WrapMode::ClampToBorder2:
            return D3D11_TEXTURE_ADDRESS_BORDER;
        case Pica::TexturingRegs::TextureConfig::WrapMode::Repeat:
        case Pica::TexturingRegs::TextureConfig::WrapMode::Repeat2:
        case Pica::TexturingRegs::TextureConfig::WrapMode::Repeat3:
        default:
            return D3D11_TEXTURE_ADDRESS_WRAP;
        }
    };
    desc.AddressU = to_address(params.wrap_s);
    desc.AddressV = to_address(params.wrap_t);
    desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    const u32 border = params.border_color;
    desc.BorderColor[0] = ((border >> 0) & 0xFF) / 255.0f;
    desc.BorderColor[1] = ((border >> 8) & 0xFF) / 255.0f;
    desc.BorderColor[2] = ((border >> 16) & 0xFF) / 255.0f;
    desc.BorderColor[3] = ((border >> 24) & 0xFF) / 255.0f;
    desc.MinLOD = static_cast<float>(params.lod_min);
    desc.MaxLOD = static_cast<float>(params.lod_max);
    desc.MipLODBias = 0.0f;
    desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
    desc.MaxAnisotropy = 1;
    runtime.GetDevice().GetDevice()->CreateSamplerState(&desc, sampler.GetAddressOf());
}

Sampler::~Sampler() = default;

} // namespace D3D11
