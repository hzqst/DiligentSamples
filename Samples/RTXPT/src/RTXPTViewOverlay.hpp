// Copyright 2026 Diligent Graphics LLC
// Licensed under the Apache License, Version 2.0.
#pragma once

#include "BasicMath.hpp"
#include "DeviceContext.h"
#include "TextureView.h"

namespace Diligent
{

//What a host draws over the image of a view with (see IRTXPTViewOverlay).
struct RTXPTViewOverlayAttribs
{
    IDeviceContext* Context = nullptr;
    //The scene-linear HDR of the view at its display size, without camera jitter, in scene units (RGBA16F).
    ITextureView* HDRSRV = nullptr;
    ITextureView* HDRUAV = nullptr;
    //The layer header of a realtime frame at its render size (R32_UINT, a texture array), null for Reference. Slice
    //FirstHitSlice holds the length of the camera ray to its first surface, from the near plane on, as the bits of a float
    //whose lowest two are not part of it; kMaxRayTravel where the ray leaves the scene. Pixel i of it saw the position
    //i + 0.5 - Jitter.
    ITextureView*           LayerHeaderSRV = nullptr;
    static constexpr Uint32 FirstHitSlice  = 3;
    //The same length for Reference (R32_FLOAT), 0 where the ray leaves the scene; null for a realtime frame. Each frame
    //sees another position within the pixel.
    ITextureView* FirstHitSRV   = nullptr;
    Uint32        RenderWidth   = 0;
    Uint32        RenderHeight  = 0;
    Uint32        DisplayWidth  = 0;
    Uint32        DisplayHeight = 0;
    float2        Jitter        = float2{0, 0};
    //The 1x1 exposure tone mapping applies to the frame, null with a manual exposure, which the host knows.
    ITextureView* ExposureSRV = nullptr;
};

//Draws of the host over the image of a view, after denoising, super resolution or reconstruction and the effects, or after
//the accumulation of Reference, before the image is metered, bloomed and tone mapped: no history keeps them. The view
//binds all of its own state after it, and transitions the HDR from whatever state it is left in, so that an overlay may
//draw nothing. Returns false when it fails, which fails the frame.
class IRTXPTViewOverlay
{
public:
    virtual bool Render(const RTXPTViewOverlayAttribs& Attribs) = 0;

protected:
    ~IRTXPTViewOverlay() = default;
};

} // namespace Diligent
