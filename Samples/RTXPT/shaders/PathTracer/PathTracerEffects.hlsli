#ifndef __PATH_TRACER_EFFECTS_HLSLI__
#define __PATH_TRACER_EFFECTS_HLSLI__

// The effects of a scene (RTXPTSceneEffectDesc): emitters in front of the scene that a view's camera rays, and the rays
// that continue them straight through glass (PathFlags::deltaTransmissionPath), see without hitting them. Each segment
// of such a ray adds the radiance of the effects it crosses before the surface it hits, times the throughput the
// segment starts with; the effects hide nothing, light nothing and cast no shadow. Ray generation traces them inline
// in the effect TLAS: Reference adds them to its sample, BuildDenoisingLayers writes them to u_EffectRadiance, which the
// realtime pipeline adds to its HDR after denoising, super resolution and reconstruction. FillDenoisingLayers replays
// what Build traced from the camera and sees none, nor does SHaRC training.

#include "PathTracer.hlsli"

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
RaytracingAccelerationStructure t_EffectBVH;
StructuredBuffer<EffectData>    t_EffectData;
#    if PATH_TRACER_MODE == PATH_TRACER_MODE_BUILD_DENOISING_LAYERS
// The radiance of the effects of each pixel's camera rays, in working units; written for every pixel of a frame whose
// view sees effects (ptConsts.effectInclusionMask).
VK_IMAGE_FORMAT("rgba16f") RWTexture2D<float4> u_EffectRadiance;
#    endif

namespace PathTracer
{
    // A texel with less alpha emits nothing (RTXPTSceneEffectDesc).
    static const float kEffectAlphaCutoff = 0.001;

    // Moves color toward the curve 4x^3 - 5.2x^2 + 2.2x by blendShift, from 0 to 1 (RTXPTSceneEffectDesc::BlendShift).
    float3 ApplyEffectBlendShift(const float3 color, const float blendShift)
    {
        const float3 shifted = color * (2.2 + color * (4.0 * color - 5.2));
        return lerp(color, shifted, blendShift);
    }

    // The radiance, in working units, that effect emits at uv of its texture.
    float3 EvalEffectEmission(const EffectData effect, const float2 uv)
    {
        const MaterialPTData material = Bridge::getMaterial(effect.materialID);
        float4               texel    = float4(1.0, 1.0, 1.0, 1.0);
        if ((material.flags & kMaterialFlagHasBaseColorTexture) != 0u)
            texel = Bridge::sampleMaterialTexture(material.baseColorTextureIndex, MaterialSamplerIndex(material, kSamplerBaseColor),
                                                  material.baseColorTextureSlice, saturate(uv), MakeLevelZeroFootprint(), material.baseColorUV);
        if (texel.a < kEffectAlphaCutoff)
            return float3(0.0, 0.0, 0.0);
        const float3 color = effect.color * pow(max(texel.rgb, 0.0), effect.textureGamma);
        return ApplyEffectBlendShift(color, effect.blendShift) * (effect.emissionScale * g_Const.ptConsts.radianceScale);
    }

    // The radiance of the effects the view sees along ray from ray.TMin to hitT, times thp. Every effect the segment
    // crosses adds its emission; no candidate is committed, so none hides another.
    float3 TraceEffects(RayDesc ray, const float hitT, const float3 thp)
    {
        const uint mask = g_Const.ptConsts.effectInclusionMask;
        if (mask == 0u || !(hitT > ray.TMin))
            return float3(0.0, 0.0, 0.0);
        ray.TMax = hitT;

        RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES | RAY_FLAG_FORCE_NON_OPAQUE> query;
        query.TraceRayInline(t_EffectBVH, RAY_FLAG_NONE, mask, ray);
        float3 radiance = float3(0.0, 0.0, 0.0);
        while (query.Proceed())
        {
            // The quad of an effect spans x and y from 0 to 1 in object space: its point is the effect's (u, v), whose
            // texture coordinates are (u, 1 - v).
            const EffectData effect = t_EffectData[query.CandidateInstanceID()];
            const float3     quadPoint = query.CandidateObjectRayOrigin() + query.CandidateTriangleRayT() * query.CandidateObjectRayDirection();
            radiance += EvalEffectEmission(effect, float2(quadPoint.x, 1.0 - quadPoint.y));
        }
        return thp * radiance;
    }
} // namespace PathTracer
#endif

#endif // __PATH_TRACER_EFFECTS_HLSLI__
