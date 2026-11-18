#include "aig_cnf.hpp"

#include <limits>
#include <stdexcept>

namespace lsv {

maxsat::Literal AigCnfEncoding::literal(lsv::Literal aig_literal) const {
    const auto node = aig_literal >> 1;
    if (node >= node_variables.size() || node_variables[node] <= 0) {
        throw std::out_of_range("AIG literal is not present in this CNF mapping");
    }
    const auto variable = node_variables[node];
    return (aig_literal & 1U) != 0 ? -variable : variable;
}

AigCnfEncoding encode_aig(const Aig& aig, maxsat::Formula& formula) {
    const auto added_variables = static_cast<std::uint64_t>(aig.max_variable) + 1;
    const auto added_clauses = 3ULL * aig.gates.size() + 1;
    if (static_cast<std::uint64_t>(formula.variable_count()) + added_variables >
            static_cast<std::uint64_t>(std::numeric_limits<int>::max() / 2) ||
        formula.hard_clauses().size() + formula.soft_clauses().size() + added_clauses >
            static_cast<std::uint64_t>(std::numeric_limits<int>::max())) {
        throw std::overflow_error("AIG CNF exceeds the MaxSAT variable/clause limits");
    }
    aig.validate();  // 完整驗證後才修改 Formula。
    AigCnfEncoding result;
    result.hard_clause_begin = formula.hard_clauses().size();
    result.node_variables.reserve(static_cast<std::size_t>(added_variables));
    for (std::uint64_t node = 0; node < added_variables; ++node) {
        result.node_variables.push_back(formula.new_variable());
    }

    // 每個電路的 node 0 獨立固定為 false；其負 literal 就代表 true。
    formula.add_hard_clause({-result.node_variables[0]});
    for (const auto& gate : aig.gates) {
        const auto z = result.literal(gate.output);
        const auto a = result.literal(gate.first);
        const auto b = result.literal(gate.second);
        // Tseitin 等價編碼：z <-> (a AND b)。三條都必須存在，
        // 才能同時保證 z -> a,b 與 (a AND b) -> z。
        formula.add_hard_clause({-z, a});
        formula.add_hard_clause({-z, b});
        formula.add_hard_clause({z, -a, -b});
    }
    for (const auto input : aig.inputs) {
        result.input_literals.push_back(result.literal(input));
    }
    for (const auto output : aig.outputs) {
        // PO 可能是反相邊、常數，或與其他 PO 共用同一個 literal。
        result.output_literals.push_back(result.literal(output));
    }
    result.hard_clause_count = formula.hard_clauses().size() - result.hard_clause_begin;
    return result;
}

CircuitPairCnf encode_circuit_pair(const Aig& circuit_1, const Aig& circuit_2) {
    CircuitPairCnf result;
    result.circuits[0] = encode_aig(circuit_1, result.formula);
    result.circuits[1] = encode_aig(circuit_2, result.formula);
    return result;
}

}  // namespace lsv
