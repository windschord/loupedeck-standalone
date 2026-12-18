"""reqctl.py の回帰テスト（unittest）."""
import io
import contextlib
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import reqctl  # noqa: E402


def make_reg(reqs, multi=()):
    reg = reqctl.Registry()
    for rid, body in reqs.items():
        reg.requirements[rid] = {"id": rid, "status": "active", **body}
    reg.policy["multi_value_keys"] = list(multi)
    return reg


def m(op, value, subject="s", unit="ms"):
    return {"subject": subject, "op": op, "value": value, "unit": unit}


def codes(findings):
    return [f["code"] for f in findings]


class DuplicateKeyTest(unittest.TestCase):
    def test_duplicate_top_level_key_reports_file_and_line(self):
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / "a.yaml"
            p.write_text("requirements:\n  - id: REQ-1\nrequirements:\n  - id: REQ-2\n", encoding="utf-8")
            reg = reqctl.load_registry(Path(d))
        self.assertEqual(len(reg.load_errors), 1)
        src, msg = reg.load_errors[0]
        self.assertTrue(src.endswith("a.yaml"))
        self.assertIn("重複", msg)
        self.assertIn("line 3", msg)

    def test_unique_keys_load_fine(self):
        with tempfile.TemporaryDirectory() as d:
            (Path(d) / "a.yaml").write_text("requirements:\n  - id: REQ-1\n    status: active\n", encoding="utf-8")
            reg = reqctl.load_registry(Path(d))
        self.assertEqual(reg.load_errors, [])
        self.assertIn("REQ-1", reg.requirements)


class SingleRequirementConflictTest(unittest.TestCase):
    def test_empty_interval_in_one_requirement(self):
        reg = make_reg({"REQ-1": {"measures": [m(">=", 2), m("<=", 1)]}})
        self.assertIn("E-CONFLICT-NUM", codes(reqctl.check_numeric_conflicts(reg)))

    def test_ne_vs_eq_in_one_requirement(self):
        reg = make_reg({"REQ-1": {"measures": [m("==", 0), m("!=", 0)]}})
        self.assertIn("E-CONFLICT-NUM", codes(reqctl.check_numeric_conflicts(reg)))

    def test_consistent_interval_ok(self):
        reg = make_reg({"REQ-1": {"measures": [m(">=", 1), m("<=", 5)]}})
        self.assertEqual(reqctl.check_numeric_conflicts(reg), [])

    def test_assert_forbid_same_key_value(self):
        reg = make_reg({"REQ-1": {"asserts": [{"key": "k", "value": "v"}],
                                  "forbids": [{"key": "k", "value": "v"}]}})
        self.assertIn("E-CONFLICT-FACT", codes(reqctl.check_fact_conflicts(reg)))

    def test_assert_two_values_same_key(self):
        reg = make_reg({"REQ-1": {"asserts": [{"key": "k", "value": "a"}, {"key": "k", "value": "b"}]}})
        self.assertIn("E-CONFLICT-FACT", codes(reqctl.check_fact_conflicts(reg)))

    def test_multi_value_key_still_allowed(self):
        reg = make_reg({"REQ-1": {"asserts": [{"key": "k", "value": "a"}, {"key": "k", "value": "b"}]}},
                       multi=["k"])
        self.assertEqual(reqctl.check_fact_conflicts(reg), [])


class NotEqualHiddenTest(unittest.TestCase):
    def _reg(self, tolerate_ab=False):
        a = {"measures": [m("==", 0)], "conflicts_with": ["REQ-C"] + (["REQ-B"] if tolerate_ab else [])}
        b = {"measures": [m("!=", 0)], "conflicts_with": ["REQ-A"] if tolerate_ab else []}
        c = {"measures": [m(">=", 1)], "conflicts_with": ["REQ-A"]}
        return make_reg({"REQ-A": a, "REQ-B": b, "REQ-C": c})

    def test_unrelated_tolerated_pair_does_not_hide_ne_conflict(self):
        out = reqctl.check_numeric_conflicts(self._reg())
        self.assertTrue(any("REQ-A" in f["target"] and "REQ-B" in f["target"] for f in out), out)

    def test_pair_itself_tolerated_is_suppressed(self):
        out = reqctl.check_numeric_conflicts(self._reg(tolerate_ab=True))
        self.assertFalse(any("REQ-B" in f["target"] for f in out), out)


class SelfContradictionUnderToleranceTest(unittest.TestCase):
    def test_own_point_vs_ne_not_hidden_by_tolerance(self):
        reg = make_reg({
            "REQ-A": {"measures": [m(">=", 1), m("<=", 1), m("!=", 1)], "conflicts_with": ["REQ-B"]},
            "REQ-B": {"measures": [m(">=", 1)], "conflicts_with": ["REQ-A"]},
        })
        out = reqctl.check_numeric_conflicts(reg)
        self.assertEqual([f["target"] for f in out], ["REQ-A"], out)

    def test_own_contradiction_reported_separately_from_cross_pair(self):
        reg = make_reg({
            "REQ-A": {"measures": [m(">=", 1), m("<=", 1), m("!=", 1)]},
            "REQ-C": {"measures": [m("==", 1)]},
        })
        targets = sorted(f["target"] for f in reqctl.check_numeric_conflicts(reg))
        self.assertEqual(targets, ["REQ-A", "REQ-C x REQ-A"])

    def test_no_double_report_with_explicit_eq(self):
        reg = make_reg({"REQ-A": {"measures": [m("==", 1), m("!=", 1)]}})
        self.assertEqual(len(reqctl.check_numeric_conflicts(reg)), 1)


class LoadErrorGateTest(unittest.TestCase):
    def run_cli(self, *argv):
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            rc = reqctl.main(list(argv))
        return rc, out.getvalue(), err.getvalue()

    def test_non_validate_commands_abort_on_load_error(self):
        with tempfile.TemporaryDirectory() as d:
            missing = str(Path(d) / "nope")
            for argv in (["generate"], ["next-id", "req"], ["stats"], ["impact", "REQ-1"]):
                rc, out, err = self.run_cli("--dir", missing, *argv)
                self.assertNotEqual(rc, 0, argv)
                self.assertEqual(out, "", argv)
                self.assertIn("E-LOAD", err)
            self.assertFalse((Path(missing) / "generated").exists())

    def test_broken_yaml_aborts_generate_without_writing(self):
        with tempfile.TemporaryDirectory() as d:
            (Path(d) / "a.yaml").write_text("requirements: [\n", encoding="utf-8")
            rc, _, _ = self.run_cli("--dir", d, "generate")
            self.assertNotEqual(rc, 0)
            self.assertFalse((Path(d) / "generated").exists())


if __name__ == "__main__":
    unittest.main()
