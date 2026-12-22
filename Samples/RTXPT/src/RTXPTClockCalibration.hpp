// Copyright 2026 Diligent Graphics LLC
// Licensed under the Apache License, Version 2.0.
#pragma once

namespace Diligent
{

struct IDeviceContext;

//The seconds to add to a timestamp of the queue of a D3D12 context to place it on the CPU's performance counter,
//or -1 when the queue cannot be calibrated. Locks the queue. Zero in a build without D3D12.
double GetRTXPTClockOffset(IDeviceContext* Context);

} // namespace Diligent
