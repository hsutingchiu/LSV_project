#pragma once

#include "aig_cnf.hpp"
#include "aig_support.hpp"
#include "sat.hpp"

#include <array>
#include <iosfwd>
#include <optional>

namespace lsv {

using VariableMatrix = std::vector<std::vector<maxsat::Variable>>;

struct InputPairVariables {
    std::size_t first, second;          // Circuit II 的 PI index，first < second。
    // 下列兩種 equality 是 Tseitin auxiliary，定義新版 PDF 的來源/相位比較。
    std::vector<maxsat::Variable> q_equal; // 第 k 項 <-> (q[first][k] == q[second][k])。
    maxsat::Variable p_equal;            // <-> (p[first] == p[second])。
    maxsat::Variable t, u;
};

// 依 Copy of match (2).pdf：a/b/c/d/s 第一維是 Circuit II，第二維是 Circuit I。
// z/o 分別代表 constant 0/1；alpha/beta 分別計算 Circuit II/I 的 matched PO。
struct MappingVariables {
    std::size_t circuit1_input_count = 0;
    VariableMatrix a, b, c, d;
    std::vector<maxsat::Variable> z, o, alpha, beta;
    VariableMatrix s;                    // S_ij <-> (a_ij OR b_ij)：來源選擇。
    std::vector<maxsat::Variable> p, v;   // P_i：來源反相；V_i：有映射到某個 x_j。
    VariableMatrix q;                    // q[i][k]：來源 index 的第 k bit，LSB first。
    std::vector<InputPairVariables> pairs;
    std::vector<std::size_t> pair_offsets;
    const InputPairVariables& pair(std::size_t first, std::size_t second) const;
};

struct MappingProblem {
    maxsat::Formula formula;  // F^(i) = H^(i) union S；電路 CNF 位於另一份 miter 公式。
    MappingVariables variables;
};

MappingProblem build_mapping_problem(std::size_t n1, std::size_t n2, std::size_t m1, std::size_t m2);

// 兩份 functional support 完成後，將 |support(f_j)| > |support(g_i)| 的 c_ij/d_ij
// 各加入一條 negative hard unit clause。回傳被排除的 output pair 數（不是 clause 數）。
std::size_t add_support_size_constraints(MappingProblem& problem,
                                         const std::array<OutputSupport, 2>& supports);

enum class InputBindingKind { Unbound, Input, Zero, One };
struct InputBinding {
    InputBindingKind kind = InputBindingKind::Unbound;
    std::size_t circuit1_index = 0;
    bool inverted = false;
};
struct OutputBinding {
    bool selected = false;
    std::size_t circuit1_index = 0;
    bool inverted = false;
};
struct MappingCandidate {
    std::vector<InputBinding> inputs;
    std::vector<OutputBinding> outputs;
    std::size_t points() const; // 每個 selected g_i 加一，每個被使用的 f_j 再加一。
};

MappingCandidate decode_mapping(const MappingProblem& problem, const maxsat::Model& model);
maxsat::Formula build_miter(const CircuitPairCnf& circuits, const MappingCandidate& candidate);

struct Counterexample {
    std::array<std::vector<bool>, 2> inputs, outputs;
};

// 對所有 (g_i,f_j) 加入 -d_ij OR C（輸出相同），或 -c_ij OR C（輸出不同）。
// C 僅參考兩個 output 已確認的 functional support，包含 a/b、t/u、z/o。
std::vector<maxsat::Clause> learn_from_counterexample(
    const MappingVariables& variables, const std::array<OutputSupport, 2>& supports,
    const Counterexample& counterexample);

enum class MatchingStatus { Matched, NoMatch, Unknown };
struct MatchingOptions {
    double timeout_seconds = 300.0; // 整個 support/建模/CEGAR 流程的共用時間預算。
    std::size_t max_iterations = 0; // 0 = 不限制；達上限回報 UNKNOWN。
    std::filesystem::path artifact_directory = "maxsat_output";
    bool keep_artifacts = false; // 除錯時才輸出每輪公式、log、support、反例等紀錄。
    std::filesystem::path matching_output; // 空值使用本次目錄/matching.out。
    std::ostream* progress = nullptr;
};
struct MaxsatScoreDrop {
    std::size_t previous_iteration, iteration; // 沿用 0-based iteration 編號。
    maxsat::Weight previous_points, points;   // MaxSAT 得分 = 全部 soft weight - cost。
};

struct MatchingResult {
    MatchingStatus status = MatchingStatus::Unknown;
    bool optimal = false;
    std::size_t iterations = 0, learned_clauses = 0, points = 0, total_outputs = 0;
    double seconds = 0;
    bool support_complete = false;
    double support_seconds = 0;
    std::size_t structural_support_pairs = 0, functional_support_pairs = 0;
    std::size_t support_sat_queries = 0, support_truth_table_cones = 0;
    std::size_t support_size_pruned_pairs = 0;
    // 第一次 iteration 前、加入 support 大小限制後的快照；尚未建模時維持空值。
    std::optional<std::size_t> initial_h_variables, initial_h_clauses;
    std::vector<MaxsatScoreDrop> maxsat_score_drops;
    std::string reason;
    MappingCandidate candidate;
    std::filesystem::path directory, matching_path;
};

// 實作 PDF flow：support -> MaxSAT mapping -> SAT miter -> learning -> 重複。
// 唯有 miter UNSAT 才輸出 matching.out；其他 PDF preprocessing 未加入。
MatchingResult match_circuits(const std::array<Aig, 2>& aigs, const maxsat::Solver& mapping_solver,
                             const sat::Solver& miter_solver, const MatchingOptions& options = {});

}  // namespace lsv
