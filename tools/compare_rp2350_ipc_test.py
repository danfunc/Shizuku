#!/usr/bin/env python3
"""Unit tests for tools/compare_rp2350_ipc.py normalization and symbol checks."""

from __future__ import annotations

import os
import stat
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import compare_rp2350_ipc as cmp_ipc


class CompareRp2350IpcTest(unittest.TestCase):
    def _sized_table(
        self, sym_base: int = 0x20040000, fn_base: int = 0x20028000
    ) -> tuple[list[int], list[cmp_ipc.SizedSymbol]]:
        syms = [
            cmp_ipc.SizedSymbol(fn_base, 0x80, "FUNC", "test_fn"),
            cmp_ipc.SizedSymbol(fn_base + 0x200, 0x40, "FUNC", "generic"),
            cmp_ipc.SizedSymbol(fn_base + 0x300, 0x40, "FUNC", "call_method"),
            cmp_ipc.SizedSymbol(sym_base, 0x20, "OBJECT", "s_programmed_region"),
        ]
        syms.sort(key=lambda s: (s.addr, -s.size, s.name))
        return [s.addr for s in syms], syms

    def test_duplicate_func_symbols_rejected_by_parser(self) -> None:
        readelf_out = "\n".join(
            [
                "    10: 20028001    32 FUNC    LOCAL  DEFAULT    1 dup_fn",
                "    11: 20029001    32 FUNC    LOCAL  DEFAULT    1 dup_fn",
                "    12: 2002a001    16 FUNC    GLOBAL DEFAULT    1 uniq_fn",
                "    13: 2002b001     0 FUNC    LOCAL  DEFAULT    1 zero_dup",
                "    14: 2002c001     0 FUNC    LOCAL  DEFAULT    1 zero_dup",
            ]
        )
        nm_entries = [
            (0x2002B000, "t", "zero_dup"),
            (0x2002B010, "t", "next_a"),
            (0x2002C000, "t", "zero_dup"),
            (0x2002C020, "t", "next_b"),
        ]
        ranges, dups, _ = cmp_ipc.parse_readelf_symbols(readelf_out, nm_entries)
        self.assertIn("uniq_fn", ranges)
        self.assertNotIn("dup_fn", ranges)
        self.assertEqual(dups["dup_fn"], [(0x20028000, 0x20028020), (0x20029000, 0x20029020)])
        self.assertNotIn("zero_dup", ranges)
        self.assertEqual(dups["zero_dup"], [(0x2002B000, 0x2002B010), (0x2002C000, 0x2002C020)])

    def test_find_match_by_substring_returns_all_matches(self) -> None:
        names = {
            "_ZN7shizuku17armv8m_svc_detail11call_methodEv",
            "_ZN7shizuku17armv8m_svc_detailL11call_methodIiEEvT_",
            "unrelated_call_method_helper",
        }
        matches = cmp_ipc.find_match_by_substring(names, "call_method")
        self.assertEqual(
            matches,
            [
                "_ZN7shizuku17armv8m_svc_detail11call_methodEv",
                "_ZN7shizuku17armv8m_svc_detailL11call_methodIiEEvT_",
            ],
        )

    def test_immediate_constants_not_normalized_away(self) -> None:
        addrs_a, syms_a = self._sized_table(sym_base=0x20040000, fn_base=0x20028000)
        addrs_b, syms_b = self._sized_table(sym_base=0x20041000, fn_base=0x20029000)

        out_a = (
            "20028000:       2202            movs    r2, #2\n"
            "20028002:       f8df a14c       ldr.w   sl, [pc, #332]  @ 20028150 <s_programmed_region+0x8>\n"
            "20028006:       4b08            ldr     r3, [pc, #32]   ; (20028028 <test_fn+0x28>)\n"
        )
        out_b_same_imm = (
            "20029000:       2202            movs    r2, #2\n"
            "20029002:       f8df a14c       ldr.w   sl, [pc, #332]  @ 20029150 <s_programmed_region+0x8>\n"
            "20029006:       4b08            ldr     r3, [pc, #32]   ; (20029028 <test_fn+0x28>)\n"
        )
        out_b_diff_imm = (
            "20029000:       2203            movs    r2, #3\n"
            "20029002:       f8df a150       ldr.w   sl, [pc, #336]  @ 20029154 <s_programmed_region+0x8>\n"
            "20029006:       4b08            ldr     r3, [pc, #32]   ; (20029028 <test_fn+0x28>)\n"
        )

        norm_a = cmp_ipc.normalize_disassembly_lines(
            out_a, 0x20028000, 0x20028080, addrs_a, syms_a, None, lambda _: None
        )
        norm_b_same = cmp_ipc.normalize_disassembly_lines(
            out_b_same_imm, 0x20029000, 0x20029080, addrs_b, syms_b, None, lambda _: None
        )
        norm_b_diff = cmp_ipc.normalize_disassembly_lines(
            out_b_diff_imm, 0x20029000, 0x20029080, addrs_b, syms_b, None, lambda _: None
        )

        self.assertEqual(norm_a, norm_b_same)
        self.assertNotEqual(norm_a[0], norm_b_diff[0])
        self.assertNotEqual(norm_a[1], norm_b_diff[1])
        self.assertIn("#332", norm_a[1])
        self.assertIn("#336", norm_b_diff[1])

    def test_word_constants_vs_sized_symbols_and_rodata_cstr(self) -> None:
        addrs_a, syms_a = self._sized_table(sym_base=0x20040000)
        addrs_b, syms_b = self._sized_table(sym_base=0x20041000)

        # Adjacent unmapped constants just outside s_programmed_region [base, base+0x20)
        out_a = (
            "20028020:       11221e1a        .word   0x11221e1a\n"
            "20028024:       20040020        .word   0x20040020\n"
            "20028028:       20040008        .word   0x20040008\n"
            "2002802c:       10010100        .word   0x10010100\n"
        )
        out_b_diff_const = (
            "20029020:       11221e1b        .word   0x11221e1b\n"
            "20029024:       20041024        .word   0x20041024\n"
            "20029028:       2004100c        .word   0x2004100c\n"
            "2002902c:       10010200        .word   0x10010200\n"
        )
        out_b_shifted = (
            "20029020:       11221e1a        .word   0x11221e1a\n"
            "20029024:       20040020        .word   0x20040020\n"
            "20029028:       20041008        .word   0x20041008\n"
            "2002902c:       10010200        .word   0x10010200\n"
        )

        cstrs_a = {0x10010100: "hello"}
        cstrs_b_diff = {0x10010200: "world"}
        cstrs_b_same = {0x10010200: "hello"}

        norm_a = cmp_ipc.normalize_disassembly_lines(
            out_a,
            0x20028000,
            0x20028080,
            addrs_a,
            syms_a,
            (0x10010000, 0x10020000),
            cstrs_a.get,
        )
        norm_b_diff = cmp_ipc.normalize_disassembly_lines(
            out_b_diff_const,
            0x20029000,
            0x20029080,
            addrs_b,
            syms_b,
            (0x10010000, 0x10020000),
            cstrs_b_diff.get,
        )
        norm_b_same = cmp_ipc.normalize_disassembly_lines(
            out_b_shifted,
            0x20029000,
            0x20029080,
            addrs_b,
            syms_b,
            (0x10010000, 0x10020000),
            cstrs_b_same.get,
        )

        self.assertEqual(norm_a, norm_b_same)
        for i in range(4):
            self.assertNotEqual(norm_a[i], norm_b_diff[i])
        self.assertIn("0x11221e1a", norm_a[0])
        self.assertIn("0x20040020", norm_a[1])
        self.assertIn("<s_programmed_region+0x8>", norm_a[2])
        self.assertIn('<rodata_cstr:"hello">', norm_a[3])

    def test_intra_and_cross_function_branches(self) -> None:
        addrs_a, syms_a = self._sized_table(fn_base=0x20028000)
        addrs_b, syms_b = self._sized_table(fn_base=0x20029000)

        out_a = (
            "20028010:       d816            bhi.n   20028040 <test_fn+0x40>\n"
            "20028012:       f000 b969       b.w     200282e8 <generic>\n"
        )
        out_b_shifted = (
            "20029010:       d816            bhi.n   20029040 <test_fn+0x40>\n"
            "20029012:       f001 b9e9       b.w     200292e8 <generic>\n"
        )
        out_b_diff_targets = (
            "20029010:       d818            bhi.n   20029044 <test_fn+0x44>\n"
            "20029012:       f001 ba69       b.w     200293e8 <call_method>\n"
        )

        norm_a = cmp_ipc.normalize_disassembly_lines(
            out_a, 0x20028000, 0x20028080, addrs_a, syms_a, None, lambda _: None
        )
        norm_b_shifted = cmp_ipc.normalize_disassembly_lines(
            out_b_shifted, 0x20029000, 0x20029080, addrs_b, syms_b, None, lambda _: None
        )
        norm_b_diff = cmp_ipc.normalize_disassembly_lines(
            out_b_diff_targets, 0x20029000, 0x20029080, addrs_b, syms_b, None, lambda _: None
        )

        self.assertEqual(norm_a, norm_b_shifted)
        self.assertNotEqual(norm_a[0], norm_b_diff[0])
        self.assertNotEqual(norm_a[1], norm_b_diff[1])
        self.assertIn("d816", norm_a[0])
        self.assertIn("<branch>", norm_a[1])

    def _run_cli_with_mock_binutils(
        self, mode: str
    ) -> subprocess.CompletedProcess[str]:
        all_funcs = [
            ("shizuku_armv8m_svc_entry", 0x20028000, 0x20),
            ("shizuku_armv8m_svc_handler", 0x20028040, 0x20),
            ("shizuku_armv8m_pendsv_entry", 0x20028080, 0x20),
            ("shizuku_pendsv_dispatch", 0x200280C0, 0x20),
            ("shizuku_arm_prepare_restore", 0x20028100, 0x20),
            ("shizuku_current_context", 0x20028140, 0x20),
            ("_ZN7shizuku17armv8m_svc_detail11call_methodEv", 0x20028180, 0x20),
            ("_ZN7shizuku17armv8m_svc_detail15call_descriptorEv", 0x200281C0, 0x20),
            ("_ZN7shizuku17armv8m_svc_detail11exit_methodEv", 0x20028200, 0x20),
            ("_ZN7shizuku17armv8m_svc_detail18forward_child_exitEv", 0x20028240, 0x20),
            ("_ZN7shizuku17armv8m_svc_detail7genericEv", 0x20028280, 0x20),
            ("_ZN7shizuku17armv8m_svc_detail9pend_tailEv", 0x200282C0, 0x20),
            ("_ZN7shizuku17armv8m_svc_detail14corrupt_ledgerEv", 0x20028300, 0x20),
            ("armv8m_refresh_resume_grant", 0x20028340, 0x20),
        ]

        with tempfile.TemporaryDirectory() as tmp:
            tdir = Path(tmp)
            bindir = tdir / "bin"
            bindir.mkdir()
            prod = tdir / "prod.elf"
            cand = tdir / "cand.elf"
            prod.write_bytes(b"PROD")
            cand.write_bytes(b"CAND")

            def build_nm(is_cand: bool) -> str:
                lines = [
                    "20050000 B __end__",
                    "20080000 B __HeapLimit",
                ]
                for name, addr, _ in all_funcs:
                    lines.append(f"{addr:08x} T {name}")
                if is_cand and mode == "dup_substring":
                    lines.append("20028400 T _ZN7shizuku17armv8m_svc_detailL11call_methodIiEEvT_")
                if is_cand and mode == "dup_exact":
                    lines.append("20028440 T shizuku_armv8m_svc_handler")
                if is_cand and mode == "forbidden":
                    lines.append("20028480 T shizuku_svc_inline_cnt_call_entry")
                return "\n".join(lines)

            def build_readelf(is_cand: bool) -> str:
                lines = []
                idx = 1
                for name, addr, sz in all_funcs:
                    lines.append(
                        f"    {idx}: {addr | 1:08x}    {sz} FUNC    GLOBAL DEFAULT    1 {name}"
                    )
                    idx += 1
                if is_cand and mode == "dup_substring":
                    lines.append(
                        f"    {idx}: {0x20028401:08x}    32 FUNC    LOCAL  DEFAULT    1 _ZN7shizuku17armv8m_svc_detailL11call_methodIiEEvT_"
                    )
                if is_cand and mode == "dup_exact":
                    lines.append(
                        f"    {idx}: {0x20028441:08x}    32 FUNC    LOCAL  DEFAULT    1 shizuku_armv8m_svc_handler"
                    )
                if is_cand and mode == "omitted_present":
                    lines.append(
                        f"    {idx}: {0x200284c1:08x}    16 FUNC    LOCAL  DEFAULT    1 armv8m_prepare_resume"
                    )
                return "\n".join(lines)

            (tdir / "nm_prod.txt").write_text(build_nm(False))
            (tdir / "nm_cand.txt").write_text(build_nm(True))
            (tdir / "re_prod.txt").write_text(build_readelf(False))
            (tdir / "re_cand.txt").write_text(build_readelf(True))

            nm_sh = bindir / "arm-none-eabi-nm"
            nm_sh.write_text(
                f"""#!/usr/bin/env python3
import sys
from pathlib import Path
p = Path(sys.argv[-1]).name
print(Path("{tdir}" + ("/nm_prod.txt" if p == "prod.elf" else "/nm_cand.txt")).read_text())
"""
            )
            re_sh = bindir / "arm-none-eabi-readelf"
            re_sh.write_text(
                f"""#!/usr/bin/env python3
import sys
from pathlib import Path
p = Path(sys.argv[-1]).name
print(Path("{tdir}" + ("/re_prod.txt" if p == "prod.elf" else "/re_cand.txt")).read_text())
"""
            )
            od_sh = bindir / "arm-none-eabi-objdump"
            od_sh.write_text(
                """#!/usr/bin/env python3
import sys
start = 0
for a in sys.argv[1:]:
    if a.startswith("--start-address="):
        start = int(a.split("=", 1)[1], 16)
print(f"{start:08x}:\\t4770      \\tbx\\tlr")
"""
            )
            for s in (nm_sh, re_sh, od_sh):
                s.chmod(s.stat().st_mode | stat.S_IXUSR)

            env = os.environ.copy()
            env["PATH"] = f"{bindir}:{env['PATH']}"
            return subprocess.run(
                [
                    sys.executable,
                    str(Path(__file__).resolve().parent / "compare_rp2350_ipc.py"),
                    "--product-elf",
                    str(prod),
                    "--candidate-elf",
                    str(cand),
                ],
                env=env,
                capture_output=True,
                text=True,
            )

    def test_cli_fails_on_duplicate_or_forbidden_symbols_and_passes_clean(self) -> None:
        ok = self._run_cli_with_mock_binutils("ok")
        self.assertEqual(ok.returncode, 0, msg=ok.stdout + ok.stderr)
        self.assertIn("IDENTICAL", ok.stdout)

        dup_sub = self._run_cli_with_mock_binutils("dup_substring")
        self.assertEqual(dup_sub.returncode, 1, msg=dup_sub.stdout)
        self.assertIn("AMBIGUOUS_MULTIPLE_MATCH", dup_sub.stdout)

        dup_ex = self._run_cli_with_mock_binutils("dup_exact")
        self.assertEqual(dup_ex.returncode, 1, msg=dup_ex.stdout)
        self.assertIn("AMBIGUOUS_MULTIPLE_MATCH", dup_ex.stdout)

        forb = self._run_cli_with_mock_binutils("forbidden")
        self.assertEqual(forb.returncode, 1, msg=forb.stdout)
        self.assertIn("forbidden hook symbol present", forb.stdout)

        omit = self._run_cli_with_mock_binutils("omitted_present")
        self.assertEqual(omit.returncode, 1, msg=omit.stdout)
        self.assertIn("UNEXPECTED_PRESENT", omit.stdout)


if __name__ == "__main__":
    unittest.main()
