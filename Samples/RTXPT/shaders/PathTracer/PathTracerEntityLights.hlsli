#ifndef __PATH_TRACER_ENTITY_LIGHTS_HLSLI__
#define __PATH_TRACER_ENTITY_LIGHTS_HLSLI__

// The entity lights of a scene (RTXPTSceneEntityLightDesc): point and spot lights apart from light sampling that light,
// with hard shadows, the surfaces a view's camera rays reach through delta lobes alone, without NEE, MIS or the firefly
// filters: GoldSrc's entity lights, dynamic lights and flashlights. Reference adds them to its sample where a
// delta-only path (PathFlags::deltaOnlyPath) meets a surface; BuildDenoisingLayers adds them to u_EffectRadiance where a
// surface becomes the base of its denoising layer, which the realtime pipeline adds to its HDR after denoising, super
// resolution and reconstruction. FillDenoisingLayers and SHaRC see none, so nothing counts them twice. PathTracer.hlsli
// includes this file after the helpers it uses.

#include "PathTracerEffectResources.hlsli"
#include "BSDFs/MaterialBridge.hlsli"
#include "Lighting/LightPacking.hlsli"
#include "Lighting/PolymorphicLight.hlsli"

#if RTXPT_TRACE_EFFECTS || defined(__INTELLISENSE__)
namespace PathTracer
{
    // The attenuation below which a Clamped point light stops; a spot light stops at its range instead. Keep in sync
    // with kRTXPTEntityLightMinAttenuation in RTXPTSceneRuntime.hpp.
    static const float kEntityLightMinAttenuation = 0.004;
    // The squared distance below which a light lies on the surface, which then has no direction to receive it from.
    static const float kEntityLightMinDistanceSquared = 1e-8;
    // The smallest distance, in scene units, at which a Windowed entity light attenuates. Keep in sync with
    // kRTXPTEntityLightWindowedMinDistance in RTXPTSceneRuntime.hpp.
    static const float kEntityLightWindowedMinDistance        = 0.01;
    static const float kEntityLightWindowedMinDistanceSquared = kEntityLightWindowedMinDistance * kEntityLightWindowedMinDistance;

    // Whether a shadow ray from the surface reaches a light distance away in direction dir, ignoring the occluders nearer
    // than SurfaceBSDFData::ownShadowDistance. It traces inline in every variant (see Bridge::traceVisibilityRay).
    bool IsEntityLightVisible(const SurfaceData surfaceData, const float3 dir, const float distance, const uint instanceMask)
    {
        const ShadingData shadingData      = surfaceData.shadingData;
        const float3      visibilityNormal = GetLightVisibilityNormal(surfaceData.bsdf.standardData, shadingData.faceNCorrected, false);

        const float ownShadowDistance = surfaceData.bsdf.standardData.ownShadowDistance;
        if (ownShadowDistance > 0.0 && distance <= ownShadowDistance)
            return true;

        RayDesc ray;
        ray.Origin    = MakeVisibilityOrigin(shadingData.posW, shadingData.faceNCorrected, visibilityNormal, dir, shadingData.posErrorScale);
        ray.Direction = dir;
        ray.TMin      = max(kVisibilityRayTMin, ownShadowDistance);
        ray.TMax      = distance;
        return ray.TMax > ray.TMin && Bridge::traceVisibilityRay(ray, instanceMask);
    }

    // The factor of pi * color in the irradiance that light gives at distance2 from it, by its falloff (see
    // RTXPTEntityLightFalloff): min(r^2 / d^2, 1) for a Clamped light, or 0 below kEntityLightMinAttenuation for a Clamped
    // point light; saturate(1 - (d^2 / r^2)^2) * r^2 / max(d^2, kEntityLightWindowedMinDistanceSquared), which is 0 from
    // its radius on, for a Windowed one.
    float GetEntityLightAttenuation(const EntityLightData light, const float distance2)
    {
        const float radius2 = light.radius * light.radius;
        if ((light.maskAndFlags & kEntityLightFlagWindowedFalloff) != 0u)
        {
            const float ratio2 = distance2 / radius2;
            const float window = saturate(1.0 - ratio2 * ratio2);
            return window * radius2 / max(distance2, kEntityLightWindowedMinDistanceSquared);
        }

        const float attenuation = min(radius2 / distance2, 1.0);
        const bool  isSpot      = (light.maskAndFlags & kEntityLightFlagSpot) != 0u;
        return isSpot || attenuation >= kEntityLightMinAttenuation ? attenuation : 0.0;
    }

    // The texel of the texture that light, a spot light with kEntityLightFlagSpotTexture, projects in the unit direction dir
    // from it, cosTheta the cosine of the angle to its axis (see RTXPTSceneEntityLightDesc): 0 outside its outer cone.
    float3 GetSpotTextureFactor(const EntityLightData light, const float3 axis, const float3 dir, const float cosTheta)
    {
        if (cosTheta < light.spotCosOuterCone)
            return float3(0.0, 0.0, 0.0);

        const float  sinOuterCone = sqrt(1.0 - light.spotCosOuterCone * light.spotCosOuterCone);
        const float2 offset       = float2(dot(dir, cross(axis, light.spotUp)), -dot(dir, light.spotUp)) / sinOuterCone;
        const float2 uv           = saturate(0.5 + 0.5 * offset);

        const MaterialPTData material = Bridge::getMaterial(light.spotMaterialID);
        const float4         texel    = Bridge::sampleMaterialTexture(material.baseColorTextureIndex, MaterialSamplerIndex(material, kSamplerBaseColor),
                                                                      material.baseColorTextureSlice, uv, MakeLevelZeroFootprint(), material.baseColorUV);
        return max(texel.rgb, 0.0);
    }

    // The factor by which the shape of light (see RTXPTEntityLightShape) scales the irradiance it gives a surface in the
    // direction toLight from it, distance2 away: 1 for a point light; for a spot light, 0 farther than its range, and
    // otherwise its texture (GetSpotTextureFactor) or, without one, its cone falloff (EvalSpotConeFalloff) at the angle
    // between its axis and the direction to the surface.
    float3 GetEntityLightShapeFactor(const EntityLightData light, const float3 toLight, const float distance2)
    {
        if ((light.maskAndFlags & kEntityLightFlagSpot) == 0u)
            return float3(1.0, 1.0, 1.0);

        if (distance2 > light.spotRange * light.spotRange)
            return float3(0.0, 0.0, 0.0);

        const float3 axis     = UnpackLightDirection(light.spotAxis);
        const float3 dir      = -toLight * rsqrt(distance2);
        const float  cosTheta = dot(axis, dir);
        if ((light.maskAndFlags & kEntityLightFlagSpotTexture) != 0u)
            return GetSpotTextureFactor(light, axis, dir, cosTheta);

        const float falloff = EvalSpotConeFalloff(light.spotCosOuterCone, light.spotCosConeSoftness, cosTheta);
        return float3(falloff, falloff, falloff);
    }

    // The TLAS instance mask of the shadow rays that leave the surface for an entity light whose owner casts no shadows
    // (kEntityLightFlagOwnerCastsNoShadows): the view's owner mask (RTXPTViewInstanceMasks::EntityLightOwner), or
    // instanceMask, the mask of the other shadow rays, when the view has none. From a view model, the bits only the camera
    // mask has join the owner mask, and those only the world mask has, of what the camera does not see, leave it. Keep in sync
    // with GetOwnerLightMask (RTXPTEmbeddedRenderer.cpp).
    uint GetEntityLightOwnerInstanceMask(const bool viewModel, const uint instanceMask)
    {
        const uint ownerMask = g_Const.ptConsts.entityLightOwnerInclusionMask;
        if (ownerMask == 0u)
            return instanceMask;

        const uint cameraMask    = g_Const.ptConsts.cameraInstanceInclusionMask;
        const uint worldMask     = g_Const.ptConsts.worldInstanceInclusionMask;
        const uint viewModelMask = cameraMask & ~worldMask;
        const uint worldOnlyMask = worldMask & ~cameraMask;
        return viewModel ? (ownerMask & ~worldOnlyMask) | viewModelMask : ownerMask;
    }

    // The radiance, in working units and without the path throughput, that the view's entity lights reflect from the
    // surface toward the ray that hit it: for each light, its irradiance pi * color * attenuation (see
    // GetEntityLightAttenuation and GetEntityLightShapeFactor) times the non-delta BSDF, which holds the cosine of
    // incidence, where a shadow ray reaches the light or the light casts no shadows (kEntityLightFlagNoShadows). The
    // shadow rays of a light whose owner casts no shadows leave the owner out (GetEntityLightOwnerInstanceMask). Lights
    // at the position of the last light a shadow ray was traced to, with the same mask, take its result, as the ray
    // would be the same: GoldSrc stacks many dynamic lights at one place. Zero for a surface without non-delta lobes.
    float3 EvalEntityLights(const SurfaceData surfaceData)
    {
        const uint viewMask    = g_Const.ptConsts.entityLightInclusionMask;
        const bool hasNonDelta = (FalcorBSDF::getLobes(surfaceData.bsdf.standardData) & kLobeTypeNonDelta) != 0u;
        if (viewMask == 0u || !hasNonDelta)
            return float3(0.0, 0.0, 0.0);

        const ShadingData shadingData        = surfaceData.shadingData;
        const uint        instanceMask       = GetInstanceMask(surfaceData.viewModel);
        const uint        ownerInstanceMask  = GetEntityLightOwnerInstanceMask(surfaceData.viewModel, instanceMask);
        float3            radiance           = float3(0.0, 0.0, 0.0);
        bool              hasTraced          = false;
        float3            lastTracedPosition = float3(0.0, 0.0, 0.0);
        uint              lastTracedMask     = 0u;
        bool              lastTracedVisible  = false;
        for (uint i = 0u; i < g_Const.ptConsts.entityLightCount; ++i)
        {
            const EntityLightData light = t_EntityLightData[i];
            if ((light.maskAndFlags & viewMask) == 0u)
                continue;

            const float3 toLight   = light.position - shadingData.posW;
            const float  distance2 = dot(toLight, toLight);
            if (!(distance2 > kEntityLightMinDistanceSquared))
                continue;

            const float3 attenuation = GetEntityLightAttenuation(light, distance2) * GetEntityLightShapeFactor(light, toLight, distance2);
            if (!any(attenuation > 0.0))
                continue;

            const float  distance = sqrt(distance2);
            const float3 dir      = toLight / distance;
            float3       diffuse, specular;
            EvalLightBSDFValueComponents(surfaceData.bsdf.standardData, shadingData.V, dir, diffuse, specular);
            const float  fadeOut      = ComputeLocalLightNoLFadeout(surfaceData.bsdf.standardData, dir, shadingData.faceNCorrected, shadingData.shadowNoLFadeout, false);
            const float3 contribution = (diffuse + specular) * light.color * (K_PI * attenuation * fadeOut);
            if (!any(contribution > 0.0))
                continue;

            const bool castsShadows   = (light.maskAndFlags & kEntityLightFlagNoShadows) == 0u;
            const bool skipsOwner     = (light.maskAndFlags & kEntityLightFlagOwnerCastsNoShadows) != 0u;
            const uint shadowMask     = skipsOwner ? ownerInstanceMask : instanceMask;
            const bool isNewShadowRay = !hasTraced || any(light.position != lastTracedPosition) || shadowMask != lastTracedMask;
            const bool needsTrace     = castsShadows && isNewShadowRay;
            if (needsTrace)
            {
                lastTracedVisible  = IsEntityLightVisible(surfaceData, dir, distance, shadowMask);
                lastTracedPosition = light.position;
                lastTracedMask     = shadowMask;
                hasTraced          = true;
            }

            if (!castsShadows || lastTracedVisible)
                radiance += contribution;
        }

        radiance *= g_Const.ptConsts.radianceScale;
        return all(isfinite(radiance)) ? radiance : float3(0.0, 0.0, 0.0);
    }

} // namespace PathTracer
#endif

#endif // __PATH_TRACER_ENTITY_LIGHTS_HLSLI__
