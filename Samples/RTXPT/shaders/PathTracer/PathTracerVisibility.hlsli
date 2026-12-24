#ifndef __PATH_TRACER_VISIBILITY_HLSLI__
#define __PATH_TRACER_VISIBILITY_HLSLI__

#include "PathTracerBridge.hlsli"
#include "BSDFs/MaterialBridge.hlsli"

namespace Bridge
{
    // Whether a ray meets the back face of a triangle, which materials that cull back faces let through.
    bool isBackFacing(SubInstanceData subInstance, GeometryVertexData v0, GeometryVertexData v1, GeometryVertexData v2, float3 objectRay)
    {
        // Mirrored vertices wind their front faces the other way round.
        const bool mirrored    = HasMirroredVertices(subInstance);
        const bool backWinding = dot(cross(v1.position - v0.position, v2.position - v0.position), objectRay) >= 0.0;
        return backWinding != mirrored;
    }

    // The share of the surface of subInstance that is there at worldPosition: none nearer to the camera than where it
    // starts to fade in, all of it from where the fade ends. The host forces the instances that fade non-opaque, so that
    // their candidates are filtered whatever their materials (RTXPTInstanceNearFade).
    float getNearFadeCoverage(SubInstanceData subInstance, float3 worldPosition)
    {
        if (subInstance.nearFadeEnd <= 0.0)
            return 1.0;

        const float cameraDistance = distance(worldPosition, g_Const.ptConsts.camera.PosW);
        if (cameraDistance < subInstance.nearFadeStart)
            return 0.0;
        if (cameraDistance >= subInstance.nearFadeEnd)
            return 1.0;
        return (cameraDistance - subInstance.nearFadeStart) / (subInstance.nearFadeEnd - subInstance.nearFadeStart);
    }

    // Independent coverage per layer and sample. Repeated visits to the same candidate
    // must agree, regardless of traversal order or whether the ray uses inline queries.
    // Visibility rays also pass through materials excluded from NEE.
    bool acceptCandidateImpl(uint subInstanceIndex, uint triangleIndex, float2 barycentrics, float3 objectRay, float3 worldPosition, bool visibilityRay)
    {
        const SubInstanceData subInstance = t_SubInstanceData[subInstanceIndex];
        const MaterialPTData material = getMaterial(subInstance.MaterialID);
        if (visibilityRay && (material.flags & kMaterialFlagExcludeFromNEE) != 0u)
            return false;
        const bool cull = (material.flags & kMaterialFlagCullBackFaces) != 0u;
        const bool alpha = (material.flags & (kMaterialFlagAlphaTested | kMaterialFlagAlphaBlend)) != 0u;
        const float nearFade = getNearFadeCoverage(subInstance, worldPosition);
        if (nearFade <= 0.0)
            return false;
        if (!alpha && !cull && nearFade >= 1.0)
            return true;

        GeometryVertexData v0, v1, v2;
        getTriangleVertices(subInstance, triangleIndex, v0, v1, v2);
        if (cull && isBackFacing(subInstance, v0, v1, v2, objectRay))
            return false;

        const float materialCoverage = alpha ? getCoverage(material, interpolateTexCoord(v0, v1, v2, barycentrics)) : 1.0;
        const float coverage         = materialCoverage * nearFade;
        if (coverage <= 0.0 || coverage >= 1.0)
            return coverage >= 1.0;
        uint seed = Hash32Combine(getSampleIndex(), subInstanceIndex);
        seed = Hash32Combine(seed, triangleIndex);
        seed = Hash32Combine(seed, asuint(barycentrics.x));
        seed = Hash32Combine(seed, asuint(barycentrics.y));
        return Hash32ToFloat(Hash32(seed)) < coverage;
    }

    // The candidate filter of the primary hit group, which primary and scatter rays use.
    bool acceptPrimaryCandidate(uint subInstanceIndex, uint triangleIndex, float2 barycentrics, float3 objectRay, float3 worldPosition)
    {
        return acceptCandidateImpl(subInstanceIndex, triangleIndex, barycentrics, objectRay, worldPosition, false);
    }

    bool acceptVisibilityCandidate(uint subInstanceIndex, uint triangleIndex, float2 barycentrics, float3 objectRay, float3 worldPosition)
    {
        return acceptCandidateImpl(subInstanceIndex, triangleIndex, barycentrics, objectRay, worldPosition, true);
    }

    // The candidate filter of the hard shadows of a rasterized view: the visibility rays', but the same for every sample,
    // so that the shadows have no noise. Blended materials, whose coverage the others take at random, cast none; surfaces
    // that fade in near the camera cast theirs whole.
    bool acceptOpaqueOccluder(uint subInstanceIndex, uint triangleIndex, float2 barycentrics, float3 objectRay)
    {
        const SubInstanceData subInstance = t_SubInstanceData[subInstanceIndex];
        const MaterialPTData  material    = getMaterial(subInstance.MaterialID);
        if ((material.flags & (kMaterialFlagExcludeFromNEE | kMaterialFlagAlphaBlend)) != 0u)
            return false;

        GeometryVertexData v0, v1, v2;
        getTriangleVertices(subInstance, triangleIndex, v0, v1, v2);
        if ((material.flags & kMaterialFlagCullBackFaces) != 0u && isBackFacing(subInstance, v0, v1, v2, objectRay))
            return false;

        return getCoverage(material, interpolateTexCoord(v0, v1, v2, barycentrics)) >= 1.0;
    }

#if USE_DX_HIT_OBJECT_EXTENSION
    void traceScatterRay(RayDesc ray, uint instanceMask, inout RayQuery<RAY_FLAG_NONE> rayQuery)
    {
        rayQuery.TraceRayInline(t_SceneBVH, RAY_FLAG_NONE, instanceMask, ray);
        while (rayQuery.Proceed())
        {
            if (rayQuery.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
                acceptPrimaryCandidate(rayQuery.CandidateInstanceID() + rayQuery.CandidateGeometryIndex(), rayQuery.CandidatePrimitiveIndex(),
                                       rayQuery.CandidateTriangleBarycentrics(), rayQuery.CandidateObjectRayDirection(),
                                       ray.Origin + ray.Direction * rayQuery.CandidateTriangleRayT()))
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

// Also with effects, which need inline ray tracing: the shadow rays of the entity lights trace inline from the hit
// shaders of every variant, BuildDenoisingLayers' too, whose pipeline has no visibility hit group to recurse into
// (PathTracerEntityLights.hlsli).
#if RTXPT_USE_INLINE_VISIBILITY || RTXPT_ENABLE_EFFECTS
    bool traceVisibilityRay(RayDesc ray, uint instanceMask)
    {
        RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> rayQuery;
        rayQuery.TraceRayInline(t_SceneBVH, RAY_FLAG_NONE, instanceMask, ray);
        while (rayQuery.Proceed())
        {
            if (rayQuery.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE)
            {
                if (acceptVisibilityCandidate(rayQuery.CandidateInstanceID() + rayQuery.CandidateGeometryIndex(), rayQuery.CandidatePrimitiveIndex(),
                                              rayQuery.CandidateTriangleBarycentrics(), rayQuery.CandidateObjectRayDirection(),
                                              ray.Origin + ray.Direction * rayQuery.CandidateTriangleRayT()))
                    rayQuery.CommitNonOpaqueTriangleHit();
            }
        }
        return rayQuery.CommittedStatus() == COMMITTED_NOTHING;
    }

    // The distance to the closest occluder of the ray with the visibility-ray candidate filter, or missDistance
    // when nothing occludes it. Keep visibility separate from the clamped distance: a distant occluder is still a hit.
    float traceVisibilityRayHitDistance(RayDesc ray, uint instanceMask, float missDistance, out bool visible)
    {
        RayQuery<RAY_FLAG_NONE> rayQuery;
        rayQuery.TraceRayInline(t_SceneBVH, RAY_FLAG_NONE, instanceMask, ray);
        while (rayQuery.Proceed())
        {
            if (rayQuery.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE)
            {
                if (acceptVisibilityCandidate(rayQuery.CandidateInstanceID() + rayQuery.CandidateGeometryIndex(), rayQuery.CandidatePrimitiveIndex(),
                                              rayQuery.CandidateTriangleBarycentrics(), rayQuery.CandidateObjectRayDirection(),
                                              ray.Origin + ray.Direction * rayQuery.CandidateTriangleRayT()))
                    rayQuery.CommitNonOpaqueTriangleHit();
            }
        }
        visible = rayQuery.CommittedStatus() == COMMITTED_NOTHING;
        return visible ? missDistance : min(rayQuery.CommittedRayT(), missDistance);
    }
#endif
}

#endif // __PATH_TRACER_VISIBILITY_HLSLI__
