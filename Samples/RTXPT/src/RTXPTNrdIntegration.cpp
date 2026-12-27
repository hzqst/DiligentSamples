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

#include "RTXPTNrdIntegration.hpp"

#include "DebugUtilities.hpp"

#if RTXPT_HAS_NRD
#    include <iterator>
#endif

namespace Diligent
{

namespace
{

void ResetNrdStats(RTXPTNrdIntegrationStats& Stats)
{
    Stats.Ready                 = false;
    Stats.LastDispatchExecuted  = false;
    Stats.SunShadow             = false;
    Stats.LastSunShadowExecuted = false;
    Stats.SunShadowDenoises     = 0;
    Stats.DispatchCount         = 0;
    Stats.LastPlaneIndex        = 0;
    Stats.LastDispatches        = 0;
    Stats.Width                 = 0;
    Stats.Height                = 0;
    Stats.PoolTextureBytes      = 0;
    Stats.Method                = RTXPTNrdMethod::REBLUR;
    Stats.LastFailureReason.clear();
}

} // namespace

RTXPTNrdIntegration::~RTXPTNrdIntegration()
{
    Reset();
}

bool RTXPTNrdIntegration::Fail(const char* Reason)
{
    m_Stats.LastFailureReason = Reason != nullptr ? Reason : "NRD integration failed";
    DEV_ERROR(m_Stats.LastFailureReason.c_str());
    return false;
}

#if !RTXPT_HAS_NRD

void RTXPTNrdIntegration::Reset()
{
    ResetNrdStats(m_Stats);
}

bool RTXPTNrdIntegration::Initialize(IRenderDevice*, const RTXPTNrdIntegrationCreateInfo& CreateInfo)
{
    m_Stats.Method    = CreateInfo.Method;
    m_Stats.SunShadow = CreateInfo.SunShadow;
    m_Stats.Width     = CreateInfo.Width;
    m_Stats.Height    = CreateInfo.Height;
    return Fail(RTXPTGetNrdUnavailableReason());
}

bool RTXPTNrdIntegration::Dispatch(IDeviceContext*, const RTXPTNrdFrameAttribs&)
{
    m_Stats.LastDispatchExecuted = false;
    return Fail(RTXPTGetNrdUnavailableReason());
}

#endif

#if RTXPT_HAS_NRD

void RTXPTNrdIntegration::Reset()
{
    m_Instance.Reset();
    ResetNrdStats(m_Stats);
}

bool RTXPTNrdIntegration::Initialize(IRenderDevice* pDevice, const RTXPTNrdIntegrationCreateInfo& CreateInfo)
{
    Reset();
    m_Stats.Method    = CreateInfo.Method;
    m_Stats.SunShadow = CreateInfo.SunShadow;
    m_Stats.Width     = CreateInfo.Width;
    m_Stats.Height    = CreateInfo.Height;

    if (!CreateInfo.ComputeSupported)
        return Fail("RTXPT NRD requires compute shader support");
    if (pDevice == nullptr || CreateInfo.pEngineFactory == nullptr)
        return Fail("RTXPT NRD requires a device and engine factory");
    if (CreateInfo.Width == 0 || CreateInfo.Height == 0)
        return Fail("RTXPT NRD requires a non-zero render size");

    const nrd::DenoiserDesc DenoiserDescs[] =
        {
            {kRadianceIdentifier, RTXPTToNrdDenoiser(CreateInfo.Method)},
            {kSunShadowIdentifier, nrd::Denoiser::SIGMA_SHADOW},
        };
    constexpr Uint32 kRadianceOnly = 1;

    RTXPTNrdInstanceCreateInfo InstanceCI;
    InstanceCI.pEngineFactory = CreateInfo.pEngineFactory;
    InstanceCI.pStateCache    = CreateInfo.pStateCache;
    InstanceCI.pDenoisers     = DenoiserDescs;
    InstanceCI.DenoiserCount  = CreateInfo.SunShadow ? static_cast<Uint32>(std::size(DenoiserDescs)) : kRadianceOnly;
    InstanceCI.Width          = CreateInfo.Width;
    InstanceCI.Height         = CreateInfo.Height;
    if (!m_Instance.Initialize(pDevice, InstanceCI))
        return Fail(m_Instance.GetFailureReason().c_str());

    m_Stats.PoolTextureBytes = m_Instance.GetPoolTextureBytes();
    m_Stats.Ready            = true;
    return true;
}

void RTXPTNrdIntegration::GetResources(const RTXPTNrdFrameAttribs& Attribs, RTXPTNrdResources& Resources) const
{
    const RTXPTRenderTargets& Targets = *Attribs.pRenderTargets;
    const Uint32              Plane   = Attribs.PlaneIndex;

    Resources.Set(nrd::ResourceType::IN_MV, Targets.GetDenoiserMotionVectorsSRV(), Targets.GetDenoiserMotionVectorsUAV());
    Resources.Set(nrd::ResourceType::IN_NORMAL_ROUGHNESS, Targets.GetDenoiserNormalRoughnessSRV(), Targets.GetDenoiserNormalRoughnessUAV());
    Resources.Set(nrd::ResourceType::IN_VIEWZ, Targets.GetDenoiserViewspaceZSRV(), Targets.GetDenoiserViewspaceZUAV());
    Resources.Set(nrd::ResourceType::IN_SPEC_RADIANCE_HITDIST, Targets.GetDenoiserSpecRadianceHitDistSRV(), Targets.GetDenoiserSpecRadianceHitDistUAV());
    Resources.Set(nrd::ResourceType::IN_DIFF_RADIANCE_HITDIST, Targets.GetDenoiserDiffRadianceHitDistSRV(), Targets.GetDenoiserDiffRadianceHitDistUAV());
    Resources.Set(nrd::ResourceType::IN_DISOCCLUSION_THRESHOLD_MIX, Targets.GetDenoiserDisocclusionThresholdMixSRV(), Targets.GetDenoiserDisocclusionThresholdMixUAV());
    Resources.Set(nrd::ResourceType::IN_DIFF_CONFIDENCE, Targets.GetDenoiserHistoryConfidenceSRV(Plane), Targets.GetDenoiserHistoryConfidenceUAV(Plane));
    Resources.Set(nrd::ResourceType::IN_SPEC_CONFIDENCE, Targets.GetDenoiserHistoryConfidenceSRV(Plane), Targets.GetDenoiserHistoryConfidenceUAV(Plane));
    Resources.Set(nrd::ResourceType::OUT_SPEC_RADIANCE_HITDIST, Targets.GetDenoiserOutSpecRadianceHitDistSRV(Plane), Targets.GetDenoiserOutSpecRadianceHitDistUAV(Plane));
    Resources.Set(nrd::ResourceType::OUT_DIFF_RADIANCE_HITDIST, Targets.GetDenoiserOutDiffRadianceHitDistSRV(Plane), Targets.GetDenoiserOutDiffRadianceHitDistUAV(Plane));
    Resources.Set(nrd::ResourceType::OUT_VALIDATION, Targets.GetDenoiserOutValidationSRV(), Targets.GetDenoiserOutValidationUAV());
    Resources.Set(nrd::ResourceType::IN_PENUMBRA, Targets.GetSunPenumbraSRV(), Targets.GetSunPenumbraUAV());
    Resources.Set(nrd::ResourceType::OUT_SHADOW_TRANSLUCENCY, Targets.GetSunShadowSRV(), Targets.GetSunShadowUAV());
}

void RTXPTNrdIntegration::PopulateCommonSettings(nrd::CommonSettings& Settings, const RTXPTNrdFrameAttribs& Attribs) const
{
    Settings = {};

    const SampleConstants&       FrameConstants = *Attribs.pFrameConstants;
    const RTXPTRenderTargets&    RenderTargets  = *Attribs.pRenderTargets;
    const RTXPTRealtimeSettings& Realtime       = *Attribs.pRealtime;
    const Uint32                 RenderWidth    = RenderTargets.GetRenderWidth();
    const Uint32                 RenderHeight   = RenderTargets.GetRenderHeight();

    RTXPTCopyMatrixToNrd(Settings.worldToViewMatrix, FrameConstants.view.MatWorldToView);
    RTXPTCopyMatrixToNrd(Settings.worldToViewMatrixPrev, FrameConstants.previousView.MatWorldToView);
    RTXPTCopyMatrixToNrd(Settings.viewToClipMatrix, FrameConstants.view.MatViewToClip);
    RTXPTCopyMatrixToNrd(Settings.viewToClipMatrixPrev, FrameConstants.previousView.MatViewToClip);

    Settings.isMotionVectorInWorldSpace          = false;
    Settings.motionVectorScale[0]                = RenderWidth != 0 ? 1.0f / static_cast<float>(RenderWidth) : 0.0f;
    Settings.motionVectorScale[1]                = RenderHeight != 0 ? 1.0f / static_cast<float>(RenderHeight) : 0.0f;
    Settings.motionVectorScale[2]                = 1.0f;
    Settings.cameraJitter[0]                     = FrameConstants.view.PixelOffset.x;
    Settings.cameraJitter[1]                     = FrameConstants.view.PixelOffset.y;
    Settings.cameraJitterPrev[0]                 = FrameConstants.previousView.PixelOffset.x;
    Settings.cameraJitterPrev[1]                 = FrameConstants.previousView.PixelOffset.y;
    Settings.frameIndex                          = Attribs.FrameIndex;
    Settings.denoisingRange                      = 20000.0f;
    Settings.enableValidation                    = Attribs.EnableValidation && RenderTargets.GetDenoiserOutValidationUAV() != nullptr;
    Settings.disocclusionThreshold               = Realtime.NRDDisocclusionThreshold;
    Settings.disocclusionThresholdAlternate      = Realtime.NRDDisocclusionThresholdAlternate;
    Settings.isDisocclusionThresholdMixAvailable = Realtime.NRDUseAlternateDisocclusionThresholdMix;
    Settings.isHistoryConfidenceAvailable        = Attribs.HistoryConfidence;
    Settings.timeDeltaBetweenFrames              = RTXPTNrdFrameTimeMilliseconds(Attribs.TimeDeltaSeconds);
    Settings.accumulationMode                    = Attribs.ResetHistory ? nrd::AccumulationMode::CLEAR_AND_RESTART : nrd::AccumulationMode::CONTINUE;
    Settings.resourceSize[0]                     = RTXPTToNrdDimension(RenderWidth);
    Settings.resourceSize[1]                     = RTXPTToNrdDimension(RenderHeight);
    Settings.resourceSizePrev[0]                 = RTXPTToNrdDimension(RenderWidth);
    Settings.resourceSizePrev[1]                 = RTXPTToNrdDimension(RenderHeight);
    Settings.rectSize[0]                         = RTXPTToNrdDimension(RenderWidth);
    Settings.rectSize[1]                         = RTXPTToNrdDimension(RenderHeight);
    Settings.rectSizePrev[0]                     = RTXPTToNrdDimension(RenderWidth);
    Settings.rectSizePrev[1]                     = RTXPTToNrdDimension(RenderHeight);
}

bool RTXPTNrdIntegration::Dispatch(IDeviceContext* pContext, const RTXPTNrdFrameAttribs& Attribs)
{
    m_Stats.LastDispatchExecuted  = false;
    m_Stats.LastSunShadowExecuted = false;
    m_Stats.LastDispatches        = 0;

    if (!IsReady())
        return Fail("RTXPT NRD integration is not ready");
    if (pContext == nullptr)
        return Fail("RTXPT NRD dispatch requires a device context");
    if (Attribs.pRenderTargets == nullptr || Attribs.pFrameConstants == nullptr || Attribs.pRealtime == nullptr)
        return Fail("RTXPT NRD dispatch requires render targets, frame constants, and realtime settings");
    if (Attribs.PlaneIndex >= kRTXPTDenoisingLayerCount)
        return Fail("RTXPT NRD dispatch plane index is out of range");
    if (Attribs.pRealtime->NRDMethod != m_Stats.Method)
        return Fail("RTXPT NRD dispatch method does not match the initialized denoiser");
    if (Attribs.SunShadow && !m_Stats.SunShadow)
        return Fail("RTXPT NRD sun shadow dispatch requires an integration created with SunShadow");

    const Uint32 RenderWidth  = Attribs.pRenderTargets->GetRenderWidth();
    const Uint32 RenderHeight = Attribs.pRenderTargets->GetRenderHeight();
    if (RenderWidth == 0 || RenderHeight == 0)
        return Fail("RTXPT NRD dispatch requires a non-zero render size");
    if (RenderWidth != m_Stats.Width || RenderHeight != m_Stats.Height)
        return Fail("RTXPT NRD dispatch render size does not match the initialized denoiser");

    nrd::Instance& Instance = m_Instance.Get();
    nrd::Result    Result   = nrd::Result::SUCCESS;
    if (m_Stats.Method == RTXPTNrdMethod::RELAX)
    {
        nrd::RelaxSettings Settings = RTXPTMakeRelaxSettings(Attribs.pRealtime->RelaxSettings);
        Result                      = nrd::SetDenoiserSettings(Instance, kRadianceIdentifier, &Settings);
    }
    else
    {
        nrd::ReblurSettings Settings = RTXPTMakeReblurSettings(Attribs.pRealtime->ReblurSettings);
        Result                       = nrd::SetDenoiserSettings(Instance, kRadianceIdentifier, &Settings);
    }
    if (Result != nrd::Result::SUCCESS)
        return Fail("Failed to set NRD denoiser settings");
    if (Attribs.SunShadow)
    {
        nrd::SigmaSettings Settings = RTXPTMakeSigmaSettings(Attribs.pRealtime->SigmaSettings, Attribs.SunDirection);
        Result                      = nrd::SetDenoiserSettings(Instance, kSunShadowIdentifier, &Settings);
        if (Result != nrd::Result::SUCCESS)
            return Fail("Failed to set NRD sun shadow denoiser settings");
    }

    nrd::CommonSettings CommonSettings;
    PopulateCommonSettings(CommonSettings, Attribs);
    Result = nrd::SetCommonSettings(Instance, CommonSettings);
    if (Result != nrd::Result::SUCCESS)
        return Fail("Failed to set NRD common settings");

    // One request for both denoisers: the common settings, and NRD's frame timing with them, are set once a frame.
    // SIGMA comes first, as in NRD-Sample; the denoisers read the same guides and write separate outputs.
    const nrd::Identifier  SunShadowAndRadiance[] = {kSunShadowIdentifier, kRadianceIdentifier};
    const nrd::Identifier* pIdentifiers           = Attribs.SunShadow ? SunShadowAndRadiance : &kRadianceIdentifier;
    const Uint32           IdentifierCount        = Attribs.SunShadow ? static_cast<Uint32>(std::size(SunShadowAndRadiance)) : 1u;

    RTXPTNrdResources Resources;
    GetResources(Attribs, Resources);
    if (!m_Instance.Execute(pContext, pIdentifiers, IdentifierCount, Resources, m_Stats.LastDispatches))
        return Fail(m_Instance.GetFailureReason().c_str());

    m_Stats.DispatchCount += m_Stats.LastDispatches;
    m_Stats.LastDispatchExecuted  = m_Stats.LastDispatches != 0;
    m_Stats.LastSunShadowExecuted = Attribs.SunShadow && m_Stats.LastDispatchExecuted;
    m_Stats.LastPlaneIndex        = Attribs.PlaneIndex;
    if (m_Stats.LastSunShadowExecuted)
        ++m_Stats.SunShadowDenoises;
    return true;
}

#endif

} // namespace Diligent
