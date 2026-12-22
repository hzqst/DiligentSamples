// Copyright 2026 Diligent Graphics LLC
// Licensed under the Apache License, Version 2.0.
#pragma once

#include "RTXPTProfiler.hpp"
#include "DebugUtilities.hpp"
#include <chrono>

namespace Diligent
{

//One stream per submission thread. Scopes may nest with distinct stages. Sequential occurrences
//of a stage accumulate. The host joins this result to asynchronous GPU samples by SourceFrame.
class RTXPTCpuProfiler
{
public:
    using Stage  = RTXPTProfileStage;
    using Result = RTXPTProfileResult;

    class Scope
    {
    public:
        Scope(RTXPTCpuProfiler* Profiler, Stage Pass) :
            m_Profiler{Profiler}, m_Stage{Pass}
        {
            if (m_Profiler)
                m_Profiler->Begin(m_Stage);
        }
        ~Scope()
        {
            if (m_Profiler)
                m_Profiler->End(m_Stage);
        }
        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;

    private:
        RTXPTCpuProfiler* m_Profiler;
        Stage             m_Stage;
    };

    void StartFrame(Uint64 SourceFrame)
    {
        m_Current             = Result{};
        m_Current.SourceFrame = SourceFrame;
        m_Current.FrameNumber = ++m_FrameNumber;
        m_Depth.fill(0);
        Begin(Stage::Total);
    }

    void Begin(Stage Pass)
    {
        const size_t Index  = static_cast<size_t>(Pass);
        const bool   Nested = m_Depth[Index]++ != 0;
        VERIFY(!Nested, "A stage must not nest in itself: only its outer interval is measured");
        if (!Nested)
            m_Starts[Index] = Clock::now();
    }

    void End(Stage Pass)
    {
        const size_t Index = static_cast<size_t>(Pass);
        VERIFY(m_Depth[Index] != 0, "A stage ends that did not begin");
        if (m_Depth[Index] == 0 || --m_Depth[Index] != 0)
            return;
        const auto Elapsed = Clock::now() - m_Starts[Index];
        m_Current.Add(Pass, std::chrono::duration<double, std::milli>(Elapsed).count());
    }

    const Result& GetLatest() const { return m_Current; }

    const Result& EndFrame()
    {
        End(Stage::Total);
        return m_Current;
    }

private:
    using Clock = std::chrono::steady_clock;
    std::array<Clock::time_point, Result::StageCapacity> m_Starts{};
    std::array<Uint32, Result::StageCapacity>            m_Depth{};
    Uint64                                               m_FrameNumber = 0;
    Result                                               m_Current;
};

} // namespace Diligent
