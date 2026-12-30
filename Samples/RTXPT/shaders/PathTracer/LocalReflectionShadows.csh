// Copyright 2026 Diligent Graphics LLC
// Licensed under the Apache License, Version 2.0.
#pragma pack_matrix(row_major)

// The shadows on what the smooth surfaces of a view reflect: one ray from where the mirrored ray of a pixel ended to the point on
// a light that the host drew at random for it. It writes the light of the point if it arrives. See RTXPTReflectionShadowAttribs in
// RTXPTLocalShadowPass.hpp for the inputs.

#include "PathTracer/LocalReflectionCommon.hlsli"

#define REFLECTION_SHADOW_UNORM_MASK 0xFFFFu
#define REFLECTION_SHADOW_UNORM_BITS 16
#define REFLECTION_SHADOW_UNORM_MAX  65535.0

// A ray stops this far (m) from its point, before the emissive surface or the lamp the point is on.
static const float kReflectionShadowEndOffset = 0.01;

Texture2D<uint4>  t_ReflectionHits;
Texture2D<uint2>  t_ReflectionLightRays;
Texture2D<float4> t_ReflectionLight;

VK_IMAGE_FORMAT("rgba16f") RWTexture2D<float4> u_ReflectionLitLight;

// The unit vector of an octahedral encoding, two 16-bit unorms.
float3 UnpackReflectionLightDirection(uint packed)
{
    const float2 octahedral = float2(packed & REFLECTION_SHADOW_UNORM_MASK, packed >> REFLECTION_SHADOW_UNORM_BITS) / REFLECTION_SHADOW_UNORM_MAX * 2.0 - 1.0;

    float3      direction = float3(octahedral, 1.0 - abs(octahedral.x) - abs(octahedral.y));
    const float fold      = saturate(-direction.z);

    direction.x += direction.x >= 0.0 ? -fold : fold;
    direction.y += direction.y >= 0.0 ? -fold : fold;
    return normalize(direction);
}

[numthreads(LOCAL_SHADOW_THREADS_PER_DIM, LOCAL_SHADOW_THREADS_PER_DIM, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    const uint2 pixel = dispatchThreadID.xy;
    if (any(pixel >= g_LocalShadow.size))
        return;

    const uint2 lightRay      = t_ReflectionLightRays[pixel];
    const float lightDistance = asfloat(lightRay.y);
    float4      lit           = float4(0.0, 0.0, 0.0, 0.0);

    // The host draws no light for a pixel whose ray met nothing.
    if (lightDistance > 0.0)
    {
        const uint4   hit         = t_ReflectionHits[pixel];
        const float   depth       = t_LocalShadowDepth[pixel];
        const float   hitDistance = asfloat(hit.x & ~REFLECTION_HIT_SUN_HIDDEN);
        const RayDesc mirrored    = MakeReflectionRay(pixel, depth);
        const float3  position    = mirrored.Origin + mirrored.Direction * hitDistance;
        const float3  origin      = position + UnpackReflectionNormal(hit.y) * GetLocalShadowNormalOffset(depth + hitDistance);
        const float3  target      = position + UnpackReflectionLightDirection(lightRay.x) * lightDistance;

        lit.a = lightDistance;
        if (IsLocalShadowTargetVisible(origin, target, kReflectionShadowEndOffset, g_LocalShadow.instanceMask))
            lit.rgb = t_ReflectionLight[pixel].rgb;
    }

    u_ReflectionLitLight[pixel] = lit;
}
