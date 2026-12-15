#pragma pack_matrix(row_major)

// Adds the radiance of the effects a realtime view's camera rays saw (u_EffectRadiance of BuildDenoisingLayers, at the
// render size in working units) to the view's scene-linear HDR after its denoising, super resolution or
// reconstruction. Each pixel of the HDR takes the effect radiance bilinearly filtered at its position in the
// render-size image (SampleEffectRadiance), and keeps its alpha.

#include "../PathTracer/PathTracerShared.h"

cbuffer g_Const
{
    SampleConstants g_Frame;
};

Texture2D<float4>                          t_InputColor;
VK_IMAGE_FORMAT("rgba16f") RWTexture2D<float4> u_Output;

// The largest finite value of the RGBA16F output (HLF_MAX of PathTracerHelpers.hlsli): dividing by a radiance scale
// below 1 can carry a bright effect radiance past it.
static const float kOutputMax = 6.5504e+4;

float3 LoadEffectRadiance(int2 Texel, int2 Size)
{
    return t_InputColor.Load(int3(clamp(Texel, int2(0, 0), Size - 1), 0)).rgb;
}

// The effect radiance at the position of Pixel of the HDR in the render-size image. A temporal upscaler or reconstructor
// outputs an image without the camera jitter its input was traced with (PixelOffset: render texel i saw pixel position
// i + 0.5 - PixelOffset, see ComputeNonNormalizedRayDirPinhole), so the position moves by the jitter.
float3 SampleEffectRadiance(uint2 Pixel, uint2 InputSize, uint2 OutputSize)
{
    const float2 Jitter = g_Frame.view.PixelOffset;
    if (all(InputSize == OutputSize) && all(Jitter == float2(0.0, 0.0)))
        return t_InputColor[Pixel].rgb;

    const float2 Position = (float2(Pixel) + 0.5) * (float2(InputSize) / float2(OutputSize)) - 0.5 + Jitter;
    const int2   Base     = int2(floor(Position));
    const float2 Weight   = Position - float2(Base);
    const int2   Size     = int2(InputSize);
    const float3 Top      = lerp(LoadEffectRadiance(Base, Size), LoadEffectRadiance(Base + int2(1, 0), Size), Weight.x);
    const float3 Bottom   = lerp(LoadEffectRadiance(Base + int2(0, 1), Size), LoadEffectRadiance(Base + int2(1, 1), Size), Weight.x);
    return lerp(Top, Bottom, Weight.y);
}

[numthreads(8, 8, 1)]
void main(uint2 Pixel : SV_DispatchThreadID)
{
    uint2 OutputSize;
    u_Output.GetDimensions(OutputSize.x, OutputSize.y);
    if (any(Pixel >= OutputSize))
        return;

    uint2 InputSize;
    t_InputColor.GetDimensions(InputSize.x, InputSize.y);
    const float3 Radiance = SampleEffectRadiance(Pixel, InputSize, OutputSize);
    const float4 Color    = u_Output[Pixel];
    u_Output[Pixel]       = float4(min(Color.rgb + Radiance / g_Frame.ptConsts.radianceScale, kOutputMax), Color.a);
}
