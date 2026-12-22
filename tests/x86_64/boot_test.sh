#!/usr/bin/env bash
set -euo pipefail

usage() {
    cat <<'EOF'
Usage: boot_test.sh [options]
  --efi <path>         Path to BOOTX64.EFI
  --kernel <path>      Path to kernel.elf
  --expect <line>      Required pass line in COM1 log (default: SHIZUKU_STAGE_A_PASS)
  --omit-kernel        Do not copy kernel.elf into the ESP (negative test)
  --log-file <path>    Write QEMU serial output to this path
EOF
}

EFI_PATH=""
KERNEL_PATH=""
EXPECTED_PASS_LINE="${EXPECTED_PASS_LINE:-SHIZUKU_STAGE_A_PASS}"
EXPECTED_EXIT_CODE="${EXPECTED_EXIT_CODE:-33}"
OMIT_KERNEL="${OMIT_KERNEL:-0}"
QEMU_TIMEOUT="${QEMU_TIMEOUT:-20}"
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

echo "Running QEMU boot test (timeout=${QEMU_TIMEOUT}s, log=${SERIAL_LOG}, omit_kernel=${OMIT_KERNEL})"
set +e
"${TIMEOUT_BIN}" "${QEMU_TIMEOUT}" "${QEMU_BIN}" \
    -machine q35 \
    -cpu qemu64 \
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
