#!/usr/bin/env bash
set -euo pipefail

CXX_BIN="${CXX:-}"
if [ -z "$CXX_BIN" ]; then
  for candidate in clang++ g++ c++; do
    if command -v "$candidate" >/dev/null 2>&1; then
      CXX_BIN="$candidate"
      break
    fi
  done
fi

if [ -z "$CXX_BIN" ]; then
  echo "ERROR: no C++ compiler found (checked clang++, g++, c++)" >&2
  exit 1
fi

scratch=$(mktemp -d "${TMPDIR:-/tmp}/shizuku-prot-check.XXXXXX")
trap 'rm -rf "$scratch"' EXIT

base='
#include <cstdint>
#include "shizuku/object_bounds.hpp"
struct f {};
struct w { uint32_t rbar = 0, rlar = 0; };
struct cf { static constexpr bool HAS_STACK_WINDOW = false; };
struct ct { static constexpr bool HAS_STACK_WINDOW = true; };
struct ok_unprot {
  using context_t = cf;
  using exception_frame_t = f;
  static constexpr bool REBUILDS_UNPRIVILEGED_RESUME_FRAME = false;
  static constexpr bool HAS_OBJECT_PROTECTION = false;
  static constexpr uint32_t PROTECTION_GRANULE_BYTES = 0u;
  static constexpr bool HAS_OBJECT_CODE_RANGE = false;
  static constexpr bool HAS_OBJECT_USER_ENTRY = false;
  static constexpr shizuku::grant_access GRANT_ACCESS = shizuku::grant_access::NONE;
  static constexpr bool GRANT_ROUNDS_OUTWARD = false;
  static constexpr bool GRANT_CLEARED_BY_RESUME_FRAME = false;
  static constexpr bool OBJECT_WINDOW_AT_RESUME = false;
  static constexpr bool HAS_STACK_WINDOW = false;
  static constexpr uintptr_t STACK_WINDOW_ALIGN = 8u;
  static constexpr bool RESTRICT_UNPRIVILEGED_CREATE = false;
  static constexpr bool CHECKS_USER_POINTERS = false;
  static constexpr bool HAS_SUPERVISOR_PROBE_ADDRESS = false;
};
struct ok_prot {
  using context_t = cf;
  using exception_frame_t = f;
  static constexpr bool REBUILDS_UNPRIVILEGED_RESUME_FRAME = false;
  static constexpr bool HAS_OBJECT_PROTECTION = true;
  static constexpr uint32_t PROTECTION_GRANULE_BYTES = 32u;
  static constexpr bool HAS_OBJECT_CODE_RANGE = false;
  static constexpr bool HAS_OBJECT_USER_ENTRY = false;
  static constexpr shizuku::grant_access GRANT_ACCESS = shizuku::grant_access::READ_ONLY;
  static constexpr bool GRANT_ROUNDS_OUTWARD = false;
  static constexpr bool GRANT_CLEARED_BY_RESUME_FRAME = false;
  static constexpr bool OBJECT_WINDOW_AT_RESUME = false;
  static constexpr bool HAS_STACK_WINDOW = false;
  static constexpr uintptr_t STACK_WINDOW_ALIGN = 32u;
  static constexpr bool RESTRICT_UNPRIVILEGED_CREATE = false;
  static constexpr bool CHECKS_USER_POINTERS = false;
  static constexpr bool HAS_SUPERVISOR_PROBE_ADDRESS = false;
  static w encode_stack_window(uintptr_t, uintptr_t) { return {}; }
  using protection_image = int;
  static constexpr int EMPTY_IMAGE = 0;
  static bool encode_object_image(const shizuku::object_bounds &, int &) { return true; }
  static void write_object_image(const int &, uint32_t) {}
  static bool mmio_permitted(const shizuku::address_range &) { return true; }
  static void switch_callee_protection(context_t &, exception_frame_t &, uint32_t, bool) {}
  static void switch_caller_protection(uint32_t) {}
};
'

# Positive sanity check: valid declarations compile.
printf '%s\ntemplate struct shizuku::protection_check<ok_unprot, false>;\ntemplate struct shizuku::protection_check<ok_prot, true>;\n' "$base" > "$scratch/ok.cpp"
"$CXX_BIN" -std=c++20 -Iinternal_headers -c "$scratch/ok.cpp" -o "$scratch/ok.o"

expect_fail() {
  local name="$1"
  local body="$2"
  local expected="$3"
  printf '%s\n%s\n' "$base" "$body" > "$scratch/$name.cpp"
  if "$CXX_BIN" -std=c++20 -Iinternal_headers -c "$scratch/$name.cpp" -o "$scratch/$name.o" 2>"$scratch/$name.log"; then
    echo "ERROR: $name unexpectedly compiled" >&2
    exit 1
  fi
  if ! grep -q "$expected" "$scratch/$name.log"; then
    echo "ERROR: $name failed without expected diagnostic '$expected'" >&2
    cat "$scratch/$name.log" >&2
    exit 1
  fi
}

expect_fail missing_decl \
  'struct bad {}; template struct shizuku::protection_check<bad, false>;' \
  '能力を宣言し、有るなら関数も用意すること'

expect_fail missing_fn \
  'struct bad : ok_prot { static void switch_caller_protection() = delete; }; template struct shizuku::protection_check<bad, true>;' \
  '能力を宣言し、有るなら関数も用意すること'

expect_fail missing_image_fn \
  'struct bad : ok_prot { static void write_object_image() = delete; }; template struct shizuku::protection_check<bad, true>;' \
  '能力を宣言し、有るなら関数も用意すること'

expect_fail missing_rebuild_fn \
  'struct bad : ok_unprot { static constexpr bool REBUILDS_UNPRIVILEGED_RESUME_FRAME = true; }; template struct shizuku::protection_check<bad, false>;' \
  '能力を宣言し、有るなら関数も用意すること'

expect_fail required_mismatch \
  'template struct shizuku::protection_check<ok_unprot, true>;' \
  '製品の構成と arch の保護が食い違う'

expect_fail stack_without_prot \
  'struct bad : ok_unprot { using context_t = ct; static constexpr bool HAS_STACK_WINDOW = true; }; template struct shizuku::protection_check<bad, false>;' \
  'HAS_STACK_WINDOW は HAS_OBJECT_PROTECTION が必要'

expect_fail window_without_shape \
  'struct bad : ok_prot { using context_t = ct; static constexpr bool HAS_STACK_WINDOW = true; static void switch_callee_protection(context_t &, exception_frame_t &, uint32_t, bool) {} }; template struct shizuku::protection_check<bad, true>;' \
  'STACK_WINDOW_FIXED_BOTTOM を宣言すること'

expect_fail grant_none_with_prot \
  'struct bad : ok_prot { static constexpr shizuku::grant_access GRANT_ACCESS = shizuku::grant_access::NONE; }; template struct shizuku::protection_check<bad, true>;' \
  '保護ありの構成で GRANT_ACCESS == NONE は不可'

echo "PASS: protection_check rejected all invalid cases and accepted valid cases (compiler: $CXX_BIN)"
