# 第一部分 Hard Clauses：兩個 Circuit 的 AIG → CNF

`include/aig_cnf.hpp` / `src/aig_cnf.cpp` 將兩份 AIG 的電路邏輯加入同一份 `maxsat::Formula`。**此 encoder 新增的 clauses 全部是 hard constraints。**

本文件的 `--prepare` / `--encode-aig` 模式只匯出電路本身的邏輯，兩個電路的 PI 保持獨立且自由。完整 mapping、miter 與 soft objective 已由 `--match` / `--match-aig` 提供，請看 [Matching flow 說明](MATCHING_README.md)。

## 從先前產生的 AIG 執行

在 WSL / Linux 專案根目錄：

```bash
make -j2
./build/bmatch --encode-aig \
  aig_output/case04/circuit_1.aig \
  aig_output/case04/circuit_2.aig \
  --out-dir maxsat_output/case04_cnf
```

此模式直接讀取兩份 binary `.aig`，不需重新呼叫 ABC。輸出為：

```text
maxsat_output/case04_cnf/
  circuits.cnf
  circuits.wcnf
  circuit_variables.tsv
```

- `circuits.cnf`：合併兩個 circuit 的標準 DIMACS CNF。
- `circuits.wcnf`：同一份公式的 WCNF，可直接送入現有 MaxSAT solver adapter。
- `circuit_variables.tsv`：兩個電路的所有 AIG nodes、PI、PO 到 SAT literals 的對照。

這些檔案在相同輸出目錄重新執行時會覆寫。編碼模式只建立公式，不呼叫 solver，也不產生 matching 結果。

## 從 Verilog 一次完成

原有 `--prepare` 現在也會接上此 encoder：

```bash
./build/bmatch --prepare \
  ProblemA_testcase/release/case04/circuit_1.v \
  ProblemA_testcase/release/case04/circuit_2.v \
  --abc /home/justin/abc/abc \
  --out-dir maxsat_output/case04_cnf
```

此模式會先在輸出目錄的 `aig/` 產生兩份 AIG，再輸出上述三個 CNF/mapping 檔案。

case04 實測結果：

```text
Circuit 1: PI=12 PO=4 AND=69 SAT variables=82 hard clauses=208
Circuit 2: PI=12 PO=4 AND=70 SAT variables=83 hard clauses=211
Total: variables=165 hard=419 soft=0
```

若要單獨檢查這份純電路公式是否可滿足，可使用：

```bash
./build/bmatch --solve-wcnf maxsat_output/case04_cnf/circuits.wcnf \
  --out-dir maxsat_output/case04_cnf/check
```

預期 cost 為 `0`，因為沒有 soft clauses。這個 SAT 結果只代表兩份電路的內部邏輯可成立，尚未宣稱有任何 matching。

## AND 節點的三條 Hard Clauses

對每個 `z = a AND b`，使用完整 Tseitin 等價編碼：

```text
z ↔ (a ∧ b)

(¬z ∨ a)
(¬z ∨ b)
( z ∨ ¬a ∨ ¬b)
```

前兩條表示 `z → a` 與 `z → b`；第三條表示 `(a ∧ b) → z`。三條全都透過 `Formula::add_hard_clause()` 加入，確保 CNF model 的每個內部節點值與真實電路一致。

反相的 fanin 已轉成 signed SAT literal，因此同樣三條公式也適用於 `z = !a AND b`、`z = a AND !b` 等情況，不需建立 NOT variable。

## SAT 變數與常數

每份 AIG 的 variable ids 為 `0..M`，其中 node `0` 是常數 false。Encoder 為每個 node 分配一個 SAT variable：

```text
SAT variables per circuit = M + 1
Hard clauses per circuit = 3 × AND gate count + 1
```

額外的一條 unit clause 是：

```text
¬sat_variable_of_node_0
```

因此：

- AIG literal `0` 對應常數 node 的正 SAT literal，被固定為 false。
- AIG literal `1` 對應同一個 SAT variable 的負 literal，值必為 true。
- 一般 AIG literal `2*k` 對應 node `k` 的正 SAT literal。
- 一般 AIG literal `2*k+1` 對應 node `k` 的負 SAT literal。

兩份電路各自保留常數 node 的 SAT variable，其他 node 的 SAT ids 也全部分開。Circuit I 與 Circuit II 透過同一份 `Formula::new_variable()` 分配變數，所以即使 AIG node id 相同，SAT variable id 仍不同。

PI 只有變數，沒有被額外固定為 0 或 1；未使用的 PI 也保留。PO 則直接使用其 fanin 的 signed SAT literal，不另建 PO variable：PO 可能反相、直接接 PI、接常數，或與其他 PO 共用 literal，這些情況均保留。

## C++ API

```cpp
#include "aig_cnf.hpp"

auto first = lsv::Aig::read_binary("circuit_1.aig");
auto second = lsv::Aig::read_binary("circuit_2.aig");
auto problem = lsv::encode_circuit_pair(first, second);

// 已包含兩份電路的 hard clauses。
auto& formula = problem.formula;
auto& c1 = problem.circuits[0];
auto& c2 = problem.circuits[1];

// 將任意 AIG literal 轉成此電路的 SAT literal。
auto signal_literal = c1.literal(first.outputs[0]);

// 依照 AIG port 順序取得 PI/PO 的 SAT literals。
auto first_pi = c1.input_literals[0];
auto second_po = c2.output_literals[0];

formula.write_cnf("circuits.cnf");
formula.write_wcnf("circuits.wcnf");
```

後續直接向 `problem.formula` 加上下一部分 constraints 即可，變數可繼續用 `new_variable()` 分配。也可以用 `encode_aig(aig, existing_formula)` 將一份電路加入已有公式；encoder 會從目前的 variable / clause 位置繼續新增。

`AigCnfEncoding` 中：

- `node_variables[k]`：AIG node id `k` 的正 SAT variable。
- `literal(aig_literal)`：將 AIGER literal 轉為 signed DIMACS literal。
- `input_literals` / `output_literals`：依 port 順序儲存的 SAT literals。
- `hard_clause_begin` / `hard_clause_count`：這份電路在 `formula.hard_clauses()` 的起點與數目。

Encoder 在新增變數前先驗證 graph：node ids 必須緊密分配、PI/AND 定義不可重複、gate 順序須為拓樸順序，且所有 fanin/PO 都有定義。這符合既有 binary AIGER reader 的 graph 表示。

## 對照表格式

`circuit_variables.tsv` 的欄位：

```text
circuit    kind    index    aig_literal    sat_literal    name
```

`circuit` 為 1 或 2；`kind` 為 `node`、`input` 或 `output`。node 的 `index` 是 AIG variable id，PI/PO 的 `index` 是從 0 開始的 port 順序。`sat_literal` 的正負號保留反相資訊；node rows 使用正 literal，node 0 的值由 hard unit clause 固定。

名稱中的反斜線、tab、換行分別用 `\\`、`\t`、`\n`、`\r` 跳脫。Node rows 的名稱為 `-`，PI/PO rows 保留原始 port 名稱；沒有 symbol names 的 AIG，其名稱欄位為空。

目前沒有 soft clauses，所以 WCNF header 的 `top = 1`，每條 clause 的 weight 也是 `1`。**weight 等於 `top` 代表 hard clause**，並非 unit-weight soft clause。之後加入 soft clauses 時重新匯出 WCNF，`top` 會自動更新。

`Formula::write_cnf()` 只接受純 hard 公式；若之後加入 soft clauses，會拒絕寫成普通 CNF，應改用 `write_wcnf()`。

## 測試

```bash
make test-aig-cnf ABC=/home/justin/abc/abc
```

全部 C++ 測試：

```bash
make test ABC=/home/justin/abc/abc
```

新增測試包括：AND 的全部 truth-table 及 fanin phases、所有 PI 組合的唯一內部值、兩電路變數獨立、常數、反相/alias outputs、未使用 PI、加入現有公式、CNF/WCNF 內容、非法 AIG，以及透過 Open-WBO 驗證固定 PI 後的輸出值。所有 40 份 benchmark circuit 也已通過 AIG 模擬與 hard CNF 的比對。
