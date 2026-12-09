// Copyright 2026 Diligent Graphics LLC
// Licensed under the Apache License, Version 2.0.
#pragma once

#include "DeviceContext.h"
#include "PipelineState.h"
#include "RefCntAutoPtr.hpp"
#include "RenderDevice.h"
#include "ShaderResourceBinding.h"
#include "TextureView.h"

namespace Diligent
{
struct IRenderStateCache;

//Rebuilds the alpha of an upscaled color from the alpha the host rendered at the render size, which the upscalers do
//not carry: the spatial ones write an alpha of 1, the temporal ones one of their own. A view that keeps its coverage
//(RTXPTViewUpscalerCreateInfo::KeepCoverage) gets its coverage back, an opaque one its alpha of 1. Each display pixel
//takes the alpha bilinearly filtered at its position in the render-size color; the color channels are left as the
//upscaler wrote them. Use on one ordered context.
class RTXPTCoverageAlphaPass
{
public:
    void Reset();
    //Creates the pipeline for an RTV of Format, with the shader source of the calling scope (RTXPTShaderSourceScope).
    bool Initialize(IRenderDevice* Device, IRenderStateCache* Cache, TEXTURE_FORMAT Format);
    //Writes the alpha of OutputRTV, at its whole size, from the alpha of CoverageSRV, which covers the same image at
    //the render size, and leaves no render target bound. Fails before initialization, for a missing view or an RTV of
    //another format.
    bool Apply(IDeviceContext* Context, ITextureView* CoverageSRV, ITextureView* OutputRTV);

    bool           IsReady() const { return m_PSO && m_SRB; }
    TEXTURE_FORMAT GetFormat() const { return m_Format; }

private:
    RefCntAutoPtr<IPipelineState>         m_PSO;
    RefCntAutoPtr<IShaderResourceBinding> m_SRB;
    TEXTURE_FORMAT                        m_Format = TEX_FORMAT_UNKNOWN;
};
} // namespace Diligent
