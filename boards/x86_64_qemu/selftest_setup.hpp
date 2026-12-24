/* The objects stages D4 and D5 are built from, and who creates each of them.
 * The selftests and tests/x86_64_setup_authority_test.inc run the same list. */
#ifndef SHIZUKU_X86_64_SELFTEST_SETUP_HPP_
#define SHIZUKU_X86_64_SELFTEST_SETUP_HPP_

#include <cstdint>

#include "shizuku/object_api.hpp"
#include "shizuku/object_ids.hpp"

namespace shizuku::x86_64_selftest {

/* P is privileged and C is its unprivileged child. A is unprivileged and creates
 * its own unprivileged child B. */
struct object_set {
  uint32_t p, a, b, c;
};

/* An unprivileged object may not replace (handler.cpp create_object), so B is an
 * id nothing has created before, different in each stage. The table is full
 * (object_id::count == OBJECT_COUNT), so B borrows the two ids of the ARMv8-M
 * FPCA test, which is not in the x86_64 image. */
inline constexpr object_set kD4Objects{object_id::win_a, object_id::worker,
                                       object_id::fpr_caller, object_id::win_b};
inline constexpr object_set kD5Objects{object_id::win_a, object_id::worker,
                                       object_id::fpr_callee, object_id::win_b};

inline constexpr uint32_t kBySelftest = UINT32_MAX;
inline constexpr uint32_t kSetupSteps = 4;

struct object_step {
  uint32_t creator, id;
  uintptr_t flags;
};

constexpr object_step setup_step(const object_set& o, uintptr_t index) {
  switch (index) {
    case 0: return {kBySelftest, o.p, OBJECT_REPLACE};
    case 1: return {kBySelftest, o.a, OBJECT_UNPRIVILEGED | OBJECT_REPLACE};
    case 2: return {o.p, o.c, OBJECT_UNPRIVILEGED | OBJECT_REPLACE};
    default: return {o.a, o.b, OBJECT_UNPRIVILEGED};
  }
}

}  // namespace shizuku::x86_64_selftest

#endif
