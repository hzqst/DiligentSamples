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

#include "RTXPTReflectionDenoiser.hpp"

#include "RTXPTNrdConfig.hpp"

namespace Diligent
{

bool RTXPTReflectionDenoiser::Fail(const char* Reason)
{
    m_FailureReason = Reason;
    return false;
}

#if !RTXPT_HAS_NRD

bool RTXPTReflectionDenoiser::Initialize(IRenderDevice*, IRenderStateCache*, Uint32, Uint32)
{
    return Fail(RTXPTGetNrdUnavailableReason());
}

bool RTXPTReflectionDenoiser::UpdateReady()
{
    return false;
}

bool RTXPTReflectionDenoiser::HasFailed() const
{
    return true;
}

bool RTXPTReflectionDenoiser::IsCompiling() const
{
    return false;
}

bool RTXPTReflectionDenoiser::Denoise(IDeviceContext*, const RTXPTReflectionDenoiserAttribs&)
{
    return Fail(RTXPTGetNrdUnavailableReason());
}

#else

namespace
{

// How many frames the history has, and that of the last few it is clamped to. Half of what NRD has by default follows shadows that move
// sooner.
constexpr uint32_t kHistoryFrames     = 15;
constexpr uint32_t kFastHistoryFrames = 3;

// The frames after a restart whose holes NRD fills, which have to be fewer than those of the fast history.
constexpr uint32_t kHistoryFixFrames = 2;

// The largest blur (pixels). A third of what NRD has by default keeps the edges of the light, with little more noise.
constexpr float kMaxBlurRadius = 10.0f;

nrd::ReblurSettings MakeSettings()
{
    nrd::ReblurSettings Settings;
    Settings.maxAccumulatedFrameNum     = kHistoryFrames;
    Settings.maxFastAccumulatedFrameNum = kFastHistoryFrames;
    Settings.historyFixFrameNum         = kHistoryFixFrames;
    Settings.maxBlurRadius              = kMaxBlurRadius;
    // The stabilization would have the light follow later.
    Settings.maxStabilizedFrameNum = 0;
    return Settings;
}

} // namespace

bool RTXPTReflectionDenoiser::Initialize(IRenderDevice* pDevice, IRenderStateCache* pStateCache, Uint32 Width, Uint32 Height)
{
    if (pDevice == nullptr || pStateCache == nullptr || Width == 0 || Height == 0)
        return Fail("The reflection denoiser requires a device, a state cache and a size");

    m_Width  = Width;
    m_Height = Height;

    // The passes of a frame do not depend on its camera, but NRD needs a valid one.
    constexpr float                kFieldOfView = 1.0f, kNearPlane = 0.1f, kFarPlane = 100.0f;
    RTXPTReflectionDenoiserAttribs AnyFrame;
    AnyFrame.WorldToView         = float4x4::Identity();
    AnyFrame.PreviousWorldToView = AnyFrame.WorldToView;
    AnyFrame.ViewToClip          = float4x4::Projection(kFieldOfView, 1.0f, kNearPlane, kFarPlane, false);
    AnyFrame.PreviousViewToClip  = AnyFrame.ViewToClip;

    nrd::CommonSettings FrameSettings;
    PopulateCommonSettings(AnyFrame, FrameSettings);

    const nrd::DenoiserDesc    DenoiserDesc{kIdentifier, nrd::Denoiser::REBLUR_DIFFUSE};
    RTXPTNrdInstanceCreateInfo InstanceCI;
    InstanceCI.pEngineFactory = pDevice->GetEngineFactory();
    InstanceCI.pStateCache    = pStateCache;
    InstanceCI.pDenoisers     = &DenoiserDesc;
    InstanceCI.DenoiserCount  = 1;
    InstanceCI.Width          = Width;
    InstanceCI.Height         = Height;
    // Its passes would be those of the default settings, with the stabilization.
    InstanceCI.pUsedSettings = nullptr;
    InstanceCI.Asynchronous  = true;
    if (!m_Instance.Initialize(pDevice, InstanceCI))
        return Fail(m_Instance.GetFailureReason().c_str());

    if (!CreateResources(pDevice))
        return Fail("Failed to create the resources of the reflection denoiser");
    if (!m_InputPass.Initialize(pDevice, pStateCache, "RTXPT reflection denoiser inputs", "PostProcessing/RTXPTReflectionDenoiserInputs.csh"))
        return Fail("Failed to create the input pass of the reflection denoiser");
    if (!m_OutputPass.Initialize(pDevice, pStateCache, "RTXPT reflection denoiser output", "PostProcessing/RTXPTReflectionDenoiserOutput.csh"))
        return Fail("Failed to create the output pass of the reflection denoiser");

    return true;
}

bool RTXPTReflectionDenoiser::CreateResources(IRenderDevice* pDevice)
{
    BufferDesc RaysDesc;
    RaysDesc.Name      = "RTXPT reflection denoiser pixel rays";
    RaysDesc.Size      = sizeof(RTXPTPixelRays);
    RaysDesc.Usage     = USAGE_DEFAULT;
    RaysDesc.BindFlags = BIND_UNIFORM_BUFFER;
    pDevice->CreateBuffer(RaysDesc, nullptr, &m_PixelRays);

    const auto Create = [&](const char* Name, TEXTURE_FORMAT Format, RefCntAutoPtr<ITexture>& Texture) {
        TextureDesc Desc;
        Desc.Name      = Name;
        Desc.Type      = RESOURCE_DIM_TEX_2D;
        Desc.Width     = m_Width;
        Desc.Height    = m_Height;
        Desc.Format    = Format;
        Desc.BindFlags = BIND_SHADER_RESOURCE | BIND_UNORDERED_ACCESS;
        pDevice->CreateTexture(Desc, nullptr, &Texture);
    };
    Create("RTXPT reflected view depth", TEX_FORMAT_R32_FLOAT, m_ViewZ);
    Create("RTXPT reflected normals", TEX_FORMAT_RGB10A2_UNORM, m_NormalRoughness);
    Create("RTXPT packed denoised reflections", TEX_FORMAT_RGBA16_FLOAT, m_PackedDenoised);

    return m_PixelRays && m_ViewZ && m_NormalRoughness && m_PackedDenoised;
}

bool RTXPTReflectionDenoiser::UpdateReady()
{
    if (HasFailed())
        return false;

    m_Instance.Update();
    if (m_Instance.HasFailed())
        return Fail(m_Instance.GetFailureReason().c_str());

    m_InputPass.Update();
    if (m_InputPass.HasFailed())
        return Fail("Failed to compile the input pass of the reflection denoiser");

    m_OutputPass.Update();
    if (m_OutputPass.HasFailed())
        return Fail("Failed to compile the output pass of the reflection denoiser");

    return m_InputPass.IsReady() && m_OutputPass.IsReady() && m_Instance.IsReady();
}

bool RTXPTReflectionDenoiser::HasFailed() const
{
    return m_InputPass.HasFailed() || m_OutputPass.HasFailed() || m_Instance.HasFailed();
}

bool RTXPTReflectionDenoiser::IsCompiling() const
{
    return m_InputPass.IsCompiling() || m_OutputPass.IsCompiling() || m_Instance.IsCompiling();
}

void RTXPTReflectionDenoiser::PopulateCommonSettings(const RTXPTReflectionDenoiserAttribs& Attribs, nrd::CommonSettings& Settings) const
{
    Settings = {};

    RTXPTCopyMatrixToNrd(Settings.worldToViewMatrix, Attribs.WorldToView);
    RTXPTCopyMatrixToNrd(Settings.worldToViewMatrixPrev, Attribs.PreviousWorldToView);
    RTXPTCopyMatrixToNrd(Settings.viewToClipMatrix, Attribs.ViewToClip);
    RTXPTCopyMatrixToNrd(Settings.viewToClipMatrixPrev, Attribs.PreviousViewToClip);

    // What a flat mirror shows stands still behind it, wherever the camera goes: there is no motion in the world.
    Settings.isMotionVectorInWorldSpace = true;
    for (float& Scale : Settings.motionVectorScale)
        Scale = 0.0f;

    Settings.cameraJitter[0]     = Attribs.Jitter.x;
    Settings.cameraJitter[1]     = Attribs.Jitter.y;
    Settings.cameraJitterPrev[0] = Attribs.PreviousJitter.x;
    Settings.cameraJitterPrev[1] = Attribs.PreviousJitter.y;
    Settings.denoisingRange      = kRTXPTNrdDenoisingRange;
    Settings.frameIndex          = m_FrameIndex;
    Settings.accumulationMode    = Attribs.ResetHistory ? nrd::AccumulationMode::CLEAR_AND_RESTART : nrd::AccumulationMode::CONTINUE;

    RTXPTSetNrdSize(Settings, m_Width, m_Height);
}

bool RTXPTReflectionDenoiser::Denoise(IDeviceContext* pContext, const RTXPTReflectionDenoiserAttribs& Attribs)
{
    if (pContext == nullptr || !m_InputPass.IsReady() || !m_OutputPass.IsReady() || !m_Instance.IsReady())
        return Fail("The reflection denoiser is not ready");

    pContext->UpdateBuffer(m_PixelRays, 0, sizeof(Attribs.PixelRays), &Attribs.PixelRays, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);

    // NRD also writes to its output before it is done with its input, so the output of the host holds the input, and NRD has its own.
    const bool Prepared = m_InputPass.Run(
        pContext,
        {{"g_PixelRays", m_PixelRays},
         {"t_Depth", Attribs.pDepthSRV},
         {"t_Normal", Attribs.pNormalSRV},
         {"t_Reflector", Attribs.pReflectorSRV},
         {"t_Hits", Attribs.pHitSRV},
         {"t_Light", Attribs.pLightSRV},
         {"u_ViewZ", m_ViewZ->GetDefaultView(TEXTURE_VIEW_UNORDERED_ACCESS)},
         {"u_NormalRoughness", m_NormalRoughness->GetDefaultView(TEXTURE_VIEW_UNORDERED_ACCESS)},
         {"u_PackedLight", Attribs.pDenoisedUAV}},
        m_Width, m_Height);
    if (!Prepared)
        return Fail("Failed to bind the input pass of the reflection denoiser");

    ++m_FrameIndex;

    nrd::CommonSettings FrameSettings;
    PopulateCommonSettings(Attribs, FrameSettings);

    const nrd::ReblurSettings Settings = MakeSettings();
    if (nrd::SetDenoiserSettings(m_Instance.Get(), kIdentifier, &Settings) != nrd::Result::SUCCESS ||
        nrd::SetCommonSettings(m_Instance.Get(), FrameSettings) != nrd::Result::SUCCESS)
    {
        return Fail("Failed to set the NRD settings of the reflection denoiser");
    }

    ITextureView* const pPackedDenoisedSRV = m_PackedDenoised->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE);
    ITextureView* const pPackedDenoisedUAV = m_PackedDenoised->GetDefaultView(TEXTURE_VIEW_UNORDERED_ACCESS);

    RTXPTNrdResources Resources;
    Resources.Set(nrd::ResourceType::IN_VIEWZ, m_ViewZ->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE), nullptr);
    Resources.Set(nrd::ResourceType::IN_NORMAL_ROUGHNESS, m_NormalRoughness->GetDefaultView(TEXTURE_VIEW_SHADER_RESOURCE), nullptr);
    // Scaled by 0, any finite texture has no motion. A restart clears it, so it cannot be another input.
    Resources.Set(nrd::ResourceType::IN_MV, pPackedDenoisedSRV, pPackedDenoisedUAV);
    Resources.Set(nrd::ResourceType::IN_DIFF_RADIANCE_HITDIST, Attribs.pDenoisedSRV, nullptr);
    Resources.Set(nrd::ResourceType::OUT_DIFF_RADIANCE_HITDIST, pPackedDenoisedSRV, pPackedDenoisedUAV);

    Uint32 DispatchCount = 0;
    if (!m_Instance.Execute(pContext, &kIdentifier, 1, Resources, DispatchCount))
        return Fail(m_Instance.GetFailureReason().c_str());

    if (!m_OutputPass.Run(pContext, {{"t_PackedLight", pPackedDenoisedSRV}, {"u_Light", Attribs.pDenoisedUAV}}, m_Width, m_Height))
        return Fail("Failed to bind the output pass of the reflection denoiser");

    return true;
}

#endif

} // namespace Diligent
