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

#include "RTXPTNrdDenoiser.hpp"

#include "DebugUtilities.hpp"

#include "RTXPTRayTracingPass.hpp"
#include "RTXPTGpuProfiler.hpp"

namespace Diligent
{

namespace
{

void InsertDenoiserPrepareOutputBarriers(IDeviceContext* pContext, const RTXPTRenderTargets& RenderTargets, ITextureView* pMergeOutputUAV, Uint32 LayerIndex)
{
    RTXPTRayTracingPass::InsertUAVBarrier(pContext, pMergeOutputUAV);
    RTXPTRayTracingPass::InsertUAVBarrier(pContext, RenderTargets.GetCombinedHistoryClampRelaxUAV());
    RTXPTRayTracingPass::InsertUAVBarrier(pContext, RenderTargets.GetDenoiserViewspaceZUAV());
    RTXPTRayTracingPass::InsertUAVBarrier(pContext, RenderTargets.GetDenoiserMotionVectorsUAV());
    RTXPTRayTracingPass::InsertUAVBarrier(pContext, RenderTargets.GetDenoiserNormalRoughnessUAV());
    RTXPTRayTracingPass::InsertUAVBarrier(pContext, RenderTargets.GetDenoiserDiffRadianceHitDistUAV());
    RTXPTRayTracingPass::InsertUAVBarrier(pContext, RenderTargets.GetDenoiserSpecRadianceHitDistUAV());
    RTXPTRayTracingPass::InsertUAVBarrier(pContext, RenderTargets.GetDenoiserDisocclusionThresholdMixUAV());
    RTXPTRayTracingPass::InsertUAVBarrier(pContext, RenderTargets.GetDenoiserHistoryConfidenceUAV(LayerIndex));
    RTXPTRayTracingPass::InsertUAVBarrier(pContext, RenderTargets.GetSunPenumbraUAV());
}

} // namespace

void RTXPTNrdDenoiser::Reset()
{
    for (RTXPTNrdIntegration& Layer : m_Layers)
        Layer.Reset();
    m_LastFailureReason.clear();
}

bool RTXPTNrdDenoiser::Fail(const char* Reason)
{
    m_LastFailureReason = Reason;
    DEV_ERROR(m_LastFailureReason.c_str());
    return false;
}

bool RTXPTNrdDenoiser::IsReady() const
{
    for (const RTXPTNrdIntegration& Layer : m_Layers)
    {
        if (!Layer.IsReady())
            return false;
    }
    return true;
}

Uint64 RTXPTNrdDenoiser::GetPoolTextureBytes() const
{
    Uint64 Bytes = 0;
    for (const RTXPTNrdIntegration& Layer : m_Layers)
        Bytes += Layer.GetStats().PoolTextureBytes;
    return Bytes;
}

bool RTXPTNrdDenoiser::Prepare(IRenderDevice* pDevice, const RTXPTNrdIntegrationCreateInfo& CreateInfo)
{
    m_LastFailureReason.clear();
    for (Uint32 LayerIndex = 0; LayerIndex < kRTXPTDenoisingLayerCount; ++LayerIndex)
    {
        RTXPTNrdIntegration&          Layer   = m_Layers[LayerIndex];
        RTXPTNrdIntegrationCreateInfo LayerCI = CreateInfo;
        LayerCI.SunShadow                     = CreateInfo.SunShadow && LayerIndex == 0;
        const bool bLayerMatches =
            Layer.IsReady() &&
            Layer.GetMethod() == LayerCI.Method &&
            Layer.HasSunShadow() == LayerCI.SunShadow &&
            Layer.GetWidth() == LayerCI.Width &&
            Layer.GetHeight() == LayerCI.Height;
        if (bLayerMatches)
            continue;

        if (!Layer.Initialize(pDevice, LayerCI))
        {
            // The layer already reported the failure; keep its reason across the reset.
            const std::string Reason = Layer.GetLastFailureReason();
            Reset();
            m_LastFailureReason = Reason;
            return false;
        }
    }

    return true;
}

/* Denoises the active layers from the deepest to the primary one. For each layer:
 * 1. Prepare writes the layer's demodulated radiance, view Z, motion and normal/roughness into the denoiser
 *    inputs. Its clear/scatter/resolve sequence computes current path validity in previous-frame confidence
 *    coordinates, with rejection winning conflicts. The first prepare also initializes the merge output.
 * 2. That layer's NRD instance denoises the inputs with its own history.
 * 3. The final merge remodulates the denoised radiance and adds it to the merge output.
 * With SunShadow, layer 0's prepare also writes the sun penumbra, its instance runs SIGMA before the radiance
 * denoiser in the same dispatch (they share the guides of the layer), and its merge adds the direct sunlight times the
 * denoised shadow.
 * The merge output is linear HDR. Attribs.PostProcess supplies the render targets and the merge output UAV.
 */
bool RTXPTNrdDenoiser::Denoise(IDeviceContext* pContext, RTXPTPostProcessPass& PostProcess, const RTXPTNrdDenoiserFrameAttribs& Attribs, RTXPTGpuProfiler* Profiler)
{
    m_LastFailureReason.clear();

    const RTXPTRenderTargets* pRenderTargets = Attribs.PostProcess.pRenderTargets;
    if (pContext == nullptr || pRenderTargets == nullptr || Attribs.pRealtime == nullptr)
        return Fail("RTXPT NRD denoiser requires a device context, render targets, and realtime settings");
    if (Attribs.LayerCount == 0 || Attribs.LayerCount > kRTXPTDenoisingLayerCount)
        return Fail("RTXPT NRD denoiser layer count is out of range");

    const RTXPTNrdMethod Method            = Attribs.pRealtime->NRDMethod;
    const bool           bEnableValidation = pRenderTargets->GetDenoiserOutValidationUAV() != nullptr;
    const bool           bMergeValidation  = pRenderTargets->GetDenoiserOutValidationSRV() != nullptr;

    using Stage = RTXPTGpuProfiler::Stage;
    constexpr std::array<Stage, kRTXPTDenoisingLayerCount> PrepareStages{Stage::NrdPrepare0, Stage::NrdPrepare1, Stage::NrdPrepare2};
    constexpr std::array<Stage, kRTXPTDenoisingLayerCount> DispatchStages{Stage::NrdDispatch0, Stage::NrdDispatch1, Stage::NrdDispatch2};
    constexpr std::array<Stage, kRTXPTDenoisingLayerCount> MergeStages{Stage::NrdMerge0, Stage::NrdMerge1, Stage::NrdMerge2};

    const bool Resume      = Attribs.Primary == RTXPTNrdDenoiserFrameAttribs::PrimaryLayer::ResumeFromSnapshot;
    bool       bInitOutput = true;
    for (Uint32 LayerIndex = Resume ? 1u : Attribs.LayerCount; LayerIndex-- > 0;)
    {
        const bool bSunShadow = Attribs.SunShadow && LayerIndex == 0;
        ITexture*  pSnapshot  = LayerIndex == 0 && !bSunShadow && (Resume || Attribs.ReleasePathTraceInputs) ?
            PostProcess.GetOrCreateBSDFSnapshot(*pRenderTargets) :
            nullptr;
        if (Resume && !pSnapshot)
            return Fail("Cannot resume NRD without a layer 0 snapshot");
        if (!Resume)
        {
            RTXPTDenoiserPostProcessAttribs PrepareAttribs = Attribs.PostProcess;
            PrepareAttribs.Method                          = Method;
            PrepareAttribs.PlaneIndex                      = LayerIndex;
            PrepareAttribs.InitOutput                      = bInitOutput;
            PrepareAttribs.SunShadow                       = bSunShadow;
            PrepareAttribs.pBSDFSnapshot                   = pSnapshot ? pSnapshot->GetDefaultView(TEXTURE_VIEW_UNORDERED_ACCESS) : nullptr;
            PrepareAttribs.MiniConstants.params.x          = LayerIndex;
            PrepareAttribs.MiniConstants.params.y          = bInitOutput ? 1u : 0u;
            {
                RTXPTGpuProfiler::Scope Timing{Profiler, pContext, PrepareStages[LayerIndex]};
                if (!PostProcess.RunDenoiserPrepare(pContext, PrepareAttribs))
                    return Fail("Denoiser prepare dispatch failed");
                InsertDenoiserPrepareOutputBarriers(pContext, *pRenderTargets, Attribs.PostProcess.pMergeOutputUAV, LayerIndex);
            }
            bInitOutput = false;
            if (pSnapshot)
            {
                Attribs.ReleasePathTraceInputs();
                if (Attribs.Primary == RTXPTNrdDenoiserFrameAttribs::PrimaryLayer::DeferAfterPrepare)
                    return true;
            }
        }

        RTXPTNrdFrameAttribs NrdAttribs;
        NrdAttribs.pRenderTargets    = pRenderTargets;
        NrdAttribs.pFrameConstants   = Attribs.pFrameConstants;
        NrdAttribs.pRealtime         = Attribs.pRealtime;
        NrdAttribs.PlaneIndex        = LayerIndex;
        NrdAttribs.FrameIndex        = Attribs.FrameIndex;
        NrdAttribs.TimeDeltaSeconds  = Attribs.TimeDeltaSeconds;
        NrdAttribs.ResetHistory      = Attribs.ResetHistory;
        NrdAttribs.EnableValidation  = bEnableValidation;
        NrdAttribs.HistoryConfidence = Attribs.HistoryConfidence;
        NrdAttribs.SunShadow         = bSunShadow;
        NrdAttribs.SunDirection      = Attribs.SunDirection;
        {
            RTXPTGpuProfiler::Scope Timing{Profiler, pContext, DispatchStages[LayerIndex]};
            if (!m_Layers[LayerIndex].Dispatch(pContext, NrdAttribs))
            {
                // The layer already reported the failure.
                m_LastFailureReason = m_Layers[LayerIndex].GetLastFailureReason();
                return false;
            }
        }

        RTXPTDenoiserPostProcessAttribs MergeAttribs = Attribs.PostProcess;
        MergeAttribs.Method                          = Method;
        MergeAttribs.PlaneIndex                      = LayerIndex;
        MergeAttribs.HasValidation                   = bMergeValidation;
        MergeAttribs.SunShadow                       = bSunShadow;
        MergeAttribs.pBSDFSnapshot                   = pSnapshot ? pSnapshot->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE) : nullptr;
        MergeAttribs.MiniConstants.params.x          = LayerIndex;
        MergeAttribs.MiniConstants.params.y          = bMergeValidation ? 1u : 0u;
        {
            RTXPTGpuProfiler::Scope Timing{Profiler, pContext, MergeStages[LayerIndex]};
            if (!PostProcess.RunDenoiserFinalMerge(pContext, MergeAttribs))
                return Fail("Denoiser final merge dispatch failed");
            RTXPTRayTracingPass::InsertUAVBarrier(pContext, Attribs.PostProcess.pMergeOutputUAV);
        }
    }

    return true;
}

} // namespace Diligent
