// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#pragma once

#include <d3d11.h>

#include "common/assert.h"
#include "common/logging/log.h"
#include "common/vector_math.h"
#include "video_core/pica/regs_framebuffer.h"
#include "video_core/pica/regs_rasterizer.h"

namespace PicaToD3D11 {

inline D3D11_BLEND_OP BlendEquation(Pica::FramebufferRegs::BlendEquation equation) {
    switch (equation) {
    case Pica::FramebufferRegs::BlendEquation::Add:
        return D3D11_BLEND_OP_ADD;
    case Pica::FramebufferRegs::BlendEquation::Subtract:
        return D3D11_BLEND_OP_SUBTRACT;
    case Pica::FramebufferRegs::BlendEquation::ReverseSubtract:
        return D3D11_BLEND_OP_REV_SUBTRACT;
    case Pica::FramebufferRegs::BlendEquation::Min:
        return D3D11_BLEND_OP_MIN;
    case Pica::FramebufferRegs::BlendEquation::Max:
        return D3D11_BLEND_OP_MAX;
    }
    return D3D11_BLEND_OP_ADD;
}

inline D3D11_BLEND BlendFunc(Pica::FramebufferRegs::BlendFactor factor) {
    switch (factor) {
    case Pica::FramebufferRegs::BlendFactor::Zero:
        return D3D11_BLEND_ZERO;
    case Pica::FramebufferRegs::BlendFactor::One:
        return D3D11_BLEND_ONE;
    case Pica::FramebufferRegs::BlendFactor::SourceColor:
        return D3D11_BLEND_SRC_COLOR;
    case Pica::FramebufferRegs::BlendFactor::OneMinusSourceColor:
        return D3D11_BLEND_INV_SRC_COLOR;
    case Pica::FramebufferRegs::BlendFactor::DestColor:
        return D3D11_BLEND_DEST_COLOR;
    case Pica::FramebufferRegs::BlendFactor::OneMinusDestColor:
        return D3D11_BLEND_INV_DEST_COLOR;
    case Pica::FramebufferRegs::BlendFactor::SourceAlpha:
        return D3D11_BLEND_SRC_ALPHA;
    case Pica::FramebufferRegs::BlendFactor::OneMinusSourceAlpha:
        return D3D11_BLEND_INV_SRC_ALPHA;
    case Pica::FramebufferRegs::BlendFactor::DestAlpha:
        return D3D11_BLEND_DEST_ALPHA;
    case Pica::FramebufferRegs::BlendFactor::OneMinusDestAlpha:
        return D3D11_BLEND_INV_DEST_ALPHA;
    case Pica::FramebufferRegs::BlendFactor::ConstantColor:
        return D3D11_BLEND_BLEND_FACTOR;
    case Pica::FramebufferRegs::BlendFactor::OneMinusConstantColor:
        return D3D11_BLEND_INV_BLEND_FACTOR;
    case Pica::FramebufferRegs::BlendFactor::ConstantAlpha:
        return D3D11_BLEND_BLEND_FACTOR;
    case Pica::FramebufferRegs::BlendFactor::OneMinusConstantAlpha:
        return D3D11_BLEND_INV_BLEND_FACTOR;
    case Pica::FramebufferRegs::BlendFactor::SourceAlphaSaturate:
        return D3D11_BLEND_SRC_ALPHA_SAT;
    }
    return D3D11_BLEND_ONE;
}

inline D3D11_COMPARISON_FUNC CompareFunc(Pica::FramebufferRegs::CompareFunc func) {
    switch (func) {
    case Pica::FramebufferRegs::CompareFunc::Never:
        return D3D11_COMPARISON_NEVER;
    case Pica::FramebufferRegs::CompareFunc::Always:
        return D3D11_COMPARISON_ALWAYS;
    case Pica::FramebufferRegs::CompareFunc::Equal:
        return D3D11_COMPARISON_EQUAL;
    case Pica::FramebufferRegs::CompareFunc::NotEqual:
        return D3D11_COMPARISON_NOT_EQUAL;
    case Pica::FramebufferRegs::CompareFunc::LessThan:
        return D3D11_COMPARISON_LESS;
    case Pica::FramebufferRegs::CompareFunc::LessThanOrEqual:
        return D3D11_COMPARISON_LESS_EQUAL;
    case Pica::FramebufferRegs::CompareFunc::GreaterThan:
        return D3D11_COMPARISON_GREATER;
    case Pica::FramebufferRegs::CompareFunc::GreaterThanOrEqual:
        return D3D11_COMPARISON_GREATER_EQUAL;
    }
    return D3D11_COMPARISON_ALWAYS;
}

inline D3D11_STENCIL_OP StencilOp(Pica::FramebufferRegs::StencilAction action) {
    switch (action) {
    case Pica::FramebufferRegs::StencilAction::Keep:
        return D3D11_STENCIL_OP_KEEP;
    case Pica::FramebufferRegs::StencilAction::Zero:
        return D3D11_STENCIL_OP_ZERO;
    case Pica::FramebufferRegs::StencilAction::Replace:
        return D3D11_STENCIL_OP_REPLACE;
    case Pica::FramebufferRegs::StencilAction::Increment:
        return D3D11_STENCIL_OP_INCR_SAT;
    case Pica::FramebufferRegs::StencilAction::Decrement:
        return D3D11_STENCIL_OP_DECR_SAT;
    case Pica::FramebufferRegs::StencilAction::Invert:
        return D3D11_STENCIL_OP_INVERT;
    case Pica::FramebufferRegs::StencilAction::IncrementWrap:
        return D3D11_STENCIL_OP_INCR;
    case Pica::FramebufferRegs::StencilAction::DecrementWrap:
        return D3D11_STENCIL_OP_DECR;
    }
    return D3D11_STENCIL_OP_KEEP;
}

inline D3D11_CULL_MODE CullMode(Pica::RasterizerRegs::CullMode mode, bool flip_viewport) {
    switch (mode) {
    case Pica::RasterizerRegs::CullMode::KeepAll:
    case Pica::RasterizerRegs::CullMode::KeepAll2:
        return D3D11_CULL_NONE;
    case Pica::RasterizerRegs::CullMode::KeepClockWise:
    case Pica::RasterizerRegs::CullMode::KeepCounterClockWise:
        return flip_viewport ? D3D11_CULL_FRONT : D3D11_CULL_BACK;
    }
    return D3D11_CULL_NONE;
}

inline bool FrontCounterClockwise(Pica::RasterizerRegs::CullMode mode) {
    // The Direct3D 11 vertex shaders flip Y to match the Vulkan/Direct3D texture layout, which
    // reverses the winding order relative to PICA/OpenGL. The front face must therefore match
    // the Vulkan convention rather than the OpenGL convention.
    return mode != Pica::RasterizerRegs::CullMode::KeepCounterClockWise;
}

inline D3D11_PRIMITIVE_TOPOLOGY PrimitiveTopology(
    Pica::PipelineRegs::TriangleTopology topology) {
    switch (topology) {
    case Pica::PipelineRegs::TriangleTopology::Strip:
        return D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP;
    case Pica::PipelineRegs::TriangleTopology::Fan:
    case Pica::PipelineRegs::TriangleTopology::List:
    case Pica::PipelineRegs::TriangleTopology::Shader:
    default:
        return D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    }
}

inline Common::Vec4f ColorRGBA8(u32 color) {
    return Common::Vec4u{color >> 0 & 0xFF, color >> 8 & 0xFF, color >> 16 & 0xFF,
                         color >> 24 & 0xFF} /
           255.0f;
}

} // namespace PicaToD3D11
