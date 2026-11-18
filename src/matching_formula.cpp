#include "matching.hpp"

#include <algorithm>
#include <set>
#include <stdexcept>
#include <utility>

namespace lsv {
namespace {
using maxsat::Clause;
using maxsat::Formula;
using maxsat::Variable;

std::vector<Variable> new_vector(Formula& formula, std::size_t count) {
    std::vector<Variable> result;
    for (std::size_t i = 0; i < count; ++i) result.push_back(formula.new_variable());
    return result;
}
VariableMatrix new_matrix(Formula& formula, std::size_t rows, std::size_t columns) {
    VariableMatrix result;
    for (std::size_t i = 0; i < rows; ++i) result.push_back(new_vector(formula, columns));
    return result;
}

void at_most_one(Formula& formula, const std::vector<Variable>& row) {
    if (row.size() <= 6) {
        for (std::size_t i = 0; i < row.size(); ++i)
            for (std::size_t j = i + 1; j < row.size(); ++j) formula.add_hard_clause({-row[i], -row[j]});
    } else {
        // 大 row 使用 Sinz sequential counter，避免 pairwise 的平方 clauses。
        auto previous = formula.new_variable();
        formula.add_hard_clause({-row.front(), previous});
        for (std::size_t i = 1; i + 1 < row.size(); ++i) {
            const auto next = formula.new_variable();
            formula.add_hard_clause({-row[i], next});
            formula.add_hard_clause({-previous, next});
            formula.add_hard_clause({-row[i], -previous});
            previous = next;
        }
        formula.add_hard_clause({-row.back(), -previous});
    }
}

void equivalent_or(Formula& formula, Variable output, const std::vector<Variable>& inputs) {
    Clause clause{-output};
    clause.insert(clause.end(), inputs.begin(), inputs.end());
    formula.add_hard_clause(std::move(clause));
    for (const auto input : inputs) formula.add_hard_clause({output, -input});
}

// output <-> AND(inputs)，允許 inputs 含反相 literal；包含兩個方向。
void equivalent_and(Formula& formula, Variable output, const Clause& inputs) {
    Clause reverse{output};
    for (const auto input : inputs) {
        formula.add_hard_clause({-output, input});
        reverse.push_back(-input);
    }
    formula.add_hard_clause(std::move(reverse));
}

// output <-> (first == second)，即 XNOR，供 q 的逐 bit 比較與 P 相位比較使用。
void equivalent_equal(Formula& formula, Variable output, Variable first, Variable second) {
    formula.add_hard_clause({-output, -first, second});
    formula.add_hard_clause({-output, first, -second});
    formula.add_hard_clause({output, first, second});
    formula.add_hard_clause({output, -first, -second});
}

bool value(const maxsat::Model& model, maxsat::Literal literal) {
    const auto id = static_cast<std::size_t>(literal < 0 ? -literal : literal);
    if (id >= model.size() || (model[id] != 0 && model[id] != 1)) throw std::invalid_argument("Invalid mapping model");
    return (model[id] == 1) == (literal > 0);
}

}  // namespace

const InputPairVariables& MappingVariables::pair(std::size_t first, std::size_t second) const {
    if (first >= a.size() || second >= a.size() || first >= second) throw std::out_of_range("Expected PI pair i < i'");
    return pairs.at(pair_offsets.at(first) + second - first - 1);
}

MappingProblem build_mapping_problem(std::size_t n1, std::size_t n2, std::size_t m1, std::size_t m2) {
    MappingProblem result;
    auto& f = result.formula;
    auto& v = result.variables;
    v.circuit1_input_count = n1;
    v.a = new_matrix(f, n2, n1);
    v.b = new_matrix(f, n2, n1);
    v.z = new_vector(f, n2);
    v.o = new_vector(f, n2);
    v.c = new_matrix(f, m2, m1);
    v.d = new_matrix(f, m2, m1);
    v.alpha = new_vector(f, m2);
    v.beta = new_vector(f, m1);
    v.s = new_matrix(f, n2, n1);
    v.p = new_vector(f, n2);
    v.v = new_vector(f, n2);
    // 來源採用原程式的 0-based PI index。n1=0/1 時不需要任何編碼 bit；
    // 空向量的 equality 為 true，但 t/u 仍須由兩個 V 同時成立才能啟用。
    std::size_t source_bits = 0;
    for (auto limit = n1 == 0 ? 0 : n1 - 1; limit != 0; limit >>= 1) ++source_bits;
    v.q = new_matrix(f, n2, source_bits);

    // H1：每個 y_i 最多選一個 x_j/反相 x_j/0/1。沒有 at-least-one，允許不綁定。
    for (std::size_t i = 0; i < n2; ++i) {
        auto row = v.a[i];
        row.insert(row.end(), v.b[i].begin(), v.b[i].end());
        row.insert(row.end(), {v.o[i], v.z[i]});
        at_most_one(f, row);
    }
    // H2/H3：每個 g_i 最多選一個 f_j/反相 f_j；alpha_i -> OR_j(c_ij,d_ij)。
    for (std::size_t i = 0; i < m2; ++i) {
        auto row = v.c[i];
        row.insert(row.end(), v.d[i].begin(), v.d[i].end());
        at_most_one(f, row);
        row.push_back(-v.alpha[i]);
        f.add_hard_clause(std::move(row));
    }
    // H4：beta_j -> OR_i(c_ij,d_ij)。不限制 column，保留一對多 matching。
    for (std::size_t j = 0; j < m1; ++j) {
        Clause clause{-v.beta[j]};
        for (std::size_t i = 0; i < m2; ++i) clause.insert(clause.end(), {v.c[i][j], v.d[i][j]});
        f.add_hard_clause(std::move(clause));
    }
    // 新版 H5/H6/H8/H9：分開描述來源、相位、二進位來源編碼及是否有綁定。
    for (std::size_t i = 0; i < n2; ++i) {
        for (std::size_t j = 0; j < n1; ++j) {
            // H5：S_ij <-> (a_ij OR b_ij)。
            equivalent_or(f, v.s[i][j], {v.a[i][j], v.b[i][j]});
            // H6：a_ij -> NOT P_i；b_ij -> P_i。未綁定/常數時 P_i 可自由選值。
            f.add_hard_clause({-v.a[i][j], -v.p[i]});
            f.add_hard_clause({-v.b[i][j], v.p[i]});
            // H8：只有選中來源 S_ij 才限制 q_i = binary(j)。未綁定時不固定 q。
            for (std::size_t bit = 0; bit < source_bits; ++bit) {
                f.add_hard_clause({-v.s[i][j], ((j >> bit) & 1U) != 0 ? v.q[i][bit] : -v.q[i][bit]});
            }
        }
        auto sources = v.a[i];
        sources.insert(sources.end(), v.b[i].begin(), v.b[i].end());
        equivalent_or(f, v.v[i], sources); // H9：V_i <-> OR_j(a_ij,b_ij)，不含 z/o。
    }
    // 新版 H7：直接比較來源編碼及 P，不再建立每個 (i,k,j) 的 r/s。
    for (std::size_t i = 0; i < n2; ++i) {
        v.pair_offsets.push_back(v.pairs.size());
        for (std::size_t k = i + 1; k < n2; ++k) {
            InputPairVariables pair{i, k, new_vector(f, source_bits), f.new_variable(), f.new_variable(), f.new_variable()};
            for (std::size_t bit = 0; bit < source_bits; ++bit) {
                equivalent_equal(f, pair.q_equal[bit], v.q[i][bit], v.q[k][bit]);
            }
            equivalent_equal(f, pair.p_equal, v.p[i], v.p[k]);
            Clause combined{v.v[i], v.v[k]};
            combined.insert(combined.end(), pair.q_equal.begin(), pair.q_equal.end());
            combined.push_back(pair.p_equal);
            equivalent_and(f, pair.t, combined); // 相同來源 + 同相位 + 兩個 V。
            combined.back() = -pair.p_equal;
            equivalent_and(f, pair.u, combined); // 相同來源 + 反相位 + 兩個 V。
            v.pairs.push_back(std::move(pair));
        }
    }
    // S：每個 output port 一分，所有 soft unit clause 的 weight 均為 1。
    for (const auto alpha : v.alpha) f.add_soft_clause(1, {alpha});
    for (const auto beta : v.beta) f.add_soft_clause(1, {beta});
    return result;
}

std::size_t add_support_size_constraints(MappingProblem& problem,
                                         const std::array<OutputSupport, 2>& supports) {
    const auto& v = problem.variables;
    const auto m1 = v.beta.size(), m2 = v.alpha.size();
    // 先完成維度檢查，避免錯誤 support 在公式中留下部分新增的 clauses。
    if (supports[0].outputs.size() != m1 || supports[1].outputs.size() != m2 ||
        v.c.size() != m2 || v.d.size() != m2) {
        throw std::invalid_argument("Support sizes do not match the mapping output dimensions");
    }
    for (std::size_t i = 0; i < m2; ++i) {
        if (v.c[i].size() != m1 || v.d[i].size() != m1) {
            throw std::invalid_argument("Invalid c/d matrix dimensions for support constraints");
        }
    }
    std::size_t pruned = 0;
    for (std::size_t i = 0; i < m2; ++i) {
        for (std::size_t j = 0; j < m1; ++j) {
            // c/d 第一維是 Circuit II 的 g_i，第二維是 Circuit I 的 f_j。
            // 比較 functional support；同相與反相有相同的 support 大小限制。
            if (supports[0].outputs[j].size() > supports[1].outputs[i].size()) {
                problem.formula.add_hard_clause({-v.c[i][j]});
                problem.formula.add_hard_clause({-v.d[i][j]});
                ++pruned;
            }
        }
    }
    return pruned;
}

std::size_t MappingCandidate::points() const {
    std::size_t count = 0;
    std::set<std::size_t> used;
    for (const auto& output : outputs) if (output.selected) { ++count; used.insert(output.circuit1_index); }
    return count + used.size();
}

MappingCandidate decode_mapping(const MappingProblem& problem, const maxsat::Model& model) {
    problem.formula.evaluate(model); // 包含 AMO 及 S/P/V/q、t/u 的正確性。
    const auto& v = problem.variables;
    MappingCandidate candidate;
    for (std::size_t i = 0; i < v.a.size(); ++i) {
        InputBinding binding;
        if (value(model, v.z[i])) binding.kind = InputBindingKind::Zero;
        if (value(model, v.o[i])) binding.kind = InputBindingKind::One;
        for (std::size_t j = 0; j < v.a[i].size(); ++j) {
            if (value(model, v.a[i][j]) || value(model, v.b[i][j])) {
                binding = {InputBindingKind::Input, j, value(model, v.b[i][j])};
            }
        }
        candidate.inputs.push_back(binding);
    }
    for (std::size_t i = 0; i < v.c.size(); ++i) {
        OutputBinding binding;
        for (std::size_t j = 0; j < v.c[i].size(); ++j) {
            if (value(model, v.c[i][j]) || value(model, v.d[i][j])) {
                binding = {true, j, value(model, v.d[i][j])};
            }
        }
        candidate.outputs.push_back(binding);
    }
    return candidate;
}

maxsat::Formula build_miter(const CircuitPairCnf& circuits, const MappingCandidate& candidate) {
    auto formula = circuits.formula;
    const auto& x = circuits.circuits[0].input_literals;
    const auto& y = circuits.circuits[1].input_literals;
    const auto& f = circuits.circuits[0].output_literals;
    const auto& g = circuits.circuits[1].output_literals;
    if (candidate.inputs.size() != y.size() || candidate.outputs.size() != g.size()) {
        throw std::invalid_argument("Candidate ports do not match miter circuits");
    }
    // 將 MaxSAT 選出的 selectors 代入 Ψ。未選的 a/b/z/o/c/d 不產生關係。
    // 因為 selectors 已固定，這等價於 gated miter，並避免混用兩個公式的 variable ids。
    for (std::size_t i = 0; i < y.size(); ++i) {
        const auto& binding = candidate.inputs[i];
        if (binding.kind == InputBindingKind::Zero) formula.add_hard_clause({-y[i]});
        if (binding.kind == InputBindingKind::One) formula.add_hard_clause({y[i]});
        if (binding.kind == InputBindingKind::Input) {
            const auto source = x.at(binding.circuit1_index) * (binding.inverted ? -1 : 1);
            formula.add_hard_clause({-y[i], source});
            formula.add_hard_clause({y[i], -source});
        }
    }
    Clause differences;
    for (std::size_t i = 0; i < g.size(); ++i) {
        const auto& binding = candidate.outputs[i];
        if (!binding.selected) continue;
        const auto target = f.at(binding.circuit1_index) * (binding.inverted ? -1 : 1);
        const auto mismatch = formula.new_variable(); // mismatch <-> (g_i XOR signed f_j)。
        formula.add_hard_clause({g[i], target, -mismatch});
        formula.add_hard_clause({-g[i], -target, -mismatch});
        formula.add_hard_clause({g[i], -target, mismatch});
        formula.add_hard_clause({-g[i], target, mismatch});
        differences.push_back(mismatch);
    }
    // 任一 selected pair 不同即為反例；零個 selected pair 的 OR 為 false -> UNSAT。
    formula.add_hard_clause(std::move(differences));
    return formula;
}

std::vector<maxsat::Clause> learn_from_counterexample(
    const MappingVariables& v, const std::array<OutputSupport, 2>& supports,
    const Counterexample& e) {
    if (supports[0].outputs.size() != v.beta.size() || supports[1].outputs.size() != v.alpha.size() ||
        e.inputs[0].size() != v.circuit1_input_count ||
        e.inputs[1].size() != v.a.size() || e.outputs[0].size() != v.beta.size() ||
        e.outputs[1].size() != v.alpha.size()) throw std::invalid_argument("Counterexample dimension mismatch");
    std::vector<Clause> result;
    for (std::size_t i = 0; i < v.alpha.size(); ++i) {
        const auto& ys = supports[1].outputs[i];
        for (std::size_t j = 0; j < v.beta.size(); ++j) {
            // g=f 時禁止 d，g!=f 時禁止 c，除非 C 中至少一個 input 關係改變。
            Clause clause{-(e.outputs[1][i] == e.outputs[0][j] ? v.d[i][j] : v.c[i][j])};
            for (const auto yi : ys) {
                for (const auto xj : supports[0].outputs[j]) {
                    clause.push_back(e.inputs[1].at(yi) == e.inputs[0].at(xj) ? v.b.at(yi).at(xj) : v.a.at(yi).at(xj));
                }
            }
            for (std::size_t p = 0; p < ys.size(); ++p) {
                for (std::size_t q = p + 1; q < ys.size(); ++q) {
                    const auto& pair = v.pair(ys[p], ys[q]);
                    clause.push_back(e.inputs[1].at(ys[p]) == e.inputs[1].at(ys[q]) ? pair.u : pair.t);
                }
            }
            for (const auto yi : ys) clause.push_back(e.inputs[1].at(yi) ? v.z.at(yi) : v.o.at(yi));
            result.push_back(std::move(clause));
        }
    }
    return result;
}

}  // namespace lsv
