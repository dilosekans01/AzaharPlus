// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include <algorithm>

#include "common/logging/log.h"
#include "video_core/renderer_d3d11/d3d11_blit_helper.h"
#include "video_core/renderer_d3d11/d3d11_device.h"
#include "video_core/renderer_d3d11/d3d11_shader_util.h"
#include "video_core/renderer_d3d11/d3d11_texture_runtime.h"

namespace D3D11 {

namespace {

constexpr char kBlitHLSL[] = R"(
cbuffer BlitCB : register(b0) {
    float4 src_rect;
    float4 params;
};

Texture2D<float4> src_tex : register(t0);
SamplerState src_sampler : register(s0);

struct VSOut {
    float4 pos : SV_Position;
    float2 uv : TEXCOORD0;
};

VSOut VSMain(uint id : SV_VertexID) {
    VSOut o;
    float2 t = float2((id << 1) & 2, id & 2);
    o.uv = t;
    o.pos = float4(t.x * 2.0 - 1.0, 1.0 - t.y * 2.0, 0.0, 1.0);
    return o;
}

float4 PSMain(VSOut i) : SV_Target {
    float2 uv = src_rect.xy + i.uv * src_rect.zw;
    return src_tex.Sample(src_sampler, uv);
}

float PSMainDepth(VSOut i) : SV_Depth {
    float2 uv = src_rect.xy + i.uv * src_rect.zw;
    return src_tex.Sample(src_sampler, uv).x;
}
)";

struct alignas(16) BlitConstants {
    float src_rect[4];
    float params[4];
};

} // Anonymous namespace

BlitHelper::BlitHelper(TextureRuntime& runtime_)
    : runtime{runtime_}, device{runtime_.GetDevice()} {}

BlitHelper::~BlitHelper() = default;

bool BlitHelper::Initialize() {
    if (initialized) {
        return true;
    }
    ID3D11Device* dev = device.GetDevice();
    auto vs_blob = CompileHLSL(kBlitHLSL, "VSMain", "vs_5_0", "d3d11_blit_vs");
    auto ps_blob = CompileHLSL(kBlitHLSL, "PSMain", "ps_5_0", "d3d11_blit_ps");
    auto ps_depth_blob = CompileHLSL(kBlitHLSL, "PSMainDepth", "ps_5_0", "d3d11_blit_depth_ps");
    if (!vs_blob || !ps_blob || !ps_depth_blob) {
        return false;
    }
    if (FAILED(dev->CreateVertexShader(vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(),
                                       nullptr, blit_vs.GetAddressOf())) ||
        FAILED(dev->CreatePixelShader(ps_blob->GetBufferPointer(), ps_blob->GetBufferSize(),
                                      nullptr, blit_ps.GetAddressOf())) ||
        FAILED(dev->CreatePixelShader(ps_depth_blob->GetBufferPointer(),
                                      ps_depth_blob->GetBufferSize(), nullptr,
                                      blit_depth_ps.GetAddressOf()))) {
        return false;
    }

    D3D11_BUFFER_DESC cb_desc{};
    cb_desc.ByteWidth = sizeof(BlitConstants);
    cb_desc.Usage = D3D11_USAGE_DYNAMIC;
    cb_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cb_desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(dev->CreateBuffer(&cb_desc, nullptr, blit_cb.GetAddressOf()))) {
        return false;
    }

    D3D11_SAMPLER_DESC samp{};
    samp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    samp.AddressU = samp.AddressV = samp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    samp.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(dev->CreateSamplerState(&samp, linear_sampler.GetAddressOf()))) {
        return false;
    }
    samp.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    if (FAILED(dev->CreateSamplerState(&samp, nearest_sampler.GetAddressOf()))) {
        return false;
    }

    D3D11_DEPTH_STENCIL_DESC ds{};
    ds.DepthEnable = FALSE;
    ds.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    ds.DepthFunc = D3D11_COMPARISON_ALWAYS;
    if (FAILED(dev->CreateDepthStencilState(&ds, depth_disabled_state.GetAddressOf()))) {
        return false;
    }
    ds.DepthEnable = TRUE;
    ds.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    ds.DepthFunc = D3D11_COMPARISON_ALWAYS;
    if (FAILED(dev->CreateDepthStencilState(&ds, depth_write_state.GetAddressOf()))) {
        return false;
    }

    D3D11_BLEND_DESC blend{};
    blend.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    blend.RenderTarget[0].BlendEnable = FALSE;
    if (FAILED(dev->CreateBlendState(&blend, blend_disabled_state.GetAddressOf()))) {
        return false;
    }

    D3D11_RASTERIZER_DESC raster{};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;
    raster.DepthClipEnable = FALSE;
    raster.ScissorEnable = FALSE;
    raster.MultisampleEnable = FALSE;
    if (FAILED(dev->CreateRasterizerState(&raster, raster_state.GetAddressOf()))) {
        return false;
    }

    initialized = true;
    return true;
}

bool BlitHelper::DrawTriangle(Surface& source, Surface& dest, u32 src_slot, u32 dst_slot,
                              u32 src_level, u32 dst_level, u32 src_layer, u32 dst_layer,
                              const Common::Rectangle<u32>& src_rect,
                              const Common::Rectangle<u32>& dst_rect, bool depth_output) {
    if (!Initialize()) {
        return false;
    }
    ID3D11DeviceContext* ctx = device.GetContext();
    ID3D11Texture2D* src_tex = source.GetTexture(src_slot);
    ID3D11Texture2D* dst_tex = dest.GetTexture(dst_slot);
    if (!ctx || !src_tex || !dst_tex) {
        return false;
    }

    auto dsv = depth_output ? dest.CreateDSV(dst_slot, dst_level, dst_layer) : nullptr;
    auto rtv = depth_output ? nullptr : dest.CreateRTV(dst_slot, dst_level, dst_layer);
    if (depth_output && !dsv) {
        return false;
    }
    if (!depth_output && !rtv) {
        return false;
    }

    ComPtr<ID3D11ShaderResourceView> srv;
    if (depth_output && source.IsDepth()) {
        srv = source.CreateSRV(src_slot, src_level, src_layer, false);
        if (srv) {
            // SRV formats are already typed correctly for depth sampling.
        }
    } else {
        srv = source.CreateSRV(src_slot, src_level, src_layer, false);
    }
    if (!srv) {
        return false;
    }

    // Slot 0 stores the unscaled surface, while slots 1 and 3 store the resolution-scaled
    // surface. Normalize the source rectangle against the dimensions of the slot being sampled.
    u32 src_w{};
    u32 src_h{};
    if (src_slot == 0) {
        src_w = std::max(1u, source.width >> src_level);
        src_h = std::max(1u, source.height >> src_level);
    } else {
        src_w = std::max(1u, source.GetScaledWidth() >> src_level);
        src_h = std::max(1u, source.GetScaledHeight() >> src_level);
    }
    BlitConstants constants{};
    constants.src_rect[0] = static_cast<float>(std::min(src_rect.left, src_rect.right)) /
                            static_cast<float>(src_w);
    constants.src_rect[1] = static_cast<float>(std::min(src_rect.top, src_rect.bottom)) /
                            static_cast<float>(src_h);
    constants.src_rect[2] = static_cast<float>(src_rect.GetWidth()) / static_cast<float>(src_w);
    constants.src_rect[3] = static_cast<float>(src_rect.GetHeight()) / static_cast<float>(src_h);

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(ctx->Map(blit_cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        return false;
    }
    std::memcpy(mapped.pData, &constants, sizeof(constants));
    ctx->Unmap(blit_cb.Get(), 0);

    ID3D11ShaderResourceView* srvs[] = {srv.Get()};
    ID3D11SamplerState* samplers[] = {linear_sampler.Get()};
    ID3D11Buffer* cbs[] = {blit_cb.Get()};
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(blit_vs.Get(), nullptr, 0);
    ctx->PSSetShader(depth_output ? blit_depth_ps.Get() : blit_ps.Get(), nullptr, 0);
    ctx->PSSetShaderResources(0, 1, srvs);
    ctx->PSSetSamplers(0, 1, samplers);
    ctx->PSSetConstantBuffers(0, 1, cbs);
    ctx->VSSetConstantBuffers(0, 1, cbs);
    ctx->OMSetBlendState(blend_disabled_state.Get(), nullptr, 0xFFFFFFFF);
    ctx->OMSetDepthStencilState(depth_output ? depth_write_state.Get() : depth_disabled_state.Get(),
                                0);

    ID3D11RenderTargetView* rtvs[] = {rtv.Get()};
    ctx->OMSetRenderTargets(depth_output ? 0 : 1, depth_output ? nullptr : rtvs,
                            depth_output ? dsv.Get() : nullptr);

    D3D11_VIEWPORT vp{};
    vp.TopLeftX = static_cast<float>(std::min(dst_rect.left, dst_rect.right));
    vp.TopLeftY = static_cast<float>(std::min(dst_rect.top, dst_rect.bottom));
    vp.Width = static_cast<float>(dst_rect.GetWidth());
    vp.Height = static_cast<float>(dst_rect.GetHeight());
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    ctx->RSSetViewports(1, &vp);
    ctx->RSSetState(raster_state.Get());

    ctx->Draw(3, 0);

    ID3D11RenderTargetView* null_rtv = nullptr;
    ctx->OMSetRenderTargets(0, &null_rtv, nullptr);
    ID3D11ShaderResourceView* null_srv = nullptr;
    ctx->PSSetShaderResources(0, 1, &null_srv);
    return true;
}

bool BlitHelper::BlitTexture(Surface& source, Surface& dest, const VideoCore::TextureBlit& blit,
                             bool up_scale) {
    u32 src_slot = source.SampleSlot();
    u32 dst_slot = dest.RenderSlot();

    if (&source == &dest) {
        if (blit.src_level != blit.dst_level) {
            src_slot = dst_slot = source.SampleSlot();
        } else if (up_scale) {
            src_slot = 0;
            dst_slot = 1;
        } else {
            src_slot = 1;
            dst_slot = 0;
        }
    } else if (dest.sample_count > 1) {
        dst_slot = 3;
    } else {
        dst_slot = dest.SampleSlot();
    }

    const bool depth_output = dest.IsDepth();
    return DrawTriangle(source, dest, src_slot, dst_slot, blit.src_level, blit.dst_level,
                        blit.src_layer, blit.dst_layer, blit.src_rect, blit.dst_rect, depth_output);
}

bool BlitHelper::ConvertD24S8ToRGBA8(Surface&, Surface&, const VideoCore::TextureCopy&) {
    return false;
}

bool BlitHelper::ConvertRGBA4ToRGB5A1(Surface&, Surface&, const VideoCore::TextureCopy&) {
    return false;
}

bool BlitHelper::ResolveTexture(Surface& surface, u32 level, u32 layer) {
    runtime.ResolveTexture(surface, level, layer);
    return true;
}

bool BlitHelper::Filter(Surface&, const VideoCore::TextureBlit&) {
    // Custom GPU texture filters are not implemented for Direct3D 11; the generic nearest
    // scaling path is used instead.
    return false;
}

} // namespace D3D11
