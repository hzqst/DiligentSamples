// Copyright 2026 Diligent Graphics LLC
// Licensed under the Apache License, Version 2.0.
#ifndef __LOCAL_REFLECTION_HIT_HLSLI__
#define __LOCAL_REFLECTION_HIT_HLSLI__

#ifndef VK_IMAGE_FORMAT
#    define VK_IMAGE_FORMAT(format)
#endif

// The packing of a hit. Keep in sync with RTXPTReflectionHit in RTXPTLocalShadowPass.hpp.
#define REFLECTION_HIT_NONE           uint4(0u, 0u, 0u, 0u)
#define REFLECTION_HIT_MISS           uint4(0x7F800000u, 0u, 0u, 0u)
#define REFLECTION_HIT_SUN_HIDDEN     0x80000000u
#define REFLECTION_HIT_NORMAL_BITS    12
#define REFLECTION_HIT_NORMAL_MASK    0xFFFu
#define REFLECTION_HIT_NORMAL_MAX     4095.0
#define REFLECTION_HIT_ROUGHNESS_SHIFT 24
#define REFLECTION_HIT_UNORM8_MAX     255.0
#define REFLECTION_HIT_EMISSION_SCALE (1.0 / 64.0)

float3 UnpackReflectionNormal(uint packed)
{
    const uint2  bits       = uint2(packed, packed >> REFLECTION_HIT_NORMAL_BITS) & REFLECTION_HIT_NORMAL_MASK;
    const float2 octahedral = float2(bits) / REFLECTION_HIT_NORMAL_MAX * 2.0 - 1.0;

    float3      normal = float3(octahedral, 1.0 - abs(octahedral.x) - abs(octahedral.y));
    const float fold   = saturate(-normal.z);

    normal.x += normal.x >= 0.0 ? -fold : fold;
    normal.y += normal.y >= 0.0 ? -fold : fold;
    return normalize(normal);
}

#endif // __LOCAL_REFLECTION_HIT_HLSLI__
