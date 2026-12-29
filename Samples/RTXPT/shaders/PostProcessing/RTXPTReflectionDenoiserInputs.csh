// Copyright 2026 Diligent Graphics LLC
// Licensed under the Apache License, Version 2.0.
#pragma pack_matrix(row_major)

// What the mirrored rays of a view a host rasterized met, and the light there, as NRD takes them to denoise it: as if the camera saw it
// through the mirror, behind which it lies as far as the ray went (Primary Surface Replacement in the README of NRD). See
// RTXPTReflectionDenoiserAttribs in RTXPTReflectionDenoiser.hpp for the inputs.

#define NRD_HEADER_ONLY
#include "NRD.hlsli"
#include "PathTracer/LocalReflectionHit.hlsli"

// Keep in sync with RTXPTNrdComputePass::kGroupSize.
#define REFLECTION_INPUT_GROUP_SIZE 8

// Beyond the range of the denoiser, for a pixel whose ray met no surface.
static const float kNoSurfaceDepth = 3.402823466e+38;

// The distance of all light (m). NRD blurs light of like distances together: with that of the light a ray was drawn for, those that
// arrive and those that do not would stay apart where one is farther, and the result too dark.
static const float kLightDistance = 1.0;

// Keep in sync with the defaults of nrd::ReblurHitDistanceParameters.
static const float3 kHitDistanceParameters = float3(3.0, 0.1, 20.0);

// Keep in sync with RTXPTPixelRays in RTXPTLocalShadowPass.hpp.
struct PixelRays
{
    float4 origin;
    float4 base;
    float4 perPixelX;
    float4 perPixelY;
};
ConstantBuffer<PixelRays> g_PixelRays;

Texture2D<float>  t_Depth;
Texture2D<float4> t_Reflector;
Texture2D<uint4>  t_Hits;
Texture2D<float4> t_Light;

VK_IMAGE_FORMAT("r32f")    RWTexture2D<float>  u_ViewZ;
VK_IMAGE_FORMAT("rgb10a2") RWTexture2D<float4> u_NormalRoughness;
VK_IMAGE_FORMAT("rgba16f") RWTexture2D<float4> u_PackedLight;

[numthreads(REFLECTION_INPUT_GROUP_SIZE, REFLECTION_INPUT_GROUP_SIZE, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    const uint2 pixel = dispatchThreadID.xy;

    uint2 size;
    u_ViewZ.GetDimensions(size.x, size.y);
    if (any(pixel >= size))
        return;

    const uint4 hit    = t_Hits[pixel];
    const bool  isHit  = hit.x != REFLECTION_HIT_NONE.x && hit.x != REFLECTION_HIT_MISS.x;
    float       viewZ  = kNoSurfaceDepth;
    float3      normal = float3(0.0, 0.0, 1.0);

    if (isHit)
    {
        // A view depth of 1 is this far along the ray of the pixel.
        const float2 center    = float2(pixel) + 0.5;
        const float  depthUnit = length(g_PixelRays.base.xyz + g_PixelRays.perPixelX.xyz * center.x + g_PixelRays.perPixelY.xyz * center.y);

        viewZ  = t_Depth[pixel] + asfloat(hit.x & ~REFLECTION_HIT_SUN_HIDDEN) / depthUnit;
        normal = reflect(UnpackReflectionNormal(hit.y), normalize(t_Reflector[pixel].xyz));
    }

    u_ViewZ[pixel]           = viewZ;
    u_NormalRoughness[pixel] = NRD_FrontEnd_PackNormalAndRoughness(normal, 1.0, 0.0);

    const float distance = REBLUR_FrontEnd_GetNormHitDist(kLightDistance, viewZ, kHitDistanceParameters, 1.0);
    u_PackedLight[pixel] = REBLUR_FrontEnd_PackRadianceAndNormHitDist(t_Light[pixel].rgb, distance, true);
}
