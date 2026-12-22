// Copyright 2026 Diligent Graphics LLC
// Licensed under the Apache License, Version 2.0.
#pragma once

#include "RTXPTProfiler.hpp"

namespace Diligent
{

struct IDeviceContext;

//Receives the boundaries of the passes a frame records. The renderer marks its passes without knowing
//whether they are timed on the CPU, on the GPU or on both.
class IRTXPTPassMarkers
{
public:
    virtual void Begin(IDeviceContext* Context, RTXPTProfileStage Pass) = 0;
    virtual void End(IDeviceContext* Context, RTXPTProfileStage Pass)   = 0;

protected:
    ~IRTXPTPassMarkers() = default;
};

//Marks one pass for the lifetime of the scope. Null markers record nothing.
class RTXPTPassScope
{
public:
    RTXPTPassScope(IRTXPTPassMarkers* Markers, IDeviceContext* Context, RTXPTProfileStage Pass) :
        m_Markers{Markers}, m_Context{Context}, m_Stage{Pass}
    {
        if (m_Markers)
            m_Markers->Begin(m_Context, m_Stage);
    }
    ~RTXPTPassScope()
    {
        if (m_Markers)
            m_Markers->End(m_Context, m_Stage);
    }
    RTXPTPassScope(const RTXPTPassScope&) = delete;
    RTXPTPassScope& operator=(const RTXPTPassScope&) = delete;

private:
    IRTXPTPassMarkers* m_Markers;
    IDeviceContext*    m_Context;
    RTXPTProfileStage  m_Stage;
};

} // namespace Diligent
