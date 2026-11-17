#include "abc_converter.hpp"
#include "maxsat.hpp"

#include <cstdlib>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void usage() {
    std::cout << "Usage:\n"
              << "  bmatch --prepare CIRCUIT_1.v CIRCUIT_2.v [--abc PATH] [--out-dir DIR]\n"
              << "  bmatch --solve-wcnf FILE [--solver PATH] [--timeout SECONDS] [--out-dir DIR]\n"
              << "\n"
              << "--prepare loads circuits as AIGs; matching encoding is not implemented yet.\n"
              << "--solve-wcnf tests the general Partial MaxSAT solver interface.\n"
              << "Default output: maxsat_output; default timeout: 300 seconds.\n";
}

void print_result(std::ostream& stream, const lsv::maxsat::Result& result) {
    stream << "Status: " << lsv::maxsat::status_name(result.status) << '\n'
           << "Timed out: " << (result.timed_out ? "yes" : "no") << '\n';
    if (result.cost) {
        stream << "Unsatisfied soft weight: " << *result.cost << '\n';
    }
    if (result.has_model()) {
        stream << "v";
        for (std::size_t variable = 1; variable < result.model.size(); ++variable) {
            stream << ' ' << (result.value(static_cast<int>(variable)) ? "" : "-") << variable;
        }
        stream << " 0\n";
    }
    stream << "Seconds: " << result.seconds << '\n'
           << "WCNF: " << result.formula_path.string() << '\n'
           << "Solver log: " << result.log_path.string() << '\n';
}

}  // namespace

int main(int argc, char** argv) {
    try {
        std::vector<std::string> circuits;
        std::string wcnf;
        std::string abc = std::getenv("ABC") ? std::getenv("ABC") : "abc";
        std::string executable = std::getenv("MAXSAT_SOLVER") ? std::getenv("MAXSAT_SOLVER") :
                                 ".tools/open-wbo/open-wbo_release";
        lsv::maxsat::SolveOptions options;
        bool prepare = false;
        bool solve = false;
        for (int i = 1; i < argc; ++i) {
            const std::string argument = argv[i];
            const auto value = [&]() -> std::string {
                if (++i == argc || std::string(argv[i]).empty()) {
                    throw std::runtime_error("Missing value for " + argument);
                }
                return argv[i];
            };
            if (argument == "--help" || argument == "-h") {
                usage();
                return 0;
            } else if (argument == "--prepare") {
                prepare = true;
            } else if (argument == "--solve-wcnf") {
                solve = true;
                wcnf = value();
            } else if (argument == "--abc") {
                abc = value();
            } else if (argument == "--solver") {
                executable = value();
            } else if (argument == "--out-dir") {
                options.artifact_directory = value();
            } else if (argument == "--timeout") {
                const auto text = value();
                std::size_t used = 0;
                options.timeout_seconds = std::stod(text, &used);
                if (used != text.size()) {
                    throw std::runtime_error("Invalid timeout value");
                }
            } else if (argument.rfind("--", 0) == 0) {
                throw std::runtime_error("Unknown option: " + argument);
            } else {
                circuits.push_back(argument);
            }
        }
        if (prepare == solve || (prepare && circuits.size() != 2) || (solve && !circuits.empty())) {
            usage();
            throw std::runtime_error("Choose --prepare with two circuits OR --solve-wcnf with one formula");
        }
        if (prepare) {
            const auto converted = lsv::convert_circuits(
                circuits[0], circuits[1], options.artifact_directory / "aig", abc);
            for (std::size_t i = 0; i < converted.size(); ++i) {
                std::cout << "Circuit " << i + 1 << ": PI=" << converted[i].aig.inputs.size()
                          << " PO=" << converted[i].aig.outputs.size()
                          << " AND=" << converted[i].aig.gates.size() << '\n';
            }
            // 後續在這裡接上使用者指定的 matching encoder：
            // 1. 將 converted[0/1].aig 交給 encoder。
            // 2. encoder 用 Formula::new_variable/add_hard_clause/add_soft_clause 建模。
            // 3. 透過 maxsat::Solver::solve 求解，再依變數定義解碼 matching。
            // 尚未定義建模前，不求解空公式，也不輸出假的 matching 檔案。
            std::cout << "PREPARED: AIGs loaded. Matching variables/constraints are not defined yet.\n"
                      << "No matching formula was solved and no matching output was generated.\n";
            return 0;
        }
        const auto formula = lsv::maxsat::Formula::read_wcnf(wcnf);
        lsv::maxsat::OpenWboSolver solver(executable);
        const auto result = solver.solve(formula, options);
        const auto report_path = result.log_path.parent_path() / "result.txt";
        std::ofstream report(report_path);
        if (!report) {
            throw std::runtime_error("Cannot write MaxSAT result report");
        }
        print_result(report, result);
        report.close();
        if (!report) {
            throw std::runtime_error("Failed while writing MaxSAT result report");
        }
        print_result(std::cout, result);
        std::cout << "Report: " << report_path.string() << '\n';
        return result.status == lsv::maxsat::Status::Optimal ||
               result.status == lsv::maxsat::Status::Unsatisfiable ? 0 : 2;
    } catch (const std::exception& error) {
        std::cerr << "ERROR: " << error.what() << '\n';
        return 1;
    }
}
