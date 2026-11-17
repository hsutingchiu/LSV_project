#include "abc_converter.hpp"
#include "aig_cnf.hpp"

#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <random>
#include <set>
#include <stdexcept>
#include <string>

namespace fs = std::filesystem;
namespace mx = lsv::maxsat;

namespace {

void require(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

template <class Function>
void expect_failure(Function function, const std::string& message) {
    bool failed = false;
    try {
        function();
    } catch (const std::exception&) {
        failed = true;
    }
    require(failed, message);
}

struct Directory {
    Directory() {
        auto pattern = (fs::temp_directory_path() / "lsv-cnf-test-XXXXXX").string();
        std::vector<char> buffer(pattern.begin(), pattern.end());
        buffer.push_back('\0');
        const auto created = ::mkdtemp(buffer.data());
        require(created != nullptr, "Cannot create test directory");
        path = created;
    }
    ~Directory() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
    fs::path path;
};

bool value(mx::Literal literal, const mx::Model& model) {
    return literal > 0 ? model[literal] == 1 : model[-literal] == 0;
}

bool accepts(const mx::Formula& formula, const mx::Model& model) {
    try {
        formula.evaluate(model);
        return true;
    } catch (const std::runtime_error&) {
        return false;
    }
}

lsv::Aig first_circuit() {
    lsv::Aig aig;
    aig.max_variable = 6;
    aig.inputs = {2, 4, 6};  // 第三個 PI 不在任何 output cone，仍須自由分配。
    aig.gates = {{8, 2, 5}, {10, 9, 1}, {12, 10, 0}};
    aig.outputs = {8, 9, 10, 12, 0, 1, 2, 2, 3};
    return aig;
}

lsv::Aig second_circuit() {
    lsv::Aig aig;
    aig.max_variable = 4;
    aig.inputs = {2, 4};
    aig.gates = {{6, 3, 4}, {8, 7, 1}};
    aig.outputs = {6, 8, 0, 1};
    return aig;
}

void check_outputs(const lsv::Aig& aig, const lsv::AigCnfEncoding& encoding, const mx::Model& model) {
    std::vector<bool> inputs;
    for (const auto literal : encoding.input_literals) {
        inputs.push_back(value(literal, model));
    }
    const auto expected = aig.evaluate(inputs);
    for (std::size_t i = 0; i < expected.size(); ++i) {
        require(value(encoding.output_literals[i], model) == expected[i], "CNF output disagrees with AIG simulation");
    }
}

void test_truth_tables() {
    // 逐一窮舉 gate output、兩個 inputs、constant variable 的所有取值。
    // 同時覆蓋 fanin 的四種 inversion phase，確保編碼是完整雙向等價。
    for (unsigned phases = 0; phases < 4; ++phases) {
        lsv::Aig aig;
        aig.max_variable = 3;
        aig.inputs = {2, 4};
        aig.gates = {{6, 2U ^ (phases & 1U), 4U ^ ((phases >> 1) & 1U)}};
        aig.outputs = {6, 7};
        mx::Formula formula;
        const auto encoded = lsv::encode_aig(aig, formula);
        require(formula.soft_clauses().empty(), "AIG encoder added soft clauses");
        for (unsigned bits = 0; bits < 16; ++bits) {
            mx::Model model(5, 0);
            for (unsigned variable = 1; variable <= 4; ++variable) {
                model[variable] = (bits >> (variable - 1)) & 1U;
            }
            const bool a = value(encoded.input_literals[0], model) != static_cast<bool>(phases & 1U);
            const bool b = value(encoded.input_literals[1], model) != static_cast<bool>((phases >> 1) & 1U);
            const bool expected = !value(encoded.literal(0), model) &&
                                  value(encoded.output_literals[0], model) == (a && b);
            require(accepts(formula, model) == expected, "AND CNF truth table mismatch");
        }
    }
    std::cout << "[PASS] exhaustive AND equivalence with all fanin phases\n";
}

void test_independence_and_projection(const fs::path& directory) {
    const auto first = first_circuit();
    const auto second = second_circuit();
    const auto encoded = lsv::encode_circuit_pair(first, second);
    require(encoded.formula.variable_count() == 12 && encoded.formula.hard_clauses().size() == 17 &&
            encoded.formula.soft_clauses().empty(), "Unexpected circuit pair encoding size");
    std::set<int> variables(encoded.circuits[0].node_variables.begin(), encoded.circuits[0].node_variables.end());
    for (const auto variable : encoded.circuits[1].node_variables) {
        require(variables.count(variable) == 0, "Circuit variable ids overlap");
    }
    std::map<std::vector<bool>, unsigned> completions;
    for (unsigned bits = 0; bits < (1U << 12); ++bits) {
        mx::Model model(13, 0);
        for (unsigned variable = 1; variable <= 12; ++variable) {
            model[variable] = (bits >> (variable - 1)) & 1U;
        }
        if (!accepts(encoded.formula, model)) {
            continue;
        }
        check_outputs(first, encoded.circuits[0], model);
        check_outputs(second, encoded.circuits[1], model);
        std::vector<bool> key;
        for (const auto& circuit : encoded.circuits) {
            for (const auto literal : circuit.input_literals) {
                key.push_back(value(literal, model));
            }
        }
        ++completions[key];
    }
    require(completions.size() == 32, "Some independent PI combinations were constrained");
    for (const auto& entry : completions) {
        require(entry.second == 1, "PI assignment does not uniquely determine all internal nodes");
    }

    const auto cnf_path = directory / "circuits.cnf";
    encoded.formula.write_cnf(cnf_path);
    std::ifstream stream(cnf_path);
    std::string p, type;
    unsigned variable_count = 0, clause_count = 0;
    stream >> p >> type >> variable_count >> clause_count;
    require(p == "p" && type == "cnf" && variable_count == 12 && clause_count == 17, "Wrong DIMACS CNF header");
    for (const auto& clause : encoded.formula.hard_clauses()) {
        for (const auto expected : clause) {
            int literal = 0;
            require(static_cast<bool>(stream >> literal) && literal == expected, "CNF clause changed on disk");
        }
        int end = 1;
        require(static_cast<bool>(stream >> end) && end == 0, "Missing CNF clause terminator");
    }
    std::string extra;
    require(!(stream >> extra), "Unexpected trailing CNF data");
    const auto wcnf_path = directory / "circuits.wcnf";
    encoded.formula.write_wcnf(wcnf_path);
    const auto restored = mx::Formula::read_wcnf(wcnf_path);
    require(restored.hard_clauses() == encoded.formula.hard_clauses() && restored.soft_clauses().empty(),
            "WCNF changed hard clauses to soft");
    std::cout << "[PASS] independent circuits, unique extensions, constants, aliases, CNF/WCNF output\n";
}

void test_append_and_validation(const fs::path& directory) {
    mx::Formula formula;
    formula.new_variable();
    formula.add_hard_clause({1});
    formula.add_soft_clause(3, {-1});
    const auto encoded = lsv::encode_aig(first_circuit(), formula);
    require(encoded.node_variables[0] == 2 && encoded.hard_clause_begin == 1 &&
            encoded.hard_clause_count == 10 && formula.soft_clauses().size() == 1 &&
            formula.soft_clauses()[0].weight == 3, "Encoder did not append safely to existing formula");
    expect_failure([&] { formula.write_cnf(directory / "invalid.cnf"); }, "Plain CNF silently discarded soft clauses");
    expect_failure([&] { encoded.literal(100); }, "Invalid AIG literal accepted");
    const auto expect_invalid = [](const lsv::Aig& aig) {
        mx::Formula original;
        original.new_variable();
        original.add_hard_clause({1});
        expect_failure([&] { lsv::encode_aig(aig, original); }, "Malformed AIG was accepted");
        require(original.variable_count() == 1 && original.hard_clauses().size() == 1,
                "Malformed AIG partially modified formula");
    };
    auto bad = first_circuit();
    bad.gates[0].first = 8;  // self-cycle
    expect_invalid(bad);
    bad = first_circuit();
    bad.inputs[1] = bad.inputs[0];
    expect_invalid(bad);
    bad = first_circuit();
    bad.outputs[0] = 100;
    expect_invalid(bad);
    bad = first_circuit();
    bad.gates[0].output = 9;
    expect_invalid(bad);
    bad = first_circuit();
    bad.max_variable = 7;
    expect_invalid(bad);
    lsv::Aig constant;
    constant.outputs = {0, 1};
    mx::Formula constants;
    const auto mapping = lsv::encode_aig(constant, constants);
    require(constants.variable_count() == 1 && constants.hard_clauses().size() == 1 &&
            mapping.output_literals[0] == 1 && mapping.output_literals[1] == -1 &&
            accepts(constants, {0, 0}) && !accepts(constants, {0, 1}), "Constant-only AIG failed");
    std::cout << "[PASS] append offsets, graph validation, constant-only circuits\n";
}

void test_real_solver(const std::string& executable, const fs::path& directory) {
    const auto first = first_circuit();
    const auto second = second_circuit();
    auto problem = lsv::encode_circuit_pair(first, second);
    const std::array<std::vector<bool>, 2> inputs = {{{true, false, true}, {false, true}}};
    const std::array<const lsv::Aig*, 2> aigs = {&first, &second};
    std::map<mx::Literal, bool> outputs;
    for (std::size_t circuit = 0; circuit < 2; ++circuit) {
        const auto& encoding = problem.circuits[circuit];
        for (std::size_t i = 0; i < inputs[circuit].size(); ++i) {
            const auto literal = encoding.input_literals[i];
            problem.formula.add_hard_clause({inputs[circuit][i] ? literal : -literal});
        }
        const auto expected = aigs[circuit]->evaluate(inputs[circuit]);
        for (std::size_t i = 0; i < expected.size(); ++i) {
            outputs.emplace(encoding.output_literals[i], expected[i]);
        }
    }
    mx::OpenWboSolver solver(executable);
    mx::SolveOptions options;
    options.artifact_directory = directory / "solver";
    options.timeout_seconds = 10;
    const auto result = solver.solve(problem.formula, options);
    require(result.status == mx::Status::Optimal && result.cost == 0, "Encoded circuit hard clauses are not SAT");
    check_outputs(first, problem.circuits[0], result.model);
    check_outputs(second, problem.circuits[1], result.model);
    // 固定 PI 後，強制任一 output 與 AIG 模擬值相反都應 UNSAT。
    for (const auto& output : outputs) {
        auto wrong = problem.formula;
        wrong.add_hard_clause({output.second ? -output.first : output.first});
        require(solver.solve(wrong, options).status == mx::Status::Unsatisfiable,
                "CNF allowed an incorrect output value");
    }
    std::cout << "[PASS] Open-WBO models agree with AIG; wrong output assertions are UNSAT\n";
}

void fill_model(const lsv::Aig& aig, const lsv::AigCnfEncoding& encoding,
                std::mt19937& generator, mx::Model& model) {
    std::vector<bool> nodes(static_cast<std::size_t>(aig.max_variable) + 1, false);
    model[encoding.node_variables[0]] = 0;
    for (const auto literal : aig.inputs) {
        const auto node = literal >> 1;
        nodes[node] = (generator() & 1U) != 0;
        model[encoding.node_variables[node]] = nodes[node];
    }
    const auto read = [&nodes](lsv::Literal literal) {
        return nodes[literal >> 1] != static_cast<bool>(literal & 1U);
    };
    for (const auto& gate : aig.gates) {
        const auto node = gate.output >> 1;
        nodes[node] = read(gate.first) && read(gate.second);
        model[encoding.node_variables[node]] = nodes[node];
    }
    check_outputs(aig, encoding, model);
}

void test_benchmarks(const std::string& abc, const fs::path& root, const fs::path& directory) {
    std::mt19937 generator(2023);
    unsigned pairs = 0;
    for (const auto& collection : {root / "ProblemA_testcase", root / "ProblemA_hidden"}) {
        if (!fs::is_directory(collection)) {
            continue;
        }
        for (const auto& entry : fs::recursive_directory_iterator(collection)) {
            if (entry.path().filename() != "circuit_1.v") {
                continue;
            }
            const auto converted = lsv::convert_circuits(
                entry.path(), entry.path().parent_path() / "circuit_2.v",
                directory / entry.path().parent_path().filename(), abc);
            const auto& first = converted[0].aig;
            const auto& second = converted[1].aig;
            const auto problem = lsv::encode_circuit_pair(first, second);
            require(problem.formula.soft_clauses().empty() && problem.formula.hard_clauses().size() ==
                    3 * (first.gates.size() + second.gates.size()) + 2, "Benchmark clause counts incorrect");
            for (unsigned trial = 0; trial < 3; ++trial) {
                mx::Model model(static_cast<std::size_t>(problem.formula.variable_count()) + 1, 0);
                fill_model(first, problem.circuits[0], generator, model);
                fill_model(second, problem.circuits[1], generator, model);
                require(problem.formula.evaluate(model) == 0, "Benchmark AIG simulation violates generated CNF");
                if (!first.gates.empty()) {
                    model[problem.circuits[0].node_variables[first.gates[0].output >> 1]] ^= 1;
                    require(!accepts(problem.formula, model), "Benchmark CNF failed to reject a wrong internal value");
                }
            }
            ++pairs;
        }
    }
    require(pairs != 0, "No benchmark pairs found");
    std::cout << "[PASS] hard CNF and simulation for " << pairs * 2 << " benchmark circuits\n";
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 4, "Usage: test_aig_cnf ABC MAXSAT_SOLVER PROJECT_ROOT");
        Directory directory;
        test_truth_tables();
        test_independence_and_projection(directory.path);
        test_append_and_validation(directory.path);
        test_real_solver(argv[2], directory.path);
        test_benchmarks(argv[1], fs::absolute(argv[3]), directory.path);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "[FAIL] " << error.what() << '\n';
        return 1;
    }
}
