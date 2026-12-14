#ifndef __MATERIAL_TEXTURE_FOOTPRINT_HLSLI__
#define __MATERIAL_TEXTURE_FOOTPRINT_HLSLI__

#include "Config.h"
#include "PathTracerShared.h"

// Two displacements in TEXCOORD_0. Zero gradients request level zero for paths without a cone.
struct MaterialTextureFootprint
{
    float2 dx;
    float2 dy;
};

float2 TransformMaterialGradient(MaterialUVTransform transform, float2 gradient)
{
    return float2(dot(transform.U.xy, gradient), dot(transform.V.xy, gradient));
}

// Project one pixel onto the deformed triangle and convert its two axes to UV displacements.
// The world edge dual basis gives the barycentric differences without subtracting large world
// positions or inverting the UV mapping. A collapsed UV axis can still filter along the other.
MaterialTextureFootprint ComputeMaterialFootprint(float coneWidth, float3 rayDir,
                                                 float3 e1, float3 e2, float2 uv1, float2 uv2)
{
    MaterialTextureFootprint result = (MaterialTextureFootprint)0;
#if RTXPT_ENABLE_RAY_CONE_TEXTURE_LOD
    const float minSinAngleSq = 1e-12;
    const float minIncidentCosine = 1e-4;
    const float3 g = cross(e1, e2);
    const float areaSq = dot(g, g);
    const float edgeProduct = dot(e1, e1) * dot(e2, e2);
    if (!(coneWidth > 0.0 && areaSq > minSinAngleSq * edgeProduct) || !isfinite(areaSq))
        return result;

    const float3 n = g * rsqrt(areaSq);
    const float3 side = cross(n, rayDir);
    const float3 tangent = dot(side, side) > minSinAngleSq ? normalize(side) : normalize(e1);
    const float3 dx = tangent * coneWidth;
    const float3 dy = cross(tangent, n) * (coneWidth / max(abs(dot(n, rayDir)), minIncidentCosine));

    const float3 b1 = cross(e2, g) / areaSq;
    const float3 b2 = cross(g, e1) / areaSq;
    result.dx = uv1 * dot(b1, dx) + uv2 * dot(b2, dx);
    result.dy = uv1 * dot(b1, dy) + uv2 * dot(b2, dy);
#endif
    return result;
}

#endif // __MATERIAL_TEXTURE_FOOTPRINT_HLSLI__
