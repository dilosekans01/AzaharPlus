// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include <algorithm>
#include <cstring>
#include <vector>

#include "common/assert.h"
#include "common/alignment.h"
#include "common/logging/log.h"
#include "common/settings.h"
#include "core/memory.h"
#include "video_core/custom_textures/custom_tex_manager.h"
#include "video_core/pica/pica_core.h"
#include "video_core/pica/regs_internal.h"
#include "video_core/rasterizer_cache/pixel_format.h"
#include "video_core/rasterizer_cache/rasterizer_cache.h"
#include "video_core/renderer_base.h"
#include "video_core/renderer_d3d11/d3d11_device.h"
#include "video_core/renderer_d3d11/d3d11_rasterizer.h"
#include "video_core/renderer_d3d11/pica_to_d3d11.h"
#include "video_core/shader/generator/pica_fs_config.h"
#include "video_core/texture/texture_decode.h"
#include "core/frontend/emu_window.h"

namespace D3D11 {

using namespace Pica::Shader::Generator;

namespace {

constexpr u32 kVertexBufferSize = 16 * 1024 * 1024;
// SPIRV-Cross emits Buffer<float4> for samplerBuffer resources, so every LUT entry is padded
// to four floats and the SRV uses R32G32B32A32_FLOAT.
constexpr u32 kLutRgBytes = 3 * 128 * sizeof(Common::Vec4f);
constexpr u32 kLutRgbaBytes = (256 + 256) * sizeof(Common::Vec4f);
constexpr u32 kLutLfBytes =
    (256 * Pica::LightingRegs::NumLightingSampler + 128) * sizeof(Common::Vec4f);

ComPtr<ID3D11Buffer> MakeBuffer(Device& device, u32 size, UINT bind_flags, D3D11_USAGE usage,
                                UINT cpu_flags = 0) {
    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = size;
    desc.Usage = usage;
    desc.BindFlags = bind_flags;
    desc.CPUAccessFlags = cpu_flags;
    return device.CreateBuffer(desc);
}

ComPtr<ID3D11ShaderResourceView> MakeBufferSRV(Device& device, ID3D11Buffer* buffer,
                                               DXGI_FORMAT format, u32 element_size) {
    ComPtr<ID3D11ShaderResourceView> srv;
    if (!buffer || element_size == 0) {
        return srv;
    }
    D3D11_BUFFER_DESC buffer_desc{};
    buffer->GetDesc(&buffer_desc);
    D3D11_BUFFER_SRV desc{};
    desc.NumElements = buffer_desc.ByteWidth / element_size;
    D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc{};
    srv_desc.Format = format;
    srv_desc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    srv_desc.Buffer = desc;
    device.GetDevice()->CreateShaderResourceView(buffer, &srv_desc, srv.GetAddressOf());
    return srv;
}

void QueryBlendEmulation(const Pica::RegsInternal& regs, const Pica::Shader::Profile& profile,
                         bool& rgb_emulation, bool& alpha_emulation) {
    Pica::Shader::FramebufferConfig config{regs};
    config.ApplyProfile(profile);
    rgb_emulation = config.requested_rgb_blend.RequiresMinMaxEmulation();
    alpha_emulation = config.requested_alpha_blend.RequiresMinMaxEmulation();
}

} // Anonymous namespace

RasterizerD3D11::RasterizerD3D11(Memory::MemorySystem& memory, Pica::PicaCore& pica,
                                 VideoCore::CustomTexManager& custom_tex_manager,
                                 VideoCore::RendererBase& renderer, Device& device_)
    : VideoCore::RasterizerAccelerated{memory, pica}, device{device_},
      render_window{renderer.GetRenderWindow()}, runtime{device_, renderer},
      res_cache{memory, custom_tex_manager, runtime, regs, renderer}, shader_manager{device_} {

    shader_manager.Initialize();

    vertex_buffer = MakeBuffer(device, kVertexBufferSize, D3D11_BIND_VERTEX_BUFFER,
                               D3D11_USAGE_DYNAMIC, D3D11_CPU_ACCESS_WRITE);
    vs_data_buffer = MakeBuffer(device,
                                Common::AlignUp<u32>(sizeof(VSUniformData), 16),
                                D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DEFAULT);
    const u32 fs_size = Common::AlignUp<u32>(sizeof(FSUniformData), 16);
    fs_data_buffer = MakeBuffer(device, fs_size, D3D11_BIND_CONSTANT_BUFFER,
                                D3D11_USAGE_DEFAULT);
    lut_lf_buffer = MakeBuffer(device, kLutLfBytes, D3D11_BIND_SHADER_RESOURCE,
                               D3D11_USAGE_DEFAULT);
    lut_rg_buffer = MakeBuffer(device, kLutRgBytes, D3D11_BIND_SHADER_RESOURCE,
                               D3D11_USAGE_DEFAULT);
    lut_rgba_buffer = MakeBuffer(device, kLutRgbaBytes, D3D11_BIND_SHADER_RESOURCE,
                                 D3D11_USAGE_DEFAULT);
    lut_lf_srv = MakeBufferSRV(device, lut_lf_buffer.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT,
                               sizeof(Common::Vec4f));
    lut_rg_srv = MakeBufferSRV(device, lut_rg_buffer.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT,
                               sizeof(Common::Vec4f));
    lut_rgba_srv = MakeBufferSRV(device, lut_rgba_buffer.Get(), DXGI_FORMAT_R32G32B32A32_FLOAT,
                                 sizeof(Common::Vec4f));

    D3D11_SAMPLER_DESC samp{};
    samp.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    samp.AddressU = samp.AddressV = samp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    samp.MaxLOD = D3D11_FLOAT32_MAX;
    device.GetDevice()->CreateSamplerState(&samp, null_sampler.GetAddressOf());
}

RasterizerD3D11::~RasterizerD3D11() = default;

void RasterizerD3D11::TickFrame() {
    res_cache.TickFrame();
}

void RasterizerD3D11::LoadDefaultDiskResources(
    const std::atomic_bool& stop_loading, const VideoCore::DiskResourceLoadCallback& callback) {
    (void)stop_loading;
    (void)callback;
}

void RasterizerD3D11::SwitchDiskResources(u64 title_id) {
    (void)title_id;
}

void RasterizerD3D11::FlushAll() {
    res_cache.FlushAll();
}

void RasterizerD3D11::FlushRegion(PAddr addr, u32 size) {
    res_cache.FlushRegion(addr, size);
}

void RasterizerD3D11::InvalidateRegion(PAddr addr, u32 size) {
    res_cache.InvalidateRegion(addr, size);
}

void RasterizerD3D11::FlushAndInvalidateRegion(PAddr addr, u32 size) {
    res_cache.FlushRegion(addr, size);
    res_cache.InvalidateRegion(addr, size);
}

void RasterizerD3D11::ClearAll(bool flush) {
    res_cache.ClearAll(flush);
}

bool RasterizerD3D11::AccelerateDisplayTransfer(const Pica::DisplayTransferConfig& config) {
    return res_cache.AccelerateDisplayTransfer(config);
}

bool RasterizerD3D11::AccelerateTextureCopy(const Pica::DisplayTransferConfig& config) {
    return res_cache.AccelerateTextureCopy(config);
}

bool RasterizerD3D11::AccelerateFill(const Pica::MemoryFillConfig& config) {
    return res_cache.AccelerateFill(config);
}

bool RasterizerD3D11::AccelerateDrawBatch(bool is_indexed) {
    // Direct3D 11 currently processes vertices on the CPU and renders through the software
    // vertex path. Returning false makes the PICA core use that path.
    (void)is_indexed;
    return false;
}

Surface* RasterizerD3D11::AllocateScreenSurface(const Pica::FramebufferConfig& config,
                                                PAddr framebuffer_addr, u32 pixel_stride,
                                                ScreenInfo& screen_info) {
    if (framebuffer_addr == 0) {
        return nullptr;
    }
    VideoCore::SurfaceParams src_params;
    src_params.addr = framebuffer_addr;
    src_params.width = std::min(config.width.Value(), pixel_stride);
    src_params.height = config.height;
    src_params.stride = pixel_stride;
    src_params.is_tiled = false;
    src_params.pixel_format = VideoCore::PixelFormatFromGPUPixelFormat(config.color_format);
    src_params.UpdateParams();

    const auto [src_surface_id, src_rect] =
        res_cache.GetSurfaceSubRect(src_params, VideoCore::ScaleMatch::Ignore, true);
    if (!src_surface_id) {
        return nullptr;
    }
    Surface& surface = res_cache.GetSurface(src_surface_id);
    const u32 scaled_width = surface.GetScaledWidth();
    const u32 scaled_height = surface.GetScaledHeight();
    // Match the OpenGL/Vulkan convention for the transposed guest framebuffer layout.
    screen_info.display_texcoords = Common::Rectangle<float>{
        static_cast<float>(src_rect.bottom) / static_cast<float>(scaled_height),
        static_cast<float>(src_rect.left) / static_cast<float>(scaled_width),
        static_cast<float>(src_rect.top) / static_cast<float>(scaled_height),
        static_cast<float>(src_rect.right) / static_cast<float>(scaled_width),
    };
    screen_info.width = surface.width;
    screen_info.height = surface.height;
    screen_info.display_srv =
        surface.CreateSRV(surface.SampleSlot(), 0, 0xFFFFFFFF,
                          surface.texture_type == VideoCore::TextureType::CubeMap);
    return &surface;
}

bool RasterizerD3D11::AccelerateDisplay(const Pica::FramebufferConfig& config,
                                        PAddr framebuffer_addr, u32 pixel_stride,
                                        ScreenInfo& screen_info) {
    return AllocateScreenSurface(config, framebuffer_addr, pixel_stride, screen_info) != nullptr;
}

void RasterizerD3D11::SyncDrawState() {
    SyncDrawUniforms();
}

void RasterizerD3D11::SyncTextureUnits(const Framebuffer* framebuffer) {
    using TextureType = Pica::TexturingRegs::TextureConfig::TextureType;
    user_config = {};
    const auto pica_textures = regs.texturing.GetTextures();
    ID3D11DeviceContext* ctx = device.GetContext();

    // Register layout assigned in CompileGLSL:
    //   t/s 0..5: tex0 (ShadowCube uses six entries), t/s 6: tex1, t/s 7: tex2,
    //   t 8..10: LUT buffers, t/s 11: blend fallback, t/s 12: custom normal.
    constexpr u32 kSrvSlots = 13;
    constexpr std::array<u32, 3> kTextureSlots = {0, 6, 7};
    std::array<ID3D11ShaderResourceView*, kSrvSlots> srvs{};
    std::array<ID3D11SamplerState*, kSrvSlots> samplers{};

    Surface& null_surface = res_cache.GetSurface(VideoCore::NULL_SURFACE_ID);
    auto null_srv = null_surface.CreateSRV(null_surface.SampleSlot(), 0, 0xFFFFFFFF, false);
    for (u32 i = 0; i < kSrvSlots; ++i) {
        srvs[i] = null_srv.Get();
        samplers[i] = null_sampler.Get();
    }
    for (auto& view : bound_srvs) {
        view.Reset();
    }
    for (auto& sampler : bound_samplers) {
        sampler.Reset();
    }

    for (u32 index = 0; index < pica_textures.size(); ++index) {
        const auto& texture = pica_textures[index];
        const u32 slot = kTextureSlots[index];
        if (!texture.enabled) {
            continue;
        }

        if (index == 0) {
            switch (texture.config.type.Value()) {
            case TextureType::Shadow2D: {
                Surface& surface = res_cache.GetTextureSurface(texture);
                surface.flags |= VideoCore::SurfaceFlagBits::ShadowSource;
                Sampler& sampler = res_cache.GetSampler(texture.config);
                if (ID3D11ShaderResourceView* shadow_srv = surface.EnsureShadowSRV(0xFFFFFFFF)) {
                    srvs[slot] = shadow_srv;
                }
                samplers[slot] = sampler.Handle();
                continue;
            }
            case TextureType::ShadowCube: {
                using CubeFace = Pica::TexturingRegs::CubeFace;
                auto info = Pica::Texture::TextureInfo::FromPicaRegister(texture.config,
                                                                         texture.format);
                constexpr std::array faces = {
                    CubeFace::PositiveX, CubeFace::NegativeX, CubeFace::PositiveY,
                    CubeFace::NegativeY, CubeFace::PositiveZ, CubeFace::NegativeZ,
                };
                Sampler& sampler = res_cache.GetSampler(texture.config);
                for (u32 face_index = 0; face_index < faces.size(); ++face_index) {
                    info.physical_address =
                        regs.texturing.GetCubePhysicalAddress(faces[face_index]);
                    VideoCore::SurfaceId surface_id = res_cache.GetTextureSurface(info);
                    Surface& face_surface = res_cache.GetSurface(surface_id);
                    face_surface.flags |= VideoCore::SurfaceFlagBits::ShadowSource;
                    if (ID3D11ShaderResourceView* shadow_srv =
                            face_surface.EnsureShadowSRV(0xFFFFFFFF)) {
                        srvs[face_index] = shadow_srv;
                    }
                    samplers[face_index] = sampler.Handle();
                }
                continue;
            }
            case TextureType::TextureCube: {
                using CubeFace = Pica::TexturingRegs::CubeFace;
                const VideoCore::TextureCubeConfig config = {
                    .px = regs.texturing.GetCubePhysicalAddress(CubeFace::PositiveX),
                    .nx = regs.texturing.GetCubePhysicalAddress(CubeFace::NegativeX),
                    .py = regs.texturing.GetCubePhysicalAddress(CubeFace::PositiveY),
                    .ny = regs.texturing.GetCubePhysicalAddress(CubeFace::NegativeY),
                    .pz = regs.texturing.GetCubePhysicalAddress(CubeFace::PositiveZ),
                    .nz = regs.texturing.GetCubePhysicalAddress(CubeFace::NegativeZ),
                    .width = texture.config.width,
                    .levels = texture.config.lod.max_level + 1,
                    .format = texture.format,
                };
                Surface& surface = res_cache.GetTextureCube(config);
                Sampler& sampler = res_cache.GetSampler(texture.config);
                bound_srvs[slot] = surface.CreateSRV(surface.SampleSlot(), 0, 0xFFFFFFFF, true);
                if (!bound_srvs[slot]) {
                    bound_srvs[slot] = surface.CreateSRV(0, 0, 0xFFFFFFFF, true);
                }
                bound_samplers[slot] = sampler.Handle();
                srvs[slot] = bound_srvs[slot].Get();
                samplers[slot] = bound_samplers[slot].Get();
                continue;
            }
            default:
                break;
            }
        }

        Surface& surface = res_cache.GetTextureSurface(texture);
        Sampler& sampler = res_cache.GetSampler(texture.config);
        if (framebuffer && framebuffer->color_surface == &surface) {
            // Feedback loop: the color surface is sampled by the current draw. Copy the resolved
            // contents into the scratch slot so the shader reads the pre-draw data.
            bound_srvs[slot] = surface.EnsureFeedbackSRV(0);
        } else {
            bound_srvs[slot] = surface.CreateSRV(surface.SampleSlot(), 0, 0xFFFFFFFF, false);
        }
        bound_samplers[slot] = sampler.Handle();
        srvs[slot] = bound_srvs[slot].Get();
        samplers[slot] = bound_samplers[slot].Get();
    }

    srvs[8] = lut_lf_srv.Get();
    srvs[9] = lut_rg_srv.Get();
    srvs[10] = lut_rgba_srv.Get();

    // Min/max blend emulation samples the framebuffer color through the fallback texture slot.
    bool emulate_rgb = false;
    bool emulate_alpha = false;
    QueryBlendEmulation(regs, shader_manager.GetProfile(), emulate_rgb, emulate_alpha);
    if ((emulate_rgb || emulate_alpha) && framebuffer && framebuffer->color_surface) {
        bound_srvs[11] = framebuffer->color_surface->EnsureFeedbackSRV(0);
        if (bound_srvs[11]) {
            srvs[11] = bound_srvs[11].Get();
        }
    }
    samplers[11] = null_sampler.Get();

    ctx->PSSetShaderResources(0, kSrvSlots, srvs.data());
    ctx->PSSetSamplers(0, kSrvSlots, samplers.data());
}

void RasterizerD3D11::BindShadowTexture(Surface& surface, u32 unit) {
    (void)surface;
    (void)unit;
}

void RasterizerD3D11::SyncAndUploadLUTs() {
    if (!pica.proctex.table_dirty) {
        return;
    }

    std::vector<u8> rg_data(kLutRgBytes);
    std::vector<u8> rgba_data(kLutRgbaBytes);
    std::size_t rg_offset = 0;
    std::size_t rgba_offset = 0;

    const auto write_value_lut = [&](const auto& lut, int& out_offset) {
        Common::Vec4f* dest = reinterpret_cast<Common::Vec4f*>(rg_data.data() + rg_offset);
        for (u32 i = 0; i < static_cast<u32>(lut.size()); ++i) {
            dest[i] = {lut[i].ToFloat(), lut[i].DiffToFloat(), 0.0f, 0.0f};
        }
        out_offset = static_cast<int>(rg_offset / sizeof(Common::Vec4f));
        rg_offset += lut.size() * sizeof(Common::Vec4f);
    };

    write_value_lut(pica.proctex.noise_table, fs_data.proctex_noise_lut_offset);
    write_value_lut(pica.proctex.color_map_table, fs_data.proctex_color_map_offset);
    write_value_lut(pica.proctex.alpha_map_table, fs_data.proctex_alpha_map_offset);

    {
        Common::Vec4f* dest = reinterpret_cast<Common::Vec4f*>(rgba_data.data() + rgba_offset);
        for (u32 i = 0; i < static_cast<u32>(pica.proctex.color_table.size()); ++i) {
            dest[i] = pica.proctex.color_table[i].ToVector() / 255.0f;
        }
        fs_data.proctex_lut_offset = static_cast<int>(rgba_offset / sizeof(Common::Vec4f));
        rgba_offset += pica.proctex.color_table.size() * sizeof(Common::Vec4f);
    }
    {
        Common::Vec4f* dest = reinterpret_cast<Common::Vec4f*>(rgba_data.data() + rgba_offset);
        for (u32 i = 0; i < static_cast<u32>(pica.proctex.color_diff_table.size()); ++i) {
            dest[i] = pica.proctex.color_diff_table[i].ToVector() / 255.0f;
        }
        fs_data.proctex_diff_lut_offset = static_cast<int>(rgba_offset / sizeof(Common::Vec4f));
        rgba_offset += pica.proctex.color_diff_table.size() * sizeof(Common::Vec4f);
    }

    auto* ctx = device.GetContext();
    ctx->UpdateSubresource(lut_rg_buffer.Get(), 0, nullptr, rg_data.data(), 0, 0);
    ctx->UpdateSubresource(lut_rgba_buffer.Get(), 0, nullptr, rgba_data.data(), 0, 0);
    pica.proctex.table_dirty = 0;
    fs_data_dirty = true;
}

void RasterizerD3D11::SyncAndUploadLUTsLF() {
    if (!pica.lighting.lut_dirty && !pica.fog.lut_dirty) {
        return;
    }
    std::vector<u8> data(kLutLfBytes);
    std::size_t offset = 0;

    for (u32 index = 0; index < static_cast<u32>(pica.lighting.luts.size()); ++index) {
        const auto& source = pica.lighting.luts[index];
        Common::Vec4f* dest = reinterpret_cast<Common::Vec4f*>(data.data() + offset);
        for (u32 i = 0; i < static_cast<u32>(source.size()); ++i) {
            dest[i] = {source[i].ToFloat(), source[i].DiffToFloat(), 0.0f, 0.0f};
        }
        fs_data.lighting_lut_offset[index / 4][index % 4] =
            static_cast<int>(offset / sizeof(Common::Vec4f));
        offset += source.size() * sizeof(Common::Vec4f);
    }
    {
        Common::Vec4f* dest = reinterpret_cast<Common::Vec4f*>(data.data() + offset);
        for (u32 i = 0; i < static_cast<u32>(pica.fog.lut.size()); ++i) {
            dest[i] = {pica.fog.lut[i].ToFloat(), pica.fog.lut[i].DiffToFloat(), 0.0f, 0.0f};
        }
        fs_data.fog_lut_offset = static_cast<int>(offset / sizeof(Common::Vec4f));
        offset += pica.fog.lut.size() * sizeof(Common::Vec4f);
    }

    device.GetContext()->UpdateSubresource(lut_lf_buffer.Get(), 0, nullptr, data.data(), 0, 0);
    pica.lighting.lut_dirty = 0;
    pica.fog.lut_dirty = false;
    fs_data_dirty = true;
}

void RasterizerD3D11::UploadUniforms() {
    auto* ctx = device.GetContext();
    if (vs_data_dirty) {
        ctx->UpdateSubresource(vs_data_buffer.Get(), 0, nullptr, &vs_data, 0, 0);
        vs_data_dirty = false;
    }
    if (fs_data_dirty) {
        ctx->UpdateSubresource(fs_data_buffer.Get(), 0, nullptr, &fs_data, 0, 0);
        fs_data_dirty = false;
    }
    ID3D11Buffer* vs_cb = vs_data_buffer.Get();
    ID3D11Buffer* fs_cb = fs_data_buffer.Get();
    ctx->VSSetConstantBuffers(1, 1, &vs_cb);
    ctx->PSSetConstantBuffers(2, 1, &fs_cb);
}

bool RasterizerD3D11::BindPipelineState(ID3D11RenderTargetView* rtv, ID3D11DepthStencilView* dsv,
                                        ID3D11UnorderedAccessView* uav, u32 sample_count,
                                        const Common::Rectangle<s32>& scissor,
                                        ID3D11PixelShader* ps) {
    auto* ctx = device.GetContext();
    ID3D11Device* dev = device.GetDevice();

    const auto& om = regs.framebuffer.output_merger;
    const auto& fb = regs.framebuffer.framebuffer;

    RenderStateKey key{};
    key.blend_enabled = om.alphablend_enable ? 1 : 0;
    bool emulate_rgb_blend = false;
    bool emulate_alpha_blend = false;
    QueryBlendEmulation(regs, shader_manager.GetProfile(), emulate_rgb_blend,
                        emulate_alpha_blend);
    key.emulate_rgb_blend = emulate_rgb_blend ? 1 : 0;
    key.emulate_alpha_blend = emulate_alpha_blend ? 1 : 0;
    key.src_rgb = static_cast<u32>(om.alpha_blending.factor_source_rgb.Value());
    key.dst_rgb = static_cast<u32>(om.alpha_blending.factor_dest_rgb.Value());
    key.op_rgb = static_cast<u32>(om.alpha_blending.blend_equation_rgb.Value());
    key.src_a = static_cast<u32>(om.alpha_blending.factor_source_a.Value());
    key.dst_a = static_cast<u32>(om.alpha_blending.factor_dest_a.Value());
    key.op_a = static_cast<u32>(om.alpha_blending.blend_equation_a.Value());
    u32 write_mask = 0;
    if (fb.allow_color_write != 0) {
        if (om.red_enable) {
            write_mask |= D3D11_COLOR_WRITE_ENABLE_RED;
        }
        if (om.green_enable) {
            write_mask |= D3D11_COLOR_WRITE_ENABLE_GREEN;
        }
        if (om.blue_enable) {
            write_mask |= D3D11_COLOR_WRITE_ENABLE_BLUE;
        }
        if (om.alpha_enable) {
            write_mask |= D3D11_COLOR_WRITE_ENABLE_ALPHA;
        }
    }
    if (!om.alphablend_enable && om.logic_op == Pica::FramebufferRegs::LogicOp::NoOp) {
        // Direct3D 11 has no logic-op stage. The fragment shader emulates the PICA logic op,
        // and NoOp leaves the shader color untouched, so disable color writes to keep the
        // destination color while still allowing depth and stencil writes.
        write_mask = 0;
    }
    key.write_mask = write_mask;
    const bool depth_test = om.depth_test_enable == 1;
    const bool depth_write = fb.allow_depth_stencil_write != 0 && om.depth_write_enable != 0;
    key.depth_test = (depth_test || depth_write) ? 1 : 0;
    key.depth_write = depth_write ? 1 : 0;
    key.depth_func = static_cast<u32>(depth_test ? om.depth_test_func.Value()
                                                 : Pica::FramebufferRegs::CompareFunc::Always);
    const bool has_stencil = fb.depth_format == Pica::FramebufferRegs::DepthFormat::D24S8;
    const bool stencil_test = om.stencil_test.enable && has_stencil;
    key.stencil_test = stencil_test ? 1 : 0;
    key.stencil_func = static_cast<u32>(om.stencil_test.func.Value());
    key.stencil_write_mask = (fb.allow_depth_stencil_write != 0)
                                 ? static_cast<u32>(om.stencil_test.write_mask)
                                 : 0u;
    key.stencil_read_mask = om.stencil_test.input_mask;
    key.stencil_fail = static_cast<u32>(om.stencil_test.action_stencil_fail.Value());
    key.stencil_depth_fail = static_cast<u32>(om.stencil_test.action_depth_fail.Value());
    key.stencil_pass = static_cast<u32>(om.stencil_test.action_depth_pass.Value());
    const bool flipped = fb.IsFlipped();
    key.cull_mode = static_cast<u32>(regs.rasterizer.cull_mode.Value());
    key.front_ccw = PicaToD3D11::FrontCounterClockwise(regs.rasterizer.cull_mode) ? 1 : 0;
    key.flip_viewport = flipped ? 1 : 0;
    key.topology = static_cast<u32>(Pica::PipelineRegs::TriangleTopology::List);
    key.sample_count = sample_count;

    auto it = state_cache.find(key);
    if (it == state_cache.end()) {
        PipelineObjects objects{};

        D3D11_BLEND_DESC blend{};
        blend.AlphaToCoverageEnable = FALSE;
        blend.IndependentBlendEnable = FALSE;
        auto& rt = blend.RenderTarget[0];
        rt.BlendEnable = key.blend_enabled ? TRUE : FALSE;
        if (emulate_rgb_blend) {
            rt.SrcBlend = D3D11_BLEND_ONE;
            rt.DestBlend = D3D11_BLEND_ZERO;
            rt.BlendOp = D3D11_BLEND_OP_ADD;
        } else {
            rt.SrcBlend = PicaToD3D11::BlendFunc(om.alpha_blending.factor_source_rgb);
            rt.DestBlend = PicaToD3D11::BlendFunc(om.alpha_blending.factor_dest_rgb);
            rt.BlendOp = PicaToD3D11::BlendEquation(om.alpha_blending.blend_equation_rgb);
        }
        if (emulate_alpha_blend) {
            rt.SrcBlendAlpha = D3D11_BLEND_ONE;
            rt.DestBlendAlpha = D3D11_BLEND_ZERO;
            rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
        } else {
            rt.SrcBlendAlpha = PicaToD3D11::BlendFunc(om.alpha_blending.factor_source_a);
            rt.DestBlendAlpha = PicaToD3D11::BlendFunc(om.alpha_blending.factor_dest_a);
            rt.BlendOpAlpha = PicaToD3D11::BlendEquation(om.alpha_blending.blend_equation_a);
        }
        rt.RenderTargetWriteMask = static_cast<UINT8>(write_mask);
        dev->CreateBlendState(&blend, objects.blend.GetAddressOf());

        D3D11_DEPTH_STENCIL_DESC ds{};
        ds.DepthEnable = key.depth_test ? TRUE : FALSE;
        ds.DepthWriteMask = key.depth_write ? D3D11_DEPTH_WRITE_MASK_ALL
                                            : D3D11_DEPTH_WRITE_MASK_ZERO;
        ds.DepthFunc = PicaToD3D11::CompareFunc(
            depth_test ? om.depth_test_func.Value() : Pica::FramebufferRegs::CompareFunc::Always);
        ds.StencilEnable = stencil_test ? TRUE : FALSE;
        ds.StencilReadMask = static_cast<UINT8>(key.stencil_read_mask);
        ds.StencilWriteMask = static_cast<UINT8>(key.stencil_write_mask);
        ds.FrontFace.StencilFunc = PicaToD3D11::CompareFunc(om.stencil_test.func);
        ds.FrontFace.StencilFailOp =
            PicaToD3D11::StencilOp(om.stencil_test.action_stencil_fail);
        ds.FrontFace.StencilDepthFailOp =
            PicaToD3D11::StencilOp(om.stencil_test.action_depth_fail);
        ds.FrontFace.StencilPassOp = PicaToD3D11::StencilOp(om.stencil_test.action_depth_pass);
        ds.BackFace = ds.FrontFace;
        dev->CreateDepthStencilState(&ds, objects.depth_stencil.GetAddressOf());

        D3D11_RASTERIZER_DESC raster{};
        raster.FillMode = D3D11_FILL_SOLID;
        raster.CullMode = PicaToD3D11::CullMode(regs.rasterizer.cull_mode, flipped);
        raster.FrontCounterClockwise =
            PicaToD3D11::FrontCounterClockwise(regs.rasterizer.cull_mode) ? TRUE : FALSE;
        raster.DepthClipEnable = TRUE;
        raster.ScissorEnable = TRUE;
        raster.MultisampleEnable = sample_count > 1 ? TRUE : FALSE;
        raster.AntialiasedLineEnable = FALSE;
        dev->CreateRasterizerState(&raster, objects.raster.GetAddressOf());

        it = state_cache.emplace(key, std::move(objects)).first;
    }

    const PipelineObjects& objects = it->second;
    Common::Vec4f blend_color = PicaToD3D11::ColorRGBA8(om.blend_const.raw);
    auto uses_constant_alpha = [](Pica::FramebufferRegs::BlendFactor factor) {
        return factor == Pica::FramebufferRegs::BlendFactor::ConstantAlpha ||
               factor == Pica::FramebufferRegs::BlendFactor::OneMinusConstantAlpha;
    };
    if (uses_constant_alpha(om.alpha_blending.factor_source_rgb) ||
        uses_constant_alpha(om.alpha_blending.factor_dest_rgb)) {
        // Direct3D 11 uses the RGB components of the blend factor for RGB blending and only the
        // alpha component for alpha blending, while PICA's constant-alpha factor uses alpha for
        // every channel.
        blend_color.x = blend_color.w;
        blend_color.y = blend_color.w;
        blend_color.z = blend_color.w;
    }
    const float blend_factor[4] = {blend_color.x, blend_color.y, blend_color.z, blend_color.w};
    ctx->OMSetBlendState(objects.blend.Get(), blend_factor, 0xFFFFFFFF);
    ctx->OMSetDepthStencilState(objects.depth_stencil.Get(),
                                om.stencil_test.reference_value);

    if (uav) {
        ID3D11UnorderedAccessView* uavs[] = {uav};
        ctx->OMSetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, 0, 1, uavs, nullptr);
    } else {
        ID3D11RenderTargetView* rtvs[] = {rtv};
        const UINT num_views = rtv ? 1 : 0;
        ctx->OMSetRenderTargetsAndUnorderedAccessViews(num_views, rtv ? rtvs : nullptr, dsv, 0, 0,
                                                       nullptr, nullptr);
    }

    D3D11_RECT d3d_scissor{};
    d3d_scissor.left = std::min(scissor.left, scissor.right);
    d3d_scissor.right = std::max(scissor.left, scissor.right);
    d3d_scissor.top = std::min(scissor.top, scissor.bottom);
    d3d_scissor.bottom = std::max(scissor.top, scissor.bottom);
    ctx->RSSetScissorRects(1, &d3d_scissor);
    ctx->RSSetState(objects.raster.Get());
    ctx->PSSetShader(ps, nullptr, 0);
    return true;
}

bool RasterizerD3D11::Draw() {
    SyncDrawState();

    const bool shadow_rendering = regs.framebuffer.IsShadowRendering();
    const bool has_stencil = regs.framebuffer.HasStencil();
    const auto& om = regs.framebuffer.output_merger;
    const auto& fb = regs.framebuffer.framebuffer;

    const bool color_write = fb.allow_color_write != 0 &&
                             (om.red_enable || om.green_enable || om.blue_enable ||
                              om.alpha_enable);
    const bool write_color_fb = shadow_rendering || color_write;
    const bool write_depth_fb =
        (fb.allow_depth_stencil_write != 0 && om.depth_write_enable != 0) ||
        (has_stencil && om.stencil_test.enable && om.stencil_test.write_mask != 0 &&
         fb.allow_depth_stencil_write != 0);
    const bool using_color_fb = fb.GetColorBufferPhysicalAddress() != 0 && write_color_fb;
    const bool using_depth_fb =
        !shadow_rendering && fb.GetDepthBufferPhysicalAddress() != 0 &&
        (write_depth_fb || om.depth_test_enable != 0 ||
         (has_stencil && om.stencil_test.enable));

    const auto fb_helper = res_cache.GetFramebufferSurfaces(using_color_fb, using_depth_fb);
    Framebuffer* framebuffer = fb_helper.Framebuffer();
    if (!framebuffer->color_id && framebuffer->shadow_rendering) {
        return true;
    }

    const auto draw_rect = fb_helper.DrawRect();
    if (draw_rect.GetArea() == 0) {
        return true;
    }

    const auto [scissor_x1, scissor_y2, scissor_x2, scissor_y1] = fb_helper.Scissor();
    if (fs_data.scissor_x1 != scissor_x1 || fs_data.scissor_x2 != scissor_x2 ||
        fs_data.scissor_y1 != scissor_y1 || fs_data.scissor_y2 != scissor_y2) {
        fs_data.scissor_x1 = scissor_x1;
        fs_data.scissor_x2 = scissor_x2;
        fs_data.scissor_y1 = scissor_y1;
        fs_data.scissor_y2 = scissor_y2;
        fs_data_dirty = true;
    }

    SyncTextureUnits(framebuffer);
    SyncAndUploadLUTs();
    SyncAndUploadLUTsLF();

    ID3D11PixelShader* ps = shader_manager.GetFragmentShader(regs, user_config);
    if (!ps) {
        vertex_batch.clear();
        return false;
    }
    UploadUniforms();

    const auto viewport = fb_helper.Viewport();
    auto* ctx = device.GetContext();

    ID3D11RenderTargetView* rtv =
        shadow_rendering ? nullptr : (framebuffer->rtv ? framebuffer->rtv.Get() : nullptr);
    ID3D11DepthStencilView* dsv =
        shadow_rendering ? nullptr : (framebuffer->dsv ? framebuffer->dsv.Get() : nullptr);
    ID3D11UnorderedAccessView* uav =
        shadow_rendering ? framebuffer->shadow_uav.Get() : nullptr;
    if (shadow_rendering && !uav) {
        vertex_batch.clear();
        return true;
    }

    const Common::Rectangle<s32> scissor_rect{static_cast<s32>(draw_rect.left),
                                              static_cast<s32>(draw_rect.top),
                                              static_cast<s32>(draw_rect.right),
                                              static_cast<s32>(draw_rect.bottom)};
    BindPipelineState(rtv, dsv, uav, framebuffer->Samples(), scissor_rect, ps);

    D3D11_VIEWPORT d3d_viewport{};
    d3d_viewport.TopLeftX = static_cast<float>(viewport.x);
    d3d_viewport.TopLeftY = static_cast<float>(viewport.y);
    d3d_viewport.Width = static_cast<float>(viewport.width);
    d3d_viewport.Height = static_cast<float>(viewport.height);
    d3d_viewport.MinDepth = 0.0f;
    d3d_viewport.MaxDepth = 1.0f;
    ctx->RSSetViewports(1, &d3d_viewport);

    ctx->IASetInputLayout(shader_manager.GetInputLayout());
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(shader_manager.GetTrivialVertexShader(), nullptr, 0);

    const std::size_t vertex_bytes = vertex_batch.size() * sizeof(HardwareVertex);
    if (vertex_bytes > 0 && vertex_bytes <= kVertexBufferSize && vertex_buffer) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(ctx->Map(vertex_buffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
            std::memcpy(mapped.pData, vertex_batch.data(), vertex_bytes);
            ctx->Unmap(vertex_buffer.Get(), 0);
            UINT stride = sizeof(HardwareVertex);
            UINT offset = 0;
            ID3D11Buffer* vb = vertex_buffer.Get();
            ctx->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
            ctx->Draw(static_cast<UINT>(vertex_batch.size()), 0);
        }
    }

    if (!shadow_rendering && framebuffer->color_id) {
        Surface& color_surface = res_cache.GetSurface(framebuffer->color_id);
        if (color_surface.sample_count > 1) {
            runtime.ResolveTexture(color_surface, framebuffer->color_level, 0);
        }
    }
    if (!shadow_rendering && framebuffer->depth_id) {
        Surface& depth_surface = res_cache.GetSurface(framebuffer->depth_id);
        if (depth_surface.sample_count > 1) {
            runtime.ResolveTexture(depth_surface, framebuffer->depth_level, 0);
        }
    }

    vertex_batch.clear();
    return true;
}

void RasterizerD3D11::DrawTriangles() {
    if (vertex_batch.empty()) {
        return;
    }
    Draw();
}

} // namespace D3D11

namespace VideoCore {
template class RasterizerCache<D3D11::Traits>;
} // namespace VideoCore
