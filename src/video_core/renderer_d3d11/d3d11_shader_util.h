// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <d3d11.h>
#include <wrl/client.h>

#include <string>
#include <string_view>

namespace D3D11 {

using Microsoft::WRL::ComPtr;

enum class ShaderStage {
    Vertex,
    Geometry,
    Fragment,
};

/// Initializes the bundled GLSL / SPIR-V / HLSL shader pipeline.
bool InitializeShaderCompiler();

/// Translates GLSL (Vulkan dialect) to HLSL SM5.0 bytecode with D3DCompile.
ComPtr<ID3DBlob> CompileGLSL(std::string_view code, ShaderStage stage, bool flip_vertex_y = false,
                             std::string_view debug_name = {});

/// Compiles hand written HLSL with D3DCompile.
ComPtr<ID3DBlob> CompileHLSL(std::string_view code, const char* entry, const char* target,
                             std::string_view debug_name = {});

} // namespace D3D11
