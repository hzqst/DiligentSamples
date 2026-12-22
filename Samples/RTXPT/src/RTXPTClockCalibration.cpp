// Copyright 2026 Diligent Graphics LLC
// Licensed under the Apache License, Version 2.0.
#include "RTXPTClockCalibration.hpp"
#include "DeviceContext.h"

//The one source that needs D3D12: a header would compile differently in targets that disagree on D3D12_SUPPORTED.
#if D3D12_SUPPORTED
#    include "../../../../DiligentCore/Platforms/Win32/interface/WinHPreface.h"
#    include <d3d12.h>
#    include "../../../../DiligentCore/Platforms/Win32/interface/WinHPostface.h"
#    include "CommandQueueD3D12.h"
#endif

namespace Diligent
{

double GetRTXPTClockOffset(IDeviceContext* Context)
{
#if D3D12_SUPPORTED
    auto*      Queue = static_cast<ICommandQueueD3D12*>(Context->LockCommandQueue());
    Uint64     GPU = 0, CPU = 0, Frequency = 0;
    auto*      Native = Queue->GetD3D12CommandQueue();
    const bool Valid  = SUCCEEDED(Native->GetTimestampFrequency(&Frequency)) &&
        SUCCEEDED(Native->GetClockCalibration(&GPU, &CPU)) && Frequency != 0;
    Context->UnlockCommandQueue();
    if (!Valid)
        return -1;
    LARGE_INTEGER QPCFrequency;
    QueryPerformanceFrequency(&QPCFrequency);
    return static_cast<double>(CPU) / QPCFrequency.QuadPart - static_cast<double>(GPU) / Frequency;
#else
    (void)Context;
    return 0;
#endif
}

} // namespace Diligent
