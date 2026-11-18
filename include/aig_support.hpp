#pragma once

#include "aig.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace lsv {

// outputs[k] 是第 k 個 PO 的 support，元素為排序且不重複的 PI index。
// 使用 port index 而非 AIG node id；實際為 structural 或 functional 由計算函式決定。
struct OutputSupport {
    std::vector<std::vector<std::size_t>> outputs;
};

using StructuralSupport = OutputSupport; // 保留既有 structural_support API 的名稱。
StructuralSupport structural_support(const Aig& aig);

namespace sat { class Solver; }

struct FunctionalSupportOptions {
    double timeout_seconds = 300.0; // 整份 AIG 的共用預算，包含 structural support 與所有查詢。
    std::size_t truth_table_max_inputs = 12; // 小 cone 用打包真值表，較大 cone 用 SAT。
    bool keep_artifacts = false;
    std::filesystem::path artifact_directory = "maxsat_output/support";
};

struct FunctionalSupportResult {
    // 只有全部 PO 都精確完成時才提供 support，避免拿部分結果進行 learning。
    std::optional<OutputSupport> support;
    std::size_t structural_pairs = 0, functional_pairs = 0;
    std::size_t truth_table_cones = 0, sat_queries = 0, reused_outputs = 0;
    bool timed_out = false;
    std::string reason;
    bool complete() const { return support.has_value(); }
};

// 先求 structural 候選集合，再判斷 f(x_i=0) XOR f(x_i=1) 是否可成立。
// SAT 表示有功能相依，UNSAT 表示可移除；UNKNOWN 不退回 structural 近似值。
FunctionalSupportResult functional_support(const Aig& aig, const sat::Solver& solver,
                                           const FunctionalSupportOptions& options = {});

}  // namespace lsv
