#ifndef __PATH_TRACER_VISIBILITY_HLSLI__
#define __PATH_TRACER_VISIBILITY_HLSLI__

#include "PathTracerBridge.hlsli"
#include "BSDFs/MaterialBridge.hlsli"

namespace Bridge
{
    // Independent coverage per layer and sample. Repeated visits to the same candidate
    // must agree, regardless of traversal order or whether the ray uses inline queries.
    bool acceptCandidate(uint subInstanceIndex, uint triangleIndex, float2 barycentrics, float3 objectRay, bool visibility)
    {
        const SubInstanceData subInstance = t_SubInstanceData[subInstanceIndex];
        const MaterialPTData material = getMaterial(subInstance.MaterialID);
        if (visibility && (material.flags & kMaterialFlagExcludeFromNEE) != 0u)
            return false;
        const bool cull = (material.flags & kMaterialFlagCullBackFaces) != 0u;
        const bool alpha = (material.flags & (kMaterialFlagAlphaTested | kMaterialFlagAlphaBlend)) != 0u;
        if (!alpha && !cull)
            return true;

        GeometryVertexData v0, v1, v2;
        getTriangleVertices(subInstance, triangleIndex, v0, v1, v2);
        if (cull && dot(cross(v1.position - v0.position, v2.position - v0.position), objectRay) >= 0.0)
            return false;
        if (!alpha)
            return true;

        const float coverage = getCoverage(material, interpolateTexCoord(v0, v1, v2, barycentrics));
        if (coverage <= 0.0 || coverage >= 1.0)
            return coverage >= 1.0;
        uint seed = Hash32Combine(getSampleIndex(), subInstanceIndex);
        seed = Hash32Combine(seed, triangleIndex);
        seed = Hash32Combine(seed, asuint(barycentrics.x));
        seed = Hash32Combine(seed, asuint(barycentrics.y));
        return Hash32ToFloat(Hash32(seed)) < coverage;
    }

#if USE_DX_HIT_OBJECT_EXTENSION
    void traceScatterRay(RayDesc ray, inout RayQuery<RAY_FLAG_NONE> rayQuery)
    {
        rayQuery.TraceRayInline(t_SceneBVH, RAY_FLAG_NONE, g_Const.ptConsts.instanceInclusionMask, ray);
        while (rayQuery.Proceed())
        {
            if (rayQuery.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
                acceptCandidate(rayQuery.CandidateInstanceID() + rayQuery.CandidateGeometryIndex(), rayQuery.CandidatePrimitiveIndex(),
                                rayQuery.CandidateTriangleBarycentrics(), rayQuery.CandidateObjectRayDirection(), false))
                rayQuery.CommitNonOpaqueTriangleHit();
        }
    }

    dx::HitObject makeScatterHit(inout RayQuery<RAY_FLAG_NONE> rayQuery)
    {
        dx::HitObject hit = dx::HitObject::FromRayQuery(rayQuery);
        // Diligent reserves primary and visibility records for every geometry.
        hit.SetShaderTableIndex(rayQuery.CommittedInstanceContributionToHitGroupIndex() +
                                rayQuery.CommittedGeometryIndex() * RTXPT_HIT_GROUP_STRIDE + RTXPT_PRIMARY_RAY_INDEX);
        return hit;
    }
#endif

#if RTXPT_USE_INLINE_VISIBILITY
    bool traceVisibilityRay(RayDesc ray)
    {
        RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> rayQuery;
        rayQuery.TraceRayInline(t_SceneBVH, RAY_FLAG_NONE, g_Const.ptConsts.instanceInclusionMask, ray);
        while (rayQuery.Proceed())
        {
            if (rayQuery.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE)
            {
                if (acceptCandidate(rayQuery.CandidateInstanceID() + rayQuery.CandidateGeometryIndex(), rayQuery.CandidatePrimitiveIndex(),
                                    rayQuery.CandidateTriangleBarycentrics(), rayQuery.CandidateObjectRayDirection(), true))
                    rayQuery.CommitNonOpaqueTriangleHit();
            }
        }
        return rayQuery.CommittedStatus() == COMMITTED_NOTHING;
    }

    // The distance to the closest occluder of the ray with the visibility-ray candidate filter, or missDistance
    // when nothing occludes it. Keep visibility separate from the clamped distance: a distant occluder is still a hit.
    float traceVisibilityRayHitDistance(RayDesc ray, float missDistance, out bool visible)
    {
        RayQuery<RAY_FLAG_NONE> rayQuery;
        rayQuery.TraceRayInline(t_SceneBVH, RAY_FLAG_NONE, g_Const.ptConsts.instanceInclusionMask, ray);
        while (rayQuery.Proceed())
        {
            if (rayQuery.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE)
            {
                if (acceptCandidate(rayQuery.CandidateInstanceID() + rayQuery.CandidateGeometryIndex(), rayQuery.CandidatePrimitiveIndex(),
                                    rayQuery.CandidateTriangleBarycentrics(), rayQuery.CandidateObjectRayDirection(), true))
                    rayQuery.CommitNonOpaqueTriangleHit();
            }
        }
        visible = rayQuery.CommittedStatus() == COMMITTED_NOTHING;
        return visible ? missDistance : min(rayQuery.CommittedRayT(), missDistance);
    }
#endif
}

#endif // __PATH_TRACER_VISIBILITY_HLSLI__
