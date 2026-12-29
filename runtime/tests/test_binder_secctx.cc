#include "../src/arena.h"
#include "../src/binder.h"

#include <cassert>
#include <cstdint>
#include <cstdio>

int main() {
    // Regression test: zero-payload transaction at slice offset 0 with TXN_SECURITY_CTX
    // produces secctx_offset == 0, which MUST be recognized as valid (NOT missing).
    uint32_t off0 = smtrt::binder_compute_secctx_offset(true, 0, 0, 0, 0);
    assert(off0 == 0);
    assert(off0 != smtrt::BINDER_SECCTX_NONE);
    assert(smtrt::binder_work_uses_secctx(smtrt::BW_TRANSACTION, smtrt::BW_TRANSACTION, off0));

    // Replies never carry BR_TRANSACTION_SEC_CTX even if offset is 0.
    assert(!smtrt::binder_work_uses_secctx(smtrt::BW_REPLY, smtrt::BW_TRANSACTION, off0));

    // Non-secctx transactions receive BINDER_SECCTX_NONE sentinel.
    uint32_t none = smtrt::binder_compute_secctx_offset(false, 0, 0, 0, 0);
    assert(none == smtrt::BINDER_SECCTX_NONE);
    assert(!smtrt::binder_work_uses_secctx(smtrt::BW_TRANSACTION, smtrt::BW_TRANSACTION, none));

    // Non-zero payload + offsets.
    uint32_t off_nz = smtrt::binder_compute_secctx_offset(true, 64, 32, 8, 16);
    assert(off_nz == 120);
    assert(smtrt::binder_work_uses_secctx(smtrt::BW_TRANSACTION, smtrt::BW_TRANSACTION, off_nz));

    printf("PASS test_binder_secctx: off0=%u none=0x%x off_nz=%u\n", off0, none, off_nz);
    return 0;
}
