#include "aig_support.hpp"

#include <cstdint>
#include <limits>
#include <stdexcept>
#include <utility>

namespace lsv {

StructuralSupport structural_support(const Aig& aig) {
    aig.validate();
    const auto words = (aig.inputs.size() + 63) / 64;
    const auto nodes = static_cast<std::size_t>(aig.max_variable) + 1;
    if (words != 0 && nodes > std::numeric_limits<std::size_t>::max() / words / sizeof(std::uint64_t)) {
        throw std::overflow_error("Structural support bitset size overflow");
    }
    // 每個 node 一組 PI bitset，依拓樸順序聯集。node 0 一直維持空集合。
    std::vector<std::uint64_t> bits(nodes * words, 0);
    for (std::size_t i = 0; i < aig.inputs.size(); ++i) {
        bits[(aig.inputs[i] >> 1) * words + i / 64] |= std::uint64_t{1} << (i % 64);
    }
    for (const auto& gate : aig.gates) {
        for (std::size_t w = 0; w < words; ++w) {
            bits[(gate.output >> 1) * words + w] =
                bits[(gate.first >> 1) * words + w] | bits[(gate.second >> 1) * words + w];
        }
    }
    StructuralSupport result;
    for (const auto output : aig.outputs) {
        std::vector<std::size_t> support;
        for (std::size_t w = 0; w < words; ++w) {
            auto word = bits[(output >> 1) * words + w];
            while (word != 0) {
                const auto bit = static_cast<unsigned>(__builtin_ctzll(word));
                support.push_back(64 * w + bit);
                word &= word - 1;
            }
        }
        result.outputs.push_back(std::move(support));
    }
    return result;
}

}  // namespace lsv
