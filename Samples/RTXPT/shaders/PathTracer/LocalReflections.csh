// Copyright 2026 Diligent Graphics LLC
// Licensed under the Apache License, Version 2.0.
#pragma pack_matrix(row_major)

// What the smooth surfaces of a view a host rasterized reflect: one ray from the surface of a pixel in the mirrored direction,
// to the closest opaque surface, and one from there to the sun. It writes what the host needs to light that surface as its own.
// The ray has no random part, so the hits have no noise. See RTXPTReflectionAttribs in RTXPTLocalShadowPass.hpp for the inputs.

#include "PathTracer/LocalReflectionCommon.hlsli"

// How far (m) the rays look, farther than any map reaches.
static const float kReflectionMaxDistance = 10000.0;

// The shortest hit, which 0 would tell from a pixel without ray.
static const float kReflectionMinDistance = 1e-6;

VK_IMAGE_FORMAT("rgba32ui") RWTexture2D<uint4> u_ReflectionHit;

// Where a ray met a surface, with the normals turned to the side the ray came from.
struct ReflectionHit
{
    float3 position;
    float3 faceNormal;
    float3 normal;
    float  distance;
    float3 baseColor;
    float  metallic;
    float  roughness;
    float3 emission;
};

uint PackReflectionUnorm(float value, float maximum)
{
    return uint(saturate(value) * maximum + 0.5);
}

uint PackReflectionNormal(float3 normal)
{
    float2 octahedral = normal.xy / (abs(normal.x) + abs(normal.y) + abs(normal.z));
    if (normal.z < 0.0)
        octahedral = (1.0 - abs(octahedral.yx)) * float2(octahedral.x >= 0.0 ? 1.0 : -1.0, octahedral.y >= 0.0 ? 1.0 : -1.0);

    const float2 share = octahedral * 0.5 + 0.5;

    return PackReflectionUnorm(share.x, REFLECTION_HIT_NORMAL_MAX) | (PackReflectionUnorm(share.y, REFLECTION_HIT_NORMAL_MAX) << REFLECTION_HIT_NORMAL_BITS);
}

// Color and metalness, 8 bits each; the square root of the color keeps its dark values apart.
uint PackReflectionColor(float3 color, float metallic)
{
    const float3 root = sqrt(saturate(color));

    return PackReflectionUnorm(root.r, REFLECTION_HIT_UNORM8_MAX) | (PackReflectionUnorm(root.g, REFLECTION_HIT_UNORM8_MAX) << 8) |
        (PackReflectionUnorm(root.b, REFLECTION_HIT_UNORM8_MAX) << 16) | (PackReflectionUnorm(metallic, REFLECTION_HIT_UNORM8_MAX) << 24);
}

// As the texels of an R11G11B10_FLOAT image: the bits of 16-bit floats without their sign and lowest mantissa bits. Lamps in
// physical units are brighter than those hold, hence the scale.
uint PackReflectionEmission(float3 emission)
{
    // The largest value that 10 bits hold.
    const uint3 bits = f32tof16(clamp(emission * REFLECTION_HIT_EMISSION_SCALE, 0.0, 64512.0));

    return (bits.r >> 4) | ((bits.g >> 4) << 11) | ((bits.b >> 5) << 22);
}

uint4 PackReflectionHit(ReflectionHit hit, bool sunVisible)
{
    uint4 packed;
    packed.x = asuint(max(hit.distance, kReflectionMinDistance)) | (sunVisible ? 0u : REFLECTION_HIT_SUN_HIDDEN);
    packed.y = PackReflectionNormal(hit.normal) | (PackReflectionUnorm(hit.roughness, REFLECTION_HIT_UNORM8_MAX) << REFLECTION_HIT_ROUGHNESS_SHIFT);
    packed.z = PackReflectionColor(hit.baseColor, hit.metallic);
    packed.w = PackReflectionEmission(hit.emission);

    return packed;
}

// The closest surface of instanceMask on ray, by acceptReflectedSurface, whose texels a pixel covers viewDepth away and the length of the
// ray on. False without one.
bool TraceReflectionRay(RayDesc ray, uint instanceMask, float viewDepth, out ReflectionHit hit)
{
    hit = (ReflectionHit)0;

    RayQuery<RAY_FLAG_NONE> rayQuery;
    rayQuery.TraceRayInline(t_SceneBVH, RAY_FLAG_NONE, instanceMask, ray);
    while (rayQuery.Proceed())
    {
        if (rayQuery.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
            Bridge::acceptReflectedSurface(rayQuery.CandidateInstanceID() + rayQuery.CandidateGeometryIndex(), rayQuery.CandidatePrimitiveIndex(),
                                           rayQuery.CandidateTriangleBarycentrics(), rayQuery.CandidateObjectRayDirection()))
            rayQuery.CommitNonOpaqueTriangleHit();
    }
    if (rayQuery.CommittedStatus() == COMMITTED_NOTHING)
        return false;

    const SubInstanceData subInstance   = t_SubInstanceData[rayQuery.CommittedInstanceID() + rayQuery.CommittedGeometryIndex()];
    const MaterialPTData  material      = Bridge::getMaterial(subInstance.MaterialID);
    const float2          barycentrics  = rayQuery.CommittedTriangleBarycentrics();
    const float3          weights       = float3(1.0 - barycentrics.x - barycentrics.y, barycentrics);
    const float3x4        objectToWorld = rayQuery.CommittedObjectToWorld3x4();
    const float3x3        worldToObject = (float3x3)rayQuery.CommittedWorldToObject3x4();

    GeometryVertexData v0, v1, v2;
    Bridge::getTriangleVertices(subInstance, rayQuery.CommittedPrimitiveIndex(), v0, v1, v2);

    const float3 edge1 = mul((float3x3)objectToWorld, v1.position - v0.position);
    const float3 edge2 = mul((float3x3)objectToWorld, v2.position - v0.position);

    // The inverse transpose keeps normals perpendicular to the surface. A ray meets no triangle without an area.
    const float3 face       = normalize(cross(edge1, edge2));
    const float3 vertex     = mul(v0.normal * weights.x + v1.normal * weights.y + v2.normal * weights.z, worldToObject);
    const float3 faceNormal = dot(face, ray.Direction) > 0.0 ? -face : face;
    const float  length2    = dot(vertex, vertex);
    const float3 normal     = length2 > 1e-12 ? vertex * rsqrt(length2) : faceNormal;

    // The pixel of a mirror that is flat widens as if the ray went straight on.
    const float2             uv        = Bridge::interpolateTexCoord(v0, v1, v2, barycentrics);
    const float              coneWidth = length(g_LocalShadow.rayPerPixelX.xyz) * (viewDepth + rayQuery.CommittedRayT());
    MaterialTextureFootprint footprint = ComputeMaterialFootprint(coneWidth, ray.Direction, edge1, edge2, v1.texCoord0 - v0.texCoord0, v2.texCoord0 - v0.texCoord0);

    const float2 metallicRoughness = Bridge::getMetallicRoughness(material, uv, footprint);

    hit.position   = mul(objectToWorld, float4(v0.position * weights.x + v1.position * weights.y + v2.position * weights.z, 1.0));
    hit.faceNormal = faceNormal;
    hit.normal     = dot(normal, faceNormal) < 0.0 ? -normal : normal;
    hit.distance   = rayQuery.CommittedRayT();
    hit.baseColor  = Bridge::getBaseColor(material, uv, footprint).rgb;
    hit.metallic   = metallicRoughness.x;
    hit.roughness  = metallicRoughness.y;
    hit.emission   = Bridge::getEmission(material, uv, footprint);

    return true;
}

// Whether the sun, if there is one, shines on the surface of hit, which is viewDepth from the camera along the rays.
bool IsReflectionHitSunlit(ReflectionHit hit, float viewDepth)
{
    const float3 toSun = g_LocalShadow.toSun.xyz;
    if (dot(hit.normal, toSun) <= 0.0 || dot(hit.faceNormal, toSun) <= 0.0)
        return false;

    RayDesc ray;
    ray.Origin    = hit.position + hit.faceNormal * GetLocalShadowNormalOffset(viewDepth);
    ray.Direction = toSun;
    ray.TMin      = 0.0;
    ray.TMax      = kReflectionMaxDistance;

    return Bridge::traceHardShadowRay(ray, g_LocalShadow.instanceMask, false);
}

[numthreads(LOCAL_SHADOW_THREADS_PER_DIM, LOCAL_SHADOW_THREADS_PER_DIM, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    const uint2 pixel = dispatchThreadID.xy;
    if (any(pixel >= g_LocalShadow.size))
        return;

    const float  depth   = t_LocalShadowDepth[pixel];
    const float4 surface = t_ReflectionSurface[pixel];
    const bool   traced  = depth > 0.0 && surface.w >= 0.0 && surface.w <= g_LocalShadow.reflectionMaxRoughness;
    uint4        packed  = REFLECTION_HIT_NONE;

    if (traced)
    {
        RayDesc ray = MakeReflectionRay(pixel, depth);
        ray.TMax    = kReflectionMaxDistance;

        ReflectionHit hit;
        if (TraceReflectionRay(ray, GetLocalShadowInstanceMask(pixel), depth, hit))
            packed = PackReflectionHit(hit, IsReflectionHitSunlit(hit, depth + hit.distance));
        else
            packed = REFLECTION_HIT_MISS;
    }

    u_ReflectionHit[pixel] = packed;
}
