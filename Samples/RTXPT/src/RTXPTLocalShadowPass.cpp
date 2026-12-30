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
//Keep in sync with LOCAL_SHADOW_THREADS_PER_DIM in LocalShadowCommon.hlsli.
constexpr Uint32 kThreadGroupSize = 8;

//Keep in sync with LocalShadowConstants in shaders/PathTracer/LocalShadowCommon.hlsli.
struct RTXPTLocalShadowConstants
{
    RTXPTPixelRays PixelRays;
    Uint32         Width;
    Uint32         Height;
    Uint32         InstanceMask;
    Uint32         OcclusionFrame;
    float          OcclusionRadius;
    float          ReflectionMaxRoughness;
    Uint32         FirstPersonInstanceMask;
    Uint32         Padding;
    float4         ToSun;
};
static_assert(sizeof(RTXPTLocalShadowConstants) == 112, "RTXPTLocalShadowConstants must match LocalShadowCommon.hlsli");

//The surfaces of a view, set for every dispatch, as are the resources of ShaderInfo::ViewResourceNames. The others belong to the
//scene frame.
constexpr const char* kSurfaceResourceNames[] = {"t_LocalShadowDepth", "t_LocalShadowNormal"};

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

bool RTXPTLocalShadowPass::PreparePipeline(IRenderDevice* Device, IRenderStateCache* Cache, const RTXPTSceneFrame& Frame, const ShaderInfo& Shader, Pipeline& Pass)
{
    if (Pass.Attempted && Pass.TextureCount == Frame.MaterialTextureCount && Pass.SamplerCount == Frame.MaterialSamplerCount)
        return Pass.PSO != nullptr;

    Pass              = {};
    Pass.Attempted    = true;
    Pass.TextureCount = Frame.MaterialTextureCount;
    Pass.SamplerCount = Frame.MaterialSamplerCount;

    BufferDesc ConstantsDesc;
    ConstantsDesc.Name                 = "RTXPT local shadow constants";
    ConstantsDesc.Size                 = sizeof(RTXPTLocalShadowConstants);
    ConstantsDesc.BindFlags            = BIND_UNIFORM_BUFFER;
    ConstantsDesc.Usage                = USAGE_DYNAMIC;
    ConstantsDesc.CPUAccessFlags       = CPU_ACCESS_WRITE;
    ConstantsDesc.ImmediateContextMask = kRTXPTImmediateContextMask;
    if (!m_Constants)
        Device->CreateBuffer(ConstantsDesc, nullptr, &m_Constants);

    RefCntAutoPtr<IShaderSourceInputStreamFactory> Source;
    CreateRTXPTShaderSourceFactory(Device->GetEngineFactory(), "shaders;shaders/PathTracer", &Source);
    if (!m_Constants || !Source)
        return false;

    ShaderMacroHelper Macros;
    Macros.Add("MATERIAL_TEXTURE_COUNT", static_cast<int>(Frame.MaterialTextureCount));
    Macros.Add("MATERIAL_SAMPLER_COUNT", static_cast<int>(Frame.MaterialSamplerCount));

    ShaderCreateInfo ShaderCI;
    ShaderCI.Desc.Name                       = Shader.Name;
    ShaderCI.Desc.ShaderType                 = SHADER_TYPE_COMPUTE;
    ShaderCI.Desc.UseCombinedTextureSamplers = false;
    ShaderCI.SourceLanguage                  = SHADER_SOURCE_LANGUAGE_HLSL;
    ShaderCI.ShaderCompiler                  = SHADER_COMPILER_DXC;
    ShaderCI.CompileFlags                    = SHADER_COMPILE_FLAG_PACK_MATRIX_ROW_MAJOR;
    ShaderCI.ShaderOptimizationLevel         = SHADER_OPTIMIZATION_LEVEL_3;
    ShaderCI.HLSLVersion                     = {6, 5};
    ShaderCI.FilePath                        = Shader.FilePath;
    ShaderCI.EntryPoint                      = "main";
    ShaderCI.pShaderSourceStreamFactory      = Source;
    ShaderCI.Macros                          = Macros;

    RefCntAutoPtr<IShader> CS;
    Cache->CreateShader(ShaderCI, &CS);
    if (!CS)
        return false;

    PipelineResourceLayoutDescX ResourceLayout;
    ResourceLayout.DefaultVariableType = SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE;
    for (const char* Name : kSurfaceResourceNames)
        ResourceLayout.AddVariable(SHADER_TYPE_COMPUTE, Name, SHADER_RESOURCE_VARIABLE_TYPE_DYNAMIC);
    for (const char* Name : Shader.ViewResourceNames)
        ResourceLayout.AddVariable(SHADER_TYPE_COMPUTE, Name, SHADER_RESOURCE_VARIABLE_TYPE_DYNAMIC);

    ComputePipelineStateCreateInfo PSOCreateInfo;
    PSOCreateInfo.PSODesc.Name                 = Shader.Name;
    PSOCreateInfo.PSODesc.PipelineType         = PIPELINE_TYPE_COMPUTE;
    PSOCreateInfo.PSODesc.ImmediateContextMask = kRTXPTImmediateContextMask;
    PSOCreateInfo.PSODesc.ResourceLayout       = ResourceLayout;
    PSOCreateInfo.pCS                          = CS;
    Cache->CreateComputePipelineState(PSOCreateInfo, &Pass.PSO);

    return Pass.PSO != nullptr;
}

bool RTXPTLocalShadowPass::BindScene(const RTXPTSceneFrame& Frame, Pipeline& Pass)
{
    if (Pass.SRB && Pass.BoundBindingRevision == Frame.BindingRevision)
        return true;

    Pass.SRB.Release();
    Pass.PSO->CreateShaderResourceBinding(&Pass.SRB, true);
    if (!Pass.SRB || Frame.pIndexBuffer == nullptr)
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
        SetVariable(Pass.SRB, "g_LocalShadow", m_Constants) &&
        SetVariable(Pass.SRB, "t_SceneBVH", Frame.pTLAS) &&
        SetVariable(Pass.SRB, "t_SubInstanceData", GetBufferSRV(Frame.pSubInstanceBuffer)) &&
        SetVariable(Pass.SRB, "t_PTMaterialData", GetBufferSRV(Frame.pMaterialBuffer)) &&
        SetVariable(Pass.SRB, "t_VertexBuffer", GetBufferSRV(Frame.pVertexBuffer)) &&
        SetVariable(Pass.SRB, "t_SkinnedVertexBuffer", GetBufferSRV(Frame.pSkinnedVertexBuffer)) &&
        SetVariable(Pass.SRB, "t_IndexBuffer", IndexView) &&
        SetVariableArray(Pass.SRB, "t_BindlessTextures", Frame.ppMaterialTextures, Frame.MaterialTextureCount) &&
        SetVariableArray(Pass.SRB, "s_MaterialSamplers", Frame.ppMaterialSamplers, Frame.MaterialSamplerCount);
    if (!Bound)
    {
        Pass.SRB.Release();
        return false;
    }

    Pass.BoundBindingRevision = Frame.BindingRevision;
    return true;
}

RTXPTErrorCode RTXPTLocalShadowPass::Trace(IRenderDevice* Device, IDeviceContext* Context, IRenderStateCache* Cache, const RTXPTSceneFrame& Frame, const RTXPTShadowedSurfaces& Surfaces, const ShaderInfo& Shader, const ViewResources& Resources, const RayParameters& Rays, Pipeline& Pass)
{
    if (Device == nullptr || Context == nullptr || Cache == nullptr || Surfaces.Width == 0 || Surfaces.Height == 0)
        return RTXPTErrorCode::InvalidArgument;
    if (!IsRTXPTEffectsSupported(Device))
        return RTXPTErrorCode::DeviceFeaturesMissing;
    if (Frame.pTLAS == nullptr)
        return RTXPTErrorCode::FrameNotPrepared;
    if (!PreparePipeline(Device, Cache, Frame, Shader, Pass))
        return RTXPTErrorCode::LocalShadowSetupFailed;

    bool Bound = BindScene(Frame, Pass) &&
        SetVariable(Pass.SRB, "t_LocalShadowDepth", Surfaces.pDepthSRV) &&
        SetVariable(Pass.SRB, "t_LocalShadowNormal", Surfaces.pNormalSRV);
    for (size_t i = 0; Bound && i < Resources.size(); ++i)
        Bound = SetVariable(Pass.SRB, Shader.ViewResourceNames[i], Resources[i]);
    if (!Bound)
        return RTXPTErrorCode::LocalShadowBindingsFailed;

    {
        MapHelper<RTXPTLocalShadowConstants> Constants{Context, m_Constants, MAP_WRITE, MAP_FLAG_DISCARD};
        if (!Constants)
            return RTXPTErrorCode::ConstantsUpdateFailed;
        *Constants = {Surfaces.PixelRays, Surfaces.Width, Surfaces.Height, Surfaces.InstanceMask, Rays.OcclusionFrame, Rays.OcclusionRadius, Rays.ReflectionMaxRoughness, Surfaces.FirstPersonInstanceMask, 0, float4{Rays.ToSun, 0}};
    }

    Context->SetPipelineState(Pass.PSO);
    Context->CommitShaderResources(Pass.SRB, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    Context->DispatchCompute(DispatchComputeAttribs{(Surfaces.Width + kThreadGroupSize - 1) / kThreadGroupSize,
                                                    (Surfaces.Height + kThreadGroupSize - 1) / kThreadGroupSize, 1});
    return RTXPTErrorCode::Ok;
}

RTXPTErrorCode RTXPTLocalShadowPass::TracePoints(IRenderDevice* Device, IDeviceContext* Context, IRenderStateCache* Cache, const RTXPTSceneFrame& Frame, const RTXPTLocalShadowAttribs& Attribs)
{
    static const ShaderInfo Shader{"RTXPT local light shadows", "PathTracer/LocalLightShadows.csh", {"t_LocalShadowSlots", "t_LocalShadowLights", "u_LocalShadowVisibility"}};

    return Trace(Device, Context, Cache, Frame, Attribs.Surfaces, Shader, {Attribs.pSlotsSRV, GetBufferSRV(Attribs.pLightBuffer), Attribs.pVisibilityUAV}, {}, m_Points);
}

RTXPTErrorCode RTXPTLocalShadowPass::TraceAreas(IRenderDevice* Device, IDeviceContext* Context, IRenderStateCache* Cache, const RTXPTSceneFrame& Frame, const RTXPTAreaShadowAttribs& Attribs)
{
    static const ShaderInfo Shader{"RTXPT area light shadows", "PathTracer/LocalAreaShadows.csh", {"t_AreaShadowSamples", "u_AreaShadowLight"}};

    return Trace(Device, Context, Cache, Frame, Attribs.Surfaces, Shader, {Attribs.pSamplesSRV, Attribs.pLightUAV}, {}, m_Areas);
}

RTXPTErrorCode RTXPTLocalShadowPass::TraceOcclusion(IRenderDevice* Device, IDeviceContext* Context, IRenderStateCache* Cache, const RTXPTSceneFrame& Frame, const RTXPTAmbientOcclusionAttribs& Attribs)
{
    static const ShaderInfo Shader{"RTXPT ambient occlusion", "PathTracer/LocalAmbientOcclusion.csh", {"u_AmbientOcclusionDistance"}};

    if (!(Attribs.Radius > 0))
        return RTXPTErrorCode::InvalidArgument;

    RayParameters Rays;
    Rays.OcclusionRadius = Attribs.Radius;
    Rays.OcclusionFrame  = Attribs.Frame;

    return Trace(Device, Context, Cache, Frame, Attribs.Surfaces, Shader, {Attribs.pDistanceUAV}, Rays, m_Occlusion);
}

RTXPTErrorCode RTXPTLocalShadowPass::TraceReflections(IRenderDevice* Device, IDeviceContext* Context, IRenderStateCache* Cache, const RTXPTSceneFrame& Frame, const RTXPTReflectionAttribs& Attribs)
{
    static const ShaderInfo Shader{"RTXPT reflections", "PathTracer/LocalReflections.csh", {"t_ReflectionSurface", "u_ReflectionHit"}};

    RayParameters Rays;
    Rays.ReflectionMaxRoughness = Attribs.MaxRoughness;
    Rays.ToSun                  = Attribs.ToSun;

    return Trace(Device, Context, Cache, Frame, Attribs.Surfaces, Shader, {Attribs.pReflectorSRV, Attribs.pHitUAV}, Rays, m_Reflections);
}

RTXPTErrorCode RTXPTLocalShadowPass::TraceReflectionShadows(IRenderDevice* Device, IDeviceContext* Context, IRenderStateCache* Cache, const RTXPTSceneFrame& Frame, const RTXPTReflectionShadowAttribs& Attribs)
{
    static const ShaderInfo Shader{"RTXPT reflection shadows", "PathTracer/LocalReflectionShadows.csh", {"t_ReflectionSurface", "t_ReflectionHits", "t_ReflectionLightRays", "t_ReflectionLight", "u_ReflectionLitLight"}};

    return Trace(Device, Context, Cache, Frame, Attribs.Surfaces, Shader, {Attribs.pReflectorSRV, Attribs.pHitSRV, Attribs.pRaySRV, Attribs.pLightSRV, Attribs.pLitUAV}, {}, m_ReflectionShadows);
}
} // namespace Diligent
