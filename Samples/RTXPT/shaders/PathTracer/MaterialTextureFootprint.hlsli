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

MaterialTextureFootprint MakeLevelZeroFootprint()
{
    return (MaterialTextureFootprint)0;
}

// Scales both axes by 2^lodBias, which moves the selected level by lodBias. A negative bias selects sharper
// levels, as the host requests when an upscaler reconstructs more pixels than are traced. Zero stays level zero.
MaterialTextureFootprint ApplyTextureLODBias(MaterialTextureFootprint footprint, float lodBias)
{
    const float gradientScale = exp2(lodBias);
    footprint.dx *= gradientScale;
    footprint.dy *= gradientScale;
    return footprint;
}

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
    MaterialTextureFootprint result = MakeLevelZeroFootprint();
#if RTXPT_ENABLE_RAY_CONE_TEXTURE_LOD
    const float minSinAngleSq = 1e-12;
    // Keep in sync with GrazingStretch in tests/MaterialColorSpaceTest.hpp.
    const float minIncidentCosine = 1e-4;
    const float3 scaledNormal = cross(e1, e2);
    const float areaSq = dot(scaledNormal, scaledNormal);
    const float edgeProduct = dot(e1, e1) * dot(e2, e2);
    // Comparisons with NaN are false, so a NaN width or area also falls back to level zero.
    const bool validFootprint = coneWidth > 0.0 && areaSq > minSinAngleSq * edgeProduct && isfinite(areaSq);
    if (!validFootprint)
        return result;

    const float3 normal = scaledNormal * rsqrt(areaSq);
    const float3 side = cross(normal, rayDir);
    const float3 tangent = dot(side, side) > minSinAngleSq ? normalize(side) : normalize(e1);
    const float3 dx = tangent * coneWidth;
    const float3 dy = cross(tangent, normal) * (coneWidth / max(abs(dot(normal, rayDir)), minIncidentCosine));

    const float3 dualEdge1 = cross(e2, scaledNormal) / areaSq;
    const float3 dualEdge2 = cross(scaledNormal, e1) / areaSq;
    result.dx = uv1 * dot(dualEdge1, dx) + uv2 * dot(dualEdge2, dx);
    result.dy = uv1 * dot(dualEdge1, dy) + uv2 * dot(dualEdge2, dy);
#endif
    return result;
}

#endif // __MATERIAL_TEXTURE_FOOTPRINT_HLSLI__
