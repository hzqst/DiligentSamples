// Copyright 2026 Diligent Graphics LLC. Licensed under Apache-2.0.
#pragma once

#include <algorithm>
#include <atomic>
#include "RTXPTSceneRuntime.hpp"

namespace Diligent
{
// Identifies successfully recorded scene preparation on one ordered GPU queue, not GPU completion.
// Snapshot/record-frame IDs are deliberately independent. A residency reset changes Epoch.
struct RTXPTPreparedSceneToken
{
    Uint64 Epoch             = 0;
    Uint64 Execution         = 0;
    Uint64 PreviousExecution = 0;
    bool   IsValid() const { return Epoch != 0 && Execution != 0; }
    bool   IsPreviousOf(const RTXPTPreparedSceneToken& Next) const
    {
        return IsValid() && Next.IsValid() && Epoch == Next.Epoch && Execution == Next.PreviousExecution;
    }
    bool IsSameExecutionAs(const RTXPTPreparedSceneToken& Other) const
    {
        return IsValid() && Other.IsValid() && Epoch == Other.Epoch && Execution == Other.Execution;
    }
};

// CPU correspondence for immutable geometry/layout. Publish only after all Prepare work succeeds.
// A failed attempt invalidates the public token but cannot overwrite the last successful baseline.
// Geometry ownership prevents pointer/asset reuse; current compact TLAS rows never identify past instances.
class RTXPTSceneHistory
{
public:
    RTXPTSceneHistory() { Reset(); }
    RTXPTSceneHistory(const RTXPTSceneHistory&) = delete;
    RTXPTSceneHistory& operator=(const RTXPTSceneHistory&) = delete;
    void               Reset()
    {
        m_Epoch     = s_NextEpoch.fetch_add(1);
        m_Execution = 0;
        m_Token     = {};
        m_Previous.reset();
    }
    void                    BeginPrepare() { m_Token = {}; }
    RTXPTPreparedSceneToken GetToken() const { return m_Token; }
    RTXPTPreparedSceneToken Publish(const RTXPTSceneSnapshotPtr& Snapshot)
    {
        if (!Snapshot) return {};
        m_Token = {m_Epoch, m_Execution + 1, m_Execution};
        ++m_Execution;
        m_Previous = Snapshot;
        return m_Token;
    }
    const RTXPTSceneInstanceState* FindPreviousRigid(const RTXPTSceneInstanceState& Current) const
    {
        return Current.Geometry && !Current.Geometry->IsDeformable() ? FindPreviousSurface(Current) : nullptr;
    }
    // Skinned correspondence additionally requires the builder's published deformed vertex range.
    const RTXPTSceneInstanceState* FindPreviousSurface(const RTXPTSceneInstanceState& Current) const
    {
        if (!m_Previous || !Current.Enabled || !Current.Geometry ||
            Current.Continuity != RTXPTInstanceContinuity::Continuous)
            return nullptr;
        const auto& Instances = m_Previous->Instances;
        const auto  Found     = std::lower_bound(Instances.begin(), Instances.end(), Current.Handle.Slot,
                                            [](const auto& Instance, Uint32 Slot) { return Instance->Handle.Slot < Slot; });
        if (Found == Instances.end()) return nullptr;
        const auto& Previous = **Found;
        if (!(Previous.Handle == Current.Handle) || !Previous.Enabled || Previous.Geometry != Current.Geometry ||
            Previous.MeshIndex != Current.MeshIndex || Previous.HistoryRevision != Current.HistoryRevision ||
            Previous.Continuity == RTXPTInstanceContinuity::Untracked)
            return nullptr;
        if (Current.Geometry->ExternalVertices && Current.Vertices.PreviousRevision != Previous.Vertices.Revision)
            return nullptr;
        // The rays that find surfaces do not meet sky occluders.
        if (Previous.SkyOccluder || Current.SkyOccluder)
            return nullptr;
        // Another near fade shows parts of the surface that were absent.
        if (!(Previous.NearFade == Current.NearFade))
            return nullptr;
        // A changed masked/filtered binding may have made this surface absent. Opaque shading and light changes do
        // not destroy geometric correspondence; visibility-changing bindings conservatively reject surface history.
        if (Previous.Materials.size() != Current.Materials.size()) return nullptr;
        for (size_t I = 0; I < Current.Materials.size(); ++I)
        {
            // Cel shading makes another image of the surface, whose colors its history does not have.
            if (!HasSameCelshadeStyle(Previous.GetCelshade(I), Current.GetCelshade(I)))
                return nullptr;
            // So does another opacity, which a material that turns transmissive or no longer is changes as well.
            if (Previous.GetOpacity(I) != Current.GetOpacity(I))
                return nullptr;
            // And another blend, or the turn of a surface to or from one that every ray hits.
            if (!(Previous.GetBlend(I) == Current.GetBlend(I)) || Previous.IsLayered(I) != Current.IsLayered(I))
                return nullptr;

            const auto& pBefore = Previous.Materials[I];
            const auto& pAfter  = Current.Materials[I];
            if (pBefore != pAfter && (pBefore->HasCoverage() || pAfter->HasCoverage() || ((pBefore->Data.flags ^ pAfter->Data.flags) & kMaterialVisibilityFlags) != 0))
                return nullptr;
        }
        return &Previous;
    }

private:
    static inline std::atomic<Uint64> s_NextEpoch{1};
    Uint64                            m_Epoch     = 0;
    Uint64                            m_Execution = 0;
    RTXPTPreparedSceneToken           m_Token;
    RTXPTSceneSnapshotPtr             m_Previous;
};
} // namespace Diligent
