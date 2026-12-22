// Copyright 2026 Diligent Graphics LLC
// Licensed under the Apache License, Version 2.0.
#pragma once

#include "RTXPTProfiler.hpp"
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
        Begin(Stage::Total);
    }

    void Begin(Stage Pass)
    {
        m_Starts[static_cast<size_t>(Pass)] = Clock::now();
    }

    void End(Stage Pass)
    {
        const auto Elapsed = Clock::now() - m_Starts[static_cast<size_t>(Pass)];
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
    Uint64                                               m_FrameNumber = 0;
    Result                                               m_Current;
};

} // namespace Diligent
