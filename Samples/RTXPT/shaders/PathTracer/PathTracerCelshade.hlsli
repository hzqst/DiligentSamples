#ifndef __PATH_TRACER_CELSHADE_HLSLI__
#define __PATH_TRACER_CELSHADE_HLSLI__

// The cel shading of instances (RTXPTInstanceDesc::pCelshades), by the formulas of StudioCelshade.hlsli that the host's
// rasterized pipelines share. It is a look for the viewer, not a material: only the camera and the paths that leave it
// through delta lobes alone see it, in mirrors and through glass. Every other path, and SHaRC, meets the surface with its
// own material, so that the light it gives the scene does not change with the viewer.
//
// A cel shaded surface reflects diffusely alone, without metalness and specular lobes. Its terminator, rims and highlights
// follow the one light direction of its record, whatever lights the scene has, and scale its albedo: the denoisers then
// see them in the albedo guides, and they keep sharp edges. The lights of the scene give the surface its brightness, those
// that BSDF rays cannot hit without a gradient (EvalLightBSDFValueComponents). A face takes all of these by their
// flattened directions (SurfaceBSDFData::GetLocalLightShare), so that a high light leaves no hard shade across it.
//
// The hair of a model shadows its face by a shape of its own (Bridge::isShadowedByHair), which takes the place of the
// shadows that the model casts on the face from those lights (SurfaceBSDFData::ownShadowDistance). It needs inline rays;
// without them, the face keeps the shadows of its model.
//
// The shadow side is deeper where the display shows the surface bright (GetStudioDisplayShadowColor). The light of the
// surface is not known when its albedo is made, so its brightness is that of the sunlight on it alone, by a shadow ray to
// the center of the sun, which has no noise. Other lights, and what tints the surface behind glass, do not count. This
// needs inline rays as well.
//
// The brows and eyes of a model show through its hair: the hair takes part of the base color of the face close behind it
// (MixHairWithFace), before it is shaded. This needs inline rays, too.

#include "PathTracerShared.h"

namespace PathTracer
{
    // How a cel shaded surface reflects light. The BSDF stores an albedo up to 1 (StandardBSDFData): gain, at least 1, is
    // the factor of the light it reflects beyond that, where rims and highlights exceed it. edge is
    // SurfaceBSDFData::celshadeEdge.
    struct CelshadeSurface
    {
        float3 albedo;
        float  gain;
        float  edge;

        static CelshadeSurface none()
        {
            CelshadeSurface surface;
            surface.albedo = float3(0.0, 0.0, 0.0);
            surface.gain   = 1.0;
            surface.edge   = 0.0;
            return surface;
        }
    };

    // Whether a surface that path meets shows its cel shading.
    bool IsCelshadeVisible(const PathState path)
    {
#if RTXPT_SHARC_TRAIN
        return false;
#else
        return path.isDeltaOnlyPath();
#endif
    }

    // A direction of the world, whose Y is up, in the axes of StudioCelshade.hlsli, whose Z is up.
    float3 WorldToStudioDirection(const float3 direction)
    {
        return float3(direction.x, -direction.z, direction.y);
    }

    bool IsCelshadeFace(const CelshadeData celshade) { return (celshade.flags & kCelshadeFlagFace) != 0u; }
    bool IsCelshadeHair(const CelshadeData celshade) { return (celshade.flags & kCelshadeFlagHair) != 0u; }

    // Whether the hair of its model shadows the surface instead of the model itself.
    bool HasCelshadeHairShadow(const CelshadeData celshade)
    {
#if RTXPT_INLINE_HIT_RAYS
        return (celshade.flags & kCelshadeFlagHairShadow) != 0u;
#else
        return false;
#endif
    }

    // Whether the hair of its model shadows the surface at position, which a ray of path, still at its origin, meets
    // viewDistance away. view is the unit direction back along the ray.
    bool IsShadowedByCelshadeHair(const CelshadeData celshade, const PathState path, const float3 position, const float3 view, const float viewDistance)
    {
#if RTXPT_INLINE_HIT_RAYS
        if (!HasCelshadeHairShadow(celshade))
            return false;

        const uint instanceMask = GetInstanceMask(path.hasFlag(PathFlags::seesViewModels));
        return Bridge::isShadowedByHair(celshade.modelID, position, celshade.hairShadowPush, view, viewDistance, instanceMask);
#else
        return false;
#endif
    }

    // The base color of a surface at position, which a ray of path in the direction rayDir meets, with that of the face of
    // its model that shows through it: baseColor for all but hair with such a face behind it. path is still at the origin of
    // the ray, hitDistance before position.
    float3 MixHairWithFace(const CelshadeData celshade, const PathState path, const float3 baseColor, const float3 position, const float3 rayDir, const float hitDistance)
    {
#if RTXPT_INLINE_HIT_RAYS
        const uint hairFlags = kCelshadeFlagHair | kCelshadeFlagHairFaceMix;
        if ((celshade.flags & hairFlags) != hairFlags)
            return baseColor;

        const uint          instanceMask = GetInstanceMask(path.hasFlag(PathFlags::seesViewModels));
        Bridge::TriangleHit hit;
        if (!Bridge::findFaceBehindHair(celshade.modelID, position, rayDir, celshade.faceMixDistance, instanceMask, hit))
            return baseColor;

        const SubInstanceData subInstance = t_SubInstanceData[hit.subInstanceIndex];
        const MaterialPTData  material    = Bridge::getMaterial(subInstance.MaterialID);
        GeometryVertexData    v0, v1, v2;
        Bridge::getTriangleVertices(subInstance, hit.triangleIndex, v0, v1, v2);

        const MaterialTextureFootprint coneFootprint = ComputeMaterialFootprint(path.rayCone.widthAt(hitDistance + hit.distance),
                                                                                rayDir,
                                                                                mul(hit.objectToWorld, v1.position - v0.position),
                                                                                mul(hit.objectToWorld, v2.position - v0.position),
                                                                                v1.texCoord0 - v0.texCoord0,
                                                                                v2.texCoord0 - v0.texCoord0);
        const MaterialTextureFootprint footprint     = ApplyTextureLODBias(coneFootprint, g_Const.ptConsts.texLODBias);

        const float2 texCoord  = Bridge::interpolateTexCoord(v0, v1, v2, hit.barycentrics);
        const float4 faceColor = Bridge::getBaseColor(material, texCoord, footprint);
        const float  faceMask  = Bridge::getCelshadeMask(material, texCoord, footprint).a;
        return MixStudioHairFaceColor(baseColor, faceColor.rgb, faceColor.a * faceMask);
#else
        return baseColor;
#endif
    }

    // The normal by which a surface at position is cel shaded, not normalized: that of a face turned by its mask.
    float3 GetCelshadeNormal(const CelshadeData celshade, const float4 mask, const float3 normal, const float3 position)
    {
        return IsCelshadeFace(celshade) ? GetStudioFaceNormal(normal, position, celshade.headOrigin, mask.b) : normal;
    }

    // The luminance, after the exposure of the view, of the sunlight that the lit side of the surface of baseColor at
    // shadingData reflects, 0 in the shadow of the sun. normal is that of GetCelshadeNormal, and instanceMask that of the
    // rays leaving the surface.
    float GetExposedSunLuminance(const CelshadeData celshade, const ShadingData shadingData, const float3 baseColor, const float3 normal, const uint instanceMask)
    {
#if RTXPT_INLINE_HIT_RAYS
        if (Bridge::getSun().Enabled == 0u || g_Const.ptConsts.displayExposure <= 0.0)
            return 0.0;

        const AnalyticLightData sun = LoadSunLight();
        float3                  toSun;
        if (!tryNormalize(-sun.directionRange.xyz, toSun))
            return 0.0;

        const float  sunHeight = GetStudioCelshadeLightHeight(celshade.params, IsCelshadeFace(celshade));
        const float  share     = GetCelshadeLightShare(normal, GetStudioCelshadeLightEdge(celshade.params), GetCelshadeSunDirection(toSun, sunHeight));
        const float  fadeOut   = ComputeShadowNoLFadeout(toSun, shadingData.faceNCorrected, shadingData.shadowNoLFadeout);
        const float3 radiance  = baseColor * GetSunIrradiance(sun) * (K_1_PI * share * fadeOut);
        const float  exposed   = luminance(radiance) * g_Const.ptConsts.displayExposure * t_DisplayExposure.Load(int3(0, 0, 0));
        if (!(exposed > 0.0))
            return 0.0;

        // As the shadow ray of SampleSunNEE.
        RayDesc ray;
        ray.Origin    = MakeVisibilityOrigin(shadingData.posW, shadingData.faceNCorrected, shadingData.faceNCorrected, toSun, shadingData.posErrorScale);
        ray.Direction = toSun;
        ray.TMin      = HasCelshadeHairShadow(celshade) ? max(kVisibilityRayTMin, celshade.ownShadowDistance) : kVisibilityRayTMin;
        ray.TMax      = kVisibilityRayTMax;
        return Bridge::traceHardShadowRay(ray, instanceMask, true) ? exposed : 0.0;
#else
        return 0.0;
#endif
    }

    // The surface of baseColor at shadingData with the normal of GetCelshadeNormal. steppedHighlight tells whether it has
    // the stepped highlight, strandU is the texture coordinate across strands of hair, shadowedByHair is that of
    // IsShadowedByCelshadeHair, and instanceMask that of the rays leaving the surface.
    CelshadeSurface ShadeCelshadeSurface(const CelshadeData celshade,
                                         const float4       mask,
                                         const bool         steppedHighlight,
                                         const float3       baseColor,
                                         const float3       normal,
                                         const ShadingData  shadingData,
                                         const float        strandU,
                                         const bool         shadowedByHair,
                                         const uint         instanceMask)
    {
        const bool isFace = IsCelshadeFace(celshade);
        const bool isHair = IsCelshadeHair(celshade);

        const float3 studioNormal   = WorldToStudioDirection(normal);
        const float3 toView         = WorldToStudioDirection(shadingData.V);
        const float3 lightDirection = WorldToStudioDirection(celshade.lightDirection);
        const float3 adjustedLight  = GetStudioCelshadeLightDirection(celshade.params, lightDirection, isFace);
        const float3 bandLight      = isFace ?
            GetStudioFaceLightDirection(celshade.params, lightDirection, WorldToStudioDirection(celshade.headForward)) :
            adjustedLight;

        const float  NdotL = dot(-studioNormal, bandLight);
        float        band  = isFace ?
            GetStudioFaceBand(celshade.params, NdotL, lightDirection) :
            GetStudioCelshadeBand(celshade.params, NdotL);
        if (HasCelshadeHairShadow(celshade))
            band = GetStudioHairShadowBand(band, shadowedByHair);

        // The lit side has no use for the shadow color.
        studio_celshade_ubo_t displayParams = celshade.params;
        if (band < 1.0)
        {
            const float exposed                       = GetExposedSunLuminance(celshade, shadingData, baseColor, normal, instanceMask);
            displayParams.r_celshade_shadow_color.xyz = GetStudioDisplayShadowColor(celshade.params.r_celshade_shadow_color.xyz, exposed);
        }
        const float3 tint = GetStudioCelshadeTint(displayParams, band);

        float3 highlights = float3(0.0, 0.0, 0.0);
        if (steppedHighlight)
            highlights += GetStudioCelshadeSpecular(celshade.params, studioNormal, adjustedLight, toView);
        if (isHair)
        {
            const float3 viewForward = WorldToStudioDirection(NormalizeStudioDirection(g_Const.ptConsts.camera.DirectionW));
            highlights += GetStudioHairSpecular(celshade.params, studioNormal, bandLight, viewForward, strandU);
        }

        float3 rims = float3(0.0, 0.0, 0.0);
        if (!isFace)
        {
            const StudioRimLight rimLight = GetStudioRimLight(celshade.params, studioNormal, -toView, NdotL);
            rims                          = rimLight.lit + rimLight.dark;
        }

        const float3 albedo = max(baseColor * (tint * (1.0 + highlights * mask.r) + rims), 0.0);

        CelshadeSurface surface;
        surface.gain   = max(max(albedo.x, max(albedo.y, albedo.z)), 1.0);
        surface.albedo = albedo / surface.gain;
        surface.edge   = GetStudioCelshadeLightEdge(celshade.params);
        return surface;
    }

} // namespace PathTracer

#endif // __PATH_TRACER_CELSHADE_HLSLI__
