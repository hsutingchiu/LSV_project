"""執行：python3 -m unittest discover -s tests -v

純 Python 測試以窮舉 truth table 作為獨立 oracle；設定 MINISAT 環境變數
或在 PATH 安裝 MiniSAT 後，亦會執行真實 SAT 整合測試。
"""

import itertools
import json
import os
from pathlib import Path
import random
import shutil
import subprocess
import sys
import tempfile
import unittest

import verify_matching as checker


ROOT = Path(__file__).resolve().parents[1]
SOLVER = os.environ.get("MINISAT") or shutil.which("minisat")


def oracle_gate(kind, inputs):
    if kind in {"and", "nand"}:
        value = int(all(inputs))
    elif kind in {"or", "nor"}:
        value = int(any(inputs))
    elif kind in {"xor", "xnor"}:
        value = sum(inputs) % 2
    else:
        value = inputs[0]
    return value ^ (kind in {"nand", "nor", "xnor", "not"})


def holds(clauses, model):
    return all(any(model[abs(lit)] == (lit > 0) for lit in clause) for clause in clauses)


class EncodingTests(unittest.TestCase):
    def test_all_primitive_truth_tables(self):
        # 對所有 PI/PO valuation 窮舉，確認 CNF 恰好允許真實 gate truth table。
        for kind in checker.PRIMITIVES:
            for count in ([1] if kind in {"not", "buf"} else [1, 2, 3, 4]):
                cnf = checker.CNF()
                inputs = [cnf.new_variable() for _ in range(count)]
                output = cnf.new_variable()
                cnf.gate(kind, output, inputs)
                internals = list(range(output + 1, cnf.variables + 1))
                for values in itertools.product([False, True], repeat=count + 1):
                    base = {cnf.true: True, **dict(zip(inputs + [output], values))}
                    satisfiable = any(holds(cnf.clauses, {**base, **dict(zip(internals, extra))})
                                      for extra in itertools.product([False, True], repeat=len(internals)))
                    self.assertEqual(satisfiable, values[-1] == oracle_gate(kind, values[:-1]), (kind, values))

    def test_xor_with_signed_literals(self):
        cnf = checker.CNF()
        first, second, output = [cnf.new_variable() for _ in range(3)]
        cnf.xor(output, -first, second)
        for a, b, z in itertools.product([False, True], repeat=3):
            model = {1: True, first: a, second: b, output: z}
            self.assertEqual(holds(cnf.clauses, model), z == ((not a) ^ b))


class FixtureTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix=".verification-test-", dir=ROOT)
        self.folder = Path(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def circuit(self, name, text):
        path = self.folder / name
        path.write_text(text, encoding="utf-8")
        return checker.read_circuit(path)

    def groups(self, text):
        path = self.folder / "matching.out"
        path.write_text(text, encoding="utf-8")
        return checker.read_matching(path)

    def simple_pair(self):
        return [self.circuit("one.v", "module top(a,f); input a; output f; buf g(f,a); endmodule"),
                self.circuit("two.v", "module top(x,y); input x; output y; buf g(y,x); endmodule")]

    def test_constraint_errors(self):
        circuits = self.simple_pair()
        for text in [
            "INGROUP\n1+a\n2+x\nEND\nCONSTGROUP\n+x\nEND",
            "OUTGROUP\n1+f\n1-f\n2+y\nEND",
            "OUTGROUP\n2+y\nEND",
            "OUTGROUP\n1+a\n2+y\nEND",
            "CONSTGROUP\n+y\nEND",
            "INGROUP\n1+a\n2+nonexistent\nEND",
            "INGROUP\n1+a\n2+x\n2-x\nEND",
        ]:
            with self.subTest(text=text):
                result = checker.evaluate(circuits, self.groups(text), None, self.folder, 1)
                self.assertEqual(result["status"], "INVALID")
                self.assertEqual(result["points"], 0)

    def test_matching_syntax(self):
        for text in ["END", "hello", "INGROUP\n1+a", "INGROUP\nOUTGROUP", "CONSTGROUP\n2+x\nEND"]:
            with self.subTest(text=text), self.assertRaises(checker.FormatError):
                self.groups(text)

    def test_topological_sort_and_constants(self):
        circuit = self.circuit("constant.v", """
            module top(a,f); input a; output f; wire t;
            xor later(f,t,1'b1); buf earlier(t,a); endmodule
        """)
        self.assertEqual(checker.simulate(circuit, {"a": 0})["f"], 1)
        self.assertEqual(checker.simulate(circuit, {"a": 1})["f"], 0)

    def test_escaped_identifiers_comments_and_multiple_instances(self):
        circuit = self.circuit("escape.v", r"""
            // scalar identifiers that look like bus bits
            module top( \a[0] , \f//[1] );
            input \a[0] ; output \f//[1] ; wire middle;
            /* same statement */ buf g0(middle, \a[0] ), g1(\f//[1] , middle);
            endmodule
        """)
        self.assertEqual(checker.simulate(circuit, {"a[0]": 1})["f//[1]"], 1)
        numeric = self.circuit("numeric.v", r"""
            module top(\1 , f); input \1 ; output f;
            xor g(f, \1 , 1'b1); endmodule
        """)
        self.assertEqual(checker.simulate(numeric, {"1": 0})["f"], 1)
        self.assertEqual(checker.simulate(numeric, {"1": 1})["f"], 0)

    def test_solver_timeout_and_malformed_result(self):
        class ScriptSolver(checker.MiniSat):
            def __init__(self, script):
                super().__init__(sys.executable, False, None)
                self.script = script

            def command(self, args, timeout):
                return [sys.executable, "-c", self.script, *args]

        cnf = checker.CNF()
        status, _, _ = ScriptSolver("import time; time.sleep(5)").solve(cnf, [], self.folder, "sleep", 0.05)
        self.assertEqual(status, "UNKNOWN")
        with self.assertRaises(checker.SolverError):
            ScriptSolver("import sys; from pathlib import Path; Path(sys.argv[2]).write_text('SAT\\n-1 0\\n')").solve(
                cnf, [], self.folder, "invalid_model", 5)
        with self.assertRaises(checker.SolverError):
            ScriptSolver("pass").solve(cnf, [], self.folder, "missing_result", 5)

    def test_invalid_circuits_fail_closed(self):
        bodies = [
            "wire t; not g(t,t); buf h(f,t);",  # cycle
            "wire t; buf h(f,t);",  # undriven
            "buf g(f,a); not h(f,a);",  # multiple drivers
            "buf g(f,missing);",  # implicit net disallowed
            "assign f = a;",  # outside specified primitive subset
            "and g(f);",
        ]
        for body in bodies:
            with self.subTest(body=body), self.assertRaises(checker.FormatError):
                self.circuit("bad.v", "module top(a,f); input a; output f; " + body + " endmodule")

    def test_empty_and_singleton_groups_follow_written_constraints(self):
        circuits = self.simple_pair()
        result = checker.evaluate(circuits, [], None, self.folder, 1)
        self.assertEqual(result["points"], 0)
        result = checker.evaluate(circuits, self.groups("OUTGROUP\n1+f\nEND"), None, self.folder, 1)
        self.assertEqual(result["points"], 1)
        self.assertEqual(result["score_percent"], 50)

    def test_timeout_is_not_scored_as_inequivalence(self):
        class UnknownSolver:
            def solve(self, *args):
                return "UNKNOWN", {}, 0.01
        circuits = self.simple_pair()
        result = checker.evaluate(circuits, self.groups("OUTGROUP\n1+f\n2+y\nEND"), UnknownSolver(), self.folder, 1)
        self.assertEqual(result["status"], "UNKNOWN")
        self.assertIsNone(result["score_percent"])

    @unittest.skipUnless(SOLVER, "MiniSAT unavailable; set MINISAT to run integration tests")
    def test_real_case01_and_partial_credit(self):
        case = ROOT / "ProblemA_testcase_release_20230614/release/case01"
        circuits = [checker.read_circuit(case / f"circuit_{i}.v") for i in (1, 2)]
        solver = checker.MiniSat(SOLVER, False, None)
        for name, status, points in [("case01.match", "VALID", 8), ("case01_wrong.match", "INCORRECT", 6)]:
            result = checker.evaluate(circuits, checker.read_matching(ROOT / "examples" / name), solver, self.folder, 10)
            self.assertEqual((result["status"], result["points"]), (status, points))

    @unittest.skipUnless(SOLVER, "MiniSAT unavailable; set MINISAT to run integration tests")
    def test_phases_constants_and_many_to_one_group_atomicity(self):
        circuits = [self.circuit("one.v", "module top(a,f); input a; output f; buf g(f,a); endmodule"),
                    self.circuit("two.v", """module top(x,z,k0,k1,y,w,bad);
                    input x,z,k0,k1; output y,w,bad; wire t;
                    or g0(t,x,k0); xor g1(y,t,k1); not g2(w,z); buf g3(bad,z); endmodule""")]
        inputs = "INGROUP\n1-a\n2+x\n2+z\nEND\nCONSTGROUP\n+k0\n-k1\nEND\n"
        good = "OUTGROUP\n1+f\n2+y\n2+w\nEND"
        solver = checker.MiniSat(SOLVER, False, None)
        result = checker.evaluate(circuits, self.groups(inputs + good), solver, self.folder, 10)
        self.assertEqual(result["points"], 3)  # 1 Circuit I + 2 Circuit II, denominator 4
        self.assertEqual(result["score_percent"], 75)
        bad = good.replace("END", "2+bad\nEND")
        result = checker.evaluate(circuits, self.groups(inputs + bad), solver, self.folder, 10)
        self.assertEqual(result["points"], 0)  # 一個 member 錯，整組不給分。
        good_negative_anchor = good.replace("1+f", "1-f").replace("2+y", "2-y").replace("2+w", "2-w")
        result = checker.evaluate(circuits, self.groups(inputs + good_negative_anchor), solver, self.folder, 10)
        self.assertEqual(result["points"], 3)

    @unittest.skipUnless(SOLVER, "MiniSAT unavailable; set MINISAT to run integration tests")
    def test_unmatched_inputs_stay_free_and_output_claims_are_not_assumptions(self):
        circuits = self.simple_pair()
        solver = checker.MiniSat(SOLVER, False, None)
        result = checker.evaluate(circuits, self.groups("OUTGROUP\n1+f\n2+y\nEND"), solver, self.folder, 10)
        self.assertEqual(result["status"], "INCORRECT")
        self.assertIn("counterexample", result["groups"][0])
        # 若把一個 OUTGROUP 的等價宣稱當成另一組的假設，以下兩組會互相
        # 限制自由輸入、造成假證明；正確的 checker 應判定兩組皆不等價。
        circuits = [self.circuit("one.v", "module top(a,f,g); input a; output f,g; buf h(f,a),j(g,a); endmodule"),
                    self.circuit("two.v", "module top(x,y,z); input x; output y,z; buf h(y,x),j(z,x); endmodule")]
        groups = self.groups("OUTGROUP\n1+f\n2+y\nEND\nOUTGROUP\n1+g\n2+z\nEND")
        result = checker.evaluate(circuits, groups, solver, self.folder, 10)
        self.assertEqual([g["status"] for g in result["groups"]], ["NOT_EQUIVALENT"] * 2)

    @unittest.skipUnless(SOLVER, "MiniSAT unavailable; set MINISAT to run integration tests")
    def test_random_small_circuits_against_exhaustive_oracle(self):
        rng = random.Random(2023)
        for trial in range(20):
            circuit_texts = []
            for side in range(2):
                available = ["a", "b", "c", "1'b0", "1'b1"]
                statements = []
                for number in range(6):
                    kind = rng.choice(sorted(checker.PRIMITIVES))
                    pins = rng.choices(available, k=1 if kind in {"not", "buf"} else 2)
                    net = "f" if number == 5 else "n" + str(number)
                    statements.append(f"{kind} g{number}({net},{','.join(pins)});")
                    available.append(net)
                rng.shuffle(statements)
                circuit_texts.append("module top(a,b,c,f); input a,b,c; output f; "
                                     "wire n0,n1,n2,n3,n4; " + " ".join(statements) + " endmodule")
            circuits = [self.circuit(f"random_{side}.v", text) for side, text in enumerate(circuit_texts)]
            phase = rng.choice(["+", "-"])
            text = "".join(f"INGROUP\n1+{p}\n2+{p}\nEND\n" for p in "abc")
            groups = self.groups(text + f"OUTGROUP\n1+f\n2{phase}f\nEND")
            expected = all(
                checker.simulate(circuits[0], dict(zip("abc", values)))["f"] ==
                (checker.simulate(circuits[1], dict(zip("abc", values)))["f"] ^ (phase == "-"))
                for values in itertools.product([0, 1], repeat=3)
            )
            result = checker.evaluate(circuits, groups, checker.MiniSat(SOLVER, False, None), self.folder, 10)
            self.assertEqual(result["all_matching_correct"], expected, trial)

    @unittest.skipUnless(SOLVER, "MiniSAT unavailable; set MINISAT to run integration tests")
    def test_cli_paths_with_spaces_and_json(self):
        self.simple_pair()
        matching = self.folder / "matching with spaces.out"
        matching.write_text("INGROUP\n1+a\n2+x\nEND\nOUTGROUP\n1+f\n2+y\nEND")
        report = self.folder / "report with spaces.json"
        process = subprocess.run([sys.executable, str(ROOT / "verify_matching.py"),
                                  str(self.folder / "one.v"), str(self.folder / "two.v"), str(matching),
                                  "--minisat", SOLVER, "--json", str(report)], capture_output=True)
        self.assertEqual(process.returncode, 0, process.stdout + process.stderr)
        self.assertEqual(json.loads(report.read_text())["score_percent"], 100)


if __name__ == "__main__":
    unittest.main()
