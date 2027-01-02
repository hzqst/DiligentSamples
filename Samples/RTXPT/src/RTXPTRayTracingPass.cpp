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

#include "RTXPTRayTracingPass.hpp"
#include "RTXPTRenderTargets.hpp"
#include "RTXPTMaterialSamplerSignature.hpp"
#include "RTXPTShaderSource.hpp"
#include "RTXPTPipelineStateCache.hpp"
#include "DebugUtilities.hpp"
#include "RTXPTFrameConstants.hpp"
#include "RTXPTSceneFrame.hpp"

#include "GraphicsTypesX.hpp"
#include "MapHelper.hpp"
#include "RenderStateCache.h"
#include "ShaderMacroHelper.hpp"
#include "StringTools.h"

#include "AsyncPrefix.hpp"

#include <algorithm>
#include <cstring>

namespace Diligent
{

namespace
{

const char* GetVariantName(RTXPTPathTraceVariant Variant)
{
    switch (Variant)
    {
        case RTXPTPathTraceVariant::Reference: return "Reference";
        case RTXPTPathTraceVariant::BuildDenoisingLayers: return "BuildDenoisingLayers";
        case RTXPTPathTraceVariant::FillDenoisingLayers: return "FillDenoisingLayers";
        case RTXPTPathTraceVariant::SharcTrain: return "SharcTrain";
        case RTXPTPathTraceVariant::SharcFill: return "SharcFill";
        default: return "Unknown";
    }
}

int GetVariantModeMacro(RTXPTPathTraceVariant Variant)
{
    switch (Variant)
    {
        case RTXPTPathTraceVariant::Reference: return 0;
        case RTXPTPathTraceVariant::BuildDenoisingLayers: return 1;
        case RTXPTPathTraceVariant::FillDenoisingLayers: return 2;
        case RTXPTPathTraceVariant::SharcFill: return 2;
        default: return 0;
    }
}

constexpr Uint32 kRTXPTPrimaryRayIndex    = 0;
constexpr Uint32 kRTXPTVisibilityRayIndex = 1;

size_t GetVariantIndex(RTXPTPathTraceVariant Variant)
{
    return static_cast<size_t>(Variant);
}

// Resources set per dispatch. Every other resource is mutable: Bind creates new resource bindings when one changes.
constexpr const char* kDynamicResourceNames[] = {
    "u_SubSamplingPixelList", "cbSharc", "u_SharcHash", "u_SharcAccumulation", "u_SharcResolved", "u_SharcPathState",
    "u_Output", "u_ScreenMotionVectors", "u_OutputColor", "u_Depth", "u_MotionVectors", "u_Throughput", "u_SpecularHitT",
    "u_StableRadiance", "u_DenoisingLayersHeader", "u_DenoisingLayersBuffer", "u_SunDirectLighting", "u_SunHitDistance",
    "u_EffectRadiance", "t_DisplayExposure"};

// None of these buffers is USAGE_DYNAMIC, so they need no dynamic offsets, whose Vulkan descriptors are limited.
constexpr const char* kNoDynamicBufferNames[] = {
    "t_PTMaterialData", "t_SubInstanceData", "t_CelshadeData", "t_VertexBuffer", "t_SkinnedVertexBuffer", "t_Directions", "t_Lights", "t_LightsEx",
    "t_LightingControl", "t_LightProxyCounters", "t_LightSamplingProxies", "t_LocalSamplingBuffer", "t_EffectData",
    "t_EntityLightData"};

// HLSL declares the index buffer as Buffer<uint>, which reflection reports as a plain buffer SRV.
constexpr char kIndexBufferName[] = "t_IndexBuffer";

template <size_t NameCount>
bool ContainsName(const char* const (&Names)[NameCount], const char* Name)
{
    return std::any_of(std::begin(Names), std::end(Names), [Name](const char* Entry) { return SafeStrEqual(Entry, Name); });
}

// Declares every resource the shaders reflect, apart from the shared material samplers, for the stages of the
// shaders that reflect it. A variable of the signature therefore exists only in a stage whose shader uses it.
void CreatePassSignature(IRenderDevice* pDevice, const std::vector<IShader*>& Shaders, IPipelineResourceSignature** ppSignature)
{
    std::vector<PipelineResourceDesc> Resources;
    for (IShader* pShader : Shaders)
    {
        const SHADER_TYPE Stage = pShader->GetDesc().ShaderType;
        for (Uint32 i = 0; i < pShader->GetResourceCount(); ++i)
        {
            ShaderResourceDesc Reflected;
            pShader->GetResourceDesc(i, Reflected);
            if (SafeStrEqual(Reflected.Name, kRTXPTMaterialSamplersName))
                continue;

            const auto Declared = std::find_if(Resources.begin(), Resources.end(), [&](const PipelineResourceDesc& Resource) {
                return SafeStrEqual(Resource.Name, Reflected.Name);
            });
            if (Declared != Resources.end())
            {
                if (Declared->ResourceType != Reflected.Type || Declared->ArraySize != Reflected.ArraySize)
                {
                    LOG_ERROR_MESSAGE("RTXPT path trace stages declare different resources named ", Reflected.Name);
                    return;
                }
                Declared->ShaderStages |= Stage;
                continue;
            }

            PIPELINE_RESOURCE_FLAGS Flags = PIPELINE_RESOURCE_FLAG_NONE;
            if (ContainsName(kNoDynamicBufferNames, Reflected.Name))
                Flags |= PIPELINE_RESOURCE_FLAG_NO_DYNAMIC_BUFFERS;
            if (SafeStrEqual(Reflected.Name, kIndexBufferName))
                Flags |= PIPELINE_RESOURCE_FLAG_FORMATTED_BUFFER;
            const SHADER_RESOURCE_VARIABLE_TYPE VarType = ContainsName(kDynamicResourceNames, Reflected.Name) ?
                SHADER_RESOURCE_VARIABLE_TYPE_DYNAMIC :
                SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE;
            Resources.emplace_back(Stage, Reflected.Name, Reflected.ArraySize, Reflected.Type, VarType, Flags);
        }
    }

    PipelineResourceSignatureDesc Desc;
    Desc.Name         = "RTXPT path trace resources";
    Desc.Resources    = Resources.data();
    Desc.NumResources = static_cast<Uint32>(Resources.size());
    Desc.BindingIndex = 0;
    pDevice->CreatePipelineResourceSignature(Desc, ppSignature);
}

} // namespace

void RTXPTRayTracingPass::Reset()
{
    for (VariantState& State : m_Variants)
    {
        State.Signature.Release();
        State.PSO.Release();
        State.SRB.Release();
        State.SBT.Release();
        State.Stats = {};
    }
    m_MiniConstantsCB.Release();
    m_FrameConstants.Release();
    m_UnitExposure.Release();
    m_IndexBufferView.Release();
    m_IndexBuffer.Release();
    m_MaterialSamplerSignature.Release();
    m_MaterialSamplerSRB.Release();
    m_Bound       = {};
    m_HasBindings = false;
    m_BoundTextures.clear();
    m_IndexValueType      = VT_UNDEFINED;
    m_UseAnyHitTextures   = false;
    m_UseHitObject        = false;
    m_UseInlineVisibility = false;
    m_Stats               = {};
}

void RTXPTRayTracingPass::UnbindSharcBuffers()
{
    for (auto Variant : {RTXPTPathTraceVariant::SharcTrain, RTXPTPathTraceVariant::SharcFill})
    {
        auto& State = m_Variants[GetVariantIndex(Variant)];
        if (!State.SRB) continue;
        for (auto Stage : {SHADER_TYPE_RAY_GEN, SHADER_TYPE_RAY_MISS, SHADER_TYPE_RAY_CLOSEST_HIT})
            for (const char* Name : {"cbSharc", "u_SharcHash", "u_SharcAccumulation", "u_SharcResolved", "u_SharcPathState"})
                if (auto* Var = State.SRB->GetVariableByName(Stage, Name)) Var->Set(nullptr);
    }
}

bool RTXPTRayTracingPass::Initialize(IRenderDevice* pDevice, IDeviceContext* pContext, const RTXPTRayTracingPassCreateInfo& CreateInfo)
{
    Reset();

    m_Stats.NEECandidateSamples = CreateInfo.NEECandidateSamples;
    m_Stats.NEEFullSamples      = CreateInfo.NEEFullSamples;

    if (pDevice == nullptr || pContext == nullptr || CreateInfo.pEngineFactory == nullptr)
    {
        DEV_ERROR("RTXPT path tracer requires device, context, and engine factory");
        return false;
    }

    if (!CreateInfo.RayTracingSupported)
    {
        DEV_ERROR("RTXPT reference path tracer requires ray tracing support");
        return false;
    }

    if (!CreateInfo.StandaloneRTShadersSupported)
    {
        DEV_ERROR("RTXPT reference path tracer requires standalone ray tracing shader support");
        return false;
    }

    if (CreateInfo.pFrameConstants == nullptr)
    {
        DEV_ERROR("RTXPT reference path tracer requires frame constants");
        return false;
    }
    m_FrameConstants        = CreateInfo.pFrameConstants;
    m_HybridDenoisingLayers = CreateInfo.HybridDenoisingLayers;

    if (CreateInfo.IndexValueType != VT_UINT16 && CreateInfo.IndexValueType != VT_UINT32)
    {
        LOG_ERROR_MESSAGE("Reference path tracer requires VT_UINT16 or VT_UINT32 indices");
        return false;
    }

    if (CreateInfo.MaterialTextureCount == 0 || CreateInfo.pMaterialSamplerSignature == nullptr)
    {
        LOG_ERROR_MESSAGE("RTXPT path tracer requires a non-empty material texture table and a material sampler signature");
        return false;
    }
    m_MaterialSamplerSignature = CreateInfo.pMaterialSamplerSignature;

    const bool UseAnyHit           = CreateInfo.EnableAnyHit;
    const bool UseInlineVisibility = CreateInfo.EnableInlineVisibility &&
        (pDevice->GetAdapterInfo().RayTracing.CapFlags & RAY_TRACING_CAP_FLAG_INLINE_RAY_TRACING) != 0;
    const auto& DeviceInfo        = pDevice->GetDeviceInfo();
    const bool  SupportsHitObject = DeviceInfo.Type == RENDER_DEVICE_TYPE_D3D12 &&
        DeviceInfo.MaxShaderVersion.HLSL >= ShaderVersion{6, 9};
    const bool UseHitObject     = CreateInfo.EnableHitObject && SupportsHitObject;
    const bool UseThreadReorder = UseHitObject && CreateInfo.EnableThreadReorder;
    const bool UseEffects       = CreateInfo.EnableEffects && IsRTXPTEffectsSupported(pDevice);
    const bool UseSkyOccluders  = CreateInfo.EnableSkyOccluders && IsRTXPTSkyOccludersSupported(pDevice);
    LOG_INFO_MESSAGE("RTXPT scatter rays: ", UseHitObject ? (UseThreadReorder ? "HitObject + reorder" : "HitObject") : "TraceRay");

    m_IndexValueType      = CreateInfo.IndexValueType;
    m_UseAnyHitTextures   = UseAnyHit && (!UseHitObject || !UseInlineVisibility);
    m_UseHitObject        = UseHitObject;
    m_UseInlineVisibility = UseInlineVisibility;
    m_UseEffects          = UseEffects;

    BufferDesc MiniCBDesc;
    MiniCBDesc.ImmediateContextMask = kRTXPTImmediateContextMask;
    MiniCBDesc.Name                 = "RTXPT SampleMiniConstants";
    MiniCBDesc.Size                 = sizeof(SampleMiniConstants);
    MiniCBDesc.BindFlags            = BIND_UNIFORM_BUFFER;
    MiniCBDesc.Usage                = USAGE_DYNAMIC;
    MiniCBDesc.CPUAccessFlags       = CPU_ACCESS_WRITE;
    pDevice->CreateBuffer(MiniCBDesc, nullptr, &m_MiniConstantsCB);
    if (!m_MiniConstantsCB)
    {
        DEV_ERROR("Failed to create RTXPT SampleMiniConstants buffer");
        return false;
    }

    TextureDesc ExposureDesc;
    ExposureDesc.Name                 = "RTXPT unit exposure";
    ExposureDesc.Type                 = RESOURCE_DIM_TEX_2D;
    ExposureDesc.Width                = 1;
    ExposureDesc.Height               = 1;
    ExposureDesc.Format               = TEX_FORMAT_R32_FLOAT;
    ExposureDesc.Usage                = USAGE_IMMUTABLE;
    ExposureDesc.BindFlags            = BIND_SHADER_RESOURCE;
    ExposureDesc.ImmediateContextMask = kRTXPTImmediateContextMask;
    const float       UnitExposure    = 1.0f;
    TextureSubResData UnitExposureTexel{&UnitExposure, sizeof(UnitExposure)};
    TextureData       UnitExposureData{&UnitExposureTexel, 1};
    pDevice->CreateTexture(ExposureDesc, &UnitExposureData, &m_UnitExposure);
    if (!m_UnitExposure)
    {
        DEV_ERROR("Failed to create RTXPT unit exposure texture");
        return false;
    }

    RefCntAutoPtr<IShaderSourceInputStreamFactory> pShaderSourceFactory;
    CreateRTXPTShaderSourceFactory(CreateInfo.pEngineFactory, "shaders;shaders/PathTracer;shaders/SHARC;" RTXPT_SHARC_SHADER_DIR, &pShaderSourceFactory);
    if (!pShaderSourceFactory)
    {
        DEV_ERROR("Failed to create RTXPT shader source factory");
        return false;
    }

    m_Stats.MaterialTextureCount = CreateInfo.MaterialTextureCount;
    m_Stats.MaterialSamplerCount = GetRTXPTMaterialSamplerCount(CreateInfo.pMaterialSamplerSignature);

    auto CreateVariant = [&](RTXPTPathTraceVariant Variant) {
        VariantState& State = m_Variants[GetVariantIndex(Variant)];

        ShaderCreateInfo ShaderCI;
        ShaderCI.Desc.UseCombinedTextureSamplers = false;
        ShaderCI.SourceLanguage                  = SHADER_SOURCE_LANGUAGE_HLSL;
        ShaderCI.ShaderCompiler                  = SHADER_COMPILER_DXC;
        ShaderCI.CompileFlags                    = SHADER_COMPILE_FLAG_PACK_MATRIX_ROW_MAJOR;
        const bool SharcVariant                  = Variant == RTXPTPathTraceVariant::SharcTrain || Variant == RTXPTPathTraceVariant::SharcFill;
        if (CreateInfo.UseFp16Types || SharcVariant)
            ShaderCI.CompileFlags |= SHADER_COMPILE_FLAG_ENABLE_16BIT_TYPES;
        ShaderCI.ShaderOptimizationLevel = SHADER_OPTIMIZATION_LEVEL_3;
        ShaderCI.HLSLVersion             = SupportsHitObject ? ShaderVersion{6, 9} : ShaderVersion{6, 5};
        if (SharcVariant && !SupportsHitObject) ShaderCI.HLSLVersion = {6, 6};
        ShaderCI.pShaderSourceStreamFactory = pShaderSourceFactory;

        ShaderMacroHelper Macros;
        Macros.Add("RTXPT_HYBRID_DENOISING_LAYERS", m_HybridDenoisingLayers ? 1 : 0);
        Macros.Add("RTXPT_SHARC_TRAIN", Variant == RTXPTPathTraceVariant::SharcTrain ? 1 : 0);
        Macros.Add("RTXPT_SHARC_CONSUME", Variant == RTXPTPathTraceVariant::SharcFill ? 1 : 0);
        Macros.Add("USE_DX_HIT_OBJECT_EXTENSION", UseHitObject ? 1 : 0);
        Macros.Add("USE_DX_MAYBE_REORDER_THREADS", UseThreadReorder ? 1 : 0);
        Macros.Add("RTXPT_LP_TYPES_USE_16BIT_PRECISION", CreateInfo.UseFp16Types ? 1 : 0);
        Macros.Add("PATH_TRACER_MODE", GetVariantModeMacro(Variant));
        Macros.Add("RTXPT_NEE_TOTAL_CANDIDATE_SAMPLE_COUNT", CreateInfo.NEECandidateSamples);
        Macros.Add("RTXPT_NEE_FULL_SAMPLE_COUNT", CreateInfo.NEEFullSamples);
        Macros.Add("RTXPT_USE_APPROXIMATE_MIS", CreateInfo.NEEMISType == 2 || (CreateInfo.NEEMISType == 1 && Variant != RTXPTPathTraceVariant::Reference) ? 1 : 0);
        Macros.Add("RTXPT_USE_INLINE_VISIBILITY", UseInlineVisibility ? 1 : 0);
        Macros.Add("RTXPT_ENABLE_EFFECTS", UseEffects ? 1 : 0);
        Macros.Add("RTXPT_ENABLE_SKY_OCCLUDERS", UseSkyOccluders ? 1 : 0);
        Macros.Add("RTXPT_INDEX_BUFFER_UINT16", CreateInfo.IndexValueType == VT_UINT16 ? 1 : 0);
        Macros.Add("MATERIAL_TEXTURE_COUNT", static_cast<int>(CreateInfo.MaterialTextureCount));
        Macros.Add("MATERIAL_SAMPLER_COUNT", static_cast<int>(m_Stats.MaterialSamplerCount));
        Macros.Add("RTXPT_ENABLE_LOW_DISCREPANCY_SAMPLER_FOR_BSDF", CreateInfo.EnableLDSamplerForBSDF ? 1 : 0);
        ShaderCI.Macros = Macros;

        RefCntAutoPtr<IShader> pRayGen;
        ShaderCI.Desc.ShaderType = SHADER_TYPE_RAY_GEN;
        ShaderCI.Desc.Name       = "RTXPT path trace raygen";
        ShaderCI.FilePath        = "PathTracer/PathTracerSample.rgen";
        ShaderCI.EntryPoint      = "main";
        CreateInfo.pStateCache->CreateShader(ShaderCI, &pRayGen);

        RefCntAutoPtr<IShader> pMiss;
        if (!UseHitObject)
        {
            ShaderCI.Desc.ShaderType = SHADER_TYPE_RAY_MISS;
            ShaderCI.Desc.Name       = "RTXPT path trace miss";
            ShaderCI.FilePath        = "PathTracer/PathTracerMiss.rmiss";
            ShaderCI.EntryPoint      = "main";
            CreateInfo.pStateCache->CreateShader(ShaderCI, &pMiss);
        }

        RefCntAutoPtr<IShader> pVisibilityMiss;
        if (!UseInlineVisibility)
        {
            ShaderCI.Desc.ShaderType = SHADER_TYPE_RAY_MISS;
            ShaderCI.Desc.Name       = "RTXPT path trace visibility miss";
            ShaderCI.FilePath        = "PathTracer/PathTracerVisibilityMiss.rmiss";
            ShaderCI.EntryPoint      = "main";
            CreateInfo.pStateCache->CreateShader(ShaderCI, &pVisibilityMiss);
        }

        RefCntAutoPtr<IShader> pClosestHit;
        ShaderCI.Desc.ShaderType = SHADER_TYPE_RAY_CLOSEST_HIT;
        ShaderCI.Desc.Name       = "RTXPT path trace closest hit";
        ShaderCI.FilePath        = "PathTracer/PathTracerClosestHit.rchit";
        ShaderCI.EntryPoint      = "main";
        CreateInfo.pStateCache->CreateShader(ShaderCI, &pClosestHit);

        RefCntAutoPtr<IShader> pVisibilityClosestHit;
        if (!UseInlineVisibility)
        {
            // Visibility rays skip closest-hit, but Diligent requires a non-null shader in each triangle group.
            // A distinct no-op also avoids duplicate serialization of the primary shader by the state cache.
            ShaderCI.Desc.Name = "RTXPT visibility closest hit";
            ShaderCI.FilePath  = "PathTracer/PathTracerVisibilityClosestHit.rchit";
            CreateInfo.pStateCache->CreateShader(ShaderCI, &pVisibilityClosestHit);
            if (!pVisibilityClosestHit)
                return false;
        }

        RefCntAutoPtr<IShader> pAnyHit;
        RefCntAutoPtr<IShader> pVisibilityAnyHit;
        if (UseAnyHit)
        {
            ShaderCI.Desc.ShaderType = SHADER_TYPE_RAY_ANY_HIT;
            ShaderCI.Desc.Name       = "RTXPT path trace any hit";
            ShaderCI.FilePath        = "PathTracer/PathTracerAnyHit.rahit";
            ShaderCI.EntryPoint      = "main";
            if (!UseHitObject)
                CreateInfo.pStateCache->CreateShader(ShaderCI, &pAnyHit);
            if (!UseInlineVisibility)
            {
                ShaderCI.Desc.Name  = "RTXPT visibility any hit";
                ShaderCI.EntryPoint = "VisibilityMain";
                Macros.Add("RTXPT_VISIBILITY_ANY_HIT", 1);
                ShaderCI.Macros = Macros;
                CreateInfo.pStateCache->CreateShader(ShaderCI, &pVisibilityAnyHit);
            }
        }

        const bool VisibilityShadersReady = UseInlineVisibility || (pVisibilityMiss && (!UseAnyHit || pVisibilityAnyHit));
        VERIFY(pRayGen && (UseHitObject || pMiss) && VisibilityShadersReady && pClosestHit && (UseHitObject || !UseAnyHit || pAnyHit),
               "Failed to create RTXPT path tracing shaders");
        if (!pRayGen || (!UseHitObject && !pMiss) || !VisibilityShadersReady || !pClosestHit || (!UseHitObject && UseAnyHit && !pAnyHit))
        {
            DEV_ERROR("Failed to create RTXPT path tracing shaders for variant: ", GetVariantName(Variant));
            return false;
        }

        RayTracingPipelineStateCreateInfoX PSOCreateInfo;
        PSOCreateInfo.PSODesc.Name                 = "RTXPT path trace RT PSO";
        PSOCreateInfo.PSODesc.PipelineType         = PIPELINE_TYPE_RAY_TRACING;
        PSOCreateInfo.PSODesc.ImmediateContextMask = kRTXPTImmediateContextMask;
        PSOCreateInfo.AddGeneralShader("Main", pRayGen);
        if (!UseHitObject)
            PSOCreateInfo.AddGeneralShader("PrimaryMiss", pMiss);
        if (!UseInlineVisibility)
        {
            PSOCreateInfo.AddGeneralShader("VisibilityMiss", pVisibilityMiss);
            PSOCreateInfo.AddTriangleHitShader("VisibilityHit", pVisibilityClosestHit, pVisibilityAnyHit);
        }
        if (UseAnyHit && !UseHitObject)
            PSOCreateInfo.AddTriangleHitShader("PrimaryHit", pClosestHit, pAnyHit);
        else
            PSOCreateInfo.AddTriangleHitShader("PrimaryHit", pClosestHit);
        const bool TracesVisibilityFromHit =
            Variant == RTXPTPathTraceVariant::Reference ||
            Variant == RTXPTPathTraceVariant::FillDenoisingLayers || SharcVariant;
        PSOCreateInfo.RayTracingPipeline.MaxRecursionDepth =
            TracesVisibilityFromHit && !UseInlineVisibility ? 2 : 1;
        PSOCreateInfo.RayTracingPipeline.ShaderRecordSize = 0;
        PSOCreateInfo.MaxAttributeSize                    = static_cast<Uint32>(sizeof(float) * 2);
        PSOCreateInfo.MaxPayloadSize                      = static_cast<Uint32>(sizeof(float) *
                                                           (Variant == RTXPTPathTraceVariant::BuildDenoisingLayers ? 24 : 20));

        std::vector<IShader*> Shaders;
        for (IShader* pShader : {pRayGen.RawPtr(), pMiss.RawPtr(), pVisibilityMiss.RawPtr(), pClosestHit.RawPtr(),
                                 pVisibilityClosestHit.RawPtr(), pAnyHit.RawPtr(), pVisibilityAnyHit.RawPtr()})
        {
            if (pShader != nullptr)
                Shaders.push_back(pShader);
        }
        CreatePassSignature(pDevice, Shaders, &State.Signature);
        if (!State.Signature)
        {
            DEV_ERROR("Failed to create RTXPT path trace resource signature for variant: ", GetVariantName(Variant));
            return false;
        }
        PSOCreateInfo.AddSignature(State.Signature);
        PSOCreateInfo.AddSignature(CreateInfo.pMaterialSamplerSignature);

        PSOCreateInfo.pPSOCache = SelectRTXPTPipelineStateCache(pDevice, PSOCreateInfo, CreateInfo.pPSOCache);
        CreateInfo.pStateCache->CreateRayTracingPipelineState(PSOCreateInfo, &State.PSO);
        VERIFY(State.PSO, "Failed to create RTXPT path trace RT PSO");
        if (!State.PSO)
        {
            DEV_ERROR("Failed to create RTXPT path trace RT PSO for variant: ", GetVariantName(Variant));
            return false;
        }

        ShaderBindingTableDesc SBTDesc;
        SBTDesc.Name = "RTXPT path trace SBT";
        SBTDesc.pPSO = State.PSO;
        pDevice->CreateSBT(SBTDesc, &State.SBT);
        VERIFY(State.SBT, "Failed to create RTXPT path trace SBT");
        if (!State.SBT)
        {
            DEV_ERROR("Failed to create RTXPT path trace SBT for variant: ", GetVariantName(Variant));
            return false;
        }

        // Hit groups follow the instances of each TLAS build and are bound by Bind.
        State.SBT->BindRayGenShader("Main");
        if (!UseHitObject || !UseInlineVisibility)
            State.SBT->BindMissShader(UseHitObject ? nullptr : "PrimaryMiss", kRTXPTPrimaryRayIndex);
        if (!UseInlineVisibility)
            State.SBT->BindMissShader("VisibilityMiss", kRTXPTVisibilityRayIndex);

        State.Stats.Ready = true;
        return true;
    };

    const RTXPTPathTraceVariant Variants[] =
        {
            RTXPTPathTraceVariant::Reference,
            RTXPTPathTraceVariant::BuildDenoisingLayers,
            RTXPTPathTraceVariant::FillDenoisingLayers,
        };
    for (RTXPTPathTraceVariant Variant : Variants)
    {
        if (!CreateVariant(Variant))
        {
            Reset();
            return false;
        }
    }

    if (CreateInfo.EnableSharc && (!CreateVariant(RTXPTPathTraceVariant::SharcTrain) || !CreateVariant(RTXPTPathTraceVariant::SharcFill)))
        return false;

    m_Stats.AnyHitEnabled           = UseAnyHit;
    m_Stats.InlineVisibilityEnabled = UseInlineVisibility;
    m_Stats.EffectsEnabled          = UseEffects;
    LOG_INFO_MESSAGE("RTXPT visibility rays: ", UseInlineVisibility ? "inline RayQuery" : "TraceRay");
    m_Stats.Ready = true;
    return true;
}

bool RTXPTRayTracingPass::Bind(IDeviceContext* pContext, const RTXPTRayTracingBindings& Bindings)
{
    if (!m_Stats.Ready || pContext == nullptr)
    {
        DEV_ERROR("RTXPT path tracer must be initialized before binding resources");
        return false;
    }
    if (Bindings.pTLAS == nullptr || Bindings.pMaterialBuffer == nullptr || Bindings.pSubInstanceBuffer == nullptr ||
        Bindings.pVertexBuffer == nullptr || Bindings.pSkinnedVertexBuffer == nullptr || Bindings.pIndexBuffer == nullptr)
    {
        DEV_ERROR("RTXPT path tracer requires a TLAS and the material, sub-instance, vertex, skinned vertex and index buffers");
        return false;
    }
    if (Bindings.pMaterialTextures == nullptr || Bindings.MaterialTextureCount != m_Stats.MaterialTextureCount)
    {
        DEV_ERROR("RTXPT path tracer was compiled for ", m_Stats.MaterialTextureCount, " material textures, but ",
                  Bindings.MaterialTextureCount, " are bound");
        return false;
    }

    if (Bindings.pMaterialSamplerSRB == nullptr ||
        Bindings.pMaterialSamplerSRB->GetPipelineResourceSignature() != m_MaterialSamplerSignature)
    {
        DEV_ERROR("RTXPT path tracer requires a binding of the material sampler signature it was compiled for");
        return false;
    }

    const Uint32 TextureCount  = Bindings.MaterialTextureCount;
    const bool   TexturesEqual = std::equal(m_BoundTextures.begin(), m_BoundTextures.end(),
                                          Bindings.pMaterialTextures, Bindings.pMaterialTextures + TextureCount);
    // Compare resource identities without structure padding. The texture table is compared above; the material
    // samplers have a binding of their own, and TLASBuildIndex only controls the shader binding table refresh below.
    const bool ObjectsEqual = m_HasBindings && TexturesEqual &&
        Bindings.pTLAS == m_Bound.pTLAS &&
        Bindings.pMaterialBuffer == m_Bound.pMaterialBuffer &&
        Bindings.pSubInstanceBuffer == m_Bound.pSubInstanceBuffer &&
        Bindings.pCelshadeBuffer == m_Bound.pCelshadeBuffer &&
        Bindings.pVertexBuffer == m_Bound.pVertexBuffer &&
        Bindings.pSkinnedVertexBuffer == m_Bound.pSkinnedVertexBuffer &&
        Bindings.pDirectionBuffer == m_Bound.pDirectionBuffer &&
        Bindings.pIndexBuffer == m_Bound.pIndexBuffer &&
        Bindings.MaterialTextureCount == m_Bound.MaterialTextureCount &&
        Bindings.pLightBuffer == m_Bound.pLightBuffer &&
        Bindings.pLightExBuffer == m_Bound.pLightExBuffer &&
        Bindings.pLightingControlBuffer == m_Bound.pLightingControlBuffer &&
        Bindings.pLightProxyCounters == m_Bound.pLightProxyCounters &&
        Bindings.pLightSamplingProxies == m_Bound.pLightSamplingProxies &&
        Bindings.pLocalSamplingBuffer == m_Bound.pLocalSamplingBuffer &&
        Bindings.pEnvironmentLightLookup == m_Bound.pEnvironmentLightLookup &&
        Bindings.pFeedbackTotalWeightUAV == m_Bound.pFeedbackTotalWeightUAV &&
        Bindings.pFeedbackCandidatesUAV == m_Bound.pFeedbackCandidatesUAV &&
        Bindings.pEnvironmentMapSRV == m_Bound.pEnvironmentMapSRV &&
        Bindings.pEnvironmentImportanceMapSRV == m_Bound.pEnvironmentImportanceMapSRV &&
        Bindings.pEnvironmentRadianceMapSRV == m_Bound.pEnvironmentRadianceMapSRV &&
        Bindings.pEnvironmentSampler == m_Bound.pEnvironmentSampler &&
        Bindings.pEnvironmentImportanceSampler == m_Bound.pEnvironmentImportanceSampler &&
        Bindings.pEffectTLAS == m_Bound.pEffectTLAS &&
        Bindings.pEffectBuffer == m_Bound.pEffectBuffer &&
        Bindings.pEntityLightBuffer == m_Bound.pEntityLightBuffer &&
        Bindings.pSkyTLAS == m_Bound.pSkyTLAS &&
        Bindings.pBehindSkyTLAS == m_Bound.pBehindSkyTLAS;

    if (!ObjectsEqual && !CreateBindings(Bindings))
    {
        m_HasBindings = false;
        return false;
    }

    if (!ObjectsEqual || Bindings.TLASBuildIndex != m_Bound.TLASBuildIndex)
    {
        // The hit groups follow the instances and geometries of this TLAS build.
        for (VariantState& State : m_Variants)
        {
            if (!State.Stats.Ready)
                continue;
            State.SBT->ResetHitGroups();
            State.SBT->BindHitGroupForTLAS(Bindings.pTLAS, kRTXPTPrimaryRayIndex, "PrimaryHit");
            // The shared TLAS keeps a two-ray stride even when visibility uses RayQuery.
            // Explicitly bind its unused slot so SBT validation sees a complete table.
            State.SBT->BindHitGroupForTLAS(Bindings.pTLAS, kRTXPTVisibilityRayIndex, m_UseInlineVisibility ? nullptr : "VisibilityHit");
            pContext->UpdateSBT(State.SBT);
        }
        ++m_Stats.SBTRefreshCount;
    }

    m_Bound                     = Bindings;
    m_Bound.pMaterialTextures   = nullptr;
    m_Bound.pMaterialSamplerSRB = nullptr;
    m_BoundTextures.assign(Bindings.pMaterialTextures, Bindings.pMaterialTextures + TextureCount);
    m_MaterialSamplerSRB = Bindings.pMaterialSamplerSRB;
    m_HasBindings        = true;
    return true;
}

bool RTXPTRayTracingPass::CreateBindings(const RTXPTRayTracingBindings& Bindings)
{
    if (m_IndexBuffer != Bindings.pIndexBuffer)
    {
        // Index buffers are BUFFER_MODE_FORMATTED without a pre-created typed view; HLSL declares Buffer<uint>.
        m_IndexBufferView.Release();
        m_IndexBuffer = Bindings.pIndexBuffer;
        BufferViewDesc IndexViewDesc;
        IndexViewDesc.Name                 = "RTXPT reference index buffer SRV";
        IndexViewDesc.ViewType             = BUFFER_VIEW_SHADER_RESOURCE;
        IndexViewDesc.Format.ValueType     = m_IndexValueType;
        IndexViewDesc.Format.NumComponents = 1;
        IndexViewDesc.Format.IsNormalized  = false;
        Bindings.pIndexBuffer->CreateView(IndexViewDesc, &m_IndexBufferView);
        if (!m_IndexBufferView)
        {
            m_IndexBuffer.Release();
            DEV_ERROR("Failed to create RTXPT index buffer view");
            return false;
        }
    }

    auto BufferSRV = [](IBuffer* pBuffer) -> IDeviceObject* {
        return pBuffer != nullptr ? pBuffer->GetDefaultView(BUFFER_VIEW_SHADER_RESOURCE) : nullptr;
    };
    struct Resource
    {
        const char*    Name;
        IDeviceObject* pObject;
        bool           Required;
    };
    const Resource Resources[] = {
        //Cached PSOs are shared by views. Recreated SRBs must bind this view's constants, not inherit the last
        //view that initialized the PSO's static variables. FILL may optimize the mini constants out.
        {"g_Const", m_FrameConstants, true},
        {"g_MiniConst", m_MiniConstantsCB, false},
        {"t_SceneBVH", Bindings.pTLAS, true},
        {"t_PTMaterialData", BufferSRV(Bindings.pMaterialBuffer), true},
        {"t_SubInstanceData", BufferSRV(Bindings.pSubInstanceBuffer), true},
        {"t_CelshadeData", BufferSRV(Bindings.pCelshadeBuffer), false},
        {"t_VertexBuffer", BufferSRV(Bindings.pVertexBuffer), true},
        {"t_SkinnedVertexBuffer", BufferSRV(Bindings.pSkinnedVertexBuffer), true},
        {"t_Directions", BufferSRV(Bindings.pDirectionBuffer), false},
        {"t_IndexBuffer", m_IndexBufferView, true},
        {"t_Lights", BufferSRV(Bindings.pLightBuffer), false},
        {"t_LightsEx", BufferSRV(Bindings.pLightExBuffer), false},
        {"t_LightingControl", BufferSRV(Bindings.pLightingControlBuffer), false},
        {"t_LightProxyCounters", BufferSRV(Bindings.pLightProxyCounters), false},
        {"t_LightSamplingProxies", BufferSRV(Bindings.pLightSamplingProxies), false},
        {"t_LocalSamplingBuffer", BufferSRV(Bindings.pLocalSamplingBuffer), false},
        {"u_FeedbackTotalWeight", Bindings.pFeedbackTotalWeightUAV, false},
        {"u_FeedbackCandidates", Bindings.pFeedbackCandidatesUAV, false},
        {"t_EnvironmentLightLookup", Bindings.pEnvironmentLightLookup, false},
        {"t_EnvironmentMap", Bindings.pEnvironmentMapSRV, false},
        {"t_EnvironmentImportanceMap", Bindings.pEnvironmentImportanceMapSRV, false},
        {"t_EnvironmentRadianceMap", Bindings.pEnvironmentRadianceMapSRV, false},
        {"s_EnvironmentMapSampler", Bindings.pEnvironmentSampler, false},
        {"s_EnvironmentImportanceSampler", Bindings.pEnvironmentImportanceSampler, false},
        {"t_EffectBVH", Bindings.pEffectTLAS, false},
        {"t_EffectData", BufferSRV(Bindings.pEffectBuffer), false},
        {"t_EntityLightData", BufferSRV(Bindings.pEntityLightBuffer), false},
        {"t_SkyBVH", Bindings.pSkyTLAS, false},
        {"t_BehindSkyBVH", Bindings.pBehindSkyTLAS, false},
    };

    bool EnvironmentReflected = false;
    for (VariantState& State : m_Variants)
    {
        if (!State.Stats.Ready)
            continue;

        RefCntAutoPtr<IShaderResourceBinding> pSRB;
        State.Signature->CreateShaderResourceBinding(&pSRB, true);
        if (!pSRB)
        {
            DEV_ERROR("Failed to create RTXPT path trace RT SRB");
            return false;
        }

        for (const Resource& R : Resources)
        {
            bool FoundAny = false;
            for (SHADER_TYPE Stage : {SHADER_TYPE_RAY_GEN, SHADER_TYPE_RAY_MISS, SHADER_TYPE_RAY_CLOSEST_HIT, SHADER_TYPE_RAY_ANY_HIT})
            {
                IShaderResourceVariable* pVar = pSRB->GetVariableByName(Stage, R.Name);
                if (pVar == nullptr)
                    continue;
                FoundAny = true;
                if (R.pObject == nullptr)
                {
                    // A reflected resource must be bound, even when only some variants use it.
                    DEV_ERROR("RTXPT resource object is null: ", R.Name);
                    return false;
                }
                pVar->Set(R.pObject);
            }
            if (!FoundAny && R.Required)
            {
                UNEXPECTED("RTXPT shader variable is missing: ", R.Name);
                return false;
            }
            if (FoundAny && (std::strncmp(R.Name, "t_Environment", 13) == 0 || std::strncmp(R.Name, "s_Environment", 13) == 0))
                EnvironmentReflected = true;
        }

        // Binds the material textures of a stage that samples materials, and fails when they are missing. The material
        // samplers belong to the shared signature.
        const auto BindMaterialTextures = [&](SHADER_TYPE Stage) {
            IShaderResourceVariable* pTexVar = pSRB->GetVariableByName(Stage, "t_BindlessTextures");
            if (pTexVar == nullptr)
            {
                UNEXPECTED("Failed to find RTXPT material texture array binding");
                return false;
            }
            pTexVar->SetArray(Bindings.pMaterialTextures, 0, Bindings.MaterialTextureCount);
            return true;
        };
        // Ray generation samples the material textures when it declares them: in the hit object variants, and in the
        // variants that trace effects.
        const bool RayGenSamplesMaterials = pSRB->GetVariableByName(SHADER_TYPE_RAY_GEN, "t_BindlessTextures") != nullptr;
        if (!BindMaterialTextures(SHADER_TYPE_RAY_CLOSEST_HIT))
            return false;
        if (m_UseAnyHitTextures && !BindMaterialTextures(SHADER_TYPE_RAY_ANY_HIT))
            return false;
        if (RayGenSamplesMaterials && !BindMaterialTextures(SHADER_TYPE_RAY_GEN))
            return false;
        State.SRB = std::move(pSRB);
    }

    m_Stats.MaterialBridgeBound      = true;
    m_Stats.SubInstanceBound         = true;
    m_Stats.VertexBufferBound        = true;
    m_Stats.SkinnedVertexBufferBound = true;
    m_Stats.IndexBufferBound         = true;
    m_Stats.LightBridgeBound         = true;
    m_Stats.LightsBakerBridgeBound   = true;
    m_Stats.EmissiveLightBridgeBound = true;
    m_Stats.EnvironmentBridgeBound   = EnvironmentReflected;
    m_Stats.MaterialTexturesBound    = true;
    ++m_Stats.BindingCount;
    return true;
}

bool RTXPTRayTracingPass::Dispatch(IDeviceContext*                pContext,
                                   RTXPTPathTraceVariant          Variant,
                                   const RTXPTRayTracingDispatch& DispatchInfo)
{
    m_Stats.LastTraceExecuted = false;

    const size_t VariantIdx = GetVariantIndex(Variant);
    if (VariantIdx >= m_Variants.size())
    {
        DEV_ERROR("RTXPT dispatch received invalid path trace variant");
        return false;
    }

    VariantState& State           = m_Variants[VariantIdx];
    State.Stats.LastTraceExecuted = false;

    if (!IsReady(Variant))
    {
        DEV_ERROR("RTXPT path trace variant is not ready: ", GetVariantName(Variant));
        return false;
    }
    if (!m_HasBindings)
    {
        DEV_ERROR("RTXPT path trace resources are not bound");
        return false;
    }
    if (pContext == nullptr)
        return false;
    const bool TrainVariant                = Variant == RTXPTPathTraceVariant::SharcTrain;
    const bool ReferenceVariant            = Variant == RTXPTPathTraceVariant::Reference || TrainVariant;
    const bool BuildDenoisingLayersVariant = Variant == RTXPTPathTraceVariant::BuildDenoisingLayers;
    const bool RealtimeVariant             = !ReferenceVariant;
    const bool FinalOutputRequired         = ReferenceVariant && !TrainVariant;
    const bool SurfaceExportsRequired      = (ReferenceVariant && !TrainVariant) || BuildDenoisingLayersVariant;
    const bool ThroughputRequired          = BuildDenoisingLayersVariant;
    const bool SpecularHitTRequired        = RealtimeVariant;
    const bool StableRadianceRequired      = BuildDenoisingLayersVariant;
    const bool DenoisingLayersRequired     = RealtimeVariant;
    const bool SunShadowInputsRequired     = RealtimeVariant;
    const bool EffectRadianceRequired      = BuildDenoisingLayersVariant && m_UseEffects;

    if (DispatchInfo.Width == 0 || DispatchInfo.Height == 0)
        return false;
    if ((FinalOutputRequired && DispatchInfo.pOutputColorUAV == nullptr) ||
        (SurfaceExportsRequired &&
         (DispatchInfo.pDepthUAV == nullptr ||
          DispatchInfo.pMotionVectorsUAV == nullptr)) ||
        (ThroughputRequired && DispatchInfo.pThroughputUAV == nullptr) ||
        (SpecularHitTRequired && DispatchInfo.pSpecularHitTUAV == nullptr) ||
        (StableRadianceRequired && DispatchInfo.pStableRadianceUAV == nullptr) ||
        (DenoisingLayersRequired &&
         (DispatchInfo.pDenoisingLayersHeaderUAV == nullptr ||
          DispatchInfo.pDenoisingLayersBufferUAV == nullptr ||
          DispatchInfo.pDenoisingLayersBufferUAV->GetBuffer()->GetDesc().ElementByteStride != RTXPTLayerElementStride(m_HybridDenoisingLayers))) ||
        (SunShadowInputsRequired &&
         (DispatchInfo.pSunDirectLightingUAV == nullptr ||
          DispatchInfo.pSunHitDistanceUAV == nullptr)))
        return false;

    auto SetDynamicForStages = [&](const char* Name, IDeviceObject* pObject, bool Required, bool* pFoundAny = nullptr) {
        bool FoundAny = false;
        bool Ok       = true;
        for (SHADER_TYPE Stage : {SHADER_TYPE_RAY_GEN, SHADER_TYPE_RAY_MISS, SHADER_TYPE_RAY_CLOSEST_HIT, SHADER_TYPE_RAY_ANY_HIT})
        {
            IShaderResourceVariable* pVar = State.SRB->GetVariableByName(Stage, Name);
            if (pVar == nullptr)
                continue;
            FoundAny = true;

            if (pObject == nullptr)
            {
                if (Required)
                {
                    DEV_ERROR("RTXPT dynamic resource object is null: ", Name, " for variant: ", GetVariantName(Variant));
                    Ok = false;
                }
                continue;
            }

            pVar->Set(pObject);
        }

        if (pFoundAny != nullptr)
            *pFoundAny = FoundAny;

        if (!FoundAny && Required)
        {
            LOG_ERROR_MESSAGE("RTXPT dynamic shader variable is missing: ", Name, " for variant: ", GetVariantName(Variant));
            return false;
        }

        return Ok;
    };

    // Compatibility bridge: bind either the source-compatible names or the legacy output names.
    auto SetDynamicForNamePair = [&](const char* SourceName, const char* LegacyName, IDeviceObject* pObject, bool Required) {
        bool       SourceFound = false;
        bool       LegacyFound = false;
        const bool SourceOk    = SetDynamicForStages(SourceName, pObject, false, &SourceFound);
        const bool LegacyOk    = SetDynamicForStages(LegacyName, pObject, false, &LegacyFound);
        if (!SourceOk || !LegacyOk)
            return false;
        if (!SourceFound && !LegacyFound && Required)
        {
            UNEXPECTED("RTXPT dynamic shader variable is missing: ",
                       SourceName, " or ", LegacyName,
                       " for variant: ", GetVariantName(Variant));
            return false;
        }
        return true;
    };

    if (TrainVariant || Variant == RTXPTPathTraceVariant::SharcFill)
    {
        if (!SetDynamicForStages("cbSharc", DispatchInfo.pSharcConstants, true) ||
            !SetDynamicForStages("u_SharcHash", DispatchInfo.pSharcHash, true) ||
            !SetDynamicForStages("u_SharcResolved", DispatchInfo.pSharcResolved, true) ||
            !SetDynamicForStages("u_SharcAccumulation", DispatchInfo.pSharcAccumulation, TrainVariant) ||
            !SetDynamicForStages("u_SharcPathState", DispatchInfo.pSharcPathState, TrainVariant)) return false;
    }
    if (Variant == RTXPTPathTraceVariant::FillDenoisingLayers || Variant == RTXPTPathTraceVariant::SharcFill)
        if (!SetDynamicForStages("u_SubSamplingPixelList", DispatchInfo.pSubSamplingPixelList, true)) return false;
    const bool OutputBound =
        SetDynamicForNamePair("u_OutputColor", "u_Output", DispatchInfo.pOutputColorUAV, FinalOutputRequired);
    const bool DepthBound =
        SetDynamicForStages("u_Depth", DispatchInfo.pDepthUAV, SurfaceExportsRequired);
    const bool MotionVectorsBound =
        SetDynamicForNamePair("u_MotionVectors", "u_ScreenMotionVectors", DispatchInfo.pMotionVectorsUAV, SurfaceExportsRequired);
    const bool ThroughputBound =
        SetDynamicForStages("u_Throughput", DispatchInfo.pThroughputUAV, ThroughputRequired);
    const bool SpecularHitTBound =
        SetDynamicForStages("u_SpecularHitT", DispatchInfo.pSpecularHitTUAV, SpecularHitTRequired);
    const bool StableRadianceBound =
        SetDynamicForStages("u_StableRadiance", DispatchInfo.pStableRadianceUAV, StableRadianceRequired);
    const bool DenoisingLayersHeaderBound =
        SetDynamicForStages("u_DenoisingLayersHeader", DispatchInfo.pDenoisingLayersHeaderUAV, DenoisingLayersRequired);
    const bool DenoisingLayersBufferBound =
        SetDynamicForStages("u_DenoisingLayersBuffer", DispatchInfo.pDenoisingLayersBufferUAV, DenoisingLayersRequired);
    // The variables exist only where the shaders use them; the denoised modes alone write them.
    const bool SunDirectLightingBound = SetDynamicForStages("u_SunDirectLighting", DispatchInfo.pSunDirectLightingUAV, false);
    const bool SunHitDistanceBound    = SetDynamicForStages("u_SunHitDistance", DispatchInfo.pSunHitDistanceUAV, false);
    const bool EffectRadianceBound    = SetDynamicForStages("u_EffectRadiance", DispatchInfo.pEffectRadianceUAV, EffectRadianceRequired);
    // Declared by the variants whose surfaces show cel shading alone.
    ITextureView* const pDisplayExposure     = DispatchInfo.pDisplayExposureSRV ? DispatchInfo.pDisplayExposureSRV : m_UnitExposure->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE);
    const bool          DisplayExposureBound = SetDynamicForStages("t_DisplayExposure", pDisplayExposure, false);

    if (!OutputBound ||
        !DepthBound ||
        !MotionVectorsBound ||
        !ThroughputBound ||
        !SpecularHitTBound ||
        !StableRadianceBound ||
        !DenoisingLayersHeaderBound ||
        !DenoisingLayersBufferBound ||
        !SunDirectLightingBound ||
        !SunHitDistanceBound ||
        !EffectRadianceBound ||
        !DisplayExposureBound)
    {
        return false;
    }

    SampleMiniConstants Mini = DispatchInfo.pMiniConstants != nullptr ? *DispatchInfo.pMiniConstants : SampleMiniConstants{};
    {
        MapHelper<SampleMiniConstants> Mapped{pContext, m_MiniConstantsCB, MAP_WRITE, MAP_FLAG_DISCARD};
        if (Mapped == nullptr)
        {
            DEV_ERROR("Failed to map RTXPT SampleMiniConstants buffer");
            return false;
        }
        *Mapped = Mini;
    }

    pContext->SetPipelineState(State.PSO);
    pContext->CommitShaderResources(State.SRB, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    pContext->CommitShaderResources(m_MaterialSamplerSRB, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);

    TraceRaysAttribs Attribs;
    Attribs.DimensionX = DispatchInfo.Width;
    Attribs.DimensionY = DispatchInfo.Height;
    Attribs.pSBT       = State.SBT;
    pContext->TraceRays(Attribs);

    State.Stats.LastTraceExecuted = true;
    ++State.Stats.TraceCount;
    m_Stats.LastTraceExecuted = true;
    ++m_Stats.TraceCount;
    return true;
}

bool RTXPTRayTracingPass::Trace(IDeviceContext* pContext, const RTXPTRayTracingDispatch& DispatchInfo)
{
    return Dispatch(pContext, RTXPTPathTraceVariant::Reference, DispatchInfo);
}

void RTXPTRayTracingPass::InsertUAVBarrier(IDeviceContext* pContext, ITextureView* pTextureUAV)
{
    if (pContext == nullptr || pTextureUAV == nullptr || pTextureUAV->GetTexture() == nullptr)
        return;

    StateTransitionDesc Barrier{pTextureUAV->GetTexture(),
                                RESOURCE_STATE_UNORDERED_ACCESS,
                                RESOURCE_STATE_UNORDERED_ACCESS,
                                STATE_TRANSITION_FLAG_UPDATE_STATE};
    pContext->TransitionResourceState(Barrier);
}

void RTXPTRayTracingPass::InsertUAVBarrier(IDeviceContext* pContext, IBuffer* pBuffer)
{
    if (pContext == nullptr || pBuffer == nullptr)
        return;

    StateTransitionDesc Barrier{pBuffer,
                                RESOURCE_STATE_UNORDERED_ACCESS,
                                RESOURCE_STATE_UNORDERED_ACCESS,
                                STATE_TRANSITION_FLAG_UPDATE_STATE};
    pContext->TransitionResourceState(Barrier);
}

void RTXPTRayTracingPass::InsertUAVBarrier(IDeviceContext* pContext, IBufferView* pBufferUAV)
{
    InsertUAVBarrier(pContext, pBufferUAV != nullptr ? pBufferUAV->GetBuffer() : nullptr);
}

bool RTXPTRayTracingPass::IsReady(RTXPTPathTraceVariant Variant) const
{
    const size_t VariantIdx = GetVariantIndex(Variant);
    return VariantIdx < m_Variants.size() && m_Variants[VariantIdx].Stats.Ready;
}

const RTXPTRayTracingVariantStats& RTXPTRayTracingPass::GetVariantStats(RTXPTPathTraceVariant Variant) const
{
    const size_t VariantIdx = GetVariantIndex(Variant);
    if (VariantIdx < m_Variants.size())
        return m_Variants[VariantIdx].Stats;

    static constexpr RTXPTRayTracingVariantStats EmptyStats{};
    return EmptyStats;
}

bool RTXPTRayTracingPass::MatchesMaterialTables(Uint32 TextureCount, const IPipelineResourceSignature* pSamplerSignature) const
{
    return m_Stats.MaterialTextureCount == TextureCount && m_MaterialSamplerSignature == pSamplerSignature;
}

} // namespace Diligent
