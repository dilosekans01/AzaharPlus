// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <d3d11.h>
#include <wrl/client.h>

#include <array>
#include <limits>
#include <span>
#include <vector>

#include "video_core/rasterizer_cache/framebuffer_base.h"
#include "video_core/rasterizer_cache/rasterizer_cache_base.h"
#include "video_core/rasterizer_cache/surface_base.h"

namespace VideoCore {
struct Material;
class RendererBase;
} // namespace VideoCore

namespace D3D11 {

using Microsoft::WRL::ComPtr;

class Device;
class BlitHelper;
class Surface;
class TextureRuntime;

struct TextureSlot {
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11DepthStencilView> dsv;
    ComPtr<ID3D11UnorderedAccessView> uav;
    ComPtr<ID3D11ShaderResourceView> depth_srv;
    ComPtr<ID3D11ShaderResourceView> stencil_srv;
};

class TextureRuntime {
    friend class Surface;
    friend class BlitHelper;

public:
    TextureRuntime(Device& device, VideoCore::RendererBase& renderer);
    ~TextureRuntime();

    u64 GetResourceTick();
    u64 GetResourceFreeTick() {
        return GetResourceTick();
    }
    u64 GetResourceRecycleTick() {
        return GetResourceFreeTick();
    }

    void Finish();

    bool NeedsConversion(const Surface& surface) const;
    VideoCore::StagingData FindStaging(u32 size, bool upload);

    bool SupportsCustomFormat(VideoCore::CustomPixelFormat pixel_format) const;
    bool Reinterpret(Surface& source, Surface& dest, const VideoCore::TextureCopy& copy);
    void ClearTexture(Surface& surface, const VideoCore::TextureClear& clear);
    bool CopyTextures(Surface& source, Surface& dest,
                      std::span<const VideoCore::TextureCopy> copies);
    bool CopyTextures(Surface& source, Surface& dest, const VideoCore::TextureCopy& copy) {
        return CopyTextures(source, dest, std::array{copy});
    }
    bool BlitTextures(Surface& source, Surface& dest, const VideoCore::TextureBlit& blit);
    void GenerateMipmaps(Surface& surface);
    void ResolveTexture(Surface& surface, u32 level = 0, u32 layer = 0);

    Device& GetDevice() const noexcept {
        return device;
    }

private:
    Device& device;
    VideoCore::RendererBase& renderer;
    BlitHelper* blit_helper{};
    std::vector<u8> staging_buffer;
    u64 tick = 1;
};

class Surface : public VideoCore::SurfaceBase {
    friend class TextureRuntime;
    friend class BlitHelper;

public:
    explicit Surface(TextureRuntime& runtime, const VideoCore::SurfaceParams& params,
                     const VideoCore::SurfaceFlagBits& initial_flag_bits = {});
    explicit Surface(TextureRuntime& runtime, const VideoCore::SurfaceBase& surface,
                     const VideoCore::Material* material);

    Surface(const Surface&) = delete;
    Surface& operator=(const Surface&) = delete;
    Surface(Surface&& o) noexcept = default;
    Surface& operator=(Surface&& o) noexcept = delete;

    TextureRuntime& GetRuntime() const noexcept {
        return runtime;
    }

    bool IsDepth() const noexcept {
        return type == VideoCore::SurfaceType::Depth ||
               type == VideoCore::SurfaceType::DepthStencil;
    }

    DXGI_FORMAT GetDXGIFormat() const noexcept;
    u32 GetWidth() const noexcept {
        return width;
    }
    u32 GetHeight() const noexcept {
        return height;
    }
    u32 GetResScale() const noexcept {
        return res_scale;
    }

    ID3D11Texture2D* GetTexture(u32 slot = 0) const noexcept {
        return slots[slot].texture.Get();
    }
    ID3D11ShaderResourceView* GetSRV() const noexcept {
        return slots[0].srv.Get();
    }

    /// Returns the surface texture slot used for sampling (scaled when available).
    u32 SampleSlot() const noexcept {
        return res_scale > 1 ? 1 : 0;
    }
    u32 RenderSlot() const noexcept {
        return sample_count > 1 ? 3 : SampleSlot();
    }

    ComPtr<ID3D11ShaderResourceView> CreateSRV(u32 slot, u32 level, u32 layer, bool all_layers);
    ComPtr<ID3D11RenderTargetView> CreateRTV(u32 slot, u32 level, u32 layer);
    ComPtr<ID3D11DepthStencilView> CreateDSV(u32 slot, u32 level, u32 layer);
    ComPtr<ID3D11ShaderResourceView> CreateDepthSRV(u32 slot, u32 level, u32 layer);
    ComPtr<ID3D11ShaderResourceView> CreateStencilSRV(u32 slot, u32 level, u32 layer);

    /// Ensures the auxiliary R32_UINT shadow buffer exists and returns its views.
    ID3D11UnorderedAccessView* EnsureShadowUAV(u32 level = 0);
    ID3D11ShaderResourceView* EnsureShadowSRV(u32 layer = 0xFFFFFFFF);

    /// Copies the current resolved contents of this surface into slot 2 for feedback reads.
    ComPtr<ID3D11ShaderResourceView> EnsureFeedbackSRV(u32 level = 0);

    /// Clears (or records a pending clear for) the auxiliary shadow buffer.
    void ClearShadowBuffer(const Common::Vec4f& color);

    void Upload(const VideoCore::BufferTextureCopy& upload,
                const VideoCore::StagingData& staging);
    void UploadCustom(const VideoCore::Material* material, u32 level);
    void Download(const VideoCore::BufferTextureCopy& download,
                  const VideoCore::StagingData& staging);
    void ScaleUp(u32 new_scale, u8 new_sample_count);
    u32 GetInternalBytesPerPixel() const;

private:
    void CreateSlot(u32 slot, u32 w, u32 h, u32 samples);
    void BlitScale(const VideoCore::TextureBlit& blit, bool up_scale);
    void UploadRaw(const VideoCore::BufferTextureCopy& upload,
                   const VideoCore::StagingData& staging);

    TextureRuntime& runtime;
    std::array<TextureSlot, 4> slots;
    TextureSlot shadow_slot;
    std::array<ComPtr<ID3D11ShaderResourceView>, 6> shadow_face_srvs;
    bool shadow_clear_pending{true};
    Common::Vec4f shadow_clear_value{1.0f, 1.0f, 1.0f, 1.0f};
    DXGI_FORMAT resource_format = DXGI_FORMAT_R8G8B8A8_UNORM;
    DXGI_FORMAT srv_format = DXGI_FORMAT_R8G8B8A8_UNORM;
    DXGI_FORMAT dsv_format = DXGI_FORMAT_UNKNOWN;
    u32 shadow_levels = 0;
    u32 shadow_width = 0;
    u32 shadow_height = 0;
};

class Framebuffer : public VideoCore::FramebufferParams {
public:
    Framebuffer(TextureRuntime& runtime, const VideoCore::FramebufferParams& params,
                Surface* color, Surface* depth);
    ~Framebuffer();

    [[nodiscard]] u32 Scale() const noexcept {
        return res_scale;
    }
    [[nodiscard]] u32 Samples() const noexcept {
        return sample_count;
    }
    [[nodiscard]] u32 Width() const noexcept {
        return width;
    }
    [[nodiscard]] u32 Height() const noexcept {
        return height;
    }

    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11DepthStencilView> dsv;
    ComPtr<ID3D11UnorderedAccessView> shadow_uav;
    Surface* color_surface{};
    Surface* depth_surface{};
    u32 color_level{};
    u32 depth_level{};

private:
    u32 width{};
    u32 height{};
    u32 res_scale{1};
    u32 sample_count{1};
};

class Sampler {
public:
    Sampler(TextureRuntime& runtime, const VideoCore::SamplerParams& params);
    ~Sampler();

    Sampler(const Sampler&) = delete;
    Sampler& operator=(const Sampler&) = delete;
    Sampler(Sampler&&) noexcept = default;
    Sampler& operator=(Sampler&&) noexcept = default;

    [[nodiscard]] ID3D11SamplerState* Handle() const noexcept {
        return sampler.Get();
    }

private:
    ComPtr<ID3D11SamplerState> sampler;
};

class DebugScope {
public:
    template <typename... T>
    explicit DebugScope(TextureRuntime&, Common::Vec4f, fmt::format_string<T...>, T&&...) {}
    explicit DebugScope(TextureRuntime&, Common::Vec4f, std::string_view) {}
};

struct Traits {
    using Runtime = D3D11::TextureRuntime;
    using Sampler = D3D11::Sampler;
    using Surface = D3D11::Surface;
    using Framebuffer = D3D11::Framebuffer;
    using DebugScope = D3D11::DebugScope;
};

using RasterizerCache = VideoCore::RasterizerCache<Traits>;

} // namespace D3D11
