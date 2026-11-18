#include "matching.hpp"
#include "temporary_directory.hpp"

#include <chrono>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <ostream>
#include <stdexcept>
#include <unistd.h>
#include <utility>

namespace lsv {
namespace fs = std::filesystem;
namespace {

// 演算法版本集中在此維護；變更 formulation 或啟用的方法時，需同步更新標記與說明。
// 版本描述的是啟用設定，不以某個案例實際排除幾個 pair 來判斷有無 constraint。
constexpr char program_version[] = "support-size-constraint-v1";
constexpr char program_methods[] =
    "exact functional support (structural candidates + packed truth table/SAT cofactors); "
    "S/P/V/q binary source encoding; Partial MaxSAT mapping; SAT miter; counterexample learning";
constexpr char support_size_method[] =
    "enabled (|SUPPORT(f)| > |SUPPORT(g)| => c=d=false)";

// 外部 solver 需要 CNF/WCNF 和結果檔；讀完 model 就移除整次查詢的暫存。
// RAII 也涵蓋 timeout 與 exception，不把每輪檔案累積到程式結束才刪。
template<class Solver>
auto query(const Solver& solver, const maxsat::Formula& formula, maxsat::SolveOptions options, bool keep) {
    if (keep) return solver.solve(formula, options);
    TemporaryDirectory work;
    options.artifact_directory = work.path();
    try {
        return solver.solve(formula, options);
    } catch (const std::exception& error) {
        throw std::runtime_error(std::string(error.what()) +
                                 "\nTemporary solver files were cleaned; rerun with --keep-artifacts for logs.");
    }
}

std::ofstream output_file(const fs::path& path) {
    std::ofstream result(path);
    if (!result) throw std::runtime_error("Cannot write matching artifact: " + path.string());
    result.exceptions(std::ios::badbit | std::ios::failbit);
    return result;
}

void write_report(const MatchingResult& result) {
    auto report = output_file(result.directory / "result.txt");
    report << "Status: " << (result.status == MatchingStatus::Matched ? "MATCH_FOUND" : result.status == MatchingStatus::NoMatch ? "NO_MATCH" : "UNKNOWN")
           << "\nOptimal: " << (result.optimal ? "yes" : "no") << "\nReason: " << result.reason
           << "\nProgram version: " << program_version
           << "\nMethods: " << program_methods
           << "\nSupport size constraint: " << support_size_method
           << "\nInitial H variables: " << (result.initial_h_variables ? std::to_string(*result.initial_h_variables) : "N/A")
           << "\nInitial H hard clauses: " << (result.initial_h_clauses ? std::to_string(*result.initial_h_clauses) : "N/A")
           << "\nFunctional support: " << (result.support_complete ? "complete" : "incomplete")
           << "\nSupport seconds: " << result.support_seconds
           << "\nStructural support PI/PO pairs: " << result.structural_support_pairs
           << "\nConfirmed functional PI/PO pairs: " << result.functional_support_pairs
           << "\nSupport truth table cones: " << result.support_truth_table_cones
           << "\nSupport SAT queries: " << result.support_sat_queries
           << "\nOutput pairs pruned by support size: " << result.support_size_pruned_pairs
           << "\nc/d variables forced false by support size: " << 2 * result.support_size_pruned_pairs
           << "\nIterations: " << result.iterations << "\nLearned hard clauses: " << result.learned_clauses;
    report << "\nMaxSAT score decrease count: " << result.maxsat_score_drops.size()
           << "\nMaxSAT score decrease iterations (0-based):";
    if (result.maxsat_score_drops.empty()) report << " none";
    for (const auto& drop : result.maxsat_score_drops) report << ' ' << drop.iteration;
    for (const auto& drop : result.maxsat_score_drops) {
        report << "\nMaxSAT score decrease at iteration " << drop.iteration << ": "
               << drop.previous_points << " -> " << drop.points
               << " (previous result: iteration " << drop.previous_iteration << ')';
    }
    if (result.status == MatchingStatus::Matched) {
        const auto score = result.total_outputs == 0 ? 0.0 : 100.0 * result.points / result.total_outputs;
        report << "\nPoints: " << result.points << '/' << result.total_outputs << "\nScore: " << std::fixed << std::setprecision(6) << score << "%"
               << "\nMatching: " << result.matching_path.string();
    }
    report << "\nSeconds: " << result.seconds << '\n';
}

std::string tsv(const std::string& name) {
    std::string result;
    for (const char ch : name) {
        if (ch == '\\') result += "\\\\";
        else if (ch == '\t') result += "\\t";
        else if (ch == '\n') result += "\\n";
        else if (ch == '\r') result += "\\r";
        else result += ch;
    }
    return result;
}

std::string port_name(const std::vector<std::string>& names, std::size_t i, const char* prefix) {
    return names.empty() || names.at(i).empty() ? std::string(prefix) + std::to_string(i) : names[i];
}

void write_supports(const fs::path& path, const std::array<Aig, 2>& aigs,
                    const std::array<OutputSupport, 2>& supports) {
    auto out = output_file(path);
    out << "circuit\toutput_index\toutput_name\tinput_indices\tinput_names\n";
    for (std::size_t c = 0; c < 2; ++c) {
        for (std::size_t o = 0; o < aigs[c].outputs.size(); ++o) {
            out << c + 1 << '\t' << o << '\t' << tsv(port_name(aigs[c].output_names, o, "o")) << '\t';
            const auto& inputs = supports[c].outputs[o];
            for (std::size_t k = 0; k < inputs.size(); ++k) out << (k == 0 ? "" : ",") << inputs[k];
            out << '\t';
            for (std::size_t k = 0; k < inputs.size(); ++k) {
                out << (k == 0 ? "" : ",") << tsv(port_name(aigs[c].input_names, inputs[k], "i"));
            }
            out << '\n';
        }
    }
}

void write_mapping_variables(const fs::path& path, const MappingVariables& v) {
    auto out = output_file(path);
    out << "variable\tkind\ti\ti_prime\tj\tbit\n";
    const auto matrix = [&](const char* kind, const VariableMatrix& m) {
        for (std::size_t i = 0; i < m.size(); ++i)
            for (std::size_t j = 0; j < m[i].size(); ++j) out << m[i][j] << '\t' << kind << '\t' << i << "\t-\t" << j << "\t-\n";
    };
    const auto vector = [&](const char* kind, const std::vector<maxsat::Variable>& vars, bool column = false) {
        for (std::size_t i = 0; i < vars.size(); ++i) {
            out << vars[i] << '\t' << kind << '\t';
            if (column) out << "-\t-\t" << i << "\t-\n"; // beta_j 的 index 屬於 Circuit I。
            else out << i << "\t-\t-\t-\n";
        }
    };
    matrix("a", v.a); matrix("b", v.b); matrix("c", v.c); matrix("d", v.d);
    matrix("S", v.s); vector("P", v.p); vector("V", v.v);
    vector("z", v.z); vector("o", v.o); vector("alpha", v.alpha); vector("beta", v.beta, true);
    for (std::size_t i = 0; i < v.q.size(); ++i) {
        for (std::size_t bit = 0; bit < v.q[i].size(); ++bit) {
            out << v.q[i][bit] << "\tq\t" << i << "\t-\t-\t" << bit << '\n';
        }
    }
    for (const auto& pair : v.pairs) {
        for (std::size_t bit = 0; bit < pair.q_equal.size(); ++bit) {
            out << pair.q_equal[bit] << "\tq_equal\t" << pair.first << '\t' << pair.second << "\t-\t" << bit << '\n';
        }
        out << pair.p_equal << "\tP_equal\t" << pair.first << '\t' << pair.second << "\t-\t-\n";
        out << pair.t << "\tt\t" << pair.first << '\t' << pair.second << "\t-\t-\n";
        out << pair.u << "\tu\t" << pair.first << '\t' << pair.second << "\t-\t-\n";
    }
}

// 從 SAT model 取 PI 值，使用 AIG simulator 獨立重播 PO，檢查 miter 的反例。
Counterexample replay(const std::array<Aig, 2>& aigs, const CircuitPairCnf& circuits,
                      const maxsat::Model& model, const MappingCandidate& candidate) {
    const auto value = [&](maxsat::Literal literal) {
        const auto id = static_cast<std::size_t>(literal < 0 ? -literal : literal);
        if (id >= model.size() || (model[id] != 0 && model[id] != 1)) throw std::runtime_error("Incomplete SAT model");
        return (model[id] == 1) == (literal > 0);
    };
    Counterexample result;
    for (std::size_t c = 0; c < 2; ++c) {
        for (const auto literal : circuits.circuits[c].input_literals) result.inputs[c].push_back(value(literal));
        result.outputs[c] = aigs[c].evaluate(result.inputs[c]);
        for (std::size_t o = 0; o < result.outputs[c].size(); ++o) {
            if (result.outputs[c][o] != value(circuits.circuits[c].output_literals[o])) {
                throw std::runtime_error("SAT counterexample disagrees with AIG simulation");
            }
        }
    }
    bool violated = false;
    for (std::size_t i = 0; i < candidate.outputs.size(); ++i) {
        const auto& o = candidate.outputs[i];
        if (o.selected && result.outputs[1][i] != (result.outputs[0].at(o.circuit1_index) != o.inverted)) violated = true;
    }
    if (!violated) throw std::runtime_error("SAT model does not violate any selected output pair");
    return result;
}

void write_matching(const fs::path& path, const std::array<Aig, 2>& aigs, const MappingCandidate& candidate) {
    auto out = output_file(path);
    for (std::size_t j = 0; j < aigs[0].inputs.size(); ++j) {
        bool started = false;
        for (std::size_t i = 0; i < candidate.inputs.size(); ++i) {
            const auto& b = candidate.inputs[i];
            if (b.kind != InputBindingKind::Input || b.circuit1_index != j) continue;
            if (!started) { out << "INGROUP\n1 + " << port_name(aigs[0].input_names, j, "i") << '\n'; started = true; }
            out << "2 " << (b.inverted ? '-' : '+') << ' ' << port_name(aigs[1].input_names, i, "i") << '\n';
        }
        if (started) out << "END\n";
    }
    bool constants = false;
    for (std::size_t i = 0; i < candidate.inputs.size(); ++i) {
        const auto kind = candidate.inputs[i].kind;
        if (kind != InputBindingKind::Zero && kind != InputBindingKind::One) continue;
        if (!constants) { out << "CONSTGROUP\n"; constants = true; }
        // 競賽 CONSTGROUP 使用 '+' 表示 0，'-' 表示 1。
        out << (kind == InputBindingKind::Zero ? '+' : '-') << ' ' << port_name(aigs[1].input_names, i, "i") << '\n';
    }
    if (constants) out << "END\n";
    for (std::size_t j = 0; j < aigs[0].outputs.size(); ++j) {
        bool started = false;
        for (std::size_t i = 0; i < candidate.outputs.size(); ++i) {
            const auto& b = candidate.outputs[i];
            if (!b.selected || b.circuit1_index != j) continue;
            if (!started) { out << "OUTGROUP\n1 + " << port_name(aigs[0].output_names, j, "o") << '\n'; started = true; }
            out << "2 " << (b.inverted ? '-' : '+') << ' ' << port_name(aigs[1].output_names, i, "o") << '\n';
        }
        if (started) out << "END\n";
    }
}

}  // namespace

MatchingResult match_circuits(const std::array<Aig, 2>& aigs, const maxsat::Solver& mapping_solver,
                             const sat::Solver& miter_solver, const MatchingOptions& options) {
    if (!std::isfinite(options.timeout_seconds) || options.timeout_seconds <= 0) {
        throw std::invalid_argument("Matching timeout must be finite and positive");
    }
    const auto started = std::chrono::steady_clock::now();
    const auto elapsed = [&]() { return std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count(); };
    const auto remaining = [&]() { return options.timeout_seconds - elapsed(); };
    fs::create_directories(options.artifact_directory);
    auto pattern = (fs::absolute(options.artifact_directory) / "match-XXXXXX").string();
    std::vector<char> buffer(pattern.begin(), pattern.end());
    buffer.push_back('\0');
    const auto directory = ::mkdtemp(buffer.data());
    if (!directory) throw std::runtime_error("Cannot create matching run directory");
    MatchingResult result;
    result.directory = directory;
    result.total_outputs = aigs[0].outputs.size() + aigs[1].outputs.size();

    // 先從 structural 候選求精確 functional support，之後的 learning 只使用後者。
    // 兩個電路與所有 SAT 查詢共用 matching 的剩餘時間；不完整 support 不進入 mapping loop。
    std::array<OutputSupport, 2> supports;
    for (std::size_t c = 0; c < 2; ++c) {
        if (remaining() <= 0) {
            result.reason = "Overall timeout while computing functional support";
            result.support_seconds = elapsed(); result.seconds = elapsed();
            write_report(result);
            return result;
        }
        if (options.progress) *options.progress << "Computing functional support for Circuit " << c + 1 << "..." << std::endl;
        FunctionalSupportOptions support_options;
        support_options.timeout_seconds = remaining();
        support_options.keep_artifacts = options.keep_artifacts;
        support_options.artifact_directory = result.directory / "support" / ("circuit-" + std::to_string(c + 1));
        auto exact = functional_support(aigs[c], miter_solver, support_options);
        result.structural_support_pairs += exact.structural_pairs;
        result.functional_support_pairs += exact.functional_pairs;
        result.support_sat_queries += exact.sat_queries;
        result.support_truth_table_cones += exact.truth_table_cones;
        result.support_seconds = elapsed();
        if (!exact.complete()) {
            result.reason = "Circuit " + std::to_string(c + 1) + ": " + exact.reason;
            result.seconds = elapsed();
            write_report(result);
            return result;
        }
        supports[c] = std::move(*exact.support);
        if (options.progress) *options.progress << "Circuit " << c + 1 << " support: " << exact.functional_pairs
            << '/' << exact.structural_pairs << " PI/PO pairs; truth table cones=" << exact.truth_table_cones
            << " SAT queries=" << exact.sat_queries << std::endl;
    }
    result.support_complete = true;
    if (options.keep_artifacts) write_supports(result.directory / "supports.tsv", aigs, supports);
    if (options.progress) *options.progress << "Functional support ready. Results: " << result.directory << std::endl;
    const auto circuits = encode_circuit_pair(aigs[0], aigs[1]);
    if (options.keep_artifacts) circuits.formula.write_cnf(result.directory / "circuits.cnf");
    auto mapping = build_mapping_problem(aigs[0].inputs.size(), aigs[1].inputs.size(),
                                         aigs[0].outputs.size(), aigs[1].outputs.size());
    // 加在 H^(0)，所有後續 MaxSAT 查詢都保留這些 hard units。
    result.support_size_pruned_pairs = add_support_size_constraints(mapping, supports);
    // H^(0) 包含 support 限制，不含 soft clauses 或後續反例產生的 learned clauses。
    result.initial_h_variables = static_cast<std::size_t>(mapping.formula.variable_count());
    result.initial_h_clauses = mapping.formula.hard_clauses().size();
    if (options.keep_artifacts) {
        mapping.formula.write_wcnf(result.directory / "mapping_initial.wcnf");
        write_mapping_variables(result.directory / "mapping_variables.tsv", mapping.variables);
    }
    if (options.progress) *options.progress << "Mapping: variables=" << mapping.formula.variable_count()
        << " hard=" << mapping.formula.hard_clauses().size() << " soft=" << mapping.formula.soft_clauses().size()
        << " pruned by support size=" << result.support_size_pruned_pairs << std::endl;
    std::ofstream trace, examples, learned_log;
    if (options.keep_artifacts) {
        trace = output_file(result.directory / "iterations.tsv");
        examples = output_file(result.directory / "counterexamples.tsv");
        learned_log = output_file(result.directory / "learned_clauses.tsv");
        trace << "iteration\tmaxsat_status\tcost\tcandidate_points\tmiter_status\tlearned\tseconds\n";
        examples << "iteration\tcircuit\tkind\tport_index\tvalue\n";
        learned_log << "iteration\tg_index\tf_index\tclause\n";
    }
    std::optional<std::pair<std::size_t, maxsat::Weight>> previous_maxsat_score;
    while (true) {
        if (remaining() <= 0) { result.reason = "Overall timeout"; break; }
        if (options.max_iterations != 0 && result.iterations >= options.max_iterations) {
            result.reason = "Iteration limit"; break;
        }
        const auto iteration = result.iterations++;
        maxsat::SolveOptions solve_options;
        solve_options.artifact_directory = result.directory / ("iteration-" + std::to_string(iteration)) / "mapping";
        solve_options.timeout_seconds = remaining();
        if (options.progress) *options.progress << "Iteration " << iteration << ": solving MaxSAT mapping..." << std::endl;
        const auto solved = query(mapping_solver, mapping.formula, solve_options, options.keep_artifacts);
        if (options.keep_artifacts) {
            trace << iteration << '\t' << maxsat::status_name(solved.status) << '\t';
            if (solved.cost) trace << *solved.cost;
            trace << '\t';
        }
        if (solved.status == maxsat::Status::Unsatisfiable) {
            result.status = MatchingStatus::NoMatch;
            result.reason = "Mapping hard constraints are UNSAT";
            if (options.keep_artifacts) trace << "-\t-\t0\t" << elapsed() << std::endl;
            break;
        }
        if (!solved.has_model()) {
            result.reason = "MaxSAT returned UNKNOWN without a candidate";
            if (options.keep_artifacts) trace << "-\t-\t0\t" << elapsed() << std::endl;
            break;
        }
        const auto candidate = decode_mapping(mapping, solved.model);
        // 比較 MaxSAT 的 soft objective 得分，不把要最小化的 cost 誤當成得分。
        // 有 model/cost 才能比較；相同分數仍更新前一次 iteration，首輪不記下降。
        if (solved.cost) {
            const auto total = mapping.formula.total_soft_weight();
            if (*solved.cost > total) throw std::runtime_error("MaxSAT cost exceeds total soft weight");
            const auto points = total - *solved.cost;
            if (previous_maxsat_score && points < previous_maxsat_score->second) {
                result.maxsat_score_drops.push_back({previous_maxsat_score->first, iteration,
                                                    previous_maxsat_score->second, points});
            }
            previous_maxsat_score = std::make_pair(iteration, points);
        }
        if (options.keep_artifacts) trace << candidate.points() << '\t';
        if (remaining() <= 0) {
            result.reason = "Overall timeout before miter verification";
            if (options.keep_artifacts) trace << "UNKNOWN\t0\t" << elapsed() << std::endl;
            break;
        }
        const auto miter = build_miter(circuits, candidate);
        solve_options.artifact_directory = result.directory / ("iteration-" + std::to_string(iteration)) / "miter";
        solve_options.timeout_seconds = remaining();
        if (solve_options.timeout_seconds <= 0) {
            result.reason = "Overall timeout before SAT call";
            if (options.keep_artifacts) trace << "UNKNOWN\t0\t" << elapsed() << std::endl;
            break;
        }
        const auto checked = query(miter_solver, miter, solve_options, options.keep_artifacts);
        if (checked.status == sat::Status::Unsatisfiable) {
            result.status = MatchingStatus::Matched;
            result.candidate = candidate;
            result.points = candidate.points();
            result.optimal = solved.status == maxsat::Status::Optimal;
            if (result.optimal && (!solved.cost || result.total_outputs - *solved.cost != result.points)) {
                throw std::runtime_error("Optimal mapping score disagrees with alpha/beta objective");
            }
            result.reason = result.optimal ? "Optimal MaxSAT candidate verified by UNSAT miter" : "Feasible candidate verified by UNSAT miter";
            if (options.keep_artifacts) trace << "UNSAT\t0\t" << elapsed() << std::endl;
            result.matching_path = options.matching_output.empty() ? result.directory / "matching.out" : fs::absolute(options.matching_output);
            fs::create_directories(result.matching_path.parent_path());
            write_matching(result.matching_path, aigs, candidate);
            break;
        }
        if (checked.status != sat::Status::Satisfiable) {
            result.reason = "Miter returned UNKNOWN; candidate is not verified";
            if (options.keep_artifacts) trace << "UNKNOWN\t0\t" << elapsed() << std::endl;
            break;
        }
        miter.evaluate(checked.model);
        const auto e = replay(aigs, circuits, checked.model, candidate);
        if (options.keep_artifacts) for (std::size_t c = 0; c < 2; ++c) {
            for (std::size_t i = 0; i < e.inputs[c].size(); ++i) examples << iteration << '\t' << c + 1 << "\tinput\t" << i << '\t' << e.inputs[c][i] << '\n';
            for (std::size_t i = 0; i < e.outputs[c].size(); ++i) examples << iteration << '\t' << c + 1 << "\toutput\t" << i << '\t' << e.outputs[c][i] << '\n';
        }
        auto clauses = learn_from_counterexample(mapping.variables, supports, e);
        bool blocks_candidate = false;
        for (std::size_t k = 0; k < clauses.size(); ++k) {
            const auto& clause = clauses[k];
            bool satisfied = false;
            for (const auto lit : clause) satisfied |= (solved.model[lit < 0 ? -lit : lit] == 1) == (lit > 0);
            blocks_candidate |= !satisfied;
            if (options.keep_artifacts) {
                learned_log << iteration << '\t' << k / aigs[0].outputs.size() << '\t' << k % aigs[0].outputs.size() << '\t';
                for (const auto lit : clause) learned_log << lit << ' ';
                learned_log << "0\n";
            }
        }
        if (!blocks_candidate) throw std::runtime_error("Learned clauses failed to exclude the counterexample candidate");
        result.learned_clauses += clauses.size();
        if (options.keep_artifacts) trace << "SAT\t" << clauses.size() << '\t' << elapsed() << std::endl;
        if (options.progress) *options.progress << "Iteration " << iteration << ": miter SAT, added " << clauses.size() << " hard clauses." << std::endl;
        for (auto& clause : clauses) mapping.formula.add_hard_clause(std::move(clause));
    }
    if (options.keep_artifacts) mapping.formula.write_wcnf(result.directory / "mapping_final.wcnf");
    result.seconds = elapsed();
    write_report(result);
    return result;
}

}  // namespace lsv
