#ifndef __PATH_TRACER_SHARED_H__
#define __PATH_TRACER_SHARED_H__

#include "Lighting/PolymorphicLight.h"
#include "StudioCelshade.hlsli"

// Mirrors Diligent::kSubInstanceFlag_Indexed in RTXPTAccelerationStructures.hpp.
static const uint kSubInstanceFlagIndexed                = 0x1u;
static const uint kSubInstanceFlagPreviousRigidSurface   = 0x4u;
static const uint kSubInstanceFlagPreviousSkinnedSurface = 0x8u;
static const uint kSubInstanceFlagSkinned                = 0x2u;
static const uint kSubInstanceFlagPreviousMaterial       = 0x10u;
static const uint kSubInstanceFlagUnchangedSurface       = 0x20u;
static const uint kSubInstanceFlagDirections             = 0x40u;
// The surface of a view model: the rays leaving it see view models, as camera rays do (see
// PathTracerConstants::cameraInstanceInclusionMask).
static const uint kSubInstanceFlagViewModel = 0x80u;
// The vertices mirror the geometry their materials were authored for, which reverses their winding: front faces wind
// clockwise in object space.
static const uint kSubInstanceFlagMirroredVertices = 0x100u;
// Every ray, but those that find shadows, hits the surface, whose opacity is its weight over what lies behind it.
static const uint kSubInstanceFlagLayeredSurface = 0x200u;
// The surface adds its light, by its opacity, to all of that behind it.
static const uint kSubInstanceFlagAdditive = 0x400u;
// The surface has the solid color of its instance instead of its material's.
static const uint kSubInstanceFlagSolidColor = 0x800u;

// Maximum area-light solid-angle pdf (G4). Mirrors RTXPT-fork PolymorphicLight.hlsli:25 MAX_SOLID_ANGLE_PDF;
// clamps the area->solid-angle conversion for near-grazing / very close emissive-triangle samples.
static const float kMaxSolidAnglePdf = 1e10;

struct PathTracerCameraData
{
    float3 PosW;
    float  NearZ;
    float3 DirectionW;
    float  PixelConeSpreadAngle;
    float3 CameraU;
    float  FarZ;
    float3 CameraV;
    float  FocalDistance;
    float3 CameraW;
    float  AspectRatio;
    uint2  ViewportSize;
    float  ApertureRadius;
    float  _padding0;
    float2 Jitter;
    float  _padding1;
    float  _padding2;
};

struct PathTracerViewData
{
    float4x4 MatWorldToView;
    float4x4 MatViewToClip;
    float4x4 MatWorldToClip;
    float4x4 MatWorldToClipNoOffset;
    float4x4 MatClipToWorldNoOffset;
    float2   ViewportOrigin;
    float2   ViewportSize;
    float2   ViewportSizeInv;
    float2   PixelOffset;
    float2   ClipToWindowScale;
    float2   ClipToWindowBias;
};

// Mirrors Diligent::PathTracerConstants in RTXPTFrameConstants.hpp.
struct PathTracerConstants
{
    uint  imageWidth;
    uint  imageHeight;
    uint  sampleBaseIndex;
    float perPixelJitterAAScale;

    uint  bounceCount;
    uint  diffuseBounceCount;
    float EnvironmentMapDiffuseSampleMIPLevel;
    float texLODBias;

    float invSubSampleCount;
    float fireflyFilterThreshold;
    float preExposedGrayLuminance;
    uint  denoisingEnabled;

    uint frameIndex;
    uint useReSTIRDI;
    uint useReSTIRGI;
    uint resetAccumulation;

    float denoisingLayersSplitStopThreshold;
    float radianceScale;       // Working units of the traced radiance per scene unit; the outputs divide by it.
    uint  effectInclusionMask; // The effects the view's camera sees (RTXPTViewInstanceMasks::Effects); 0 for none.
    float denoisingLayersSuppressPrimaryIndirectSpecularK;

    float denoiserRadianceClampK;
    float DLSSRRBrightnessClampK; // RR input max-channel clamp; zero disables the user clamp.
    float denoisingLayersAntiAliasingFallthrough;
    uint  _activeDenoisingLayerCount;

    uint maxDenoisingLayerVertexDepth;
    uint allowPrimarySurfaceReplacement;
    uint genericTSLineStride;
    uint genericTSPlaneStride;

    uint NEEEnabled;
    uint NEEType;
    uint NEECandidateSamples;
    uint NEEFullSamples;

    uint  sampleIndex;
    uint  minBounceCount;
    uint  environmentNEEEnabled;
    float environmentIntensity;

    float lightIntensityScale;
    uint  maxNEEBounceCount;
    uint  analyticLightCount;
    uint  NEEMISType;

    uint nestedDielectricsQuality;
    uint superResolutionActive;
    // The TLAS instance masks of the view's rays: those leaving the camera or a view model (kSubInstanceFlagViewModel),
    // and those leaving any other surface.
    uint cameraInstanceInclusionMask;
    uint worldInstanceInclusionMask;

    PathTracerCameraData camera;
    PathTracerCameraData prevCamera;

    // The entity lights that light the view's surfaces (RTXPTViewInstanceMasks::Effects), 0 for none, and the number of
    // records of t_EntityLightData.
    uint entityLightInclusionMask;
    uint entityLightCount;
    // The TLAS instance mask of the shadow rays of the entity lights whose owner casts no shadows, leaving any surface
    // but a view model (RTXPTViewInstanceMasks::EntityLightOwner), 0 for none.
    uint entityLightOwnerInclusionMask;
    // The exposure tone mapping applies to the view, but for the factor t_DisplayExposure; 0 leaves the shadow side of cel
    // shading (see PathTracerCelshade.hlsli) and display-referred emission (see PathTracerEmission.hlsli) as they are. Per
    // scene unit, not in working units.
    float displayExposure;

    // The instances the view's camera sees behind sky occluders (RTXPTViewInstanceMasks::BehindSky), 0 for none.
    uint behindSkyInclusionMask;
    uint _behindSkyPadding0;
    uint _behindSkyPadding1;
    uint _behindSkyPadding2;

    uint GetActiveDenoisingLayerCount()
    {
#if defined(RTXPT_ACTIVE_DENOISING_LAYER_COUNT)
        return RTXPT_ACTIVE_DENOISING_LAYER_COUNT;
#else
        return _activeDenoisingLayerCount;
#endif
    }
};

struct RTXPTEnvMapConstants
{
    float4 LocalToWorld0;
    float4 LocalToWorld1;
    float4 LocalToWorld2;
    float4 WorldToLocal0;
    float4 WorldToLocal1;
    float4 WorldToLocal2;
    float4 ColorEnabled;
    float4 ImportanceMetadata;
};

// Mirrors Diligent::RTXPTSunConstants in RTXPTFrameConstants.hpp: the sun, sampled on its own at every surface.
struct RTXPTSunConstants
{
    PolymorphicLightInfo Light;
    uint                 Enabled;
    // Nonzero when the primary surface separates the direct sunlight for the sun shadow denoiser.
    uint ShadowDenoising;
    // The tangent of the angular radius of the sun disk, which scales the penumbra of the sun shadow denoiser.
    float TanAngularRadius;
    uint  _padding1;
};

// Mirrors Diligent::SampleConstants in RTXPTFrameConstants.hpp.
struct SampleConstants
{
    float4x4             viewProj;
    float4x4             viewProjInv;
    float4               cameraPositionAndTimeRest; // w: the scene time that sceneTimePeriods leaves, in seconds.
    float4               viewportSizeAndFrameIndex;
    PathTracerViewData   view;
    PathTracerViewData   previousView;
    PathTracerCameraData camera;
    PathTracerConstants  ptConsts;
    RTXPTEnvMapConstants envMap;
    RTXPTSunConstants    sun;
    // The radiance a camera ray sees where it leaves the scene directly or only through delta lobes, when w is nonzero.
    float4 backgroundColor;

    // The packed InteriorList slots of the medium the camera starts inside (material ID low 28 bits, nested priority
    // high 4 bits), ordered by descending nested priority. initialMediumCount is at most 2, the components of
    // initialMediumSlots: keep in sync with kRTXPTInitialMediumCapacity in RTXPTFrameConstants.hpp and
    // INTERIOR_LIST_SLOT_COUNT in PathTracer/BSDFs/InteriorList.hlsli. Empty when zero.
    // A uint2 rather than a uint array: a constant buffer array starts every element on a 16-byte boundary, in DXIL
    // and SPIR-V alike, so it would not match the host's packed Uint32 array, and initialMediumCount would land past
    // the end of the host's struct.
    uint2 initialMediumSlots;
    uint  initialMediumCount;

    // The whole periods of kSceneTimePeriod seconds in the scene time.
    float sceneTimePeriods;

    // The scene time of the previous frame (x: whole periods, y: the rest in seconds); that of this frame without history.
    float2 previousSceneTime;
    float2 padding0;
};

struct SampleMiniConstants
{
    uint4 params;
    uint4 params1;
    uint4 params2;
    uint4 params3;
};

static const uint RTXPT_GENERIC_TS_TILE_SIZE = 8u;

uint RTXPTGenericTSComputeLineStride(uint imageWidth)
{
    const uint safeWidth  = max(imageWidth, 1u);
    const uint tileCountX = (safeWidth + RTXPT_GENERIC_TS_TILE_SIZE - 1u) / RTXPT_GENERIC_TS_TILE_SIZE;
    return tileCountX * RTXPT_GENERIC_TS_TILE_SIZE;
}

uint RTXPTGenericTSComputePlaneStride(uint imageWidth, uint imageHeight)
{
    const uint safeHeight = max(imageHeight, 1u);
    const uint tileCountY = (safeHeight + RTXPT_GENERIC_TS_TILE_SIZE - 1u) / RTXPT_GENERIC_TS_TILE_SIZE;
    return RTXPTGenericTSComputeLineStride(imageWidth) * tileCountY * RTXPT_GENERIC_TS_TILE_SIZE;
}

// Primary ray payload (Phase 5.1 compatibility - kept for the bridge sanity helpers).
struct PrimaryPayload
{
    float4 ColorDepth;
};

// Legacy material-hit payload kept for compatibility notes and size audits. Reference primary and
// visibility rays now use PathPayload.hlsli.
// Size is 160 bytes (40 floats); keep RTXPTRayTracingPass::Initialize MaxPayloadSize in sync when this changes.
struct RTXPTMaterialHitPayload
{
    float3 worldPos;
    float  hitDistance;

    float3 worldNormal; // Shading normal oriented against the incoming ray.
    uint   hitFlag;

    float3 faceNormal; // Geometric face normal oriented against the incoming ray.
    uint   materialID;

    float3 baseColor;
    float  metallic;

    float3 emission;
    float  roughness;

    float emissiveLightPdf;
    float ior;
    float transmissionFactor;
    float diffuseTransmissionFactor;

    float3 transmissionColor;
    float  volumeAttenuationDistance;

    float3 volumeAttenuationColor;
    uint   materialFlags;

    uint  nestedPriority;
    uint  frontFacing;
    uint  thinSurface;
    float alpha;

    float3 vertexNormal;     // Interpolated vertex normal, corrected for face side, before normal mapping.
    float  shadowNoLFadeout; // RTXPT-fork MaterialPT::ShadowNoLFadeout.
};

// Mirrors Diligent::SubInstanceData in RTXPTAccelerationStructures.hpp.
// One entry per (BLAS instance, geometry) pair. The C++ side stores the per-instance
// sub-instance base in TLAS CustomId, exposed in closest-hit shaders as InstanceID().
// index = InstanceID() + GeometryIndex().
struct SubInstanceData
{
    uint               MaterialID;
    uint               Flags;
    uint               IndexOffset;
    uint               IndexCount;
    uint               VertexOffset;
    uint               VertexCount;
    uint               emissiveTriangleOffset; // First entry in t_EmissiveTriangles for this sub-instance (G4).
    uint               directionOffset;
    row_major float4x4 PreviousTransform;
    uint               PreviousVertexOffset;
    // The distances from the camera between which the surface fades in; nearFadeEnd is 0 for one that does not fade.
    float nearFadeStart;
    float nearFadeEnd;
    // The entry of t_CelshadeData that cel shades the surface, kNoCelshadeIndex for one that is not.
    uint celshadeIndex;
    // The share of the surface that rays hit, or the weight of a layered surface (kSubInstanceFlagLayeredSurface).
    float opacity;
    // The solid color of the surface (kSubInstanceFlagSolidColor), in scalars, as Vulkan aligns a vector to 16 bytes.
    float solidColorR;
    float solidColorG;
    float solidColorB;
};

// Mirrors Diligent::RTXPTEffectData in RTXPTEffectData.hpp. One entry per effect of the frame (RTXPTSceneEffect), at
// the instance ID of its instance in the effect TLAS; the effect shows the base color texture of material materialID.
struct EffectData
{
    float3 color;
    uint   materialID;
    float  textureGamma;
    float  blendShift;
    float  emissionScale;
    uint   _padding0;
};

// The flags of CelshadeData::flags: the surface is a face, or hair, or a face that the hair of its model shadows, or hair
// that shows the faces of its model behind it, or such a face. Keep in sync with Diligent::kRTXPTCelshadeFlag_Face,
// Diligent::kRTXPTCelshadeFlag_Hair, Diligent::kRTXPTCelshadeFlag_HairShadow and
// Diligent::kRTXPTCelshadeFlag_HairFaceMix in RTXPTCelshadeData.hpp.
static const uint kCelshadeFlagFace        = 0x2u;
static const uint kCelshadeFlagHair        = 0x4u;
static const uint kCelshadeFlagHairShadow  = 0x8u;
static const uint kCelshadeFlagHairFaceMix = 0x10u;

// The entry of t_CelshadeData that the surfaces without cel shading select. Keep in sync with
// Diligent::kRTXPTNoCelshadeIndex in RTXPTCelshadeData.hpp.
static const uint kNoCelshadeIndex = 0u;

// Mirrors Diligent::RTXPTCelshadeData in RTXPTCelshadeData.hpp, in world space: how a surface is cel shaded.
struct CelshadeData
{
    studio_celshade_ubo_t params;
    float3                lightDirection;
    uint                  flags;
    float3                headForward;
    uint                  modelID;
    float3                headOrigin;
    float                 ownShadowDistance;
    float3                hairShadowPush;
    float                 faceMixDistance;
};

// The flags of EntityLightData::maskAndFlags: the light casts no shadows; the light falls off as
// RTXPTEntityLightFalloff::Windowed rather than Clamped; the light is a RTXPTEntityLightShape::Spot; its owner casts no
// shadows of it (RTXPTSceneEntityLightDesc::OwnerCastsShadows); a Spot light projects the texture of its material
// (RTXPTSceneEntityLightDesc::Material). Keep in sync with Diligent::kEntityLightFlag_NoShadows,
// Diligent::kEntityLightFlag_WindowedFalloff, Diligent::kEntityLightFlag_Spot,
// Diligent::kEntityLightFlag_OwnerCastsNoShadows and Diligent::kEntityLightFlag_SpotTexture in RTXPTEffectData.hpp.
static const uint kEntityLightFlagNoShadows           = 0x100u;
static const uint kEntityLightFlagWindowedFalloff     = 0x200u;
static const uint kEntityLightFlagSpot                = 0x400u;
static const uint kEntityLightFlagOwnerCastsNoShadows = 0x800u;
static const uint kEntityLightFlagSpotTexture         = 0x1000u;

// Mirrors Diligent::RTXPTEntityLightData in RTXPTEffectData.hpp. One entry per entity light of the frame
// (RTXPTSceneEntityLightDesc), in scene units: its view mask in the low bits of maskAndFlags, its kEntityLightFlag* bits
// above, and, for a Spot light, its cone: the direction it shines in (UnpackLightDirection), the cosine of its outer
// cone, how much greater the cosine of its inner cone is, and its range; with kEntityLightFlagSpotTexture, also the unit
// direction across it that is up in its texture, and the ID of its material.
struct EntityLightData
{
    float3 position;
    float  radius;
    float3 color;
    uint   maskAndFlags;
    uint   spotAxis;
    float  spotCosOuterCone;
    float  spotCosConeSoftness;
    float  spotRange;
    float3 spotUp;
    uint   spotMaterialID;
};

// Whether the vertices of subInstance mirror the geometry, winding their front faces the other way round.
bool HasMirroredVertices(SubInstanceData subInstance)
{
    return (subInstance.Flags & kSubInstanceFlagMirroredVertices) != 0u;
}

// Whether subInstance is a surface of a view model.
bool IsViewModelSubInstance(SubInstanceData subInstance)
{
    return (subInstance.Flags & kSubInstanceFlagViewModel) != 0u;
}

// Whether subInstance is a surface that shows over what lies behind it by its weight, for the rays that SeesLayeredSurface.
bool IsLayeredSubInstance(SubInstanceData subInstance)
{
    return (subInstance.Flags & kSubInstanceFlagLayeredSurface) != 0u;
}

// Whether subInstance adds its light to all of that behind it.
bool IsAdditiveSubInstance(SubInstanceData subInstance)
{
    return (subInstance.Flags & kSubInstanceFlagAdditive) != 0u;
}

struct MaterialUVTransform
{
    float4 U;
    float4 V;
};

float2 TransformMaterialUV(MaterialUVTransform transform, float2 uv)
{
    const float3 coord = float3(uv, 1.0);
    return float2(dot(transform.U.xyz, coord), dot(transform.V.xyz, coord));
}

// Keep in sync with kMaxNormalScrollLayers and kNormalScrollLayersPerVector in RTXPTMaterialData.hpp.
static const uint kMaxNormalScrollLayers       = 4;
static const uint kNormalScrollLayersPerVector = 2;

// Mirrors Diligent::MaterialPTData in RTXPTMaterialData.hpp (416 bytes).
struct MaterialPTData
{
    float4 baseColorFactor; // offset 0

    float3 emissiveFactor; // offset 16
    float  alphaCutoff;    // offset 28

    uint  flags;                 // offset 32
    uint  baseColorTextureIndex; // offset 36
    uint  emissiveTextureIndex;  // offset 40
    float metallicFactor;        // offset 44

    float roughnessFactor;               // offset 48
    float baseColorTextureSlice;         // offset 52
    float emissiveTextureSlice;          // offset 56
    uint  metallicRoughnessTextureIndex; // offset 60

    float metallicRoughnessTextureSlice; // offset 64
    uint  normalTextureIndex;            // offset 68
    float normalTextureSlice;            // offset 72
    float normalScale;                   // offset 76

    float transmissionFactor;        // offset 80
    float diffuseTransmissionFactor; // offset 84
    float ior;                       // offset 88
    float thicknessFactor;           // offset 92

    float3 volumeAttenuationColor;    // offset 96
    float  volumeAttenuationDistance; // offset 108

    uint  transmissionTextureIndex; // offset 112
    float transmissionTextureSlice; // offset 116
    uint  thicknessTextureIndex;    // offset 120
    float thicknessTextureSlice;    // offset 124

    // RTXPT-fork authored priority: 0 is the special highest-priority value; 14 is the default/max authored value.
    uint  nestedPriority;         // offset 128
    uint  pathDecompositionFlags; // offset 132
    float shadowNoLFadeout;       // offset 136
    uint  normalScrollLayerCount; // offset 140

    MaterialUVTransform baseColorUV;         // offset 144
    MaterialUVTransform metallicRoughnessUV; // offset 176
    MaterialUVTransform normalUV;            // offset 208
    MaterialUVTransform emissiveUV;          // offset 240
    MaterialUVTransform transmissionUV;      // offset 272
    MaterialUVTransform thicknessUV;         // offset 304

    uint2 samplerIndices;           // offset 336
    uint  celshadeMaskTextureIndex; // offset 344
    float celshadeMaskTextureSlice; // offset 348

    float4 normalScrollVelocities[kMaxNormalScrollLayers / kNormalScrollLayersPerVector]; // offset 352

    MaterialUVTransform celshadeMaskUV; // offset 384
};

// The texture coordinate velocity of the normal map layer at index layer. Mirrors Diligent::GetNormalScrollVelocity in
// RTXPTMaterialData.hpp.
float2 NormalScrollVelocity(MaterialPTData material, uint layer)
{
    const float4 velocities = material.normalScrollVelocities[layer / kNormalScrollLayersPerVector];
    return layer % kNormalScrollLayersPerVector == 0u ? velocities.xy : velocities.zw;
}

// The scene time is split into whole periods of this many seconds and the rest: keep in sync with
// kRTXPTSceneTimePeriod in RTXPTFrameConstants.hpp. A power of two, by which a velocity scales exactly.
static const float kSceneTimePeriod = 256.0;

// How far a texture scrolls at velocity, in repeats per second, in sceneTime (x: whole periods, y: the rest in seconds),
// but for whole repeats, which would take the precision of the texture coordinates once a scene has run for hours.
float2 GetScrollOffset(float2 velocity, float2 sceneTime)
{
    return frac(frac(velocity * kSceneTimePeriod) * sceneTime.x) + velocity * sceneTime.y;
}

// Keep the byte order in sync with RTXPTSamplerSlot in RTXPTMaterialData.hpp.
static const uint kSamplerBaseColor         = 0;
static const uint kSamplerMetallicRoughness = 1;
static const uint kSamplerNormal            = 2;
static const uint kSamplerEmissive          = 3;
static const uint kSamplerTransmission      = 4;
static const uint kSamplerThickness         = 5;
static const uint kSamplerCelshadeMask      = 6;

// Keep in sync with SetMaterialSamplerIndex in RTXPTMaterialData.hpp.
static const uint kMaterialSamplerBits = 8;
static const uint kMaterialSamplerMask = (1u << kMaterialSamplerBits) - 1u;
static const uint kSamplerWordBits     = 32;
static const uint kSamplersPerWord     = kSamplerWordBits / kMaterialSamplerBits;

uint MaterialSamplerIndex(MaterialPTData material, uint slot)
{
    const uint shift = (slot % kSamplersPerWord) * kMaterialSamplerBits;
    return (material.samplerIndices[slot / kSamplersPerWord] >> shift) & kMaterialSamplerMask;
}

// Mirrors the kMaterialFlag_* constants in RTXPTMaterials.hpp.
static const uint kMaterialFlagHasBaseColorTexture         = 0x1u;
static const uint kMaterialFlagAlphaTested                 = 0x2u;
static const uint kMaterialFlagHasEmissiveTexture          = 0x4u;
static const uint kMaterialFlagHasMetallicRoughnessTexture = 0x8u;
static const uint kMaterialFlagHasNormalTexture            = 0x10u;
static const uint kMaterialFlagEmissiveAreaLight           = 0x20u;
static const uint kMaterialFlagHasTransmission             = 0x40u;
static const uint kMaterialFlagHasTransmissionTexture      = 0x80u;
static const uint kMaterialFlagHasVolume                   = 0x100u;
static const uint kMaterialFlagHasThicknessTexture         = 0x200u;
static const uint kMaterialFlagThinSurface                 = 0x400u;
static const uint kMaterialFlagExcludeFromNEE              = 0x1000u;
static const uint kMaterialFlagAlphaBlend                  = 0x2000u;
static const uint kMaterialFlagCullBackFaces               = 0x4000u;
static const uint kMaterialFlagTwoSidedEmission            = 0x8000u;
static const uint kMaterialFlagUseBaseColorAlpha           = 0x10000u;
static const uint kMaterialFlagHasCelshadeMaskTexture      = 0x20000u;
static const uint kMaterialFlagDisplayReferredEmission     = 0x40000u;
static const uint kMaterialFlagDiffuseReflectionOnly       = 0x80000u;
static const uint kMaterialFlagDoubleSidedOcclusion        = 0x100000u;
static const uint kMaterialFlagSurfaceOverTransmission     = 0x200000u;
static const uint kMaterialFlagDoubleSided                 = 0x800000u;

// Whether the normal map of material moves with time: it perturbs the normal and a layer of it has a velocity. Mirrors
// Diligent::HasScrollingNormalMap in RTXPTMaterialData.hpp.
bool HasScrollingNormalMap(MaterialPTData material)
{
    if ((material.flags & kMaterialFlagHasNormalTexture) == 0u || material.normalScale == 0.0)
        return false;
    const uint layerCount = min(material.normalScrollLayerCount, kMaxNormalScrollLayers);
    for (uint layer = 0u; layer < layerCount; ++layer)
    {
        if (any(NormalScrollVelocity(material, layer) != 0.0))
            return true;
    }
    return false;
}

// Texture alpha is one for an absent map. Preserve texture-only masks from legacy scene loaders.
float MaterialCoverage(MaterialPTData material, float textureAlpha)
{
    const float alpha = material.baseColorFactor.a * textureAlpha;
    if ((material.flags & kMaterialFlagAlphaBlend) != 0u)
        return saturate(alpha);
    if ((material.flags & kMaterialFlagAlphaTested) != 0u)
    {
        const bool useFactor = (material.flags & kMaterialFlagUseBaseColorAlpha) != 0u;
        return (useFactor ? alpha : textureAlpha) >= material.alphaCutoff ? 1.0 : 0.0;
    }
    return 1.0;
}

// Whether the alpha of material weighs the surface of subInstance, instead of a cutoff that decides whether it is there:
// that of blended materials, and that of alpha tested ones where the instance blends, by an opacity below 1 or additively.
bool BlendsMaterialAlpha(SubInstanceData subInstance, MaterialPTData material)
{
    const bool blends            = subInstance.opacity < 1.0 || IsAdditiveSubInstance(subInstance);
    const bool blendsTestedAlpha = blends && (material.flags & kMaterialFlagAlphaTested) != 0u;
    return blendsTestedAlpha || (material.flags & kMaterialFlagAlphaBlend) != 0u;
}

// Whether a layered surface of material shows on its front faces alone: all but the double sided ones. Light leaving closed
// glass passes its back faces as they are, whether they are double sided or not.
bool ShowsLayerOnFrontFacesAlone(MaterialPTData material)
{
    return (material.flags & kMaterialFlagDoubleSided) == 0u || (material.flags & kMaterialFlagHasTransmission) != 0u;
}

// Whether a ray sees subInstance, of material, as a layered surface: every such ray hits it, and the hit shader weighs its
// light and that from behind it. Glass is one for every path. The others are for the camera's rays and those that follow
// them through delta lobes (deltaOnlyPath): the rest passes an additive one, and hits another at random by its opacity,
// without a scatter event at a surface that only lets it through, so that light sampling and its MIS weights stay right.
bool SeesLayeredSurface(SubInstanceData subInstance, MaterialPTData material, bool deltaOnlyPath)
{
    const bool transmissive = (material.flags & kMaterialFlagHasTransmission) != 0u;
    return IsLayeredSubInstance(subInstance) && (deltaOnlyPath || transmissive);
}

// Whether the surface of subInstance, of a material with materialFlags, is an area light. A solid color hides the
// emission, and what an additive surface adds is for the viewer alone. The host counts the triangles of the others only
// (RTXPTSceneInstanceState::IsEmissiveAreaLight).
bool IsEmissiveAreaLight(SubInstanceData subInstance, uint materialFlags)
{
    const uint withoutLight = kSubInstanceFlagSolidColor | kSubInstanceFlagAdditive;
    return (materialFlags & kMaterialFlagEmissiveAreaLight) != 0u && (subInstance.Flags & withoutLight) == 0u;
}

bool HasTwoSidedEmission(uint materialFlags)
{
    return (materialFlags & kMaterialFlagTwoSidedEmission) != 0u;
}

bool HasDisplayReferredEmission(uint materialFlags)
{
    return (materialFlags & kMaterialFlagDisplayReferredEmission) != 0u;
}

// The directed triangle light of one side of an emissive primitive, relative to the first emissive triangle of its
// sub-instance. A two-sided emitter has its front light first and its back light next; a one-sided emitter has only
// the front light.
uint EmissiveTriangleLightIndex(uint materialFlags, uint primitiveIndex, bool frontFacing)
{
    return HasTwoSidedEmission(materialFlags) ? 2u * primitiveIndex + (frontFacing ? 0u : 1u) : primitiveIndex;
}

static const uint kMaterialPathDecompositionFlagPSDExclude                          = 0x1u;
static const uint kMaterialPathDecompositionFlagPSDBlockMotionVectorsAtSurfaceMask  = 0x6u;
static const uint kMaterialPathDecompositionFlagPSDBlockMotionVectorsAtSurfaceShift = 1u;
static const uint kMaterialPathDecompositionFlagIgnoreMeshTangentSpace              = 0x8u;
static const uint kMaterialPathDecompositionFlagPSDDominantDeltaLobeP1Mask          = 0xF0u;
static const uint kMaterialPathDecompositionFlagPSDDominantDeltaLobeP1Shift         = 4u;
// The dominant delta lobe of a surface seen through, plus 1. Mirrors kDeltaLobe_Transmission in RTXPTMaterialData.hpp.
static const uint kDeltaLobeTransmissionP1 = 1u;

// Decoded analytic parameters; GPU storage uses Lighting/PolymorphicLight.h.
struct AnalyticLightData
{
    float4 colorType;
    float4 positionRadius;
    float4 directionRange;
    float4 shaping;
};

static const uint kPolymorphicLightTypeSphere      = 0u;
static const uint kPolymorphicLightTypeDirectional = 2u;
static const uint kPolymorphicLightTypePoint       = 4u;

static const uint kLightProxyKindAnalytic         = 0u;
static const uint kLightProxyKindEmissiveTriangle = 1u;
static const uint kLightProxyKindEnvironmentQuad  = 2u;

// Decoded triangle parameters, never a structured-buffer element.
struct EmissiveTriangle
{
    float4 base;     // xyz: world-space vertex 0 (.w unused)
    float4 edge1;    // xyz: world-space (vertex1 - vertex0) (.w unused)
    float4 edge2;    // xyz: world-space (vertex2 - vertex0) (.w unused)
    float4 radiance; // rgb: emitted radiance (.w unused)
};

// Unpacked geometry used by shading. Do not use this type in structured buffers:
// Vulkan aligns the second float3 to 16 bytes and gives the element a 48-byte stride.
struct GeometryVertexData
{
    float3 position;
    float3 normal;
    float2 texCoord0;
};

// Default GLTF buffer 0: POSITION + NORMAL + TEXCOORD_0, at offsets 0/12/24.
// Two float4 values preserve the 32-byte CPU layout on both D3D12 and Vulkan.
struct PackedGeometryVertexData
{
    float4 positionAndNormalX;
    float4 normalYZAndTexCoord0;
};

inline GeometryVertexData UnpackGeometryVertex(PackedGeometryVertexData packed)
{
    GeometryVertexData vertex;
    vertex.position  = packed.positionAndNormalX.xyz;
    vertex.normal    = float3(packed.positionAndNormalX.w, packed.normalYZAndTexCoord0.xy);
    vertex.texCoord0 = packed.normalYZAndTexCoord0.zw;
    return vertex;
}

inline PackedGeometryVertexData PackGeometryVertex(GeometryVertexData vertex)
{
    PackedGeometryVertexData packed;
    packed.positionAndNormalX   = float4(vertex.position, vertex.normal.x);
    packed.normalYZAndTexCoord0 = float4(vertex.normal.yz, vertex.texCoord0);
    return packed;
}

// Mirrors the default GLTF skin stream in vertex buffer 1: JOINTS_0 followed by WEIGHTS_0.
struct SkinVertexData
{
    float4 joints;
    float4 weights;
};

#endif // __PATH_TRACER_SHARED_H__
