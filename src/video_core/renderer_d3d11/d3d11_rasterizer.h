// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <d3d11.h>
#include <wrl/client.h>

#include <array>
#include <memory>
#include <unordered_map>

#include "common/math_util.h"
#include "video_core/rasterizer_accelerated.h"
#include "video_core/renderer_d3d11/d3d11_shader_manager.h"
#include "video_core/renderer_d3d11/d3d11_texture_runtime.h"

namespace VideoCore {
class CustomTexManager;
class RendererBase;
} // namespace VideoCore

namespace Pica {
struct DisplayTransferConfig;
struct MemoryFillConfig;
struct FramebufferConfig;
} // namespace Pica

namespace Frontend {
class EmuWindow;
}

namespace D3D11 {

using Microsoft::WRL::ComPtr;

struct ScreenInfo {
    ComPtr<ID3D11ShaderResourceView> display_srv;
    Common::Rectangle<float> display_texcoords{};
    u32 width{};
    u32 height{};
};

class Device;

class RasterizerD3D11 : public VideoCore::RasterizerAccelerated {
public:
    RasterizerD3D11(Memory::MemorySystem& memory, Pica::PicaCore& pica,
                    VideoCore::CustomTexManager& custom_tex_manager,
                    VideoCore::RendererBase& renderer, Device& device);
    ~RasterizerD3D11() override;

    void TickFrame();
    void LoadDefaultDiskResources(const std::atomic_bool& stop_loading,
                                  const VideoCore::DiskResourceLoadCallback& callback) override;
    void SwitchDiskResources(u64 title_id) override;

    void DrawTriangles() override;
    void FlushAll() override;
    void FlushRegion(PAddr addr, u32 size) override;
    void InvalidateRegion(PAddr addr, u32 size) override;
    void FlushAndInvalidateRegion(PAddr addr, u32 size) override;
    void ClearAll(bool flush) override;
    bool AccelerateDisplayTransfer(const Pica::DisplayTransferConfig& config) override;
    bool AccelerateTextureCopy(const Pica::DisplayTransferConfig& config) override;
    bool AccelerateFill(const Pica::MemoryFillConfig& config) override;
    bool AccelerateDisplay(const Pica::FramebufferConfig& config, PAddr framebuffer_addr,
                           u32 pixel_stride, ScreenInfo& screen_info);
    bool AccelerateDrawBatch(bool is_indexed) override;

    Surface* AllocateScreenSurface(const Pica::FramebufferConfig& config, PAddr framebuffer_addr,
                                   u32 pixel_stride, ScreenInfo& screen_info);

    Device& GetDevice() const noexcept {
        return device;
    }

private:
    bool Draw();
    void SyncDrawState();
    void SyncTextureUnits(const Framebuffer* framebuffer);
    void BindShadowTexture(Surface& surface, u32 unit);
    void SyncAndUploadLUTs();
    void SyncAndUploadLUTsLF();
    void UploadUniforms();
    bool BindPipelineState(ID3D11RenderTargetView* rtv, ID3D11DepthStencilView* dsv,
                           ID3D11UnorderedAccessView* uav, u32 sample_count,
                           const Common::Rectangle<s32>& scissor, ID3D11PixelShader* ps);

    struct RenderStateKey {
        u32 blend_enabled;
        u32 emulate_rgb_blend;
        u32 emulate_alpha_blend;
        u32 src_rgb;
        u32 dst_rgb;
        u32 op_rgb;
        u32 src_a;
        u32 dst_a;
        u32 op_a;
        u32 write_mask;
        u32 depth_test;
        u32 depth_write;
        u32 depth_func;
        u32 stencil_test;
        u32 stencil_func;
        u32 stencil_write_mask;
        u32 stencil_read_mask;
        u32 stencil_fail;
        u32 stencil_depth_fail;
        u32 stencil_pass;
        u32 cull_mode;
        u32 front_ccw;
        u32 flip_viewport;
        u32 topology;
        u32 sample_count;

        bool operator==(const RenderStateKey&) const = default;
    };
    struct RenderStateKeyHash {
        std::size_t operator()(const RenderStateKey& key) const noexcept {
            return static_cast<std::size_t>(Common::ComputeHash64(&key, sizeof(key)));
        }
    };
    struct PipelineObjects {
        ComPtr<ID3D11BlendState> blend;
        ComPtr<ID3D11DepthStencilState> depth_stencil;
        ComPtr<ID3D11RasterizerState> raster;
    };

    Device& device;
    Frontend::EmuWindow& render_window;
    TextureRuntime runtime;
    RasterizerCache res_cache;
    ShaderManager shader_manager;

    ComPtr<ID3D11Buffer> vertex_buffer;
    ComPtr<ID3D11Buffer> vs_data_buffer;
    ComPtr<ID3D11Buffer> fs_data_buffer;
    ComPtr<ID3D11Buffer> lut_lf_buffer;
    ComPtr<ID3D11Buffer> lut_rg_buffer;
    ComPtr<ID3D11Buffer> lut_rgba_buffer;
    ComPtr<ID3D11ShaderResourceView> lut_lf_srv;
    ComPtr<ID3D11ShaderResourceView> lut_rg_srv;
    ComPtr<ID3D11ShaderResourceView> lut_rgba_srv;
    ComPtr<ID3D11ShaderResourceView> null_srv_2d;
    ComPtr<ID3D11ShaderResourceView> null_srv_cube;
    ComPtr<ID3D11SamplerState> null_sampler;

    std::unordered_map<RenderStateKey, PipelineObjects, RenderStateKeyHash> state_cache;
    RenderStateKey current_key{};
    PipelineObjects* current_state{};
    ID3D11PixelShader* current_ps{};
    bool state_valid{};
    bool lut_lf_valid{};
    bool lut_rgba_valid{};
    u32 vertex_buffer_capacity{};
    std::array<ComPtr<ID3D11ShaderResourceView>, 16> bound_srvs;
    std::array<ComPtr<ID3D11SamplerState>, 16> bound_samplers;
};

} // namespace D3D11
