/*
 *  Copyright 2026 Diligent Graphics LLC
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
 *
 *  In no event and under no legal theory, whether in tort (including negligence),
 *  contract, or otherwise, unless required by applicable law (such as deliberate
 *  and grossly negligent acts) or agreed to in writing, shall any Contributor be
 *  liable for any damages, including any direct, indirect, special, incidental,
 *  or consequential damages of any character arising as a result of this License or
 *  out of the use or inability to use the software (including but not limited to damages
 *  for loss of goodwill, work stoppage, computer failure or malfunction, or any and
 *  all other commercial damages or losses), even if such Contributor has been advised
 *  of the possibility of such damages.
 */

#include "RTXPTPostProcessPass.hpp"
#include "RTXPTShaderSource.hpp"

#include "DebugUtilities.hpp"
#include "GraphicsTypesX.hpp"
#include "MapHelper.hpp"
#include "RenderStateCache.h"
#include "ShaderMacroHelper.hpp"

#include <string>

#include "AsyncPrefix.hpp"
#include "RTXPTNrdConfig.hpp"
#include "RTXPTRayTracingPass.hpp"

namespace Diligent
{

namespace
{

constexpr Uint32 kThreadGroupSize = 8;

const char* GetPassName(RTXPTPostProcessPassId Pass)
{
    switch (Pass)
    {
        case RTXPTPostProcessPassId::DenoisingLayersDebugViz: return "DenoisingLayersDebugViz";
        case RTXPTPostProcessPassId::RelaxDenoiserPrepareInputs: return "RelaxDenoiserPrepareInputs";
        case RTXPTPostProcessPassId::ReblurDenoiserPrepareInputs: return "ReblurDenoiserPrepareInputs";
        case RTXPTPostProcessPassId::RelaxDenoiserFinalMerge: return "RelaxDenoiserFinalMerge";
        case RTXPTPostProcessPassId::ReblurDenoiserFinalMerge: return "ReblurDenoiserFinalMerge";
        case RTXPTPostProcessPassId::RelaxSnapshotPrepare: return "RelaxSnapshotPrepare";
        case RTXPTPostProcessPassId::ReblurSnapshotPrepare: return "ReblurSnapshotPrepare";
        case RTXPTPostProcessPassId::RelaxSnapshotMerge: return "RelaxSnapshotMerge";
        case RTXPTPostProcessPassId::ReblurSnapshotMerge: return "ReblurSnapshotMerge";
        case RTXPTPostProcessPassId::NoDenoiserFinalMerge: return "NoDenoiserFinalMerge";
        case RTXPTPostProcessPassId::DLSSRRDenoiserPrepareInputs: return "DLSSRRDenoiserPrepareInputs";
        case RTXPTPostProcessPassId::NrdConfidenceClear: return "NrdConfidenceClear";
        case RTXPTPostProcessPassId::NrdConfidenceResolve: return "NrdConfidenceResolve";
        case RTXPTPostProcessPassId::Count: break;
    }
    return "Unknown";
}

const char* GetModeMacro(RTXPTPostProcessPassId Pass)
{
    switch (Pass)
    {
        case RTXPTPostProcessPassId::DenoisingLayersDebugViz: return "RTXPT_POST_PROCESS_DENOISING_LAYERS_DEBUG_VIZ";
        case RTXPTPostProcessPassId::RelaxSnapshotPrepare:
        case RTXPTPostProcessPassId::RelaxDenoiserPrepareInputs: return "RTXPT_POST_PROCESS_RELAX_PREPARE_INPUTS";
        case RTXPTPostProcessPassId::ReblurSnapshotPrepare:
        case RTXPTPostProcessPassId::ReblurDenoiserPrepareInputs: return "RTXPT_POST_PROCESS_REBLUR_PREPARE_INPUTS";
        case RTXPTPostProcessPassId::RelaxSnapshotMerge:
        case RTXPTPostProcessPassId::RelaxDenoiserFinalMerge: return "RTXPT_POST_PROCESS_RELAX_FINAL_MERGE";
        case RTXPTPostProcessPassId::ReblurSnapshotMerge:
        case RTXPTPostProcessPassId::ReblurDenoiserFinalMerge: return "RTXPT_POST_PROCESS_REBLUR_FINAL_MERGE";
        case RTXPTPostProcessPassId::NoDenoiserFinalMerge: return "RTXPT_POST_PROCESS_NO_DENOISER_FINAL_MERGE";
        case RTXPTPostProcessPassId::DLSSRRDenoiserPrepareInputs: return "RTXPT_POST_PROCESS_DLSS_RR_PREPARE_INPUTS";
        case RTXPTPostProcessPassId::NrdConfidenceClear: return "RTXPT_POST_PROCESS_NRD_CONFIDENCE_CLEAR";
        case RTXPTPostProcessPassId::NrdConfidenceResolve: return "RTXPT_POST_PROCESS_NRD_CONFIDENCE_RESOLVE";
        case RTXPTPostProcessPassId::Count: break;
    }
    return "0";
}

bool IsSnapshotPass(RTXPTPostProcessPassId Pass)
{
    return Pass == RTXPTPostProcessPassId::RelaxSnapshotPrepare ||
        Pass == RTXPTPostProcessPassId::ReblurSnapshotPrepare ||
        Pass == RTXPTPostProcessPassId::RelaxSnapshotMerge ||
        Pass == RTXPTPostProcessPassId::ReblurSnapshotMerge;
}

bool IsDenoiserPreparePass(RTXPTPostProcessPassId Pass)
{
    return Pass == RTXPTPostProcessPassId::RelaxDenoiserPrepareInputs ||
        Pass == RTXPTPostProcessPassId::ReblurDenoiserPrepareInputs ||
        Pass == RTXPTPostProcessPassId::RelaxSnapshotPrepare ||
        Pass == RTXPTPostProcessPassId::ReblurSnapshotPrepare;
}

bool IsDenoiserFinalMergePass(RTXPTPostProcessPassId Pass)
{
    return Pass == RTXPTPostProcessPassId::RelaxDenoiserFinalMerge ||
        Pass == RTXPTPostProcessPassId::ReblurDenoiserFinalMerge ||
        Pass == RTXPTPostProcessPassId::RelaxSnapshotMerge ||
        Pass == RTXPTPostProcessPassId::ReblurSnapshotMerge;
}

bool IsHistoryConfidencePass(RTXPTPostProcessPassId Pass)
{
    return Pass == RTXPTPostProcessPassId::NrdConfidenceClear || Pass == RTXPTPostProcessPassId::NrdConfidenceResolve;
}

bool IsPassInSet(RTXPTPostProcessPassId Pass, RTXPTPostProcessPassSet PassSet)
{
    if (IsSnapshotPass(Pass))
        return PassSet == RTXPTPostProcessPassSet::AllWithAsyncNrd;
    switch (PassSet)
    {
        case RTXPTPostProcessPassSet::RealtimeRaw:
            return Pass == RTXPTPostProcessPassId::NoDenoiserFinalMerge;
        case RTXPTPostProcessPassSet::RealtimeNativeReblur:
            return Pass == RTXPTPostProcessPassId::ReblurDenoiserPrepareInputs ||
                Pass == RTXPTPostProcessPassId::ReblurDenoiserFinalMerge || IsHistoryConfidencePass(Pass);
        case RTXPTPostProcessPassSet::RealtimeNativeRelax:
            return Pass == RTXPTPostProcessPassId::RelaxDenoiserPrepareInputs ||
                Pass == RTXPTPostProcessPassId::RelaxDenoiserFinalMerge || IsHistoryConfidencePass(Pass);
        case RTXPTPostProcessPassSet::RealtimeRR:
            return Pass == RTXPTPostProcessPassId::DLSSRRDenoiserPrepareInputs;
        default:
            return true;
    }
}

bool SetInstanceVariable(IShaderResourceBinding* pSRB,
                         SHADER_TYPE             ShaderType,
                         const char*             Name,
                         IDeviceObject*          pObject,
                         bool                    Required,
                         RTXPTPostProcessPassId  Pass,
                         const char*             ResourceName)
{
    IShaderResourceVariable* pVar = pSRB != nullptr ? pSRB->GetVariableByName(ShaderType, Name) : nullptr;
    if (pVar == nullptr)
    {
        if (Required)
            UNEXPECTED("RTXPT instance shader variable is missing: ", ResourceName, " (", Name, ") for pass: ", GetPassName(Pass));
        return !Required;
    }
    if (pObject == nullptr)
    {
        if (Required)
            DEV_ERROR("RTXPT instance resource object is null: ", ResourceName, " (", Name, ") for pass: ", GetPassName(Pass));
        return !Required;
    }

    pVar->Set(pObject);
    return true;
}

bool SetSRBVariable(IShaderResourceBinding* pSRB,
                    SHADER_TYPE             ShaderType,
                    const char*             Name,
                    IDeviceObject*          pObject,
                    bool                    Required,
                    RTXPTPostProcessPassId  Pass,
                    const char*             ResourceName)
{
    IShaderResourceVariable* pVar = pSRB != nullptr ? pSRB->GetVariableByName(ShaderType, Name) : nullptr;
    if (pVar == nullptr)
    {
        if (Required)
            UNEXPECTED("RTXPT dynamic shader variable is missing: ", ResourceName, " (", Name, ") for pass: ", GetPassName(Pass));
        return !Required;
    }
    if (pObject == nullptr)
    {
        if (Required)
            DEV_ERROR("RTXPT dynamic resource object is null: ", ResourceName, " (", Name, ") for pass: ", GetPassName(Pass));
        return !Required;
    }

    pVar->Set(pObject);
    return true;
}

bool UpdateMiniConstantsBuffer(IDeviceContext*                        pContext,
                               IBuffer*                               pMiniConstants,
                               RTXPTPostProcessPassId                 Pass,
                               const RTXPTDenoiserPostProcessAttribs& Attribs)
{
    SampleMiniConstants MiniConstants = Attribs.MiniConstants;
    // Stable-plane debug viz uses params.x == 0 as the shader-side four-way split convention.
    MiniConstants.params.x = Attribs.PlaneIndex;
    if (IsDenoiserPreparePass(Pass))
        MiniConstants.params.y = Attribs.InitOutput ? 1u : 0u;
    else if (IsDenoiserFinalMergePass(Pass))
        MiniConstants.params.y = Attribs.HasValidation ? 1u : 0u;
    if (IsDenoiserPreparePass(Pass) || IsDenoiserFinalMergePass(Pass))
        MiniConstants.params.z = Attribs.SunShadow ? 1u : 0u;

    MapHelper<SampleMiniConstants> Mapped{pContext, pMiniConstants, MAP_WRITE, MAP_FLAG_DISCARD};
    if (Mapped == nullptr)
    {
        DEV_ERROR("Failed to map RTXPT post-process SampleMiniConstants");
        return false;
    }
    *Mapped = MiniConstants;
    return true;
}

bool BindDispatchResources(IShaderResourceBinding*                pSRB,
                           RTXPTPostProcessPassId                 Pass,
                           const RTXPTDenoiserPostProcessAttribs& Attribs)
{
    const RTXPTRenderTargets& RenderTargets  = *Attribs.pRenderTargets;
    const bool                PreparePass    = IsDenoiserPreparePass(Pass);
    const bool                FinalMergePass = IsDenoiserFinalMergePass(Pass);
    const bool                RRPreparePass  = Pass == RTXPTPostProcessPassId::DLSSRRDenoiserPrepareInputs;
    const bool                ConfidencePass = IsHistoryConfidencePass(Pass);
    const bool                DenoisingLayersRequired =
        PreparePass || RRPreparePass ||
        Pass == RTXPTPostProcessPassId::DenoisingLayersDebugViz ||
        Pass == RTXPTPostProcessPassId::NoDenoiserFinalMerge;
    const bool SnapshotMerge        = FinalMergePass && IsSnapshotPass(Pass);
    const bool LayerMerge           = FinalMergePass && !SnapshotMerge;
    const bool StableBufferRequired = DenoisingLayersRequired || LayerMerge;

    ITextureView* pDenoiserOutDiffRadianceHitDistSRV = RenderTargets.GetDenoiserOutDiffRadianceHitDistSRV(Attribs.PlaneIndex);
    ITextureView* pDenoiserOutValidationSRV          = RenderTargets.GetDenoiserOutValidationSRV();
    if (FinalMergePass && !Attribs.HasValidation && pDenoiserOutValidationSRV == nullptr)
    {
        // The shader reflects t_DenoiserOutValidation even when validation is disabled at runtime.
        pDenoiserOutValidationSRV = pDenoiserOutDiffRadianceHitDistSRV;
    }

    return SetSRBVariable(pSRB, SHADER_TYPE_COMPUTE, "u_RRDiffuseAlbedo", Attribs.pRRDiffuseAlbedoUAV, RRPreparePass, Pass, "RR diffuse albedo UAV") &&
        SetSRBVariable(pSRB, SHADER_TYPE_COMPUTE, "u_RRSpecAlbedo", Attribs.pRRSpecAlbedoUAV, RRPreparePass, Pass, "RR specular albedo UAV") &&
        SetSRBVariable(pSRB, SHADER_TYPE_COMPUTE, "u_RRNormalsAndRoughness", Attribs.pRRNormalsAndRoughnessUAV, RRPreparePass, Pass, "RR normals and roughness UAV") &&
        SetSRBVariable(pSRB, SHADER_TYPE_COMPUTE, "u_RRDepth", Attribs.pRRDepthUAV, RRPreparePass, Pass, "RR view depth UAV") &&
        SetSRBVariable(pSRB, SHADER_TYPE_COMPUTE, "u_RRMotionVectors", Attribs.pRRMotionVectorsUAV, RRPreparePass, Pass, "RR pixel motion UAV") &&
        SetSRBVariable(pSRB, SHADER_TYPE_COMPUTE, "u_RRSpecMotionVectors", RenderTargets.GetRRSpecMotionVectorsUAV(), RRPreparePass, Pass, "RR specular pixel motion UAV") &&
        SetSRBVariable(pSRB, SHADER_TYPE_COMPUTE, "t_Depth", RenderTargets.GetDepthSRV(), RRPreparePass, Pass, "depth SRV") &&
        SetSRBVariable(pSRB, SHADER_TYPE_COMPUTE, "t_MotionVectors", RenderTargets.GetScreenMotionVectorsSRV(), RRPreparePass, Pass, "motion vectors SRV") &&
        SetSRBVariable(pSRB, SHADER_TYPE_COMPUTE, "t_SpecularHitT", RenderTargets.GetSpecularHitTSRV(), false, Pass, "specular hit T SRV") &&
        SetSRBVariable(pSRB, SHADER_TYPE_COMPUTE, "t_DenoiserOutDiffRadianceHitDist", pDenoiserOutDiffRadianceHitDistSRV, FinalMergePass, Pass, "denoiser output diffuse radiance hit distance SRV") &&
        SetSRBVariable(pSRB, SHADER_TYPE_COMPUTE, "t_DenoiserOutSpecRadianceHitDist", RenderTargets.GetDenoiserOutSpecRadianceHitDistSRV(Attribs.PlaneIndex), FinalMergePass, Pass, "denoiser output specular radiance hit distance SRV") &&
        SetSRBVariable(pSRB, SHADER_TYPE_COMPUTE, "t_DenoiserOutValidation", pDenoiserOutValidationSRV, FinalMergePass, Pass, "denoiser validation SRV") &&
        SetSRBVariable(pSRB, SHADER_TYPE_COMPUTE, "t_DenoiserViewspaceZ", RenderTargets.GetDenoiserViewspaceZSRV(), FinalMergePass, Pass, "denoiser viewspace Z SRV") &&
        SetSRBVariable(pSRB, SHADER_TYPE_COMPUTE, "t_DenoiserDisocclusionThresholdMix", RenderTargets.GetDenoiserDisocclusionThresholdMixSRV(), false, Pass, "denoiser disocclusion threshold mix SRV") &&
        SetSRBVariable(pSRB, SHADER_TYPE_COMPUTE, "t_SunHitDistance", RenderTargets.GetSunHitDistanceSRV(), PreparePass, Pass, "sun hit distance SRV") &&
        SetSRBVariable(pSRB, SHADER_TYPE_COMPUTE, "t_SunDirectLighting", RenderTargets.GetSunDirectLightingSRV(), LayerMerge, Pass, "sun direct lighting SRV") &&
        SetSRBVariable(pSRB, SHADER_TYPE_COMPUTE, "t_SunShadow", RenderTargets.GetSunShadowSRV(), LayerMerge, Pass, "sun shadow SRV") &&
        SetSRBVariable(pSRB, SHADER_TYPE_COMPUTE, "u_BSDFSnapshot", Attribs.pBSDFSnapshot, PreparePass && IsSnapshotPass(Pass), Pass, "BSDF snapshot UAV") &&
        SetSRBVariable(pSRB, SHADER_TYPE_COMPUTE, "t_BSDFSnapshot", Attribs.pBSDFSnapshot, SnapshotMerge, Pass, "BSDF snapshot SRV") &&
        SetSRBVariable(pSRB, SHADER_TYPE_COMPUTE, "u_SunPenumbra", RenderTargets.GetSunPenumbraUAV(), PreparePass, Pass, "sun penumbra UAV") &&
        SetSRBVariable(pSRB, SHADER_TYPE_COMPUTE, "u_OutputColor", Attribs.pMergeOutputUAV, !ConfidencePass, Pass, "merge output UAV") &&
        SetSRBVariable(pSRB, SHADER_TYPE_COMPUTE, "u_StableRadiance", RenderTargets.GetStableRadianceUAV(), DenoisingLayersRequired, Pass, "stable radiance UAV") &&
        SetSRBVariable(pSRB, SHADER_TYPE_COMPUTE, "u_DenoisingLayersHeader", RenderTargets.GetDenoisingLayersHeaderUAV(), DenoisingLayersRequired, Pass, "stable planes header UAV") &&
        SetSRBVariable(pSRB, SHADER_TYPE_COMPUTE, "u_DenoisingLayersBuffer", RenderTargets.GetDenoisingLayersBufferUAV(), StableBufferRequired, Pass, "stable planes buffer UAV") &&
        SetSRBVariable(pSRB, SHADER_TYPE_COMPUTE, "u_DenoiserViewspaceZ", RenderTargets.GetDenoiserViewspaceZUAV(), PreparePass, Pass, "denoiser viewspace Z UAV") &&
        SetSRBVariable(pSRB, SHADER_TYPE_COMPUTE, "u_DenoiserMotionVectors", RenderTargets.GetDenoiserMotionVectorsUAV(), PreparePass, Pass, "denoiser motion vectors UAV") &&
        SetSRBVariable(pSRB, SHADER_TYPE_COMPUTE, "u_DenoiserNormalRoughness", RenderTargets.GetDenoiserNormalRoughnessUAV(), PreparePass, Pass, "denoiser normal roughness UAV") &&
        SetSRBVariable(pSRB, SHADER_TYPE_COMPUTE, "u_DenoiserDiffRadianceHitDist", RenderTargets.GetDenoiserDiffRadianceHitDistUAV(), PreparePass, Pass, "denoiser diffuse radiance hit distance UAV") &&
        SetSRBVariable(pSRB, SHADER_TYPE_COMPUTE, "u_DenoiserSpecRadianceHitDist", RenderTargets.GetDenoiserSpecRadianceHitDistUAV(), PreparePass, Pass, "denoiser specular radiance hit distance UAV") &&
        SetSRBVariable(pSRB, SHADER_TYPE_COMPUTE, "u_DenoiserDisocclusionThresholdMix", RenderTargets.GetDenoiserDisocclusionThresholdMixUAV(), PreparePass, Pass, "denoiser disocclusion threshold mix UAV") &&
        SetSRBVariable(pSRB, SHADER_TYPE_COMPUTE, "u_CombinedHistoryClampRelax", RenderTargets.GetCombinedHistoryClampRelaxUAV(), PreparePass, Pass, "combined history clamp relax UAV") &&
        SetSRBVariable(pSRB, SHADER_TYPE_COMPUTE, "u_DenoiserHistoryConfidenceCoverage", Attribs.pHistoryConfidenceCoverageUAV, PreparePass || ConfidencePass, Pass, "denoiser history coverage UAV") &&
        SetSRBVariable(pSRB, SHADER_TYPE_COMPUTE, "u_DenoiserHistoryConfidence", RenderTargets.GetDenoiserHistoryConfidenceUAV(Attribs.PlaneIndex), Pass == RTXPTPostProcessPassId::NrdConfidenceResolve, Pass, "denoiser history confidence UAV");
}

} // namespace

void RTXPTPostProcessPass::Reset()
{
    for (auto& State : m_Passes)
    {
        State.PSO.Release();
        State.SRB.Release();
    }
    m_FrameConstants.Release();
    m_MiniConstants.Release();
    m_HistoryConfidenceCoverage.Release();
    m_BSDFSnapshot.Release();
    m_HasSnapshotPasses = false;
    m_Device.Release();
    m_Stats = {};
}

bool RTXPTPostProcessPass::Initialize(IRenderDevice* pDevice, IEngineFactory* pEngineFactory, IRenderStateCache* pStateCache, IBuffer* pFrameConstants, bool ComputeSupported, RTXPTPostProcessPassSet PassSet, bool HybridDenoisingLayers)
{
    Reset();

    if (!ComputeSupported)
    {
        DEV_ERROR("RTXPT post-process pass requires compute shader support");
        return false;
    }

    if (pDevice == nullptr)
    {
        DEV_ERROR("RTXPT post-process pass requires a render device");
        return false;
    }

    if (pEngineFactory == nullptr)
    {
        DEV_ERROR("RTXPT post-process pass requires an engine factory");
        return false;
    }

    if (pFrameConstants == nullptr)
    {
        DEV_ERROR("RTXPT post-process pass requires frame constants");
        return false;
    }

    m_FrameConstants        = pFrameConstants;
    m_HybridDenoisingLayers = HybridDenoisingLayers;
    m_Device                = pDevice;

    std::string ShaderSearchPaths = "shaders;shaders\\PostProcessing;shaders\\PathTracer";
#if RTXPT_HAS_NRD
    RTXPTAppendNrdShaderSearchDirs(ShaderSearchPaths);
#endif

    RefCntAutoPtr<IShaderSourceInputStreamFactory> pShaderSourceFactory;
    CreateRTXPTShaderSourceFactory(pEngineFactory, ShaderSearchPaths.c_str(), &pShaderSourceFactory);
    if (!pShaderSourceFactory)
    {
        DEV_ERROR("Failed to create RTXPT post-process shader source factory");
        return false;
    }

    ShaderCreateInfo ShaderCI;
    ShaderCI.Desc.ShaderType            = SHADER_TYPE_COMPUTE;
    ShaderCI.SourceLanguage             = SHADER_SOURCE_LANGUAGE_HLSL;
    ShaderCI.ShaderCompiler             = SHADER_COMPILER_DXC;
    ShaderCI.CompileFlags               = SHADER_COMPILE_FLAG_PACK_MATRIX_ROW_MAJOR;
    ShaderCI.ShaderOptimizationLevel    = SHADER_OPTIMIZATION_LEVEL_3;
    ShaderCI.FilePath                   = "PostProcessing/RTXPTPostProcess.csh";
    ShaderCI.EntryPoint                 = "main";
    ShaderCI.pShaderSourceStreamFactory = pShaderSourceFactory;

    BufferDesc MiniConstantsDesc;
    MiniConstantsDesc.ImmediateContextMask = kRTXPTImmediateContextMask;
    MiniConstantsDesc.Name                 = "RTXPT post-process SampleMiniConstants";
    MiniConstantsDesc.Size                 = sizeof(SampleMiniConstants);
    MiniConstantsDesc.BindFlags            = BIND_UNIFORM_BUFFER;
    MiniConstantsDesc.Usage                = USAGE_DYNAMIC;
    MiniConstantsDesc.CPUAccessFlags       = CPU_ACCESS_WRITE;
    pDevice->CreateBuffer(MiniConstantsDesc, nullptr, &m_MiniConstants);
    VERIFY(m_MiniConstants, "Failed to create RTXPT post-process SampleMiniConstants");
    if (!m_MiniConstants)
        return false;

    for (Uint32 PassIndex = 0; PassIndex < static_cast<Uint32>(RTXPTPostProcessPassId::Count); ++PassIndex)
    {
        const auto Pass = static_cast<RTXPTPostProcessPassId>(PassIndex);
        if (!IsPassInSet(Pass, PassSet))
            continue;
        if (!CreatePostProcessPSO(pDevice, pStateCache, ShaderCI, Pass))
        {
            DEV_ERROR("Failed to create RTXPT post-process pipeline: ", GetPassName(Pass));
            Reset();
            return false;
        }
    }

    m_HasSnapshotPasses = PassSet == RTXPTPostProcessPassSet::AllWithAsyncNrd;
    m_Stats.Ready       = true;
    return true;
}

bool RTXPTPostProcessPass::CreatePostProcessPSO(IRenderDevice*          pDevice,
                                                IRenderStateCache*      pStateCache,
                                                const ShaderCreateInfo& BaseShaderCI,
                                                RTXPTPostProcessPassId  Pass)
{
    const auto PassIndex = static_cast<std::size_t>(Pass);
    if (PassIndex >= m_Passes.size())
        return false;

    PassState& State = m_Passes[PassIndex];
    State.PSO.Release();
    State.SRB.Release();

    ShaderMacroHelper Macros;
    Macros.Add("RTXPT_HYBRID_DENOISING_LAYERS", m_HybridDenoisingLayers ? 1 : 0);
    Macros.Add("RTXPT_POST_PROCESS_MODE", GetModeMacro(Pass));
    Macros.Add("RTXPT_NRD_BSDF_SNAPSHOT", IsSnapshotPass(Pass) ? 1 : 0);
    Macros.Add("RTXPT_HAS_NRD_HEADERS", RTXPT_HAS_NRD && Pass != RTXPTPostProcessPassId::NoDenoiserFinalMerge ? 1 : 0);
#if RTXPT_HAS_NRD
    Macros.Add("NRD_NORMAL_ENCODING", kRTXPTNrdNormalEncoding);
    Macros.Add("NRD_ROUGHNESS_ENCODING", kRTXPTNrdRoughnessEncoding);
#endif

    ShaderCreateInfo ShaderCI = BaseShaderCI;
    ShaderCI.Desc.Name        = GetPassName(Pass);
    if (Pass == RTXPTPostProcessPassId::DLSSRRDenoiserPrepareInputs)
    {
        Macros.Add("RTXPT_PREPARE_DLSS_RR", 1);
        ShaderCI.FilePath   = "PathTracer/DenoisingGuidesBaker.hlsl";
        ShaderCI.EntryPoint = "PrepareDLSSRRGuides";
    }
    ShaderCI.Macros = Macros;

    RefCntAutoPtr<IShader> pCS;
    if (pStateCache != nullptr)
        pStateCache->CreateShader(ShaderCI, &pCS);
    else
        pDevice->CreateShader(ShaderCI, &pCS);
    VERIFY(pCS, "Failed to create shader: ", GetPassName(Pass));
    if (!pCS)
        return false;

    ComputePipelineStateCreateInfo PSOCreateInfo;
    PSOCreateInfo.PSODesc.Name                 = GetPassName(Pass);
    PSOCreateInfo.PSODesc.PipelineType         = PIPELINE_TYPE_COMPUTE;
    PSOCreateInfo.PSODesc.ImmediateContextMask = kRTXPTImmediateContextMask;
    PSOCreateInfo.pCS                          = pCS;

    PipelineResourceLayoutDescX ResourceLayout;
    ResourceLayout.DefaultVariableType = SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE;
    ResourceLayout
        .AddVariable(SHADER_TYPE_COMPUTE, "g_Const", SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE)
        .AddVariable(SHADER_TYPE_COMPUTE, "g_MiniConst", SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE)
        .AddVariable(SHADER_TYPE_COMPUTE, "t_Depth", SHADER_RESOURCE_VARIABLE_TYPE_DYNAMIC)
        .AddVariable(SHADER_TYPE_COMPUTE, "t_MotionVectors", SHADER_RESOURCE_VARIABLE_TYPE_DYNAMIC)
        .AddVariable(SHADER_TYPE_COMPUTE, "t_SpecularHitT", SHADER_RESOURCE_VARIABLE_TYPE_DYNAMIC)
        .AddVariable(SHADER_TYPE_COMPUTE, "t_DenoiserOutDiffRadianceHitDist", SHADER_RESOURCE_VARIABLE_TYPE_DYNAMIC)
        .AddVariable(SHADER_TYPE_COMPUTE, "t_DenoiserOutSpecRadianceHitDist", SHADER_RESOURCE_VARIABLE_TYPE_DYNAMIC)
        .AddVariable(SHADER_TYPE_COMPUTE, "t_DenoiserOutValidation", SHADER_RESOURCE_VARIABLE_TYPE_DYNAMIC)
        .AddVariable(SHADER_TYPE_COMPUTE, "t_DenoiserViewspaceZ", SHADER_RESOURCE_VARIABLE_TYPE_DYNAMIC)
        .AddVariable(SHADER_TYPE_COMPUTE, "t_DenoiserDisocclusionThresholdMix", SHADER_RESOURCE_VARIABLE_TYPE_DYNAMIC)
        .AddVariable(SHADER_TYPE_COMPUTE, "t_SunHitDistance", SHADER_RESOURCE_VARIABLE_TYPE_DYNAMIC)
        .AddVariable(SHADER_TYPE_COMPUTE, "t_SunDirectLighting", SHADER_RESOURCE_VARIABLE_TYPE_DYNAMIC)
        .AddVariable(SHADER_TYPE_COMPUTE, "t_SunShadow", SHADER_RESOURCE_VARIABLE_TYPE_DYNAMIC)
        .AddVariable(SHADER_TYPE_COMPUTE, "u_SunPenumbra", SHADER_RESOURCE_VARIABLE_TYPE_DYNAMIC)
        .AddVariable(SHADER_TYPE_COMPUTE, "u_OutputColor", SHADER_RESOURCE_VARIABLE_TYPE_DYNAMIC)
        .AddVariable(SHADER_TYPE_COMPUTE, "u_RRDiffuseAlbedo", SHADER_RESOURCE_VARIABLE_TYPE_DYNAMIC)
        .AddVariable(SHADER_TYPE_COMPUTE, "u_RRSpecAlbedo", SHADER_RESOURCE_VARIABLE_TYPE_DYNAMIC)
        .AddVariable(SHADER_TYPE_COMPUTE, "u_RRNormalsAndRoughness", SHADER_RESOURCE_VARIABLE_TYPE_DYNAMIC)
        .AddVariable(SHADER_TYPE_COMPUTE, "u_RRDepth", SHADER_RESOURCE_VARIABLE_TYPE_DYNAMIC)
        .AddVariable(SHADER_TYPE_COMPUTE, "u_RRMotionVectors", SHADER_RESOURCE_VARIABLE_TYPE_DYNAMIC)
        .AddVariable(SHADER_TYPE_COMPUTE, "u_RRSpecMotionVectors", SHADER_RESOURCE_VARIABLE_TYPE_DYNAMIC)
        .AddVariable(SHADER_TYPE_COMPUTE, "u_StableRadiance", SHADER_RESOURCE_VARIABLE_TYPE_DYNAMIC)
        .AddVariable(SHADER_TYPE_COMPUTE, "u_DenoisingLayersHeader", SHADER_RESOURCE_VARIABLE_TYPE_DYNAMIC)
        .AddVariable(SHADER_TYPE_COMPUTE, "u_DenoisingLayersBuffer", SHADER_RESOURCE_VARIABLE_TYPE_DYNAMIC)
        .AddVariable(SHADER_TYPE_COMPUTE, "u_BSDFSnapshot", SHADER_RESOURCE_VARIABLE_TYPE_DYNAMIC)
        .AddVariable(SHADER_TYPE_COMPUTE, "t_BSDFSnapshot", SHADER_RESOURCE_VARIABLE_TYPE_DYNAMIC)
        .AddVariable(SHADER_TYPE_COMPUTE, "u_DenoiserViewspaceZ", SHADER_RESOURCE_VARIABLE_TYPE_DYNAMIC)
        .AddVariable(SHADER_TYPE_COMPUTE, "u_DenoiserMotionVectors", SHADER_RESOURCE_VARIABLE_TYPE_DYNAMIC)
        .AddVariable(SHADER_TYPE_COMPUTE, "u_DenoiserNormalRoughness", SHADER_RESOURCE_VARIABLE_TYPE_DYNAMIC)
        .AddVariable(SHADER_TYPE_COMPUTE, "u_DenoiserDiffRadianceHitDist", SHADER_RESOURCE_VARIABLE_TYPE_DYNAMIC)
        .AddVariable(SHADER_TYPE_COMPUTE, "u_DenoiserSpecRadianceHitDist", SHADER_RESOURCE_VARIABLE_TYPE_DYNAMIC)
        .AddVariable(SHADER_TYPE_COMPUTE, "u_DenoiserDisocclusionThresholdMix", SHADER_RESOURCE_VARIABLE_TYPE_DYNAMIC)
        .AddVariable(SHADER_TYPE_COMPUTE, "u_CombinedHistoryClampRelax", SHADER_RESOURCE_VARIABLE_TYPE_DYNAMIC)
        .AddVariable(SHADER_TYPE_COMPUTE, "u_DenoiserHistoryConfidence", SHADER_RESOURCE_VARIABLE_TYPE_DYNAMIC)
        .AddVariable(SHADER_TYPE_COMPUTE, "u_DenoiserHistoryConfidenceCoverage", SHADER_RESOURCE_VARIABLE_TYPE_DYNAMIC);
    PSOCreateInfo.PSODesc.ResourceLayout = ResourceLayout;

    if (pStateCache != nullptr)
        pStateCache->CreateComputePipelineState(PSOCreateInfo, &State.PSO);
    else
        pDevice->CreateComputePipelineState(PSOCreateInfo, &State.PSO);
    VERIFY(State.PSO, "Failed to create RTXPT post-process PSO: ", GetPassName(Pass));
    if (!State.PSO)
        return false;

    State.PSO->CreateShaderResourceBinding(&State.SRB, true);
    VERIFY(State.SRB, "Failed to create RTXPT post-process SRB: ", GetPassName(Pass));
    if (!State.SRB)
        return false;

    const bool MiniConstantsRequired =
        IsDenoiserPreparePass(Pass) ||
        IsDenoiserFinalMergePass(Pass) ||
        Pass == RTXPTPostProcessPassId::DenoisingLayersDebugViz;
    const bool InstanceBound =
        SetInstanceVariable(State.SRB, SHADER_TYPE_COMPUTE, "g_Const", m_FrameConstants, true, Pass, "frame constants") &&
        SetInstanceVariable(State.SRB, SHADER_TYPE_COMPUTE, "g_MiniConst", m_MiniConstants, MiniConstantsRequired, Pass, "mini constants");
    if (!InstanceBound)
    {
        DEV_ERROR("RTXPT post-process pass failed to bind instance constants for ", GetPassName(Pass));
        return false;
    }

    return true;
}

bool RTXPTPostProcessPass::DispatchPass(IDeviceContext*                        pContext,
                                        RTXPTPostProcessPassId                 Pass,
                                        const RTXPTDenoiserPostProcessAttribs& Attribs)
{
    const auto PassIndex = static_cast<std::size_t>(Pass);
    if (PassIndex >= m_Passes.size())
        return false;

    const PassState& State = m_Passes[PassIndex];
    if (IsSnapshotPass(Pass) && (Attribs.PlaneIndex != 0 || Attribs.SunShadow))
        return false;
    const RTXPTRenderTargets* pRenderTargets = Attribs.pRenderTargets;
    if (!IsReady() || pContext == nullptr ||
        pRenderTargets == nullptr ||
        !pRenderTargets->HasLayerLayout(m_HybridDenoisingLayers) ||
        Attribs.pMergeOutputUAV == nullptr ||
        pRenderTargets->GetRenderWidth() == 0 ||
        pRenderTargets->GetRenderHeight() == 0 ||
        !State.PSO ||
        !State.SRB)
        return false;

    if (!IsDenoiserPreparePass(Pass) &&
        !IsDenoiserFinalMergePass(Pass) &&
        !IsHistoryConfidencePass(Pass) &&
        Pass != RTXPTPostProcessPassId::DenoisingLayersDebugViz &&
        Pass != RTXPTPostProcessPassId::DLSSRRDenoiserPrepareInputs &&
        Pass != RTXPTPostProcessPassId::NoDenoiserFinalMerge)
        return false;

    if ((pContext->GetDesc().QueueType & COMMAND_QUEUE_TYPE_PRIMARY_MASK) == COMMAND_QUEUE_TYPE_GRAPHICS)
        pContext->SetRenderTargets(0, nullptr, nullptr, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);

    if (!UpdateMiniConstantsBuffer(pContext, m_MiniConstants, Pass, Attribs))
        return false;

    if (!BindDispatchResources(State.SRB, Pass, Attribs))
        return false;

    pContext->SetPipelineState(State.PSO);
    pContext->CommitShaderResources(State.SRB, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);

    DispatchComputeAttribs DispatchAttribs;
    DispatchAttribs.ThreadGroupCountX = (pRenderTargets->GetRenderWidth() + kThreadGroupSize - 1u) / kThreadGroupSize;
    DispatchAttribs.ThreadGroupCountY = (pRenderTargets->GetRenderHeight() + kThreadGroupSize - 1u) / kThreadGroupSize;
    DispatchAttribs.ThreadGroupCountZ = 1;
    pContext->DispatchCompute(DispatchAttribs);
    return true;
}

bool RTXPTPostProcessPass::RunDenoisingLayersDebugViz(IDeviceContext* pContext, const RTXPTDenoiserPostProcessAttribs& Attribs)
{
    m_Stats.LastDenoisingLayersDebugExecuted = false;

    const bool Executed = DispatchPass(pContext, RTXPTPostProcessPassId::DenoisingLayersDebugViz, Attribs);
    if (Executed)
    {
        m_Stats.LastDenoisingLayersDebugExecuted = true;
        ++m_Stats.DenoisingLayersDebugDispatchCount;
    }
    return Executed;
}

ITexture* RTXPTPostProcessPass::GetOrCreateBSDFSnapshot(const RTXPTRenderTargets& Targets)
{
    if (!m_HasSnapshotPasses)
        return nullptr;

    const Uint32 Width = Targets.GetRenderWidth(), Height = Targets.GetRenderHeight();
    if (m_BSDFSnapshot && m_BSDFSnapshot->GetDesc().Width == Width && m_BSDFSnapshot->GetDesc().Height == Height)
        return m_BSDFSnapshot;

    TextureDesc Desc;
    Desc.Name      = "RTXPT NRD layer 0 packed BSDF";
    Desc.Type      = RESOURCE_DIM_TEX_2D;
    Desc.Width     = Width;
    Desc.Height    = Height;
    Desc.Format    = TEX_FORMAT_RGBA32_UINT;
    Desc.BindFlags = BIND_UNORDERED_ACCESS | BIND_SHADER_RESOURCE;
    RefCntAutoPtr<ITexture> Snapshot;
    m_Device->CreateTexture(Desc, nullptr, &Snapshot);
    if (!Snapshot)
    {
        LOG_WARNING_MESSAGE("RTXPT NRD snapshot unavailable, releasing PT inputs after merge");
        return nullptr;
    }
    m_BSDFSnapshot = std::move(Snapshot);
    return m_BSDFSnapshot;
}

bool RTXPTPostProcessPass::RunDenoiserPrepare(IDeviceContext* pContext, const RTXPTDenoiserPostProcessAttribs& Attribs)
{
    m_Stats.LastDenoiserPrepareExecuted = false;

    if (pContext == nullptr || Attribs.pRenderTargets == nullptr || !m_Device)
        return false;
    const Uint32 Width  = Attribs.pRenderTargets->GetRenderWidth();
    const Uint32 Height = Attribs.pRenderTargets->GetRenderHeight();
    if (Width == 0 || Height == 0)
        return false;
    if (!m_HistoryConfidenceCoverage || m_HistoryConfidenceCoverage->GetDesc().Width != Width ||
        m_HistoryConfidenceCoverage->GetDesc().Height != Height)
    {
        TextureDesc Desc;
        Desc.Name                 = "RTXPT NRD history confidence coverage";
        Desc.Type                 = RESOURCE_DIM_TEX_2D;
        Desc.Width                = Width;
        Desc.Height               = Height;
        Desc.Format               = TEX_FORMAT_R32_UINT;
        Desc.BindFlags            = BIND_UNORDERED_ACCESS;
        Desc.ImmediateContextMask = kRTXPTImmediateContextMask;
        RefCntAutoPtr<ITexture> Coverage;
        m_Device->CreateTexture(Desc, nullptr, &Coverage);
        if (!Coverage)
            return false;
        m_HistoryConfidenceCoverage = std::move(Coverage);
    }

    RTXPTDenoiserPostProcessAttribs PrepareAttribs = Attribs;
    PrepareAttribs.pHistoryConfidenceCoverageUAV   = m_HistoryConfidenceCoverage->GetDefaultView(TEXTURE_VIEW_UNORDERED_ACCESS);
    if (!DispatchPass(pContext, RTXPTPostProcessPassId::NrdConfidenceClear, PrepareAttribs))
        return false;
    RTXPTRayTracingPass::InsertUAVBarrier(pContext, PrepareAttribs.pHistoryConfidenceCoverageUAV);

    const bool Relax = Attribs.Method == RTXPTNrdMethod::RELAX;
    const auto Pass  = Attribs.pBSDFSnapshot ?
        (Relax ? RTXPTPostProcessPassId::RelaxSnapshotPrepare : RTXPTPostProcessPassId::ReblurSnapshotPrepare) :
        (Relax ? RTXPTPostProcessPassId::RelaxDenoiserPrepareInputs : RTXPTPostProcessPassId::ReblurDenoiserPrepareInputs);
    bool Executed = DispatchPass(pContext, Pass, PrepareAttribs);
    if (Executed)
    {
        RTXPTRayTracingPass::InsertUAVBarrier(pContext, PrepareAttribs.pHistoryConfidenceCoverageUAV);
        Executed = DispatchPass(pContext, RTXPTPostProcessPassId::NrdConfidenceResolve, PrepareAttribs);
        // Resolve reads the scratch UAV; the next layer/frame clears the same allocation.
        RTXPTRayTracingPass::InsertUAVBarrier(pContext, PrepareAttribs.pHistoryConfidenceCoverageUAV);
    }
    if (Executed)
    {
        m_Stats.LastDenoiserPrepareExecuted = true;
        ++m_Stats.DenoiserPrepareDispatchCount;
    }
    return Executed;
}

bool RTXPTPostProcessPass::RunDenoiserFinalMerge(IDeviceContext* pContext, const RTXPTDenoiserPostProcessAttribs& Attribs)
{
    m_Stats.LastDenoiserFinalMergeExecuted = false;

    // CommitShaderResources transitions the snapshot from prepare UAV to merge SRV.
    const bool Relax = Attribs.Method == RTXPTNrdMethod::RELAX;
    const auto Pass  = Attribs.pBSDFSnapshot ?
        (Relax ? RTXPTPostProcessPassId::RelaxSnapshotMerge : RTXPTPostProcessPassId::ReblurSnapshotMerge) :
        (Relax ? RTXPTPostProcessPassId::RelaxDenoiserFinalMerge : RTXPTPostProcessPassId::ReblurDenoiserFinalMerge);
    const bool Executed = DispatchPass(pContext, Pass, Attribs);
    if (Executed)
    {
        m_Stats.LastDenoiserFinalMergeExecuted = true;
        ++m_Stats.DenoiserFinalMergeDispatchCount;
    }
    return Executed;
}

bool RTXPTPostProcessPass::RunNoDenoiserFinalMerge(IDeviceContext* pContext, const RTXPTDenoiserPostProcessAttribs& Attribs)
{
    m_Stats.LastNoDenoiserMergeExecuted = false;

    const bool Executed = DispatchPass(pContext, RTXPTPostProcessPassId::NoDenoiserFinalMerge, Attribs);
    if (Executed)
    {
        m_Stats.LastNoDenoiserMergeExecuted = true;
        ++m_Stats.NoDenoiserMergeDispatchCount;
    }
    return Executed;
}

bool RTXPTPostProcessPass::RunDLSSRRDenoiserPrepareInputs(IDeviceContext* pContext, const RTXPTDenoiserPostProcessAttribs& Attribs)
{
    if (!IsReady() || pContext == nullptr || Attribs.pRenderTargets == nullptr ||
        Attribs.pRenderTargets->GetDepthSRV() == nullptr ||
        Attribs.pRenderTargets->GetScreenMotionVectorsSRV() == nullptr ||
        Attribs.pRenderTargets->GetStableRadianceUAV() == nullptr ||
        Attribs.pRenderTargets->GetDenoisingLayersHeaderUAV() == nullptr ||
        Attribs.pRenderTargets->GetDenoisingLayersBufferUAV() == nullptr)
        return false;

    // Reject missing/stale/aliased outputs before touching the SRB.
    // The subsequent IRayReconstruction dispatch belongs to the frame scheduler.
    const std::array<ITextureView*, 7>  Outputs = {{Attribs.pMergeOutputUAV, Attribs.pRRDiffuseAlbedoUAV,
                                                   Attribs.pRRSpecAlbedoUAV, Attribs.pRRNormalsAndRoughnessUAV, Attribs.pRRDepthUAV, Attribs.pRRMotionVectorsUAV,
                                                   Attribs.pRenderTargets->GetRRSpecMotionVectorsUAV()}};
    const std::array<TEXTURE_FORMAT, 7> Formats = {{TEX_FORMAT_RGBA16_FLOAT, TEX_FORMAT_RGBA16_FLOAT,
                                                    TEX_FORMAT_RGBA16_FLOAT, TEX_FORMAT_RGBA16_FLOAT, TEX_FORMAT_R32_FLOAT, TEX_FORMAT_RG16_FLOAT, TEX_FORMAT_RG16_FLOAT}};
    for (size_t Index = 0; Index < Outputs.size(); ++Index)
    {
        ITextureView* pView = Outputs[Index];
        if (pView == nullptr || pView->GetDesc().ViewType != TEXTURE_VIEW_UNORDERED_ACCESS)
            return false;
        const TextureDesc& Desc = pView->GetTexture()->GetDesc();
        if (Desc.Type != RESOURCE_DIM_TEX_2D || Desc.Format != Formats[Index] ||
            pView->GetDesc().Format != Formats[Index] ||
            Desc.Width != Attribs.pRenderTargets->GetRenderWidth() ||
            Desc.Height != Attribs.pRenderTargets->GetRenderHeight() ||
            Desc.MipLevels != 1 || Desc.SampleCount != 1 ||
            pView->GetTexture() == Attribs.pRenderTargets->GetStableRadianceUAV()->GetTexture() ||
            pView->GetTexture() == Attribs.pRenderTargets->GetDepthSRV()->GetTexture() ||
            pView->GetTexture() == Attribs.pRenderTargets->GetScreenMotionVectorsSRV()->GetTexture())
            return false;
        for (size_t Previous = 0; Previous < Index; ++Previous)
            if (pView->GetTexture() == Outputs[Previous]->GetTexture())
                return false;
    }
    // BUILD/FILL and prepare access stable planes through UAVs. An explicit UAV
    // dependency is needed even when their tracked state does not change.
    if ((pContext->GetDesc().QueueType & COMMAND_QUEUE_TYPE_PRIMARY_MASK) == COMMAND_QUEUE_TYPE_GRAPHICS)
        pContext->SetRenderTargets(0, nullptr, nullptr, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    const RTXPTRenderTargets& Targets            = *Attribs.pRenderTargets;
    StateTransitionDesc       ProducerBarriers[] = {
        {Targets.GetStableRadianceUAV()->GetTexture(), RESOURCE_STATE_UNKNOWN, RESOURCE_STATE_UNORDERED_ACCESS, STATE_TRANSITION_FLAG_UPDATE_STATE},
        {Targets.GetDenoisingLayersHeaderUAV()->GetTexture(), RESOURCE_STATE_UNKNOWN, RESOURCE_STATE_UNORDERED_ACCESS, STATE_TRANSITION_FLAG_UPDATE_STATE},
        {Targets.GetDenoisingLayersBuffer(), RESOURCE_STATE_UNKNOWN, RESOURCE_STATE_UNORDERED_ACCESS, STATE_TRANSITION_FLAG_UPDATE_STATE}};
    pContext->TransitionResourceStates(3, ProducerBarriers);
    if (!DispatchPass(pContext, RTXPTPostProcessPassId::DLSSRRDenoiserPrepareInputs, Attribs))
        return false;
    std::array<StateTransitionDesc, 7> ConsumerBarriers;
    for (size_t Index = 0; Index < Outputs.size(); ++Index)
        ConsumerBarriers[Index] = StateTransitionDesc{Outputs[Index]->GetTexture(), RESOURCE_STATE_UNORDERED_ACCESS,
                                                      RESOURCE_STATE_SHADER_RESOURCE, STATE_TRANSITION_FLAG_UPDATE_STATE};
    pContext->TransitionResourceStates(static_cast<Uint32>(ConsumerBarriers.size()), ConsumerBarriers.data());
    // Do not keep resized/mode-specific textures alive through cached bindings.
    auto* SRB = m_Passes[static_cast<size_t>(RTXPTPostProcessPassId::DLSSRRDenoiserPrepareInputs)].SRB.RawPtr();
    for (const char* Name : {"t_Depth", "t_MotionVectors", "u_OutputColor", "u_RRDiffuseAlbedo", "u_RRSpecAlbedo",
                             "u_RRNormalsAndRoughness", "u_RRDepth", "u_RRMotionVectors", "u_RRSpecMotionVectors", "t_SpecularHitT", "u_StableRadiance",
                             "u_DenoisingLayersHeader", "u_DenoisingLayersBuffer"})
        if (auto* Variable = SRB->GetVariableByName(SHADER_TYPE_COMPUTE, Name))
            Variable->Set(nullptr);
    return true;
}

bool RTXPTPostProcessPass::RunDLSSRRDenoiserPrepareInputs(IDeviceContext* pContext, const RTXPTRenderTargets& RenderTargets)
{
    if (!RenderTargets.HasRayReconstructionRenderTargets())
        return false;
    RTXPTDenoiserPostProcessAttribs Attribs;
    Attribs.pRenderTargets            = &RenderTargets;
    Attribs.pMergeOutputUAV           = RenderTargets.GetOutputColorUAV();
    Attribs.pRRDiffuseAlbedoUAV       = RenderTargets.GetRRDiffuseAlbedoUAV();
    Attribs.pRRSpecAlbedoUAV          = RenderTargets.GetRRSpecAlbedoUAV();
    Attribs.pRRNormalsAndRoughnessUAV = RenderTargets.GetRRNormalsAndRoughnessUAV();
    Attribs.pRRDepthUAV               = RenderTargets.GetRRDepthUAV();
    Attribs.pRRMotionVectorsUAV       = RenderTargets.GetRRMotionVectorsUAV();
    return RunDLSSRRDenoiserPrepareInputs(pContext, Attribs);
}

} // namespace Diligent
