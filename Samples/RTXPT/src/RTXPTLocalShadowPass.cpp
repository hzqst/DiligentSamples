// Copyright 2026 Diligent Graphics LLC
// Licensed under the Apache License, Version 2.0.
#include "RTXPTLocalShadowPass.hpp"
#include "AsyncPrefix.hpp"
#include "RTXPTSceneFrame.hpp"
#include "RTXPTShaderSource.hpp"
#include "GraphicsTypesX.hpp"
#include "MapHelper.hpp"
#include "RenderStateCache.h"
#include "ShaderMacroHelper.hpp"

namespace Diligent
{
namespace
{
//Keep in sync with LOCAL_SHADOW_THREADS_PER_DIM in LocalLightShadows.csh.
constexpr Uint32 kThreadGroupSize = 8;

//Keep in sync with LocalShadowConstants in shaders/PathTracer/LocalLightShadows.csh.
struct RTXPTLocalShadowConstants
{
    RTXPTPixelRays PixelRays;
    Uint32         Width;
    Uint32         Height;
    Uint32         InstanceMask;
    Uint32         Padding;
};
static_assert(sizeof(RTXPTLocalShadowConstants) == 80, "RTXPTLocalShadowConstants must match LocalLightShadows.csh");

//The resources of a view, set for every dispatch. The others belong to the scene frame.
constexpr const char* kViewResourceNames[] = {
    "t_LocalShadowDepth", "t_LocalShadowNormal", "t_LocalShadowSlots", "t_LocalShadowLights", "u_LocalShadowVisibility"};

bool SetVariable(IShaderResourceBinding* SRB, const char* Name, IDeviceObject* Object)
{
    IShaderResourceVariable* Variable = SRB->GetVariableByName(SHADER_TYPE_COMPUTE, Name);
    if (Variable == nullptr || Object == nullptr)
        return false;
    Variable->Set(Object);
    return true;
}

bool SetVariableArray(IShaderResourceBinding* SRB, const char* Name, IDeviceObject* const* Objects, Uint32 Count)
{
    IShaderResourceVariable* Variable = SRB->GetVariableByName(SHADER_TYPE_COMPUTE, Name);
    if (Variable == nullptr || Objects == nullptr)
        return false;
    Variable->SetArray(Objects, 0, Count);
    return true;
}

IDeviceObject* GetBufferSRV(IBuffer* Buffer)
{
    return Buffer != nullptr ? Buffer->GetDefaultView(BUFFER_VIEW_SHADER_RESOURCE) : nullptr;
}
} // namespace

void RTXPTLocalShadowPass::Reset()
{
    *this = RTXPTLocalShadowPass{};
}

bool RTXPTLocalShadowPass::PreparePipeline(IRenderDevice* Device, IRenderStateCache* Cache, const RTXPTSceneFrame& Frame)
{
    if (m_PSO && m_TextureCount == Frame.MaterialTextureCount && m_SamplerCount == Frame.MaterialSamplerCount)
        return true;

    Reset();

    BufferDesc ConstantsDesc;
    ConstantsDesc.Name                 = "RTXPT local shadow constants";
    ConstantsDesc.Size                 = sizeof(RTXPTLocalShadowConstants);
    ConstantsDesc.BindFlags            = BIND_UNIFORM_BUFFER;
    ConstantsDesc.Usage                = USAGE_DYNAMIC;
    ConstantsDesc.CPUAccessFlags       = CPU_ACCESS_WRITE;
    ConstantsDesc.ImmediateContextMask = kRTXPTImmediateContextMask;
    Device->CreateBuffer(ConstantsDesc, nullptr, &m_Constants);

    RefCntAutoPtr<IShaderSourceInputStreamFactory> Source;
    CreateRTXPTShaderSourceFactory(Device->GetEngineFactory(), "shaders;shaders/PathTracer", &Source);
    if (!m_Constants || !Source)
        return false;

    ShaderMacroHelper Macros;
    Macros.Add("MATERIAL_TEXTURE_COUNT", static_cast<int>(Frame.MaterialTextureCount));
    Macros.Add("MATERIAL_SAMPLER_COUNT", static_cast<int>(Frame.MaterialSamplerCount));

    ShaderCreateInfo ShaderCI;
    ShaderCI.Desc.Name                       = "RTXPT local light shadows";
    ShaderCI.Desc.ShaderType                 = SHADER_TYPE_COMPUTE;
    ShaderCI.Desc.UseCombinedTextureSamplers = false;
    ShaderCI.SourceLanguage                  = SHADER_SOURCE_LANGUAGE_HLSL;
    ShaderCI.ShaderCompiler                  = SHADER_COMPILER_DXC;
    ShaderCI.CompileFlags                    = SHADER_COMPILE_FLAG_PACK_MATRIX_ROW_MAJOR;
    ShaderCI.ShaderOptimizationLevel         = SHADER_OPTIMIZATION_LEVEL_3;
    ShaderCI.HLSLVersion                     = {6, 5};
    ShaderCI.FilePath                        = "PathTracer/LocalLightShadows.csh";
    ShaderCI.EntryPoint                      = "main";
    ShaderCI.pShaderSourceStreamFactory      = Source;
    ShaderCI.Macros                          = Macros;

    RefCntAutoPtr<IShader> CS;
    Cache->CreateShader(ShaderCI, &CS);
    if (!CS)
        return false;

    PipelineResourceLayoutDescX ResourceLayout;
    ResourceLayout.DefaultVariableType = SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE;
    for (const char* Name : kViewResourceNames)
        ResourceLayout.AddVariable(SHADER_TYPE_COMPUTE, Name, SHADER_RESOURCE_VARIABLE_TYPE_DYNAMIC);

    ComputePipelineStateCreateInfo PSOCreateInfo;
    PSOCreateInfo.PSODesc.Name                 = "RTXPT local light shadows PSO";
    PSOCreateInfo.PSODesc.PipelineType         = PIPELINE_TYPE_COMPUTE;
    PSOCreateInfo.PSODesc.ImmediateContextMask = kRTXPTImmediateContextMask;
    PSOCreateInfo.PSODesc.ResourceLayout       = ResourceLayout;
    PSOCreateInfo.pCS                          = CS;
    Cache->CreateComputePipelineState(PSOCreateInfo, &m_PSO);

    m_TextureCount = Frame.MaterialTextureCount;
    m_SamplerCount = Frame.MaterialSamplerCount;
    return m_PSO != nullptr;
}

bool RTXPTLocalShadowPass::BindScene(const RTXPTSceneFrame& Frame)
{
    if (m_SRB && m_BoundBindingRevision == Frame.BindingRevision)
        return true;

    m_SRB.Release();
    m_PSO->CreateShaderResourceBinding(&m_SRB, true);
    if (!m_SRB || Frame.pIndexBuffer == nullptr)
        return false;

    //Index buffers have no default typed view; HLSL declares Buffer<uint>.
    BufferViewDesc IndexViewDesc;
    IndexViewDesc.Name                 = "RTXPT local shadow index buffer SRV";
    IndexViewDesc.ViewType             = BUFFER_VIEW_SHADER_RESOURCE;
    IndexViewDesc.Format.ValueType     = VT_UINT32;
    IndexViewDesc.Format.NumComponents = 1;
    RefCntAutoPtr<IBufferView> IndexView;
    Frame.pIndexBuffer->CreateView(IndexViewDesc, &IndexView);

    const bool Bound =
        SetVariable(m_SRB, "g_LocalShadow", m_Constants) &&
        SetVariable(m_SRB, "t_SceneBVH", Frame.pTLAS) &&
        SetVariable(m_SRB, "t_SubInstanceData", GetBufferSRV(Frame.pSubInstanceBuffer)) &&
        SetVariable(m_SRB, "t_PTMaterialData", GetBufferSRV(Frame.pMaterialBuffer)) &&
        SetVariable(m_SRB, "t_VertexBuffer", GetBufferSRV(Frame.pVertexBuffer)) &&
        SetVariable(m_SRB, "t_SkinnedVertexBuffer", GetBufferSRV(Frame.pSkinnedVertexBuffer)) &&
        SetVariable(m_SRB, "t_IndexBuffer", IndexView) &&
        SetVariableArray(m_SRB, "t_BindlessTextures", Frame.ppMaterialTextures, Frame.MaterialTextureCount) &&
        SetVariableArray(m_SRB, "s_MaterialSamplers", Frame.ppMaterialSamplers, Frame.MaterialSamplerCount);
    if (!Bound)
    {
        m_SRB.Release();
        return false;
    }

    m_BoundBindingRevision = Frame.BindingRevision;
    return true;
}

bool RTXPTLocalShadowPass::BindView(const RTXPTLocalShadowAttribs& Attribs)
{
    return SetVariable(m_SRB, "t_LocalShadowDepth", Attribs.pDepthSRV) &&
        SetVariable(m_SRB, "t_LocalShadowNormal", Attribs.pNormalSRV) &&
        SetVariable(m_SRB, "t_LocalShadowSlots", Attribs.pSlotsSRV) &&
        SetVariable(m_SRB, "t_LocalShadowLights", GetBufferSRV(Attribs.pLightBuffer)) &&
        SetVariable(m_SRB, "u_LocalShadowVisibility", Attribs.pVisibilityUAV);
}

RTXPTErrorCode RTXPTLocalShadowPass::Trace(IRenderDevice* Device, IDeviceContext* Context, IRenderStateCache* Cache, const RTXPTSceneFrame& Frame, const RTXPTLocalShadowAttribs& Attribs)
{
    if (Device == nullptr || Context == nullptr || Cache == nullptr || Attribs.Width == 0 || Attribs.Height == 0)
        return RTXPTErrorCode::InvalidArgument;
    if (!IsRTXPTEffectsSupported(Device))
        return RTXPTErrorCode::DeviceFeaturesMissing;
    if (Frame.pTLAS == nullptr)
        return RTXPTErrorCode::FrameNotPrepared;
    if (!PreparePipeline(Device, Cache, Frame))
    {
        Reset();
        return RTXPTErrorCode::LocalShadowSetupFailed;
    }
    if (!BindScene(Frame) || !BindView(Attribs))
        return RTXPTErrorCode::LocalShadowBindingsFailed;

    {
        MapHelper<RTXPTLocalShadowConstants> Constants{Context, m_Constants, MAP_WRITE, MAP_FLAG_DISCARD};
        if (!Constants)
            return RTXPTErrorCode::ConstantsUpdateFailed;
        *Constants = {Attribs.PixelRays, Attribs.Width, Attribs.Height, Attribs.InstanceMask, 0};
    }

    Context->SetPipelineState(m_PSO);
    Context->CommitShaderResources(m_SRB, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    Context->DispatchCompute(DispatchComputeAttribs{(Attribs.Width + kThreadGroupSize - 1) / kThreadGroupSize,
                                                    (Attribs.Height + kThreadGroupSize - 1) / kThreadGroupSize, 1});
    return RTXPTErrorCode::Ok;
}
} // namespace Diligent
