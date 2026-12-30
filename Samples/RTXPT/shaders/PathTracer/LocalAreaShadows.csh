// Copyright 2026 Diligent Graphics LLC
// Licensed under the Apache License, Version 2.0.
#pragma pack_matrix(row_major)

// The soft shadows of a host's area lights on the surfaces of a view it rasterized: one ray from the surface of a pixel to
// each point on the lights the host drew at random for it, the light of those points that arrives, and all of it. The host
// divides the two, over as many frames and pixels as it likes. See RTXPTAreaShadowSamples in RTXPTLocalShadowPass.hpp.

#include "PathTracer/LocalShadowCommon.hlsli"

// The layout of a sample. Keep in sync with RTXPTAreaShadowSamples in RTXPTLocalShadowPass.hpp.
#define AREA_SHADOW_SAMPLES_PER_PIXEL 4
#define AREA_SHADOW_SAMPLES_PER_TEXEL 2
#define AREA_SHADOW_HALF_BITS         16
#define AREA_SHADOW_HALF_MASK         0xFFFFu
#define AREA_SHADOW_UNORM_MAX         65535.0
#define AREA_SHADOW_COLOR_BITS        4
#define AREA_SHADOW_COLOR_MAX         15u
#define AREA_SHADOW_EXPONENT_BIAS     11

// The slices of the light that arrives and of all light.
#define AREA_SHADOW_LIT_SLICE   0
#define AREA_SHADOW_TOTAL_SLICE 1

// A ray stops this far (m) from its point, before the emissive surface the point is on.
static const float kAreaShadowEndOffset = 0.01;

Texture2DArray<uint4> t_AreaShadowSamples;

VK_IMAGE_FORMAT("rgba16f") RWTexture2DArray<float4> u_AreaShadowLight;

// The unit vector of an octahedral encoding, two 16-bit unorms.
float3 UnpackAreaShadowDirection(uint packed)
{
    const float2 octahedral = float2(packed & AREA_SHADOW_HALF_MASK, packed >> AREA_SHADOW_HALF_BITS) / AREA_SHADOW_UNORM_MAX * 2.0 - 1.0;

    float3      direction = float3(octahedral, 1.0 - abs(octahedral.x) - abs(octahedral.y));
    const float fold      = saturate(-direction.z);

    direction.x += direction.x >= 0.0 ? -fold : fold;
    direction.y += direction.y >= 0.0 ? -fold : fold;
    return normalize(direction);
}

// The squares of three unorms from the low bits on, times 2 to the power of the bits above them.
float3 UnpackAreaShadowWeight(uint packed)
{
    const uint3  bits = (packed >> (uint3(0u, 1u, 2u) * AREA_SHADOW_COLOR_BITS)) & AREA_SHADOW_COLOR_MAX;
    const float3 root = float3(bits) / float(AREA_SHADOW_COLOR_MAX);

    return root * root * exp2(float(packed >> (3u * AREA_SHADOW_COLOR_BITS)) - float(AREA_SHADOW_EXPONENT_BIAS));
}

[numthreads(LOCAL_SHADOW_THREADS_PER_DIM, LOCAL_SHADOW_THREADS_PER_DIM, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    const uint2 pixel = dispatchThreadID.xy;
    if (any(pixel >= g_LocalShadow.size))
        return;

    const float depth = t_LocalShadowDepth[pixel];
    float3      total = float3(0.0, 0.0, 0.0);
    float3      lit   = float3(0.0, 0.0, 0.0);

    if (depth > 0.0)
    {
        const float3 position = GetLocalShadowPosition(pixel, depth);
        const float3 origin   = GetLocalShadowRayOrigin(pixel, position, depth);
        const uint   mask     = GetLocalShadowInstanceMask(pixel);

        for (uint i = 0; i < AREA_SHADOW_SAMPLES_PER_PIXEL; ++i)
        {
            const uint4  texel  = t_AreaShadowSamples[uint3(pixel, i / AREA_SHADOW_SAMPLES_PER_TEXEL)];
            const uint2  packed = i % AREA_SHADOW_SAMPLES_PER_TEXEL == 0u ? texel.xy : texel.zw;
            const float3 weight = UnpackAreaShadowWeight(packed.y >> AREA_SHADOW_HALF_BITS);
            if (all(weight == 0.0))
                continue;

            const float3 target = position + UnpackAreaShadowDirection(packed.x) * f16tof32(packed.y & AREA_SHADOW_HALF_MASK);

            total += weight;
            if (IsLocalShadowTargetVisible(origin, target, kAreaShadowEndOffset, mask))
                lit += weight;
        }
    }

    u_AreaShadowLight[uint3(pixel, AREA_SHADOW_LIT_SLICE)]   = float4(lit, 0.0);
    u_AreaShadowLight[uint3(pixel, AREA_SHADOW_TOTAL_SLICE)] = float4(total, 0.0);
}
