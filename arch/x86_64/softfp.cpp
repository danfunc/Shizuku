#include <stdint.h>

/* Minimal integer-only IEEE-754 binary32 software float helpers for
 * -mgeneral-regs-only builds (used by call_ladder's volatile float probe).
 * Under -mgeneral-regs-only, clang passes and returns binary32 values in GPRs
 * (%edi, %esi -> %eax) with the raw IEEE-754 bit representation. */
namespace {

constexpr uint32_t kSignMask = 0x80000000u;
constexpr uint32_t kExpMask = 0x7F800000u;
constexpr uint32_t kFracMask = 0x007FFFFFu;
constexpr uint32_t kHiddenBit = 0x00800000u;
constexpr uint32_t kQNaN = 0x7FC00000u;

inline bool is_nan_bits(uint32_t bits) {
  return (bits & kExpMask) == kExpMask && (bits & kFracMask) != 0;
}

inline bool is_inf_bits(uint32_t bits) {
  return (bits & kExpMask) == kExpMask && (bits & kFracMask) == 0;
}

inline bool is_zero_bits(uint32_t bits) {
  return (bits & ~kSignMask) == 0;
}

inline uint32_t pack_f32_rounded(uint32_t sign, int32_t exp, uint64_t sig, int guard_shift) {
  if (sig == 0) {
    return sign;
  }
  /* Normalize so top bit sits at position (23 + guard_shift). */
  const int target_bit = 23 + guard_shift;
  while (sig >= (UINT64_C(1) << (target_bit + 1))) {
    const uint64_t sticky = sig & 1u;
    sig = (sig >> 1) | sticky;
    ++exp;
  }
  while (sig != 0 && sig < (UINT64_C(1) << target_bit) && exp > -126) {
    sig <<= 1;
    --exp;
  }

  /* Handle subnormal range. */
  if (exp < -126) {
    const int shift = -126 - exp;
    if (shift >= 64) {
      return sign;
    }
    uint64_t sticky = 0;
    for (int i = 0; i < shift; ++i) {
      sticky |= (sig & 1u);
      sig >>= 1;
    }
    sig |= sticky;
    exp = -127;
  }

  uint64_t rounded = sig >> guard_shift;
  const uint64_t rem_mask = (UINT64_C(1) << guard_shift) - 1u;
  const uint64_t rem = sig & rem_mask;
  const uint64_t half = UINT64_C(1) << (guard_shift - 1);
  if (rem > half || (rem == half && (rounded & 1u) != 0)) {
    ++rounded;
    if (exp == -127 && rounded >= kHiddenBit) {
      exp = -126;
    } else if (rounded >= (kHiddenBit << 1)) {
      rounded >>= 1;
      ++exp;
    }
  }

  if (exp > 127) {
    return sign | kExpMask;
  }
  if (exp == -127) {
    return sign | static_cast<uint32_t>(rounded & kFracMask);
  }
  return sign | (static_cast<uint32_t>(exp + 127) << 23) |
         static_cast<uint32_t>(rounded & kFracMask);
}

uint32_t add_f32_bits(uint32_t a, uint32_t b) {
  if (is_nan_bits(a) || is_nan_bits(b)) {
    return kQNaN;
  }
  const uint32_t sign_a = a & kSignMask;
  const uint32_t sign_b = b & kSignMask;
  if (is_inf_bits(a)) {
    if (is_inf_bits(b) && sign_a != sign_b) {
      return kQNaN;
    }
    return a;
  }
  if (is_inf_bits(b)) {
    return b;
  }
  if (is_zero_bits(a)) {
    return is_zero_bits(b) ? (sign_a & sign_b) : b;
  }
  if (is_zero_bits(b)) {
    return a;
  }

  int32_t exp_a = static_cast<int32_t>((a & kExpMask) >> 23) - 127;
  int32_t exp_b = static_cast<int32_t>((b & kExpMask) >> 23) - 127;
  uint64_t sig_a = a & kFracMask;
  uint64_t sig_b = b & kFracMask;
  if (exp_a == -127) {
    exp_a = -126;
  } else {
    sig_a |= kHiddenBit;
  }
  if (exp_b == -127) {
    exp_b = -126;
  } else {
    sig_b |= kHiddenBit;
  }

  constexpr int kGuard = 3;
  sig_a <<= kGuard;
  sig_b <<= kGuard;

  if (exp_a < exp_b) {
    const int diff = exp_b - exp_a;
    if (diff >= 64) {
      sig_a = 1;
    } else {
      uint64_t sticky = (sig_a & ((UINT64_C(1) << diff) - 1u)) != 0 ? 1u : 0u;
      sig_a = (sig_a >> diff) | sticky;
    }
    exp_a = exp_b;
  } else if (exp_b < exp_a) {
    const int diff = exp_a - exp_b;
    if (diff >= 64) {
      sig_b = 1;
    } else {
      uint64_t sticky = (sig_b & ((UINT64_C(1) << diff) - 1u)) != 0 ? 1u : 0u;
      sig_b = (sig_b >> diff) | sticky;
    }
  }

  uint32_t sign_r = sign_a;
  uint64_t sig_r = 0;
  if (sign_a == sign_b) {
    sig_r = sig_a + sig_b;
  } else if (sig_a >= sig_b) {
    sig_r = sig_a - sig_b;
    sign_r = (sig_r == 0) ? 0u : sign_a;
  } else {
    sig_r = sig_b - sig_a;
    sign_r = sign_b;
  }
  return pack_f32_rounded(sign_r, exp_a, sig_r, kGuard);
}

int32_t cmp_f32_bits(uint32_t a, uint32_t b, int32_t nan_result) {
  if (is_nan_bits(a) || is_nan_bits(b)) {
    return nan_result;
  }
  if (is_zero_bits(a) && is_zero_bits(b)) {
    return 0;
  }
  if (a == b) {
    return 0;
  }
  const bool neg_a = (a & kSignMask) != 0;
  const bool neg_b = (b & kSignMask) != 0;
  if (neg_a != neg_b) {
    return neg_a ? -1 : 1;
  }
  const uint32_t mag_a = a & ~kSignMask;
  const uint32_t mag_b = b & ~kSignMask;
  if (mag_a < mag_b) {
    return neg_a ? 1 : -1;
  }
  return neg_a ? -1 : 1;
}

}  // namespace

extern "C" {

uint32_t __addsf3(uint32_t a, uint32_t b) {
  return add_f32_bits(a, b);
}

uint32_t __subsf3(uint32_t a, uint32_t b) {
  return add_f32_bits(a, b ^ kSignMask);
}

uint32_t __mulsf3(uint32_t a, uint32_t b) {
  const uint32_t sign = (a ^ b) & kSignMask;
  if (is_nan_bits(a) || is_nan_bits(b)) {
    return kQNaN;
  }
  if ((is_inf_bits(a) && is_zero_bits(b)) ||
      (is_zero_bits(a) && is_inf_bits(b))) {
    return kQNaN;
  }
  if (is_inf_bits(a) || is_inf_bits(b)) {
    return sign | kExpMask;
  }
  if (is_zero_bits(a) || is_zero_bits(b)) {
    return sign;
  }

  int32_t exp_a = static_cast<int32_t>((a & kExpMask) >> 23) - 127;
  int32_t exp_b = static_cast<int32_t>((b & kExpMask) >> 23) - 127;
  uint64_t sig_a = a & kFracMask;
  uint64_t sig_b = b & kFracMask;
  if (exp_a == -127) {
    exp_a = -126;
  } else {
    sig_a |= kHiddenBit;
  }
  if (exp_b == -127) {
    exp_b = -126;
  } else {
    sig_b |= kHiddenBit;
  }

  /* Product of two 24-bit significands fits in 48 bits -> guard_shift = 23. */
  const uint64_t prod = sig_a * sig_b;
  return pack_f32_rounded(sign, exp_a + exp_b, prod, 23);
}

int32_t __eqsf2(uint32_t a, uint32_t b) {
  return cmp_f32_bits(a, b, 1);
}

int32_t __nesf2(uint32_t a, uint32_t b) {
  return cmp_f32_bits(a, b, 1);
}

uint64_t __fixunssfdi(uint32_t a) {
  if (is_nan_bits(a) || (a & kSignMask) != 0 || is_zero_bits(a)) {
    return 0;
  }
  const int32_t exp = static_cast<int32_t>((a & kExpMask) >> 23) - 127;
  if (exp < 0) {
    return 0;
  }
  if (exp >= 64) {
    return UINT64_MAX;
  }
  const uint64_t sig = (a & kFracMask) | kHiddenBit;
  if (exp >= 23) {
    return sig << (exp - 23);
  }
  return sig >> (23 - exp);
}

uint32_t __fixunssfsi(uint32_t a) {
  const uint64_t v = __fixunssfdi(a);
  return v > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(v);
}

}  // extern "C"
