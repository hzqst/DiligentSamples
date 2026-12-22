// Copyright 2026 Diligent Graphics LLC
// Licensed under the Apache License, Version 2.0.
#pragma once

#include "RTXPTClockCalibration.hpp"
#include "RTXPTPassMarkers.hpp"
#include <array>
#include <cassert>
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

namespace Diligent
{

//The timestamps the profilers of a device may have in flight together. D3D12 and Vulkan take them from a pool of
//fixed size, and running out of it is an error of the engine, so a profiler reserves them before it records any.
//Used on the thread of the immediate context alone.
class RTXPTTimestampBudget
{
public:
    //Half the timestamps of the pool a device has by default: Vulkan returns a collected query to its pool only
    //with the next command buffer, so as many as the budget can wait there. A host that raises
    //EngineCreateInfo::QueryPoolSizes raises the capacity to half of it as well.
    static constexpr Uint32 kDefaultCapacity = 256;

    explicit RTXPTTimestampBudget(Uint32 Capacity = kDefaultCapacity) :
        m_Capacity{Capacity}
    {}

    //The budget of every profiler that was given no other.
    static RTXPTTimestampBudget& Shared()
    {
        static RTXPTTimestampBudget Budget;
        return Budget;
    }

    void   SetCapacity(Uint32 Capacity) { m_Capacity = Capacity; }
    Uint32 GetReserved() const { return m_Reserved; }

    bool TryReserve(Uint32 Count)
    {
        if (m_Reserved + Count > m_Capacity)
            return false;
        m_Reserved += Count;
        return true;
    }

    void Release(Uint32 Count)
    {
        assert(Count <= m_Reserved);
        m_Reserved -= Count;
    }

    //Releases timestamps whose queries were destroyed rather than collected. Vulkan returns those to its pool only with
    //the next command buffer, so they stay reserved until the context has finished a frame since.
    void ReleaseDestroyed(Uint32 Count) { m_Destroyed += Count; }

    //Called with the number of the frame the context is recording. The first change it sees may precede the
    //destruction of the queries, so they are released with the second.
    void StartFrame(Uint64 FrameNumber)
    {
        if (FrameNumber == m_FrameNumber)
            return;
        m_FrameNumber = FrameNumber;
        Release(m_DestroyedBefore);
        m_DestroyedBefore = m_Destroyed;
        m_Destroyed       = 0;
    }

private:
    Uint32 m_Capacity;
    Uint32 m_Reserved = 0;
    //The part of the reserved timestamps whose queries were destroyed since the last change of frame, and before it.
    Uint32 m_Destroyed       = 0;
    Uint32 m_DestroyedBefore = 0;
    Uint64 m_FrameNumber     = 0;
};

// Timestamp pairs, not duration queries: NGX must not execute inside an active
// query. Completed frames are read asynchronously; a full ring drops a sample.
class RTXPTGpuProfiler final : public IRTXPTPassMarkers
{
public:
    ~RTXPTGpuProfiler()
    {
        //Do not wait for the GPU at retirement. Publish every unresolved tail sample explicitly.
        AbandonFrame();
        Collect();
        for (const Frame& Sample : m_Frames)
        {
            if (Sample.Pending)
                WriteUnmeasured(Sample.Number, Sample.SourceFrame, Sample.Failure ? Sample.Failure : "pending");
            if (m_HasQueryPool)
                m_Budget->ReleaseDestroyed(Sample.Reserved);
            else
                m_Budget->Release(Sample.Reserved);
        }
    }

    RTXPTGpuProfiler()                        = default;
    RTXPTGpuProfiler(const RTXPTGpuProfiler&) = delete;
    RTXPTGpuProfiler& operator=(const RTXPTGpuProfiler&) = delete;

    using Stage  = RTXPTProfileStage;
    using Result = RTXPTProfileResult;

    using Scope = RTXPTPassScope;

    //Replaces the shared budget, before the first frame. It must outlive the profiler.
    void SetBudget(RTXPTTimestampBudget& Budget) { m_Budget = &Budget; }

    //Receives every sample with its status: "complete", or one without measurements that is "dropped" (no ring slot or
    //no timestamps left), "failed" (a query could not be created, or the frame was abandoned), "unavailable" (the
    //device has no timestamp queries, or an earlier sample failed) or "pending" at retirement. The sink must outlive the profiler, including retirement of pending samples.
    using Output = void (*)(void*, const Result&, const char*, Uint64);
    void SetOutput(void* UserData, Output Write)
    {
        m_UserData = UserData;
        m_Write    = Write;
    }

    //The defaults serve the sample. A host that reports the samples itself turns both off.
    struct Options
    {
        //Aligns D3D12 timestamps with the CPU clock, which the begin and end columns of the CSV need. Locks the
        //command queue at every pass.
        bool CalibrateClocks = true;
        //Prints the average of every stage of the sample to the console.
        bool ReportAverages = true;
    };
    void SetOptions(const Options& Value) { m_Options = Value; }

    //Forwards the passes of an embedded scene or view, whose profiler has a frame and CSV of its own, to the
    //markers of the host for the duration of a call. Total is not forwarded: the host has its own frame.
    class PassMirror
    {
    public:
        PassMirror(RTXPTGpuProfiler& Embedded, IRTXPTPassMarkers* Host) :
            m_Embedded{Embedded}, m_Previous{Embedded.m_Mirror}
        {
            m_Embedded.m_Mirror = Host;
        }
        ~PassMirror() { m_Embedded.m_Mirror = m_Previous; }
        PassMirror(const PassMirror&) = delete;
        PassMirror& operator=(const PassMirror&) = delete;

    private:
        RTXPTGpuProfiler&  m_Embedded;
        IRTXPTPassMarkers* m_Previous;
    };

    const Result& GetLatest() const { return m_Latest; }
    bool          IsAvailable() const { return m_Available; }
    Uint64        GetDroppedCount() const { return m_Dropped; }
    Uint64        GetAttemptCount() const { return m_FrameNumber; }
    //The name of a stage of the sample.
    static const char* GetStageName(size_t Index) { return Result::SampleStageNames.at(Index); }
    void               Poll() { Collect(); }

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
        for (const char* Name : Result::SampleStageNames)
            m_CSV << ',' << Name << "_ms";
        for (const char* Name : Result::SampleStageNames)
            m_CSV << ',' << Name << "_queue," << Name << "_begin_s," << Name << "_end_s";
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
        //Also once unavailable: the sample that failed is still to be published.
        AbandonFrame();
        Collect();
        if (!m_Available)
        {
            WriteUnmeasured(m_FrameNumber, SourceFrame, "unavailable");
            return false;
        }
        for (Uint32 I = 0; I < kBufferedFrames; ++I)
        {
            Frame& Sample = m_Frames[I];
            if (!Sample.Pending)
            {
                m_Current          = static_cast<int>(I);
                Sample.Number      = m_FrameNumber;
                Sample.SourceFrame = SourceFrame;
                Sample.Failure     = nullptr;
                Sample.Active.fill(0);
                Sample.Depth.fill(0);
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

    void Begin(IDeviceContext* Context, Stage Pass) override
    {
        if (m_Mirror && Pass != Stage::Total)
            m_Mirror->Begin(Context, Pass);
        if (m_Current < 0)
            return;
        Frame&       Sample = m_Frames[m_Current];
        const size_t Index  = static_cast<size_t>(Pass);
        const bool   Nested = Sample.Depth[Index]++ != 0;
        //A stage must not nest in itself: only its outer interval is measured.
        assert(!Nested);
        if (Nested)
            return;
        if (Pass == Stage::Total)
            m_Budget->StartFrame(Context->GetFrameNumber());
        Interval* const Span = AcquireInterval(Sample);
        if (!Span)
            return;
        Span->Pass           = Pass;
        Span->ContextId      = Context->GetDesc().ContextId;
        Span->ClockOffset    = m_D3D12 && m_Options.CalibrateClocks ? GetRTXPTClockOffset(Context) : 0;
        Span->Ended          = false;
        Sample.Active[Index] = Sample.Used;
        Context->EndQuery(Span->Start);
    }

    void End(IDeviceContext* Context, Stage Pass) override
    {
        if (m_Mirror && Pass != Stage::Total)
            m_Mirror->End(Context, Pass);
        if (m_Current < 0)
            return;
        Frame&       Sample = m_Frames[m_Current];
        const size_t Index  = static_cast<size_t>(Pass);
        assert(Sample.Depth[Index] != 0);
        if (Sample.Depth[Index] == 0 || --Sample.Depth[Index] != 0)
            return;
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
    static constexpr Uint32 kBufferedFrames = 8;
    static constexpr Uint32 kReportFrames   = 120;
    //The timestamps of an interval: its start and its stop.
    static constexpr Uint32 kIntervalTimestamps = 2;
    struct Interval
    {
        RefCntAutoPtr<IQuery> Start;
        RefCntAutoPtr<IQuery> Stop;
        QueryDataTimestamp    StartData;
        QueryDataTimestamp    StopData;
        Stage                 Pass        = Stage::Total;
        Uint32                ContextId   = 0;
        double                ClockOffset = 0;
        bool                  Ended       = false;
    };

    struct Frame
    {
        std::vector<Interval> Intervals;
        size_t                Used = 0;
        //Taken from the budget until the sample is retired.
        Uint32 Reserved = 0;
        //Why the sample cannot be measured, or null. It begins no further interval.
        const char* Failure = nullptr;
        //How often each stage was begun and not ended, and the position after its open interval, or 0.
        std::array<Uint32, Result::StageCapacity> Depth{};
        std::array<size_t, Result::StageCapacity> Active{};
        Uint64                                    Number      = 0;
        Uint64                                    SourceFrame = 0;
        bool                                      Pending     = false;
    };

    void Initialize(IRenderDevice* Device, const std::string& CSVPath)
    {
        m_Initialized          = true;
        const auto& DeviceInfo = Device->GetDeviceInfo();
        m_D3D12                = DeviceInfo.Type == RENDER_DEVICE_TYPE_D3D12;
        //D3D11 and OpenGL create every query on its own. OpenGL does not count the frames of its swap chain either.
        m_HasQueryPool = DeviceInfo.Type != RENDER_DEVICE_TYPE_D3D11 && !DeviceInfo.IsGLDevice();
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

    //The next interval of the sample, with its timestamps reserved. Null, and the sample fails, without them.
    Interval* AcquireInterval(Frame& Sample)
    {
        if (Sample.Failure)
            return nullptr;
        if (!m_Budget->TryReserve(kIntervalTimestamps))
        {
            ++m_Dropped;
            Sample.Failure = "dropped";
            return nullptr;
        }
        Sample.Reserved += kIntervalTimestamps;
        //Keep the query pairs in their ring slot. Only allocate when this slot grows.
        if (Sample.Used == Sample.Intervals.size() && !AllocateInterval(Sample))
        {
            Sample.Failure = "failed";
            return nullptr;
        }
        return &Sample.Intervals[Sample.Used++];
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
        //Do not try again every frame: the later samples are unavailable.
        m_Available = false;
        return false;
    }

    //A frame whose Total never ended, because an exception left it, is not measured.
    void AbandonFrame()
    {
        if (m_Current < 0)
            return;
        Frame& Sample = m_Frames[m_Current];
        if (!Sample.Failure)
            Sample.Failure = "failed";
        Sample.Pending = true;
        m_Current      = -1;
    }

    void Collect()
    {
        for (Frame& Sample : m_Frames)
        {
            if (!Sample.Pending || !ReadTimestamps(Sample))
                continue;
            if (Sample.Failure)
                WriteUnmeasured(Sample.Number, Sample.SourceFrame, Sample.Failure);
            else
                Publish(Sample);
            Retire(Sample);
        }
    }

    //Returns false until the GPU has written every timestamp. Read them rather than ask for their status: D3D11 reports
    //a timestamp as available before the frequency that comes with it.
    static bool ReadTimestamps(Frame& Sample)
    {
        constexpr bool AutoInvalidate = false;
        for (size_t I = 0; I < Sample.Used; ++I)
        {
            auto& Span = Sample.Intervals[I];
            if (!Span.Start->GetData(&Span.StartData, sizeof(Span.StartData), AutoInvalidate))
                return false;
            if (Span.Ended && !Span.Stop->GetData(&Span.StopData, sizeof(Span.StopData), AutoInvalidate))
                return false;
        }
        return true;
    }

    //Returns the timestamps of a collected sample to the device and to the budget.
    void Retire(Frame& Sample)
    {
        for (size_t I = 0; I < Sample.Used; ++I)
        {
            auto& Span = Sample.Intervals[I];
            Span.Start->Invalidate();
            if (Span.Ended)
                Span.Stop->Invalidate();
        }
        m_Budget->Release(Sample.Reserved);
        Sample.Reserved = 0;
        Sample.Used     = 0;
        Sample.Pending  = false;
    }

    void Publish(const Frame& Sample)
    {
        std::array<double, Result::StageCapacity> Starts{}, Stops{};
        std::array<Uint32, Result::StageCapacity> ContextIds{};
        Result                                    Completed;
        Completed.FrameNumber = Sample.Number;
        Completed.SourceFrame = Sample.SourceFrame;
        Starts.fill(-1);
        Stops.fill(-1);
        for (size_t I = 0; I < Sample.Used; ++I)
        {
            const auto& Span = Sample.Intervals[I];
            if (!Span.Ended)
                continue;
            const auto& Start = Span.StartData;
            const auto& Stop  = Span.StopData;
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
        //Ring slots may complete out of order. Never replace a newer result with an older frame.
        if (Completed.FrameNumber > m_Latest.FrameNumber)
            m_Latest = Completed;
        if (m_Options.ReportAverages)
            AddToReport(Completed);
    }

    void AddToReport(const Result& Completed)
    {
        for (size_t I = 0; I < Result::SampleStageCount; ++I)
        {
            if (Completed.Milliseconds[I] >= 0)
            {
                m_Sum[I] += Completed.Milliseconds[I];
                ++m_Count[I];
            }
        }
        if (++m_Collected % kReportFrames != 0)
            return;
        std::cout << "RTXPT GPU ms (" << kReportFrames << " frames):";
        for (size_t I = 0; I < Result::SampleStageCount; ++I)
            if (m_Count[I] != 0)
                std::cout << ' ' << Result::SampleStageNames[I] << '=' << m_Sum[I] / m_Count[I];
        std::cout << " dropped=" << m_Dropped << std::endl;
        m_Sum.fill(0);
        m_Count.fill(0);
        if (m_CSV)
            m_CSV.flush();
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

    std::array<Frame, kBufferedFrames>           m_Frames;
    std::array<double, Result::SampleStageCount> m_Sum{};
    std::array<Uint32, Result::SampleStageCount> m_Count{};
    std::ofstream                                m_CSV;
    Uint64                                       m_FrameNumber  = 0;
    Uint64                                       m_Dropped      = 0;
    Uint64                                       m_Collected    = 0;
    int                                          m_Current      = -1;
    bool                                         m_Initialized  = false;
    bool                                         m_Available    = false;
    bool                                         m_D3D12        = false;
    bool                                         m_HasQueryPool = false;
    Result                                       m_Latest;
    IRenderDevice*                               m_Device   = nullptr;
    void*                                        m_UserData = nullptr;
    IRTXPTPassMarkers*                           m_Mirror   = nullptr;
    Output                                       m_Write    = nullptr;
    Options                                      m_Options;
    RTXPTTimestampBudget*                        m_Budget = &RTXPTTimestampBudget::Shared();
};

} // namespace Diligent
