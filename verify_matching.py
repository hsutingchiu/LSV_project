#!/usr/bin/env python3
"""ICCAD 2023 Problem A matching checker (Python standard library + MiniSAT).

流程：解析 scalar gate-level Verilog → 檢查 matching 結構 → Tseitin CNF
→ 對每個 OUTGROUP 建立差異 miter → MiniSAT 證明 UNSAT 才給該組分數。
此程式驗證一份已知 mapping，不負責搜尋 mapping。
"""

from __future__ import annotations

import argparse
from collections import deque
from dataclasses import dataclass
import json
import math
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time


class FormatError(ValueError):
    """格式或電路結構錯誤；不可把無法理解的內容默默當成自由變數。"""


class SolverError(RuntimeError):
    """MiniSAT 無法執行或回傳的結果不完整。"""


@dataclass(frozen=True)
class Gate:
    kind: str
    output: str
    inputs: tuple[str, ...]


@dataclass
class Circuit:
    path: str
    inputs: list[str]
    outputs: list[str]
    nets: list[str]
    gates: list[Gate]  # 拓樸排序後的 gates，也用於獨立重播反例。


@dataclass(frozen=True)
class Port:
    circuit: int
    sign: str
    name: str


@dataclass
class Group:
    kind: str
    ports: list[Port]
    line: int


# Escaped identifiers 以空白結尾；例如 \a[0] 仍然是 scalar 名稱。
IDENT = r"(?:\\[^\s]+|[a-zA-Z_][a-zA-Z0-9_$]*)"
CONSTANT = r"(?:1\s*'\s*[bB]\s*[01]|[01])"
TOKEN = re.compile(rf"{CONSTANT}|{IDENT}|[(),;]")
PRIMITIVES = {"and", "or", "nand", "nor", "not", "xor", "xnor", "buf"}


def normalize_name(name: str) -> str:
    return name[1:] if name.startswith("\\") else name


def constant_value(name: str) -> int | None:
    # 常數使用 identifier 不可能包含的 sentinel，避免 escaped net \1
    # 被 normalize 後誤認為 literal 1。
    return {"@constant 0": 0, "@constant 1": 1}.get(name)


def lex_verilog(source: str) -> list[str]:
    # 逐 token 處理註解，避免把 escaped identifier 裡的 // 誤當成註解。
    tokens = []
    pos = 0
    while pos < len(source):
        if source[pos].isspace():
            pos += 1
        elif source.startswith("//", pos):
            end = source.find("\n", pos)
            pos = len(source) if end < 0 else end + 1
        elif source.startswith("/*", pos):
            end = source.find("*/", pos + 2)
            if end < 0:
                raise FormatError("unterminated Verilog block comment")
            pos = end + 2
        else:
            token = TOKEN.match(source, pos)
            if token is None:
                raise FormatError(f"unsupported Verilog near {source[pos:pos + 65]!r}")
            tokens.append(token.group())
            pos = token.end()
    return tokens


def read_circuit(path: Path) -> Circuit:
    """只接受競賽的單一 top/scalar/primitive 子集，並檢查 driver 與組合迴圈。"""
    tokens = lex_verilog(path.read_text(encoding="utf-8-sig"))
    index = 0

    def pop(expected: str | None = None) -> str:
        nonlocal index
        if index >= len(tokens):
            raise FormatError(f"{path}: unexpected end of Verilog")
        value = tokens[index]
        index += 1
        if expected is not None and value != expected:
            raise FormatError(f"{path}: expected {expected!r}, got {value!r}")
        return value

    def identifier() -> str:
        value = pop()
        if not re.fullmatch(IDENT, value):
            raise FormatError(f"{path}: expected identifier, got {value!r}")
        return normalize_name(value)

    def name_list(terminator: str, allow_constants: bool = False) -> list[str]:
        values = []
        while True:
            value = pop()
            is_constant = allow_constants and re.fullmatch(CONSTANT, value) is not None
            if not re.fullmatch(IDENT, value) and not is_constant:
                raise FormatError(f"{path}: expected scalar signal, got {value!r}")
            values.append("@constant " + value[-1] if is_constant else normalize_name(value))
            separator = pop()
            if separator == terminator:
                return values
            if separator != ",":
                raise FormatError(f"{path}: expected ',' or {terminator!r}, got {separator!r}")

    pop("module")
    if identifier() != "top":
        raise FormatError(f"{path}: module must be named top")
    pop("(")
    if index < len(tokens) and tokens[index] == ")":
        pop(")")
        header = []
    else:
        header = name_list(")")
    pop(";")
    declarations: dict[str, list[str]] = {"input": [], "output": [], "wire": []}
    declaration_sets: dict[str, set[str]] = {kind: set() for kind in declarations}
    gates = []
    instances = set()
    while index < len(tokens) and tokens[index] != "endmodule":
        kind = pop()
        if kind in declarations:
            names = name_list(";")
            for name in names:
                if name in declaration_sets[kind]:
                    raise FormatError(f"{path}: duplicate {kind} declaration: {name}")
                declaration_sets[kind].add(name)
            declarations[kind].extend(names)
        elif kind in PRIMITIVES:
            # 支援具名/無名 instance 與同一 statement 的多個 instance。
            while True:
                if index < len(tokens) and tokens[index] != "(":
                    instance = identifier()
                    if instance in instances:
                        raise FormatError(f"{path}: duplicate gate instance: {instance}")
                    instances.add(instance)
                pop("(")
                pins = name_list(")", allow_constants=True)
                if len(pins) < 2 or (kind in {"not", "buf"} and len(pins) != 2):
                    raise FormatError(f"{path}: invalid {kind} gate pin count")
                if constant_value(pins[0]) is not None:
                    raise FormatError(f"{path}: gate output cannot be a constant")
                gates.append(Gate(kind, pins[0], tuple(pins[1:])))
                separator = pop()
                if separator == ";":
                    break
                if separator != ",":
                    raise FormatError(f"{path}: expected ',' or ';' after gate")
        else:
            raise FormatError(f"{path}: unsupported statement: {kind!r}")
    pop("endmodule")
    if index != len(tokens):
        raise FormatError(f"{path}: trailing content or multiple modules")
    inputs, outputs = declarations["input"], declarations["output"]
    if set(inputs) & set(outputs):
        raise FormatError(f"{path}: a port cannot be both input and output")
    if len(set(header)) != len(header) or set(header) != set(inputs + outputs):
        raise FormatError(f"{path}: module header and port declarations disagree")
    nets = list(dict.fromkeys(inputs + outputs + declarations["wire"]))
    declared = set(nets)
    drivers = {}
    for gate in gates:
        for pin in (gate.output, *gate.inputs):
            if constant_value(pin) is None and pin not in declared:
                raise FormatError(f"{path}: undeclared signal: {pin}")
        if gate.output in inputs or gate.output in drivers:
            raise FormatError(f"{path}: multiple drivers or driven input: {gate.output}")
        drivers[gate.output] = gate
    required = set(outputs)
    required.update(pin for g in gates for pin in g.inputs if constant_value(pin) is None)
    undriven = required - set(inputs) - set(drivers)
    if undriven:
        raise FormatError(f"{path}: undriven signals: {', '.join(sorted(undriven)[:8])}")

    # Kahn 拓樸排序避免大型電路的遞迴深度限制；原始 gate 順序可任意打亂。
    pending = {}
    users: dict[str, list[str]] = {}
    for gate in gates:
        dependencies = set(gate.inputs) & drivers.keys()
        pending[gate.output] = len(dependencies)
        for dependency in dependencies:
            users.setdefault(dependency, []).append(gate.output)
    ready = deque(name for name, degree in pending.items() if degree == 0)
    ordered = []
    while ready:
        name = ready.popleft()
        ordered.append(drivers[name])
        for target in users.get(name, []):
            pending[target] -= 1
            if pending[target] == 0:
                ready.append(target)
    if len(ordered) != len(gates):
        raise FormatError(f"{path}: combinational cycle detected")
    return Circuit(str(path), inputs, outputs, nets, ordered)


def read_matching(path: Path) -> list[Group]:
    """保留行號供診斷；接受官方 Q&A 的 1+x 與 1 + x 兩種空白寫法。"""
    groups = []
    current = None
    for number, raw in enumerate(path.read_text(encoding="utf-8-sig").splitlines(), 1):
        # matching 檔提供 # 或 // 的整行註解延伸，不影響含特殊字元的名稱。
        line = raw.strip()
        if not line or line.startswith(("#", "//")):
            continue
        if line in {"INGROUP", "OUTGROUP", "CONSTGROUP"}:
            if current is not None:
                raise FormatError(f"matching line {number}: missing END before {line}")
            current = Group(line, [], number)
        elif line == "END":
            if current is None:
                raise FormatError(f"matching line {number}: END without a group")
            groups.append(current)
            current = None
        elif current is None:
            raise FormatError(f"matching line {number}: expected group keyword, got {line!r}")
        else:
            pattern = r"([+-])\s*(\S+)" if current.kind == "CONSTGROUP" else r"([12])\s*([+-])\s*(\S+)"
            match = re.fullmatch(pattern, line)
            if match is None:
                raise FormatError(f"matching line {number}: invalid port entry: {line!r}")
            if current.kind == "CONSTGROUP":
                sign, name = match.groups()
                circuit = 2
            else:
                circuit_text, sign, name = match.groups()
                circuit = int(circuit_text)
            current.ports.append(Port(circuit, sign, normalize_name(name)))
    if current is not None:
        raise FormatError(f"matching line {current.line}: group missing END")
    return groups


def check_constraints(circuits: list[Circuit], groups: list[Group]) -> list[str]:
    """任何結構違規皆使整個 benchmark 零分，與單組功能不等價不同。"""
    errors = []
    seen = {}
    for group in groups:
        if group.kind != "CONSTGROUP":
            anchors = [p for p in group.ports if p.circuit == 1]
            if len(anchors) != 1:
                errors.append(f"line {group.line}: {group.kind} needs exactly one Circuit I port")
        for port in group.ports:
            circuit = circuits[port.circuit - 1]
            allowed = circuit.outputs if group.kind == "OUTGROUP" else circuit.inputs
            if port.name not in allowed:
                direction = "output" if group.kind == "OUTGROUP" else "input"
                errors.append(f"line {group.line}: Circuit {port.circuit} {port.name!r} is not an {direction}")
            key = (port.circuit, port.name)
            if key in seen:
                errors.append(f"line {group.line}: duplicate port {key}; first appeared at line {seen[key]}")
            seen[key] = group.line
    return errors


class CNF:
    """每個 net 一個 SAT variable；負 literal 直接表示反相，不另增 NOT gate。"""

    def __init__(self):
        self.variables = 0
        self.clauses: list[tuple[int, ...]] = []
        self.true = self.new_variable()
        self.add(self.true)

    def new_variable(self) -> int:
        self.variables += 1
        return self.variables

    def add(self, *literals: int):
        self.clauses.append(tuple(literals))

    def equal(self, first: int, second: int):
        self.add(-first, second)
        self.add(first, -second)

    def xor(self, output: int, first: int, second: int):
        # output <-> first XOR second，四個 clauses 排除四種錯誤 valuation。
        self.add(first, second, -output)
        self.add(-first, -second, -output)
        self.add(first, -second, output)
        self.add(-first, second, output)

    def gate(self, kind: str, output: int, inputs: list[int]):
        if kind in {"not", "buf"}:
            self.equal(output, -inputs[0] if kind == "not" else inputs[0])
        elif kind in {"and", "nand"}:
            target = -output if kind == "nand" else output
            for pin in inputs:
                self.add(-target, pin)
            self.add(target, *(-pin for pin in inputs))
        elif kind in {"or", "nor"}:
            target = -output if kind == "nor" else output
            for pin in inputs:
                self.add(target, -pin)
            self.add(-target, *inputs)
        else:
            target = -output if kind == "xnor" else output
            partial = inputs[0]
            for index, pin in enumerate(inputs[1:]):
                next_var = target if index == len(inputs) - 2 else self.new_variable()
                self.xor(next_var, partial, pin)
                partial = next_var
            if len(inputs) == 1:
                self.equal(target, partial)

    def write(self, path: Path, extra: list[tuple[int, ...]]):
        with path.open("w", encoding="ascii", newline="\n") as stream:
            stream.write(f"p cnf {self.variables} {len(self.clauses) + len(extra)}\n")
            for clauses in (self.clauses, extra):
                for clause in clauses:
                    stream.write(" ".join(map(str, clause)) + " 0\n")


def encode(circuits: list[Circuit], groups: list[Group]):
    cnf = CNF()
    variables = [{name: cnf.new_variable() for name in c.nets} for c in circuits]
    for circuit, names in zip(circuits, variables):
        def literal(name: str) -> int:
            value = constant_value(name)
            return (cnf.true if value else -cnf.true) if value is not None else names[name]

        for gate in circuit.gates:
            cnf.gate(gate.kind, names[gate.output], [literal(pin) for pin in gate.inputs])
    output_groups = []
    for group in groups:
        if group.kind == "CONSTGROUP":
            for port in group.ports:
                # 官方格式：+ -> 0，- -> 1（不是 + -> 1）。
                pin = variables[1][port.name]
                cnf.add(-pin if port.sign == "+" else pin)
            continue
        anchor = next(port for port in group.ports if port.circuit == 1)
        anchor_lit = variables[0][anchor.name] * (1 if anchor.sign == "+" else -1)
        differences = []
        for port in group.ports:
            if port.circuit == 1:
                continue
            target_lit = variables[1][port.name] * (1 if port.sign == "+" else -1)
            if group.kind == "INGROUP":
                cnf.equal(anchor_lit, target_lit)
            else:
                difference = cnf.new_variable()
                cnf.xor(difference, anchor_lit, target_lit)
                differences.append(difference)
        if group.kind == "OUTGROUP":
            output_groups.append((group, differences))
    return cnf, variables, output_groups


class MiniSat:
    """以 argument list 呼叫 solver，完全不經 shell，檔名可包含空白。"""

    def __init__(self, executable: str, use_wsl: bool, distro: str | None):
        self.executable = executable
        self.use_wsl = use_wsl
        self.distro = distro
        if use_wsl and os.name != "nt":
            raise SolverError("--wsl is for Windows Python; inside WSL omit --wsl")

    def command(self, args: list[str], timeout: float) -> list[str]:
        if not self.use_wsl:
            return [self.executable, *args]
        prefix = ["wsl.exe"]
        if self.distro:
            prefix += ["--distribution", self.distro]
        # Linux timeout 終止真正的 solver，而不只終止 Windows 的 wsl.exe。
        return [*prefix, "--exec", "timeout", "--signal=TERM", "--kill-after=2s",
                f"{timeout}s", self.executable, *args]

    @staticmethod
    def wsl_path(path: Path) -> str:
        # 暫存檔一定在 cwd 下，Windows drive path 可對應 /mnt/<drive>/...。
        absolute = path.resolve()
        drive = absolute.drive
        if not re.fullmatch(r"[A-Za-z]:", drive):
            raise SolverError("--wsl requires a local Windows drive path; run inside WSL for UNC paths")
        return "/mnt/" + drive[0].lower() + absolute.as_posix()[2:]

    def solve(self, cnf: CNF, extra: list[tuple[int, ...]], folder: Path, label: str, timeout: float):
        input_path = folder / (label + ".cnf")
        output_path = folder / (label + ".sat")
        cnf.write(input_path, extra)
        paths = [input_path, output_path]
        args = [self.wsl_path(p) if self.use_wsl else str(p.resolve()) for p in paths]
        started = time.monotonic()
        try:
            process = subprocess.run(
                self.command(args, timeout), capture_output=True,
                timeout=timeout + 10 if self.use_wsl else timeout, check=False,
            )
        except subprocess.TimeoutExpired:
            return "UNKNOWN", {}, time.monotonic() - started
        except OSError as exc:
            raise SolverError(f"cannot start MiniSAT: {exc}; use --minisat PATH / --wsl") from exc
        log = (process.stdout + process.stderr).decode("utf-8", errors="replace")
        if self.use_wsl and process.returncode in {124, 137}:
            return "UNKNOWN", {}, time.monotonic() - started
        if process.returncode not in {0, 10, 20} or not output_path.is_file():
            raise SolverError(f"MiniSAT failed (exit {process.returncode}): {log[-1500:]}")
        tokens = output_path.read_text(encoding="ascii").split()
        if not tokens or tokens[0] not in {"SAT", "UNSAT"}:
            raise SolverError("MiniSAT result must begin with SAT or UNSAT")
        status = tokens[0]
        if process.returncode in {10, 20} and process.returncode != (10 if status == "SAT" else 20):
            raise SolverError("MiniSAT exit code contradicts its result file")
        model = {}
        if status == "SAT":
            try:
                for token in tokens[1:]:
                    lit = int(token)
                    if lit == 0:
                        continue
                    if abs(lit) > cnf.variables or (abs(lit) in model and model[abs(lit)] != (lit > 0)):
                        raise ValueError("invalid model literal")
                    model[abs(lit)] = lit > 0
            except ValueError as exc:
                raise SolverError("MiniSAT returned an invalid SAT model") from exc
            # MiniSAT 可能省略未使用的變數，補 0 後必須仍滿足完整 CNF。
            for clauses in (cnf.clauses, extra):
                for clause in clauses:
                    if not any(model.get(abs(lit), False) == (lit > 0) for lit in clause):
                        raise SolverError("MiniSAT model does not satisfy the generated CNF")
        return status, model, time.monotonic() - started


def simulate(circuit: Circuit, inputs: dict[str, int]) -> dict[str, int]:
    """從 PI 重播 gate-level 電路，不依賴 SAT 的內部 gate valuation。"""
    values = dict(inputs)
    for gate in circuit.gates:
        pins = [constant_value(p) if constant_value(p) is not None else values[p] for p in gate.inputs]
        if gate.kind in {"and", "nand"}:
            value = int(all(pins))
        elif gate.kind in {"or", "nor"}:
            value = int(any(pins))
        elif gate.kind in {"xor", "xnor"}:
            value = sum(pins) % 2
        else:
            value = pins[0]
        if gate.kind in {"nand", "nor", "xnor", "not"}:
            value ^= 1
        values[gate.output] = value
    return values


def counterexample(circuits: list[Circuit], variables, group: Group, model) -> dict:
    inputs = [
        {name: int(model.get(names[name], False)) for name in circuit.inputs}
        for circuit, names in zip(circuits, variables)
    ]
    values = [simulate(circuit, pi) for circuit, pi in zip(circuits, inputs)]
    ports = []
    for port in group.ports:
        raw = values[port.circuit - 1][port.name]
        ports.append({"circuit": port.circuit, "port": port.name, "sign": port.sign,
                      "value": raw, "signed_value": raw ^ (port.sign == "-")})
    if len({port["signed_value"] for port in ports}) < 2:
        raise SolverError("SAT counterexample failed independent gate-level replay")
    return {"circuit_1_inputs": inputs[0], "circuit_2_inputs": inputs[1], "outputs": ports}


def evaluate(circuits: list[Circuit], groups: list[Group], solver: MiniSat,
             folder: Path, timeout: float) -> dict:
    max_points = sum(len(c.outputs) for c in circuits)
    if max_points == 0:
        raise FormatError("both circuits have no output ports; score denominator would be zero")
    result = {
        "status": "VALID", "constraints_valid": True, "all_matching_correct": True,
        "points": 0, "max_points": max_points, "score_percent": 0.0,
        "proven_points": 0, "errors": [], "groups": [],
        "circuits": [{"path": c.path, "inputs": len(c.inputs), "outputs": len(c.outputs),
                      "gates": len(c.gates)} for c in circuits],
    }
    errors = check_constraints(circuits, groups)
    if errors:
        result.update(status="INVALID", constraints_valid=False, all_matching_correct=False, errors=errors)
        return result
    cnf, variables, output_groups = encode(circuits, groups)
    result["cnf"] = {"variables": cnf.variables, "clauses": len(cnf.clauses)}
    points = 0
    any_unknown = False
    any_failure = False
    for number, (group, differences) in enumerate(output_groups, 1):
        row = {"index": number, "line": group.line, "port_count": len(group.ports), "points": 0}
        if differences:
            # 加入 OR(differences) 表示「至少一個 signed output 不相同」。
            # 其餘 OUTGROUP 的等價關係絕不當成假設加入，避免循環證明。
            status, model, elapsed = solver.solve(cnf, [tuple(differences)], folder, f"group_{number:04}", timeout)
        else:
            # 規格僅要求恰好一個 Circuit I port，沒有明文要求 Circuit II port。
            # 單點群組依「全部 ports 等價」的字面規則為 vacuously true。
            status, model, elapsed = "UNSAT", {}, 0.0
            row["note"] = "singleton group; vacuous equivalence under the written rules"
        row["seconds"] = round(elapsed, 6)
        if status == "UNSAT":
            row.update(status="EQUIVALENT", points=len(group.ports))
            points += len(group.ports)
        elif status == "SAT":
            row.update(status="NOT_EQUIVALENT", counterexample=counterexample(circuits, variables, group, model))
            any_failure = True
        else:
            row["status"] = "UNKNOWN"
            any_unknown = True
        result["groups"].append(row)
    result["proven_points"] = points
    if any_unknown:
        result.update(status="UNKNOWN", all_matching_correct=False if any_failure else None,
                      points=None, score_percent=None)
    else:
        result.update(status="INCORRECT" if any_failure else "VALID",
                      all_matching_correct=not any_failure,
                      points=points, score_percent=100.0 * points / max_points)
    if not output_groups:
        result["note"] = "no OUTGROUP submitted; empty set of output claims, zero points"
    return result


def print_report(result: dict):
    print(f"Matching: {result['status']}")
    for error in result.get("errors", []):
        print(f"  ERROR: {error}")
    for group in result.get("groups", []):
        print(f"  OUTGROUP {group['index']} (line {group['line']}): {group['status']}; "
              f"{group['points']}/{group['port_count']} points")
        if "note" in group:
            print(f"    {group['note']}")
        if "counterexample" in group:
            cex = group["counterexample"]
            for key in ("circuit_1_inputs", "circuit_2_inputs"):
                print(f"    {key}: " + " ".join(f"{k}={v}" for k, v in cex[key].items()))
            print("    signed outputs: " + " ".join(
                f"{p['circuit']}{p['sign']}{p['port']}={p['signed_value']}" for p in cex["outputs"]))
    if result.get("points") is not None:
        print(f"Points: {result['points']} / {result['max_points']}")
        print(f"Score: {result['score_percent']:.6f}%")
    else:
        print("Score: UNKNOWN (verification incomplete)")
        if "proven_points" in result:
            print(f"Proven points: {result['proven_points']} / {result['max_points']}")
    if "note" in result:
        print(result["note"])


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("circuit_1", type=Path)
    parser.add_argument("circuit_2", type=Path)
    parser.add_argument("matching", type=Path)
    parser.add_argument("--minisat", default="minisat", help="MiniSAT executable (Linux path with --wsl)")
    parser.add_argument("--wsl", action="store_true", help="run Linux MiniSAT through Windows wsl.exe")
    parser.add_argument("--wsl-distro", help="WSL distribution; implies --wsl")
    parser.add_argument("--timeout", type=float, default=300, help="seconds per OUTGROUP (default: 300)")
    parser.add_argument("--json", type=Path, dest="json_path", help="write machine-readable report")
    parser.add_argument("--keep-cnf", action="store_true", help="keep generated CNF/result files in cwd")
    args = parser.parse_args(argv)
    if not math.isfinite(args.timeout) or args.timeout <= 0:
        parser.error("--timeout must be a finite positive number")
    folder = None
    result = None
    try:
        circuits = [read_circuit(args.circuit_1), read_circuit(args.circuit_2)]
        try:
            groups = read_matching(args.matching)
        except FormatError as exc:
            # matching 語法錯誤也是整個 case 零分；電路錯誤則無法評分。
            maximum = sum(len(c.outputs) for c in circuits)
            result = {"status": "INVALID", "constraints_valid": False, "all_matching_correct": False,
                      "points": 0, "max_points": maximum, "score_percent": 0.0,
                      "errors": [str(exc)], "groups": []}
        if result is None:
            folder = Path(tempfile.mkdtemp(prefix=".verification-", dir=Path.cwd()))
            solver = MiniSat(args.minisat, args.wsl or bool(args.wsl_distro), args.wsl_distro)
            result = evaluate(circuits, groups, solver, folder, args.timeout)
        if folder and args.keep_cnf:
            result["artifacts"] = str(folder.resolve())
        print_report(result)
        if args.json_path:
            args.json_path.write_text(json.dumps(result, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        return {"VALID": 0, "INVALID": 1, "INCORRECT": 1, "UNKNOWN": 2}[result["status"]]
    except (OSError, UnicodeError, FormatError, SolverError) as exc:
        error_result = {"status": "ERROR", "points": None, "score_percent": None, "errors": [str(exc)]}
        print_report(error_result)
        if args.json_path:
            try:
                args.json_path.write_text(json.dumps(error_result, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
            except OSError as write_error:
                print(f"Cannot write JSON report: {write_error}", file=sys.stderr)
        return 2
    finally:
        if folder and not args.keep_cnf:
            shutil.rmtree(folder)


if __name__ == "__main__":
    raise SystemExit(main())
