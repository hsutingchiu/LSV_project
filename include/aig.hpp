#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace lsv {

// AIGER literal：2 * variable_id + inversion_bit。
// 0 = false，1 = true；反相只需 literal ^ 1，不建立額外的 NOT node。
using Literal = std::uint32_t;

struct AndGate {
    Literal output;
    Literal first;
    Literal second;
};

// 純組合 AIG，AND gates 按拓樸順序儲存。PI/PO 名稱與 vector index 對應。
// 各 circuit 使用獨立的 variable id 空間，相同 id 不代表兩電路的對應關係。
struct Aig {
    std::uint32_t max_variable = 0;
    std::vector<Literal> inputs;
    std::vector<Literal> outputs;
    std::vector<AndGate> gates;
    std::vector<std::string> input_names;
    std::vector<std::string> output_names;

    // 檢查 dense node ids、PI/AND 定義及拓樸順序，供 CNF 與 support 共用。
    void validate() const;

    // 讀取 ABC write_aiger -s 產生的 binary AIGER；拒絕 latches / properties。
    static Aig read_binary(const std::filesystem::path& path);

    // 輸出相同 graph 的標準文字 AIGER，含 iN/oN port symbol table。
    void write_ascii(const std::filesystem::path& path) const;

    // 供測試及後續 simulation 使用；input_values 順序與 inputs 相同。
    std::vector<bool> evaluate(const std::vector<bool>& input_values) const;
};

}  // namespace lsv
