#include "maxsat.hpp"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <unistd.h>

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
        auto pattern = (fs::temp_directory_path() / "lsv-maxsat-test-XXXXXX").string();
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

void write(const fs::path& path, const std::string& text) {
    std::ofstream stream(path);
    stream << text;
    require(static_cast<bool>(stream), "Cannot write test fixture");
}

mx::Formula example(mx::Weight unit = 1) {
    mx::Formula formula;
    const auto first = formula.new_variable();
    const auto second = formula.new_variable();
    formula.add_hard_clause({first, second});
    formula.add_soft_clause(3 * unit, {-first});
    formula.add_soft_clause(2 * unit, {-second});
    return formula;
}

void test_formula(const fs::path& directory) {
    auto formula = example();
    const auto path = directory / "formula with spaces.wcnf";
    formula.write_wcnf(path);
    const auto restored = mx::Formula::read_wcnf(path);
    require(restored.variable_count() == 2 && restored.total_soft_weight() == 5 &&
            restored.hard_clauses().size() == 1 && restored.soft_clauses().size() == 2,
            "WCNF roundtrip lost formula metadata");
    require(restored.evaluate({0, 0, 1}) == 2, "WCNF roundtrip changed semantics");
    expect_failure([&] { formula.add_hard_clause({0}); }, "Zero literal accepted");
    expect_failure([&] { formula.add_hard_clause({3}); }, "Unallocated variable accepted");
    expect_failure([&] { formula.add_hard_clause({std::numeric_limits<int>::min()}); }, "INT_MIN accepted");
    expect_failure([&] { formula.add_soft_clause(0, {1}); }, "Zero soft weight accepted");
    expect_failure([&] { formula.add_soft_clause(std::numeric_limits<mx::Weight>::max(), {1}); },
                   "Weight overflow accepted");
    expect_failure([&] { formula.evaluate({0, 0, 0}); }, "Hard violation accepted");
    expect_failure([&] { formula.evaluate({0, 1}); }, "Incomplete model accepted");
    for (const auto& text : {
             "p wcnf 1 1 3\n1 2 0\n", "p wcnf 1 2 3\n1 1 0\n",
             "p wcnf 1 1 3\n1 1\n", "p wcnf 1 1 3\n0 1 0\n",
             "p wcnf 1 1 3\n3 1 0\np wcnf 1 0 1\n", "1 1 0\n",
             "p wcnf 1 2 2\n1 1 0\n1 -1 0\n"}) {
        write(path, text);
        expect_failure([&] { mx::Formula::read_wcnf(path); }, "Invalid WCNF accepted");
    }
    write(path, "c comment\np wcnf 2 2 4\n4 1\nc clause continuation\n2 0\n3 -1 0\n");
    require(mx::Formula::read_wcnf(path).evaluate({0, 0, 1}) == 0, "Multiline WCNF failed");
    std::cout << "[PASS] formula API, WCNF roundtrip, validation\n";
}

void test_solver(const std::string& executable, const fs::path& directory) {
    mx::OpenWboSolver solver(executable);
    mx::SolveOptions options;
    options.artifact_directory = directory / "solver output ; spaces";
    options.timeout_seconds = 10;
    auto formula = example();
    auto result = solver.solve(formula, options);
    require(result.status == mx::Status::Optimal && result.cost == 2 &&
            !result.value(1) && result.value(2), "Weighted Partial MaxSAT example failed");
    const auto first_log = result.log_path;
    formula.add_hard_clause({-2});
    result = solver.solve(formula, options);
    require(result.status == mx::Status::Optimal && result.cost == 3 && result.value(1) &&
            !result.value(2) && result.log_path != first_log, "Adding constraints and solving again failed");
    const auto big = mx::Weight(1) << 40;
    result = solver.solve(example(big), options);
    require(result.status == mx::Status::Optimal && result.cost == 2 * big, "64-bit weights failed");

    mx::Formula hard_only;
    hard_only.new_variable();
    hard_only.new_variable();  // 未使用的變數可在回傳 model 中安全補 false。
    hard_only.add_hard_clause({1});
    result = solver.solve(hard_only, options);
    require(result.status == mx::Status::Optimal && result.cost == 0 && result.value(1), "Hard-only failed");
    hard_only.add_hard_clause({-1});
    result = solver.solve(hard_only, options);
    require(result.status == mx::Status::Unsatisfiable && !result.has_model() && !result.cost,
            "Hard UNSAT was not distinguished");

    mx::Formula unweighted;
    unweighted.new_variable();
    unweighted.add_soft_clause(1, {1});
    unweighted.add_soft_clause(1, {-1});
    require(solver.solve(unweighted, options).cost == 1, "Unweighted MaxSAT failed");
    unweighted.add_soft_clause(5, {});
    require(solver.solve(unweighted, options).cost == 6, "Empty soft clause cost lost");

    mx::Formula empty;
    result = solver.solve(empty, options);
    require(result.status == mx::Status::Optimal && result.cost == 0 && result.has_model(), "Empty formula failed");
    empty.add_soft_clause(7, {});
    require(solver.solve(empty, options).cost == 7, "Zero-variable constant objective failed");
    empty.add_hard_clause({});
    require(solver.solve(empty, options).status == mx::Status::Unsatisfiable, "Empty hard clause failed");
    expect_failure([&] { mx::OpenWboSolver("/no/such/maxsat").solve(formula, options); },
                   "Missing solver not reported");
    options.timeout_seconds = -1;
    expect_failure([&] { solver.solve(formula, options); }, "Negative timeout accepted");
    std::cout << "[PASS] real Open-WBO: optimal, UNSAT, weights, empty clauses, repeated solves\n";
}

void test_random_oracle(const std::string& executable, const fs::path& directory) {
    std::mt19937 generator(2023);
    mx::OpenWboSolver solver(executable);
    mx::SolveOptions options;
    options.artifact_directory = directory / "random";
    options.timeout_seconds = 10;
    for (unsigned trial = 0; trial < 30; ++trial) {
        mx::Formula formula;
        for (unsigned i = 0; i < 4; ++i) {
            formula.new_variable();
        }
        for (unsigned i = 0; i < 10; ++i) {
            mx::Clause clause;
            const auto length = generator() % 3 + 1;
            for (unsigned j = 0; j < length; ++j) {
                const int variable = static_cast<int>(generator() % 4 + 1);
                clause.push_back(generator() % 2 ? variable : -variable);
            }
            if (generator() % 3 == 0) {
                formula.add_hard_clause(clause);
            } else {
                formula.add_soft_clause(generator() % 9 + 1, clause);
            }
        }
        std::optional<mx::Weight> optimum;
        for (unsigned bits = 0; bits < 16; ++bits) {
            mx::Model model(5, 0);
            for (unsigned variable = 1; variable <= 4; ++variable) {
                model[variable] = (bits >> (variable - 1)) & 1U;
            }
            try {
                const auto cost = formula.evaluate(model);
                if (!optimum || cost < *optimum) {
                    optimum = cost;
                }
            } catch (const std::runtime_error&) {
                // 此 assignment 違反 hard clauses，窮舉時直接略過。
            }
        }
        const auto result = solver.solve(formula, options);
        require(optimum ? result.status == mx::Status::Optimal && result.cost == optimum :
                          result.status == mx::Status::Unsatisfiable,
                "Open-WBO disagrees with exhaustive oracle at trial " + std::to_string(trial));
    }
    std::cout << "[PASS] 30 random formulas vs exhaustive optimum\n";
}

// 同一個 C++ test executable 也扮演可控制的 solver，測試異常與逾時路徑。
int fake_solver() {
    const std::string mode = std::getenv("LSV_TEST_MAXSAT_REPLY") ? std::getenv("LSV_TEST_MAXSAT_REPLY") : "";
    if (mode == "sleep") {
        std::this_thread::sleep_for(std::chrono::seconds(3));
        return 40;
    }
    if (mode == "bad-cost") {
        std::cout << "o 99\ns OPTIMUM FOUND\nv 1\n";
        return 30;
    }
    if (mode == "bad-model") {
        std::cout << "o 0\ns OPTIMUM FOUND\nv -1\n";
        return 30;
    }
    if (mode == "contradiction") {
        std::cout << "o 3\ns OPTIMUM FOUND\nv 1\n";
        return 20;
    }
    if (mode == "missing-status") {
        std::cout << "c No status produced\n";
        return 0;
    }
    if (mode == "unknown") {
        std::cout << "s UNKNOWN\n";
        return 40;
    }
    if (mode == "partial-line") {
        std::cout << "o 3\ns OPTIMUM FOUND\nv -" << std::flush;
        std::this_thread::sleep_for(std::chrono::seconds(3));
        return 40;
    }
    std::cout << "o 3\ns SATISFIABLE\nv 1\n" << std::flush;
    if (mode == "feasible-timeout") {
        std::this_thread::sleep_for(std::chrono::seconds(3));
        return 40;
    }
    return 10;
}

void test_protocol(const fs::path& self, const fs::path& directory) {
    mx::Formula formula;
    formula.new_variable();
    formula.add_hard_clause({1});
    formula.add_soft_clause(3, {-1});
    mx::OpenWboSolver solver(self.string());
    mx::SolveOptions options;
    options.timeout_seconds = 5;
    options.artifact_directory = directory / "protocol";
    for (const auto& mode : {"bad-cost", "bad-model", "contradiction", "missing-status"}) {
        ::setenv("LSV_TEST_MAXSAT_REPLY", mode, 1);
        expect_failure([&] { solver.solve(formula, options); }, "Invalid solver response accepted");
    }
    ::setenv("LSV_TEST_MAXSAT_REPLY", "unknown", 1);
    require(solver.solve(formula, options).status == mx::Status::Unknown, "UNKNOWN misclassified");
    ::setenv("LSV_TEST_MAXSAT_REPLY", "feasible", 1);
    auto result = solver.solve(formula, options);
    require(result.status == mx::Status::Feasible && result.cost == 3, "Feasible misclassified as optimal");

    options.timeout_seconds = 0.05;
    for (const auto& mode : {"sleep", "partial-line", "feasible-timeout"}) {
        ::setenv("LSV_TEST_MAXSAT_REPLY", mode, 1);
        result = solver.solve(formula, options);
        const auto expected = std::string(mode) == "feasible-timeout" ? mx::Status::Feasible : mx::Status::Unknown;
        require(result.timed_out && result.status == expected && result.seconds < 2,
                "Timeout did not stop the solver or was misclassified");
    }
    ::unsetenv("LSV_TEST_MAXSAT_REPLY");
    std::cout << "[PASS] malformed responses, feasible/unknown, actual process timeout\n";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::string(argv[1]) == "-algorithm=4") {
        return fake_solver();
    }
    try {
        require(argc == 2, "Usage: test_maxsat /path/to/open-wbo_release");
        Directory directory;
        test_formula(directory.path);
        test_solver(argv[1], directory.path);
        test_random_oracle(argv[1], directory.path);
        test_protocol(fs::read_symlink("/proc/self/exe"), directory.path);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "[FAIL] " << error.what() << '\n';
        return 1;
    }
}
