#include "../src/loader.h"

#include <cassert>
#include <cstdint>
#include <cstdio>

int main() {
    // Bit 17 = BTI, bit 18 = MTE, bit 1 = SVE2, bit 22 = MTE3, bit 2 = SVEAES
    const uintptr_t preserve = (static_cast<uintptr_t>(1) << 1) |
                               (static_cast<uintptr_t>(1) << 2) |
                               (static_cast<uintptr_t>(1) << 17);
    const uintptr_t with_mte = preserve | smtrt::LOADER_HWCAP2_MTE | smtrt::LOADER_HWCAP2_MTE3;
    const uintptr_t sanitized = smtrt::loader_sanitize_hwcap2(with_mte);

#if defined(__aarch64__)
    assert((sanitized & smtrt::LOADER_HWCAP2_MTE) == 0);
    assert((sanitized & smtrt::LOADER_HWCAP2_MTE3) == 0);
    assert((sanitized & preserve) == preserve);
    assert(sanitized == preserve);
    assert(smtrt::loader_sanitize_hwcap2(0) == 0);
    printf("PASS test_loader_mte (aarch64): in=0x%lx out=0x%lx\n",
           static_cast<unsigned long>(with_mte), static_cast<unsigned long>(sanitized));
#else
    assert(sanitized == with_mte);
    printf("PASS test_loader_mte (non-aarch64 passthrough): 0x%lx\n",
           static_cast<unsigned long>(sanitized));
#endif
    return 0;
}
