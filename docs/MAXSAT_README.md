# C++ 主程式與 Partial MaxSAT 介面

本階段已下載及編譯 **Open-WBO**，並新增 C++ `bmatch` 主程式、通用 Partial MaxSAT 公式 API，以及 solver adapter。[兩個 AIG 的電路 hard clauses](AIG_CNF_README.md) 與新版 `reference/Copy of match (2).pdf` 的 matching formulation 都已加入；完整 MaxSAT/SAT flow、精確 functional support 和執行指令請看 [MATCHING_README.md](MATCHING_README.md)。本文件說明通用 solver 介面與單獨匯出電路 CNF 的模式。

選用 Open-WBO 是因為它本身為 C++，支援 weighted / unweighted partial MaxSAT，並有標準 WCNF 輸入和文字結果介面。這裡使用 OLL 後端（`-algorithm=4`）；RC2 也是以 OLL 為基礎的另一個 solver，兩者不是相同實作。後續可以替換 adapter，主程式不需直接依賴 Open-WBO 內部 classes。

## 建置與下載工具

請在 **WSL / Linux** 的專案根目錄執行：

```bash
cd /mnt/c/justin/LSV_project
bash tools/install_maxsat.sh
make -j2
```

此工作目錄已完成下載與編譯，可以直接 `make`。`make install-maxsat` 等同於執行安裝腳本。

安裝腳本固定使用官方 commit：

```text
Repository: https://github.com/sat-group/open-wbo.git
Commit:     80f3073e41028b219b0b0ad7c61fba28351f88e6
Executable: .tools/open-wbo/open-wbo_release
Build log:  .tools/open-wbo/build.log
```

需要 `git`、`g++`、GNU Make、zlib 開發檔。若缺少 `gmpxx.h`，腳本會使用 Ubuntu 的 `apt-get download libgmp-dev`，將套件解壓到 `.tools/maxsat-deps/`，並靜態連結 GMP。沒有安裝或修改 WSL 的系統套件，也不需要 sudo。所有工具原始碼、授權檔及下載套件都保留在 `.tools/`；這個目錄已由 `.gitignore` 忽略，可用腳本重建。

Open-WBO 上游 Makefile 依賴當前目錄，因此腳本先 `cd` 再 `make`。目前腳本針對這個 Ubuntu / WSL 環境；其他 Linux 系統可自行安裝 GMP / zlib 開發檔後使用同一套 C++ 程式。

## 主程式模式一：準備兩個電路

```bash
./build/bmatch --prepare \
  ProblemA_testcase/release/case04/circuit_1.v \
  ProblemA_testcase/release/case04/circuit_2.v \
  --abc /home/justin/abc/abc \
  --out-dir maxsat_output/case04
```

此模式將兩份電路讀入 C++ `Aig`，將 `.aig` / `.aag` 寫入 `maxsat_output/case04/aig/`，再產生 `circuits.cnf`、`circuits.wcnf` 與 `circuit_variables.tsv`。兩份電路共用一份 Formula，但使用獨立的 SAT variables；所有電路邏輯 clauses 都是 hard constraints。

如果已經有 binary AIGER，可以直接使用 `--encode-aig CIRCUIT_1.aig CIRCUIT_2.aig --out-dir DIR`。這兩種模式印出 `ENCODED`，**不呼叫 MaxSAT solver，也不產生 matching 檔案**。搜尋 matching 請使用 `--match` 或 `--match-aig`。

## 主程式模式二：測試 solver 介面

以下範例只用來測試通用 MaxSAT I/O，與 Boolean matching 建模無關：

```bash
./build/bmatch --solve-wcnf examples/maxsat_demo.wcnf \
  --out-dir maxsat_output/demo
```

測試公式：

```text
hard: x1 OR x2
soft: NOT x1，weight = 3
soft: NOT x2，weight = 2
```

最佳解為 `x1 = false, x2 = true`，被違反的 soft weight 總和為 `2`：

```text
Status: OPTIMAL
Timed out: no
Unsatisfied soft weight: 2
v -1 2 0
```

`v -1 2 0` 代表 variable 1 為 false、variable 2 為 true，最後 `0` 是結尾符號。每次求解都建立獨立的 `run-XXXXXX/`，保留：

```text
maxsat_output/demo/run-XXXXXX/
  problem.wcnf
  solver.log
  result.txt
```

可以明確指定 Open-WBO 的位置與 wall-clock 時限：

```bash
./build/bmatch --solve-wcnf examples/maxsat_demo.wcnf \
  --solver ./.tools/open-wbo/open-wbo_release \
  --timeout 60 \
  --out-dir maxsat_output/demo
```

省略 `--solver` 時，先使用環境變數 `MAXSAT_SOLVER`，否則使用 `.tools/open-wbo/open-wbo_release`。`--solver` 目前指向 **Open-WBO executable**，不是任意 solver 的通用命令列；其他 solver 需實作自己的 adapter。`--abc` 的預設值則是 `$ABC` 或 PATH 中的 `abc`。

相對路徑以當前工作目錄為準，含空白的路徑請加引號。主程式使用 POSIX 子程序介面，請在 WSL / Linux 執行；PowerShell 也可透過：

```powershell
cd C:\justin\LSV_project
wsl --exec make
wsl --exec ./build/bmatch --solve-wcnf examples/maxsat_demo.wcnf
```

## C++ API

主要介面在 `include/maxsat.hpp`。最小使用範例：

```cpp
#include "maxsat.hpp"

namespace mx = lsv::maxsat;

mx::Formula formula;
auto x1 = formula.new_variable();
auto x2 = formula.new_variable();

// 此處只是通用 API 範例，不是預設的 matching encoding。
formula.add_hard_clause({x1, x2});
formula.add_soft_clause(3, {-x1});
formula.add_soft_clause(2, {-x2});

mx::OpenWboSolver backend(".tools/open-wbo/open-wbo_release");
const mx::Solver& solver = backend;
mx::SolveOptions options;
options.timeout_seconds = 60;
options.artifact_directory = "maxsat_output/api";
auto result = solver.solve(formula, options);

if (result.status == mx::Status::Optimal) {
    auto optimum_cost = *result.cost;
    bool first = result.value(x1);
    bool second = result.value(x2);
    // 通用 API 取得 model；Boolean matching 的解碼實作位於 matching_formula.cpp。
}
```

API 行為：

- `new_variable()`：分配從 **1** 開始的 variable id，不限定變數的領域意義。
- `add_hard_clause(literals)`：必須成立的 OR clause；空 hard clause 表示無解。
- `add_soft_clause(weight, literals)`：希望成立的 OR clause，weight 必須為正整數。空 soft clause 永遠不成立，其 weight 必定計入 cost。
- `write_wcnf(path)` / `read_wcnf(path)`：匯出／讀取 `p wcnf variables clauses top` 格式。
- `write_cnf(path)`：輸出普通 DIMACS CNF；只允許完全沒有 soft clauses 的公式。
- `evaluate(model)`：獨立檢查 model 是否滿足所有 hard clauses，並重新計算被違反的 soft weight 總和。
- `Solver::solve(...)`：抽象 solver 介面，回傳狀態、cost、model、是否逾時、執行時間與產物路徑。

**Literal 編碼與 AIGER 不同。**`lsv::maxsat::Literal` 使用 DIMACS signed integer：`x` 表示正相，`-x` 表示反相，clause vector 內不接受 `0`。`lsv::Literal` 則是先前 AIGER 的 `2 * variable_id + inversion_bit`。之後 encoder 必須建立明確的 AIG node → SAT variable 對照，不能直接混用這兩種數值。

Weight 使用 64-bit unsigned 儲存，但為配合 Open-WBO 的 signed cost/parser，總 soft weight 限制為 `INT64_MAX - 1`。匯出時 `top = total_soft_weight + 1`，hard clauses 的 weight 設為 `top`。Reader 支援舊式 WCNF、整行 `c` 註解及跨行 clauses；不處理新版 `h` 格式或 `.gz`。

MaxSAT cost 是「被違反 soft clauses 的權重總和」，目標是**最小化**。若要以滿足 soft weight 表達，則為 `total_soft_weight - cost`。在新版 PDF 的 matching formulation 中，每個 alpha/beta 的 weight 是 1，因此最佳解的 `points = m1 + m2 - cost`；任意通用 WCNF 的 cost 則由其自身 objective 決定。

## 狀態、檢查與限制

| 狀態 | 意義 | `cost` / `model` |
| --- | --- | --- |
| `Optimal` | solver 已證明最佳解 | 有 |
| `Feasible` | 有可行解，尚未證明最佳；也可能在逾時時保留下來 | 有 |
| `Unsatisfiable` | hard clauses 無法同時滿足 | 無 |
| `Unknown` | 未取得可驗證的解或證明，例如逾時 | 無 |

主程式 exit code：`0` 為電路編碼完成、求得最佳解或完成 UNSAT 判定；`2` 為 FEASIBLE / UNKNOWN；`1` 為格式、檔案、工具或 solver 回傳錯誤。可由輸出的 `Status` 區分求解結果。

Adapter 檢查 Open-WBO 的 `s` / `o` / `v` 與 process exit code 是否一致，並對 model 重新檢查每個 hard clause、重新計算 cost。solver 沒有使用的變數可能不出現在 model；介面先補 false，只有補完後仍通過完整公式與 cost 檢查才接受。最佳性與 UNSAT 證明信任 solver，尚未加入 proof certificate 驗證。

逾時使用 wall-clock 控制並終止、回收真正的 solver process。完整可驗證的 incumbent 可回傳 FEASIBLE；不完整 model 不會被冒充為最佳解或 UNSAT。沒有 clauses / 只有常量 clauses 的邊界公式由 C++ 直接正確判定，避免上游 solver 對空 model 的限制。

**目前每次 `solve` 都啟動新的 Open-WBO process。**可以向 C++ `Formula` 增加 clauses 後再求解，但不跨次保留 Open-WBO 的 learnt clauses，也沒有提供 assumptions、unsat core 或 RC2 式的原生 incremental API。如果後續方法需要這些功能，可在 `Solver` 介面下新增對應後端。

## 程式分工與測試

| 檔案 | 工作 |
| --- | --- |
| `src/main.cpp` | `bmatch` 主程式、AIG→CNF preparation、WCNF 求解模式 |
| `include/aig_cnf.hpp` / `src/aig_cnf.cpp` | 電路邏輯 hard clauses 與 AIG→SAT 變數對照 |
| `include/maxsat.hpp` | 公式、clause、solver、result 的 C++ 介面 |
| `src/maxsat_formula.cpp` | 變數分配、clause 驗證、WCNF 讀寫、model/cost 檢查 |
| `src/maxsat_solver.cpp` | Open-WBO adapter、子程序、時限、狀態與 model 解析 |
| `tools/install_maxsat.sh` | 固定版本工具下載與建置；只是安裝腳本，應用程式為 C++ |
| `tests/test_maxsat.cpp` | C++ 單元與真實 solver 整合測試 |
| `examples/maxsat_demo.wcnf` | 通用 API 測試公式 |

只測 MaxSAT 介面：

```bash
make test-maxsat
```

連同先前 AIG 轉換測試一起執行：

```bash
make test ABC=/home/justin/abc/abc
```

涵蓋 weighted/unweighted、64-bit weights、hard UNSAT、hard-only、空公式、空 clauses、重複求解、WCNF 格式與邊界檢查、30 組隨機公式和全輸入窮舉最佳值的比較，以及 model/cost 錯誤、status/exit code 矛盾、實際逾時與部分輸出。

工具依據：[Open-WBO 官方原始碼與命令說明](https://github.com/sat-group/open-wbo)、[官方建置說明](https://github.com/sat-group/open-wbo/blob/master/INSTALL)。
