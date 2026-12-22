// Copyright 2026 Diligent Graphics LLC
// Licensed under the Apache License, Version 2.0.
#pragma once

#include <array>
#include <cstddef>
#include "BasicTypes.h"

namespace Diligent
{

//The passes of the sample and of its embedded renderer. A host numbers the stages of its own from Count on,
//up to RTXPTProfileResult::StageCapacity, and names them itself.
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
    Count
};

struct RTXPTProfileResult
{
    using Stage = RTXPTProfileStage;
    //The stages of the sample, which its CSV and capture schemas list in this order.
    static constexpr size_t SampleStageCount = static_cast<size_t>(Stage::Count);
    //Room for the stages of a host beyond them.
    static constexpr size_t StageCapacity = 64;

    static constexpr std::array<const char*, SampleStageCount> SampleStageNames = {
        "Total", "PrefixEarly", "BUILD", "LightsBaker", "SHaRCUpdate", "SHaRCResolve", "SubSampling", "FILL", "Guides", "RRPrepare", "RR", "PostProcess", "Merge", "ToneMapping", "ScenePrepare", "SkinAndBLAS", "TLAS", "HostComposite", "NRD", "NRDPrepare0", "NRDPrepare1", "NRDPrepare2", "NRDDispatch0", "NRDDispatch1", "NRDDispatch2", "NRDMerge0", "NRDMerge1", "NRDMerge2", "SRInputs", "SR", "Bloom", "AutoExposure"};
    static_assert(SampleStageNames.back() != nullptr, "Every stage needs a name");
    static_assert(SampleStageCount <= StageCapacity, "The stages of the sample exceed the capacity");

    Uint64                            FrameNumber = 0;
    Uint64                            SourceFrame = 0;
    std::array<double, StageCapacity> Milliseconds;
    std::array<Uint32, StageCapacity> Samples{};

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
