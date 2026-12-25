#!/usr/bin/env bash
set -euo pipefail

usage() {
    cat <<'EOF'
Usage: boot_test.sh [options]
  --efi <path>         Path to BOOTX64.EFI
  --kernel <path>      Path to kernel.elf
  --expect <line>           Required pass line in COM1 log (default: SHIZUKU_STAGE_A_PASS)
  --cpu <model>             QEMU CPU model (default: qemu64)
  --icount <spec>           QEMU -icount spec (default: shift=0)
  --expect-st-total <N>     Expected self-test count in [ST] summary (default: 11)
  --expect-kst-passed <N>   Expected kernel self-test count in [KST] summary (default: 282)
  --expect-kst-skipped <N>  Expected skipped kernel self-test count in [KST] summary (default: 9)
  --omit-kernel             Do not copy kernel.elf into the ESP (negative test)
  --log-file <path>         Write QEMU serial output to this path
EOF
}

EFI_PATH=""
KERNEL_PATH=""
EXPECTED_PASS_LINE="${EXPECTED_PASS_LINE:-SHIZUKU_STAGE_A_PASS}"
EXPECTED_EXIT_CODE="${EXPECTED_EXIT_CODE:-33}"
EXPECTED_ST_TOTAL="${EXPECTED_ST_TOTAL:-11}"
EXPECTED_KST_PASSED="${EXPECTED_KST_PASSED:-282}"
EXPECTED_KST_SKIPPED="${EXPECTED_KST_SKIPPED:-9}"
EXPECTED_D1_PASSED="${EXPECTED_D1_PASSED:-22}"
EXPECTED_D2_PASSED="${EXPECTED_D2_PASSED:-20}"
EXPECTED_D3_PASSED="${EXPECTED_D3_PASSED:-41}"
EXPECTED_D4_PASSED="${EXPECTED_D4_PASSED:-19}"
EXPECTED_D5_PASSED="${EXPECTED_D5_PASSED:-20}"
EXPECTED_D6_PASSED="${EXPECTED_D6_PASSED:-9}"
QEMU_CPU="${QEMU_CPU:-qemu64}"
QEMU_ICOUNT="${QEMU_ICOUNT:-shift=0}"
OMIT_KERNEL="${OMIT_KERNEL:-0}"
QEMU_TIMEOUT="${QEMU_TIMEOUT:-30}"
SERIAL_LOG="${SERIAL_LOG_OUT:-}"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --efi)
            EFI_PATH="$2"
            shift 2
            ;;
        --kernel)
            KERNEL_PATH="$2"
            shift 2
            ;;
        --expect)
            EXPECTED_PASS_LINE="$2"
            shift 2
            ;;
        --cpu)
            QEMU_CPU="$2"
            shift 2
            ;;
        --icount)
            QEMU_ICOUNT="$2"
            shift 2
            ;;
        --expect-st-total)
            EXPECTED_ST_TOTAL="$2"
            shift 2
            ;;
        --expect-kst-passed)
            EXPECTED_KST_PASSED="$2"
            shift 2
            ;;
        --expect-kst-skipped)
            EXPECTED_KST_SKIPPED="$2"
            shift 2
            ;;
        --omit-kernel)
            OMIT_KERNEL=1
            shift
            ;;
        --log-file)
            SERIAL_LOG="$2"
            shift 2
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "ERROR: unknown argument: $1" >&2
            usage >&2
            exit 2
            ;;
    esac
done

find_tool() {
    local env_val="$1"
    shift
    if [[ -n "${env_val}" ]]; then
        if [[ -x "${env_val}" ]]; then
            echo "${env_val}"
            return 0
        fi
        echo "ERROR: specified tool is not executable: ${env_val}" >&2
        return 1
    fi
    local cand
    for cand in "$@"; do
        if [[ "${cand}" == */* ]]; then
            if [[ -x "${cand}" ]]; then
                echo "${cand}"
                return 0
            fi
        else
            if command -v "${cand}" >/dev/null 2>&1; then
                command -v "${cand}"
                return 0
            fi
        fi
    done
    echo "ERROR: could not locate tool (tried: $*)" >&2
    return 1
}

find_file() {
    local env_val="$1"
    shift
    if [[ -n "${env_val}" ]]; then
        if [[ -r "${env_val}" ]]; then
            echo "${env_val}"
            return 0
        fi
        echo "ERROR: specified file is not readable: ${env_val}" >&2
        return 1
    fi
    local cand
    for cand in "$@"; do
        if [[ -r "${cand}" ]]; then
            echo "${cand}"
            return 0
        fi
    done
    echo "ERROR: could not locate file (tried: $*)" >&2
    return 1
}

QEMU_BIN="$(find_tool "${QEMU_BIN:-}" qemu-system-x86_64 /opt/homebrew/bin/qemu-system-x86_64 /usr/local/bin/qemu-system-x86_64 /usr/bin/qemu-system-x86_64)"
TIMEOUT_BIN="$(find_tool "${TIMEOUT_BIN:-}" timeout gtimeout /usr/bin/timeout /opt/homebrew/bin/gtimeout)"
OVMF_CODE="$(find_file "${OVMF_CODE:-}" /opt/homebrew/share/qemu/edk2-x86_64-code.fd /usr/local/share/qemu/edk2-x86_64-code.fd /usr/share/OVMF/OVMF_CODE.fd /usr/share/edk2/x64/OVMF_CODE.fd)"

resolve_artifact() {
    local explicit="$1"
    local runfile_rel="$2"
    local workspace_rel="$3"
    local label="$4"

    if [[ -n "${explicit}" ]]; then
        if [[ -r "${explicit}" ]]; then
            echo "${explicit}"
            return 0
        fi
        if [[ -n "${TEST_SRCDIR:-}" && -r "${TEST_SRCDIR}/_main/${explicit}" ]]; then
            echo "${TEST_SRCDIR}/_main/${explicit}"
            return 0
        fi
        echo "ERROR: ${label} not readable: ${explicit}" >&2
        return 1
    fi

    if [[ -n "${TEST_SRCDIR:-}" && -r "${TEST_SRCDIR}/_main/${runfile_rel}" ]]; then
        echo "${TEST_SRCDIR}/_main/${runfile_rel}"
        return 0
    fi
    if [[ -r "${workspace_rel}" ]]; then
        echo "${workspace_rel}"
        return 0
    fi
    echo "ERROR: ${label} not found. Run: bazel build --config=x86_64_qemu //boards/x86_64_qemu:images" >&2
    return 1
}

EFI_PATH="$(resolve_artifact "${EFI_PATH}" "boards/x86_64_qemu/uefi/BOOTX64.EFI" "bazel-bin/boards/x86_64_qemu/uefi/BOOTX64.EFI" "BOOTX64.EFI")"
if [[ "${OMIT_KERNEL}" != "1" ]]; then
    KERNEL_PATH="$(resolve_artifact "${KERNEL_PATH}" "boards/x86_64_qemu/kernel.elf" "bazel-bin/boards/x86_64_qemu/kernel.elf" "kernel.elf")"
fi

if [[ -z "${SERIAL_LOG}" ]]; then
    SERIAL_LOG="${TEST_UNDECLARED_OUTPUTS_DIR:-/tmp}/shizuku_x86_64_serial_$$.log"
fi
mkdir -p "$(dirname "${SERIAL_LOG}")"
rm -f "${SERIAL_LOG}"

ESP_DIR="$(mktemp -d "${TMPDIR:-/tmp}/shizuku_esp.XXXXXX")"
cleanup() {
    rm -rf "${ESP_DIR}"
}
trap cleanup EXIT

mkdir -p "${ESP_DIR}/EFI/BOOT"
cp "${EFI_PATH}" "${ESP_DIR}/EFI/BOOT/BOOTX64.EFI"
if [[ "${OMIT_KERNEL}" != "1" ]]; then
    cp "${KERNEL_PATH}" "${ESP_DIR}/kernel.elf"
fi

echo "Running QEMU boot test (cpu=${QEMU_CPU}, icount=${QEMU_ICOUNT}, timeout=${QEMU_TIMEOUT}s, log=${SERIAL_LOG}, omit_kernel=${OMIT_KERNEL})"
set +e
"${TIMEOUT_BIN}" "${QEMU_TIMEOUT}" "${QEMU_BIN}" \
    -machine q35 \
    -cpu "${QEMU_CPU}" \
    -icount "${QEMU_ICOUNT}" \
    -m 256M \
    -drive "if=pflash,format=raw,readonly=on,file=${OVMF_CODE}" \
    -drive "format=raw,file=fat:rw:${ESP_DIR}" \
    -device isa-debug-exit,iobase=0xf4,iosize=0x04 \
    -serial "file:${SERIAL_LOG}" \
    -display none \
    -no-reboot \
    -net none
QEMU_RC=$?
set -e

echo "QEMU_EXIT=${QEMU_RC} (expected=${EXPECTED_EXIT_CODE})"
echo "SERIAL_LOG=${SERIAL_LOG}"

FAILED=0

if [[ "${QEMU_RC}" -ne "${EXPECTED_EXIT_CODE}" ]]; then
    echo "FAIL: exit code mismatch (got ${QEMU_RC}, expected ${EXPECTED_EXIT_CODE})" >&2
    FAILED=1
fi

check_fixed() {
    local needle="$1"
    if [[ ! -f "${SERIAL_LOG}" ]] || ! grep -Fq -- "${needle}" "${SERIAL_LOG}"; then
        echo "FAIL: missing expected serial line: ${needle}" >&2
        FAILED=1
    fi
}

check_regex() {
    local pattern="$1"
    local desc="$2"
    if [[ ! -f "${SERIAL_LOG}" ]] || ! grep -Eq -- "${pattern}" "${SERIAL_LOG}"; then
        echo "FAIL: missing expected serial pattern (${desc}): ${pattern}" >&2
        FAILED=1
    fi
}

check_fixed "SHIZUKU x86_64 stage A booted"
check_fixed "boot_info: magic=ok version=1"
check_regex "usable_ram_bytes=[1-9][0-9]*" "non-zero usable RAM"
check_regex "acpi_rsdp: rev=[12] addr=0x[0-9a-fA-F]+" "valid ACPI RSDP"
check_fixed "${EXPECTED_PASS_LINE}"
check_fixed "SHIZUKU_STAGE_B_PASS"
check_fixed "[ST] total=${EXPECTED_ST_TOTAL} passed=${EXPECTED_ST_TOTAL} failed=0"

if [[ -f "${SERIAL_LOG}" ]] && grep -Fq -- "[ST] FAIL " "${SERIAL_LOG}"; then
    echo "FAIL: found [ST] FAIL line in serial log" >&2
    FAILED=1
fi

ST_PASS_COUNT=0
if [[ -f "${SERIAL_LOG}" ]]; then
    ST_PASS_COUNT="$(grep -Fc -- "[ST] PASS " "${SERIAL_LOG}" || true)"
fi
if [[ "${ST_PASS_COUNT}" -ne "${EXPECTED_ST_TOTAL}" ]]; then
    echo "FAIL: [ST] PASS count mismatch (got ${ST_PASS_COUNT}, expected ${EXPECTED_ST_TOTAL})" >&2
    FAILED=1
fi

check_regex "paging: .*nx=1 wp=1 smep=0 smap=0" "WP=1 NXE=1 SMEP=0 SMAP=0 policy"
check_fixed "[C3] PASS get_current_object err=0 val=1"
check_fixed "[C8] PASS preempt_callee_saved mismatch=0"
check_fixed "SHIZUKU_STAGE_C_PASS"
check_fixed "[KST] passed=${EXPECTED_KST_PASSED} failed=0 skipped=${EXPECTED_KST_SKIPPED}"

if [[ -f "${SERIAL_LOG}" ]] && grep -Fq -- "[SELFTEST] FAIL " "${SERIAL_LOG}"; then
    echo "FAIL: found [SELFTEST] FAIL line in serial log" >&2
    FAILED=1
fi

KST_PASS_COUNT=0
if [[ -f "${SERIAL_LOG}" ]]; then
    KST_PASS_COUNT="$(grep -Fc -- "[SELFTEST] PASS " "${SERIAL_LOG}" || true)"
fi
if [[ "${KST_PASS_COUNT}" -ne "${EXPECTED_KST_PASSED}" ]]; then
    echo "FAIL: [SELFTEST] PASS count mismatch (got ${KST_PASS_COUNT}, expected ${EXPECTED_KST_PASSED})" >&2
    FAILED=1
fi

if [[ -f "${SERIAL_LOG}" ]] && grep -Fq -- "[D1] FAIL " "${SERIAL_LOG}"; then
    echo "FAIL: found [D1] FAIL line in serial log" >&2
    FAILED=1
fi

D1_PASS_COUNT=0
if [[ -f "${SERIAL_LOG}" ]]; then
    D1_PASS_COUNT="$(grep -Fc -- "[D1] PASS " "${SERIAL_LOG}" || true)"
fi
if [[ "${D1_PASS_COUNT}" -ne "${EXPECTED_D1_PASSED}" ]]; then
    echo "FAIL: [D1] PASS count mismatch (got ${D1_PASS_COUNT}, expected ${EXPECTED_D1_PASSED})" >&2
    FAILED=1
fi

if [[ -f "${SERIAL_LOG}" ]] && grep -Fq -- "[D2] FAIL " "${SERIAL_LOG}"; then
    echo "FAIL: found [D2] FAIL line in serial log" >&2
    FAILED=1
fi

D2_PASS_COUNT=0
if [[ -f "${SERIAL_LOG}" ]]; then
    D2_PASS_COUNT="$(grep -Fc -- "[D2] PASS " "${SERIAL_LOG}" || true)"
fi
if [[ "${D2_PASS_COUNT}" -ne "${EXPECTED_D2_PASSED}" ]]; then
    echo "FAIL: [D2] PASS count mismatch (got ${D2_PASS_COUNT}, expected ${EXPECTED_D2_PASSED})" >&2
    FAILED=1
fi

if [[ -f "${SERIAL_LOG}" ]] && grep -Fq -- "[D3] FAIL " "${SERIAL_LOG}"; then
    echo "FAIL: found [D3] FAIL line in serial log" >&2
    FAILED=1
fi

D3_PASS_COUNT=0
if [[ -f "${SERIAL_LOG}" ]]; then
    D3_PASS_COUNT="$(grep -Fc -- "[D3] PASS " "${SERIAL_LOG}" || true)"
fi
if [[ "${D3_PASS_COUNT}" -ne "${EXPECTED_D3_PASSED}" ]]; then
    echo "FAIL: [D3] PASS count mismatch (got ${D3_PASS_COUNT}, expected ${EXPECTED_D3_PASSED})" >&2
    FAILED=1
fi

if [[ -f "${SERIAL_LOG}" ]] && grep -Fq -- "[D4] FAIL " "${SERIAL_LOG}"; then
    echo "FAIL: found [D4] FAIL line in serial log" >&2
    FAILED=1
fi

D4_PASS_COUNT=0
if [[ -f "${SERIAL_LOG}" ]]; then
    D4_PASS_COUNT="$(grep -Fc -- "[D4] PASS " "${SERIAL_LOG}" || true)"
fi
if [[ "${D4_PASS_COUNT}" -ne "${EXPECTED_D4_PASSED}" ]]; then
    echo "FAIL: [D4] PASS count mismatch (got ${D4_PASS_COUNT}, expected ${EXPECTED_D4_PASSED})" >&2
    FAILED=1
fi

if [[ -f "${SERIAL_LOG}" ]] && grep -Fq -- "[D5] FAIL " "${SERIAL_LOG}"; then
    echo "FAIL: found [D5] FAIL line in serial log" >&2
    FAILED=1
fi

D5_PASS_COUNT=0
if [[ -f "${SERIAL_LOG}" ]]; then
    D5_PASS_COUNT="$(grep -Fc -- "[D5] PASS " "${SERIAL_LOG}" || true)"
fi
if [[ "${D5_PASS_COUNT}" -ne "${EXPECTED_D5_PASSED}" ]]; then
    echo "FAIL: [D5] PASS count mismatch (got ${D5_PASS_COUNT}, expected ${EXPECTED_D5_PASSED})" >&2
    FAILED=1
fi

if [[ -f "${SERIAL_LOG}" ]] && grep -Fq -- "[D6] FAIL " "${SERIAL_LOG}"; then
    echo "FAIL: found [D6] FAIL line in serial log" >&2
    FAILED=1
fi

D6_PASS_COUNT=0
if [[ -f "${SERIAL_LOG}" ]]; then
    D6_PASS_COUNT="$(grep -Fc -- "[D6] PASS " "${SERIAL_LOG}" || true)"
fi
if [[ "${D6_PASS_COUNT}" -ne "${EXPECTED_D6_PASSED}" ]]; then
    echo "FAIL: [D6] PASS count mismatch (got ${D6_PASS_COUNT}, expected ${EXPECTED_D6_PASSED})" >&2
    FAILED=1
fi

KST_SKIP_COUNT=0
if [[ -f "${SERIAL_LOG}" ]]; then
    KST_SKIP_COUNT="$(grep -Fc -- "[SKIP] " "${SERIAL_LOG}" || true)"
fi
if [[ "${KST_SKIP_COUNT}" -ne "${EXPECTED_KST_SKIPPED}" ]]; then
    echo "FAIL: [SKIP] count mismatch (got ${KST_SKIP_COUNT}, expected ${EXPECTED_KST_SKIPPED})" >&2
    FAILED=1
fi

if [[ "${FAILED}" -ne 0 ]]; then
    echo "--- SERIAL LOG CONTENTS ---" >&2
    if [[ -f "${SERIAL_LOG}" ]]; then
        cat "${SERIAL_LOG}" >&2
    else
        echo "(serial log file was not created)" >&2
    fi
    exit 1
fi

echo "PASS: all QEMU exit code and COM1 serial checks succeeded"
exit 0
