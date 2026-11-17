#include "abc_converter.hpp"
#include "aig_cnf.hpp"
#include "maxsat.hpp"

#include <array>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

void usage() {
    std::cout << "Usage:\n"
              << "  bmatch --prepare CIRCUIT_1.v CIRCUIT_2.v [--abc PATH] [--out-dir DIR]\n"
              << "  bmatch --encode-aig CIRCUIT_1.aig CIRCUIT_2.aig [--out-dir DIR]\n"
              << "  bmatch --solve-wcnf FILE [--solver PATH] [--timeout SECONDS] [--out-dir DIR]\n"
              << "\n"
              << "--prepare converts Verilog to AIG and encodes both circuits as hard CNF.\n"
              << "--encode-aig encodes existing binary AIGER files as hard CNF.\n"
              << "Matching relations and objective are not implemented yet.\n"
              << "--solve-wcnf tests the general Partial MaxSAT solver interface.\n"
              << "Default output: maxsat_output; default timeout: 300 seconds.\n";
}

std::string tsv_field(const std::string& text) {
    std::string result;
    for (const char ch : text) {
        switch (ch) {
        case '\\': result += "\\\\"; break;
        case '\t': result += "\\t"; break;
        case '\n': result += "\\n"; break;
        case '\r': result += "\\r"; break;
        default: result += ch; break;
        }
    }
    return result;
}

void write_variable_map(const std::filesystem::path& path, const std::array<lsv::Aig, 2>& aigs,
                        const std::array<lsv::AigCnfEncoding, 2>& encodings) {
    std::ofstream stream(path);
    if (!stream) {
        throw std::runtime_error("Cannot write CNF variable map: " + path.string());
    }
    stream << "circuit\tkind\tindex\taig_literal\tsat_literal\tname\n";
    for (std::size_t circuit = 0; circuit < aigs.size(); ++circuit) {
        const auto& aig = aigs[circuit];
        const auto& encoding = encodings[circuit];
        for (std::size_t node = 0; node < encoding.node_variables.size(); ++node) {
            stream << circuit + 1 << "\tnode\t" << node << '\t' << 2 * node << '\t'
                   << encoding.node_variables[node] << "\t-\n";
        }
        const auto ports = [&](const char* kind, const std::vector<lsv::Literal>& literals,
                               const std::vector<lsv::maxsat::Literal>& sat_literals,
                               const std::vector<std::string>& names) {
            for (std::size_t index = 0; index < literals.size(); ++index) {
                stream << circuit + 1 << '\t' << kind << '\t' << index << '\t'
                       << literals[index] << '\t' << sat_literals[index] << '\t'
                       << (names.empty() ? "" : tsv_field(names[index])) << '\n';
            }
        };
        ports("input", aig.inputs, encoding.input_literals, aig.input_names);
        ports("output", aig.outputs, encoding.output_literals, aig.output_names);
    }
    stream.close();
    if (!stream) {
        throw std::runtime_error("Failed while writing CNF variable map");
    }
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
        bool encode_aigs = false;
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
            } else if (argument == "--encode-aig") {
                encode_aigs = true;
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
        if (static_cast<int>(prepare) + static_cast<int>(encode_aigs) + static_cast<int>(solve) != 1 ||
            ((prepare || encode_aigs) && circuits.size() != 2) || (solve && !circuits.empty())) {
            usage();
            throw std::runtime_error("Choose --prepare / --encode-aig with two circuits OR --solve-wcnf with one formula");
        }
        if (prepare || encode_aigs) {
            std::array<lsv::Aig, 2> aigs;
            if (prepare) {
                auto converted = lsv::convert_circuits(
                    circuits[0], circuits[1], options.artifact_directory / "aig", abc);
                aigs = {std::move(converted[0].aig), std::move(converted[1].aig)};
            } else {
                aigs = {lsv::Aig::read_binary(circuits[0]), lsv::Aig::read_binary(circuits[1])};
            }
            auto problem = lsv::encode_circuit_pair(aigs[0], aigs[1]);
            // 第一部分：problem.formula 已包含兩份電路的所有 hard clauses。
            // 後續在此使用 problem.circuits 的 node / PI / PO mapping 加上
            // 使用者指定的 matching variables、constraints 與 soft objective。
            // 目前不求解 matching，也不輸出假的 matching 結果。
            std::filesystem::create_directories(options.artifact_directory);
            const auto cnf_path = options.artifact_directory / "circuits.cnf";
            const auto wcnf_path = options.artifact_directory / "circuits.wcnf";
            const auto map_path = options.artifact_directory / "circuit_variables.tsv";
            problem.formula.write_cnf(cnf_path);
            problem.formula.write_wcnf(wcnf_path);
            write_variable_map(map_path, aigs, problem.circuits);
            for (std::size_t i = 0; i < aigs.size(); ++i) {
                std::cout << "Circuit " << i + 1 << ": PI=" << aigs[i].inputs.size()
                          << " PO=" << aigs[i].outputs.size() << " AND=" << aigs[i].gates.size()
                          << " SAT variables=" << problem.circuits[i].node_variables.size()
                          << " hard clauses=" << problem.circuits[i].hard_clause_count << '\n';
            }
            std::cout << "Total: variables=" << problem.formula.variable_count()
                      << " hard=" << problem.formula.hard_clauses().size()
                      << " soft=" << problem.formula.soft_clauses().size() << '\n'
                      << "CNF: " << cnf_path.string() << '\n'
                      << "WCNF: " << wcnf_path.string() << '\n'
                      << "Variable map: " << map_path.string() << '\n'
                      << "ENCODED: circuit logic only; matching relations/objective are not defined yet.\n";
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
