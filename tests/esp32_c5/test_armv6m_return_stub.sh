#!/bin/sh
set -eu

python3 - "${TEST_SRCDIR}/${TEST_WORKSPACE}/arch/armv6m/armv6m_ctx.S" \
          "${TEST_SRCDIR}/${TEST_WORKSPACE}/arch/armv8m/armv8m_ctx.S" <<'PY'
import difflib
import sys
from pathlib import Path


def stub(source, label):
    """label の行より後の命令とラベル。コメントと、ラベルでない指示 (.thumb_func など) は除く。"""
    body = Path(source).read_text().split("\n" + label + ":", 1)[1].split("\n")[1:]
    for line in body:
        line = " ".join(line.split("//", 1)[0].split())
        if line and (line.endswith(":") or not line.startswith(".")):
            yield line


def check(source, label, expected, why):
    actual = []
    for line in stub(source, label):
        actual.append(line)
        if len(actual) == len(expected):
            break
    assert actual == expected, f"{source}: {why}\n" + "\n".join(
        difflib.unified_diff(expected, actual, "expected", "actual", lineterm=""))


def scrub(first):
    return [f"vmov s{n}, r3" for n in range(first, 16)] + ["vmsr fpscr, r3"]


# 守る性質 (ARMv6-M): 戻り値 r0 は他を壊す前に r2 へ移す。r1 = 1 段。marker は r12 に置き、作業に使った
# r3 (error) は 0 に戻してから RETURN (r0 = 2) を撃つ。戻ってきても stub の先へ落ちない。
armv6m = [
    "mov r2, r0", "movs r1, #1",
    "movs r3, #0xA5", "lsls r3, r3, #8", "adds r3, #0x5A", "mov r12, r3",
    "movs r3, #0", "movs r0, #2", "svc 0",
    "1: b 1b",
]

# 守る性質 (ARMv8-M):
#  - 戻り値 r0 は他を壊す前に r2 へ移す。FPCA=1 なら callee の s0-s15 と FPSCR を消してから戻る。
#  - marker は r12: 整数の戻り 0xA55A、float / double は 0xA55B。FP の経路は marked へ飛び、
#    0xA55B を上書きさせない。float は s0、double は s0 / s1 だけを残して消す。
#  - SP は 32B 境界へ下げて converter と同じ 96B の枠を空け、r1 = 1 段、r3 = 0 で RETURN を撃つ。
#  - 巻き戻しが弾かれたら image 内の literal 経由で失敗の処理へ飛ぶ。
armv8m = (
    [".Lstub_return_stub:", "mov r2, r0", "mrs r3, control", "tst r3, #4", "beq .Lreturn_no_fp", "movs r3, #0"]
    + scrub(0)
    + [".Lreturn_no_fp:", ".Lreturn_exit:", "movw r12, #0xA55A", ".Lreturn_exit_marked:",
       "mov r3, sp", "bic r3, r3, #31", "mov sp, r3", "sub sp, sp, #96",
       "movs r1, #1", "movs r3, #0", "movs r0, #2", "svc 0",
       "ldr r2, .Lstub_failed_target", "bx r2",
       "shizuku_armv8m_return_float_stub:",
       "mrs r3, control", "tst r3, #4", "beq .Lreturn_fp_exit", "movs r3, #0",
       "vmov s1, r3", "b .Lreturn_fp_scrub_s2",
       "shizuku_armv8m_return_double_stub:",
       "mrs r3, control", "tst r3, #4", "beq .Lreturn_fp_exit", "movs r3, #0",
       ".Lreturn_fp_scrub_s2:"]
    + scrub(2)
    + ["movs r2, #0", "movw r12, #0xA55B", "b .Lreturn_exit_marked",
       ".Lreturn_fp_exit:", "movs r2, #0", "b .Lreturn_exit",
       ".Lstub_failed_target:"]
)

check(sys.argv[1], "shizuku_armv6m_return_stub", armv6m, "ARMv6-M return stub changed")
check(sys.argv[2], "shizuku_armv8m_return_stub", armv8m, "ARMv8-M return stubs changed")
PY
