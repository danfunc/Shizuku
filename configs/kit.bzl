"""config.hpp の kit 変数 (configs/BUILD.bazel の config_hpp が使う)。"""

# kit 変数 (削除した docs/03_porting_policy.md §1、全文はコミット ce5b304)。チップで変わるのは ARCH / BOARD と
# その include だけなので、それ以外は共通にしておく。
_CONFIG_COMMON = {
    "${SHIZUKU_CPU_COUNT}": "2",
    "${SHIZUKU_THREAD_COUNT}": "32",
    # ★flight_robocon_telemetory_sender (XNO 役) が別リポジトリから
    #   ble_uart/bno055/bme280 等を足すため 32 では埋まる (Shizuku 自身が
    #   30 使用 + 消費側 2〜3 個で即オーバー、実測: bme280 の CREATE_OBJECT
    #   が範囲外で失敗した)。余裕を持たせておく。
    "${SHIZUKU_OBJECT_COUNT}": "72",
    # kernel object の静的な簿記領域 (32bit の値。64bit host は 1.5 倍) と、heap から取る object 用 arena。
    "${SHIZUKU_BOOKKEEPING_BYTES}": "65536",
    "${SHIZUKU_OBJECT_ARENA_BYTES}": "131072",
    "${SHIZUKU_THREAD_STACK_BYTES}": "4096",
    "${SHIZUKU_BOOT_STACK_BYTES}": "8192",
    "${SHIZUKU_BOOT_STACK_ALIGN}": "8",
    "${SHIZUKU_METHOD_COUNT}": "16",
    "${SHIZUKU_CALL_DEPTH}": "32",
    "${SHIZUKU_MEMORY_MANAGER}": "shizuku::memory_managers::pico_sdk",
}

def config_substitutions(arch, chip, board, ble = False):
    """config_template.hpp.in の置換表。ARCH / CHIP / BOARD の 3 軸を注入する。

    ARCH (ISA), CHIP (SoC の定義), BOARD (ボード実装) はそれぞれ別の軸で、
    呼び出し側 (configs/BUILD.bazel) が組み合わせを決める。
    """
    if arch == "x86_64":
        return _CONFIG_COMMON | {
            "${SHIZUKU_CPU_COUNT}": "1",
            "${SHIZUKU_MEMORY_MANAGER}": "shizuku::memory_managers::freestanding",
            "${SHIZUKU_OBJECT_ARENA_BYTES}": "4194304",
            "${SHIZUKU_THREAD_STACK_BYTES}": "65536",
            "${SHIZUKU_BOOT_STACK_BYTES}": "65536",
            "${SHIZUKU_BOOT_STACK_ALIGN}": "4096",
            "${SHIZUKU_OBJECT_PROTECTION_REQUIRED}": "true",
            "${INCLUDE_HEADERS_INSTRUCTION}": "\n".join([
                '#include "arch/x86_64/x86_64.hpp"',
                '#include "boards/x86_64_qemu/chip.hpp"',
                '#include "boards/x86_64_qemu/x86_64_qemu.hpp"',
                '#include "shizuku/memory_managers/freestanding.hpp"',
                '#include "shizuku/app_entry.hpp"',
            ]),
            "${SHIZUKU_ARCH}": arch,
            "${SHIZUKU_ARCH_TYPE}": "shizuku::archs::x86_64",
            "${SHIZUKU_CHIP}": chip,
            "${SHIZUKU_BOARD}": board,
        }
    if arch == "rv32_c5":
        c5_config = _CONFIG_COMMON | {
            "${SHIZUKU_CPU_COUNT}": "1",
            "${SHIZUKU_MEMORY_MANAGER}": "shizuku::memory_managers::freestanding",
            "${INCLUDE_HEADERS_INSTRUCTION}": "\n".join([
                '#include "chips/esp32_c5/chip.hpp"',
                '#include "chips/esp32_c5/rv32_c5.hpp"',
                '#include "boards/esp32_c5/esp32_c5.hpp"',
                '#include "shizuku/memory_managers/freestanding.hpp"',
                '#include "shizuku/app_entry.hpp"',
            ]),
        }
        if ble:
            # Controller-init profile needs far fewer concurrent Shizuku calls
            # than the general C5 selftest/application profile.
            c5_config = c5_config | {
                # The BT controller needs the DRAM, so both regions are smaller.
                "${SHIZUKU_BOOKKEEPING_BYTES}": "16384",
                "${SHIZUKU_OBJECT_ARENA_BYTES}": "57344",
                "${SHIZUKU_THREAD_COUNT}": "10",
                "${SHIZUKU_CALL_DEPTH}": "8",
            }
        return c5_config | {
            "${SHIZUKU_ARCH}": arch,
            "${SHIZUKU_ARCH_TYPE}": "shizuku::chips::esp32_c5::chip::arch_type",
            "${SHIZUKU_CHIP}": chip,
            "${SHIZUKU_BOARD}": board,
            "${SHIZUKU_OBJECT_PROTECTION_REQUIRED}": "false",
        }
    if arch == "rv32_c6":
        c6_config = _CONFIG_COMMON | {
            "${SHIZUKU_CPU_COUNT}": "1",
            "${SHIZUKU_MEMORY_MANAGER}": "shizuku::memory_managers::freestanding",
            "${INCLUDE_HEADERS_INSTRUCTION}": "\n".join([
                '#include "chips/esp32_c6/chip.hpp"',
                '#include "chips/esp32_c6/rv32_c6.hpp"',
                '#include "boards/esp32_c6/esp32_c6.hpp"',
                '#include "shizuku/memory_managers/freestanding.hpp"',
                '#include "shizuku/app_entry.hpp"',
            ]),
            "${SHIZUKU_ARCH}": arch,
            "${SHIZUKU_ARCH_TYPE}": "shizuku::chips::esp32_c6::chip::arch_type",
            "${SHIZUKU_CHIP}": chip,
            "${SHIZUKU_BOARD}": board,
            "${SHIZUKU_OBJECT_PROTECTION_REQUIRED}": "true",
        }
        if ble:
            c6_config = c6_config | {
                "${SHIZUKU_THREAD_COUNT}": "10",
                "${SHIZUKU_CALL_DEPTH}": "8",
            }
        return c6_config
    if arch == "armv6m":
        return _CONFIG_COMMON | {
            "${INCLUDE_HEADERS_INSTRUCTION}": "\n".join([
                '#include "arch/armv6m/armv6m.hpp"',
                '#include "chips/rp2040/chip.hpp"',
                '#include "boards/rp2040_pico_w/rp2040_pico_w.hpp"',
                '#include "shizuku/memory_managers/pico_sdk.hpp"',
                '#include "shizuku/app_entry.hpp"',
            ]),
            "${SHIZUKU_ARCH}": arch,
            "${SHIZUKU_ARCH_TYPE}": "shizuku::archs::armv6m<shizuku::chips::rp2040::chip::kMpuRegionCount, shizuku::chips::rp2040::chip::kNvicPriorityBits>",
            "${SHIZUKU_CHIP}": chip,
            "${SHIZUKU_BOARD}": board,
            "${SHIZUKU_OBJECT_PROTECTION_REQUIRED}": "true",
        }
    return _CONFIG_COMMON | {
        "${INCLUDE_HEADERS_INSTRUCTION}": "\n".join([
            '#include "arch/armv8m/armv8m.hpp"',
            '#include "chips/rp2350/chip.hpp"',
            '#include "boards/rp2350_pico2/rp2350_pico2.hpp"',
            '#include "shizuku/memory_managers/pico_sdk.hpp"',
            '#include "shizuku/app_entry.hpp"',
        ]),
        "${SHIZUKU_ARCH}": arch,
        "${SHIZUKU_ARCH_TYPE}": "shizuku::archs::armv8m<shizuku::chips::rp2350::chip::kMpuRegionCount, shizuku::chips::rp2350::chip::kNvicPriorityBits>",
        "${SHIZUKU_CHIP}": chip,
        "${SHIZUKU_BOARD}": board,
        "${SHIZUKU_OBJECT_PROTECTION_REQUIRED}": "true",
    }
