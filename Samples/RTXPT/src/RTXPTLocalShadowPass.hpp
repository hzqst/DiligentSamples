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

//The surfaces of a view a host rasterized, all of Width x Height pixels at least:
// - pDepthSRV: the view depth of the surface (RTXPTPixelRays);
// - pNormalSRV: its unit normal (xyz), facing the camera;
// - pSlotsSRV: the lights selected for it, none for a pixel without surface;
//and pVisibilityUAV, which receives the traced slots.
struct RTXPTLocalShadowAttribs
{
    ITextureView*  pDepthSRV      = nullptr;
    ITextureView*  pNormalSRV     = nullptr;
    ITextureView*  pSlotsSRV      = nullptr;
    ITextureView*  pVisibilityUAV = nullptr;
    IBuffer*       pLightBuffer   = nullptr;
    RTXPTPixelRays PixelRays;
    Uint32         Width  = 0;
    Uint32         Height = 0;
    //The TLAS inclusion mask of the rays.
    Uint8 InstanceMask = 0xFF;
};

//Traces the hard shadows of a host's point lights on the surfaces of a view it rasterized, with inline rays from a compute
//shader (IsRTXPTEffectsSupported tells whether a device has them): one ray per slot to the center of its light. The
//shadows have no noise and need no denoiser. Blended materials and those excluded from NEE cast none; masked ones cast
//where their texture is opaque. The pipeline is compiled for the sizes of the scene's material tables, and again,
//synchronously, when they grow.
class RTXPTLocalShadowPass
{
public:
    RTXPTErrorCode Trace(IRenderDevice* Device, IDeviceContext* Context, IRenderStateCache* Cache, const RTXPTSceneFrame& Frame, const RTXPTLocalShadowAttribs& Attribs);
    void           Reset();

private:
    bool PreparePipeline(IRenderDevice* Device, IRenderStateCache* Cache, const RTXPTSceneFrame& Frame);
    bool BindScene(const RTXPTSceneFrame& Frame);
    bool BindView(const RTXPTLocalShadowAttribs& Attribs);

    RefCntAutoPtr<IBuffer>                m_Constants;
    RefCntAutoPtr<IPipelineState>         m_PSO;
    RefCntAutoPtr<IShaderResourceBinding> m_SRB;
    Uint32                                m_TextureCount         = 0;
    Uint32                                m_SamplerCount         = 0;
    Uint64                                m_BoundBindingRevision = 0;
};
} // namespace Diligent
