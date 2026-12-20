// Copyright 2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include <d3dcompiler.h>

#include <SPIRV/GlslangToSpv.h>
#include <glslang/Include/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>
#include <spirv_cross/spirv_hlsl.hpp>

#include <cstdlib>
#include <memory>
#include <mutex>
#include <vector>

#include "common/logging/log.h"
#include "video_core/renderer_d3d11/d3d11_shader_util.h"

namespace D3D11 {

namespace {

const TBuiltInResource kDefaultResources = {
    .maxLights = 32,
    .maxClipPlanes = 6,
    .maxTextureUnits = 32,
    .maxTextureCoords = 32,
    .maxVertexAttribs = 64,
    .maxVertexUniformComponents = 4096,
    .maxVaryingFloats = 64,
    .maxVertexTextureImageUnits = 32,
    .maxCombinedTextureImageUnits = 80,
    .maxTextureImageUnits = 32,
    .maxFragmentUniformComponents = 4096,
    .maxDrawBuffers = 32,
    .maxVertexUniformVectors = 128,
    .maxVaryingVectors = 8,
    .maxFragmentUniformVectors = 256,
    .maxVertexOutputVectors = 32,
    .maxFragmentInputVectors = 32,
    .minProgramTexelOffset = -8,
    .maxProgramTexelOffset = 7,
    .maxClipDistances = 8,
    .maxComputeWorkGroupCountX = 65535,
    .maxComputeWorkGroupCountY = 65535,
    .maxComputeWorkGroupCountZ = 65535,
    .maxComputeWorkGroupSizeX = 1024,
    .maxComputeWorkGroupSizeY = 1024,
    .maxComputeWorkGroupSizeZ = 64,
    .maxComputeUniformComponents = 1024,
    .maxComputeTextureImageUnits = 16,
    .maxComputeImageUniforms = 8,
    .maxComputeAtomicCounters = 8,
    .maxComputeAtomicCounterBuffers = 1,
    .maxVaryingComponents = 64,
    .maxVertexOutputComponents = 128,
    .maxGeometryInputComponents = 128,
    .maxGeometryOutputComponents = 128,
    .maxFragmentInputComponents = 128,
    .maxImageUnits = 8,
    .maxCombinedImageUnitsAndFragmentOutputs = 8,
    .maxCombinedShaderOutputResources = 8,
    .maxImageSamples = 8,
    .maxVertexImageUniforms = 8,
    .maxTessControlImageUniforms = 8,
    .maxTessEvaluationImageUniforms = 8,
    .maxGeometryImageUniforms = 8,
    .maxFragmentImageUniforms = 8,
    .maxCombinedImageUniforms = 8,
    .maxGeometryTextureImageUnits = 16,
    .maxGeometryOutputVertices = 256,
    .maxGeometryTotalOutputComponents = 1024,
    .maxGeometryUniformComponents = 1024,
    .maxGeometryVaryingComponents = 64,
    .maxTessControlInputComponents = 128,
    .maxTessControlOutputComponents = 128,
    .maxTessControlTextureImageUnits = 16,
    .maxTessControlUniformComponents = 1024,
    .maxTessControlTotalOutputComponents = 4096,
    .maxTessEvaluationInputComponents = 128,
    .maxTessEvaluationOutputComponents = 128,
    .maxTessEvaluationTextureImageUnits = 16,
    .maxTessEvaluationUniformComponents = 1024,
    .maxTessPatchComponents = 120,
    .maxPatchVertices = 32,
    .maxTessGenLevel = 64,
    .maxViewports = 16,
    .maxVertexAtomicCounters = 8,
    .maxTessControlAtomicCounters = 8,
    .maxTessEvaluationAtomicCounters = 8,
    .maxGeometryAtomicCounters = 8,
    .maxFragmentAtomicCounters = 8,
    .maxCombinedAtomicCounters = 8,
    .maxAtomicCounterBindings = 1,
    .maxVertexAtomicCounterBuffers = 1,
    .maxTessControlAtomicCounterBuffers = 1,
    .maxTessEvaluationAtomicCounterBuffers = 1,
    .maxGeometryAtomicCounterBuffers = 1,
    .maxFragmentAtomicCounterBuffers = 1,
    .maxCombinedAtomicCounterBuffers = 1,
    .maxAtomicCounterBufferSize = 16384,
    .maxTransformFeedbackBuffers = 4,
    .maxTransformFeedbackInterleavedComponents = 64,
    .maxCullDistances = 8,
    .maxCombinedClipAndCullDistances = 8,
    .maxSamples = 8,
    .maxMeshOutputVerticesNV = 256,
    .maxMeshOutputPrimitivesNV = 512,
    .maxMeshWorkGroupSizeX_NV = 32,
    .maxMeshWorkGroupSizeY_NV = 1,
    .maxMeshWorkGroupSizeZ_NV = 1,
    .maxTaskWorkGroupSizeX_NV = 32,
    .maxTaskWorkGroupSizeY_NV = 1,
    .maxTaskWorkGroupSizeZ_NV = 1,
    .maxMeshViewCountNV = 4,
    .maxDualSourceDrawBuffersEXT = 1,
    .limits =
        TLimits{
            .nonInductiveForLoops = 1,
            .whileLoops = 1,
            .doWhileLoops = 1,
            .generalUniformIndexing = 1,
            .generalAttributeMatrixVectorIndexing = 1,
            .generalVaryingIndexing = 1,
            .generalSamplerIndexing = 1,
            .generalVariableIndexing = 1,
            .generalConstantMatrixVectorIndexing = 1,
        },
};

bool InitializeCompilerInternal() {
    static std::once_flag init_flag;
    static bool initialized = false;
    std::call_once(init_flag, []() {
        if (glslang::InitializeProcess()) {
            std::atexit([]() { glslang::FinalizeProcess(); });
            initialized = true;
        }
    });
    return initialized;
}

EShLanguage ToGlslangStage(ShaderStage stage) {
    switch (stage) {
    case ShaderStage::Vertex:
        return EShLangVertex;
    case ShaderStage::Geometry:
        return EShLangGeometry;
    case ShaderStage::Fragment:
        return EShLangFragment;
    }
    return EShLangVertex;
}

} // Anonymous namespace

bool InitializeShaderCompiler() {
    return InitializeCompilerInternal();
}

ComPtr<ID3DBlob> CompileHLSL(std::string_view code, const char* entry, const char* target,
                             std::string_view debug_name) {
    ComPtr<ID3DBlob> bytecode;
    ComPtr<ID3DBlob> errors;
    const UINT flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3;
    const HRESULT hr = D3DCompile(code.data(), code.size(), debug_name.empty() ? nullptr : nullptr,
                                  nullptr, nullptr, entry, target, flags, 0,
                                  bytecode.GetAddressOf(), errors.GetAddressOf());
    if (FAILED(hr)) {
        LOG_ERROR(Render, "Direct3D 11 HLSL compilation failed for {} ({}):\n{}",
                  debug_name.empty() ? "shader" : std::string(debug_name), target,
                  errors ? std::string_view(static_cast<const char*>(errors->GetBufferPointer()),
                                            errors->GetBufferSize())
                         : std::string_view("no compiler log"));
        bytecode.Reset();
    }
    return bytecode;
}

ComPtr<ID3DBlob> CompileGLSL(std::string_view code, ShaderStage stage, bool flip_vertex_y,
                             std::string_view debug_name) {
    if (!InitializeCompilerInternal()) {
        return {};
    }

    const EShLanguage lang = ToGlslangStage(stage);
    const EShMessages messages =
        static_cast<EShMessages>(EShMsgDefault | EShMsgSpvRules | EShMsgVulkanRules);

    // glslang defines VULKAN itself for Vulkan GLSL (EShMsgVulkanRules). Defining it again
    // here makes every parse fail with "Macro redefined".
    const std::string_view preamble = "#version 450\n";
    std::string full_source;
    full_source.reserve(preamble.size() + code.size());
    full_source.append(preamble);
    full_source.append(code);

    const char* source_ptr = full_source.data();
    int source_length = static_cast<int>(full_source.size());
    auto shader = std::make_unique<glslang::TShader>(lang);
    shader->setEnvTarget(glslang::EShTargetSpv,
                         glslang::EShTargetLanguageVersion::EShTargetSpv_1_3);
    shader->setStringsWithLengths(&source_ptr, &source_length, 1);

    glslang::TShader::ForbidIncluder includer;
    if (!shader->parse(&kDefaultResources, 450, ECoreProfile, false, true, messages, includer)) {
        LOG_ERROR(Render, "Direct3D 11 GLSL parse failed for {}:\n{}\n{}",
                  debug_name.empty() ? "shader" : std::string(debug_name), shader->getInfoLog(),
                  shader->getInfoDebugLog());
        return {};
    }

    auto program = std::make_unique<glslang::TProgram>();
    program->addShader(shader.get());
    if (!program->link(messages)) {
        LOG_ERROR(Render, "Direct3D 11 GLSL link failed for {}:\n{}\n{}",
                  debug_name.empty() ? "shader" : std::string(debug_name), program->getInfoLog(),
                  program->getInfoDebugLog());
        return {};
    }

    glslang::TIntermediate* intermediate = program->getIntermediate(lang);
    if (!intermediate) {
        return {};
    }

    std::vector<u32> spirv;
    spv::SpvBuildLogger logger;
    glslang::SpvOptions options{};
    options.disableOptimizer = true;
    options.validate = false;
    glslang::GlslangToSpv(*intermediate, spirv, &logger, &options);
    if (spirv.empty()) {
        LOG_ERROR(Render, "Direct3D 11 SPIR-V generation failed for {}: {}",
                  debug_name.empty() ? "shader" : std::string(debug_name),
                  logger.getAllMessages());
        return {};
    }

    std::string hlsl;
    try {
        spirv_cross::CompilerHLSL compiler(spirv);
        auto common_options = compiler.get_common_options();
        common_options.vertex.flip_vert_y = flip_vertex_y && stage == ShaderStage::Vertex;
        compiler.set_common_options(common_options);
        auto hlsl_options = compiler.get_hlsl_options();
        hlsl_options.shader_model = 50;
        compiler.set_hlsl_options(hlsl_options);

        // SM5.0 has no register spaces, so assign fixed registers that leave room for the
        // ShadowCube's six-element tex0 array and do not collide with the LUT buffers.
        const auto add_binding = [&compiler](spv::ExecutionModel stage, unsigned set,
                                             unsigned binding, int cbv, int srv, int sampler,
                                             int uav) {
            spirv_cross::HLSLResourceBinding resource{};
            resource.stage = stage;
            resource.desc_set = set;
            resource.binding = binding;
            if (cbv >= 0) {
                resource.cbv.register_binding = static_cast<unsigned>(cbv);
            }
            if (srv >= 0) {
                resource.srv.register_binding = static_cast<unsigned>(srv);
            }
            if (sampler >= 0) {
                resource.sampler.register_binding = static_cast<unsigned>(sampler);
            }
            if (uav >= 0) {
                resource.uav.register_binding = static_cast<unsigned>(uav);
            }
            compiler.add_hlsl_resource_binding(resource);
        };
        add_binding(spv::ExecutionModelVertex, 0, 0, 0, -1, -1, -1);
        add_binding(spv::ExecutionModelVertex, 0, 1, 1, -1, -1, -1);
        add_binding(spv::ExecutionModelFragment, 0, 2, 2, -1, -1, -1);
        add_binding(spv::ExecutionModelFragment, 0, 3, -1, 8, -1, -1);
        add_binding(spv::ExecutionModelFragment, 0, 4, -1, 9, -1, -1);
        add_binding(spv::ExecutionModelFragment, 0, 5, -1, 10, -1, -1);
        add_binding(spv::ExecutionModelFragment, 1, 0, -1, 0, 0, -1);
        add_binding(spv::ExecutionModelFragment, 1, 1, -1, 6, 6, -1);
        add_binding(spv::ExecutionModelFragment, 1, 2, -1, 7, 7, -1);
        add_binding(spv::ExecutionModelFragment, 1, 3, -1, 11, 11, -1);
        add_binding(spv::ExecutionModelFragment, 2, 0, -1, -1, -1, 0);
        add_binding(spv::ExecutionModelFragment, 2, 1, -1, 12, 12, -1);

        hlsl = compiler.compile();
    } catch (const std::exception& e) {
        LOG_ERROR(Render, "Direct3D 11 SPIR-V to HLSL translation failed for {}: {}",
                  debug_name.empty() ? "shader" : std::string(debug_name), e.what());
        return {};
    }

    const char* target = "ps_5_0";
    switch (stage) {
    case ShaderStage::Vertex:
        target = "vs_5_0";
        break;
    case ShaderStage::Geometry:
        target = "gs_5_0";
        break;
    case ShaderStage::Fragment:
        target = "ps_5_0";
        break;
    }

    return CompileHLSL(hlsl, "main", target, debug_name);
}

} // namespace D3D11
