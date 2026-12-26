#if !defined(STUDIO_CELSHADE_HLSLI)
#define STUDIO_CELSHADE_HLSLI

//The cel shading of studio models, shared by the Legacy pipeline (DrawStudioMesh.hlsli), Forward+
//(DrawWorldPackageForward.hlsli) and path tracing, whose shaders have a copy of this file
//(Samples/RTXPT/shaders/PathTracer/StudioCelshade.hlsli of the DiligentSamples fork): keep both files identical.
//Self-contained: everything comes in by parameter. Directions are in GoldSrc's world
//axes, whose Z is up, but for GetStudioFaceNormal, which takes any space. A light direction is the one the light falls
//along, away from the light.

//Keep in sync with studio_celshade_ubo_t in src/DiligentStudioCelshade.h.
struct studio_celshade_ubo_t
{
    float4 r_celshade_specular;        // vec4 in glsl
    float4 r_celshade_shadow_color;    // vec3 in glsl
    float4 r_celshade_head_offset;     // vec3 in glsl
    float2 r_celshade_lightdir_adjust; // vec2
    float r_celshade_midpoint;                   // float
    float r_celshade_softness;                   // float
    float r_rimlight_power;                      // float
    float r_rimlight_smooth;                     // float
    float2 r_rimlight_smooth2;         // vec2
    float4 r_rimlight_color;           // vec3
    float r_rimdark_power;                       // float
    float r_rimdark_smooth;                      // float
    float2 r_rimdark_smooth2;          // vec2
    float4 r_rimdark_color;            // vec3
    float4 r_hair_specular_intensity;  // vec3
    float4 r_hair_specular_intensity2; // vec3
    float4 r_hair_specular_noise;      // vec4
    float4 r_hair_specular_noise2;     // vec4
    float2 r_hair_specular_smooth;     // vec2
    float2 r_hair_shadow_offset;       // vec2
    float r_hair_specular_exp;                   // float
    float r_hair_specular_exp2;                  // float
    float r_outline_dark;
    float r_outline_size;
};

//The share of a light flat shaded and cel shaded surfaces take, whatever their normals.
static const float STUDIO_FLAT_SHADE_FACTOR = 0.8;

//The least cosine GetStudioCelshadeLightEdge gives, for parameters without softness.
static const float STUDIO_CELSHADE_MIN_EDGE = 0.001;

//The least the lit side of the terminator is on a face that hair shadows: the shadow of the hair, which is the shadow side
//in full, stays distinct from that of the terminator.
static const float STUDIO_HAIR_SHADOW_LIT_BAND = 0.5;

//How much deeper the shadow side of cel shading is where the display shows it bright (see GetStudioDisplayShadowColor): the
//exponent of the shadow color grows by up to this. Calibrated on de_piranesi, where the shadow of hair in the sun then
//stands out about as much as in Legacy.
static const float STUDIO_BRIGHT_SHADOW_DEPTH = 1.9;

//The most the exponent of a shadow color grows by, times -log of the color: with more, a dark shadow side would get darker
//as the light on it gets brighter.
static const float STUDIO_MAX_SHADOW_LOG_DEPTH = 4.0;

//The least shadow color and the least -log of one that bound that growth.
static const float STUDIO_MIN_SHADOW_COLOR     = 1e-6;
static const float STUDIO_MIN_SHADOW_LOG_COLOR = 1e-3;

//The exponent of the weight that turns the light of a face towards the direction the head looks, raised from how far that
//direction points up or down: near 0 for a level head, 1 for one looking straight up or down.
static const float STUDIO_FACE_COSINE_POWER = 10.0;

//The horizontal length of the unit direction to a light up to which a face has no terminator of it, and that from which on
//it has all of it, as in MetaHookSv.
static const float STUDIO_FACE_OVERHEAD_START = 0.05;
static const float STUDIO_FACE_OVERHEAD_END   = 0.2;

//Narrows the ramp of rim light.
static const float STUDIO_RIM_POWER = 5.0;

//Turns the half vector of the hair highlights a little, so that light falling against the view leaves it a direction.
static const float3 STUDIO_HAIR_HALF_VECTOR_OFFSET = float3(0.01, 0.0, 0.0);

//The phase of the second wave of the noise of the hair highlights.
static const float STUDIO_HAIR_NOISE_PHASE = 1.2;

//The least sine between a strand of hair and the half vector.
static const float STUDIO_HAIR_MIN_SINE = 0.01;

//direction at unit length. A zero vector, which has no direction, stays zero rather than NaN.
float3 NormalizeStudioDirection(float3 direction)
{
    float lengthSquared = dot(direction, direction);

    return lengthSquared > 0.0 ? direction * rsqrt(lengthSquared) : float3(0.0, 0.0, 0.0);
}

//How much of its height above the horizon the light of the model keeps by the model's adjustment, that of faces with bFace.
float GetStudioCelshadeLightHeight(studio_celshade_ubo_t params, bool bFace)
{
    return bFace ? params.r_celshade_lightdir_adjust.y : params.r_celshade_lightdir_adjust.x;
}

//lightDirection flattened towards the horizon by GetStudioCelshadeLightHeight.
float3 GetStudioCelshadeLightDirection(studio_celshade_ubo_t params, float3 lightDirection, bool bFace)
{
    float3 adjusted = lightDirection;
    adjusted.z *= GetStudioCelshadeLightHeight(params, bFace);

    return NormalizeStudioDirection(adjusted);
}

//The light direction the terminator of a face is drawn by: lightDirection adjusted, but along headForward, the direction
//the head looks, or against it, as the head comes to look straight up or down.
float3 GetStudioFaceLightDirection(studio_celshade_ubo_t params, float3 lightDirection, float3 headForward)
{
    float3 adjusted   = GetStudioCelshadeLightDirection(params, lightDirection, true);
    float  faceCosine = pow(abs(headForward.z), STUDIO_FACE_COSINE_POWER);
    float  faceDot    = dot(headForward, -lightDirection);

    return lerp(adjusted, headForward * sign(faceDot), faceCosine);
}

//share, that of a light a face takes by the flattened direction to it, or all of the light as the light comes to be right
//above or below: a vertical direction has no horizontal part to flatten it to, and would leave a hard shade across the
//face. horizontalLength is that of the unit direction to the light before it is flattened.
float FadeStudioFaceTerminator(float share, float horizontalLength)
{
    return lerp(1.0, share, smoothstep(STUDIO_FACE_OVERHEAD_START, STUDIO_FACE_OVERHEAD_END, horizontalLength));
}

//The normal of a face at position turned by blend into that of a sphere around headOrigin, which has none at its center.
float3 GetStudioFaceNormal(float3 normal, float3 position, float3 headOrigin, float blend)
{
    return lerp(normal, NormalizeStudioDirection(position - headOrigin), blend);
}

//Whether a surface is on the lit side (1) or on the shadow side (0) of the terminator, by the cosine NdotL between its
//normal and the direction to the light.
float GetStudioCelshadeBand(studio_celshade_ubo_t params, float NdotL)
{
    return smoothstep(
        params.r_celshade_midpoint - params.r_celshade_softness,
        params.r_celshade_midpoint + params.r_celshade_softness,
        NdotL);
}

//GetStudioCelshadeBand of a face, lit as the light of its model, which falls along the unit direction lightDirection, comes
//to be vertical (see FadeStudioFaceTerminator).
float GetStudioFaceBand(studio_celshade_ubo_t params, float NdotL, float3 lightDirection)
{
    return FadeStudioFaceTerminator(GetStudioCelshadeBand(params, NdotL), length(lightDirection.xy));
}

//The band of a face that hair shadows, whose GetStudioFaceBand is band.
float GetStudioHairShadowBand(float band, bool bShadowed)
{
    return bShadowed ? 0.0 : lerp(STUDIO_HAIR_SHADOW_LIT_BAND, 1.0, band);
}

//The base color of hair over a face of its model close behind it, which shows through it as faceAlpha goes below 1.
float3 MixStudioHairFaceColor(float3 hairColor, float3 faceColor, float faceAlpha)
{
    return lerp(faceColor, hairColor, saturate(faceAlpha));
}

//The cosine of incidence from which on a cel shaded surface takes a light of the scene in full: over as wide a range as
//GetStudioCelshadeBand turns, but on the lit side alone, where the surface does not shadow itself.
float GetStudioCelshadeLightEdge(studio_celshade_ubo_t params)
{
    return max(2.0 * params.r_celshade_softness, STUDIO_CELSHADE_MIN_EDGE);
}

//The factor of the light on the band GetStudioCelshadeBand gives.
float3 GetStudioCelshadeTint(studio_celshade_ubo_t params, float band)
{
    return lerp(params.r_celshade_shadow_color.xyz, float3(1.0, 1.0, 1.0), band);
}

//The shadow color of a cel shaded surface whose lit side has the luminance exposed after the exposure of its view:
//shadowColor, deepened as exposed gets bright. Tone mapping compresses bright colors, which would leave hardly any contrast
//between the sides. A dark surface keeps shadowColor.
float3 GetStudioDisplayShadowColor(float3 shadowColor, float exposed)
{
    float brightness = 1.0 - 1.0 / (1.0 + exposed); //Stays finite when exposed does not.

    float3 logColor = max(-log(max(shadowColor, STUDIO_MIN_SHADOW_COLOR)), STUDIO_MIN_SHADOW_LOG_COLOR);
    float3 depth    = min(STUDIO_BRIGHT_SHADOW_DEPTH, STUDIO_MAX_SHADOW_LOG_DEPTH / logColor);

    return pow(max(shadowColor, 0.0), 1.0 + depth * brightness);
}

//The strength of a rim light, 0 to 1. lambert is the cosine between the surface and the light of the rim; rim is 0 where
//the surface faces the viewer and 1 at the silhouette.
float GetStudioRimStrength(float rim, float lambert, float power, float smoothness)
{
    return pow(smoothstep(0.0, smoothness, lambert * pow(rim, power)), STUDIO_RIM_POWER);
}

//The rim light on the lit side of a surface and that on its shadow side.
struct StudioRimLight
{
    float3 lit;
    float3 dark;
};

//The rim light of a surface with normal, seen along the unit direction viewRay.
StudioRimLight GetStudioRimLight(studio_celshade_ubo_t params, float3 normal, float3 viewRay, float NdotL)
{
    float rim = 1.0 - clamp(dot(viewRay, -normal), 0.0, 1.0);

    StudioRimLight rimLight;
    rimLight.lit  = GetStudioRimStrength(rim, max(0.0, NdotL), params.r_rimlight_power, params.r_rimlight_smooth) * params.r_rimlight_color.xyz;
    rimLight.dark = GetStudioRimStrength(rim, max(0.0, -NdotL), params.r_rimdark_power, params.r_rimdark_smooth) * params.r_rimdark_color.xyz;

    return rimLight;
}

float3 ShiftStudioHairTangent(float3 tangent, float3 normal, float u, float4 noise)
{
    return NormalizeStudioDirection(tangent + normal * (sin(u * noise.x) * noise.z + sin(u * noise.y + STUDIO_HAIR_NOISE_PHASE) * noise.w));
}

//Kajiya and Kay's highlight of a strand of hair along tangent.
float GetStudioStrandSpecular(float3 tangent, float3 halfVector, float exponent)
{
    float cosine      = dot(tangent, halfVector);
    float sine        = max(STUDIO_HAIR_MIN_SINE, sqrt(1.0 - cosine * cosine));
    float attenuation = smoothstep(-1.0, 0.0, cosine);

    return attenuation * pow(sine, exponent);
}

//The two highlights of hair with normal, whose strands hang down, in a view looking along viewForward. u, the texture
//coordinate of the mesh across the strands, varies them; the column of a packed texture is not part of it.
float3 GetStudioHairSpecular(studio_celshade_ubo_t params, float3 normal, float3 lightDirection, float3 viewForward, float u)
{
    float3 down       = float3(0.0, 0.0, -1.0);
    float3 tangent    = cross(normal, cross(normal, down));
    float3 halfVector = NormalizeStudioDirection(lightDirection + STUDIO_HAIR_HALF_VECTOR_OFFSET + viewForward);

    float3 tangent1 = ShiftStudioHairTangent(tangent, normal, u, params.r_hair_specular_noise);
    float3 tangent2 = ShiftStudioHairTangent(tangent, normal, u, params.r_hair_specular_noise2);

    float3 specular = params.r_hair_specular_intensity.xyz * GetStudioStrandSpecular(tangent1, halfVector, params.r_hair_specular_exp);
    specular += params.r_hair_specular_intensity2.xyz * GetStudioStrandSpecular(tangent2, halfVector, params.r_hair_specular_exp2);

    return specular;
}

//value cut into steps: 0 below low, its square from there, and value itself from high on.
float GetStudioSteppedValue(float low, float high, float value)
{
    return lerp(lerp(0.0, value, step(low, value)), 1.0, step(high, value)) * value;
}

//The stepped highlight a surface with normal shows of light falling along lightDirection in the unit direction toView,
//before its mask.
float GetStudioCelshadeSpecular(studio_celshade_ubo_t params, float3 normal, float3 lightDirection, float3 toView)
{
    float3 reflected = NormalizeStudioDirection(reflect(lightDirection, normal));
    float  specular  = clamp(dot(toView, reflected), 0.0, 1.0);

    specular = pow(specular, params.r_celshade_specular.y) * params.r_celshade_specular.x;

    return GetStudioSteppedValue(params.r_celshade_specular.z, params.r_celshade_specular.w, specular);
}

#endif
