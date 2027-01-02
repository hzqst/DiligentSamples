#ifndef __PATH_TRACER_SKY_HLSLI__
#define __PATH_TRACER_SKY_HLSLI__

// The sky occluders of a scene (RTXPTSceneRuntime::SetInstanceSkyOccluder): surfaces that show the environment in place of
// the scene behind them. Only what the camera sees directly and through mirrors and smooth glass ends at them. Every other
// ray, shadow rays among them, passes, so that the environment and the lights behind them light the scene. Ray generation
// finds them inline in a TLAS of their own before it traces a segment, and ends the segment there: it misses unless it
// hits the scene closer than that.
//
// The instances with a bit of the view's mask (RTXPTInstanceDesc::BehindSkyMask) show behind the occluders all the same. They
// are in one more TLAS, which a segment traces from the occluder on when it meets one of them there and nothing of the scene
// before. What the camera sees from then on, as through a translucent instance, is in that TLAS alone: the rest of the scene
// behind the occluder stays hidden.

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
RaytracingAccelerationStructure t_BehindSkyBVH;

namespace PathTracer
{
    static const uint kSkyOccluderInstanceMask = 0xFFu;
    // How far before a sky occluder, as a share of its distance, a ray starts to look for the instances behind it: a surface
    // in the plane of the occluder is then behind it, as the limits of a ray leave out what lies exactly at them.
    static const float kBehindSkyTolerance = 1e-5;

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

    // Whether ray, the next one of path, meets an instance the view sees behind sky occluders.
    bool MeetsInstanceBehindSky(const PathState path, const RayDesc ray)
    {
        const uint mask = g_Const.ptConsts.behindSkyInclusionMask;
        if (mask == 0u)
            return false;

        RayQuery<RAY_FLAG_NONE> query;
        query.TraceRayInline(t_BehindSkyBVH, RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH, mask, ray);
        Bridge::findScatterHit(ray, path.isDeltaOnlyPath(), query);
        return query.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
    }

    // Whether ray, the next one of path, meets the scene.
    bool MeetsScene(const PathState path, const uint instanceMask, const RayDesc ray)
    {
        RayQuery<RAY_FLAG_NONE> query;
        query.TraceRayInline(t_SceneBVH, RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH, instanceMask, ray);
        Bridge::findScatterHit(ray, path.isDeltaOnlyPath(), query);
        return query.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
    }

    // Limits ray, the next one of path, by the sky occluders, and returns whether it traces t_BehindSkyBVH: if so, it starts at
    // the occluder it meets, and if not, it traces the scene and ends there.
    bool LimitRayBySky(inout PathState path, const uint instanceMask, inout RayDesc ray)
    {
        if (!SeesSkyOccluders(path))
            return false;
        // Also when Fill replays such a segment: Build stored the counters with the layer.
        if (path.getCounter(PackedCounters::BehindSky) != 0u)
            return true;

        const float skyT = FindSkyOccluder(ray);
        if (!(skyT < ray.TMax))
            return false;

        RayDesc front  = ray;
        RayDesc behind = ray;
        front.TMax     = skyT;
        behind.TMin    = max(ray.TMin, skyT * (1.0 - kBehindSkyTolerance));

        // Few rays meet an instance behind the sky, so that is found first. Both queries accept what the traced ray does.
        if (!MeetsInstanceBehindSky(path, behind) || MeetsScene(path, instanceMask, front))
        {
            ray = front;
            return false;
        }

        path.setCounter(PackedCounters::BehindSky, 1u);
        ray = behind;
        return true;
    }
} // namespace PathTracer
#endif

#endif // __PATH_TRACER_SKY_HLSLI__
