// Copyright 2026 Diligent Graphics LLC
// Licensed under the Apache License, Version 2.0.
#include "RTXPTViewUpscaler.hpp"
#include "RTXPTSceneRuntime.hpp"
#include <algorithm>
#include <utility>
#include <vector>

namespace Diligent
{
namespace
{
SUPER_RESOLUTION_OPTIMIZATION_TYPE ToUpscalerOptimizationType(RTXPTUpscaleQuality Quality)
{
    switch (Quality)
    {
        case RTXPTUpscaleQuality::Native: return SUPER_RESOLUTION_OPTIMIZATION_TYPE_NATIVE;
        case RTXPTUpscaleQuality::Quality: return SUPER_RESOLUTION_OPTIMIZATION_TYPE_HIGH_QUALITY;
        case RTXPTUpscaleQuality::Balanced: return SUPER_RESOLUTION_OPTIMIZATION_TYPE_BALANCED;
        case RTXPTUpscaleQuality::Performance: return SUPER_RESOLUTION_OPTIMIZATION_TYPE_HIGH_PERFORMANCE;
        default: return SUPER_RESOLUTION_OPTIMIZATION_TYPE_COUNT;
    }
}
} // namespace

const char* GetRTXPTSuperResolutionProviderString(RTXPTSuperResolutionProvider Provider)
{
    switch (Provider)
    {
        case RTXPTSuperResolutionProvider::Auto: return "Auto";
        case RTXPTSuperResolutionProvider::DLSS: return "DLSS";
        case RTXPTSuperResolutionProvider::DirectSR: return "DirectSR";
        case RTXPTSuperResolutionProvider::FSR: return "FSR";
        default: return "unknown";
    }
}

RTXPTErrorCode RTXPTViewUpscaler::Initialize(const RTXPTViewUpscalerCreateInfo& CreateInfo)
{
    const auto Code = InitializeFeature(CreateInfo);
    if (Code != RTXPTErrorCode::Ok)
        ++m_Info.Failures;
    return Code;
}

RTXPTErrorCode RTXPTViewUpscaler::Query(const RTXPTViewUpscalerCreateInfo& CreateInfo)
{
    SuperResolutionInfo Variant;
    SuperResolutionDesc Desc;
    return Select(CreateInfo, Variant, Desc);
}

//Auto takes the first of DLSS, temporal FSR (FSR 4 or 3.1, depending on the device), DirectSR and spatial FSR (FSR 1)
//whose exact query succeeds, and that keeps the coverage when asked to; an explicit provider is never substituted.
//Explicit FSR uses the spatial variant when the temporal one is unavailable, fails its query or cannot keep the coverage.
RTXPTErrorCode RTXPTViewUpscaler::Select(const RTXPTViewUpscalerCreateInfo& CreateInfo, SuperResolutionInfo& Variant, SuperResolutionDesc& Desc)
{
    if (!CreateInfo.Factory)
        return RTXPTErrorCode::SuperResolutionFactoryUnavailable;
    const auto Optimization = ToUpscalerOptimizationType(CreateInfo.Quality);
    if (Optimization == SUPER_RESOLUTION_OPTIMIZATION_TYPE_COUNT)
        return RTXPTErrorCode::SuperResolutionQueryFailed;
    if (CreateInfo.Provider < RTXPTSuperResolutionProvider::Auto || CreateInfo.Provider > RTXPTSuperResolutionProvider::FSR)
        return RTXPTErrorCode::InvalidArgument;
    Uint32 Count = 0;
    CreateInfo.Factory->EnumerateVariants(Count, nullptr);
    std::vector<SuperResolutionInfo> Variants(Count);
    if (Count)
        CreateInfo.Factory->EnumerateVariants(Count, Variants.data());
    Variants.resize(Count);
    struct Candidate
    {
        RTXPTSuperResolutionProvider Requested;
        SUPER_RESOLUTION_PROVIDER    Provider;
        SUPER_RESOLUTION_TYPE        Type;
    };
    constexpr Candidate Candidates[] = {
        {RTXPTSuperResolutionProvider::DLSS, SUPER_RESOLUTION_PROVIDER_DLSS, SUPER_RESOLUTION_TYPE_TEMPORAL},
        {RTXPTSuperResolutionProvider::FSR, SUPER_RESOLUTION_PROVIDER_FSR, SUPER_RESOLUTION_TYPE_TEMPORAL},
        {RTXPTSuperResolutionProvider::DirectSR, SUPER_RESOLUTION_PROVIDER_DIRECTSR, SUPER_RESOLUTION_TYPE_TEMPORAL},
        {RTXPTSuperResolutionProvider::FSR, SUPER_RESOLUTION_PROVIDER_FSR, SUPER_RESOLUTION_TYPE_SPATIAL},
    };
    //The first failure of an explicit provider, reported when none of its variants can be used.
    auto ExplicitFailure = RTXPTErrorCode::Ok;
    for (const auto& [Requested, Provider, Type] : Candidates)
    {
        if (CreateInfo.Provider != RTXPTSuperResolutionProvider::Auto && CreateInfo.Provider != Requested)
            continue;
        //DirectSR can enumerate several variants. The first temporal one is the initial policy, even if its query fails.
        const auto Found = std::find_if(Variants.begin(), Variants.end(), [Provider = Provider, Type = Type](const auto& Variant) {
            return Variant.Provider == Provider && Variant.Type == Type;
        });
        if (Found == Variants.end())
            continue;
        if (CreateInfo.KeepCoverage && Found->Type == SUPER_RESOLUTION_TYPE_TEMPORAL)
        {
            if (ExplicitFailure == RTXPTErrorCode::Ok)
                ExplicitFailure = RTXPTErrorCode::SuperResolutionCoverageUnavailable;
            continue;
        }
        SuperResolutionSourceSettingsAttribs Query;
        Query.VariantId        = Found->VariantId;
        Query.OutputWidth      = CreateInfo.DisplaySize.Width;
        Query.OutputHeight     = CreateInfo.DisplaySize.Height;
        Query.OutputFormat     = TEX_FORMAT_RGBA16_FLOAT;
        Query.OptimizationType = Optimization;
        SuperResolutionSourceSettings Source;
        SuperResolutionDesc           Selected;
        if (CreateInfo.Factory->GetSourceSettings(Query, Source) != SUPER_RESOLUTION_SOURCE_SETTINGS_STATUS_SUCCESS ||
            !MakeDesc(Query, Source, CreateInfo.DepthFormat, Selected))
        {
            if (ExplicitFailure == RTXPTErrorCode::Ok)
                ExplicitFailure = RTXPTErrorCode::SuperResolutionQueryFailed;
            continue;
        }
        if (Found->Type != SUPER_RESOLUTION_TYPE_TEMPORAL)
        {
            Selected.DepthFormat    = TEX_FORMAT_UNKNOWN;
            Selected.MotionFormat   = TEX_FORMAT_UNKNOWN;
            Selected.ExposureFormat = TEX_FORMAT_UNKNOWN;
        }
        Variant = *Found;
        Desc    = Selected;
        return RTXPTErrorCode::Ok;
    }
    if (CreateInfo.Provider != RTXPTSuperResolutionProvider::Auto && ExplicitFailure != RTXPTErrorCode::Ok)
        return ExplicitFailure;
    switch (CreateInfo.Provider)
    {
        case RTXPTSuperResolutionProvider::Auto: return RTXPTErrorCode::SuperResolutionQueryFailed;
        case RTXPTSuperResolutionProvider::DLSS: return RTXPTErrorCode::SuperResolutionUnavailable;
        case RTXPTSuperResolutionProvider::DirectSR: return RTXPTErrorCode::DirectSRUnavailable;
        case RTXPTSuperResolutionProvider::FSR: return RTXPTErrorCode::FSRUnavailable;
        default: return RTXPTErrorCode::InvalidArgument;
    }
}

RTXPTErrorCode RTXPTViewUpscaler::InitializeFeature(const RTXPTViewUpscalerCreateInfo& CreateInfo)
{
    m_Feature.Release();
    m_Factory          = CreateInfo.Factory;
    m_Info             = {};
    m_Info.Provider    = CreateInfo.Provider;
    m_Info.Quality     = CreateInfo.Quality;
    m_Info.DisplaySize = CreateInfo.DisplaySize;
    m_FrameIndex       = 0;
    m_Pending          = false;
    m_RequireReset     = true;
    m_Type             = SUPER_RESOLUTION_TYPE_SPATIAL;
    m_CapFlags         = SUPER_RESOLUTION_TEMPORAL_CAP_FLAG_NONE;
    m_HasSelection     = false;
    m_Desc             = {};
    SuperResolutionInfo Variant;
    const auto          Code = Select(CreateInfo, Variant, m_Desc);
    if (Code != RTXPTErrorCode::Ok)
        return Code;
    m_Type                = Variant.Type;
    m_CapFlags            = IsTemporal() ? Variant.TemporalCapFlags : SUPER_RESOLUTION_TEMPORAL_CAP_FLAG_NONE;
    m_Info.Variant        = Variant.Name;
    m_Info.ActualProvider = Variant.Provider;
    m_Info.RenderSize     = {m_Desc.InputWidth, m_Desc.InputHeight};
    m_HasSelection        = true;
    //The ignore-history mask becomes the reactive mask of a variant that only has the latter (see Execute).
    if (IsTemporal() && !SupportsIgnoreHistoryMask() && SupportsReactiveMask())
        m_Desc.ReactiveMaskFormat = IgnoreHistoryMaskFormat;
    m_Factory->CreateSuperResolution(m_Desc, &m_Feature);
    if (!m_Feature)
        return RTXPTErrorCode::SuperResolutionCreateFailed;
    return RTXPTErrorCode::Ok;
}

RTXPTErrorCode RTXPTViewUpscaler::RetryCreate()
{
    if (m_Feature)
        return RTXPTErrorCode::Ok;
    if (!m_HasSelection)
        return RTXPTErrorCode::SuperResolutionQueryFailed;
    m_Factory->CreateSuperResolution(m_Desc, &m_Feature);
    if (!m_Feature)
    {
        RecordInputFailure();
        return RTXPTErrorCode::SuperResolutionCreateFailed;
    }
    return RTXPTErrorCode::Ok;
}

float2 RTXPTViewUpscaler::GetJitter() const
{
    float2 Jitter{0, 0};
    if (m_Feature && IsTemporal())
        m_Feature->GetJitterOffset(m_FrameIndex, Jitter.x, Jitter.y);
    return Jitter;
}

RTXPTErrorCode RTXPTViewUpscaler::Execute(const ExecuteSuperResolutionAttribs& Attribs, bool InvalidSurfaceHistory)
{
    if (!m_Feature)
        return RTXPTErrorCode::SuperResolutionUnavailable;
    auto Execute = Attribs;
    if (!IsTemporal())
    {
        Execute.JitterX = Execute.JitterY    = 0;
        Execute.pDepthTextureSRV             = nullptr;
        Execute.pMotionVectorsSRV            = nullptr;
        Execute.pIgnoreHistoryMaskTextureSRV = nullptr;
    }
    else if (!SupportsIgnoreHistoryMask())
    {
        //A reactive mask of 1 uses the current frame only, as the ignore-history mask asks.
        if (SupportsReactiveMask() && !Execute.pReactiveMaskTextureSRV)
            Execute.pReactiveMaskTextureSRV = Execute.pIgnoreHistoryMaskTextureSRV;
        Execute.pIgnoreHistoryMaskTextureSRV = nullptr;
    }
    if (m_Feature->GetDesc().ExposureFormat == TEX_FORMAT_UNKNOWN)
        Execute.pExposureTextureSRV = nullptr;
    if (m_Feature->GetDesc().ReactiveMaskFormat == TEX_FORMAT_UNKNOWN)
        Execute.pReactiveMaskTextureSRV = nullptr;
    Execute.ResetHistory = Execute.ResetHistory || m_RequireReset;
    if (IsTemporal() && !SupportsHistoryMask() && InvalidSurfaceHistory)
        Execute.ResetHistory = True;
    if (!m_Feature->Execute(Execute))
    {
        ++m_Info.Failures;
        InvalidateFrame();
        //DLSS and temporal FSR create the native feature on their first Execute.
        const bool CreatesOnExecute = m_Info.ActualProvider == SUPER_RESOLUTION_PROVIDER_DLSS || (m_Info.ActualProvider == SUPER_RESOLUTION_PROVIDER_FSR && IsTemporal());
        return !m_Info.Executes && CreatesOnExecute ? RTXPTErrorCode::SuperResolutionCreateFailed : RTXPTErrorCode::SuperResolutionExecuteFailed;
    }
    ++m_Info.Executes;
    m_Info.Resets += Execute.ResetHistory ? 1u : 0u;
    m_PendingJitter = {Execute.JitterX, Execute.JitterY};
    m_PendingReset  = Execute.ResetHistory;
    m_Pending       = true;
    return RTXPTErrorCode::Ok;
}

void RTXPTViewUpscaler::CommitFrame()
{
    if (!m_Pending)
        return;
    m_Info.Jitter    = m_PendingJitter;
    m_Info.LastReset = m_PendingReset;
    ++m_FrameIndex;
    m_Pending      = false;
    m_RequireReset = false;
}

void RTXPTViewUpscaler::InvalidateFrame()
{
    m_Pending      = false;
    m_RequireReset = true;
}

void RTXPTViewUpscaler::RecordInputFailure()
{
    ++m_Info.Failures;
    InvalidateFrame();
}
} // namespace Diligent
