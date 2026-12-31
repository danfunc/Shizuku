import unittest

from check_exception_fp import check, scrub


def symbol(address, name, size=0, flags="g     F", section=".text"):
    return f"{address:08x} {flags} {section}\t{size:08x} {name}\n"


def body(address, label, *instructions):
    lines = [f"{address:08x} <{label}>:"]
    for index, instruction in enumerate(instructions):
        op, _, args = instruction.partition(" ")
        lines.append(f"{address + index * 4:x}:\t{op}\t{args}")
    return "\n".join(lines) + "\n"


def function(address, name, *instructions):
    return symbol(address, name, 4 * len(instructions)) + body(address, name, *instructions)


def inspect(listing, roots=("irq",), allowed=None, noreturn=(), protected=None,
            include_vectors=False):
    return check(listing, roots, allowed or {}, noreturn, protected=protected or {},
                 include_vectors=include_vectors)


class ExceptionFPTest(unittest.TestCase):
    def test_clean_root_and_indirect_reporting(self):
        listing = function(0x100, "irq", "adds r1, r2", "blx r3", "bx lr")
        errors, indirect = inspect(listing)
        self.assertEqual([], errors)
        self.assertEqual(["irq: 0x104: blx r3"], indirect)

    def test_fp_rejected_in_transitive_conditional_tail_branch(self):
        listing = function(0x100, "irq", "bl 200 <helper>", "bx lr")
        listing += function(0x200, "helper", "cbz r0, 300 <fp>", "bx lr")
        listing += function(0x300, "fp", "vldr d7, [pc, #8]", "bx lr")
        errors, _ = inspect(listing)
        self.assertEqual(
            ["irq -> helper -> fp: 0x300: vldr d7,[pc,#8]: unexpected FP instruction"], errors
        )

    def test_alias_at_same_address_and_exact_lookup(self):
        listing = symbol(0x100, "irq", 4) + function(0x100, "Vendor_IRQHandler", "bx lr")
        self.assertEqual(([], []), inspect(listing))
        errors, _ = inspect(function(0x100, "other_irq", "bx lr"))
        self.assertEqual(["missing or ambiguous root: irq"], errors)

    def test_empty_and_unmapped_direct_target_fail(self):
        self.assertEqual(["empty disassembly or missing function symbols"], inspect("")[0])
        errors, _ = inspect(function(0x100, "irq", "b.w 200 <missing>"))
        self.assertRegex(errors[0], r"unresolved direct target 0x200")

    def test_requires_exact_fp_instruction_counts_and_operands(self):
        allowed = {"irq": ("vmov d0,r0,r0",)}
        clean = "vmov d0, r0, r0"
        self.assertEqual(([], []), inspect(function(0x100, "irq", clean, "bx lr"), allowed=allowed))
        for instructions, diagnostic in (
            (("bx lr",), "missing 1 x vmov d0"),
            ((clean, clean, "bx lr"), "unexpected FP instruction"),
            ((clean, "vmov d1, r0, r0", "bx lr"), "unexpected FP instruction"),
            ((clean, "vstr d0, [r1]", "bx lr"), "unexpected FP instruction"),
        ):
            with self.subTest(instructions=instructions):
                errors, _ = inspect(function(0x100, "irq", *instructions), allowed=allowed)
                self.assertIn(diagnostic, errors[0])

    def test_noreturn_excludes_only_its_own_paths(self):
        listing = function(0x100, "irq", "bl 200 <panic>", "bx lr")
        listing += function(0x200, "panic", "bl 400 <format>", "b.n 204 <panic+0x4>")
        listing += function(0x300, "other", "b.w 400 <format>")
        listing += function(0x400, "format", "vmov d0, r0, r0", "bx lr")
        self.assertEqual(([], []), inspect(listing, noreturn=("panic",)))
        errors, _ = inspect(listing, ("irq", "other"), noreturn=("panic",))
        self.assertEqual(["other -> format: 0x400: vmov d0,r0,r0: unexpected FP instruction"], errors)

    def test_vector_and_linker_veneer(self):
        listing = symbol(0x20, "__vectors", flags="g      ")
        listing += symbol(0x60, "__vectors_end", flags="g      ")
        listing += body(0x20, "__vectors", ".word 0", ".word 0", ".word 0x101", *((".word 0",) * 13))
        listing += function(0x100, "irq", "b.w 200 <__helper_veneer>")
        listing += function(0x200, "__helper_veneer", "ldr.w pc, [pc] @ 204 <__helper_veneer+0x4>",
                            ".word 0x301")
        listing += function(0x300, "helper", "vldr d7, [r1]", "bx lr")
        errors, indirect = inspect(listing, roots=(), include_vectors=True)
        self.assertEqual(["irq -> __helper_veneer -> helper: 0x300: vldr d7,[r1]: unexpected FP instruction"],
                         errors)
        self.assertEqual([], indirect)

    def test_protected_dispatch_requires_unconditional_mark_and_full_scrub(self):
        mark_address = ("movw r1, #256", "movt r1, #8192", "mov.w r2, #3489660928", "ldr r2, [r2, #0]")
        mark = (*mark_address, "movs r3, #1", "strb r3, [r1, r2]")
        instructions = [
            "tst.w r1, #16", "bne.n 128 <fault+0x28>", "add.w r1, r0, #40",
            "vstmia r1!, {s16-s31}", *mark, *mark,
            "bl 300 <dispatch>", "bl 400 <shizuku_arm_prepare_restore>",
            "tst.w r3, #16", "bne.n 15c <fault+0x5c>", "add.w r0, r0, #4", "vldmia r0!, {s16-s31}",
            "b.n 1bc <fault+0xbc>", *mark_address, "ldrb r0, [r1, r2]",
            "cbz r0, 1bc <fault+0xbc>", "movs r0, #0", "strb r0, [r1, r2]",
            *scrub("r0"), "mov lr, r3", "bx lr",
        ]
        # The fixture uses a 4-byte stride for disassembly addresses.
        base = symbol(0x20000100, "shizuku_armv8m_fp_dirty", flags="g      ", section=".bss")
        base += function(0x200, "irq", "bl 300 <dispatch>", "bx lr")
        base += function(0x300, "dispatch", "vldr d7, [r1]", "bx lr")
        base += function(0x400, "shizuku_arm_prepare_restore", "bx lr")
        listing = base + function(0x100, "fault", *instructions)
        policy = {"fault": "dispatch"}
        self.assertEqual(([], []), inspect(listing, roots=(), protected=policy))
        self.assertIn("unexpected FP instruction", inspect(listing, protected=policy)[0][0])
        for old, new in (
            ("128 <fault+0x28>", "140 <fault+0x40>"),
            ("138:\tmovs\tr3, #1", "138:\tmovs\tr3, #0"),
            ("d15,r0,r0", "d14,r0,r0"),
            ("cbz\tr0, 1bc", "cbz\tr0, 180"),
        ):
            with self.subTest(old=old):
                changed = listing.replace(old, new)
                self.assertNotEqual(listing, changed)
                errors, _ = inspect(changed, roots=(), protected=policy)
                self.assertEqual(
                    ["fault: missing unconditional FP dirty mark or CTX_RESTORE scrub"], errors
                )


if __name__ == "__main__":
    unittest.main()
