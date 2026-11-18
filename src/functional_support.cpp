#include "aig_support.hpp"

#include "aig_cnf.hpp"
#include "sat.hpp"
#include "temporary_directory.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace lsv {
namespace {
using Clock = std::chrono::steady_clock;
using Deadline = Clock::time_point;

bool expired(Deadline deadline) { return Clock::now() >= deadline; }

// 只抓指定 PO 的 fanin cone；使用 stack 而非遞迴，支援很深的 AIG。
// gate index 的順序就是 AIG 已驗證過的拓樸順序，不依賴 node id 的大小。
std::vector<std::size_t> cone_gates(
    const Aig& aig, Literal output, const std::vector<std::size_t>& gate_of_node,
    std::vector<std::size_t>& marks, std::size_t epoch) {
    std::vector<std::size_t> pending{output >> 1}, gates;
    while (!pending.empty()) {
        const auto node = pending.back(); pending.pop_back();
        if (marks[node] == epoch) continue;
        marks[node] = epoch;
        const auto gate = gate_of_node[node];
        if (gate == std::numeric_limits<std::size_t>::max()) continue; // PI 或 node 0。
        gates.push_back(gate);
        pending.push_back(aig.gates[gate].first >> 1);
        pending.push_back(aig.gates[gate].second >> 1);
    }
    std::sort(gates.begin(), gates.end());
    return gates;
}

constexpr std::uint64_t input_patterns[] = {
    0xaaaaaaaaaaaaaaaaULL, 0xccccccccccccccccULL, 0xf0f0f0f0f0f0f0f0ULL,
    0xff00ff00ff00ff00ULL, 0xffff0000ffff0000ULL, 0xffffffff00000000ULL
};

// 一個 uint64_t 同時計算 64 組 PI assignments；只儲存目前批次的 node 值及 PO truth table。
// 不為每個 node 保留整份 truth table，避免大型 gate cone 消耗過多記憶體。
std::optional<std::vector<std::size_t>> truth_support(
    const Aig& aig, Literal output, const std::vector<std::size_t>& candidates,
    const std::vector<std::size_t>& gates, std::vector<std::uint64_t>& values, Deadline deadline) {
    const auto assignments = std::size_t{1} << candidates.size();
    const auto words = (assignments + 63) / 64;
    const auto valid_mask = candidates.size() < 6 ? (std::uint64_t{1} << assignments) - 1 : ~std::uint64_t{0};
    std::vector<std::uint64_t> truth(words);
    values.resize(static_cast<std::size_t>(aig.max_variable) + 1);
    values[0] = 0;
    const auto literal_value = [&](Literal literal) {
        return values[literal >> 1] ^ ((literal & 1U) != 0 ? ~std::uint64_t{0} : 0);
    };
    for (std::size_t word = 0; word < words; ++word) {
        if (expired(deadline)) return std::nullopt;
        for (std::size_t bit = 0; bit < candidates.size(); ++bit) {
            values[aig.inputs[candidates[bit]] >> 1] = bit < 6 ? input_patterns[bit] :
                (((word >> (bit - 6)) & 1U) != 0 ? ~std::uint64_t{0} : 0);
        }
        for (const auto g : gates) {
            const auto& gate = aig.gates[g];
            values[gate.output >> 1] = literal_value(gate.first) & literal_value(gate.second);
        }
        truth[word] = literal_value(output) & valid_mask;
    }
    std::vector<std::size_t> result;
    for (std::size_t bit = 0; bit < candidates.size(); ++bit) {
        if (expired(deadline)) return std::nullopt;
        bool dependent = false;
        if (bit < 6) {
            const auto step = std::size_t{1} << bit;
            for (const auto word : truth) {
                // 只比較 x_bit=0 的位置與其 x_bit=1 的對應值。
                if (((word ^ (word >> step)) & ~input_patterns[bit] & valid_mask) != 0) {
                    dependent = true; break;
                }
            }
        } else {
            const auto stride = std::size_t{1} << (bit - 6);
            for (std::size_t block = 0; block < words && !dependent; block += 2 * stride) {
                for (std::size_t w = 0; w < stride; ++w) {
                    if (truth[block + w] != truth[block + stride + w]) { dependent = true; break; }
                }
            }
        }
        if (dependent) result.push_back(candidates[bit]);
    }
    return result;
}

// 將 cone 重新編成 dense AIG，省去其他 outputs、無關 gates 及 cone 外的 PIs。
Aig compact_cone(const Aig& aig, Literal output, const std::vector<std::size_t>& candidates,
                 const std::vector<std::size_t>& gates, std::vector<Literal>& local) {
    Aig cone;
    local.resize(static_cast<std::size_t>(aig.max_variable) + 1);
    local[0] = 0;
    for (const auto input : candidates) {
        const auto literal = 2U * ++cone.max_variable;
        cone.inputs.push_back(literal);
        local[aig.inputs[input] >> 1] = literal;
    }
    const auto translate = [&](Literal literal) { return local[literal >> 1] ^ (literal & 1U); };
    for (const auto g : gates) {
        const auto& gate = aig.gates[g];
        const auto first = translate(gate.first), second = translate(gate.second);
        const auto target = 2U * ++cone.max_variable;
        cone.gates.push_back({target, first, second});
        local[gate.output >> 1] = target;
    }
    cone.outputs.push_back(translate(output));
    return cone;
}

sat::Result query(const sat::Solver& solver, const maxsat::Formula& formula,
                  maxsat::SolveOptions options, bool keep) {
    if (keep) return solver.solve(formula, options);
    TemporaryDirectory work;
    options.artifact_directory = work.path();
    try {
        return solver.solve(formula, options);
    } catch (const std::exception& error) {
        throw std::runtime_error(std::string(error.what()) +
                                 "\nSupport query files were cleaned; rerun with --keep-artifacts for logs.");
    }
}

void verify_witness(const Aig& cone, const CircuitPairCnf& copies,
                    const maxsat::Formula& formula, const maxsat::Model& model) {
    formula.evaluate(model);
    std::array<std::vector<bool>, 2> inputs;
    for (std::size_t c = 0; c < 2; ++c) {
        for (const auto literal : copies.circuits[c].input_literals) {
            inputs[c].push_back((model[literal < 0 ? -literal : literal] == 1) == (literal > 0));
        }
    }
    if (cone.evaluate(inputs[0]) == cone.evaluate(inputs[1])) {
        throw std::runtime_error("Functional support SAT witness disagrees with AIG simulation");
    }
}

}  // namespace

FunctionalSupportResult functional_support(const Aig& aig, const sat::Solver& solver,
                                           const FunctionalSupportOptions& options) {
    if (!std::isfinite(options.timeout_seconds) || options.timeout_seconds <= 0) {
        throw std::invalid_argument("Functional support timeout must be finite and positive");
    }
    // 避免 API 呼叫者把 truth table threshold 設成不可控的指數大小；較大 cone 一律交給 SAT。
    if (options.truth_table_max_inputs > 20) throw std::invalid_argument("Truth table support threshold must be at most 20");
    const auto started = Clock::now();
    const auto duration = std::chrono::duration<double>(options.timeout_seconds);
    const auto available = std::chrono::duration<double>(Deadline::max() - started);
    const auto deadline = duration >= available ? Deadline::max() : started + std::chrono::duration_cast<Clock::duration>(duration);
    FunctionalSupportResult result;
    const auto timeout = [&]() {
        result.timed_out = true;
        result.reason = "Functional support time budget exhausted";
        return result;
    };
    auto structural = structural_support(aig);
    for (const auto& inputs : structural.outputs) result.structural_pairs += inputs.size();
    if (expired(deadline)) return timeout();
    if (result.structural_pairs == 0) {
        result.support = std::move(structural); // 所有候選集合都為空，已經是精確結果。
        result.reason = "Exact functional support completed";
        return result;
    }
    const auto nodes = static_cast<std::size_t>(aig.max_variable) + 1;
    std::vector<std::size_t> gate_of_node(nodes, std::numeric_limits<std::size_t>::max()), marks(nodes, 0);
    for (std::size_t g = 0; g < aig.gates.size(); ++g) gate_of_node[aig.gates[g].output >> 1] = g;
    std::vector<std::uint64_t> truth_values;
    std::vector<Literal> local_nodes;
    std::unordered_map<std::uint32_t, std::vector<std::size_t>> cache;
    OutputSupport support;
    std::size_t epoch = 0;
    for (std::size_t o = 0; o < aig.outputs.size(); ++o) {
        if (expired(deadline)) return timeout();
        const auto root = aig.outputs[o] >> 1;
        const auto found = cache.find(root);
        if (found != cache.end()) {
            support.outputs.push_back(found->second); ++result.reused_outputs;
        } else {
            const auto& candidates = structural.outputs[o];
            std::vector<std::size_t> inputs;
            if (root == 0 || candidates.empty()) {
                // 沒有任何 structural PI 的組合 cone 必為常數。
            } else if (gate_of_node[root] == std::numeric_limits<std::size_t>::max()) {
                inputs = candidates; // 直接 PI/反相 PI，一定依賴該 PI。
            } else {
                if (++epoch == 0) { std::fill(marks.begin(), marks.end(), 0); epoch = 1; }
                const auto gates = cone_gates(aig, aig.outputs[o], gate_of_node, marks, epoch);
                if (candidates.size() <= options.truth_table_max_inputs) {
                    ++result.truth_table_cones;
                    auto exact = truth_support(aig, aig.outputs[o], candidates, gates, truth_values, deadline);
                    if (!exact) return timeout();
                    inputs = std::move(*exact);
                } else {
                    const auto cone = compact_cone(aig, aig.outputs[o], candidates, gates, local_nodes);
                    const auto copies = encode_circuit_pair(cone, cone);
                    for (std::size_t input = 0; input < candidates.size(); ++input) {
                        if (expired(deadline)) return timeout();
                        auto formula = copies.formula;
                        const auto& left = copies.circuits[0].input_literals;
                        const auto& right = copies.circuits[1].input_literals;
                        for (std::size_t p = 0; p < candidates.size(); ++p) {
                            if (p == input) continue;
                            formula.add_hard_clause({-left[p], right[p]});
                            formula.add_hard_clause({left[p], -right[p]});
                        }
                        // 比較兩個 cofactors：唯一不同的 PI 固定為 0 與 1，其餘 PIs 相同。
                        formula.add_hard_clause({-left[input]});
                        formula.add_hard_clause({right[input]});
                        const auto f0 = copies.circuits[0].output_literals[0];
                        const auto f1 = copies.circuits[1].output_literals[0];
                        formula.add_hard_clause({f0, f1});
                        formula.add_hard_clause({-f0, -f1}); // 要求 XOR = 1。
                        maxsat::SolveOptions solve;
                        solve.timeout_seconds = std::chrono::duration<double>(deadline - Clock::now()).count();
                        if (solve.timeout_seconds <= 0) return timeout();
                        solve.artifact_directory = options.artifact_directory /
                            ("output-" + std::to_string(o)) / ("input-" + std::to_string(candidates[input]));
                        ++result.sat_queries;
                        const auto checked = query(solver, formula, solve, options.keep_artifacts);
                        if (checked.status == sat::Status::Satisfiable) {
                            verify_witness(cone, copies, formula, checked.model);
                            inputs.push_back(candidates[input]);
                        } else if (checked.status != sat::Status::Unsatisfiable) {
                            result.timed_out = checked.timed_out;
                            result.reason = "Functional support SAT query returned UNKNOWN at output " +
                                std::to_string(o) + ", input " + std::to_string(candidates[input]);
                            return result; // 不把剩餘 structural 候選當成已確認的 functional support。
                        }
                    }
                }
            }
            cache.emplace(root, inputs);
            support.outputs.push_back(std::move(inputs));
        }
        result.functional_pairs += support.outputs.back().size();
    }
    if (expired(deadline)) return timeout();
    result.support = std::move(support);
    result.reason = "Exact functional support completed";
    return result;
}

}  // namespace lsv
