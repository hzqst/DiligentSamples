// Copyright 2026 Diligent Graphics LLC
// Licensed under the Apache License, Version 2.0.
#pragma pack_matrix(row_major)

// The ambient occlusion of the surfaces of a view a host rasterized: one ray from the surface of a pixel, cosine-weighted
// around its normal, to the closest surface within a radius. The distance to it, as a share of the radius, is what the
// denoisers of NRD take (REBLUR_DIFFUSE_OCCLUSION) and the occlusion of the pixel once it has no noise. See
// RTXPTAmbientOcclusionAttribs in RTXPTLocalShadowPass.hpp for the inputs.

#include "PathTracer/LocalShadowCommon.hlsli"

// Of a ray that meets nothing, and of a pixel without surface.
#define AMBIENT_OCCLUSION_NONE 1.0

// The flag in w of the normal of a surface that takes no rays. Keep in sync with
// RTXPTAmbientOcclusionAttribs::UntracedSurfaceFlag.
#define AMBIENT_OCCLUSION_UNTRACED_SURFACE 2u

// NRD takes 0 for a pixel without data.
static const float kAmbientOcclusionMinDistance = 1e-6;

// The R2 sequence: successive frames spread the rays of a pixel evenly.
static const uint2 kAmbientOcclusionSequence = uint2(3242174889u, 2447445414u);

// A normal of the geometry this far (as a cosine) from the shading normal belongs to an edge the depth cannot resolve.
static const float kAmbientOcclusionMinNormalCosine = 0.3;

static const float kAmbientOcclusionTwoPi = 6.28318531;

VK_IMAGE_FORMAT("r32f") RWTexture2D<float> u_AmbientOcclusionDistance;

// The step along an axis of the view on the surface at position: to the neighbor whose depth is closer to depth. Zero without one.
float3 GetAmbientOcclusionStep(uint2 pixel, int2 axis, float3 position, float depth)
{
    const int2  before      = int2(pixel) - axis;
    const int2  after       = int2(pixel) + axis;
    const float beforeDepth = all(before >= 0) ? t_LocalShadowDepth[uint2(before)] : 0.0;
    const float afterDepth  = all(after < int2(g_LocalShadow.size)) ? t_LocalShadowDepth[uint2(after)] : 0.0;
    const bool  hasBefore   = beforeDepth > 0.0;
    const bool  hasAfter    = afterDepth > 0.0;

    if (!hasBefore && !hasAfter)
        return float3(0.0, 0.0, 0.0);

    const bool useAfter = hasAfter && (!hasBefore || abs(afterDepth - depth) < abs(beforeDepth - depth));

    if (useAfter)
        return GetLocalShadowPosition(uint2(after), afterDepth) - position;
    return position - GetLocalShadowPosition(uint2(before), beforeDepth);
}

// The normal of the triangle the pixel shows, facing the side of normal, which vertices may have turned away from it: rays
// around the latter would meet the triangle itself. It is normal where the depth cannot tell.
float3 GetAmbientOcclusionGeometryNormal(uint2 pixel, float3 position, float depth, float3 normal)
{
    const float3 across       = cross(GetAmbientOcclusionStep(pixel, int2(1, 0), position, depth), GetAmbientOcclusionStep(pixel, int2(0, 1), position, depth));
    const float  squaredArea  = dot(across, across);
    if (!(squaredArea > 0.0))
        return normal;

    const float3 geometry = across / sqrt(squaredArea);
    const float  cosine   = dot(geometry, normal);

    if (abs(cosine) < kAmbientOcclusionMinNormalCosine)
        return normal;
    return cosine < 0.0 ? -geometry : geometry;
}

// Two random numbers in [0, 1) for the pixel, other ones in every frame.
float2 GetAmbientOcclusionRandom(uint2 pixel)
{
    const uint  seed   = Hash32Combine(Hash32(pixel.x), pixel.y);
    const uint2 offset = uint2(seed, Hash32(seed));

    return float2((offset + g_LocalShadow.occlusionFrame * kAmbientOcclusionSequence) >> 8) / 16777216.0;
}

// A direction around normal, as likely as its cosine.
float3 SampleAmbientOcclusionDirection(float3 normal, float2 random)
{
    const float  height = 1.0 - 2.0 * random.x;
    const float  radius = sqrt(saturate(1.0 - height * height));
    const float  angle  = kAmbientOcclusionTwoPi * random.y;
    const float3 sphere = float3(radius * cos(angle), radius * sin(angle), height);
    const float3 sum    = normal + sphere;
    const float  length2 = dot(sum, sum);

    // The point of the sphere opposite to the normal leaves no direction.
    return length2 > 1e-8 ? sum / sqrt(length2) : normal;
}

[numthreads(LOCAL_SHADOW_THREADS_PER_DIM, LOCAL_SHADOW_THREADS_PER_DIM, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    const uint2 pixel = dispatchThreadID.xy;
    if (any(pixel >= g_LocalShadow.size))
        return;

    const float  depth         = t_LocalShadowDepth[pixel];
    const float4 surfaceNormal = t_LocalShadowNormal[pixel];
    const bool   traced        = depth > 0.0 && (uint(surfaceNormal.w) & AMBIENT_OCCLUSION_UNTRACED_SURFACE) == 0u;
    float        distance      = AMBIENT_OCCLUSION_NONE;

    if (traced)
    {
        const float3 normal    = normalize(surfaceNormal.xyz);
        const float3 position  = GetLocalShadowPosition(pixel, depth);
        const float3 geometry  = GetAmbientOcclusionGeometryNormal(pixel, position, depth, normal);
        float3       direction = SampleAmbientOcclusionDirection(normal, GetAmbientOcclusionRandom(pixel));

        // The rays that would enter the triangle leave it instead, mirrored.
        const float below = min(dot(direction, geometry), 0.0);
        direction -= 2.0 * below * geometry;

        RayDesc ray;
        ray.Origin    = position + geometry * GetLocalShadowNormalOffset(depth);
        ray.Direction = direction;
        ray.TMin      = 0.0;
        ray.TMax      = g_LocalShadow.occlusionRadius;

        // Without what the view hides from its camera only: the surfaces under the feet of a first person body show.
        distance = max(Bridge::traceHardShadowRayDistance(ray, g_LocalShadow.firstPersonInstanceMask) / g_LocalShadow.occlusionRadius, kAmbientOcclusionMinDistance);
    }

    u_AmbientOcclusionDistance[pixel] = distance;
}
