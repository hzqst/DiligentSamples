// Copyright 2026 Diligent Graphics LLC. Licensed under Apache-2.0.
// Included by MaterialFileSourceTest.cpp to reuse its device and in-memory glTF fixture.

constexpr Uint32 ColorSamplesPerMaterial = 21;
// Sampler table indices of the color sampling shader. Only the address mode along U differs.
constexpr Uint32 ColorWrapSampler  = 0;
constexpr Uint32 ColorClampSampler = 1;
constexpr Uint32 ColorSamplerCount = 2;

// Replaces the sampler of one texture usage, as SetMaterialSamplerIndex does on the CPU.
static const char* const ColorSamplerIndexSetter = R"(
void SetSamplerIndex(inout MaterialPTData m, uint slot, uint index)
{
    const uint word  = slot / kSamplersPerWord;
    const uint shift = (slot % kSamplersPerWord) * kMaterialSamplerBits;
    m.samplerIndices[word] = (m.samplerIndices[word] & ~(kMaterialSamplerMask << shift)) | (index << shift);
}
)";

static bool IsFinite(const float4& Value)
{
    return std::isfinite(Value.x) && std::isfinite(Value.y) && std::isfinite(Value.z) && std::isfinite(Value.w);
}

static std::vector<float4> SampleColorMaterials(IRenderDevice* Device, IDeviceContext* Context, IEngineFactory* Factory, const RTXPTMaterials& Materials, bool Triangle)
{
    const std::string                              ShaderRoot = (std::filesystem::absolute(__FILE__).parent_path().parent_path() / "shaders").string();
    RefCntAutoPtr<IShaderSourceInputStreamFactory> Streams;
    Factory->CreateDefaultShaderSourceStreamFactory(ShaderRoot.c_str(), &Streams);
    const std::string Prefix = "#define NON_PATH_TRACING_PASS 1\n#define MATERIAL_TEXTURE_COUNT " + std::to_string(Materials.GetTextureCount()) +
        "\n#define MATERIAL_SAMPLER_COUNT " + std::to_string(ColorSamplerCount) +
        "\n#define WRAP_SAMPLER " + std::to_string(ColorWrapSampler) +
        "\n#define CLAMP_SAMPLER " + std::to_string(ColorClampSampler) +
        "\n#define COLOR_SAMPLES_PER_MATERIAL " + std::to_string(ColorSamplesPerMaterial) + "\n";
    const std::string Source = Prefix + (Triangle ? R"(
#define main UnusedTriangleBuild
#include "PathTracer/EmissiveTriangleBuild.hlsl"
#undef main
)" + std::string{ColorSamplerIndexSetter} + R"(
RWStructuredBuffer<float4> Output;
[numthreads(1,1,1)] void main(uint3 id : SV_DispatchThreadID)
{
    MaterialPTData m = t_PTMaterialData[id.x];
    // The short edge has no horizontal extent. Only the median can filter the black/white columns.
    Output[id.x] = float4(computeTriangleRadiance(m, float2(0.25,0.25), float2(0.25,0.31), float2(3.25,0.25)), 1);
    // Clamp the emissive slot only, using a small footprint centered on a wrapped black column.
    SetSamplerIndex(m, kSamplerEmissive, CLAMP_SAMPLER);
    Output[id.x].w = computeTriangleRadiance(m, float2(1.25,0.25), float2(1.25,0.31), float2(1.25,0.25)).r;
}
)" :
                                                    R"(
#include "PathTracer/BSDFs/MaterialBridge.hlsli"
#include "PathTracer/PathTracerHelpers.hlsli"
)" + std::string{ColorSamplerIndexSetter} + R"(
RWStructuredBuffer<float4> Output;
[numthreads(2,1,1)] void main(uint3 id : SV_GroupID, uint lane : SV_GroupIndex)
{
    MaterialPTData m = Bridge::getMaterial(id.x);
    const uint offset = id.x * COLOR_SAMPLES_PER_MATERIAL;
    // Adjacent lanes sample the same view beyond U=1. Wrap sees the left column, clamp the right.
    SetSamplerIndex(m, kSamplerBaseColor, lane == 0 ? WRAP_SAMPLER : CLAMP_SAMPLER);
    Output[offset + 10 + lane] = Bridge::getBaseColor(m, float2(1.25,0.25), MakeLevelZeroFootprint());
    if (lane != 0)
        return;
    const MaterialTextureFootprint footprint = MakeLevelZeroFootprint();
    Output[offset + 0] = Bridge::getBaseColor(m, float2(0.5,0.5), footprint);
    Output[offset + 1] = float4(Bridge::getEmission(m, float2(0.5,0.5), footprint), 1);
    Output[offset + 2] = t_BindlessTextures[NonUniformResourceIndex(m.metallicRoughnessTextureIndex)].SampleLevel(s_MaterialSamplers[0], float3(0.5,0.5,0), 0);
    Output[offset + 3] = t_BindlessTextures[NonUniformResourceIndex(m.baseColorTextureIndex)].SampleLevel(s_MaterialSamplers[0], float3(0.5,0.5,0), 1);
    Output[offset + 4] = t_BindlessTextures[NonUniformResourceIndex(m.metallicRoughnessTextureIndex)].SampleLevel(s_MaterialSamplers[0], float3(0.5,0.5,0), 1);
    Output[offset + 5] = float4(Bridge::getMetallicRoughness(m, float2(0.5,0.5), footprint), 0, 1);

    // At the first texel center the unfiltered pattern is black. A full repeat on either axis
    // selects mip one and its neutral normal must not become an invalid normalized vector.
    const float2 uv = float2(0.25,0.25);
    const float3 dir = float3(0,0,-1);
    const float3 e1 = float3(1,0,0);
    const float3 e2 = float3(0,1,0);
    const MaterialTextureFootprint full = ComputeMaterialFootprint(2, dir, e1, e2, e1.xy, e2.xy);
    m.flags |= kMaterialFlagHasNormalTexture;
    m.normalTextureIndex = m.metallicRoughnessTextureIndex;
    // Scene times as getTangentNormal reads them, x: whole periods, y: the rest in seconds.
    const float2 startTime       = float2(0.0, 0.0);
    const float2 afterOneSecond  = float2(0.0, 1.0);
    const float2 afterTwoSeconds = float2(0.0, 2.0);
    Output[offset + 6] = float4(Bridge::getTangentNormal(m, uv, full, startTime), Bridge::getBaseColor(m, uv, full).r);

    // Slots 15 and 16 read back the layer velocities the upload wrote, 17 to 20 scroll along U over the black (U 0.25)
    // and white (U 0.75) texel centers at level zero. The texels are gray, so an unpacked normal is the unit diagonal,
    // negative below half white and positive above, or +Z at exactly half.
    Output[offset + 15] = float4(NormalScrollVelocity(m, 0), NormalScrollVelocity(m, 1));
    Output[offset + 16] = float4(NormalScrollVelocity(m, 2), NormalScrollVelocity(m, 3));
    const float2 halfRepeatVelocity = float2(0.5, 0.0);
    MaterialPTData scrolled = m;
    scrolled.normalScrollVelocities[0] = float4(halfRepeatVelocity, 0.0, 0.0);
    scrolled.normalScrollVelocities[1] = float4(halfRepeatVelocity, halfRepeatVelocity);
    scrolled.normalScrollLayerCount = 0;
    const float atRest = Bridge::getTangentNormal(scrolled, uv, footprint, afterOneSecond).x;
    scrolled.normalScrollLayerCount = 1;
    const float oneLayer = Bridge::getTangentNormal(scrolled, uv, footprint, afterOneSecond).x;
    const float twoSeconds = Bridge::getTangentNormal(scrolled, uv, footprint, afterTwoSeconds).x;
    // From U 0.4375, an eighth white, a quarter repeat forward reaches seven eighths white, backward one eighth.
    MaterialPTData forward = scrolled;
    forward.normalScrollVelocities[0] = float4(0.25, 0.0, 0.0, 0.0);
    const float scrolledForward = Bridge::getTangentNormal(forward, float2(0.4375, 0.25), footprint, afterOneSecond).x;
    Output[offset + 17] = float4(atRest, oneLayer, twoSeconds, scrolledForward);
    // The second layer stays on the black column: two layers average to half white, three (one white) to a third.
    scrolled.normalScrollLayerCount = 2;
    const float twoLayers = Bridge::getTangentNormal(scrolled, uv, footprint, afterOneSecond).z;
    scrolled.normalScrollVelocities[1] = float4(0.0, 0.0, halfRepeatVelocity);
    scrolled.normalScrollLayerCount = 3;
    const float threeLayers = Bridge::getTangentNormal(scrolled, uv, footprint, afterOneSecond).x;
    // The first two layers stay, the last two move onto the white column.
    scrolled.normalScrollVelocities[0] = 0.0;
    scrolled.normalScrollVelocities[1] = float4(halfRepeatVelocity, -halfRepeatVelocity);
    scrolled.normalScrollLayerCount = kMaxNormalScrollLayers;
    const float fourLayers = Bridge::getTangentNormal(scrolled, uv, footprint, afterOneSecond).z;
    Output[offset + 18] = float4(twoLayers, threeLayers, fourLayers, 0.0);
    Output[offset + 19] = float4(float(m.normalScrollLayerCount), 0.0, 0.0, 0.0);
    // Which normal maps scroll: the uploaded one, not one without velocities, nor one whose scale removes it.
    MaterialPTData still = m;
    still.normalScrollVelocities[0] = 0.0;
    still.normalScrollVelocities[1] = 0.0;
    MaterialPTData flat = m;
    flat.normalScale = 0.0;
    Output[offset + 20] = float4(HasScrollingNormalMap(m), HasScrollingNormalMap(still), HasScrollingNormalMap(flat), 0.0);
    const MaterialTextureFootprint collapsed = ComputeMaterialFootprint(2, dir, e1, e1, e1.xy, e2.xy);
    Output[offset + 7] = Bridge::getBaseColor(m, uv, collapsed);
    const MaterialTextureFootprint grazing = ComputeMaterialFootprint(1, e1, e1, e2, e1.xy, e2.xy);
    Output[offset + 8] = float4(grazing.dx, grazing.dy);

    // A bias of -3 moves the full-repeat footprint below level zero, back to the black texel. Half a repeat
    // of transmission offset moves the same texel center onto the white column at level zero.
    const MaterialTextureFootprint biased = ApplyTextureLODBias(full, -3.0);
    m.flags |= kMaterialFlagHasTransmissionTexture;
    m.transmissionFactor = 1;
    m.transmissionTextureIndex = m.metallicRoughnessTextureIndex;
    m.transmissionUV.U.z = 0.5;
    Output[offset + 9] = float4(Bridge::getBaseColor(m, uv, biased).r, Bridge::getTransmission(m, uv, footprint), 0, 1);
    m.transmissionUV.U.z = 0;
    m.flags |= kMaterialFlagHasThicknessTexture;
    m.thicknessFactor = 1;
    m.thicknessTextureIndex = m.transmissionTextureIndex;
    const float2 outside = float2(1.25, 0.25);
    SetSamplerIndex(m, kSamplerTransmission, CLAMP_SAMPLER);
    SetSamplerIndex(m, kSamplerThickness, WRAP_SAMPLER);
    const float2 transmissionClamped = float2(Bridge::getTransmission(m, outside, footprint), Bridge::getThickness(m, outside, footprint));
    SetSamplerIndex(m, kSamplerTransmission, WRAP_SAMPLER);
    SetSamplerIndex(m, kSamplerThickness, CLAMP_SAMPLER);
    Output[offset + 12] = float4(transmissionClamped, Bridge::getTransmission(m, outside, footprint), Bridge::getThickness(m, outside, footprint));

    // Both vectors point above the triangle, but the smooth normal points away from the viewer.
    const float3 face = -dir;
    const float3 view = float3(0.8, 0, 0.6);
    const float3 smoothNormal = float3(-0.8, 0, 0.6);
    const float3 corrected = CorrectShadingNormal(smoothNormal, face, view);
    Output[offset + 13] = float4(dot(corrected, view), dot(corrected, face), length(corrected), corrected.x);
    const float3 valid = CorrectShadingNormal(smoothNormal, face, face);
    const float3 opposite = CorrectShadingNormal(-face, face, view);
    Output[offset + 14] = float4(valid - smoothNormal, dot(opposite, face));
}
)");
    ShaderCreateInfo  ShaderCI;
    ShaderCI.Desc.Name                  = "material color space regression";
    ShaderCI.Desc.ShaderType            = SHADER_TYPE_COMPUTE;
    ShaderCI.SourceLanguage             = SHADER_SOURCE_LANGUAGE_HLSL;
    ShaderCI.ShaderCompiler             = SHADER_COMPILER_DXC;
    ShaderCI.HLSLVersion                = {6, 5};
    ShaderCI.EntryPoint                 = "main";
    ShaderCI.Source                     = Source.c_str();
    ShaderCI.pShaderSourceStreamFactory = Streams;
    RefCntAutoPtr<IShader> Shader;
    Device->CreateShader(ShaderCI, &Shader);
    Require(Shader != nullptr, "color sampling shader");

    ComputePipelineStateCreateInfo CI;
    CI.PSODesc.Name                               = "material color sampling";
    CI.PSODesc.PipelineType                       = PIPELINE_TYPE_COMPUTE;
    CI.PSODesc.ResourceLayout.DefaultVariableType = SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE;
    CI.pCS                                        = Shader;
    RefCntAutoPtr<IPipelineState> PSO;
    Device->CreateComputePipelineState(CI, &PSO);
    Require(PSO != nullptr, "color sampling pipeline");

    BufferDesc Desc;
    Desc.Name              = "color samples";
    Desc.Mode              = BUFFER_MODE_STRUCTURED;
    Desc.ElementByteStride = sizeof(float4);
    Desc.Size              = sizeof(float4) * Materials.GetStats().MaterialCount * (Triangle ? 1 : ColorSamplesPerMaterial);
    Desc.BindFlags         = BIND_UNORDERED_ACCESS;
    RefCntAutoPtr<IBuffer> Output, Readback;
    Device->CreateBuffer(Desc, nullptr, &Output);
    Desc.Usage          = USAGE_STAGING;
    Desc.BindFlags      = BIND_NONE;
    Desc.CPUAccessFlags = CPU_ACCESS_READ;
    Device->CreateBuffer(Desc, nullptr, &Readback);
    Require(Output && Readback, "color sampling buffers");
    RefCntAutoPtr<IShaderResourceBinding> SRB;
    PSO->CreateShaderResourceBinding(&SRB, true);
    RefCntAutoPtr<ISampler> Wrap, Clamp;
    SamplerDesc             Sampler;
    Sampler.AddressU = TEXTURE_ADDRESS_WRAP;
    Device->CreateSampler(Sampler, &Wrap);
    Sampler.AddressU = TEXTURE_ADDRESS_CLAMP;
    Device->CreateSampler(Sampler, &Clamp);
    IDeviceObject* Samplers[ColorSamplerCount] = {};
    Samplers[ColorWrapSampler]                 = Wrap;
    Samplers[ColorClampSampler]                = Clamp;
    auto* Variable                             = SRB->GetVariableByName(SHADER_TYPE_COMPUTE, "s_MaterialSamplers");
    Require(Wrap && Clamp && Variable, "sampler array binding");
    Variable->SetArray(Samplers, 0, ColorSamplerCount);
    SRB->GetVariableByName(SHADER_TYPE_COMPUTE, "t_PTMaterialData")->Set(Materials.GetMaterialBuffer()->GetDefaultView(BUFFER_VIEW_SHADER_RESOURCE));
    SRB->GetVariableByName(SHADER_TYPE_COMPUTE, "t_BindlessTextures")->SetArray(Materials.GetTextureBindings(), 0, Materials.GetTextureCount());
    SRB->GetVariableByName(SHADER_TYPE_COMPUTE, "Output")->Set(Output->GetDefaultView(BUFFER_VIEW_UNORDERED_ACCESS));
    Context->SetPipelineState(PSO);
    Context->CommitShaderResources(SRB, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    Context->DispatchCompute({Materials.GetStats().MaterialCount, 1, 1});
    Context->CopyBuffer(Output, 0, RESOURCE_STATE_TRANSITION_MODE_TRANSITION, Readback, 0, Desc.Size, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    Context->WaitForIdle();
    void* Data = nullptr;
    Context->MapBuffer(Readback, MAP_READ, MAP_FLAG_DO_NOT_WAIT, Data);
    Require(Data != nullptr, "map color samples");
    std::vector<float4> Result(static_cast<size_t>(Desc.Size / sizeof(float4)));
    std::memcpy(Result.data(), Data, static_cast<size_t>(Desc.Size));
    Context->UnmapBuffer(Readback, MAP_READ);
    return Result;
}

// Packs every usage on the CPU with SetMaterialSamplerIndex, replaces one of them, and decodes all of them on the GPU
// with MaterialSamplerIndex. Distinct indices in both words catch a usage written to the wrong word or byte. The GPU
// decodes through the named usage constants, in the order of RTXPTSamplerSlot, so a constant whose value disagrees
// with the CPU enumeration fails as well.
static void TestMaterialSamplerIndexPacking(IRenderDevice* Device, IDeviceContext* Context, IEngineFactory* Factory)
{
    constexpr Uint32 SlotCount = static_cast<Uint32>(RTXPTSamplerSlot::Count);
    // The last index sets the top bit of its byte.
    Uint32         Expected[SlotCount] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0xFF};
    MaterialPTData Data{};
    for (Uint32 Slot = 0; Slot < SlotCount; ++Slot)
        SetMaterialSamplerIndex(Data, static_cast<RTXPTSamplerSlot>(Slot), Expected[Slot]);
    // Replacing one usage keeps the other byte of its word.
    constexpr auto Replaced                 = RTXPTSamplerSlot::Transmission;
    Expected[static_cast<Uint32>(Replaced)] = 0xA5;
    SetMaterialSamplerIndex(Data, Replaced, Expected[static_cast<Uint32>(Replaced)]);
    // The first word holds the first four usages from the low byte up, the second word the last three.
    Require(0x44332211u == Data.samplerIndices[0] && 0x00FF66A5u == Data.samplerIndices[1], "CPU sampler index packing");

    const std::string                              ShaderRoot = (std::filesystem::absolute(__FILE__).parent_path().parent_path() / "shaders").string();
    RefCntAutoPtr<IShaderSourceInputStreamFactory> Streams;
    Factory->CreateDefaultShaderSourceStreamFactory(ShaderRoot.c_str(), &Streams);
    const std::string Source = "#define SAMPLER_SLOT_COUNT " + std::to_string(SlotCount) + R"(
#include "PathTracer/PathTracerShared.h"
StructuredBuffer<MaterialPTData> Materials;
RWStructuredBuffer<uint>         Output;
static const uint Usages[SAMPLER_SLOT_COUNT] = {kSamplerBaseColor, kSamplerMetallicRoughness, kSamplerNormal,
                                                kSamplerEmissive, kSamplerTransmission, kSamplerThickness, kSamplerCelshadeMask};
[numthreads(SAMPLER_SLOT_COUNT,1,1)] void main(uint slot : SV_GroupIndex)
{
    Output[slot] = MaterialSamplerIndex(Materials[0], Usages[slot]);
}
)";
    ShaderCreateInfo  ShaderCI;
    ShaderCI.Desc.Name                  = "material sampler index decoding";
    ShaderCI.Desc.ShaderType            = SHADER_TYPE_COMPUTE;
    ShaderCI.SourceLanguage             = SHADER_SOURCE_LANGUAGE_HLSL;
    ShaderCI.ShaderCompiler             = SHADER_COMPILER_DXC;
    ShaderCI.HLSLVersion                = {6, 5};
    ShaderCI.EntryPoint                 = "main";
    ShaderCI.Source                     = Source.c_str();
    ShaderCI.pShaderSourceStreamFactory = Streams;
    RefCntAutoPtr<IShader> Shader;
    Device->CreateShader(ShaderCI, &Shader);
    Require(Shader != nullptr, "sampler index shader");

    ComputePipelineStateCreateInfo CI;
    CI.PSODesc.Name                               = "material sampler index decoding";
    CI.PSODesc.PipelineType                       = PIPELINE_TYPE_COMPUTE;
    CI.PSODesc.ResourceLayout.DefaultVariableType = SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE;
    CI.pCS                                        = Shader;
    RefCntAutoPtr<IPipelineState> PSO;
    Device->CreateComputePipelineState(CI, &PSO);
    Require(PSO != nullptr, "sampler index pipeline");

    BufferDesc MaterialDesc;
    MaterialDesc.Name              = "packed material";
    MaterialDesc.Mode              = BUFFER_MODE_STRUCTURED;
    MaterialDesc.ElementByteStride = sizeof(MaterialPTData);
    MaterialDesc.Size              = sizeof(MaterialPTData);
    MaterialDesc.BindFlags         = BIND_SHADER_RESOURCE;
    BufferData MaterialData{&Data, sizeof(Data)};
    BufferDesc OutputDesc;
    OutputDesc.Name              = "decoded sampler indices";
    OutputDesc.Mode              = BUFFER_MODE_STRUCTURED;
    OutputDesc.ElementByteStride = sizeof(Uint32);
    OutputDesc.Size              = sizeof(Expected);
    OutputDesc.BindFlags         = BIND_UNORDERED_ACCESS;
    RefCntAutoPtr<IBuffer> Material, Output, Readback;
    Device->CreateBuffer(MaterialDesc, &MaterialData, &Material);
    Device->CreateBuffer(OutputDesc, nullptr, &Output);
    OutputDesc.Usage          = USAGE_STAGING;
    OutputDesc.BindFlags      = BIND_NONE;
    OutputDesc.CPUAccessFlags = CPU_ACCESS_READ;
    Device->CreateBuffer(OutputDesc, nullptr, &Readback);
    Require(Material && Output && Readback, "sampler index buffers");

    RefCntAutoPtr<IShaderResourceBinding> SRB;
    PSO->CreateShaderResourceBinding(&SRB, true);
    SRB->GetVariableByName(SHADER_TYPE_COMPUTE, "Materials")->Set(Material->GetDefaultView(BUFFER_VIEW_SHADER_RESOURCE));
    SRB->GetVariableByName(SHADER_TYPE_COMPUTE, "Output")->Set(Output->GetDefaultView(BUFFER_VIEW_UNORDERED_ACCESS));
    Context->SetPipelineState(PSO);
    Context->CommitShaderResources(SRB, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    Context->DispatchCompute({1, 1, 1});
    Context->CopyBuffer(Output, 0, RESOURCE_STATE_TRANSITION_MODE_TRANSITION, Readback, 0, OutputDesc.Size, RESOURCE_STATE_TRANSITION_MODE_TRANSITION);
    Context->WaitForIdle();
    void* pDecoded = nullptr;
    Context->MapBuffer(Readback, MAP_READ, MAP_FLAG_DO_NOT_WAIT, pDecoded);
    Require(pDecoded != nullptr, "map sampler indices");
    Uint32 Decoded[SlotCount] = {};
    std::memcpy(Decoded, pDecoded, sizeof(Decoded));
    Context->UnmapBuffer(Readback, MAP_READ);
    for (Uint32 Slot = 0; Slot < SlotCount; ++Slot)
        Require(Expected[Slot] == Decoded[Slot], "GPU decodes the sampler index of usage " + std::to_string(Slot));
    std::cout << "PASS: CPU-packed sampler indices of every usage decode on the GPU\n";
}

static void TestMaterialColorSpace(IRenderDevice* Device, IDeviceContext* Context, IEngineFactory* Factory, const std::filesystem::path& Temp)
{
    // 2x2 RGBA8 PNGs: uniform 128; alternating black/white columns, with alpha 128 throughout.
    const Bytes  Gray    = {137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13, 73, 72, 68, 82, 0, 0, 0, 2, 0, 0, 0, 2, 8, 6, 0, 0, 0, 114, 182, 13, 36, 0, 0, 0, 14, 73, 68, 65, 84, 120, 156, 99, 104, 128, 2, 6, 24, 3, 0, 72, 18, 8, 1, 79, 247, 104, 84, 0, 0, 0, 0, 73, 69, 78, 68, 174, 66, 96, 130};
    const Bytes  Pattern = {137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13, 73, 72, 68, 82, 0, 0, 0, 2, 0, 0, 0, 2, 8, 6, 0, 0, 0, 114, 182, 13, 36, 0, 0, 0, 20, 73, 68, 65, 84, 120, 156, 99, 96, 96, 96, 104, 248, 255, 255, 127, 3, 3, 140, 1, 0, 59, 229, 7, 251, 151, 209, 166, 103, 0, 0, 0, 0, 73, 69, 78, 68, 174, 66, 96, 130};
    MemorySource Memory;
    Memory.Root                       = (Temp / "RTXPTColorSpace-memory").string();
    Memory.Files                      = MakeSceneFiles();
    auto Model                        = nlohmann::json::parse(Memory.Files[ModelFile]);
    Model["images"]                   = {{{"uri", "gray.png"}}, {{"uri", "pattern.png"}}};
    Model["textures"]                 = {{{"source", 0}}, {{"source", 1}}};
    Model["materials"]                = nlohmann::json::array();
    constexpr Uint32 FixtureMaterials = 4;
    constexpr Uint32 PatternMaterial  = 1; // The only material that samples the black/white pattern.
    for (Uint32 i = 0; i < FixtureMaterials; ++i)
    {
        const Uint32 Texture = i == PatternMaterial ? 1 : 0;
        Model["materials"].push_back({{"name", "color" + std::to_string(i)},
                                      {"pbrMetallicRoughness", {{"baseColorTexture", {{"index", Texture}}}, {"metallicRoughnessTexture", {{"index", Texture}}}, {"baseColorFactor", {0.5, 0.25, 0.125, 0.5}}, {"metallicFactor", 0.75}, {"roughnessFactor", 0.25}}},
                                      {"emissiveTexture", {{"index", Texture}}},
                                      {"emissiveFactor", {0.5, 0.25, 0.125}}});
    }
    Memory.Files[ModelFile]                        = ToBytes(Model.dump());
    Memory.Files["gray.png"]                       = Gray;
    Memory.Files["pattern.png"]                    = Pattern;
    Memory.Files["external-color.png"]             = Gray;
    Memory.Files["external-data.png"]              = Gray;
    Memory.Files["Materials/color2.material.json"] = ToBytes(R"({"BaseTexture":{"path":"external-color.png","sRGB":true},"EmissiveTexture":{"path":"external-color.png","sRGB":true},"BaseOrDiffuseColor":[0.5,0.25,0.125],"Opacity":0.5,"EmissiveColor":[0.5,0.25,0.125]})");
    Memory.Files["Materials/color3.material.json"] = ToBytes(R"({"BaseTexture":{"path":"external-data.png","sRGB":false},"EmissiveTexture":{"path":"external-data.png","sRGB":false},"BaseOrDiffuseColor":[0.5,0.25,0.125],"Opacity":0.5,"EmissiveColor":[0.5,0.25,0.125]})");
    RTXPTSceneLoadOptions Options;
    Options.RayTracing = false;
    Options.FileSource = Memory.Source();
    RTXPTScene Scene;
    Require(Scene.LoadScene(Device, Context, Memory.Root, SceneFile, Options), "color scene load");
    // Distinct velocities in every component catch a layer read from the wrong vector or half.
    const float2 ScrollVelocities[kMaxNormalScrollLayers] = {{0.5f, -0.25f}, {0.125f, 0.75f}, {-1.5f, 2.0f}, {3.0f, -0.0625f}};
    const auto   AddScrollLayers                          = [&](const RTXPTModelAsset&, Uint32 MaterialIndex, MaterialPTData& Data) {
        if (MaterialIndex != PatternMaterial)
            return;
        Data.normalScrollLayerCount = kMaxNormalScrollLayers;
        for (Uint32 Layer = 0; Layer < kMaxNormalScrollLayers; ++Layer)
            SetNormalScrollVelocity(Data, Layer, ScrollVelocities[Layer]);
    };
    RTXPTMaterials Materials;
    Require(Materials.Upload(Device, Context, Scene.GetSceneGraphData(), Memory.Root, Options.FileSource, AddScrollLayers), "color material upload");
    constexpr Uint32 ExpectedBindings = 6; // Two glTF images, each with color/data views, plus two external textures.
    Require(Materials.GetTextureCount() == ExpectedBindings, "reuse bindings for repeated color/data uses");
    const auto      Samples     = SampleColorMaterials(Device, Context, Factory, Materials, false);
    const auto      Triangles   = SampleColorMaterials(Device, Context, Factory, Materials, true);
    constexpr float LinearGray  = 0.2158605f;
    constexpr float EncodedGray = 128.0f / 255.0f;
    constexpr float Tolerance   = 0.006f; // Includes RGBA8 mip quantization and hardware sRGB approximation.
    const auto      Near        = [Tolerance](float Expected, float Actual, const std::string& Label) {
        Require(std::abs(Expected - Actual) < Tolerance, Label + ": expected " + std::to_string(Expected) + ", got " + std::to_string(Actual));
    };
    for (Uint32 i = 0; i < FixtureMaterials; ++i)
    {
        const float Color = i == PatternMaterial ? 0.5f : i == 3 ? EncodedGray : LinearGray;
        const float Data  = i == PatternMaterial ? 0.5f : EncodedGray;
        const auto* S     = &Samples[i * ColorSamplesPerMaterial];
        Near(Color * 0.5f, S[0].x, "base color " + std::to_string(i));
        Near(Color * 0.25f, S[0].y, "base color green");
        Near(Color * 0.125f, S[0].z, "base color blue");
        Near(EncodedGray * 0.5f, S[0].w, "linear alpha");
        Near(Color * 0.5f, S[1].x, "surface emission");
        Near(Color * 0.25f, S[1].y, "surface emission green");
        Near(Color * 0.125f, S[1].z, "surface emission blue");
        Near(Color * 0.5f, Triangles[i].x, "triangle emission mip");
        Near(Color * 0.25f, Triangles[i].y, "triangle emission green");
        Near(Color * 0.125f, Triangles[i].z, "triangle emission blue");
        Near(Data, S[2].x, "linear data");
        Near(Color, S[3].x, "color mip");
        Near(EncodedGray, S[3].w, "color mip alpha");
        Near(Data, S[4].x, "data mip");
        if (i == PatternMaterial)
        {
            Near(1.0f, S[6].z, "neutral normal at the filtered mip");
            Near(0.25f, S[6].w, "filtered color at a black texel");
            Near(0.0f, S[7].x, "collapsed triangle falls back to level zero");
            // At grazing incidence the short axis keeps the cone width and the long axis stretches by
            // 1 / minIncidentCosine. Keep in sync with ComputeMaterialFootprint in MaterialTextureFootprint.hlsli.
            constexpr float GrazingStretch          = 1e4f;
            constexpr float GrazingRelativeAccuracy = 1e-3f;
            Require(IsFinite(S[8]), "finite grazing gradients");
            Near(0.0f, S[8].x, "grazing short axis has no U extent");
            Near(1.0f, S[8].y, "grazing short axis keeps the cone width");
            Require(std::abs(GrazingStretch - S[8].z) < GrazingStretch * GrazingRelativeAccuracy, "grazing long axis stretches by the incidence limit");
            Near(0.0f, S[8].w, "grazing long axis has no V extent");
            Near(0.0f, S[9].x, "negative LOD bias returns to level zero");
            Near(1.0f, S[9].y, "transmission applies its UV transform");
            Near(0.0f, S[10].x, "same SRV, wrap sampler");
            Near(0.5f, S[11].x, "same SRV, clamp sampler with base color factor");
            Near(0.5f, Triangles[i].w, "triangle uses emissive sampler");
            Near(1.0f, S[12].x, "transmission clamps");
            Near(0.0f, S[12].y, "thickness wraps");
            Near(0.0f, S[12].z, "transmission wraps");
            Near(1.0f, S[12].w, "thickness clamps");
            Require(IsFinite(S[13]) && IsFinite(S[14]), "finite shading normals");
            constexpr float MinCosTheta = 1e-6f; // kMinCosTheta in BxDF.hlsli.
            Require(S[13].x >= MinCosTheta, "shading normal faces the viewer for BSDF evaluation");
            Require(S[13].y > 0 && S[13].w < 0, "corrected normal stays above the face and retains its tilt");
            Near(1.0f, S[13].z, "unit shading normal");
            Near(0.0f, S[14].x, "valid normal x unchanged");
            Near(0.0f, S[14].y, "valid normal y unchanged");
            Near(0.0f, S[14].z, "valid normal z unchanged");
            Near(1.0f, S[14].w, "opposite mapped normal falls back to the face");
            std::cout << "PASS: one SRV, non-uniform sampler indices, wrap=" << S[10].x << ", clamp=" << S[11].x << '\n';

            MaterialPTData GPUScrollLayers;
            GPUScrollLayers.normalScrollVelocities[0] = S[15];
            GPUScrollLayers.normalScrollVelocities[1] = S[16];
            for (Uint32 Layer = 0; Layer < kMaxNormalScrollLayers; ++Layer)
            {
                const float2 Velocity = GetNormalScrollVelocity(GPUScrollLayers, Layer);
                Near(ScrollVelocities[Layer].x, Velocity.x, "GPU reads the U velocity of layer " + std::to_string(Layer));
                Near(ScrollVelocities[Layer].y, Velocity.y, "GPU reads the V velocity of layer " + std::to_string(Layer));
            }
            Near(static_cast<float>(kMaxNormalScrollLayers), S[19].x, "GPU reads the scroll layer count");
            const float Diagonal = 1.0f / std::sqrt(3.0f);
            Near(-Diagonal, S[17].x, "a normal map without layers stays at rest");
            Near(Diagonal, S[17].y, "one layer scrolls half a repeat in one second");
            Near(-Diagonal, S[17].z, "one layer scrolls a whole repeat in two seconds");
            Near(Diagonal, S[17].w, "a positive velocity scrolls toward greater U");
            Near(1.0f, S[18].x, "two layers average to the neutral normal");
            Near(-Diagonal, S[18].y, "three layers average to a third white");
            Near(1.0f, S[18].z, "the third and fourth layers scroll with their own velocities");
            Near(1.0f, S[20].x, "the uploaded normal map scrolls");
            Near(0.0f, S[20].y, "a normal map without velocities does not scroll");
            Near(0.0f, S[20].z, "a normal map of scale zero does not scroll");
            std::cout << "PASS: scrolling normal map layers\n";
        }
        // External material factors are independently authored and covered by the file-source test.
        if (i < 2)
        {
            Near(Data * 0.75f, S[5].x, "metallic factor");
            Near(Data * 0.25f, S[5].y, "roughness factor");
        }
    }
    std::cout << "PASS: glTF color/data reuse, sRGB filtering/mips, alpha, emission and external textures\n";
}
