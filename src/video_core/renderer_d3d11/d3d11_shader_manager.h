// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <d3d11.h>
#include <wrl/client.h>

#include <memory>
#include <unordered_map>

#include "video_core/shader/generator/profile.h"

namespace Pica {
struct RegsInternal;
namespace Shader {
union UserConfig;
}
} // namespace Pica

namespace D3D11 {

using Microsoft::WRL::ComPtr;

class Device;

class ShaderManager {
public:
    explicit ShaderManager(Device& device);
    ~ShaderManager();

    bool Initialize();

    ID3D11VertexShader* GetTrivialVertexShader() const noexcept {
        return trivial_vs.Get();
    }
    ID3D11InputLayout* GetInputLayout() const noexcept {
        return input_layout.Get();
    }

    ID3D11PixelShader* GetFragmentShader(const Pica::RegsInternal& regs,
                                         const Pica::Shader::UserConfig& user);

    const Pica::Shader::Profile& GetProfile() const noexcept {
        return profile;
    }

private:
    Device& device;
    Pica::Shader::Profile profile{};
    ComPtr<ID3D11VertexShader> trivial_vs;
    ComPtr<ID3D11InputLayout> input_layout;
    std::unordered_map<u64, ComPtr<ID3D11PixelShader>> fragment_shaders;
    ComPtr<ID3D11PixelShader> fallback_fs;
    bool initialized{};
};

} // namespace D3D11
