import pathlib
import tempfile
import unittest

import report

ROWS = [
    (0x10, "svc #0"),
    (0x12, "ldr r0, [r1]"),
    (0x14, "nop"),
    (0x16, "svc #0"),
    (0x18, "bx lr"),
    (0x1A, "nop"),
]
CHAINS = {
    0x10: ["syscall", "u_cost_parent_worker"],
    0x12: ["ns::t<a::b>::snapshot_descriptor(unsigned) const", "x::call_descriptor(int)"],
    0x14: ["brand_new_function(int)"],
    0x16: ["shizuku_armv8m_return_stub"],
    0x18: ["canonical_region", "region_program", "apply_stack_window", "d::exit_method()"],
    # 0x1A has no symbol at all
}


class ReportTest(unittest.TestCase):
    def test_categories_and_functions_sum_to_total(self):
        categories, functions = report.aggregate(ROWS, CHAINS)
        self.assertEqual(sum(categories.values()), len(ROWS))
        self.assertEqual(sum(functions.values()), len(ROWS))
        self.assertEqual({c for c, _ in categories}, {
            report.USER_SIDE, report.DESCRIPTOR, report.GRANT_STACK, report.OTHER})

    def test_unknown_functions_land_in_other(self):
        categories, functions = report.aggregate(ROWS, CHAINS)
        self.assertEqual(categories[report.OTHER, "CALL"], 1)
        self.assertEqual(categories[report.OTHER, "EXIT"], 1)
        self.assertEqual(functions["brand_new_function", report.OTHER], 1)
        self.assertEqual(functions["??", report.OTHER], 1)

    def test_split_at_second_svc(self):
        categories, _ = report.aggregate(ROWS, CHAINS)
        self.assertEqual(sum(n for (_, side), n in categories.items() if side == "CALL"), 3)
        self.assertEqual(sum(n for (_, side), n in categories.items() if side == "EXIT"), 3)

    def test_classification_priority(self):
        self.assertEqual(report.classify(["set_region_window", "armv8m_refresh_resume_grant"]),
                         report.RETURN_REGION)
        self.assertEqual(report.classify(["set_region_window", "enter_in_place", "call_descriptor"]),
                         report.KERNEL)
        self.assertEqual(report.classify(["region_program", "ensure_window", "ensure_object_window"]),
                         report.OBJECT_WINDOW)

    def test_render_shows_totals_and_other(self):
        categories, functions = report.aggregate(ROWS, CHAINS)
        text = report.render({("pp", 33): (categories, functions, len(ROWS))})
        self.assertIn("| **total (round trip)** | **6** |", text)
        self.assertIn("| other (unknown function) | 1 / 1 |", text)
        self.assertIn("| brand_new_function | other (unknown function) | 1 |", text)

    def test_read_trace(self):
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory, "t.raw")
            path.write_text("2002d11e\t00df\tsvc #0\n")
            self.assertEqual(report.read_trace(path), [(0x2002D11E, "svc #0")])


if __name__ == "__main__":
    unittest.main()
