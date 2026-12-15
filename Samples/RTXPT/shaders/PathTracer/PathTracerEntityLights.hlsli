#ifndef __PATH_TRACER_ENTITY_LIGHTS_HLSLI__
#define __PATH_TRACER_ENTITY_LIGHTS_HLSLI__

// The entity lights of a scene (RTXPTSceneEntityLightDesc): point lights apart from light sampling that light, with
// hard shadows, the surfaces a view's camera rays reach through delta lobes alone, without NEE, MIS or the firefly
// filters. Reference adds them to its sample where a delta-only path (PathFlags::deltaOnlyPath) meets a surface;
// BuildDenoisingLayers adds them to u_EffectRadiance where a surface becomes the base of its denoising layer, which the
// realtime pipeline adds to its HDR after denoising, super resolution and reconstruction. FillDenoisingLayers and SHaRC
// see none, so nothing counts them twice. PathTracer.hlsli includes this file after the helpers it uses.

#include "PathTracerEffectResources.hlsli"

#if RTXPT_TRACE_EFFECTS || defined(__INTELLISENSE__)
namespace PathTracer
{
    // The attenuation below which an entity light stops. Keep in sync with kRTXPTEntityLightMinAttenuation in
    // RTXPTSceneRuntime.hpp.
    static const float kEntityLightMinAttenuation = 0.004;
    // The squared distance below which a light lies on the surface, which then has no direction to receive it from.
    static const float kEntityLightMinDistanceSquared = 1e-8;

    // Whether a shadow ray from the surface reaches a light distance away in direction dir. It traces inline in every
    // variant (see Bridge::traceVisibilityRay).
    bool IsEntityLightVisible(const SurfaceData surfaceData, const float3 dir, const float distance, const uint instanceMask)
    {
        const ShadingData shadingData = surfaceData.shadingData;

        RayDesc ray;
        ray.Origin    = MakeVisibilityOrigin(shadingData.posW, shadingData.faceNCorrected, surfaceData.bsdf.standardData.N, dir, shadingData.posErrorScale);
        ray.Direction = dir;
        ray.TMin      = kVisibilityRayTMin;
        ray.TMax      = distance;
        return ray.TMax > ray.TMin && Bridge::traceVisibilityRay(ray, instanceMask);
    }

    // The radiance, in working units and without the path throughput, that the view's entity lights reflect from the
    // surface toward the ray that hit it: for each light, its irradiance pi * color * min(r^2 / d^2, 1) times the
    // non-delta BSDF, which holds the cosine of incidence, where a shadow ray reaches the light. Zero for a surface
    // without non-delta lobes.
    float3 EvalEntityLights(const SurfaceData surfaceData)
    {
        const uint viewMask    = g_Const.ptConsts.entityLightInclusionMask;
        const bool hasNonDelta = (FalcorBSDF::getLobes(surfaceData.bsdf.standardData) & kLobeTypeNonDelta) != 0u;
        if (viewMask == 0u || !hasNonDelta)
            return float3(0.0, 0.0, 0.0);

        const ShadingData shadingData  = surfaceData.shadingData;
        const uint        instanceMask = GetInstanceMask(surfaceData.viewModel);
        float3            radiance     = float3(0.0, 0.0, 0.0);
        for (uint i = 0u; i < g_Const.ptConsts.entityLightCount; ++i)
        {
            const EntityLightData light       = t_EntityLightData[i];
            const float3          toLight     = light.position - shadingData.posW;
            const float           distance2   = dot(toLight, toLight);
            const float           attenuation = min(light.radius * light.radius / distance2, 1.0);
            const bool            inView      = (light.mask & viewMask) != 0u;
            const bool            inRange     = distance2 > kEntityLightMinDistanceSquared && attenuation >= kEntityLightMinAttenuation;
            if (!inView || !inRange)
                continue;

            const float  distance = sqrt(distance2);
            const float3 dir      = toLight / distance;
            float3       diffuse, specular;
            EvalBSDFValueComponents(surfaceData.bsdf.standardData, shadingData.V, dir, diffuse, specular);
            const float  fadeOut      = ComputeShadowNoLFadeout(dir, shadingData.faceNCorrected, shadingData.shadowNoLFadeout);
            const float3 contribution = (diffuse + specular) * light.color * (K_PI * attenuation * fadeOut);
            if (!any(contribution > 0.0))
                continue;

            if (IsEntityLightVisible(surfaceData, dir, distance, instanceMask))
                radiance += contribution;
        }

        radiance *= g_Const.ptConsts.radianceScale;
        return all(isfinite(radiance)) ? radiance : float3(0.0, 0.0, 0.0);
    }

#    if PATH_TRACER_MODE == PATH_TRACER_MODE_BUILD_DENOISING_LAYERS
    // Adds radiance to the pixel's effect radiance, which ray generation cleared.
    void AddEntityLightRadiance(const uint2 pixelPos, const float3 radiance)
    {
        if (any(radiance > 0.0))
            u_EffectRadiance[pixelPos] += float4(radiance, 0.0);
    }
#    endif
} // namespace PathTracer
#endif

#endif // __PATH_TRACER_ENTITY_LIGHTS_HLSLI__
