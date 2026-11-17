#pragma once

#include "aig.hpp"
#include "maxsat.hpp"

#include <array>
#include <cstddef>
#include <vector>

namespace lsv {

// 單一電路的 AIG -> SAT 對照；兩個電路各持有一份 mapping。
struct AigCnfEncoding {
    // index 是 AIG variable id（不是 literal）；node 0 也有自己的 SAT variable，
    // 並由一條 hard unit clause 固定為 false。
    std::vector<maxsat::Variable> node_variables;
    std::vector<maxsat::Literal> input_literals;
    std::vector<maxsat::Literal> output_literals;
    std::size_t hard_clause_begin = 0;  // 在 Formula::hard_clauses() 中的起點。
    std::size_t hard_clause_count = 0;

    // AIG literal 的最低位反相轉成 SAT literal 的正負號。
    // 常數 0 -> +node_variables[0]，常數 1 -> -node_variables[0]。
    maxsat::Literal literal(lsv::Literal aig_literal) const;
};

// 將一份 AIG 的全部節點與邏輯關係加入現有公式，新增 clauses 全為 hard。
// 不固定 PI/PO 的值；PO 直接對應其 fanin literal，不另建立 output variable。
AigCnfEncoding encode_aig(const Aig& aig, maxsat::Formula& formula);

struct CircuitPairCnf {
    maxsat::Formula formula;
    std::array<AigCnfEncoding, 2> circuits;
};

// 兩個電路使用同一個 Formula 分配 SAT variables，因此 id 不會互相衝突。
// 本函式只編碼兩份電路本身，不加入輸入配對、輸出配對、miter 或 soft clauses。
CircuitPairCnf encode_circuit_pair(const Aig& circuit_1, const Aig& circuit_2);

}  // namespace lsv
