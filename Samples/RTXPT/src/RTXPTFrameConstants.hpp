/*
 *  Copyright 2026 Diligent Graphics LLC
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
 *
 *  In no event and under no legal theory, whether in tort (including negligence),
 *  contract, or otherwise, unless required by applicable law (such as deliberate
 *  and grossly negligent acts) or agreed to in writing, shall any Contributor be
 *  liable for any damages, including any direct, indirect, special, incidental,
 *  or consequential damages of any character arising as a result of this License or
 *  out of the use or inability to use the software (including but not limited to damages
 *  for loss of goodwill, work stoppage, computer failure or malfunction, or any and
 *  all other commercial damages or losses), even if such Contributor has been advised
 *  of the possibility of such damages.
 */

#pragma once

#include <cmath>
#include <cstddef>

#include "BasicMath.hpp"
#include "../shaders/PathTracer/Lighting/PolymorphicLight.h"

namespace Diligent
{

struct PathTracerCameraData
{
    float3 PosW                 = float3{0, 0, 0};
    float  NearZ                = 0.0f;
    float3 DirectionW           = float3{0, 0, 1};
    float  PixelConeSpreadAngle = 0.0f;
    float3 CameraU              = float3{1, 0, 0};
    float  FarZ                 = 0.0f;
    float3 CameraV              = float3{0, 1, 0};
    float  FocalDistance        = 10000.0f;
    float3 CameraW              = float3{0, 0, 10000.0f};
    float  AspectRatio          = 1.0f;
    Uint32 ViewportWidth        = 1;
    Uint32 ViewportHeight       = 1;
    float  ApertureRadius       = 0.0f;
    float  _padding0            = 0.0f;
    float2 Jitter               = float2{0, 0};
    float  _padding1            = 0.0f;
    float  _padding2            = 0.0f;
};
static_assert(sizeof(PathTracerCameraData) == 112, "PathTracerCameraData layout must match PathTracer/PathTracerShared.h");
static_assert(offsetof(PathTracerCameraData, DirectionW) == 16, "PathTracerCameraData DirectionW offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(PathTracerCameraData, CameraW) == 64, "PathTracerCameraData CameraW offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(PathTracerCameraData, ViewportWidth) == 80, "PathTracerCameraData ViewportWidth offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(PathTracerCameraData, Jitter) == 96, "PathTracerCameraData Jitter offset must match PathTracer/PathTracerShared.h");

struct PathTracerViewData
{
    float4x4 MatWorldToView         = float4x4::Identity();
    float4x4 MatViewToClip          = float4x4::Identity();
    float4x4 MatWorldToClip         = float4x4::Identity();
    float4x4 MatWorldToClipNoOffset = float4x4::Identity();
    float4x4 MatClipToWorldNoOffset = float4x4::Identity();
    float2   ViewportOrigin         = float2{0, 0};
    float2   ViewportSize           = float2{1, 1};
    float2   ViewportSizeInv        = float2{1, 1};
    float2   PixelOffset            = float2{0, 0};
    float2   ClipToWindowScale      = float2{0.5f, -0.5f};
    float2   ClipToWindowBias       = float2{0.5f, 0.5f};
};
static_assert(sizeof(PathTracerViewData) == 368, "PathTracerViewData layout must match PathTracer/PathTracerShared.h");
static_assert(offsetof(PathTracerViewData, MatClipToWorldNoOffset) == 256, "PathTracerViewData MatClipToWorldNoOffset offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(PathTracerViewData, ViewportOrigin) == 320, "PathTracerViewData ViewportOrigin offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(PathTracerViewData, ViewportSizeInv) == 336, "PathTracerViewData ViewportSizeInv offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(PathTracerViewData, ClipToWindowBias) == 360, "PathTracerViewData ClipToWindowBias offset must match PathTracer/PathTracerShared.h");

// The instance mask of an instance every view's rays hit, and the inclusion mask of a view whose rays hit every
// instance (see RTXPTInstanceDesc::Mask and RTXPTViewInstanceMasks).
constexpr Uint8 kRTXPTDefaultInstanceMask = 0xFF;

// The TLAS inclusion masks of a view's rays: a ray hits an instance only where the instance's mask shares a bit with
// the ray's. Camera is the mask of the rays leaving the camera or a view model (RTXPTInstanceDesc::ViewModel), and
// World the mask of the rays leaving any other surface. Neither may be zero. The instances with a bit of World that
// Camera lacks, but none of Camera, show in reflections and shadow the lights, but take no ambient light: neither that of
// the environment nor that which diffuse reflections scatter meets them. Effects is the mask of the effects the
// view sees (RTXPTSceneEffectDesc::Mask), 0 for none: its camera rays, and the rays that continue them straight
// through glass (delta transmission), see the effects in front of the first surface they hit; no other ray sees them.
// EntityLightOwner, 0 for none, replaces World for the shadow rays of the entity lights whose owner casts no shadows
// (RTXPTSceneEntityLightDesc::OwnerCastsShadows): the host leaves the instances of that owner out of it. From a view
// model those rays also include the bits of Camera that World lacks, and leave out those of World that Camera lacks.
// Without it the lights shadow as the others.
// BehindSky, 0 for none, selects the instances that what the camera sees does not lose behind sky occluders: those whose
// RTXPTInstanceDesc::BehindSkyMask shares a bit with it. Its bits have nothing to do with those of the other masks.
struct RTXPTViewInstanceMasks
{
    Uint8 Camera           = kRTXPTDefaultInstanceMask;
    Uint8 World            = kRTXPTDefaultInstanceMask;
    Uint8 Effects          = 0;
    Uint8 EntityLightOwner = 0;
    Uint8 BehindSky        = 0;
};

// The light sampling techniques of PathTracerConstants::NEEType and RTXPTLightsBakerSettings::ImportanceSamplingType.
constexpr Uint32 kNEETypeUniform   = 0;
constexpr Uint32 kNEETypePowerPlus = 1;
constexpr Uint32 kNEETypeNEEAT     = 2;

struct PathTracerConstants
{
    Uint32 imageWidth            = 1;
    Uint32 imageHeight           = 1;
    Uint32 sampleBaseIndex       = 0;
    float  perPixelJitterAAScale = 1.0f;

    Uint32 bounceCount                         = 20;
    Uint32 diffuseBounceCount                  = 2;
    float  EnvironmentMapDiffuseSampleMIPLevel = 0.0f;
    float  texLODBias                          = 0.0f;

    float  invSubSampleCount       = 1.0f;
    float  fireflyFilterThreshold  = 0.0f;
    float  preExposedGrayLuminance = 1.0f;
    Uint32 denoisingEnabled        = 0;

    Uint32 frameIndex        = 0;
    Uint32 useReSTIRDI       = 0;
    Uint32 useReSTIRGI       = 0;
    Uint32 resetAccumulation = 1;

    float  denoisingLayersSplitStopThreshold               = 0.95f;
    float  radianceScale                                   = 1.0f; // Working units of the traced radiance per scene unit; the outputs divide by it.
    Uint32 effectInclusionMask                             = 0;    // The effects the view's camera sees (RTXPTViewInstanceMasks::Effects).
    float  denoisingLayersSuppressPrimaryIndirectSpecularK = 0.0f;

    float  denoiserRadianceClampK                 = 0.0f;
    float  DLSSRRBrightnessClampK                 = 0.0f; // RR input max-channel clamp; zero disables the user clamp.
    float  denoisingLayersAntiAliasingFallthrough = 0.0f;
    Uint32 _activeDenoisingLayerCount             = 1;

    Uint32 maxDenoisingLayerVertexDepth   = 0;
    Uint32 allowPrimarySurfaceReplacement = 0;
    Uint32 genericTSLineStride            = 1;
    Uint32 genericTSPlaneStride           = 1;

    Uint32 NEEEnabled          = 1;
    Uint32 NEEType             = kNEETypeNEEAT;
    Uint32 NEECandidateSamples = 5;
    Uint32 NEEFullSamples      = 1;

    Uint32 sampleIndex           = 0; // Diligent reference compatibility; realtime uses sampleBaseIndex.
    Uint32 minBounceCount        = 0;
    Uint32 environmentNEEEnabled = 1;
    float  environmentIntensity  = 1.0f;

    float  lightIntensityScale = 1.0f;
    Uint32 maxNEEBounceCount   = 16;
    Uint32 analyticLightCount  = 0;
    Uint32 NEEMISType          = 0;

    Uint32 nestedDielectricsQuality    = 1;
    Uint32 superResolutionActive       = 0;
    Uint32 cameraInstanceInclusionMask = kRTXPTDefaultInstanceMask;
    Uint32 worldInstanceInclusionMask  = kRTXPTDefaultInstanceMask;

    PathTracerCameraData camera     = {};
    PathTracerCameraData prevCamera = {};

    Uint32 entityLightInclusionMask      = 0; // The entity lights that light the view's surfaces (RTXPTViewInstanceMasks::Effects).
    Uint32 entityLightCount              = 0;
    Uint32 entityLightOwnerInclusionMask = 0; // RTXPTViewInstanceMasks::EntityLightOwner.
    float  displayExposure               = 0; // The exposure tone mapping applies, but for RTXPTRayTracingDispatch::pDisplayExposureSRV.

    Uint32 behindSkyInclusionMask = 0; // The instances the camera sees behind sky occluders (RTXPTViewInstanceMasks::BehindSky).
    Uint32 _behindSkyPadding0     = 0;
    Uint32 _behindSkyPadding1     = 0;
    Uint32 _behindSkyPadding2     = 0;
};
static_assert(sizeof(PathTracerConstants) == 432, "PathTracerConstants layout must match PathTracer/PathTracerShared.h");
static_assert(offsetof(PathTracerConstants, sampleBaseIndex) == 8, "PathTracerConstants sampleBaseIndex offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(PathTracerConstants, invSubSampleCount) == 32, "PathTracerConstants invSubSampleCount offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(PathTracerConstants, frameIndex) == 48, "PathTracerConstants frameIndex offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(PathTracerConstants, resetAccumulation) == 60, "PathTracerConstants resetAccumulation offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(PathTracerConstants, _activeDenoisingLayerCount) == 92, "PathTracerConstants active stable-plane count offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(PathTracerConstants, genericTSLineStride) == 104, "PathTracerConstants genericTSLineStride offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(PathTracerConstants, sampleIndex) == 128, "PathTracerConstants sampleIndex offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(PathTracerConstants, environmentIntensity) == 140, "PathTracerConstants environmentIntensity offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(PathTracerConstants, nestedDielectricsQuality) == 160, "PathTracerConstants nestedDielectricsQuality offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(PathTracerConstants, cameraInstanceInclusionMask) == 168, "PathTracerConstants cameraInstanceInclusionMask offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(PathTracerConstants, worldInstanceInclusionMask) == 172, "PathTracerConstants worldInstanceInclusionMask offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(PathTracerConstants, camera) == 176, "PathTracerConstants camera offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(PathTracerConstants, prevCamera) == 288, "PathTracerConstants prevCamera offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(PathTracerConstants, entityLightInclusionMask) == 400, "PathTracerConstants entityLightInclusionMask offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(PathTracerConstants, entityLightOwnerInclusionMask) == 408, "PathTracerConstants entityLightOwnerInclusionMask offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(PathTracerConstants, displayExposure) == 412, "PathTracerConstants displayExposure offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(PathTracerConstants, behindSkyInclusionMask) == 416, "PathTracerConstants behindSkyInclusionMask offset must match PathTracer/PathTracerShared.h");

struct RTXPTEnvMapConstants
{
    float4 LocalToWorld0      = float4{1, 0, 0, 0};
    float4 LocalToWorld1      = float4{0, 1, 0, 0};
    float4 LocalToWorld2      = float4{0, 0, 1, 0};
    float4 WorldToLocal0      = float4{1, 0, 0, 0};
    float4 WorldToLocal1      = float4{0, 1, 0, 0};
    float4 WorldToLocal2      = float4{0, 0, 1, 0};
    float4 ColorEnabled       = float4{1, 1, 1, 1}; // rgb = tint * intensity, w = enabled.
    float4 ImportanceMetadata = float4{1, 1, 0, 0}; // xy = inv dim, z = base mip, w = importance enabled.
};
static_assert(sizeof(RTXPTEnvMapConstants) == 128, "RTXPTEnvMapConstants layout must match PathTracer/PathTracerShared.h");
static_assert(offsetof(RTXPTEnvMapConstants, WorldToLocal0) == 48, "RTXPTEnvMapConstants WorldToLocal0 offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(RTXPTEnvMapConstants, ColorEnabled) == 96, "RTXPTEnvMapConstants ColorEnabled offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(RTXPTEnvMapConstants, ImportanceMetadata) == 112, "RTXPTEnvMapConstants ImportanceMetadata offset must match PathTracer/PathTracerShared.h");

// The sun of RTXPTLights::GetSunLight, sampled on its own at every surface. Mirrors RTXPTSunConstants in
// PathTracer/PathTracerShared.h.
struct RTXPTSunConstants
{
    PolymorphicLightInfo Light = {};
    // Nonzero when the scene has a sun; Light is then a directional light.
    Uint32 Enabled = 0;
    // Nonzero when the primary surface of the frame separates the direct sunlight from the denoised radiance
    // (SunDirectLighting and SunPenumbra) for the sun shadow denoiser.
    Uint32 ShadowDenoising = 0;
    // The tangent of the angular radius of the sun disk, which scales the penumbra of the sun shadow denoiser.
    float  TanAngularRadius = 0;
    Uint32 _padding1        = 0;
};
static_assert(sizeof(RTXPTSunConstants) == 48, "RTXPTSunConstants layout must match PathTracer/PathTracerShared.h");
static_assert(offsetof(RTXPTSunConstants, Enabled) == 32, "RTXPTSunConstants Enabled offset must match PathTracer/PathTracerShared.h");

// Keep in sync with InteriorList::kMaterialBits / kNestedPriorityBits / kMaxNestedPriority in
// PathTracer/BSDFs/InteriorList.hlsli. kRTXPTInitialMediumCapacity is the component count of the uint2
// SampleConstants::initialMediumSlots in PathTracer/PathTracerShared.h, and InteriorList's INTERIOR_LIST_SLOT_COUNT.
constexpr Uint32 kRTXPTInitialMediumCapacity = 2;
constexpr Uint32 kRTXPTMaterialIDBits        = 28;
constexpr Uint32 kRTXPTMaterialIDMask        = (1u << kRTXPTMaterialIDBits) - 1;
constexpr Uint32 kRTXPTNestedPriorityMax     = 15; // (1u << 4) - 1; authored priority 14 and above pack to this.

// The period the scene time is split by for the shaders, in seconds: keep in sync with kSceneTimePeriod in
// PathTracer/PathTracerShared.h.
constexpr double kRTXPTSceneTimePeriod = 256.0;

// The scene time as the shaders read it, exact to a fraction of a millisecond however long the scene has run.
struct RTXPTSceneTime
{
    float Periods = 0; // Whole periods of kRTXPTSceneTimePeriod.
    float Rest    = 0; // In seconds.

    bool operator==(const RTXPTSceneTime& Other) const { return Periods == Other.Periods && Rest == Other.Rest; }
    bool operator!=(const RTXPTSceneTime& Other) const { return !(*this == Other); }
};

// Splits Time, in seconds, into whole periods of kRTXPTSceneTimePeriod and the rest.
inline RTXPTSceneTime SplitRTXPTSceneTime(double Time)
{
    const double Periods = std::floor(Time / kRTXPTSceneTimePeriod);

    RTXPTSceneTime SceneTime;
    SceneTime.Periods = static_cast<float>(Periods);
    SceneTime.Rest    = static_cast<float>(Time - Periods * kRTXPTSceneTimePeriod);
    return SceneTime;
}

struct SampleConstants
{
    float4x4             viewProj                  = float4x4::Identity();
    float4x4             viewProjInv               = float4x4::Identity();
    float4               cameraPositionAndTimeRest = float4{0, 0, 0, 0}; // w: RTXPTSceneTime::Rest.
    float4               viewportSizeAndFrameIndex = float4{0, 0, 0, 0};
    PathTracerViewData   view                      = {};
    PathTracerViewData   previousView              = {};
    PathTracerCameraData camera                    = {};
    PathTracerConstants  ptConsts                  = {};
    RTXPTEnvMapConstants envMap                    = {};
    RTXPTSunConstants    sun                       = {};
    // The radiance, in scene units, that a camera ray sees where it leaves the scene directly or only through delta
    // lobes, in place of the environment and the sun disk, when w is nonzero. Other rays still see the environment.
    float4 backgroundColor = {};

    // The packed InteriorList slots of the medium the camera starts inside (material ID low 28 bits, nested priority
    // high 4 bits), ordered by descending nested priority. initialMediumCount is at most kRTXPTInitialMediumCapacity;
    // empty when zero. The shader declares the slots as a uint2: a constant buffer array would start every element on
    // a 16-byte boundary and not match this packed array.
    Uint32 initialMediumSlots[kRTXPTInitialMediumCapacity] = {};
    Uint32 initialMediumCount                              = 0;

    // RTXPTSceneTime::Periods.
    float sceneTimePeriods = 0;

    // The scene time of the previous frame (x: RTXPTSceneTime::Periods, y: RTXPTSceneTime::Rest), by which the realtime
    // modes find how a scrolling normal map moved what a surface refracts or reflects. That of this frame without history.
    float2 previousSceneTime = {};
    float2 padding0          = {};
};
// These check the host side only; tests/FrameConstantsLayoutTest.cpp compares the compiled shader's layout with it.
static_assert(sizeof(SampleConstants) == 1664, "SampleConstants layout must match PathTracer/PathTracerShared.h");
static_assert(offsetof(SampleConstants, cameraPositionAndTimeRest) == 128, "SampleConstants cameraPositionAndTimeRest offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(SampleConstants, viewportSizeAndFrameIndex) == 144, "SampleConstants viewportSizeAndFrameIndex offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(SampleConstants, view) == 160, "SampleConstants view offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(SampleConstants, previousView) == 528, "SampleConstants previousView offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(SampleConstants, camera) == 896, "SampleConstants camera offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(SampleConstants, ptConsts) == 1008, "SampleConstants ptConsts offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(SampleConstants, envMap) == 1440, "SampleConstants envMap offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(SampleConstants, sun) == 1568, "SampleConstants sun offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(SampleConstants, backgroundColor) == 1616, "SampleConstants backgroundColor offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(SampleConstants, initialMediumSlots) == 1632, "SampleConstants initialMediumSlots offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(SampleConstants, initialMediumCount) == 1640, "SampleConstants initialMediumCount offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(SampleConstants, sceneTimePeriods) == 1644, "SampleConstants sceneTimePeriods offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(SampleConstants, previousSceneTime) == 1648, "SampleConstants previousSceneTime offset must match PathTracer/PathTracerShared.h");
static_assert(sizeof(SampleConstants::initialMediumSlots) == sizeof(uint2), "SampleConstants initialMediumSlots must match the uint2 of PathTracer/PathTracerShared.h");

struct SampleMiniConstants
{
    uint4 params  = {};
    uint4 params1 = {};
    uint4 params2 = {};
    uint4 params3 = {};
};
static_assert(sizeof(SampleMiniConstants) == 64, "SampleMiniConstants layout must match PathTracer/PathTracerShared.h");

} // namespace Diligent
