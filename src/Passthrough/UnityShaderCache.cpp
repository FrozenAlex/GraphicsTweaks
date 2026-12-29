#include "Passthrough/UnityShaderCache.hpp"

#include <link.h>
#include <string_view>

namespace GraphicsTweaks::Passthrough::UnityShaderCache {
void* FindLoader() {
    void* result = nullptr;
    dl_iterate_phdr([](dl_phdr_info* module, std::size_t, void* out) {
        if (!module->dlpi_name) return 0;
        std::string_view name = module->dlpi_name;
        if (name != "libunity.so" && !name.ends_with("/libunity.so")) return 0;
        // Verify the entire instruction window lies in one readable executable
        // segment before touching memory, even for an unfamiliar Unity build.
        for (std::size_t i = 0; i < module->dlpi_phnum; ++i) {
            const auto& segment = module->dlpi_phdr[i];
            if (segment.p_type != PT_LOAD || (segment.p_flags & (PF_R | PF_X)) != (PF_R | PF_X) ||
                segment.p_vaddr > loaderRva || segment.p_filesz < signatureSize ||
                loaderRva - segment.p_vaddr > segment.p_filesz - signatureSize) continue;
            auto code = reinterpret_cast<std::byte*>(module->dlpi_addr + loaderRva);
            if (Matches({code, signatureSize})) *static_cast<void**>(out) = code;
            break;
        }
        return 1;
    }, &result);
    return result;
}
}
