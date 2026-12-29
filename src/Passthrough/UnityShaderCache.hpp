#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

namespace GraphicsTweaks::Passthrough::UnityShaderCache {
// 1.47.0_38915, Quest libunity.so build ID 6c4978fde97204f9. Match the
// filename argument, cache header layout, GLES program upload and result.
// A different binary can always use the separate MainEffect alpha pass.
inline constexpr std::uintptr_t loaderRva = 0xefa7bc;
inline constexpr std::size_t signatureSize = 0x2a4;
inline bool Matches(std::span<const std::byte> code) {
    if (code.size() < signatureSize) return false;
    struct Word { std::size_t offset; std::uint32_t value; };
    constexpr Word expected[] = {
        {0x000, 0xd10343ff}, {0x004, 0xf9003bfe}, {0x008, 0xa9086ffc}, {0x00c, 0xa90967fa},
        {0x03c, 0xaa0303e0}, // mov x0, x3 (filename)
        {0x064, 0x941fd504}, // bl fopen
        {0x088, 0x2a1f03f4}, // failed open returns false
        {0x0fc, 0x51003328}, {0x108, 0x91003348}, // 12-byte header
        {0x20c, 0x5290ffc0}, {0x23c, 0x5290ffe0}, // GLES binary format queries
        {0x26c, 0xf9410e89}, {0x278, 0xd63f0120}, // glProgramBinary
        {0x288, 0x52917041}, // GL_LINK_STATUS
        {0x29c, 0x52800034}, {0x2a0, 0xb9000276}, // success and program output
    };
    for (const auto [offset, value] : expected) {
        if (std::memcmp(code.data() + offset, &value, sizeof(value)) != 0) return false;
    }
    return true;
}

void* FindLoader();
}
