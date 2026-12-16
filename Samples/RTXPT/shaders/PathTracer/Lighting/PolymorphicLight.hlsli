#ifndef __POLYMORPHIC_LIGHT_HLSLI__
#define __POLYMORPHIC_LIGHT_HLSLI__

#include "../PathTracerShared.h"

static const float kLightTwoPi        = 6.28318530717958647692;
static const float kAnalyticLightTMin = 1.0e-4;

// Area-measure -> solid-angle-measure pdf conversion (RTXPT-fork Utils/Geometry.hlsli:79).
float pdfAtoW(float pdfA, float distance, float cosTheta)
{
    return pdfA * (distance * distance) / max(cosTheta, 2e-9);
}

// Uniformly sampled barycentric coordinates inside a triangle (RTXPT-fork Utils/Geometry.hlsli:33).
float3 SampleTriangleUniform(float2 rnd)
{
    const float sqrtx = sqrt(rnd.x);
    return float3(1.0 - sqrtx, sqrtx * (1.0 - rnd.y), sqrtx * rnd.y);
}

struct LightSample
{
    float3 dir;
    float  distance;
    float3 radiance;
    float  solidAnglePdf;
    bool   valid;
};

LightSample LightSample_make_empty()
{
    LightSample ls;
    ls.dir      = float3(0.0, 1.0, 0.0);
    ls.distance = 0.0;
    ls.radiance = float3(0.0, 0.0, 0.0);
    ls.solidAnglePdf = 0.0;
    ls.valid    = false;
    return ls;
}

bool tryNormalize(float3 v, out float3 dir)
{
    const float lenSq = dot(v, v);
    if (lenSq <= 1e-12)
    {
        dir = float3(0.0, 0.0, 0.0);
        return false;
    }

    dir = v * rsqrt(lenSq);
    return true;
}

void MakeLightBasis(float3 normal, out float3 tangent, out float3 bitangent)
{
    const float3 up = abs(normal.z) < 0.999 ? float3(0.0, 0.0, 1.0) : float3(0.0, 1.0, 0.0);
    tangent          = normalize(cross(up, normal));
    bitangent        = cross(normal, tangent);
}

// Uniformly samples the cone around axis whose 1 - cos(half angle) is oneMinusCosThetaMax. Taking 1 - cos rather than
// cos keeps the pdf and the directions of a small cone, where cos rounds to 1.
float3 SampleConeUniformOneMinusCos(float2 random, float3 axis, float oneMinusCosThetaMax, out float pdf)
{
    const float phi              = kLightTwoPi * random.x;
    const float oneMinusCosTheta = random.y * oneMinusCosThetaMax;
    const float cosTheta         = 1.0 - oneMinusCosTheta;
    const float sinTheta         = sqrt(max(0.0, oneMinusCosTheta * (2.0 - oneMinusCosTheta)));

    float sinPhi;
    float cosPhi;
    sincos(phi, sinPhi, cosPhi);

    float3 tangent;
    float3 bitangent;
    MakeLightBasis(axis, tangent, bitangent);

    pdf = min(kMaxSolidAnglePdf, 1.0 / (kLightTwoPi * oneMinusCosThetaMax));
    return normalize(tangent * (cosPhi * sinTheta) + bitangent * (sinPhi * sinTheta) + axis * cosTheta);
}

float3 SampleConeUniform(float2 random, float3 axis, float cosThetaMax, out float pdf)
{
    return SampleConeUniformOneMinusCos(random, axis, max(1.0 - cosThetaMax, 1.0e-8), pdf);
}

// 1 - cos(radius) of a directional light's disk, the cone of its packed solid angle. Sampling, BSDF rays and the sun
// shadow denoiser all take the disk from here, so that they agree with the illuminance radiance * solid angle:
// cos(radius) = 1 - solidAngle / (2 * PI) rounds to 1 for a small disk. RTXPTLightPacking.hpp keeps the packed solid
// angle of an authored light positive; a light without one has no disk and gives no light.
float GetDirectionalLightOneMinusCosRadius(AnalyticLightData light)
{
    return clamp(light.shaping.w / kLightTwoPi, 0.0, 2.0);
}

// Whether a direction lies in a directional light's disk around its axis. 1 - cos of the angle between two unit vectors is
// |direction - axis|^2 / 2, which does not cancel inside a small disk.
bool IsInDirectionalLightDisk(AnalyticLightData light, float3 axis, float3 direction)
{
    const float3 offset = direction - axis;
    return 0.5 * dot(offset, offset) <= GetDirectionalLightOneMinusCosRadius(light);
}

// The share of a spot light's intensity in a direction at cosTheta to its axis: smoothstep from the cosine of its outer
// cone over cosSoftness, how much greater the cosine of its inner cone is, or a hard edge at its outer cone where
// cosSoftness is 0.
float EvalSpotConeFalloff(float cosOuterCone, float cosSoftness, float cosTheta)
{
    return cosSoftness > 0.0 ? smoothstep(cosOuterCone, cosOuterCone + cosSoftness, cosTheta) : (cosTheta >= cosOuterCone ? 1.0 : 0.0);
}

float EvalSpotFalloff(AnalyticLightData light, float3 dirToLight)
{
    if (light.shaping.x < -0.5)
        return 1.0;

    float3 lightDir;
    if (!tryNormalize(light.directionRange.xyz, lightDir))
        return 0.0;

    return EvalSpotConeFalloff(light.shaping.x, light.shaping.y, dot(lightDir, -dirToLight));
}

LightSample SampleSphereLight(AnalyticLightData light, float2 random, float3 surfacePos)
{
    const float3 radiance  = max(light.colorType.rgb, float3(0.0, 0.0, 0.0));
    const float  maxEnergy = max(radiance.x, max(radiance.y, radiance.z));
    if (maxEnergy <= 0.0)
        return LightSample_make_empty();

    const float3 center   = light.positionRadius.xyz;
    const float  radius   = max(light.positionRadius.w, kAnalyticLightTMin);
    const float3 toCenter = center - surfacePos;
    const float  distSq   = dot(toCenter, toCenter);
    const float  radiusSq = radius * radius;
    if (distSq <= radiusSq)
        return LightSample_make_empty();

    const float distanceToCenter = sqrt(distSq);
    const float range            = light.directionRange.w;
    if (range > 0.0 && distanceToCenter > range)
        return LightSample_make_empty();

    const float3 axis        = toCenter / distanceToCenter;
    const float  cosThetaMax = sqrt(max(0.0, 1.0 - radiusSq / distSq));
    float        solidAnglePdf;
    const float3 dir = SampleConeUniform(random, axis, cosThetaMax, solidAnglePdf);

    const float projection = dot(toCenter, dir);
    const float closestSq  = max(0.0, distSq - projection * projection);
    if (closestSq > radiusSq)
        return LightSample_make_empty();

    const float hitDistance = projection - sqrt(max(0.0, radiusSq - closestSq));
    if (hitDistance <= kAnalyticLightTMin)
        return LightSample_make_empty();

    const float falloff = EvalSpotFalloff(light, dir);
    if (falloff <= 0.0)
        return LightSample_make_empty();

    LightSample ls     = LightSample_make_empty();
    ls.dir             = dir;
    ls.distance        = hitDistance;
    ls.radiance        = radiance * falloff;
    ls.solidAnglePdf   = solidAnglePdf;
    ls.valid           = true;
    return ls;
}

LightSample SampleDirectionalLight(AnalyticLightData light, float2 random)
{
    const float3 radiance          = max(light.colorType.rgb, float3(0.0, 0.0, 0.0));
    const float  maxEnergy         = max(radiance.x, max(radiance.y, radiance.z));
    const float  oneMinusCosRadius = GetDirectionalLightOneMinusCosRadius(light);
    if (maxEnergy <= 0.0 || oneMinusCosRadius <= 0.0)
        return LightSample_make_empty();

    float3 axis;
    if (!tryNormalize(-light.directionRange.xyz, axis))
        return LightSample_make_empty();

    float sampledPdf = 0.0;

    LightSample ls     = LightSample_make_empty();
    ls.dir             = SampleConeUniformOneMinusCos(random, axis, oneMinusCosRadius, sampledPdf);
    ls.distance        = 1.0e30;
    ls.radiance        = radiance;
    ls.solidAnglePdf   = sampledPdf;
    ls.valid           = true;
    return ls;
}

LightSample SamplePointLight(AnalyticLightData light, float3 surfacePos)
{
    const float3 toLight = light.positionRadius.xyz - surfacePos;
    const float  distSq  = dot(toLight, toLight);
    if (distSq <= kAnalyticLightTMin * kAnalyticLightTMin)
        return LightSample_make_empty();

    const float  dist = sqrt(distSq);
    const float3 dir  = toLight / dist;
    const float  range = light.directionRange.w;
    if (range > 0.0 && dist > range)
        return LightSample_make_empty();

    const float falloff = EvalSpotFalloff(light, dir);
    if (falloff <= 0.0)
        return LightSample_make_empty();

    LightSample ls     = LightSample_make_empty();
    ls.dir             = dir;
    ls.distance        = dist;
    ls.radiance        = max(light.colorType.rgb, float3(0.0, 0.0, 0.0)) * (falloff / max(distSq, 1.0e-6));
    ls.solidAnglePdf   = 1.0;
    ls.valid           = true;
    return ls;
}

LightSample SampleAnalyticLight(AnalyticLightData light, float2 random, float3 surfacePos)
{
    if (light.colorType.w < 0.0)
        return LightSample_make_empty();

    const uint type = uint(light.colorType.w + 0.5);
    if (type == kPolymorphicLightTypeSphere)
        return SampleSphereLight(light, random, surfacePos);
    if (type == kPolymorphicLightTypeDirectional)
        return SampleDirectionalLight(light, random);
    if (type == kPolymorphicLightTypePoint)
        return SamplePointLight(light, surfacePos);

    return LightSample_make_empty();
}

#endif // __POLYMORPHIC_LIGHT_HLSLI__
