#ifndef __PATH_TRACER_VISIBILITY_HLSLI__
#define __PATH_TRACER_VISIBILITY_HLSLI__

#include "PathTracerBridge.hlsli"
#include "BSDFs/MaterialBridge.hlsli"

// Whether hit shaders can trace rays inline.
#if RTXPT_USE_INLINE_VISIBILITY || RTXPT_ENABLE_EFFECTS
#    define RTXPT_INLINE_HIT_RAYS 1
#else
#    define RTXPT_INLINE_HIT_RAYS 0
#endif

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

    // Whether material lets rays through its back faces: rays that find shadows (shadowRay) meet those of double-sided
    // occluders.
    bool cullsBackFaces(MaterialPTData material, bool shadowRay)
    {
        const bool occludes = shadowRay && (material.flags & kMaterialFlagDoubleSidedOcclusion) != 0u;
        return (material.flags & kMaterialFlagCullBackFaces) != 0u && !occludes;
    }

    // The share of the surface of subInstance that is there at worldPosition: none nearer to the camera than where it
    // starts to fade in, all of it from where the fade ends. The host forces the instances that fade, and those of an
    // opacity below 1 (getInstanceCoverage), non-opaque, so that their candidates are filtered whatever their materials.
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

    // The share of the surface of subInstance that is there at worldPosition, whatever its material: that of its near fade
    // and opacity.
    float getInstanceCoverage(SubInstanceData subInstance, float3 worldPosition)
    {
        return getNearFadeCoverage(subInstance, worldPosition) * subInstance.opacity;
    }

    // The share of the surface of subInstance that its material has at uv. The alpha of an alpha tested material blends,
    // without its cutoff, where the opacity of the instance is below 1.
    float getMaterialCoverage(SubInstanceData subInstance, MaterialPTData material, float2 uv)
    {
        if (BlendsMaterialAlpha(subInstance, material))
            material.flags |= kMaterialFlagAlphaBlend;
        return getCoverage(material, uv);
    }

    // Independent coverage per layer and sample. Repeated visits to the same candidate
    // must agree, regardless of traversal order or whether the ray uses inline queries.
    // Visibility rays also pass through materials excluded from NEE. deltaOnlyPath tells whether another ray is the
    // camera's or follows it through delta lobes alone (SeesLayeredSurface).
    bool acceptCandidateImpl(uint subInstanceIndex, uint triangleIndex, float2 barycentrics, float3 objectRay, float3 worldPosition, bool visibilityRay, bool deltaOnlyPath)
    {
        const SubInstanceData subInstance = t_SubInstanceData[subInstanceIndex];
        const MaterialPTData material = getInstanceMaterial(subInstance);
        const bool layered = !visibilityRay && SeesLayeredSurface(subInstance, material, deltaOnlyPath);
        if (visibilityRay && (material.flags & kMaterialFlagExcludeFromNEE) != 0u)
            return false;
        if (IsAdditiveSubInstance(subInstance) && !layered)
            return false;
        // Layered surfaces but the double sided ones show on their front faces alone. Glass bends the light at its back faces,
        // but the others are not there at theirs: a ray that started again behind one would miss a wall that touches it.
        const bool transmissive    = (material.flags & kMaterialFlagHasTransmission) != 0u;
        const bool frontFacesAlone = layered && !transmissive && ShowsLayerOnFrontFacesAlone(material);
        const bool cull = frontFacesAlone || cullsBackFaces(material, visibilityRay);
        const bool alpha = (material.flags & (kMaterialFlagAlphaTested | kMaterialFlagAlphaBlend)) != 0u;
        const float instanceCoverage = layered ? getNearFadeCoverage(subInstance, worldPosition) : getInstanceCoverage(subInstance, worldPosition);
        if (instanceCoverage <= 0.0)
            return false;
        if (!alpha && !cull && instanceCoverage >= 1.0)
            return true;

        GeometryVertexData v0, v1, v2;
        getTriangleVertices(subInstance, triangleIndex, v0, v1, v2);
        if (cull && isBackFacing(subInstance, v0, v1, v2, objectRay))
            return false;

        float materialCoverage = alpha ? getMaterialCoverage(subInstance, material, interpolateTexCoord(v0, v1, v2, barycentrics)) : 1.0;
        // The hit shader weighs a layered surface by its alpha (LayeredSurface), so it is there wherever it shows at all.
        if (layered && materialCoverage > 0.0)
            materialCoverage = 1.0;
        const float coverage = materialCoverage * instanceCoverage;
        if (coverage <= 0.0 || coverage >= 1.0)
            return coverage >= 1.0;
        uint seed = Hash32Combine(getSampleIndex(), subInstanceIndex);
        seed = Hash32Combine(seed, triangleIndex);
        seed = Hash32Combine(seed, asuint(barycentrics.x));
        seed = Hash32Combine(seed, asuint(barycentrics.y));
        return Hash32ToFloat(Hash32(seed)) < coverage;
    }

    // The candidate filter of the primary hit group, which primary and scatter rays use. deltaOnlyPath is that of the path
    // of the ray (PathFlags::deltaOnlyPath).
    bool acceptPrimaryCandidate(uint subInstanceIndex, uint triangleIndex, float2 barycentrics, float3 objectRay, float3 worldPosition, bool deltaOnlyPath)
    {
        return acceptCandidateImpl(subInstanceIndex, triangleIndex, barycentrics, objectRay, worldPosition, false, deltaOnlyPath);
    }

    bool acceptVisibilityCandidate(uint subInstanceIndex, uint triangleIndex, float2 barycentrics, float3 objectRay, float3 worldPosition)
    {
        return acceptCandidateImpl(subInstanceIndex, triangleIndex, barycentrics, objectRay, worldPosition, true, false);
    }

    // Whether a ray in the direction objectRay, one that finds shadows or not (shadowRay), meets subInstance, of material,
    // where it is opaque.
    bool isOpaqueAt(SubInstanceData subInstance, MaterialPTData material, uint triangleIndex, float2 barycentrics, float3 objectRay, bool shadowRay)
    {
        if ((material.flags & kMaterialFlagAlphaBlend) != 0u || subInstance.opacity < 1.0 || IsAdditiveSubInstance(subInstance))
            return false;

        GeometryVertexData v0, v1, v2;
        getTriangleVertices(subInstance, triangleIndex, v0, v1, v2);
        if (cullsBackFaces(material, shadowRay) && isBackFacing(subInstance, v0, v1, v2, objectRay))
            return false;

        return getCoverage(material, interpolateTexCoord(v0, v1, v2, barycentrics)) >= 1.0;
    }

    // The candidate filter of traceHardShadowRay: the visibility rays', but the same for every sample,
    // so that the shadows have no noise. Blended materials and instances that are not opaque, whose coverage the others
    // take at random, cast none; surfaces that fade in near the camera cast theirs whole.
    bool acceptOpaqueOccluder(uint subInstanceIndex, uint triangleIndex, float2 barycentrics, float3 objectRay)
    {
        const SubInstanceData subInstance = t_SubInstanceData[subInstanceIndex];
        const MaterialPTData  material    = getInstanceMaterial(subInstance);
        if ((material.flags & kMaterialFlagExcludeFromNEE) != 0u)
            return false;

        return isOpaqueAt(subInstance, material, triangleIndex, barycentrics, objectRay, true);
    }

    // The candidate filter of the rays of reflections without noise: that of acceptOpaqueOccluder, but with the materials that
    // are excluded from NEE for shadowing no light, as lamps around a point light. Liquids, excluded as well, transmit.
    bool acceptReflectedSurface(uint subInstanceIndex, uint triangleIndex, float2 barycentrics, float3 objectRay)
    {
        const SubInstanceData subInstance = t_SubInstanceData[subInstanceIndex];
        const MaterialPTData  material    = getInstanceMaterial(subInstance);
        const uint            liquidFlags = kMaterialFlagExcludeFromNEE | kMaterialFlagHasTransmission;
        if ((material.flags & liquidFlags) == liquidFlags)
            return false;

        return isOpaqueAt(subInstance, material, triangleIndex, barycentrics, objectRay, false);
    }

    // Whether no occluder is on ray, by the hard shadows without noise of acceptOpaqueOccluder. With ignoreFaded, surfaces
    // that the near fade hides entirely cast none, as those of the visibility rays. It needs inline rays.
    bool traceHardShadowRay(RayDesc ray, uint instanceMask, bool ignoreFaded)
    {
        RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> rayQuery;
        rayQuery.TraceRayInline(t_SceneBVH, RAY_FLAG_NONE, instanceMask, ray);
        while (rayQuery.Proceed())
        {
            if (rayQuery.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE)
                continue;

            const uint   subInstanceIndex = rayQuery.CandidateInstanceID() + rayQuery.CandidateGeometryIndex();
            const float3 worldPosition    = ray.Origin + ray.Direction * rayQuery.CandidateTriangleRayT();
            if (ignoreFaded && getNearFadeCoverage(t_SubInstanceData[subInstanceIndex], worldPosition) <= 0.0)
                continue;

            if (acceptOpaqueOccluder(subInstanceIndex, rayQuery.CandidatePrimitiveIndex(), rayQuery.CandidateTriangleBarycentrics(), rayQuery.CandidateObjectRayDirection()))
                rayQuery.CommitNonOpaqueTriangleHit();
        }
        return rayQuery.CommittedStatus() == COMMITTED_NOTHING;
    }

    // The distance to the closest occluder on ray, by the filter of traceHardShadowRay, or ray.TMax without one.
    float traceHardShadowRayDistance(RayDesc ray, uint instanceMask)
    {
        RayQuery<RAY_FLAG_NONE> rayQuery;
        rayQuery.TraceRayInline(t_SceneBVH, RAY_FLAG_NONE, instanceMask, ray);
        while (rayQuery.Proceed())
        {
            if (rayQuery.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
                acceptOpaqueOccluder(rayQuery.CandidateInstanceID() + rayQuery.CandidateGeometryIndex(), rayQuery.CandidatePrimitiveIndex(),
                                     rayQuery.CandidateTriangleBarycentrics(), rayQuery.CandidateObjectRayDirection()))
                rayQuery.CommitNonOpaqueTriangleHit();
        }
        return rayQuery.CommittedStatus() == COMMITTED_NOTHING ? ray.TMax : rayQuery.CommittedRayT();
    }

#if USE_DX_HIT_OBJECT_EXTENSION || RTXPT_ENABLE_SKY_OCCLUDERS
    // Finishes rayQuery, which traces ray, with the candidate filter of the primary hit group.
    void findScatterHit(RayDesc ray, bool deltaOnlyPath, inout RayQuery<RAY_FLAG_NONE> rayQuery)
    {
        while (rayQuery.Proceed())
        {
            if (rayQuery.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
                acceptPrimaryCandidate(rayQuery.CandidateInstanceID() + rayQuery.CandidateGeometryIndex(), rayQuery.CandidatePrimitiveIndex(),
                                       rayQuery.CandidateTriangleBarycentrics(), rayQuery.CandidateObjectRayDirection(),
                                       ray.Origin + ray.Direction * rayQuery.CandidateTriangleRayT(), deltaOnlyPath))
                rayQuery.CommitNonOpaqueTriangleHit();
        }
    }
#endif

#if USE_DX_HIT_OBJECT_EXTENSION
    void traceScatterRay(RayDesc ray, uint instanceMask, bool deltaOnlyPath, inout RayQuery<RAY_FLAG_NONE> rayQuery)
    {
        rayQuery.TraceRayInline(t_SceneBVH, RAY_FLAG_NONE, instanceMask, ray);
        findScatterHit(ray, deltaOnlyPath, rayQuery);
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
#if RTXPT_INLINE_HIT_RAYS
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

    // Whether a candidate is a surface of the model modelID (CelshadeData::modelID) whose cel shading has all of flags. The
    // answer is the same for every sample, so that what follows from it has no noise: blended surfaces, and those that
    // fade in near the camera, count wherever they show at all.
    bool isCelshadedPartOfModel(uint modelID, uint flags, uint subInstanceIndex, uint triangleIndex, float2 barycentrics, float3 objectRay, float3 worldPosition)
    {
        const SubInstanceData subInstance = t_SubInstanceData[subInstanceIndex];
        if (subInstance.celshadeIndex == kNoCelshadeIndex)
            return false;

        const bool hasFlags = (t_CelshadeData[subInstance.celshadeIndex].flags & flags) == flags;
        if (!hasFlags || t_CelshadeData[subInstance.celshadeIndex].modelID != modelID)
            return false;
        if (getInstanceCoverage(subInstance, worldPosition) <= 0.0)
            return false;

        const MaterialPTData material = getInstanceMaterial(subInstance);
        GeometryVertexData   v0, v1, v2;
        getTriangleVertices(subInstance, triangleIndex, v0, v1, v2);
        if ((material.flags & kMaterialFlagCullBackFaces) != 0u && isBackFacing(subInstance, v0, v1, v2, objectRay))
            return false;

        const bool alpha = (material.flags & (kMaterialFlagAlphaTested | kMaterialFlagAlphaBlend)) != 0u;
        return !alpha || getMaterialCoverage(subInstance, material, interpolateTexCoord(v0, v1, v2, barycentrics)) > 0.0;
    }

    // Whether the hair of the model modelID, moved by push, hides position from a viewer viewDistance away in the unit
    // direction view: whether the hair is where a ray that is moved back by push passes. That ray runs from the viewer to
    // the surface, as those that show the hair do, so that it meets the same sides of the hair. The viewer is where that ray
    // starts: past a dielectric boundary it rejected, hair before the boundary casts no shadow.
    bool isShadowedByHair(uint modelID, float3 position, float3 push, float3 view, float viewDistance, uint instanceMask)
    {
        RayDesc ray;
        ray.Origin    = position - push + view * viewDistance;
        ray.Direction = -view;
        ray.TMin      = 0.0;
        ray.TMax      = viewDistance;

        RayQuery<RAY_FLAG_FORCE_NON_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> rayQuery;
        rayQuery.TraceRayInline(t_SceneBVH, RAY_FLAG_NONE, instanceMask, ray);
        while (rayQuery.Proceed())
        {
            if (rayQuery.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
                isCelshadedPartOfModel(modelID, kCelshadeFlagHair, rayQuery.CandidateInstanceID() + rayQuery.CandidateGeometryIndex(),
                                       rayQuery.CandidatePrimitiveIndex(), rayQuery.CandidateTriangleBarycentrics(),
                                       rayQuery.CandidateObjectRayDirection(), ray.Origin + ray.Direction * rayQuery.CandidateTriangleRayT()))
                rayQuery.CommitNonOpaqueTriangleHit();
        }
        return rayQuery.CommittedStatus() != COMMITTED_NOTHING;
    }

    // A point of a triangle that a ray met.
    struct TriangleHit
    {
        uint     subInstanceIndex;
        uint     triangleIndex;
        float2   barycentrics;
        float    distance;
        float3x3 objectToWorld;
    };

    // Whether a face of the model modelID that shows through its hair (kCelshadeFlagHairFaceMix) is behind position, at
    // most maxDistance away along the unit direction rayDir, and the nearest one.
    bool findFaceBehindHair(uint modelID, float3 position, float3 rayDir, float maxDistance, uint instanceMask, out TriangleHit hit)
    {
        hit = (TriangleHit)0;

        RayDesc ray;
        ray.Origin    = position;
        ray.Direction = rayDir;
        ray.TMin      = 0.0;
        ray.TMax      = maxDistance;

        RayQuery<RAY_FLAG_FORCE_NON_OPAQUE> rayQuery;
        rayQuery.TraceRayInline(t_SceneBVH, RAY_FLAG_NONE, instanceMask, ray);
        while (rayQuery.Proceed())
        {
            if (rayQuery.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
                isCelshadedPartOfModel(modelID, kCelshadeFlagFace | kCelshadeFlagHairFaceMix, rayQuery.CandidateInstanceID() + rayQuery.CandidateGeometryIndex(),
                                       rayQuery.CandidatePrimitiveIndex(), rayQuery.CandidateTriangleBarycentrics(),
                                       rayQuery.CandidateObjectRayDirection(), ray.Origin + ray.Direction * rayQuery.CandidateTriangleRayT()))
                rayQuery.CommitNonOpaqueTriangleHit();
        }
        if (rayQuery.CommittedStatus() == COMMITTED_NOTHING)
            return false;

        hit.subInstanceIndex = rayQuery.CommittedInstanceID() + rayQuery.CommittedGeometryIndex();
        hit.triangleIndex    = rayQuery.CommittedPrimitiveIndex();
        hit.barycentrics     = rayQuery.CommittedTriangleBarycentrics();
        hit.distance         = rayQuery.CommittedRayT();
        hit.objectToWorld    = (float3x3)rayQuery.CommittedObjectToWorld3x4();
        return true;
    }
#endif
}

#endif // __PATH_TRACER_VISIBILITY_HLSLI__
