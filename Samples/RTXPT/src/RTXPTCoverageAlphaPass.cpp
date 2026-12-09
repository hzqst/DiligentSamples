// Copyright 2026 Diligent Graphics LLC
// Licensed under the Apache License, Version 2.0.
#include "RTXPTCoverageAlphaPass.hpp"
#include "GraphicsTypesX.hpp"
#include "RenderStateCache.h"
#include "RTXPTShaderSource.hpp"
#include <utility>

namespace Diligent
{
void RTXPTCoverageAlphaPass::Reset()
{
    m_PSO.Release();
    m_SRB.Release();
    m_Format = TEX_FORMAT_UNKNOWN;
}

bool RTXPTCoverageAlphaPass::Initialize(IRenderDevice* Device, IRenderStateCache* Cache, TEXTURE_FORMAT Format)
{
    Reset();
    if (!Device || !Cache || Format == TEX_FORMAT_UNKNOWN)
        return false;

    RefCntAutoPtr<IShaderSourceInputStreamFactory> ShaderSource;
    CreateRTXPTShaderSourceFactory(Device->GetEngineFactory(), "shaders;shaders\\PostProcessing", &ShaderSource);

    ShaderCreateInfo ShaderCI;
    ShaderCI.SourceLanguage             = SHADER_SOURCE_LANGUAGE_HLSL;
    ShaderCI.ShaderCompiler             = SHADER_COMPILER_DXC;
    ShaderCI.CompileFlags               = SHADER_COMPILE_FLAG_PACK_MATRIX_ROW_MAJOR;
    ShaderCI.ShaderOptimizationLevel    = SHADER_OPTIMIZATION_LEVEL_3;
    ShaderCI.pShaderSourceStreamFactory = ShaderSource;
    ShaderCI.EntryPoint                 = "main";

    RefCntAutoPtr<IShader> VS;
    ShaderCI.Desc.ShaderType = SHADER_TYPE_VERTEX;
    ShaderCI.Desc.Name       = "RTXPT coverage alpha VS";
    ShaderCI.FilePath        = "PostProcessing/RTXPTFullscreen.vsh";
    Cache->CreateShader(ShaderCI, &VS);

    RefCntAutoPtr<IShader> PS;
    ShaderCI.Desc.ShaderType = SHADER_TYPE_PIXEL;
    ShaderCI.Desc.Name       = "RTXPT coverage alpha PS";
    ShaderCI.FilePath        = "PostProcessing/RTXPTCoverageAlpha.psh";
    Cache->CreateShader(ShaderCI, &PS);
    if (!VS || !PS)
        return false;

    SamplerDesc LinearClamp;
    LinearClamp.MinFilter = FILTER_TYPE_LINEAR;
    LinearClamp.MagFilter = FILTER_TYPE_LINEAR;
    LinearClamp.MipFilter = FILTER_TYPE_LINEAR;
    LinearClamp.AddressU  = TEXTURE_ADDRESS_CLAMP;
    LinearClamp.AddressV  = TEXTURE_ADDRESS_CLAMP;
    LinearClamp.AddressW  = TEXTURE_ADDRESS_CLAMP;

    PipelineResourceLayoutDescX ResourceLayout;
    ResourceLayout.DefaultVariableType = SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE;
    ResourceLayout
        .AddVariable(SHADER_TYPE_PIXEL, "t_Coverage", SHADER_RESOURCE_VARIABLE_TYPE_DYNAMIC)
        .AddImmutableSampler(SHADER_TYPE_PIXEL, "s_LinearSampler", LinearClamp);

    GraphicsPipelineStateCreateInfo PSOCreateInfo;
    PSOCreateInfo.PSODesc.Name                                  = "RTXPT coverage alpha PSO";
    PSOCreateInfo.PSODesc.PipelineType                          = PIPELINE_TYPE_GRAPHICS;
    PSOCreateInfo.PSODesc.ResourceLayout                        = ResourceLayout;
    PSOCreateInfo.GraphicsPipeline.NumRenderTargets             = 1;
    PSOCreateInfo.GraphicsPipeline.RTVFormats[0]                = Format;
    PSOCreateInfo.GraphicsPipeline.PrimitiveTopology            = PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    PSOCreateInfo.GraphicsPipeline.RasterizerDesc.CullMode      = CULL_MODE_NONE;
    PSOCreateInfo.GraphicsPipeline.DepthStencilDesc.DepthEnable = False;
    PSOCreateInfo.pVS                                           = VS;
    PSOCreateInfo.pPS                                           = PS;

    //Only the alpha is written: the upscaled color stays as it is.
    PSOCreateInfo.GraphicsPipeline.BlendDesc.RenderTargets[0].RenderTargetWriteMask = COLOR_MASK_ALPHA;

    RefCntAutoPtr<IPipelineState> PSO;
    Cache->CreateGraphicsPipelineState(PSOCreateInfo, &PSO);
    if (!PSO)
        return false;

    RefCntAutoPtr<IShaderResourceBinding> SRB;
    PSO->CreateShaderResourceBinding(&SRB, true);
    if (!SRB)
        return false;

    m_PSO    = std::move(PSO);
    m_SRB    = std::move(SRB);
    m_Format = Format;
    return true;
}

bool RTXPTCoverageAlphaPass::Apply(IDeviceContext* Context, ITextureView* CoverageSRV, ITextureView* OutputRTV)
{
    if (!IsReady() || !Context || !CoverageSRV || !OutputRTV || OutputRTV->GetDesc().Format != m_Format)
        return false;

    auto* const Coverage = m_SRB->GetVariableByName(SHADER_TYPE_PIXEL, "t_Coverage");
    if (!Coverage)
        return false;

    Coverage->Set(CoverageSRV);

    const auto& OutputDesc = OutputRTV->GetTexture()->GetDesc();
    Context->SetRenderTargets(1, &OutputRTV, nullptr, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    Context->SetViewports(1, nullptr, OutputDesc.Width, OutputDesc.Height);
    Context->SetPipelineState(m_PSO);
    Context->CommitShaderResources(m_SRB, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    Context->Draw(DrawAttribs{3, DRAW_FLAG_VERIFY_ALL});
    //The passes after it read OutputRTV's texture, which Vulkan would otherwise unbind with a warning.
    Context->SetRenderTargets(0, nullptr, nullptr, RESOURCE_STATE_TRANSITION_MODE_NONE);
    return true;
}
} // namespace Diligent
