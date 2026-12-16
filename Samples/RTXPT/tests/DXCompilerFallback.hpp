// Copyright 2026 Diligent Graphics LLC. Licensed under Apache-2.0.
// When the DX compiler is not loaded, Diligent compiles a shader that asks for DXC with FXC (D3D12) or GLSLang (Vulkan)
// instead and only warns, with this text (ShaderD3DBase.cpp, ShaderVkImpl.cpp). The path tracer always compiles with
// DXC, so the message callbacks of the tests count the warning as an error: a test must not pass on another compiler.
#pragma once

#include <cstring>

inline bool IsDXCompilerFallbackMessage(const char* Message)
{
    return Message != nullptr && std::strstr(Message, "Using default shader compiler") != nullptr;
}
