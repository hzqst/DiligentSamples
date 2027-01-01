#ifndef __PATH_TRACER_SKY_HLSLI__
#define __PATH_TRACER_SKY_HLSLI__

// The sky occluders of a scene (RTXPTSceneRuntime::SetInstanceSkyOccluder): surfaces that show the environment in place of
// the scene behind them. Only what the camera sees directly and through mirrors and smooth glass ends at them. Every other
// ray, shadow rays among them, passes, so that the environment and the lights behind them light the scene. Ray generation
// finds them inline in a TLAS of their own before it traces a segment, and ends the segment there: it misses unless it
// hits the scene closer than that.

#include "PathTracer.hlsli"

#ifndef RTXPT_ENABLE_SKY_OCCLUDERS
#    define RTXPT_ENABLE_SKY_OCCLUDERS 0
#endif

#if RTXPT_ENABLE_SKY_OCCLUDERS && !RTXPT_SHARC_TRAIN
#    define RTXPT_TRACE_SKY_OCCLUDERS 1
#else
#    define RTXPT_TRACE_SKY_OCCLUDERS 0
#endif

#if RTXPT_TRACE_SKY_OCCLUDERS || defined(__INTELLISENSE__)
RaytracingAccelerationStructure t_SkyBVH;

namespace PathTracer
{
    static const uint kSkyOccluderInstanceMask = 0xFFu;

    // Whether the next segment of path ends at sky occluders: the camera sees it directly, or through mirrors and smooth
    // glass. One that a rough or diffuse surface scattered does not, as light sampling there, which shares the environment
    // and the sun with it (MIS), passes the occluders.
    bool SeesSkyOccluders(const PathState path)
    {
        return path.isDeltaOnlyPath();
    }

    // The distance at which ray meets the front of a sky occluder, ray.TMax without one. An occluder seen from behind, as
    // from outside a map, hides nothing.
    float FindSkyOccluder(const RayDesc ray)
    {
        RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES | RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_CULL_BACK_FACING_TRIANGLES> query;
        query.TraceRayInline(t_SkyBVH, RAY_FLAG_NONE, kSkyOccluderInstanceMask, ray);
        query.Proceed();
        return query.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? query.CommittedRayT() : ray.TMax;
    }
} // namespace PathTracer
#endif

#endif // __PATH_TRACER_SKY_HLSLI__
