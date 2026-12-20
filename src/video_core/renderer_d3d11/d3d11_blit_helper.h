// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <d3d11.h>
#include <wrl/client.h>

#include <array>

#include "video_core/rasterizer_cache/utils.h"

namespace D3D11 {

using Microsoft::WRL::ComPtr;

class Device;
class Surface;
class TextureRuntime;

class BlitHelper {
public:
    explicit BlitHelper(TextureRuntime& runtime);
    ~BlitHelper();

    bool BlitTexture(Surface& source, Surface& dest, const VideoCore::TextureBlit& blit,
                     bool up_scale);
    bool ConvertD24S8ToRGBA8(Surface& source, Surface& dest, const VideoCore::TextureCopy& copy);
    bool ConvertRGBA4ToRGB5A1(Surface& source, Surface& dest, const VideoCore::TextureCopy& copy);
    bool ResolveTexture(Surface& surface, u32 level, u32 layer);
    bool Filter(Surface& surface, const VideoCore::TextureBlit& blit);

private:
    bool Initialize();
    bool DrawTriangle(Surface& source, Surface& dest, u32 src_slot, u32 dst_slot,
                      u32 src_level, u32 dst_level, u32 src_layer, u32 dst_layer,
                      const Common::Rectangle<u32>& src_rect,
                      const Common::Rectangle<u32>& dst_rect, bool depth_output);

    TextureRuntime& runtime;
    Device& device;
    bool initialized{};
    ComPtr<ID3D11VertexShader> blit_vs;
    ComPtr<ID3D11PixelShader> blit_ps;
    ComPtr<ID3D11PixelShader> blit_depth_ps;
    ComPtr<ID3D11PixelShader> depth_to_color_ps;
    ComPtr<ID3D11ComputeShader> d24s8_to_rgba8_cs;
    ComPtr<ID3D11ComputeShader> rgba4_to_rgb5a1_cs;
    ComPtr<ID3D11Buffer> blit_cb;
    ComPtr<ID3D11SamplerState> linear_sampler;
    ComPtr<ID3D11SamplerState> nearest_sampler;
    ComPtr<ID3D11DepthStencilState> depth_disabled_state;
    ComPtr<ID3D11DepthStencilState> depth_write_state;
    ComPtr<ID3D11BlendState> blend_disabled_state;
    ComPtr<ID3D11RasterizerState> raster_state;
};

} // namespace D3D11
