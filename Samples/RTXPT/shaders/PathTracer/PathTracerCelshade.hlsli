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
// that BSDF rays cannot hit without a gradient (EvalLightBSDFValueComponents).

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

    // The normal by which a surface at position is cel shaded, not normalized: that of a face turned by its mask.
    float3 GetCelshadeNormal(const CelshadeData celshade, const float4 mask, const float3 normal, const float3 position)
    {
        return IsCelshadeFace(celshade) ? GetStudioFaceNormal(normal, position, celshade.headOrigin, mask.b) : normal;
    }

    // The surface of baseColor with the normal of GetCelshadeNormal, seen from the unit direction view. steppedHighlight
    // tells whether it has the stepped highlight, and strandU is the texture coordinate across strands of hair.
    CelshadeSurface ShadeCelshadeSurface(const CelshadeData celshade,
                                         const float4       mask,
                                         const bool         steppedHighlight,
                                         const float3       baseColor,
                                         const float3       normal,
                                         const float3       view,
                                         const float        strandU)
    {
        const bool isFace = IsCelshadeFace(celshade);
        const bool isHair = IsCelshadeHair(celshade);

        const float3 studioNormal   = WorldToStudioDirection(normal);
        const float3 toView         = WorldToStudioDirection(view);
        const float3 lightDirection = WorldToStudioDirection(celshade.lightDirection);
        const float3 adjustedLight  = GetStudioCelshadeLightDirection(celshade.params, lightDirection, isFace);
        const float3 bandLight      = isFace ?
            GetStudioFaceLightDirection(celshade.params, lightDirection, WorldToStudioDirection(celshade.headForward)) :
            adjustedLight;

        const float  NdotL = dot(-studioNormal, bandLight);
        const float3 tint  = GetStudioCelshadeTint(celshade.params, GetStudioCelshadeBand(celshade.params, NdotL));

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
