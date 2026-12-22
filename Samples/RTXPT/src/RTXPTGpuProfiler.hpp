// Copyright 2026 Diligent Graphics LLC
// Licensed under the Apache License, Version 2.0.
#pragma once

#include "RTXPTCpuProfiler.hpp"
#include <vector>
#include <fstream>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <string>

#include "DeviceContext.h"
#include "Query.h"
#include "RefCntAutoPtr.hpp"
#include "RenderDevice.h"
#if D3D12_SUPPORTED
#    include "../../../../DiligentCore/Platforms/Win32/interface/WinHPreface.h"
#    include <d3d12.h>
#    include "../../../../DiligentCore/Platforms/Win32/interface/WinHPostface.h"
#    include "CommandQueueD3D12.h"
#endif

namespace Diligent
{

// Timestamp pairs, not duration queries: NGX must not execute inside an active
// query. Completed frames are read asynchronously; a full ring drops a sample.
class RTXPTGpuProfiler
{
public:
    ~RTXPTGpuProfiler()
    {
        //Do not wait for the GPU at retirement. Publish every unresolved tail sample explicitly.
        Collect();
        for (const Frame& Sample : m_Frames)
            if (Sample.Pending)
                WriteUnmeasured(Sample.Number, Sample.SourceFrame, "pending");
    }

    using Stage  = RTXPTProfileStage;
    using Result = RTXPTProfileResult;

    //Optional host output. The sink must outlive the profiler, including retirement of pending samples.
    using Output = void (*)(void*, const Result&, const char*, Uint64);
    void SetOutput(void* UserData, Output Write)
    {
        m_UserData = UserData;
        m_Write    = Write;
    }

    //A host may also time the CPU work between pass markers, even when no timestamp frame
    //was started. Total belongs to the host: its CPU submission includes work outside GPU timing.
    void SetPassCpuProfiler(RTXPTCpuProfiler* Cpu)
    {
        m_Cpu = Cpu;
    }

    //An embedded scene or view has its own optional CSV clock. Mirror its inner passes to an
    //independent host stream for the duration of the call without starting or ending a host frame.
    class HostPasses
    {
    public:
        HostPasses(RTXPTGpuProfiler& Embedded, RTXPTGpuProfiler* Host) :
            m_Embedded{Embedded}, m_Previous{Embedded.m_Host}
        {
            m_Embedded.m_Host = Host != &Embedded ? Host : nullptr;
        }
        ~HostPasses() { m_Embedded.m_Host = m_Previous; }
        HostPasses(const HostPasses&) = delete;
        HostPasses& operator=(const HostPasses&) = delete;

    private:
        RTXPTGpuProfiler& m_Embedded;
        RTXPTGpuProfiler* m_Previous;
    };

    class Scope
    {
    public:
        Scope(RTXPTGpuProfiler* Profiler, IDeviceContext* Context, Stage Pass) :
            m_Profiler{Profiler}, m_Context{Context}, m_Stage{Pass}
        {
            if (m_Profiler)
                m_Profiler->Begin(m_Context, m_Stage);
        }
        ~Scope()
        {
            if (m_Profiler)
                m_Profiler->End(m_Context, m_Stage);
        }
        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;

    private:
        RTXPTGpuProfiler* m_Profiler;
        IDeviceContext*   m_Context;
        Stage             m_Stage;
    };

    static constexpr size_t StageCount = Result::StageCount;
    const Result&           GetLatest() const { return m_Latest; }
    bool                    IsAvailable() const { return m_Available; }
    Uint64                  GetDroppedCount() const { return m_Dropped; }
    Uint64                  GetAttemptCount() const { return m_FrameNumber; }
    static const char*      GetStageName(size_t Index) { return Result::Names[Index]; }
    void                    Poll() { Collect(); }

    //May be set after Initialize (embedded scenes prepare an initial frame there), before host frame sampling.
    //The host supplies a unique path. An output failure is observable and does not disable rendering.
    bool SetOutputFile(const std::filesystem::path& Path)
    {
        if (m_CSV.is_open())
            return false;
        m_CSV.open(Path);
        if (!m_CSV)
            return false;
        m_CSV << "Frame,SourceFrame,Status,Dropped";
        for (size_t I = 0; I < Result::SampleStageCount; ++I)
            m_CSV << ',' << Result::Names[I] << "_ms";
        for (size_t I = 0; I < Result::SampleStageCount; ++I)
            m_CSV << ',' << Result::Names[I] << "_queue," << Result::Names[I] << "_begin_s," << Result::Names[I] << "_end_s";
        m_CSV << '\n'
              << std::fixed << std::setprecision(9);
        m_CSV.flush();
        return bool(m_CSV);
    }

    Scope BeginFrame(IRenderDevice* Device, IDeviceContext* Context, bool Enabled, const std::string& CSVPath, Uint64 SourceFrame = 0)
    {
        return Scope{StartFrame(Device, Enabled, CSVPath, SourceFrame) ? this : nullptr, Context, Stage::Total};
    }

    //For hosts whose begin/end timestamps are separate commands. Pair a successful StartFrame with Begin/End(Total).
    bool StartFrame(IRenderDevice* Device, bool Enabled, const std::string& CSVPath, Uint64 SourceFrame = 0)
    {
        if (!Enabled)
            return false;
        if (!m_Initialized)
            Initialize(Device, CSVPath);
        ++m_FrameNumber;
        if (!m_Available)
        {
            WriteUnmeasured(m_FrameNumber, SourceFrame, "unavailable");
            return false;
        }
        Collect();
        for (Uint32 I = 0; I < kBufferedFrames; ++I)
        {
            Frame& Sample = m_Frames[I];
            if (!Sample.Pending)
            {
                m_Current          = static_cast<int>(I);
                Sample.Number      = m_FrameNumber;
                Sample.SourceFrame = SourceFrame;
                Sample.Used        = 0;
                Sample.Active.fill(0);
                m_Device = Device;
                return true;
            }
        }
        ++m_Dropped;
        WriteUnmeasured(m_FrameNumber, SourceFrame, "dropped");
        return false;
    }

    bool HasPending() const
    {
        for (const auto& Sample : m_Frames)
            if (Sample.Pending)
                return true;
        return false;
    }

    void Begin(IDeviceContext* Context, Stage Pass)
    {
        if (Pass != Stage::Total)
        {
            if (m_Host)
                m_Host->Begin(Context, Pass);
            if (m_Cpu)
                m_Cpu->Begin(Pass);
        }
        if (m_Current >= 0)
        {
            auto&      Frame = m_Frames[m_Current];
            const auto Index = static_cast<size_t>(Pass);
            //Keep the query pairs in their ring slot. Only allocate when this slot grows.
            if (Frame.Used == Frame.Intervals.size() && !AllocateInterval(Frame))
                return;
            auto& Span          = Frame.Intervals[Frame.Used++];
            Span.Pass           = Pass;
            Span.ContextId      = Context->GetDesc().ContextId;
            Span.ClockOffset    = 0;
            Span.Ended          = false;
            Frame.Active[Index] = Frame.Used;
#if D3D12_SUPPORTED
            if (m_D3D12 && !m_Write)
            {
                auto*      Queue = static_cast<ICommandQueueD3D12*>(Context->LockCommandQueue());
                Uint64     GPU = 0, CPU = 0, Frequency = 0;
                auto*      Native = Queue->GetD3D12CommandQueue();
                const bool Valid  = SUCCEEDED(Native->GetTimestampFrequency(&Frequency)) &&
                    SUCCEEDED(Native->GetClockCalibration(&GPU, &CPU)) && Frequency != 0;
                Context->UnlockCommandQueue();
                LARGE_INTEGER QPCFrequency;
                QueryPerformanceFrequency(&QPCFrequency);
                Span.ClockOffset = Valid ? static_cast<double>(CPU) / QPCFrequency.QuadPart -
                        static_cast<double>(GPU) / Frequency :
                                           -1;
            }
#endif
            Context->EndQuery(Span.Start);
        }
    }

    void End(IDeviceContext* Context, Stage Pass)
    {
        if (Pass != Stage::Total)
        {
            if (m_Cpu)
                m_Cpu->End(Pass);
            if (m_Host)
                m_Host->End(Context, Pass);
        }
        if (m_Current < 0)
            return;
        Frame&       Sample = m_Frames[m_Current];
        const size_t Index  = static_cast<size_t>(Pass);
        if (Sample.Active[Index])
        {
            auto& Span = Sample.Intervals[Sample.Active[Index] - 1];
            Context->EndQuery(Span.Stop);
            Span.Ended           = true;
            Sample.Active[Index] = 0;
        }
        if (Pass == Stage::Total)
        {
            Sample.Pending = true;
            m_Current      = -1;
        }
    }

private:
    static constexpr size_t kStageCount     = static_cast<size_t>(Stage::Count);
    static constexpr Uint32 kBufferedFrames = 8;
    static constexpr Uint32 kReportFrames   = 120;
    struct Interval
    {
        RefCntAutoPtr<IQuery> Start;
        RefCntAutoPtr<IQuery> Stop;
        Stage                 Pass        = Stage::Total;
        Uint32                ContextId   = 0;
        double                ClockOffset = 0;
        bool                  Ended       = false;
    };

    struct Frame
    {
        std::vector<Interval>           Intervals;
        size_t                          Used = 0;
        std::array<size_t, kStageCount> Active{};
        Uint64                          Number      = 0;
        Uint64                          SourceFrame = 0;
        bool                            Pending     = false;
    };

    void Initialize(IRenderDevice* Device, const std::string& CSVPath)
    {
        m_Initialized = true;
        m_D3D12       = Device->GetDeviceInfo().Type == RENDER_DEVICE_TYPE_D3D12;
        if (!Device->GetDeviceInfo().Features.TimestampQueries)
        {
            std::cerr << "RTXPT GPU profiling unavailable: timestamp queries are disabled\n";
            return;
        }
        if (!CSVPath.empty() && !SetOutputFile(CSVPath))
        {
            std::cerr << "Cannot open RTXPT GPU timing CSV: " << CSVPath << '\n';
        }
        m_Available = true;
    }

    bool AllocateInterval(Frame& Sample)
    {
        try
        {
            QueryDesc Desc;
            Desc.Type = QUERY_TYPE_TIMESTAMP;
            Desc.Name = "RTXPT GPU stage timestamp";
            Interval Span;
            m_Device->CreateQuery(Desc, &Span.Start);
            m_Device->CreateQuery(Desc, &Span.Stop);
            if (Span.Start && Span.Stop)
            {
                Sample.Intervals.emplace_back(std::move(Span));
                return true;
            }
        }
        catch (const std::bad_alloc&)
        {}
        m_Available = false;
        return false;
    }

    void Collect()
    {
        for (Frame& Sample : m_Frames)
        {
            if (!Sample.Pending)
                continue;
            bool Ready = true;
            for (size_t I = 0; I < Sample.Used && Ready; ++I)
            {
                const auto& Span = Sample.Intervals[I];
                if (Span.Ended)
                    Ready = Span.Start->GetData(nullptr, 0) && Span.Stop->GetData(nullptr, 0);
            }
            if (!Ready)
                continue;
            std::array<double, kStageCount> Starts{}, Stops{};
            std::array<Uint32, kStageCount> ContextIds{};
            Result                          Completed;
            Completed.FrameNumber = Sample.Number;
            Completed.SourceFrame = Sample.SourceFrame;
            Starts.fill(-1);
            Stops.fill(-1);
            for (size_t I = 0; I < Sample.Used; ++I)
            {
                const auto& Span = Sample.Intervals[I];
                if (!Span.Ended)
                    continue;
                QueryDataTimestamp Start, Stop;
                Span.Start->GetData(&Start, sizeof(Start));
                Span.Stop->GetData(&Stop, sizeof(Stop));
                if (Start.Frequency == 0 || Start.Frequency != Stop.Frequency || Stop.Counter < Start.Counter)
                    continue;
                Completed.Add(Span.Pass, 1000.0 * static_cast<double>(Stop.Counter - Start.Counter) / static_cast<double>(Start.Frequency));
                const size_t Index = static_cast<size_t>(Span.Pass);
                ContextIds[Index]  = Span.ContextId;
                //Disjoint spans have a duration but no single begin/end interval.
                if (Span.ClockOffset != -1 && Completed.Samples[Index] == 1)
                {
                    Starts[Index] = static_cast<double>(Start.Counter) / Start.Frequency + Span.ClockOffset;
                    Stops[Index]  = static_cast<double>(Stop.Counter) / Stop.Frequency + Span.ClockOffset;
                }
                else
                {
                    Starts[Index] = Stops[Index] = -1;
                }
            }
            if (m_Write)
                m_Write(m_UserData, Completed, "complete", m_Dropped);
            if (m_CSV.is_open())
            {
                m_CSV << Sample.Number << ',' << Sample.SourceFrame << ",complete," << m_Dropped;
                for (size_t I = 0; I < Result::SampleStageCount; ++I)
                    m_CSV << ',' << Completed.Milliseconds[I];
                for (size_t I = 0; I < Result::SampleStageCount; ++I)
                    m_CSV << ',' << ContextIds[I] << ',' << Starts[I] << ',' << Stops[I];
                m_CSV << '\n';
            }
            if (!m_Write)
                for (size_t I = 0; I < kStageCount; ++I)
                {
                    if (Completed.Milliseconds[I] >= 0)
                    {
                        m_Sum[I] += Completed.Milliseconds[I];
                        ++m_Count[I];
                    }
                }
            Sample.Pending = false;
            //Ring slots may complete out of order. Never replace a newer result with an older frame.
            if (Completed.FrameNumber > m_Latest.FrameNumber)
                m_Latest = Completed;
            if (!m_Write && ++m_Collected % kReportFrames == 0)
            {
                std::cout << "RTXPT GPU ms (" << kReportFrames << " frames):";
                for (size_t I = 0; I < kStageCount; ++I)
                    if (m_Count[I] != 0)
                        std::cout << ' ' << Result::Names[I] << '=' << m_Sum[I] / m_Count[I];
                std::cout << " dropped=" << m_Dropped << std::endl;
                m_Sum.fill(0);
                m_Count.fill(0);
                if (m_CSV)
                    m_CSV.flush();
            }
        }
    }

    void WriteUnmeasured(Uint64 Number, Uint64 SourceFrame, const char* Status)
    {
        if (m_Write)
        {
            Result Missing;
            Missing.FrameNumber = Number;
            Missing.SourceFrame = SourceFrame;
            m_Write(m_UserData, Missing, Status, m_Dropped);
        }
        if (!m_CSV.is_open() || !m_CSV)
            return;
        m_CSV << Number << ',' << SourceFrame << ',' << Status << ',' << m_Dropped;
        for (size_t I = 0; I < Result::SampleStageCount; ++I)
            m_CSV << ",-1";
        for (size_t I = 0; I < Result::SampleStageCount; ++I)
            m_CSV << ",-1,-1,-1";
        m_CSV << '\n';
    }

    std::array<Frame, kBufferedFrames> m_Frames;
    std::array<double, kStageCount>    m_Sum{};
    std::array<Uint32, kStageCount>    m_Count{};
    std::ofstream                      m_CSV;
    Uint64                             m_FrameNumber = 0;
    Uint64                             m_Dropped     = 0;
    Uint64                             m_Collected   = 0;
    int                                m_Current     = -1;
    bool                               m_Initialized = false;
    bool                               m_Available   = false;
    bool                               m_D3D12       = false;
    Result                             m_Latest;
    IRenderDevice*                     m_Device   = nullptr;
    void*                              m_UserData = nullptr;
    RTXPTCpuProfiler*                  m_Cpu      = nullptr;
    RTXPTGpuProfiler*                  m_Host     = nullptr;
    Output                             m_Write    = nullptr;
};

} // namespace Diligent
