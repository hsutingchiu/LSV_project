#pragma once

#include "aig.hpp"

#include <cstddef>
#include <vector>

namespace lsv {

// outputs[k] 是第 k 個 PO 的 structural support，元素為排序且不重複的 PI index。
// 使用 port index 而非 AIG node id；反相邊不改變 support，常數的 support 為空。
struct StructuralSupport {
    std::vector<std::vector<std::size_t>> outputs;
};

StructuralSupport structural_support(const Aig& aig);

}  // namespace lsv
