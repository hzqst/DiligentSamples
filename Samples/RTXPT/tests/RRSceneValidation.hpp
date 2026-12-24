/* Copyright 2026 Diligent Graphics LLC
 * Licensed under the Apache License, Version 2.0.
 */
#pragma once

// Included by RTXPTSample.cpp after the class definition, and after Float16.hpp.
namespace
{
// Pixels whose RR motion ends outside the previous image, so that RR takes no history for them.
Uint32 CountRRPixelsWithoutHistory(IRenderDevice* Device, IDeviceContext* Context, ITexture* Motion)
{
    // Keep in sync with kRROutsideImageScale in DenoisingGuidesRR.hlsli.
    constexpr float OutsideImageScale = 2.0f;

    TextureDesc Desc    = Motion->GetDesc();
    Desc.Name           = "RR validation motion readback";
    Desc.BindFlags      = BIND_NONE;
    Desc.Usage          = USAGE_STAGING;
    Desc.CPUAccessFlags = CPU_ACCESS_READ;
    RefCntAutoPtr<ITexture> Readback;
    Device->CreateTexture(Desc, nullptr, &Readback);
    VERIFY_EXPR(Readback != nullptr);
    CopyTextureAttribs Copy{Motion, RESOURCE_STATE_TRANSITION_MODE_TRANSITION, Readback, RESOURCE_STATE_TRANSITION_MODE_TRANSITION};
    Context->CopyTexture(Copy);
    Context->WaitForIdle();
    MappedTextureSubresource Mapped;
    Context->MapTextureSubresource(Readback, 0, 0, MAP_READ, MAP_FLAG_DO_NOT_WAIT, nullptr, Mapped);
    VERIFY_EXPR(Mapped.pData != nullptr);

    const Uint16 OutsideX = Float16{OutsideImageScale * static_cast<float>(Desc.Width)}.Raw();
    const Uint16 OutsideY = Float16{OutsideImageScale * static_cast<float>(Desc.Height)}.Raw();
    Uint32       Count    = 0;
    for (Uint32 Y = 0; Y < Desc.Height; ++Y)
    {
        const Uint16* Row = reinterpret_cast<const Uint16*>(static_cast<const Uint8*>(Mapped.pData) + Y * Mapped.Stride);
        for (Uint32 X = 0; X < Desc.Width; ++X)
            Count += Row[2 * X] == OutsideX && Row[2 * X + 1] == OutsideY ? 1u : 0u;
    }
    Context->UnmapTextureSubresource(Readback, 0, 0);
    return Count;
}
} // namespace

// This opt-in sequence exercises the production scene, frame scheduler and post-processing passes.
void RTXPTSample::RunRayReconstructionValidation(double CurrTime)
{
    if (!m_ValidateRayReconstruction)
        return;
    constexpr Uint32 FramesPerStage = 32;
    constexpr Uint32 StageCount     = 19;
    const Uint32     Frame          = m_RayReconstructionValidationFrame++;
    auto&            RR             = m_PostProcessPipeline.GetRayReconstructionPass();
    if (Frame != 0 && Frame <= StageCount * FramesPerStage)
    {
        if (!m_LastFrameSucceeded || (m_RealtimeUI.RealtimeMode && m_RealtimeUI.RealtimeAA == RTXPTRealtimeAAMode::DLSSRR && !RR.GetStats().LastExecute))
        {
            ++m_RayReconstructionValidationFailures;
            LOG_ERROR_MESSAGE("RR scene validation failed at frame ", Frame - 1, ": ", m_RealtimePathTraceStatus);
        }
    }
    if (Frame != 0 && Frame <= StageCount * FramesPerStage && Frame % FramesPerStage == 0)
    {
        // Smooth motion and environment table changes must retain light feedback,
        // even when image-denoiser history is invalidated independently.
        if ((Frame == 2 * FramesPerStage || (Frame >= 12 * FramesPerStage && Frame <= 14 * FramesPerStage)) &&
            m_LightsBaker.GetFeedbackHistoryFrameCount() <= FramesPerStage)
        {
            ++m_RayReconstructionValidationFailures;
            LOG_ERROR_MESSAGE("Light feedback history was reset during camera/environment changes at frame ", Frame);
        }
        if (Frame == 2 * FramesPerStage)
        {
            // The camera moved in the last frame, which restarted the accumulation, but no surface is lost.
            const Uint32 LostPixels = CountRRPixelsWithoutHistory(m_pDevice, m_pImmediateContext, m_RenderTargets.GetRRMotionVectorsSRV()->GetTexture());
            LOG_INFO_MESSAGE("RR pixels without history after smooth camera motion: ", LostPixels);
            if (LostPixels != 0)
            {
                ++m_RayReconstructionValidationFailures;
                LOG_ERROR_MESSAGE("Smooth camera motion dropped the RR history of ", LostPixels, " pixels");
            }
        }
        LOG_INFO_MESSAGE("RR validation stage ", Frame / FramesPerStage - 1, " wall time: ",
                         (CurrTime - m_RayReconstructionValidationStageStart) * 1000.0 / FramesPerStage,
                         " ms/frame (includes stage setup)");
        if (Frame >= 15 * FramesPerStage)
        {
            const auto& RTStats = m_RayTracingPass.GetStats();
            if (!RTStats.Ready ||
                RTStats.NEECandidateSamples != static_cast<Uint32>(m_ReferenceUI.NEECandidateSamples) ||
                RTStats.NEEFullSamples != static_cast<Uint32>(m_ReferenceUI.NEEFullSamples))
            {
                ++m_RayReconstructionValidationFailures;
                LOG_ERROR_MESSAGE("NEE shader permutation did not follow the changed sampling settings");
            }
            LOG_INFO_MESSAGE("NEE permutation validated: candidates=", RTStats.NEECandidateSamples,
                             ", full=", RTStats.NEEFullSamples);
        }
    }
    if (Frame == StageCount * FramesPerStage)
    {
        LOG_INFO_MESSAGE("RR scene validation finished: failures=", m_RayReconstructionValidationFailures,
                         ", RR executions=", RR.GetStats().ExecuteCount, ", creates=", RR.GetStats().CreateCount,
                         ", history resets=", RR.GetStats().ResetCount);
        std::fflush(stdout);
        return;
    }
    if (Frame >= StageCount * FramesPerStage)
        return;
    const Uint32 Stage = Frame / FramesPerStage;
    if (Stage == 1)
    {
        constexpr float CameraStep = 0.0025f; // Keep the convergence-test camera inside the room.
        m_Camera.SetPos(m_Camera.GetPos() + float3{CameraStep, 0.0f, 0.0f});
    }
    if (Frame % FramesPerStage != 0)
        return;
    LOG_INFO_MESSAGE("RR scene validation stage ", Stage, " starts at frame ", Frame);
    m_RayReconstructionValidationStageStart = CurrTime;
    std::fflush(stdout);
    switch (Stage)
    {
        case 0:
            m_RealtimeUI.RealtimeMode           = true;
            m_RealtimeUI.RealtimeAA             = RTXPTRealtimeAAMode::DLSSRR;
            m_RayReconstructionSettings.Quality = RAY_RECONSTRUCTION_QUALITY_QUALITY;
            break;
        case 1: // Smooth camera motion retains the temporal history.
            return;
        case 2: // Explicit camera/scene history invalidation.
            RequestRealtimeCachesReset("RR validation history reset");
            break;
        case 3:
            m_RayReconstructionSettings.Quality = RAY_RECONSTRUCTION_QUALITY_NATIVE;
            break;
        case 4:
        {
#if PLATFORM_WIN32
            // Drive WM_SIZE through the real window/framework path so ImGui,
            // swap chain and sample agree on the new render surface dimensions.
            HWND Window = static_cast<HWND>(ImGui::GetMainViewport()->PlatformHandleRaw);
            RECT Rect   = {0, 0, 768, 432};
            if (Window == nullptr ||
                !AdjustWindowRectEx(&Rect, static_cast<DWORD>(GetWindowLongPtr(Window, GWL_STYLE)), FALSE,
                                    static_cast<DWORD>(GetWindowLongPtr(Window, GWL_EXSTYLE))) ||
                !SetWindowPos(Window, nullptr, 0, 0, Rect.right - Rect.left, Rect.bottom - Rect.top,
                              SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE))
            {
                ++m_RayReconstructionValidationFailures;
                LOG_ERROR_MESSAGE("RR validation could not resize the native window");
            }
#else
            LOG_WARNING_MESSAGE("RR validation automatic window resize is Windows-only; resize manually on this platform");
#endif
            break;
        }
        case 5:
            m_RealtimeUI.RealtimeMode = false;
            break;
        case 6:
        case 7:
        case 8:
            if ((m_pDevice->GetTextureFormatInfoExt(TEX_FORMAT_RGB10A2_UNORM).BindFlags & BIND_UNORDERED_ACCESS) == 0)
            {
                // NRD's normal/roughness input needs an RGB10A2 UAV; without it these realtime modes cannot allocate.
                LOG_WARNING_MESSAGE("RR validation: NRD/TAA/SR mode regression skipped (RGB10A2 UAV unsupported)");
                m_RealtimeUI.RealtimeMode = false;
                break;
            }
            m_RealtimeUI.RealtimeMode       = true;
            m_RealtimeUI.RealtimeAA         = Stage == 7 ? RTXPTRealtimeAAMode::SuperResolution : RTXPTRealtimeAAMode::TAA;
            m_RealtimeUI.StandaloneDenoiser = Stage == 8;
            break;
        case 9:
            m_RealtimeUI.RealtimeMode           = true;
            m_RealtimeUI.RealtimeAA             = RTXPTRealtimeAAMode::DLSSRR;
            m_RayReconstructionSettings.Quality = RAY_RECONSTRUCTION_QUALITY_QUALITY;
            break;
        case 10:
            if (m_pDevice->GetDeviceInfo().Type == RENDER_DEVICE_TYPE_D3D12)
                m_RayReconstructionSettings.Preset = RAY_RECONSTRUCTION_DLSS_PRESET_E;
            RequestAccumulationReset("RR validation lighting change");
            m_LightIntensityScale *= 0.8f;
            break;
        case 11:
            m_EnvIntensity *= 2.0f;
            m_EnvMapBakerSettingsDirty = true;
            return;
        case 12:
            m_ReferenceUI.EnvironmentMapEnabled = false;
            m_EnvMapBakerSettingsDirty          = true;
            return;
        case 13:
            m_ReferenceUI.EnvironmentMapEnabled = true;
            m_EnvMapBakerSettingsDirty          = true;
            return;
        case 14: // Zero full samples must compile out NEE without invalid bindings.
            m_ReferenceUI.NEEFullSamples = 0;
            break;
        case 15: // Exercise a single proposal and multiple complete samples.
            m_ReferenceUI.NEECandidateSamples = 1;
            m_ReferenceUI.NEEFullSamples      = 2;
            break;
        case 16:
            m_ReferenceUI.NEECandidateSamples = 8;
            break;
        case 17: // Reference has its own MIS/shader permutation.
            m_RealtimeUI.RealtimeMode         = false;
            m_ReferenceUI.NEECandidateSamples = 1;
            m_ReferenceUI.NEEFullSamples      = 1;
            break;
        case 18: // Restore the default permutation, including its cache path.
            m_RealtimeUI.RealtimeMode         = true;
            m_ReferenceUI.NEECandidateSamples = 5;
            m_ReferenceUI.NEEFullSamples      = 1;
            break;
    }
    RequestRealtimeCachesReset("RR scene validation stage changed");
}
