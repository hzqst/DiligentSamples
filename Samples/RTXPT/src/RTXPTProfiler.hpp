// Copyright 2026 Diligent Graphics LLC
// Licensed under the Apache License, Version 2.0.
#pragma once

#include <array>
#include <cstddef>
#include "BasicTypes.h"

namespace Diligent
{

enum class RTXPTProfileStage : Uint32
{
    Total,
    PrefixEarly,
    Build,
    LightsBaker,
    SharcUpdate,
    SharcResolve,
    SubSampling,
    Fill,
    Guides,
    RRPrepare,
    RR,
    PostProcess,
    Merge,
    ToneMapping,
    ScenePrepare,
    SkinAndBLAS,
    TLAS,
    HostComposite,
    //RealtimeNative: every layer's NRD prepare, dispatch and merge.
    Denoise,
    NrdPrepare0,
    NrdPrepare1,
    NrdPrepare2,
    NrdDispatch0,
    NrdDispatch1,
    NrdDispatch2,
    NrdMerge0,
    NrdMerge1,
    NrdMerge2,
    //RealtimeDLSSSR: input preparation and the upscaler's evaluation.
    SuperResolutionInputs,
    SuperResolution,
    //Every mode that applies the display Bloom of its view.
    Bloom,
    //Every mode in auto exposure: the meter and adaptation of the view's HDR (RTXPTAutoExposure::Meter).
    AutoExposure,
    //Host preparation, submission and raster passes. Keep the sample CSV prefix above stable.
    FramePrepare,
    VertexBatch,
    CommandSort,
    CommandBatch,
    CommandCommit,
    Present,
    StudioSkinning,
    Shadows,
    SunShadow,
    Cascade0,
    Cascade1,
    Cascade2,
    Cascade3,
    StaticPointShadow,
    DynamicPointShadow,
    ForwardPlus,
    Sky,
    LightCulling,
    Opaque,
    Transparent,
    Assets,
    PathTracing,
    Legacy,
    Count
};


struct RTXPTProfileResult
{
    using Stage                        = RTXPTProfileStage;
    static constexpr size_t StageCount = static_cast<size_t>(Stage::Count);
    //The original sample CSV and capture schema ends with AutoExposure.
    static constexpr size_t      SampleStageCount = static_cast<size_t>(Stage::FramePrepare);
    static constexpr const char* Names[]          = {
        "Total", "PrefixEarly", "BUILD", "LightsBaker", "SHaRCUpdate", "SHaRCResolve", "SubSampling", "FILL", "Guides", "RRPrepare", "RR", "PostProcess", "Merge", "ToneMapping", "ScenePrepare", "SkinAndBLAS", "TLAS", "HostComposite", "NRD", "NRDPrepare0", "NRDPrepare1", "NRDPrepare2", "NRDDispatch0", "NRDDispatch1", "NRDDispatch2", "NRDMerge0", "NRDMerge1", "NRDMerge2", "SRInputs", "SR", "Bloom", "AutoExposure",
        "FramePrepare", "VertexBatch", "CommandSort", "CommandBatch", "CommandCommit", "Present", "StudioSkinning", "Shadows", "SunShadow", "Cascade0", "Cascade1", "Cascade2", "Cascade3", "StaticPointShadow", "DynamicPointShadow", "ForwardPlus", "Sky", "LightCulling", "Opaque", "Transparent", "Assets", "PathTracing", "Legacy"};
    static_assert(sizeof(Names) / sizeof(Names[0]) == StageCount, "Every stage needs a name");

    Uint64                         FrameNumber = 0;
    Uint64                         SourceFrame = 0;
    std::array<double, StageCount> Milliseconds;
    std::array<Uint32, StageCount> Samples{};

    //A missing pass is distinct from a measured zero. Sum disjoint occurrences in the same frame.
    RTXPTProfileResult() { Milliseconds.fill(-1); }

    void Add(Stage Pass, double Ms)
    {
        const size_t Index = static_cast<size_t>(Pass);
        if (Samples[Index]++ == 0)
            Milliseconds[Index] = Ms;
        else
            Milliseconds[Index] += Ms;
    }
};

} // namespace Diligent
