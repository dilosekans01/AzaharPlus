// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include <array>
#include <string>

#include "common/hash.h"
#include "common/logging/log.h"
#include "video_core/pica/regs_internal.h"
#include "video_core/renderer_d3d11/d3d11_device.h"
#include "video_core/renderer_d3d11/d3d11_shader_manager.h"
#include "video_core/renderer_d3d11/d3d11_shader_util.h"
#include "video_core/shader/generator/glsl_fs_shader_gen.h"
#include "video_core/shader/generator/glsl_shader_gen.h"
#include "video_core/shader/generator/pica_fs_config.h"
#include "video_core/shader/generator/shader_gen.h"

namespace D3D11 {

using namespace Pica::Shader::Generator;
using Pica::Shader::FSConfig;

namespace {

constexpr char kFallbackFS[] = R"(
struct LightSrc {
    float3 specular_0;
    float3 specular_1;
    float3 diffuse;
    float3 ambient;
    float3 position;
    float3 spot_direction;
    float dist_atten_bias;
    float dist_atten_scale;
};

cbuffer fs_data : register(b2) {
    int framebuffer_scale;
    int alphatest_ref;
    float depth_scale;
    float depth_offset;
    float shadow_bias_constant;
    float shadow_bias_linear;
    int scissor_x1;
    int scissor_y1;
    int scissor_x2;
    int scissor_y2;
    int fog_lut_offset;
    int proctex_noise_lut_offset;
    int proctex_color_map_offset;
    int proctex_alpha_map_offset;
    int proctex_lut_offset;
    int proctex_diff_lut_offset;
    float proctex_bias;
    int shadow_texture_bias;
    int4 lighting_lut_offset[6];
    float3 fog_color;
    float2 proctex_noise_f;
    float2 proctex_noise_a;
    float2 proctex_noise_p;
    float3 lighting_global_ambient;
    LightSrc light_src[8];
    float4 const_color[6];
    float4 tev_combiner_buffer_color;
    float3 tex_lod_bias;
    float4 tex_border_color[3];
    float4 blend_color;
};

struct FSOut {
    float4 color : SV_Target0;
    float depth : SV_Depth;
};

// The vertex shader declares its outputs at locations 1..7 (location 0 is the input position),
// so the pixel shader inputs must use TEXCOORD1..7 as well.
FSOut main(float4 pos : SV_Position, float4 color : TEXCOORD1, float2 t0 : TEXCOORD2,
           float2 t1 : TEXCOORD3, float2 t2 : TEXCOORD4, float tcw : TEXCOORD5,
           float4 nq : TEXCOORD6, float3 view : TEXCOORD7) {
    FSOut o;
    o.color = color;
    o.depth = depth_offset + depth_scale * (-pos.z);
    return o;
}
)";

} // Anonymous namespace

ShaderManager::ShaderManager(Device& device_) : device{device_} {
    profile = Pica::Shader::Profile{};
    profile.is_vulkan = 1;
    profile.has_separable_shaders = 1;
    profile.has_clip_planes = 0;
    profile.has_geometry_shader = 1;
    profile.has_custom_border_color = 1;
    profile.has_fragment_shader_interlock = 0;
    profile.has_fragment_shader_barycentric = 0;
    // Direct3D 11's MIN/MAX blend operations ignore blend factors, just like Vulkan's, so
    // min/max blending must be emulated in the fragment shader when factors are not no-ops.
    profile.has_blend_minmax_factor = 0;
    profile.has_minus_one_to_one_range = 0;
    profile.has_logic_op = 0;
    profile.has_gl_ext_framebuffer_fetch = 0;
    profile.has_gl_arm_framebuffer_fetch = 0;
    profile.has_gl_nv_fragment_shader_interlock = 0;
    profile.has_gl_intel_fragment_shader_ordering = 0;
    profile.has_gl_nv_fragment_shader_barycentric = 0;
    profile.vk_use_spirv_generator = 0;
}

ShaderManager::~ShaderManager() = default;

bool ShaderManager::Initialize() {
    if (initialized) {
        return true;
    }
    ID3D11Device* dev = device.GetDevice();
    if (!dev) {
        return false;
    }

    const std::string vs_glsl = GLSL::GenerateTrivialVertexShader(false, true);
    auto vs_blob = CompileGLSL(vs_glsl, ShaderStage::Vertex, true, "d3d11_trivial_vs");
    if (!vs_blob) {
        LOG_CRITICAL(Render, "Failed to compile Direct3D 11 trivial vertex shader");
        return false;
    }
    if (FAILED(dev->CreateVertexShader(vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(),
                                       nullptr, trivial_vs.GetAddressOf()))) {
        return false;
    }

    const std::array<D3D11_INPUT_ELEMENT_DESC, 8> elements = {{
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 2, DXGI_FORMAT_R32G32_FLOAT, 0, 32, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 3, DXGI_FORMAT_R32G32_FLOAT, 0, 40, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 4, DXGI_FORMAT_R32G32_FLOAT, 0, 48, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 5, DXGI_FORMAT_R32_FLOAT, 0, 56, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 6, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 60, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 7, DXGI_FORMAT_R32G32B32_FLOAT, 0, 76, D3D11_INPUT_PER_VERTEX_DATA, 0},
    }};
    if (FAILED(dev->CreateInputLayout(elements.data(), static_cast<UINT>(elements.size()),
                                      vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(),
                                      input_layout.GetAddressOf()))) {
        LOG_ERROR(Render, "Failed to create Direct3D 11 vertex input layout");
        return false;
    }

    auto fallback_blob = CompileHLSL(kFallbackFS, "main", "ps_5_0", "d3d11_fallback_fs");
    if (fallback_blob) {
        dev->CreatePixelShader(fallback_blob->GetBufferPointer(), fallback_blob->GetBufferSize(),
                               nullptr, fallback_fs.GetAddressOf());
    }

    initialized = true;
    return true;
}

ID3D11PixelShader* ShaderManager::GetFragmentShader(const Pica::RegsInternal& regs,
                                                    const Pica::Shader::UserConfig& user) {
    if (!Initialize()) {
        return nullptr;
    }
    ID3D11Device* dev = device.GetDevice();
    if (!dev) {
        return nullptr;
    }

    FSConfig config{regs};
    const u64 key = Common::HashCombine(Common::ComputeHash64(&config, sizeof(config)), user.raw);
    auto [it, inserted] = fragment_shaders.try_emplace(key);
    if (!inserted && it->second) {
        return it->second.Get();
    }

    const std::string glsl = GLSL::GenerateFragmentShader(config, user, profile);
    if (glsl.empty()) {
        LOG_ERROR(Render, "Direct3D 11 fragment shader generator returned empty source");
        return fallback_fs.Get();
    }
    auto blob = CompileGLSL(glsl, ShaderStage::Fragment, false, "d3d11_fs");
    if (!blob) {
        LOG_ERROR(Render, "Failed to compile Direct3D 11 PICA fragment shader");
        return fallback_fs.Get();
    }
    ComPtr<ID3D11PixelShader> shader;
    if (FAILED(dev->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr,
                                      shader.GetAddressOf()))) {
        return fallback_fs.Get();
    }
    it->second = std::move(shader);
    return it->second.Get();
}

} // namespace D3D11
