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

#include "RTXPTAmbientOcclusionDenoiser.hpp"

#include "RTXPTNrdConfig.hpp"

namespace Diligent
{

bool RTXPTAmbientOcclusionDenoiser::Fail(const char* Reason)
{
    m_FailureReason = Reason;
    return false;
}

#if !RTXPT_HAS_NRD

bool RTXPTAmbientOcclusionDenoiser::Initialize(IRenderDevice*, IRenderStateCache*, Uint32, Uint32)
{
    return Fail(RTXPTGetNrdUnavailableReason());
}

bool RTXPTAmbientOcclusionDenoiser::UpdateReady()
{
    return false;
}

bool RTXPTAmbientOcclusionDenoiser::HasFailed() const
{
    return true;
}

bool RTXPTAmbientOcclusionDenoiser::IsCompiling() const
{
    return false;
}

bool RTXPTAmbientOcclusionDenoiser::Denoise(IDeviceContext*, const RTXPTOcclusionDenoiserAttribs&)
{
    return Fail(RTXPTGetNrdUnavailableReason());
}

#else

namespace
{

// The share of the view depth that NRD adds to the length of the rays to normalize distances. It has to be more than 0.
constexpr float kDepthShare = 1e-6f;

// REBLUR clamps its history to that of the last few frames by this many standard deviations, as NRD advises for occlusion.
constexpr float kFastHistorySigma = 1.1f;

nrd::ReblurSettings MakeSettings(float Radius)
{
    nrd::ReblurSettings Settings;
    Settings.hitDistanceParameters.A       = Radius;
    Settings.hitDistanceParameters.B       = kDepthShare;
    Settings.hitDistanceParameters.C       = 1.0f;
    Settings.fastHistoryClampingSigmaScale = kFastHistorySigma;
    // It would take the few rays that find a near surface for outliers.
    Settings.enableAntiFirefly = false;
    // Tells all materials apart: those of the inputs are the scene and the surfaces that took no rays.
    Settings.minMaterialForDiffuse = 0;
    return Settings;
}

} // namespace

bool RTXPTAmbientOcclusionDenoiser::Initialize(IRenderDevice* pDevice, IRenderStateCache* pStateCache, Uint32 Width, Uint32 Height)
{
    if (pDevice == nullptr || pStateCache == nullptr || Width == 0 || Height == 0)
        return Fail("The occlusion denoiser requires a device, a state cache and a size");

    m_Width  = Width;
    m_Height = Height;

    // The passes of a frame do not depend on its camera, but NRD needs a valid one.
    constexpr float               kFieldOfView = 1.0f, kNearPlane = 0.1f, kFarPlane = 100.0f;
    RTXPTOcclusionDenoiserAttribs AnyFrame;
    AnyFrame.WorldToView         = float4x4::Identity();
    AnyFrame.PreviousWorldToView = AnyFrame.WorldToView;
    AnyFrame.ViewToClip          = float4x4::Projection(kFieldOfView, 1.0f, kNearPlane, kFarPlane, false);
    AnyFrame.PreviousViewToClip  = AnyFrame.ViewToClip;

    nrd::CommonSettings FrameSettings;
    PopulateCommonSettings(AnyFrame, FrameSettings);

    const nrd::DenoiserDesc    DenoiserDesc{kIdentifier, nrd::Denoiser::REBLUR_DIFFUSE_OCCLUSION};
    RTXPTNrdInstanceCreateInfo InstanceCI;
    InstanceCI.pEngineFactory = pDevice->GetEngineFactory();
    InstanceCI.pStateCache    = pStateCache;
    InstanceCI.pDenoisers     = &DenoiserDesc;
    InstanceCI.DenoiserCount  = 1;
    InstanceCI.Width          = Width;
    InstanceCI.Height         = Height;
    InstanceCI.pUsedSettings  = &FrameSettings;
    InstanceCI.Asynchronous   = true;
    if (!m_Instance.Initialize(pDevice, InstanceCI))
        return Fail(m_Instance.GetFailureReason().c_str());

    if (!CreateInputTextures(pDevice))
        return false;

    const bool Created = m_InputPass.Initialize(pDevice, pStateCache, "RTXPT occlusion denoiser inputs", "PostProcessing/RTXPTOcclusionDenoiserInputs.csh");
    return Created ? true : Fail("Failed to create the input pass of the occlusion denoiser");
}

bool RTXPTAmbientOcclusionDenoiser::CreateInputTextures(IRenderDevice* pDevice)
{
    const auto Create = [&](const char* Name, TEXTURE_FORMAT Format, RefCntAutoPtr<ITexture>& Texture) {
        TextureDesc Desc;
        Desc.Name      = Name;
        Desc.Type      = RESOURCE_DIM_TEX_2D;
        Desc.Width     = m_Width;
        Desc.Height    = m_Height;
        Desc.Format    = Format;
        Desc.BindFlags = BIND_SHADER_RESOURCE | BIND_UNORDERED_ACCESS;
        pDevice->CreateTexture(Desc, nullptr, &Texture);
        return Texture != nullptr;
    };

    const bool Created =
        Create("RTXPT occlusion view depth", TEX_FORMAT_R32_FLOAT, m_ViewZ) &&
        Create("RTXPT occlusion normals", TEX_FORMAT_RGB10A2_UNORM, m_NormalRoughness) &&
        Create("RTXPT occlusion motion vectors", TEX_FORMAT_RGBA16_FLOAT, m_MotionVectors);
    return Created ? true : Fail("Failed to create the inputs of the occlusion denoiser");
}

bool RTXPTAmbientOcclusionDenoiser::UpdateReady()
{
    if (HasFailed())
        return false;

    m_Instance.Update();
    if (m_Instance.HasFailed())
        return Fail(m_Instance.GetFailureReason().c_str());

    m_InputPass.Update();
    if (m_InputPass.HasFailed())
        return Fail("Failed to compile the input pass of the occlusion denoiser");

    return m_InputPass.IsReady() && m_Instance.IsReady();
}

bool RTXPTAmbientOcclusionDenoiser::HasFailed() const
{
    return m_InputPass.HasFailed() || m_Instance.HasFailed();
}

bool RTXPTAmbientOcclusionDenoiser::IsCompiling() const
{
    return m_InputPass.IsCompiling() || m_Instance.IsCompiling();
}

bool RTXPTAmbientOcclusionDenoiser::PrepareInputs(IDeviceContext* pContext, const RTXPTOcclusionDenoiserAttribs& Attribs)
{
    const bool Prepared = m_InputPass.Run(
        pContext,
        {{"t_Depth", Attribs.pDepthSRV},
         {"t_Normal", Attribs.pNormalSRV},
         {"t_Motion", Attribs.pMotionSRV},
         {"u_ViewZ", m_ViewZ->GetDefaultView(TEXTURE_VIEW_UNORDERED_ACCESS)},
         {"u_NormalRoughness", m_NormalRoughness->GetDefaultView(TEXTURE_VIEW_UNORDERED_ACCESS)},
         {"u_MotionVectors", m_MotionVectors->GetDefaultView(TEXTURE_VIEW_UNORDERED_ACCESS)}},
        m_Width, m_Height);
    return Prepared ? true : Fail("Failed to bind the input pass of the occlusion denoiser");
}

void RTXPTAmbientOcclusionDenoiser::PopulateCommonSettings(const RTXPTOcclusionDenoiserAttribs& Attribs, nrd::CommonSettings& Settings) const
{
    Settings = {};

    RTXPTCopyMatrixToNrd(Settings.worldToViewMatrix, Attribs.WorldToView);
    RTXPTCopyMatrixToNrd(Settings.worldToViewMatrixPrev, Attribs.PreviousWorldToView);
    RTXPTCopyMatrixToNrd(Settings.viewToClipMatrix, Attribs.ViewToClip);
    RTXPTCopyMatrixToNrd(Settings.viewToClipMatrixPrev, Attribs.PreviousViewToClip);

    Settings.motionVectorScale[0] = 1.0f / static_cast<float>(m_Width);
    Settings.motionVectorScale[1] = 1.0f / static_cast<float>(m_Height);
    Settings.motionVectorScale[2] = 1.0f;
    Settings.cameraJitter[0]      = Attribs.Jitter.x;
    Settings.cameraJitter[1]      = Attribs.Jitter.y;
    Settings.cameraJitterPrev[0]  = Attribs.PreviousJitter.x;
    Settings.cameraJitterPrev[1]  = Attribs.PreviousJitter.y;
    Settings.denoisingRange       = kRTXPTNrdDenoisingRange;
    Settings.frameIndex           = m_FrameIndex;
    Settings.accumulationMode     = Attribs.ResetHistory ? nrd::AccumulationMode::CLEAR_AND_RESTART : nrd::AccumulationMode::CONTINUE;

    RTXPTSetNrdSize(Settings, m_Width, m_Height);
}

bool RTXPTAmbientOcclusionDenoiser::Denoise(IDeviceContext* pContext, const RTXPTOcclusionDenoiserAttribs& Attribs)
{
    if (pContext == nullptr || !m_InputPass.IsReady() || !m_Instance.IsReady())
        return Fail("The occlusion denoiser is not ready");
    if (!PrepareInputs(pContext, Attribs))
        return false;

    ++m_FrameIndex;

    nrd::CommonSettings FrameSettings;
    PopulateCommonSettings(Attribs, FrameSettings);

    const nrd::ReblurSettings Settings = MakeSettings(Attribs.Radius);
    if (nrd::SetDenoiserSettings(m_Instance.Get(), kIdentifier, &Settings) != nrd::Result::SUCCESS ||
        nrd::SetCommonSettings(m_Instance.Get(), FrameSettings) != nrd::Result::SUCCESS)
    {
        return Fail("Failed to set the NRD settings of the occlusion denoiser");
    }

    RTXPTNrdResources Resources;
    Resources.Set(nrd::ResourceType::IN_VIEWZ, m_ViewZ->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE), nullptr);
    Resources.Set(nrd::ResourceType::IN_NORMAL_ROUGHNESS, m_NormalRoughness->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE), nullptr);
    Resources.Set(nrd::ResourceType::IN_MV, m_MotionVectors->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE), nullptr);
    Resources.Set(nrd::ResourceType::IN_DIFF_HITDIST, Attribs.pDistanceSRV, nullptr);
    Resources.Set(nrd::ResourceType::OUT_DIFF_HITDIST, Attribs.pOcclusionSRV, Attribs.pOcclusionUAV);

    Uint32 DispatchCount = 0;
    if (!m_Instance.Execute(pContext, &kIdentifier, 1, Resources, DispatchCount))
        return Fail(m_Instance.GetFailureReason().c_str());

    return true;
}

#endif

} // namespace Diligent
