#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace lsv::maxsat {

// 與 AIGER literal 分開：這裡使用 DIMACS 的 +/- variable id，從 1 開始。
// 例如 {1, -2} 表示 x1 OR NOT x2；0 僅是檔案中的 clause 結尾標記。
using Variable = int;
using Literal = int;
using Clause = std::vector<Literal>;
using Weight = std::uint64_t;
using Model = std::vector<std::int8_t>;  // index = variable id，0/1 = false/true。

struct SoftClause {
    Weight weight;
    Clause literals;
};

// 僅管理通用 Partial MaxSAT 公式，不包含任何 Boolean matching 的建模。
class Formula {
public:
    Variable new_variable();
    void add_hard_clause(Clause clause);
    void add_soft_clause(Weight weight, Clause clause);

    Variable variable_count() const { return variables_; }
    const std::vector<Clause>& hard_clauses() const { return hard_; }
    const std::vector<SoftClause>& soft_clauses() const { return soft_; }
    Weight total_soft_weight() const { return total_weight_; }

    // 舊式 WCNF：p wcnf variables clauses top，top = sum(soft weights) + 1。
    void write_wcnf(const std::filesystem::path& path) const;
    static Formula read_wcnf(const std::filesystem::path& path);

    // 普通 DIMACS CNF。只允許沒有 soft clauses 的公式，避免默默遺失目標函式。
    void write_cnf(const std::filesystem::path& path) const;

    // 獨立檢查 solver model：所有 hard 必須成立，回傳被違反 soft 的權重總和。
    Weight evaluate(const Model& model) const;

private:
    void validate(const Clause& clause) const;
    Variable variables_ = 0;
    Weight total_weight_ = 0;
    std::vector<Clause> hard_;
    std::vector<SoftClause> soft_;
};

enum class Status { Optimal, Feasible, Unsatisfiable, Unknown };
const char* status_name(Status status);

struct SolveOptions {
    double timeout_seconds = 300.0;  // wall-clock；逾時不等於 UNSAT。
    std::filesystem::path artifact_directory = "maxsat_output";
};

struct Result {
    Status status = Status::Unknown;
    std::optional<Weight> cost;  // sum(被違反 soft 的 weights)，越小越好。
    Model model;               // 有可行解才有 model；index 0 不使用。
    bool timed_out = false;
    double seconds = 0.0;
    int solver_exit_code = 0;
    std::filesystem::path formula_path;
    std::filesystem::path log_path;

    bool has_model() const { return !model.empty(); }
    bool value(Variable variable) const;
};

// 主程式只依賴這個抽象介面；之後可加入 RC2 / 其他 solver 的 adapter。
class Solver {
public:
    virtual ~Solver() = default;
    virtual Result solve(const Formula& formula, const SolveOptions& options = {}) const = 0;
};

// 透過外部 C++ Open-WBO executable + WCNF 溝通，不綁定其內部資料結構。
// 每次 solve 都啟動新 process；目前不跨 solve 保留 solver 的 learnt clauses。
class OpenWboSolver final : public Solver {
public:
    explicit OpenWboSolver(std::string executable = ".tools/open-wbo/open-wbo_release");
    Result solve(const Formula& formula, const SolveOptions& options = {}) const override;

private:
    std::string executable_;
};

}  // namespace lsv::maxsat
