/*
 *  Copyright 2026 Diligent Graphics LLC
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 */

#pragma once

// The persistent RTXPT scene seen by a host: an asset repository of immutable geometry and materials, and a runtime
// scene of instances that reference them. The host describes which instances exist and their state; committed
// updates publish immutable snapshots, which RTXPTSceneFrameBuilder turns into GPU scene frames. Nothing here records
// GPU commands, compiles shaders or waits for the GPU.
//
// Matrices follow Diligent's float4x4 convention: row vectors, p' = p * M, translation in _41.._43.

#include <algorithm>
#include <array>
#include <cstddef>
#include <memory>
#include <string>
#include <vector>

#include "BasicMath.hpp"
#include "BasicTypes.h"
#include "Buffer.h"
#include "RefCntAutoPtr.hpp"
#include "Sampler.h"
#include "TextureView.h"
#include "RTXPTCelshadeData.hpp"
#include "RTXPTFrameConstants.hpp"
#include "RTXPTMaterialData.hpp"
#include "../shaders/PathTracer/Lighting/PolymorphicLight.h"

namespace Diligent
{

// One vertex of the shared geometry layout, matching GeometryVertexData in PathTracer/PathTracerShared.h.
struct RTXPTGeometryVertex
{
    float3 position  = float3{0, 0, 0};
    float3 normal    = float3{0, 1, 0};
    float2 texCoord0 = float2{0, 0};
};
static_assert(sizeof(RTXPTGeometryVertex) == 32, "RTXPTGeometryVertex layout must match GeometryVertexData");
static_assert(offsetof(RTXPTGeometryVertex, normal) == 12, "RTXPTGeometryVertex normal offset must match GeometryVertexData");
static_assert(offsetof(RTXPTGeometryVertex, texCoord0) == 24, "RTXPTGeometryVertex texCoord0 offset must match GeometryVertexData");

// Four joint influences of one vertex, matching SkinVertexData in PathTracer/PathTracerShared.h. Joints index the
// palette of the instance and are stored as floats, as the glTF loader does.
struct RTXPTSkinVertex
{
    float4 joints  = float4{0, 0, 0, 0};
    float4 weights = float4{0, 0, 0, 0};
};
static_assert(sizeof(RTXPTSkinVertex) == 32, "RTXPTSkinVertex layout must match SkinVertexData");

enum class RTXPTSceneResult : Uint32
{
    Ok = 0,
    InvalidArgument,
    InvalidHandle,
    InvalidPose,
    InvalidState,
    Unsupported,
    LimitExceeded,
    OutOfMemory,
};

const char* GetRTXPTSceneResultString(RTXPTSceneResult Result);

// Why a scene import, a frame preparation, or an embedded scene or view failed; GetRTXPTErrorCodeString describes it.
// A failure of one named model, geometry or material also logs its name, and the scene result, as a warning.
enum class RTXPTErrorCode : Uint32
{
    Ok = 0,
    InvalidArgument,
    OutOfMemory,
    NotInitialized,

    // Import
    UpdateNotOpen,
    UnsupportedVertexLayout,
    ModelBuffersInvalid,
    GeometryRejected,
    MaterialTextureMissing,
    MaterialRejected,
    MaterialReferenceMissing,
    JointMatricesMissing,
    InstanceRejected,
    LightsRejected,
    TransformUpdateFailed,

    // Embedded scene
    DeviceFeaturesMissing,
    SkinnedGeometryUnsupported,
    UpdateFailed,
    EnvironmentFailed,

    // Frame preparation
    PlaceholderTextureFailed,
    SceneBuffersFailed,
    ArenaAllocationFailed,
    BindlessTableExceeded,
    MaterialSamplerFailed,
    SkinningPassFailed,
    JointPaletteFailed,
    SkinningBindingsFailed,
    SkinningDispatchFailed,
    BLASBuildFailed,
    SubInstanceLimitExceeded,
    EmissiveTriangleLimitExceeded,
    SceneTablesFailed,
    LightBufferFailed,
    EmissiveTriangleBufferFailed,
    EmissivePassFailed,
    EmissiveBuildFailed,

    // Embedded view
    FrameTargetsFailed,
    LightSamplingSetupFailed,
    RayTracingSetupFailed,
    PostProcessSetupFailed,
    FrameNotPrepared,
    SceneBindingsFailed,
    ConstantsUpdateFailed,
    TraceFailed,
    AccumulationFailed,
    ToneMappingFailed,
    UnsupportedViewConfiguration,
    GuidesFailed,
    RealtimeMergeFailed,

    // RealtimeNative denoiser
    DenoiserUnavailable,
    DenoiserUnsupportedDevice,
    DenoiserSetupFailed,
    DenoiseFailed,

    // RealtimeDLSSSR super resolution
    SuperResolutionUnavailable,
    SuperResolutionQueryFailed,
    SuperResolutionCreateFailed,
    SuperResolutionInputsFailed,
    SuperResolutionExecuteFailed,
    SuperResolutionFactoryUnavailable,
    FSRUnavailable,
    SuperResolutionCoverageUnavailable,
    CoverageAlphaFailed,

    // Local light shadows of a host's rasterized view
    LocalShadowSetupFailed,
    LocalShadowBindingsFailed,

    // RealtimeDLSSRR ray reconstruction
    RayReconstructionUnavailable,
    RayReconstructionQueryFailed,
    RayReconstructionCreateFailed,
    RayReconstructionInputsFailed,
    RayReconstructionExecuteFailed,

    // Display Bloom of an embedded view
    BloomSetupFailed,
    BloomFailed,

    // Auto exposure of an embedded view
    AutoExposureSetupFailed,
    AutoExposureFailed,

    // Effects of an embedded realtime view
    EffectsSetupFailed,
    EffectsFailed,

    // The host's overlay of an embedded realtime view
    OverlayFailed,
};

const char* GetRTXPTErrorCodeString(RTXPTErrorCode Code);

// Opaque handles: a slot and the generation of its current occupant. A released slot is reused with a new
// generation, so a stale handle is detected rather than aliased. Generation 0 is never valid.
struct RTXPTSceneHandle
{
    Uint32 Slot       = 0;
    Uint32 Generation = 0;

    bool IsValid() const { return Generation != 0; }
    bool operator==(const RTXPTSceneHandle& Other) const { return Slot == Other.Slot && Generation == Other.Generation; }
    bool operator!=(const RTXPTSceneHandle& Other) const { return !(*this == Other); }
};

struct RTXPTGeometryHandle : RTXPTSceneHandle
{};
struct RTXPTMaterialHandle : RTXPTSceneHandle
{};
struct RTXPTInstanceHandle : RTXPTSceneHandle
{};

// A triangle list range of a mesh. With IndexCount > 0 the primitive is indexed: FirstIndex/IndexCount select
// indices of the geometry, and indices address geometry vertices from vertex 0. Otherwise FirstVertex/VertexCount
// select consecutive vertices. MaterialSlot selects the material binding of the instance.
struct RTXPTGeometryPrimitiveDesc
{
    Uint32 FirstIndex   = 0;
    Uint32 IndexCount   = 0;
    Uint32 FirstVertex  = 0;
    Uint32 VertexCount  = 0;
    Uint32 MaterialSlot = 0;
};

// The primitives one instance draws together under one transform; one BLAS of the scene.
struct RTXPTGeometryMeshDesc
{
    const RTXPTGeometryPrimitiveDesc* pPrimitives    = nullptr;
    Uint32                            PrimitiveCount = 0;
};

// Immutable geometry: vertices, 32-bit indices, meshes and an optional skin layout. Each of vertices, indices and skin
// data comes either from CPU arrays, copied before RegisterGeometry returns, or from a range of a GPU buffer, which the
// repository references until the frame builder has copied it. JointCount > 0 makes the geometry skinned: it then needs
// skin data, and every instance needs a palette of JointCount matrices. pNormalSkin optionally gives normals their own
// influences (for example GoldSrc MDL normal bones); without it normals use the position influences.
struct RTXPTGeometryDesc
{
    const char* Name = nullptr;

    Uint32 VertexCount = 0;
    Uint32 IndexCount  = 0;

    const RTXPTGeometryVertex* pVertices   = nullptr;
    const Uint32*              pIndices    = nullptr;
    const RTXPTSkinVertex*     pSkin       = nullptr;
    const RTXPTSkinVertex*     pNormalSkin = nullptr;

    IBuffer* pSourceVertexBuffer = nullptr;
    Uint64   SourceVertexOffset  = 0;
    IBuffer* pSourceIndexBuffer  = nullptr;
    Uint64   SourceIndexOffset   = 0;
    IBuffer* pSourceSkinBuffer   = nullptr;
    Uint64   SourceSkinOffset    = 0;

    const RTXPTGeometryMeshDesc* pMeshes   = nullptr;
    Uint32                       MeshCount = 0;

    Uint32 MaterialSlotCount = 0;
    Uint32 JointCount        = 0;
    // Register topology only. Each instance supplies its deformed vertices instead of a joint palette.
    bool ExternalVertices = false;
};

// Immutable material: the GPU record and the texture views it samples. The texture index fields of Data
// (baseColor, emissive, metallicRoughness, normal, transmission, thickness, celshadeMask) index ppTextures; the frame builder
// rebases them into its bindless table. The repository keeps references to the views. EmissionMagnitude weighs the
// emissive triangles of the material for light sampling.
struct RTXPTMaterialDesc
{
    const char*          Name              = nullptr;
    MaterialPTData       Data              = {};
    ITextureView* const* ppTextures        = nullptr;
    Uint32               TextureCount      = 0;
    float                EmissionMagnitude = 0.0f;
    // Optional array parallel to ppTextures. Repeating a view permits distinct samplers per use.
    // Omission selects RTXPTDefaultMaterialSamplerDesc for every texture.
    const SamplerDesc* pTextureSamplers = nullptr;
};

// The material sampler of textures without a sampler description: trilinear filtering with wrap addressing.
// The frame builder keeps it at sampler table index zero and fills unused table entries with it.
inline SamplerDesc RTXPTDefaultMaterialSamplerDesc()
{
    SamplerDesc Desc;
    Desc.MinFilter = FILTER_TYPE_LINEAR;
    Desc.MagFilter = FILTER_TYPE_LINEAR;
    Desc.MipFilter = FILTER_TYPE_LINEAR;
    Desc.AddressU  = TEXTURE_ADDRESS_WRAP;
    Desc.AddressV  = TEXTURE_ADDRESS_WRAP;
    Desc.AddressW  = TEXTURE_ADDRESS_WRAP;
    return Desc;
}

// An analytic light of the scene and the key that identifies it across lighting updates (light sampling history).
struct RTXPTSceneLight
{
    PolymorphicLightInfoFull Light = {};
    std::array<Uint64, 4>    Key   = {};
};

enum class RTXPTInstanceContinuity : Uint32
{
    Untracked,
    Continuous,
    Reset,
};

// Optional deformed directions in the same space and vertex order as RTXPTGeometryVertex.
struct RTXPTVertexDirections
{
    float3 Tangent;
    float3 Bitangent;
    float3 SmoothNormal;
};
static_assert(sizeof(RTXPTVertexDirections) == 36, "Keep in sync with the direction stream in PathTracerBridge.hlsli");

// VertexCount consecutive RTXPTGeometryVertex records starting at byte zero of a ray tracing buffer.
// The host orders writes before Prepare and keeps the contents intact until its GPU reads have been recorded.
// Revisions identify contents across buffer reuse. Zero PreviousRevision rejects correspondence.
struct RTXPTInstanceVertices
{
    RefCntAutoPtr<IBuffer> pBuffer;
    Uint64                 Revision         = 0;
    Uint64                 PreviousRevision = 0;
    // Optional RTXPTVertexDirections at byte zero. May be supplied later for the same revision.
    RefCntAutoPtr<IBuffer> pDirections;
};

// The distances from the camera of a view, in world units, between which an instance fades in: rays pass through its
// surface nearer than Start, and hit it from End on; between them they hit a share of it that grows linearly, at random
// per sample as with blended materials. End 0, with Start 0, for an instance that does not fade. The light sampling does
// not know of the fade: emissive area lights light the scene in full where they fade, so an instance that fades should
// have none (RTXPTMaterialDesc).
struct RTXPTInstanceNearFade
{
    float Start = 0;
    float End   = 0;

    bool IsEnabled() const { return End > 0; }

    bool operator==(const RTXPTInstanceNearFade& Other) const { return Start == Other.Start && End == Other.End; }
};

// How the surfaces of an instance show over what lies behind them, beside its opacity (RTXPTInstanceDesc::Opacity).
// Additive: the surface adds its light, times the opacity, to all of the light from behind it, instead of taking its
// place. The camera rays of a view and the rays that follow them through delta lobes alone see it; every other ray passes
// through. It casts no shadow, and its emission does not light the scene.
// HasColor: Color, linear and of full alpha, takes the place of the base color, alpha and emission of the materials. Those
// that let no light through reflect it diffusely alone.
struct RTXPTInstanceBlend
{
    bool   Additive = false;
    bool   HasColor = false;
    float3 Color    = float3{0, 0, 0};

    bool operator==(const RTXPTInstanceBlend& Other) const { return Additive == Other.Additive && HasColor == Other.HasColor && Color == Other.Color; }
};

// One mesh under one transform with all material slots bound. Supply a palette for joint-based skinning or
// Vertices for external deformation. UserKey identifies the instance in light sampling history and diagnostics.
// Mask is the mask of the TLAS instance: a view's rays hit the instance only where it shares a bit with the ray's
// inclusion mask (see RTXPTViewInstanceMasks).
// BehindSkyMask selects the views whose cameras see the instance behind sky occluders too
// (RTXPTSceneRuntime::SetInstanceSkyOccluder): those whose RTXPTViewInstanceMasks::BehindSky shares a bit with it. The
// camera rays of those views must hit the instance by Mask as well, so that it shows on both sides of an occluder.
// ViewModel marks the surface of a view model: the rays leaving it take the camera's inclusion mask, so that a view model
// a view's camera rays see also shows in its own reflections and shadows.
// pCelshades, when not null, tells how the surfaces of each of the MaterialCount material slots are cel shaded
// (RTXPTCelshadeData); it is copied. The camera rays of a view and the rays that follow them through delta lobes alone see
// them cel shaded, every other ray with their materials. A cel shaded surface reflects diffusely alone, so its material
// should not transmit light.
// Opacity, from 0 to 1, is the share of the instance's surface that rays hit, at random per sample as with blended
// materials; the hard shadows without noise pass through an instance below 1, as they do through blended materials. Below
// 1, and at any opacity of an additive instance, the alpha of alpha tested materials blends too. It leaves out the
// transmissive materials, which let light through themselves, but for those with
// kMaterialFlag_SurfaceOverTransmission. These, the surfaces of an additive instance (Blend), and those of a
// translucent one that reflect diffusely alone, without cel shading, are layered: the rays that see them so all hit
// them, without noise, and weigh their light by the opacity (RTXPTSceneInstanceState::IsLayered). As with NearFade,
// the light sampling does not know of the opacity: emissive area lights light the scene in full.
// MirroredVertices marks vertices that mirror the geometry their materials were authored for, whose front faces wind
// clockwise in object space. ViewModel and MirroredVertices hold for the life of the instance.
struct RTXPTInstanceDesc
{
    RTXPTGeometryHandle        Geometry;
    Uint32                     MeshIndex        = 0;
    float4x4                   Transform        = float4x4::Identity();
    const RTXPTMaterialHandle* pMaterials       = nullptr;
    Uint32                     MaterialCount    = 0;
    bool                       Enabled          = true;
    Uint8                      Mask             = kRTXPTDefaultInstanceMask;
    Uint8                      BehindSkyMask    = 0;
    const float4x4*            pPose            = nullptr;
    Uint32                     PoseMatrixCount  = 0;
    Uint64                     UserKey          = 0;
    bool                       ViewModel        = false;
    bool                       MirroredVertices = false;
    RTXPTInstanceNearFade      NearFade;
    float                      Opacity    = 1;
    RTXPTInstanceBlend         Blend;
    const RTXPTCelshadeData*   pCelshades = nullptr;
    // Native runtime handles are stable; hosts with ambiguous identity must explicitly opt out.
    RTXPTInstanceContinuity Continuity = RTXPTInstanceContinuity::Continuous;
    RTXPTInstanceVertices   Vertices;
};

struct RTXPTGeometryMesh
{
    std::vector<RTXPTGeometryPrimitiveDesc> Primitives;
};

// A registered geometry. Immutable and shared by every instance and snapshot that uses it. The GPU sources stay
// referenced, so that a frame builder that lost its residency can upload the geometry again.
struct RTXPTGeometryAsset
{
    Uint64                           AssetId = 0;
    std::string                      Name;
    Uint32                           VertexCount       = 0;
    Uint32                           IndexCount        = 0;
    Uint32                           MaterialSlotCount = 0;
    Uint32                           JointCount        = 0;
    bool                             ExternalVertices  = false;
    std::vector<RTXPTGeometryVertex> Vertices;
    std::vector<Uint32>              Indices;
    std::vector<RTXPTSkinVertex>     Skin;
    std::vector<RTXPTSkinVertex>     NormalSkin;
    RefCntAutoPtr<IBuffer>           pSourceVertexBuffer;
    Uint64                           SourceVertexOffset = 0;
    RefCntAutoPtr<IBuffer>           pSourceIndexBuffer;
    Uint64                           SourceIndexOffset = 0;
    RefCntAutoPtr<IBuffer>           pSourceSkinBuffer;
    Uint64                           SourceSkinOffset = 0;
    std::vector<RTXPTGeometryMesh>   Meshes;

    // Whether each instance has vertices of its own: skinned from its joint palette, or supplied by the caller.
    bool IsDeformable() const { return JointCount != 0 || ExternalVertices; }
    bool HasSkinData() const { return !Skin.empty() || pSourceSkinBuffer; }
    bool HasNormalSkin() const { return !NormalSkin.empty(); }
};

// A registered material. Immutable and shared by every instance and snapshot that uses it.
struct RTXPTMaterialAsset
{
    Uint64                                   AssetId = 0;
    std::string                              Name;
    MaterialPTData                           Data;
    std::vector<RefCntAutoPtr<ITextureView>> Textures;
    std::vector<SamplerDesc>                 TextureSamplers;
    float                                    EmissionMagnitude = 0.0f;

    bool HasCoverage() const { return (Data.flags & (kMaterialFlag_AlphaTested | kMaterialFlag_AlphaBlend)) != 0u; }
    bool NeedsAnyHit() const { return HasCoverage() || (Data.flags & kMaterialVisibilityFlags) != 0u; }
    bool IsEmissiveAreaLight() const { return (Data.flags & kMaterialFlag_EmissiveAreaLight) != 0u; }
    bool HasTwoSidedEmission() const { return (Data.flags & kMaterialFlag_TwoSidedEmission) != 0u; }
    bool HasTransmission() const { return (Data.flags & kMaterialFlag_HasTransmission) != 0u; }
    bool ReflectsDiffuselyAlone() const { return (Data.flags & kMaterialFlag_DiffuseReflectionOnly) != 0u; }
    bool IgnoresInstanceBlend() const { return (Data.flags & kMaterialFlag_IgnoreInstanceBlend) != 0u; }
    bool HasSurfaceOverTransmission() const { return HasTransmission() && (Data.flags & kMaterialFlag_SurfaceOverTransmission) != 0u; }
};

// The number of view bits of an effect mask (RTXPTSceneEffectDesc::Mask).
constexpr Uint32 kRTXPTEffectMaskBitCount = 8;

// The most effects a scene holds (RTXPTSceneRuntime::SetEffects). It bounds the effect TLAS and its records, far below
// the effects the 24-bit instance ID of the TLAS could index.
constexpr Uint32 kRTXPTMaxSceneEffects = 1u << 16;

// An emitter that views see in front of the scene without being part of it (see RTXPTSceneRuntime::SetEffects): the
// two-sided parallelogram Origin + u * Right + v * Up, for u and v from 0 to 1, showing the base color texture of
// Material at texture coordinates (u, 1 - v). A texel whose alpha is below 0.001 shows nothing; another one emits, in
// the scene's radiance units,
//     EmissionScale * lerp(x, 4x^3 - 5.2x^2 + 2.2x, BlendShift), x = Color * texel.rgb ^ TextureGamma
// for each channel, alike on both sides. Mask selects the views that see it: a view sees the effects whose
// Mask shares a bit with its effect mask (RTXPTViewInstanceMasks::Effects). Right and Up must span a parallelogram; Color
// and EmissionScale are finite and not negative, TextureGamma finite and positive, and BlendShift from 0 to 1.
struct RTXPTSceneEffectDesc
{
    float3              Origin = float3{0, 0, 0};
    float3              Right  = float3{1, 0, 0};
    float3              Up     = float3{0, 1, 0};
    RTXPTMaterialHandle Material;
    Uint8               Mask          = 0;
    float3              Color         = float3{1, 1, 1};
    float               TextureGamma  = 1.0f;
    float               BlendShift    = 0.0f;
    float               EmissionScale = 1.0f;
};

// Whether Desc describes an effect SetEffects accepts, apart from its material: Right and Up span a parallelogram and
// every value is in its range (see RTXPTSceneEffectDesc).
bool IsRTXPTSceneEffectValid(const RTXPTSceneEffectDesc& Desc);

// The committed state of one effect: its description, with the material it shows. Immutable once published.
struct RTXPTSceneEffect
{
    RTXPTSceneEffectDesc                      Desc;
    std::shared_ptr<const RTXPTMaterialAsset> Material;
};

// The most entity lights a scene holds (RTXPTSceneRuntime::SetEntityLights): every pixel's surface loops over them.
constexpr Uint32 kRTXPTMaxSceneEntityLights = 1024;

// The attenuation below which a Clamped point light stops (see RTXPTEntityLightFalloff), as GoldSrc's
// R_StudioEntityLight; a spot light stops at its Range instead. Keep in sync with kEntityLightMinAttenuation in
// PathTracer/PathTracerEntityLights.hlsli.
constexpr float kRTXPTEntityLightMinAttenuation = 0.004f;

// The smallest distance, in scene units, at which a Windowed entity light attenuates (see RTXPTEntityLightFalloff):
// closer surfaces receive what this distance does. Keep in sync with kEntityLightWindowedMinDistanceSquared in
// PathTracer/PathTracerEntityLights.hlsli.
constexpr float kRTXPTEntityLightWindowedMinDistance = 0.01f;

// How the irradiance of an entity light falls off with the distance d from its position (RTXPTSceneEntityLightDesc).
enum class RTXPTEntityLightFalloff : Uint32
{
    // pi * Color * min(Radius^2 / d^2, 1), for a Point light as long as min(Radius^2 / d^2, 1) reaches
    // kRTXPTEntityLightMinAttenuation: GoldSrc's entity lights, so that a white diffuse surface facing the light within
    // Radius reflects Color.
    Clamped,

    // pi * Color * saturate(1 - (d^2 / Radius^2)^2) * Radius^2 / max(d^2, kRTXPTEntityLightWindowedMinDistance^2): the
    // inverse square law within a window that reaches zero at Radius, as GoldSrc's dynamic lights end at their radius.
    // Color is the irradiance over pi the light would give at Radius without the window.
    Windowed
};

// Which directions an entity light lights around its position (RTXPTSceneEntityLightDesc).
enum class RTXPTEntityLightShape : Uint32
{
    // Every direction.
    Point,

    // The directions within a cone around Direction, out to Range: the irradiance its falloff gives is scaled by
    // smoothstep(CosOuterCone, CosInnerCone, cos(theta)), theta the angle between Direction and the direction from
    // Position to the surface, as RTXPT's spot lights shape theirs (a hard edge where CosInnerCone equals CosOuterCone),
    // and is zero farther than Range: GoldSrc's flashlights. With a Material, its base color texture shapes the light in
    // place of the smoothstep (see RTXPTSceneEntityLightDesc::Material).
    Spot
};

// A light that lights the surfaces a view's camera rays reach through delta lobes alone (reflection and transmission
// by mirrors and glass), without being part of the scene (see RTXPTSceneRuntime::SetEntityLights): GoldSrc's entity
// lights, dynamic lights and flashlights. A surface at distance d from Position, in a direction its Shape lights (see
// RTXPTEntityLightShape), receives, in the scene's radiance units, the irradiance its Falloff gives (see
// RTXPTEntityLightFalloff) times the cosine of its incidence. Occluders between them cast hard shadows, unless
// CastShadows is false: then the light reaches through them, as GoldSrc's entity lights do, which light studio models
// without shadows. Where OwnerCastsShadows is false, the shadow rays of a view that has an owner mask
// (RTXPTViewInstanceMasks::EntityLightOwner) take it, which leaves out the instances of the light's owner: a player's
// body and weapon do not shadow the flashlight it holds. The light reaches no other surface and is never seen. Mask
// selects the views it lights, as the mask of an effect does (RTXPTSceneEffectDesc::Mask). Position is finite, Radius
// finite and positive, Color finite and not negative, Mask not zero, Falloff one of RTXPTEntityLightFalloff and Shape
// one of RTXPTEntityLightShape. A Spot light has a finite Direction that is not zero, -1 <= CosOuterCone <=
// CosInnerCone <= 1 and a finite, positive Range; a Point light ignores them.
//
// A Spot light with a Material projects its base color texture, whose texels, as sampled, scale the irradiance in place
// of the smoothstep of the cone. The square around the circle of the outer cone maps to the texture: with dir the unit
// direction from Position to the surface and s the sine of the outer cone, u = 0.5 + 0.5 * dot(dir, Right) / s and
// v = 0.5 - 0.5 * dot(dir, Up) / s, so that the first row of texels is on the side of Up. Right is
// cross(Direction, Up). Such a light has 0 <= CosOuterCone < 1 and a finite Up not parallel to Direction, whose part
// across Direction it takes; a light without Material ignores Up. A Material without base color texture leaves the light
// the smoothstep of its cone.
struct RTXPTSceneEntityLightDesc
{
    float3                  Position          = float3{0, 0, 0};
    float                   Radius            = 0.0f;
    float3                  Color             = float3{0, 0, 0};
    Uint8                   Mask              = 0;
    bool                    CastShadows       = true;
    bool                    OwnerCastsShadows = true;
    RTXPTEntityLightFalloff Falloff           = RTXPTEntityLightFalloff::Clamped;
    RTXPTEntityLightShape   Shape             = RTXPTEntityLightShape::Point;
    float3                  Direction         = float3{0, 0, 0};
    float                   CosOuterCone      = -1.0f;
    float                   CosInnerCone      = -1.0f;
    float                   Range             = 0.0f;
    float3                  Up                = float3{0, 0, 0};
    RTXPTMaterialHandle     Material;
};

// Whether Desc describes an entity light SetEntityLights accepts, apart from whether its material is registered (see
// RTXPTSceneEntityLightDesc).
bool IsRTXPTSceneEntityLightValid(const RTXPTSceneEntityLightDesc& Desc);

// The committed state of one entity light: its description, with the material it projects, null for none. Immutable once
// published.
struct RTXPTSceneEntityLight
{
    RTXPTSceneEntityLightDesc                 Desc;
    std::shared_ptr<const RTXPTMaterialAsset> Material;
};

// The committed state of one instance. Immutable once published.
struct RTXPTSceneInstanceState
{
    RTXPTInstanceHandle                                    Handle;
    std::shared_ptr<const RTXPTGeometryAsset>              Geometry;
    Uint32                                                 MeshIndex = 0;
    float4x4                                               Transform = float4x4::Identity();
    std::vector<std::shared_ptr<const RTXPTMaterialAsset>> Materials;
    std::shared_ptr<const std::vector<float4x4>>           Pose;
    RTXPTInstanceVertices                                  Vertices;
    bool                                                   Enabled          = true;
    bool                                                   SkyOccluder      = false;
    Uint8                                                  Mask             = kRTXPTDefaultInstanceMask;
    Uint8                                                  BehindSkyMask    = 0;
    Uint64                                                 UserKey          = 0;
    bool                                                   ViewModel        = false;
    bool                                                   MirroredVertices = false;
    RTXPTInstanceNearFade                                  NearFade;
    float                                                  Opacity = 1;
    RTXPTInstanceBlend                                     Blend;
    // One record per material slot, null for an instance without cel shading (RTXPTInstanceDesc::pCelshades).
    std::shared_ptr<const std::vector<RTXPTCelshadeData>> Celshades;
    // Changes when the instance changes in any way that RTXPTSceneSnapshot::ContentRevision follows: a view that this
    // instance cannot affect need not follow the changes of the whole scene.
    Uint64 ContentRevision = 0;
    // Incremented when the corresponding state of this instance changes; equal values mean equal state.
    Uint64                  TransformRevision = 0;
    Uint64                  PoseRevision      = 0;
    Uint64                  MaterialRevision  = 0;
    RTXPTInstanceContinuity Continuity        = RTXPTInstanceContinuity::Continuous;
    Uint64                  HistoryRevision   = 0;

    // The cel shading of the material slot at index Slot, null for none.
    const RTXPTCelshadeData* GetCelshade(size_t Slot) const
    {
        return Celshades && (*Celshades)[Slot].IsEnabled() ? &(*Celshades)[Slot] : nullptr;
    }

    // Whether the surfaces of the instance light the scene, which they do whichever rays its mask lets hit them.
    bool HasEmissiveAreaLights() const
    {
        const std::vector<RTXPTGeometryPrimitiveDesc>& Primitives = Geometry->Meshes[MeshIndex].Primitives;

        return std::any_of(Primitives.begin(), Primitives.end(), [this](const RTXPTGeometryPrimitiveDesc& Primitive) {
            return IsEmissiveAreaLight(Primitive.MaterialSlot);
        });
    }

    // Whether the surfaces of the material slot at index Slot light the scene: a solid color hides the emission, and that
    // of an additive surface is for the viewer alone. IsEmissiveAreaLight of the shaders must agree.
    bool IsEmissiveAreaLight(size_t Slot) const
    {
        const RTXPTInstanceBlend SlotBlend = GetBlend(Slot);
        return !SkyOccluder && Materials[Slot]->IsEmissiveAreaLight() && !SlotBlend.HasColor && !SlotBlend.Additive;
    }

    // Whether the opacity and blend of the instance apply to the material slot at index Slot: not to a material that is
    // transmissive alone, which lets light through itself, nor to one with kMaterialFlag_IgnoreInstanceBlend.
    bool IsBlended(size_t Slot) const
    {
        const bool bOnlyTransmits = Materials[Slot]->HasTransmission() && !Materials[Slot]->HasSurfaceOverTransmission();
        return !bOnlyTransmits && !Materials[Slot]->IgnoresInstanceBlend();
    }

    // Whether the surfaces of the material slot at index Slot are layered: the camera's rays, those that follow them through
    // delta lobes alone and, for glass, all others but those that find shadows hit them and weigh them by their opacity.
    bool IsLayered(size_t Slot) const
    {
        // A layered surface reflects diffusely alone and without cel shading, so the others keep their looks.
        const bool bDiffuse     = Blend.HasColor || (Materials[Slot]->ReflectsDiffuselyAlone() && GetCelshade(Slot) == nullptr);
        const bool bTranslucent = Opacity < 1 && bDiffuse;
        return IsBlended(Slot) && (Blend.Additive || bTranslucent || Materials[Slot]->HasTransmission());
    }

    // The opacity of the surfaces of the material slot at index Slot, 1 for one that is not blended.
    float GetOpacity(size_t Slot) const
    {
        return IsBlended(Slot) ? Opacity : 1.0f;
    }

    // The blend of the surfaces of the material slot at index Slot, none for one that is not blended.
    RTXPTInstanceBlend GetBlend(size_t Slot) const
    {
        return IsBlended(Slot) ? Blend : RTXPTInstanceBlend{};
    }
};

// An immutable committed scene version. Later updates never change it.
struct RTXPTSceneSnapshot
{
    // Increments on every commit, also when nothing changed.
    Uint64 SnapshotId = 0;
    // Changes when anything that affects the image of the scene changed: an enabled instance's existence, transform,
    // pose or materials, enabling, or lights. Repeating equal values does not change it. The effects do not change it:
    // they follow EffectRevisions.
    Uint64 ContentRevision = 0;
    // Changes when the analytic lights change.
    Uint64 LightRevision = 0;
    // Per bit of an effect mask: changes when the effects that have the bit change, in their order, or the entity lights
    // that have it. Revisions only grow.
    std::array<Uint64, kRTXPTEffectMaskBitCount> EffectRevisions = {};

    // The live instances, ordered by slot.
    std::vector<std::shared_ptr<const RTXPTSceneInstanceState>> Instances;
    std::shared_ptr<const std::vector<RTXPTSceneLight>>         Lights;
    // The effects, in the order SetEffects gave them.
    std::shared_ptr<const std::vector<RTXPTSceneEffect>> Effects;
    // The entity lights, in the order SetEntityLights gave them.
    std::shared_ptr<const std::vector<RTXPTSceneEntityLight>> EntityLights;

    // The latest revision of the effects and entity lights that share a bit with Mask: it changes exactly when those
    // change. Zero for an empty mask.
    Uint64 GetEffectRevision(Uint8 Mask) const;
};

using RTXPTSceneSnapshotPtr = std::shared_ptr<const RTXPTSceneSnapshot>;

// Asset repository and runtime scene. Updates are serial: BeginUpdate, setters, then CommitUpdate or CancelUpdate.
// A failed setter leaves the pending update unchanged; a cancelled update publishes nothing and invalidates the
// handles it created. Assets can be registered and released at any time; an instance keeps its assets alive after
// they are released from the repository.
class RTXPTSceneRuntime
{
public:
    RTXPTSceneRuntime();
    ~RTXPTSceneRuntime();
    RTXPTSceneRuntime(const RTXPTSceneRuntime&) = delete;
    RTXPTSceneRuntime& operator=(const RTXPTSceneRuntime&) = delete;

    RTXPTSceneResult RegisterGeometry(const RTXPTGeometryDesc& Desc, RTXPTGeometryHandle& Handle);
    RTXPTSceneResult RegisterMaterial(const RTXPTMaterialDesc& Desc, RTXPTMaterialHandle& Handle);
    RTXPTSceneResult ReleaseGeometry(RTXPTGeometryHandle Handle);
    RTXPTSceneResult ReleaseMaterial(RTXPTMaterialHandle Handle);
    // Mesh and slot counts of a registered geometry, for hosts that create instances of imported assets.
    RTXPTSceneResult GetGeometryInfo(RTXPTGeometryHandle Handle, Uint32& MeshCount, Uint32& MaterialSlotCount, Uint32& JointCount) const;
    // The asset identity of a registered material (RTXPTMaterialAsset::AssetId), by which a frame builder finds its
    // resident row (RTXPTSceneFrameBuilder::FindMaterialRow).
    RTXPTSceneResult GetMaterialAssetId(RTXPTMaterialHandle Handle, Uint64& AssetId) const;

    RTXPTSceneResult BeginUpdate();
    RTXPTSceneResult CreateInstance(const RTXPTInstanceDesc& Desc, RTXPTInstanceHandle& Handle);
    RTXPTSceneResult SetInstanceTransform(RTXPTInstanceHandle Handle, const float4x4& Transform);
    RTXPTSceneResult SetInstancePose(RTXPTInstanceHandle Handle, const float4x4* pPose, Uint32 MatrixCount);
    RTXPTSceneResult SetInstanceVertices(RTXPTInstanceHandle Handle, const RTXPTInstanceVertices& Vertices);
    RTXPTSceneResult SetInstanceMaterial(RTXPTInstanceHandle Handle, Uint32 Slot, RTXPTMaterialHandle Material);
    RTXPTSceneResult SetInstanceEnabled(RTXPTInstanceHandle Handle, bool Enabled);
    // Makes the instance a sky occluder, or a surface again. What a view's camera sees of the scene, directly and through
    // mirrors and smooth glass, ends at the front faces of an enabled sky occluder, and the environment shows there, but for
    // the instances the view sees behind it (SetInstanceBehindSkyMask). No other ray
    // meets it, whatever its mask, and it lights nothing. On a device without inline ray tracing
    // (IsRTXPTSkyOccludersSupported) it hides nothing. It is a content change. An instance of a deformable geometry cannot
    // be one: InvalidArgument.
    RTXPTSceneResult SetInstanceSkyOccluder(RTXPTInstanceHandle Handle, bool SkyOccluder);
    // Changes which views' rays hit the instance (see RTXPTInstanceDesc::Mask). It is not a content change: a view
    // whose visible instances change resets its own history (see RTXPTEmbeddedView::Render).
    RTXPTSceneResult SetInstanceMask(RTXPTInstanceHandle Handle, Uint8 Mask);
    // Changes which views' cameras see the instance behind sky occluders (see RTXPTInstanceDesc::BehindSkyMask). As with
    // SetInstanceMask, it is not a content change.
    RTXPTSceneResult SetInstanceBehindSkyMask(RTXPTInstanceHandle Handle, Uint8 BehindSkyMask);
    // Changes where the instance fades in near the cameras. It is a content change.
    RTXPTSceneResult SetInstanceNearFade(RTXPTInstanceHandle Handle, const RTXPTInstanceNearFade& NearFade);
    // Changes the opacity of the instance (see RTXPTInstanceDesc::Opacity). It is a content change, unless it applies to no
    // material of its mesh.
    RTXPTSceneResult SetInstanceOpacity(RTXPTInstanceHandle Handle, float Opacity);
    // Changes how the instance blends (see RTXPTInstanceBlend). It is a content change as another opacity is.
    RTXPTSceneResult SetInstanceBlend(RTXPTInstanceHandle Handle, const RTXPTInstanceBlend& Blend);
    // Changes how the instance is cel shaded (see RTXPTInstanceDesc::pCelshades): Count is the number of its material
    // slots, or 0 to end its cel shading. It is a content change.
    RTXPTSceneResult SetInstanceCelshades(RTXPTInstanceHandle Handle, const RTXPTCelshadeData* pCelshades, Uint32 Count);
    // Reset marks a discontinuity; later Continuous updates may use that reset frame as their new baseline.
    RTXPTSceneResult SetInstanceContinuity(RTXPTInstanceHandle Handle, RTXPTInstanceContinuity Continuity);
    RTXPTSceneResult RemoveInstance(RTXPTInstanceHandle Handle);
    RTXPTSceneResult SetLights(const RTXPTSceneLight* pLights, Uint32 LightCount);
    // Replaces the effects (see RTXPTSceneEffectDesc). It is not a content change: only the revisions of the mask bits
    // whose effects change advance (RTXPTSceneSnapshot::EffectRevisions), and the views that see those effects follow
    // them (see RTXPTEmbeddedView::Render). The materials of the effects stay resident while they are shown. At most
    // kRTXPTMaxSceneEffects.
    RTXPTSceneResult SetEffects(const RTXPTSceneEffectDesc* pEffects, Uint32 EffectCount);
    // Replaces the entity lights (see RTXPTSceneEntityLightDesc). Like the effects, it is not a content change: only the
    // revisions of the mask bits whose lights change advance, a light shared by several views changing none of the
    // others' bits. At most kRTXPTMaxSceneEntityLights.
    RTXPTSceneResult SetEntityLights(const RTXPTSceneEntityLightDesc* pLights, Uint32 LightCount);
    RTXPTSceneResult CommitUpdate(RTXPTSceneSnapshotPtr& Snapshot);
    void             CancelUpdate();

    bool                  IsUpdating() const;
    RTXPTSceneSnapshotPtr GetSnapshot() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_Impl;
};

// Whether Transform is a finite, invertible affine transform (last column 0, 0, 0, 1).
bool IsValidRTXPTInstanceTransform(const float4x4& Transform);

} // namespace Diligent
