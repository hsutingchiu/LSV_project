#include "abc_converter.hpp"
#include "aig_cnf.hpp"
#include "maxsat.hpp"
#include "matching.hpp"
#include "contest_input.hpp"

#include <array>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

void usage() {
    std::cout << "Usage:\n"
              << "  bmatch INPUT [MATCH_OUTPUT] [--abc PATH] [matching options]\n"
              << "  bmatch --input INPUT [--output MATCH_OUTPUT] [matching options]\n"
              << "  bmatch --prepare CIRCUIT_1.v CIRCUIT_2.v [--abc PATH] [--out-dir DIR]\n"
              << "  bmatch --encode-aig CIRCUIT_1.aig CIRCUIT_2.aig [--out-dir DIR]\n"
              << "  bmatch --match CIRCUIT_1.v CIRCUIT_2.v [--abc PATH] [matching options]\n"
              << "  bmatch --match-aig CIRCUIT_1.aig CIRCUIT_2.aig [matching options]\n"
              << "  bmatch --solve-wcnf FILE [--solver PATH] [--timeout SECONDS] [--out-dir DIR]\n"
              << "\n"
              << "--prepare converts Verilog to AIG and encodes both circuits as hard CNF.\n"
              << "--encode-aig encodes existing binary AIGER files as hard CNF.\n"
              << "--match / --match-aig implement reference/Copy of match (2).pdf without preprocessing.\n"
              << "Matching options: --solver PATH --minisat PATH --timeout SECONDS\n"
              << "                  --max-iterations N (0 = unlimited) --out-dir DIR\n"
              << "                  --keep-artifacts (retain CNF/WCNF, AIG and detailed logs)\n"
              << "Circuit paths in INPUT are relative to the INPUT file directory; buses are ignored.\n"
              << "Matching starts with exact functional support (truth table / SAT).\n"
              << "By default matching keeps only matching.out and result.txt.\n"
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
        std::filesystem::path contest_input, matching_output;
        bool keep_artifacts = false;
        std::string abc = std::getenv("ABC") ? std::getenv("ABC") : "abc";
        std::string executable = std::getenv("MAXSAT_SOLVER") ? std::getenv("MAXSAT_SOLVER") :
                                 ".tools/open-wbo/open-wbo_release";
        lsv::maxsat::SolveOptions options;
        std::string minisat = std::getenv("MINISAT") ? std::getenv("MINISAT") : ".tools/minisat";
        std::size_t max_iterations = 0;
        bool prepare = false;
        bool encode_aigs = false;
        bool match = false;
        bool match_aigs = false;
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
            } else if (argument == "--input") {
                contest_input = value();
            } else if (argument == "--output") {
                matching_output = value();
            } else if (argument == "--keep-artifacts") {
                keep_artifacts = true;
            } else if (argument == "--encode-aig") {
                encode_aigs = true;
            } else if (argument == "--match") {
                match = true;
            } else if (argument == "--match-aig") {
                match_aigs = true;
            } else if (argument == "--solve-wcnf") {
                solve = true;
                wcnf = value();
            } else if (argument == "--abc") {
                abc = value();
            } else if (argument == "--solver") {
                executable = value();
            } else if (argument == "--minisat") {
                minisat = value();
            } else if (argument == "--max-iterations") {
                const auto text = value();
                if (text.find_first_not_of("0123456789") != std::string::npos) throw std::runtime_error("Invalid iteration limit");
                const auto count = std::stoull(text);
                if (count > std::numeric_limits<std::size_t>::max()) throw std::runtime_error("Iteration limit out of range");
                max_iterations = static_cast<std::size_t>(count);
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
        // 無 mode 的一至兩個參數遵循競賽用法：bmatch INPUT [MATCH_OUTPUT]。
        // 舊的 --match C1.v C2.v 及 --match-aig 模式仍可使用。
        auto modes = static_cast<int>(prepare) + static_cast<int>(encode_aigs) + static_cast<int>(solve) +
                     static_cast<int>(match) + static_cast<int>(match_aigs) + static_cast<int>(!contest_input.empty());
        if (modes == 0 && (circuits.size() == 1 || circuits.size() == 2)) {
            contest_input = circuits[0];
            if (circuits.size() == 2) {
                if (!matching_output.empty()) throw std::runtime_error("Matching output specified twice");
                matching_output = circuits[1];
            }
            circuits.clear();
            modes = 1;
        } else if (modes == 1 && match && circuits.size() == 1) {
            contest_input = circuits[0];
            circuits.clear();
            match = false;
        }
        if (modes != 1 || (!contest_input.empty() && !circuits.empty()) ||
            (contest_input.empty() && !solve && circuits.size() != 2) || (solve && !circuits.empty())) {
            usage();
            throw std::runtime_error("Choose exactly one mode with the required circuit/formula paths");
        }
        if (!contest_input.empty()) {
            const auto paths = lsv::read_contest_input(contest_input);
            circuits = {paths[0].string(), paths[1].string()};
            match = true;
        }
        if (!matching_output.empty()) {
            if (!match && !match_aigs) throw std::runtime_error("--output requires a matching mode");
            // 防止將競賽 output 誤設為 input 或 circuit 本身（也涵蓋 symlink/hardlink）。
            std::vector<std::filesystem::path> sources(circuits.begin(), circuits.end());
            if (!contest_input.empty()) sources.push_back(contest_input);
            for (const auto& source : sources) {
                if (std::filesystem::weakly_canonical(source) == std::filesystem::weakly_canonical(matching_output) ||
                    (std::filesystem::exists(matching_output) && std::filesystem::equivalent(source, matching_output))) {
                    throw std::runtime_error("Matching output would overwrite an input file: " + matching_output.string());
                }
            }
        }
        if (prepare || encode_aigs || match || match_aigs) {
            std::array<lsv::Aig, 2> aigs;
            if (prepare || match) {
                auto converted = lsv::convert_circuits(
                    circuits[0], circuits[1], options.artifact_directory / "aig", abc, prepare || keep_artifacts);
                aigs = {std::move(converted[0].aig), std::move(converted[1].aig)};
            } else {
                aigs = {lsv::Aig::read_binary(circuits[0]), lsv::Aig::read_binary(circuits[1])};
            }
            if (match || match_aigs) {
                // matching.out 需要原始 port 名稱，binary AIGER 必須保留 symbols。
                for (const auto& aig : aigs) {
                    const auto check_names = [](const auto& names, std::size_t count) {
                        if (names.size() != count) throw std::runtime_error("Matching requires AIGER PI/PO symbols; use ABC write_aiger -s");
                        for (const auto& name : names) {
                            if (name.empty() || name.find_first_of(" \t\r\n") != std::string::npos)
                                throw std::runtime_error("Missing/invalid port symbol for matching.out; use ABC write_aiger -s");
                        }
                    };
                    check_names(aig.input_names, aig.inputs.size());
                    check_names(aig.output_names, aig.outputs.size());
                }
                lsv::maxsat::OpenWboSolver mapping_solver(executable);
                lsv::sat::MiniSatSolver miter_solver(minisat);
                lsv::MatchingOptions matching_options;
                matching_options.timeout_seconds = options.timeout_seconds;
                matching_options.max_iterations = max_iterations;
                matching_options.artifact_directory = options.artifact_directory;
                matching_options.keep_artifacts = keep_artifacts;
                matching_options.matching_output = matching_output;
                matching_options.progress = &std::cout;
                const auto result = lsv::match_circuits(aigs, mapping_solver, miter_solver, matching_options);
                std::cout << "Status: " << (result.status == lsv::MatchingStatus::Matched ? "MATCH_FOUND" :
                                             result.status == lsv::MatchingStatus::NoMatch ? "NO_MATCH" : "UNKNOWN")
                          << "\nReason: " << result.reason << "\nIterations: " << result.iterations
                          << "\nLearned hard clauses: " << result.learned_clauses << '\n';
                if (result.status == lsv::MatchingStatus::Matched) {
                    std::cout << "Points: " << result.points << '/' << result.total_outputs
                              << "\nScore: " << (result.total_outputs == 0 ? 0.0 : 100.0 * result.points / result.total_outputs) << "%"
                              << "\nOptimal: " << (result.optimal ? "yes" : "no")
                              << "\nMatching: " << result.matching_path.string() << '\n';
                }
                std::cout << "Report: " << (result.directory / "result.txt").string() << '\n';
                return result.status == lsv::MatchingStatus::Unknown ? 2 : 0;
            }
            auto problem = lsv::encode_circuit_pair(aigs[0], aigs[1]);
            // 保留單獨匯出電路 hard CNF 的模式。完整 mapping/miter loop 位於 matching.cpp。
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
                      << "ENCODED: circuit logic only. Use --match / --match-aig to search mappings.\n";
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
