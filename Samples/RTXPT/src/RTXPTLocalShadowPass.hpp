// Copyright 2026 Diligent Graphics LLC
// Licensed under the Apache License, Version 2.0.
#pragma once

#include "BasicMath.hpp"
#include "Buffer.h"
#include "DeviceContext.h"
#include "PipelineState.h"
#include "RefCntAutoPtr.hpp"
#include "RenderDevice.h"
#include "RTXPTSceneRuntime.hpp"
#include "ShaderResourceBinding.h"
#include "TextureView.h"

#include <vector>

namespace Diligent
{
struct IRenderStateCache;
struct RTXPTSceneFrame;

//The slots of a pixel, two 16-bit slots in each component of an RG32_UINT texel. The host writes the lights it selects
//for the pixel, an index into its light array and Selected; the pass adds Traced and the visibility. A slot without
//Traced holds no result. Keep in sync with shaders/PathTracer/LocalLightShadows.csh and the shaders of the host.
struct RTXPTLocalShadowSlot
{
    static constexpr TEXTURE_FORMAT Format            = TEX_FORMAT_RG32_UINT;
    static constexpr Uint32         SlotsPerPixel     = 4;
    static constexpr Uint32         SlotsPerComponent = 2;
    static constexpr Uint32         SlotBits          = 16;
    static constexpr Uint32         SlotMask          = 0xFFFF;
    static constexpr Uint32         LightIndexMask    = 0xFF;
    static constexpr Uint32         Selected          = 0x100;
    static constexpr Uint32         Traced            = 0x200;
    static constexpr Uint32         VisibilityShift   = 10;
    static constexpr Uint32         VisibilityMax     = 63;
};

//The points on area lights a host drew at random for a pixel, two 32-bit words each, two samples in a texel of an RGBA32_UINT
//array of SliceCount slices:
// - x: the direction from the surface to the point, octahedral, two 16-bit unorms from the low bits on;
// - y: the distance as a 16-bit float in the low bits, which must not reach past the point, and in the high bits the light
//   the point gives the surface over the probability to draw it, scaled as the host likes: the square roots of 4 bit unorms
//   of the red, green and blue, and 4 bits of an exponent to the base 2, biased by 11, that scales them. A sample whose weight
//   is zero is none.
//Keep in sync with shaders/PathTracer/LocalAreaShadows.csh and the shaders of the host.
struct RTXPTAreaShadowSamples
{
    static constexpr TEXTURE_FORMAT Format          = TEX_FORMAT_RGBA32_UINT;
    static constexpr Uint32         SamplesPerPixel = 4;
    static constexpr Uint32         SamplesPerTexel = 2;
    static constexpr Uint32         SliceCount      = SamplesPerPixel / SamplesPerTexel;

    //Of the array the pass writes: the sums of the weights of the samples of a pixel whose light arrives, and of all.
    static constexpr TEXTURE_FORMAT LightFormat     = TEX_FORMAT_RGBA16_FLOAT;
    static constexpr Uint32         LightSliceCount = 2;
};

//The stride of the host's light records, whose first float4 holds the position (xyz) in the scene's space. Keep in sync with
//LocalShadowLight in shaders/PathTracer/LocalLightShadows.csh.
constexpr Uint32 kRTXPTLocalShadowLightStride = 64;

//How the pixels of a perspective view map to the scene: a surface of view depth d (its clip-space w) at the pixel
//position (x, y), pixel centers at halves, lies at Origin + d * (Base + x * PerPixelX + y * PerPixelY).
struct RTXPTPixelRays
{
    float4 Origin;
    float4 Base;
    float4 PerPixelX;
    float4 PerPixelY;
};

//The surfaces of a view a host rasterized, whose images have Width x Height pixels at least:
// - pDepthSRV: the view depth of the surface (RTXPTPixelRays), 0 for a pixel without surface;
// - pNormalSRV: its unit normal (xyz), facing the camera, and a sum of flags (w): FirstPersonSurfaceFlag marks a surface only the
//   camera of the view sees, such as those of its view model.
struct RTXPTShadowedSurfaces
{
    //Keep in sync with LOCAL_SHADOW_FIRST_PERSON_SURFACE in shaders/PathTracer/LocalShadowCommon.hlsli.
    static constexpr Uint32 FirstPersonSurfaceFlag = 4;

    ITextureView*  pDepthSRV  = nullptr;
    ITextureView*  pNormalSRV = nullptr;
    RTXPTPixelRays PixelRays;
    Uint32         Width  = 0;
    Uint32         Height = 0;
    //The TLAS inclusion masks of the rays: those leaving the surfaces with FirstPersonSurfaceFlag, which may lie within instances
    //the camera does not see, and those leaving any other surface, what the rays met included. The ambient occlusion of every
    //surface takes the former: what the camera does not see leaves the surfaces it covers uncovered.
    Uint8 InstanceMask            = 0xFF;
    Uint8 FirstPersonInstanceMask = 0xFF;
};

//pSlotsSRV holds the lights selected for each surface, none for a pixel without one, and pVisibilityUAV receives the traced
//slots.
struct RTXPTLocalShadowAttribs
{
    RTXPTShadowedSurfaces Surfaces;
    ITextureView*         pSlotsSRV      = nullptr;
    ITextureView*         pVisibilityUAV = nullptr;
    IBuffer*              pLightBuffer   = nullptr;
};

//pSamplesSRV holds the RTXPTAreaShadowSamples of each surface, and pLightUAV receives their light.
struct RTXPTAreaShadowAttribs
{
    RTXPTShadowedSurfaces Surfaces;
    ITextureView*         pSamplesSRV = nullptr;
    ITextureView*         pLightUAV   = nullptr;
};

//The rays that find how close the surfaces are to others, one for each: pDistanceUAV receives, as an R32_FLOAT, the distance to the
//closest one it meets as a share of Radius (m), 1 without one. That is what NRD takes for occlusion with hit distances normalized
//by Radius alone. Frame, another one in every frame, turns the rays. The surfaces whose normal has UntracedSurfaceFlag in w, those
//the scene has elsewhere, get 1.
struct RTXPTAmbientOcclusionAttribs
{
    static constexpr TEXTURE_FORMAT DistanceFormat      = TEX_FORMAT_R32_FLOAT;
    static constexpr Uint32         UntracedSurfaceFlag = 2;

    RTXPTShadowedSurfaces Surfaces;
    ITextureView*         pDistanceUAV = nullptr;
    float                 Radius       = 0;
    Uint32                Frame        = 0;
};

//What a mirrored ray met, a texel of an RGBA32_UINT image. The host lights it:
// - x: the distance (m) from the surface of the pixel as a 32-bit float, 0 for a pixel without ray (None) and infinity for a ray that
//   met nothing (Miss). Its sign bit (SunHidden) tells that the sun does not shine on what it met;
// - y: the unit normal of what it met, interpolated from the vertices, on the side of the ray, octahedral, two unorms of
//   NormalBits from the low bits on, then its roughness, a unorm of 8 bits;
// - z: the square roots of its linear base color, then its metalness, unorms of 8 bits from the low bits on;
// - w: its emission in the units of the material times EmissionScale, as a texel of an R11G11B10_FLOAT image.
//Keep in sync with shaders/PathTracer/LocalReflectionHit.hlsli, which LocalReflections.csh packs by, and the shaders of the host.
struct RTXPTReflectionHit
{
    static constexpr TEXTURE_FORMAT Format         = TEX_FORMAT_RGBA32_UINT;
    static constexpr Uint32         None           = 0;
    static constexpr Uint32         Miss           = 0x7F800000;
    static constexpr Uint32         SunHidden      = 0x80000000;
    static constexpr Uint32         NormalBits     = 12;
    static constexpr Uint32         RoughnessShift = 24;
    static constexpr float          EmissionScale  = 1.0f / 64.0f;
};

//The rays that find what the smooth surfaces of a view reflect, one in the mirrored direction for each:
// - pReflectorSRV: the unit normal of the surface as its material turns it (xyz), and its roughness (w), negative for one without
//   ray. Surfaces rougher than MaxRoughness have none either;
// - pHitUAV: receives the RTXPTReflectionHit of each pixel;
// - ToSun: the unit direction to the sun, zero without one.
//The rays pass what the shadow rays pass: blended and transmissive surfaces. The normal maps of what they meet are not read.
struct RTXPTReflectionAttribs
{
    RTXPTShadowedSurfaces Surfaces;
    ITextureView*         pReflectorSRV = nullptr;
    ITextureView*         pHitUAV       = nullptr;
    float                 MaxRoughness  = 0;
    float3                ToSun;
};

//The rays from what the mirrored rays of RTXPTReflectionAttribs met to a point on a light each, which the host drew at random:
// - pReflectorSRV and pHitSRV: those of RTXPTReflectionAttribs, for the same Surfaces;
// - pRaySRV: an RG32_UINT texel for each pixel: the direction to the point, octahedral, two 16-bit unorms from the low bits on, and
//   its distance (m) as a 32-bit float, 0 for a pixel without a light;
// - pLightSRV: the light of the point (rgb), in any unit;
// - pLitUAV: receives, as an RGBA16_FLOAT, that light if it arrives, otherwise black (rgb), and the distance (a), 0 without a light.
struct RTXPTReflectionShadowAttribs
{
    static constexpr TEXTURE_FORMAT RayFormat   = TEX_FORMAT_RG32_UINT;
    static constexpr TEXTURE_FORMAT LightFormat = TEX_FORMAT_RGBA16_FLOAT;

    RTXPTShadowedSurfaces Surfaces;
    ITextureView*         pReflectorSRV = nullptr;
    ITextureView*         pHitSRV       = nullptr;
    ITextureView*         pRaySRV       = nullptr;
    ITextureView*         pLightSRV     = nullptr;
    ITextureView*         pLitUAV       = nullptr;
};

//Traces the shadows of a host's lights on the surfaces of a view it rasterized, and what these reflect, with inline rays from a compute shader
//(IsRTXPTEffectsSupported tells whether a device has them). Blended materials and those excluded from NEE cast none; masked
//ones cast where their texture is opaque. Each pipeline is compiled when it is first traced, for the sizes of the scene's
//material tables, and again, synchronously, when they grow.
// - TracePoints: the hard shadows of point lights, one ray per slot to the center of its light. They have no noise.
// - TraceAreas: the soft shadows of area lights, one ray per sample. They are as noisy as few samples are.
// - TraceOcclusion: the ambient occlusion, one ray per surface. A pixel needs those of many frames or neighbors.
// - TraceReflections: what smooth surfaces reflect, one ray per surface, and one from there to the sun. They have no noise.
// - TraceReflectionShadows: the shadows on what these met, one ray to a light each. They are as noisy as the host draws the lights.
class RTXPTLocalShadowPass
{
public:
    RTXPTErrorCode TracePoints(IRenderDevice* Device, IDeviceContext* Context, IRenderStateCache* Cache, const RTXPTSceneFrame& Frame, const RTXPTLocalShadowAttribs& Attribs);
    RTXPTErrorCode TraceAreas(IRenderDevice* Device, IDeviceContext* Context, IRenderStateCache* Cache, const RTXPTSceneFrame& Frame, const RTXPTAreaShadowAttribs& Attribs);
    RTXPTErrorCode TraceOcclusion(IRenderDevice* Device, IDeviceContext* Context, IRenderStateCache* Cache, const RTXPTSceneFrame& Frame, const RTXPTAmbientOcclusionAttribs& Attribs);
    RTXPTErrorCode TraceReflections(IRenderDevice* Device, IDeviceContext* Context, IRenderStateCache* Cache, const RTXPTSceneFrame& Frame, const RTXPTReflectionAttribs& Attribs);
    RTXPTErrorCode TraceReflectionShadows(IRenderDevice* Device, IDeviceContext* Context, IRenderStateCache* Cache, const RTXPTSceneFrame& Frame, const RTXPTReflectionShadowAttribs& Attribs);

private:
    //A shader, with the names of the resources of a view it has besides the surfaces.
    struct ShaderInfo
    {
        const char* Name;
        const char* FilePath;

        std::vector<const char*> ViewResourceNames;
    };

    //What the shaders of the ambient occlusion and of the reflections take besides.
    struct RayParameters
    {
        float  OcclusionRadius        = 0;
        Uint32 OcclusionFrame         = 0;
        float  ReflectionMaxRoughness = 0;
        float3 ToSun;
    };

    struct Pipeline
    {
        //Whether it was created for the counts below, even if that failed: it would fail again in every frame.
        bool Attempted = false;

        RefCntAutoPtr<IPipelineState>         PSO;
        RefCntAutoPtr<IShaderResourceBinding> SRB;
        Uint32                                TextureCount         = 0;
        Uint32                                SamplerCount         = 0;
        Uint64                                BoundBindingRevision = 0;
    };

    //The resources of a view in the order of ShaderInfo::ViewResourceNames.
    using ViewResources = std::vector<IDeviceObject*>;

    RTXPTErrorCode Trace(IRenderDevice* Device, IDeviceContext* Context, IRenderStateCache* Cache, const RTXPTSceneFrame& Frame, const RTXPTShadowedSurfaces& Surfaces, const ShaderInfo& Shader, const ViewResources& Resources, const RayParameters& Rays, Pipeline& Pass);
    bool           PreparePipeline(IRenderDevice* Device, IRenderStateCache* Cache, const RTXPTSceneFrame& Frame, const ShaderInfo& Shader, Pipeline& Pass);
    bool           BindScene(const RTXPTSceneFrame& Frame, Pipeline& Pass);

    RefCntAutoPtr<IBuffer> m_Constants;
    Pipeline               m_Points;
    Pipeline               m_Areas;
    Pipeline               m_Occlusion;
    Pipeline               m_Reflections;
    Pipeline               m_ReflectionShadows;
};
} // namespace Diligent
