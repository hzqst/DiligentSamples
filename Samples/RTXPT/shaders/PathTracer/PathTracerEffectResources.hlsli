#ifndef __PATH_TRACER_EFFECT_RESOURCES_HLSLI__
#define __PATH_TRACER_EFFECT_RESOURCES_HLSLI__

// The resources of what a view sees and receives beside the scene: the effects (RTXPTSceneEffectDesc), which ray
// generation traces (PathTracerEffects.hlsli), and the entity lights (RTXPTSceneEntityLightDesc), which the hit shaders
// evaluate (PathTracerEntityLights.hlsli). Only Reference and BuildDenoisingLayers use them, SHaRC training never.
// Declared apart from both, so that the hit shaders, which PathTracer.hlsli includes before ray generation includes
// PathTracerEffects.hlsli, see them too.

#include "Config.h"
#include "PathTracerShared.h"
#include "PathTracerHelpers.hlsli"

#ifndef RTXPT_ENABLE_EFFECTS
#    define RTXPT_ENABLE_EFFECTS 0
#endif

#if RTXPT_ENABLE_EFFECTS && !RTXPT_SHARC_TRAIN && \
    (PATH_TRACER_MODE == PATH_TRACER_MODE_REFERENCE || PATH_TRACER_MODE == PATH_TRACER_MODE_BUILD_DENOISING_LAYERS)
#    define RTXPT_TRACE_EFFECTS 1
#else
#    define RTXPT_TRACE_EFFECTS 0
#endif

#if RTXPT_TRACE_EFFECTS || defined(__INTELLISENSE__)
RaytracingAccelerationStructure   t_EffectBVH;
StructuredBuffer<EffectData>      t_EffectData;
StructuredBuffer<EntityLightData> t_EntityLightData;
#    if PATH_TRACER_MODE == PATH_TRACER_MODE_BUILD_DENOISING_LAYERS
// The effect radiance of each pixel: the radiance of the effects its camera rays see and of the entity lights on the
// surfaces they reach, in working units. Ray generation clears it for every pixel of a frame whose view sees effects or
// entity lights (ptConsts.effectInclusionMask, ptConsts.entityLightInclusionMask); the hit shaders add the lights and
// ray generation the effects (AddEffectRadiance).
VK_IMAGE_FORMAT("rgba16f") RWTexture2D<float4> u_EffectRadiance;

// Adds radiance, finite and not negative, to the effect radiance of the pixel at pixelPos, which stays within the
// largest finite value of its RGBA16F texels: a glossy highlight of an entity light can exceed it.
void AddEffectRadiance(const uint2 pixelPos, const float3 radiance)
{
    const float3 sum           = u_EffectRadiance[pixelPos].rgb + radiance;
    u_EffectRadiance[pixelPos] = float4(min(sum, HLF_MAX.xxx), 0.0);
}
#    endif
#endif

#endif // __PATH_TRACER_EFFECT_RESOURCES_HLSLI__
