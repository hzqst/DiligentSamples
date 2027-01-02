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

#pragma once

#include <array>
#include <vector>

#include "Buffer.h"
#include "BufferView.h"
#include "DeviceContext.h"
#include "DeviceObject.h"
#include "EngineFactory.h"
#include "PipelineResourceSignature.h"
#include "PipelineState.h"
#include "RefCntAutoPtr.hpp"
#include "RenderDevice.h"
#include "Sampler.h"
#include "ShaderBindingTable.h"
#include "ShaderResourceBinding.h"
#include "TextureView.h"
#include "TopLevelAS.h"

namespace Diligent
{

struct IRenderStateCache;
struct IPipelineStateCache;
struct SampleMiniConstants;

enum class RTXPTPathTraceVariant : Uint32
{
    Reference            = 0,
    BuildDenoisingLayers = 1,
    FillDenoisingLayers  = 2,
    SharcTrain,
    SharcFill,
    Count
};

struct RTXPTRayTracingDispatch
{
    IBufferView*               pSubSamplingPixelList     = nullptr;
    IBuffer*                   pSharcConstants           = nullptr;
    IBufferView*               pSharcHash                = nullptr;
    IBufferView*               pSharcAccumulation        = nullptr;
    IBufferView*               pSharcResolved            = nullptr;
    IBufferView*               pSharcPathState           = nullptr;
    ITextureView*              pOutputColorUAV           = nullptr;
    ITextureView*              pDepthUAV                 = nullptr;
    ITextureView*              pMotionVectorsUAV         = nullptr;
    ITextureView*              pThroughputUAV            = nullptr;
    ITextureView*              pSpecularHitTUAV          = nullptr;
    ITextureView*              pStableRadianceUAV        = nullptr;
    ITextureView*              pDenoisingLayersHeaderUAV = nullptr;
    IBufferView*               pDenoisingLayersBufferUAV = nullptr;
    const SampleMiniConstants* pMiniConstants            = nullptr;
    Uint32                     Width                     = 0;
    Uint32                     Height                    = 0;
    // The sun shadow denoiser inputs of RTXPTRenderTargets, required by the realtime variants.
    ITextureView* pSunDirectLightingUAV = nullptr;
    ITextureView* pSunHitDistanceUAV    = nullptr;
    // The render-size RGBA16F target where BuildDenoisingLayers writes the radiance of the effects its camera rays see
    // and of the entity lights on the surfaces they reach, in working units (ptConsts.radianceScale), when
    // ptConsts.effectInclusionMask or ptConsts.entityLightInclusionMask is not zero; required by that variant of a pass
    // compiled with effects.
    ITextureView* pEffectRadianceUAV = nullptr;
    // The factor of ptConsts.displayExposure that only the GPU knows (1x1 R32F): RTXPTAutoExposure::GetUsedExposure of the
    // frame. Null for 1.
    ITextureView* pDisplayExposureSRV = nullptr;
};

// How the pass compiles its pipelines. The scene, lighting and environment resources are bound later with Bind.
struct RTXPTRayTracingPassCreateInfo
{
    IEngineFactory*      pEngineFactory  = nullptr;
    IRenderStateCache*   pStateCache     = nullptr;
    IPipelineStateCache* pPSOCache       = nullptr;
    IBuffer*             pFrameConstants = nullptr;
    VALUE_TYPE           IndexValueType  = VT_UNDEFINED;
    // The nonzero size of the bindless material texture table the pipelines are compiled for. Bind requires a table
    // of exactly this size, including the placeholder entries of unused slots.
    Uint32 MaterialTextureCount = 0;
    // The material sampler table the pipelines are compiled for, from CreateRTXPTMaterialSamplerSignature. Bind
    // requires a binding of this signature.
    IPipelineResourceSignature* pMaterialSamplerSignature = nullptr;

    bool   EnableAnyHit                 = false;
    bool   EnableLDSamplerForBSDF       = false;
    bool   RayTracingSupported          = false;
    bool   StandaloneRTShadersSupported = false;
    bool   EnableInlineVisibility       = false;
    Uint32 NEEMISType                   = 0;
    Uint32 NEECandidateSamples          = 0;
    Uint32 NEEFullSamples               = 0;
    bool   UseFp16Types                 = false;
    bool   EnableHitObject              = false;
    bool   EnableThreadReorder          = false;
    bool   EnableSharc                  = false;
    // Compiles the effects the camera rays see (RTXPTSceneEffectDesc) into the Reference and BuildDenoisingLayers
    // variants, on a device with inline ray tracing (IsRTXPTEffectsSupported); Bind then requires their TLAS and records.
    bool EnableEffects = false;
    // Ends the rays the camera sees at the sky occluders (RTXPTSceneRuntime::SetInstanceSkyOccluder) in every variant but
    // SharcTrain, on a device with inline ray tracing; Bind then requires their TLAS.
    bool EnableSkyOccluders    = false;
    bool HybridDenoisingLayers = false;
};

// The scene, lighting and environment resources of the pass. Changing any object creates new resource bindings, so
// work recorded with the previous ones keeps its resources. TLASBuildIndex identifies the last build of pTLAS: the
// hit groups follow its instances, so the shader binding tables are refreshed whenever it changes.
struct RTXPTRayTracingBindings
{
    ITopLevelAS*          pTLAS                = nullptr;
    Uint64                TLASBuildIndex       = 0;
    IBuffer*              pMaterialBuffer      = nullptr;
    IBuffer*              pSubInstanceBuffer   = nullptr;
    IBuffer*              pCelshadeBuffer      = nullptr;
    IBuffer*              pVertexBuffer        = nullptr;
    IBuffer*              pSkinnedVertexBuffer = nullptr;
    IBuffer*              pDirectionBuffer     = nullptr;
    IBuffer*              pIndexBuffer         = nullptr;
    IDeviceObject* const* pMaterialTextures    = nullptr;
    Uint32                MaterialTextureCount = 0;
    // Shared by every pass that uses the same material sampler table. Changing it keeps the other resource bindings.
    IShaderResourceBinding* pMaterialSamplerSRB           = nullptr;
    IBuffer*                pLightBuffer                  = nullptr;
    IBuffer*                pLightExBuffer                = nullptr;
    IBuffer*                pLightingControlBuffer        = nullptr;
    IBuffer*                pLightProxyCounters           = nullptr;
    IBuffer*                pLightSamplingProxies         = nullptr;
    IBuffer*                pLocalSamplingBuffer          = nullptr;
    ITextureView*           pEnvironmentLightLookup       = nullptr;
    ITextureView*           pFeedbackTotalWeightUAV       = nullptr;
    ITextureView*           pFeedbackCandidatesUAV        = nullptr;
    ITextureView*           pEnvironmentMapSRV            = nullptr;
    ITextureView*           pEnvironmentImportanceMapSRV  = nullptr;
    ITextureView*           pEnvironmentRadianceMapSRV    = nullptr;
    ISampler*               pEnvironmentSampler           = nullptr;
    ISampler*               pEnvironmentImportanceSampler = nullptr;
    // The effect TLAS and records of the scene frame (RTXPTSceneFrame::pEffectTLAS), and its entity light records
    // (RTXPTSceneFrame::pEntityLightBuffer), for a pass compiled with effects.
    ITopLevelAS* pEffectTLAS        = nullptr;
    IBuffer*     pEffectBuffer      = nullptr;
    IBuffer*     pEntityLightBuffer = nullptr;
    // The TLAS of the sky occluders (RTXPTSceneFrame::pSkyTLAS), for a pass compiled with them.
    ITopLevelAS* pSkyTLAS = nullptr;
    // The TLAS of the instances seen behind them (RTXPTSceneFrame::pBehindSkyTLAS), for the same pass.
    ITopLevelAS* pBehindSkyTLAS = nullptr;
};

struct RTXPTRayTracingVariantStats
{
    bool   Ready             = false;
    bool   LastTraceExecuted = false;
    Uint32 TraceCount        = 0;
};

struct RTXPTRayTracingPassStats
{
    bool   Ready                    = false;
    bool   LastTraceExecuted        = false;
    bool   MaterialBridgeBound      = false;
    bool   SubInstanceBound         = false;
    bool   LightBridgeBound         = false;
    bool   LightsBakerBridgeBound   = false;
    bool   EnvironmentBridgeBound   = false;
    bool   EmissiveLightBridgeBound = false;
    bool   VertexBufferBound        = false;
    bool   SkinnedVertexBufferBound = false;
    bool   IndexBufferBound         = false;
    bool   MaterialTexturesBound    = false;
    bool   AnyHitEnabled            = false;
    bool   InlineVisibilityEnabled  = false;
    bool   EffectsEnabled           = false;
    Uint32 MaterialTextureCount     = 0;
    Uint32 MaterialSamplerCount     = 0;
    Uint32 TraceCount               = 0;
    Uint32 NEECandidateSamples      = 0;
    Uint32 NEEFullSamples           = 0;
    // Resource binding sets created by Bind, and shader binding table refreshes for new TLAS builds.
    Uint32 BindingCount    = 0;
    Uint32 SBTRefreshCount = 0;
};

class RTXPTRayTracingPass
{
public:
    void Reset();
    void UnbindSharcBuffers();

    // Compiles the pipelines. Dispatch needs a successful Bind first.
    bool Initialize(IRenderDevice* pDevice, IDeviceContext* pContext, const RTXPTRayTracingPassCreateInfo& CreateInfo);

    // Binds the scene, lighting and environment resources for the following dispatches. Repeating the bound objects
    // keeps the resource bindings; a new TLASBuildIndex only refreshes the shader binding tables.
    bool Bind(IDeviceContext* pContext, const RTXPTRayTracingBindings& Bindings);

    bool Dispatch(IDeviceContext*                pContext,
                  RTXPTPathTraceVariant          Variant,
                  const RTXPTRayTracingDispatch& Dispatch);

    bool Trace(IDeviceContext* pContext, const RTXPTRayTracingDispatch& DispatchInfo);

    static void InsertUAVBarrier(IDeviceContext* pContext, ITextureView* pTextureUAV);
    static void InsertUAVBarrier(IDeviceContext* pContext, IBuffer* pBuffer);
    static void InsertUAVBarrier(IDeviceContext* pContext, IBufferView* pBufferUAV);

    bool                               IsReady(RTXPTPathTraceVariant Variant) const;
    bool                               IsReady() const { return m_Stats.Ready; }
    const RTXPTRayTracingPassStats&    GetStats() const { return m_Stats; }
    IBuffer*                           GetMiniConstantsBuffer() const { return m_MiniConstantsCB; }
    const RTXPTRayTracingVariantStats& GetVariantStats(RTXPTPathTraceVariant Variant) const;

    // Whether the pipelines were compiled for a texture table of this size and for this sampler signature, as Bind
    // requires.
    bool MatchesMaterialTables(Uint32 TextureCount, const IPipelineResourceSignature* pSamplerSignature) const;

private:
    bool CreateBindings(const RTXPTRayTracingBindings& Bindings);

    struct VariantState
    {
        // The resources of the variant's shaders other than the material samplers.
        RefCntAutoPtr<IPipelineResourceSignature> Signature;
        RefCntAutoPtr<IPipelineState>             PSO;
        RefCntAutoPtr<IShaderResourceBinding>     SRB;
        RefCntAutoPtr<IShaderBindingTable>        SBT;
        RTXPTRayTracingVariantStats               Stats;
    };

    std::array<VariantState, static_cast<size_t>(RTXPTPathTraceVariant::Count)> m_Variants;
    RefCntAutoPtr<IBuffer>                                                      m_MiniConstantsCB;
    RefCntAutoPtr<IBuffer>                                                      m_FrameConstants;
    RefCntAutoPtr<ITexture>                                                     m_UnitExposure; // A texel of 1, for a dispatch without pDisplayExposureSRV.
    RefCntAutoPtr<IBufferView>                                                  m_IndexBufferView;
    RefCntAutoPtr<IBuffer>                                                      m_IndexBuffer;
    RefCntAutoPtr<IPipelineResourceSignature>                                   m_MaterialSamplerSignature;
    RefCntAutoPtr<IShaderResourceBinding>                                       m_MaterialSamplerSRB;
    RTXPTRayTracingBindings                                                     m_Bound;
    std::vector<IDeviceObject*>                                                 m_BoundTextures;
    bool                                                                        m_HasBindings           = false;
    VALUE_TYPE                                                                  m_IndexValueType        = VT_UNDEFINED;
    bool                                                                        m_UseAnyHitTextures     = false;
    bool                                                                        m_UseHitObject          = false;
    bool                                                                        m_UseInlineVisibility   = false;
    bool                                                                        m_UseEffects            = false;
    bool                                                                        m_HybridDenoisingLayers = false;
    RTXPTRayTracingPassStats                                                    m_Stats;
};

} // namespace Diligent
