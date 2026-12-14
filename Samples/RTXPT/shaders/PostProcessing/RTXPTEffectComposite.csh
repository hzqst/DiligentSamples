#pragma pack_matrix(row_major)

// Adds the radiance of the effects a realtime view's camera rays saw (u_EffectRadiance of BuildDenoisingLayers, at the
// render size in working units) to the view's scene-linear HDR after its denoising, super resolution or
// reconstruction. Each pixel of the HDR takes the effect radiance bilinearly filtered at its position in the
// render-size image, and keeps its alpha.

#include "../PathTracer/PathTracerShared.h"

cbuffer g_Const
{
    SampleConstants g_Frame;
};

Texture2D<float4>                          t_InputColor;
VK_IMAGE_FORMAT("rgba16f") RWTexture2D<float4> u_Output;

float3 LoadEffectRadiance(int2 Texel, int2 Size)
{
    return t_InputColor.Load(int3(clamp(Texel, int2(0, 0), Size - 1), 0)).rgb;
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
    float3 Radiance;
    if (all(InputSize == OutputSize))
    {
        Radiance = t_InputColor[Pixel].rgb;
    }
    else
    {
        const float2 Position = (float2(Pixel) + 0.5) * (float2(InputSize) / float2(OutputSize)) - 0.5;
        const int2   Base     = int2(floor(Position));
        const float2 Weight   = Position - float2(Base);
        const int2   Size     = int2(InputSize);
        const float3 Top      = lerp(LoadEffectRadiance(Base, Size), LoadEffectRadiance(Base + int2(1, 0), Size), Weight.x);
        const float3 Bottom   = lerp(LoadEffectRadiance(Base + int2(0, 1), Size), LoadEffectRadiance(Base + int2(1, 1), Size), Weight.x);
        Radiance              = lerp(Top, Bottom, Weight.y);
    }

    const float4 Color = u_Output[Pixel];
    u_Output[Pixel]    = float4(Color.rgb + Radiance / g_Frame.ptConsts.radianceScale, Color.a);
}
