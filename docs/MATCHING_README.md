# C++ Boolean matching：新版 formulation 的 MaxSAT / SAT flow

程式依新版 [reference/Copy of match (2).pdf](<../reference/Copy of match (2).pdf>) 的 7 頁 formulation 實作，並將初始 support 改為 **精確 functional support**：先計算 structural 候選，再用真值表／SAT 檢查功能相依。接著重複「Partial MaxSAT 求 mapping → SAT miter 驗證 → 從反例加入 learned hard clauses」。Miter UNSAT 後輸出競賽格式的 matching 與分數。PDF 的其他 preprocessing 目前略過。

## 編譯與執行

在 WSL / Linux 執行；C++17、GNU Make、ABC、Open-WBO、MiniSAT 都使用前面階段的工具。

```bash
cd /mnt/c/justin/LSV_project
make -j2
```

直接讀取競賽的 `input` 檔，程式會取得兩個 Verilog 檔名，再呼叫 ABC 轉成 AIG：

```bash
./build/bmatch ProblemA_testcase/release/case01/input \
  --abc /home/justin/abc/abc \
  --timeout 300 \
  --out-dir maxsat_output/match_case01
```

`input` 中的相對 circuit 路徑以 **input 所在目錄** 為準，與執行程式的工作目錄無關。兩個 circuit 區段的 bus 數量、各 bus 的寬度和 port names 都會讀過，但暫時不保存 bus 資訊、不建立 bus constraints。

若要指定 matching 檔案位置，可使用競賽的兩參數形式：

```bash
./build/bmatch ProblemA_testcase/release/case01/input \
  maxsat_output/case01.match --abc /home/justin/abc/abc
```

也接受 `--input INPUT --output MATCH`，或 `--match INPUT --output MATCH`。明確指定的 output 路徑以執行時工作目錄為準；只有驗證成功才寫入。預設仍將 matching 寫入本次 `match-XXXXXX/matching.out`。

已有保留 PI/PO 名稱的 binary AIGER 時，仍可使用：

```bash
./build/bmatch --match-aig \
  aig_output/case04/circuit_1.aig \
  aig_output/case04/circuit_2.aig \
  --solver .tools/open-wbo/open-wbo_release \
  --minisat .tools/minisat \
  --timeout 300 \
  --out-dir maxsat_output/match_case04
```

原本直接輸入兩份 Verilog 的模式也可使用，ABC 執行 `read_verilog; strash; write_aiger -s`：

```bash
./build/bmatch --match \
  ProblemA_testcase/release/case01/circuit_1.v \
  ProblemA_testcase/release/case01/circuit_2.v \
  --abc /home/justin/abc/abc \
  --timeout 300 \
  --out-dir maxsat_output/match_case01
```

在 Windows PowerShell 中可於同一個專案目錄使用 `wsl --exec ./build/bmatch ...`；參數中的路徑使用 Linux 路徑或工作目錄下的相對路徑。

| 選項 | 意義 |
| --- | --- |
| `INPUT [MATCH_OUTPUT]` | 讀競賽 input 檔，可選擇指定 matching output 路徑 |
| `--input INPUT` | 明確指定競賽 input 檔 |
| `--output MATCH` | 指定 matching output 路徑；適用各 matching 模式 |
| `--match C1.v C2.v` | Verilog → AIG → 完整 matching flow |
| `--match-aig C1.aig C2.aig` | 直接對兩份 binary AIGER 搜尋；不需要 ABC |
| `--abc PATH` | ABC；預設環境變數 `ABC`，否則為 PATH 中的 `abc` |
| `--solver PATH` | MaxSAT；預設 `MAXSAT_SOLVER`，否則為 `.tools/open-wbo/open-wbo_release` |
| `--minisat PATH` | SAT；預設 `MINISAT`，否則為 `.tools/minisat` |
| `--timeout SECONDS` | 預設 300。從讀入 AIG 後開始，共用於 support、建模及所有輪的 MaxSAT/SAT；不包含 ABC 轉換時間 |
| `--max-iterations N` | 最多執行 N 次 mapping 查詢；預設 0，表示不限輪數 |
| `--out-dir DIR` | 預設 `maxsat_output`。每次求解建立獨立的 `match-XXXXXX` 子目錄 |
| `--keep-artifacts` | 保留公式、support、反例、各輪 solver logs 等完整除錯紀錄；預設關閉 |

Support 與公式建構在 C++ 內完成，時間預算會在階段之間檢查；各 solver process 使用當下剩餘時間，逾時會終止並回收。AIGER 必須含原始 PI/PO symbols，CLI 會拒絕缺少名稱的檔案，避免生成無法對照 Verilog 的 matching。

目前已安裝 Open-WBO 和專案內的 MiniSAT wrapper。重建 Open-WBO 請執行 `bash tools/install_maxsat.sh`；其他環境的 MiniSAT 可以用 `--minisat /path/to/minisat` 指定，或在 Ubuntu 自行安裝 `minisat` 套件。

## Flow 與兩個公式的分工

```mermaid
flowchart TD
    A[兩個 AIG] --> B0[計算 structural support 候選]
    B0 --> B[真值表或 SAT 求精確 functional support]
    B -->|未完成| J[回報 UNKNOWN]
    B -->|精確完成| C[建立 mapping 公式 F = H union S]
    C --> D[Open-WBO 求最佳 mapping]
    D --> E[固定 mapping 並建立 SAT miter Ψ]
    E --> F{MiniSAT 結果}
    F -->|SAT| G[重播反例並建立 learned clauses]
    G --> H[將 learned clauses 加入 H]
    H --> D
    F -->|UNSAT| I[輸出 matching.out 與分數]
    F -->|UNKNOWN| J[回報 UNKNOWN]
```

PDF 第 4～5 頁的 `H ∪ S` 只描述 mapping 選擇。先前完成的兩份 **AIG 電路 hard CNF 放在 Ψ**，依第 6 頁加入 input 關係與 output mismatch。兩個公式各自管理 SAT variable ids；不把它們的同號 id 視為同一個變數。

Open-WBO 使用原本的 OLL adapter。MiniSAT 使用新增的 C++ adapter，讀取 hard DIMACS CNF。每次查詢啟動新 solver process；主程式保留並累積 H 中的 learned clauses，solver 的內部 learned clauses 不跨 process 保留。

## Functional support：先 structural，再精確判定

`structural_support(aig)` 回傳每個 PO 能沿 fanin 路徑到達的 PI **port index** 集合，採用拓樸順序與 bitset 聯集：

- Constant node：空集合。
- PI `x_j`：`{j}`。
- AND node `z = a & b`：`support(a) ∪ support(b)`。
- 反相邊及反相 PO：與未反相時相同。

這一階段只限定候選集合。例如手動建構的 `x & ~x`，structural support 仍為 `{x}`。接著 `functional_support(aig, solver)` 逐一判定哪些 PI 真正影響 output。

中間 bitset 的時間與空間約為 `O((M+1) * ceil(n/64))`，M 為 AIG 最大 node id，n 為 PI 數；輸出時轉成排序且不重複的 PI index 列表。

對每個 output 的 fanin cone，使用以下兩種精確方法：

1. **Structural 候選不超過 12 個：打包真值表。**只枚舉該 cone 的候選 PI，用一個 `uint64_t` 同時計算 64 組 assignments，再比較每個 PI 翻轉前後的 output。每個 node 只保留目前批次的 64-bit 值，不為每個 gate 建立完整 truth table。
2. **超過 12 個：SAT cofactor 比較。**將 cone 壓成只含相關 PI/gates 的 AIG，建立兩份 hard CNF。測試 PI 在左、右副本分別固定為 0、1，其餘 PI 在兩邊相等，並要求兩個 output 不同。SAT 表示存在影響 output 的輸入組合，保留該 PI；UNSAT 才能移除。SAT witness 另經 CNF 檢查及 AIG simulation 重播。

判定式為：`exists x_without_i: f(x_i=0) XOR f(x_i=1) = 1`。因此 `x & ~x` 的 functional support 為空；`(x & y) | (x & ~y)` 的 functional support 為 `{x}`，會移除 y。直接 PI/反相 PI 與沒有任何 structural 候選的 cone 可直接判定。相同 AIG node 的重複／反相 PO 共用結果；fanins 以非遞迴方式走訪，支援很深的 cone。

得到的兩份 **functional support 才會送進 learned clause 建構**。此計算以原電路的獨立 PI 為準，不先套用某一輪 mapping 或 constants。Support API 使用 `OutputSupport` 存放結果，PI index 格式與原本 structural support 相同；既有 `structural_support` API 仍保留供候選分析與比較。

Support 與後面的 mapping/miter 共用 `--timeout`。如果 SAT 回報 UNKNOWN 或總時間已用完，就回報 matching UNKNOWN、`Functional support: incomplete`，不將部分結果或 structural 近似值送去 learning。預設每次 support SAT 查詢讀完結果立即清除暫存檔。需要重現公式時使用 `--keep-artifacts`。

C++ 呼叫者可使用 `FunctionalSupportOptions::truth_table_max_inputs` 調整門檻（預設 12，上限 20；設為 0 可讓含 PI 的非平凡 cone 全部使用 SAT）。`FunctionalSupportResult::support` 只有全部 outputs 精確完成時才有值，`complete()` 可用來檢查；另提供 structural/functional PI-PO pair 數、truth table cone 數與 SAT 查詢數。

## Mapping variables 與 H、S

以下保留 PDF 的符號。`x_j/f_j` 屬於 Circuit I，`y_i/g_i` 屬於 Circuit II。程式及 TSV 的 index 從 **0** 開始。

| 變數 | 意義 |
| --- | --- |
| `a[i][j]` / `b[i][j]` | `y_i = x_j` / `y_i = ~x_j` |
| `z[i]` / `o[i]` | `y_i = 0` / `y_i = 1`（PDF 的 Z/O） |
| `c[i][j]` / `d[i][j]` | `g_i = f_j` / `g_i = ~f_j` |
| `alpha[i]` | `g_i` 出現在 OUTGROUP |
| `beta[j]` | `f_j` 出現在 OUTGROUP |
| `s[i][j]`（PDF 的 `S_ij`） | `y_i` 的來源為 `x_j`，不區分相位 |
| `p[i]`（PDF 的 `P_i`） | `y_i` 與其來源的相位相反 |
| `v[i]`（PDF 的 `V_i`） | `y_i` 映射到某個 `x_j`，不含常數或未綁定 |
| `q[i][bit]` | `y_i` 所映射的 Circuit I PI index 的二進位編碼，LSB first |
| `t[i,k]` / `u[i,k]` | `y_i,y_k` 經由某個 `x_j` 結合同相 / 反相 |

`H^(0)` 對應第 4～5 頁：

```text
forall i: sum_j(a_ij + b_ij) + o_i + z_i <= 1
forall i: sum_j(c_ij + d_ij) <= 1
forall i: alpha_i -> OR_j(c_ij, d_ij)
forall j: beta_j  -> OR_i(c_ij, d_ij)

if |functional_support(f_j)| > |functional_support(g_i)|:
    NOT c_ij
    NOT d_ij

S_ij <-> (a_ij OR b_ij)
a_ij -> NOT P_i
b_ij -> P_i
S_ij -> (q_i = binary(j))
V_i  <-> OR_j(a_ij, b_ij)

t_ik <-> (q_i = q_k) AND (P_i = P_k) AND V_i AND V_k
u_ik <-> (q_i = q_k) AND (P_i != P_k) AND V_i AND V_k
```

新版移除舊的逐來源 `r/s` 變數。`S_ij` 的 OR 等價式展開為三條 CNF；相位使用 `(-a_ij OR -P_i)`、`(-b_ij OR P_i)`。`q_i=q_k` 以每個 bit 的 XNOR auxiliary 表示，`P_i=P_k` 另有一個 XNOR auxiliary，每個 XNOR 使用完整四條 CNF。`t/u` 再與比較結果及 `V_i,V_k` 做雙向 AND 編碼。以上 clauses 全部為 hard，並完整實作新版第 5～9 項。

`q` 使用從 0 開始的 Circuit I PI index，寬度 `w = ceil(log2(n1))`，`q[i][0]` 為最低位。例如 n1=3 時，x0/x1/x2 依序編碼為 00/01/10。選中 S 才限制 q；沒有額外強制未綁定或常數 PI 的 q/P 值，也不限制它們使用未分配的 code（例如 11）。V 的雙向 OR 保證有來源的 PI 必須選中某個 a/b，因此不會用到未分配來源。

n1=0 或 1 時使用 0 個 q bits，空編碼的 equality 定義為 true。n1=0 時所有 V=false，t/u 都必須為 false；n1=1 時只有兩個 PI 都映射到唯一的 x0，t/u 才能依相位成立。**常數或未綁定 PI 的 V=false**，即使 q/P 與另一個 PI 相同，也不會被誤判為同一個來源。

短 row 使用 pairwise AMO，超過六個 selectors 時使用等價的 sequential counter，降低 clauses 數量。

依照 PDF 使用 `<= 1`，**未綁定的 y_i 保持自由**；沒有強制輸入全配對，也沒有對 column 加入一對一限制。同一個 Circuit I input/output 可以對應多個 Circuit II ports。`t/u` 僅描述經由同一個 `x_j` 的結合，不額外輸出沒有 Circuit I port 的 INGROUP。

`S` 為 weight=1 的 soft unit clauses：每個 `(alpha_i)` 和 `(beta_j)`。因此 MaxSAT 最小化的 cost 是未計入 matching 的 output ports 數；在最佳解中：

```text
points = m1 + m2 - cost
score = 100 * points / (m1 + m2)
```

alpha/beta 依 PDF 使用單向 implication；在 optimal 解中，soft objective 會把已配對的 ports 全部計入。程式另由解碼後的 OUTGROUP 統計分數並核對。兩電路都沒有 PO 時，顯示 `0/0` points、score 0%。

來源判定部分的變數數量約為 `O(n1*n2 + n2*w + n2^2*(w+1))`，clauses 約為 `O(n1*n2*(w+1) + n2^2*(w+1))`。相較舊版的每對 PI 再逐一枚舉 n1 個來源，新版每對 PI 只比較 w 個來源 bits 與相位。實際效能仍取決於求解情況；目前未做 preprocess。

兩份 functional support 精確完成後，程式會在第一次 MaxSAT 查詢前，對每個 `|SUPPORT(f_j)| > |SUPPORT(g_i)|` 的 output pair 加入 hard unit clauses `(-c_ij)`、`(-d_ij)`，同時禁止同相與反相 matching。比較方向為 Circuit I 的 f 大於 Circuit II 的 g；大小相等或 f 較小時不套用此限制。使用 functional support，因此常數輸出的大小為 0。這些 clauses 位於 H^(0)，會包含在 `mapping_initial.wcnf` 與後續所有查詢中。

`add_support_size_constraints(mapping, supports)` 回傳被排除的 output pair 數，每個 pair 對應兩條 hard clauses。程式保留 c/d 的原始變數編號與對照表。終端機會顯示排除數量，`result.txt` 則以 `Output pairs pruned by support size` 欄位記錄。

`result.txt` 的 `Initial H variables` 與 `Initial H hard clauses` 是第一次 iteration 前、加入 support 大小限制後的快照。變數數量包含 mapping 的已配置變數與 auxiliary；clause 數只計 H 的 hard clauses，不含 soft clauses、miter 電路 CNF 或後續 learned clauses。若在 support 階段就停止而尚未生成 H，顯示 `N/A`。`Output pairs pruned by support size` 計算被排除的 (g_i,f_j) pair 數；`c/d variables forced false by support size` 則計算被固定為 false 的 c/d 變數總數，為前者的兩倍。

## Miter Ψ

依第 6 頁，將這一輪 MaxSAT 選出的 selectors 代入：

1. 複製兩個 AIG 的 hard clauses。
2. 選中 `a/b` 時加入 `y_i <-> signed(x_j)`；選中 `z/o` 時加入 `~y_i` / `y_i` 的 hard unit clause。未綁定 input 維持自由。
3. 選中 `c_ij` 時建立 `g_i XOR f_j`；選中 `d_ij` 時建立 `g_i XNOR f_j`，作為 mismatch。
4. 所有 **選中 output pairs 的 mismatch 做 OR，並要求為 1**。

圖中的 selector 箭頭按 enable 解讀。等價的未代入形式是 `OR(c_ij AND XOR, d_ij AND XNOR) = 1`。使用一般邏輯 implication 作為 mismatch，會讓未選中的 selector 也使 OR 為真，因此程式直接固定 selectors 並只建立所選 pairs 的 mismatch。

若未選任何 output pair，OR 為空、值為 false，要求為 1 會得到 UNSAT，代表零分 matching。Input 關係受到 H 的 AMO 約束，不會因一個 y 同時綁兩個來源而導致矛盾的假驗證。

SAT 時先檢查 MiniSAT model 滿足整份 CNF，再將 PI 值送入 C++ AIG simulator 重播，確認 PO 值與 mismatch。UNSAT 才能確認這一輪 mapping 的所有選中 output pairs 恆等。

## 從反例建立 learned clauses

依第 7 頁，對 **所有** `(g_i,f_j)`，不只目前選中的 pairs，建立：

```text
若反例中 g_i == f_j：  (~d_ij OR C_ij)
若反例中 g_i != f_j：  (~c_ij OR C_ij)
```

`C_ij` 是以下 literals 的 OR，使用該反例的 PI 值判斷；此處的 `support` 均指前面求出的 functional support：

| 範圍 | 反例條件 | 加入 C 的 literal |
| --- | --- | --- |
| `y_p in support(g_i), x_q in support(f_j)` | `y_p == x_q` | `b_pq` |
| 同上 | `y_p != x_q` | `a_pq` |
| `y_p,y_k in support(g_i), p<k` | `y_p == y_k` | `u_pk` |
| 同上 | `y_p != y_k` | `t_pk` |
| `y_p in support(g_i)` | `y_p == 0` | `o_p` |
| 同上 | `y_p == 1` | `z_p` |

這些 literals 代表與目前反例不相容的 input 關係。若它們全為 false，該 output pair 的反例仍能成立；必須禁止錯誤 output phase，或改選至少一個關係。當兩個 y 改綁到 `support(f_j)` 外的同一個 x 時，t/u 項仍能描述兩個 y 的相位限制。

每個 SAT 反例新增 `m1*m2` 條 hard clauses，S 維持相同。程式檢查新增 clauses 至少排除目前候選，避免沒有進展的循環。

## 輸出檔案與狀態

`result.txt` 的 `MaxSAT score decrease iterations (0-based)` 記錄 MaxSAT 得分比前一次有效結果低的 iteration；得分定義為 `m1+m2-cost`，不是要最小化的 cost。另有下降次數及每次 `舊得分 -> 新得分`、前一次結果的 iteration。首輪不比較，相等不記錄；沒有 model/cost 的 UNKNOWN/UNSAT 不當成零分。記錄在 miter 驗證之前，因此最終因 timeout 或 UNKNOWN 停止時，仍保留已觀察到的下降。沒有下降時顯示 `none`。此摘要預設就會寫入，不需要 `--keep-artifacts`。

每次生成的 `result.txt` 都會記錄 `Program version`、`Methods` 與 `Support size constraint`。目前版本標記為 `support-size-constraint-v1`，使用精確 functional support（structural 候選＋打包真值表／SAT cofactor）、S/P/V/q 二進位來源編碼、Partial MaxSAT mapping、SAT miter、反例 learning，並啟用 support 數量 constraint。即使該案例排除的 pair 數為 0，仍會顯示 constraint 為 enabled；這些欄位描述版本的啟用設定，是否完成各階段則由狀態與統計欄位判斷。版本與方法說明集中在 `src/matching.cpp` 開頭，後續修改演算法時需同步更新。

執行時會印出本次 `match-XXXXXX` 路徑。**預設只保留 `result.txt`，以及驗證成功後的 `matching.out`**；若明確指定 output，matching 寫在指定位置，本次目錄只留下摘要。UNKNOWN 時只留下摘要，不產生未驗證 matching，也不覆寫先前明確指定位置的檔案。

ABC 只在系統暫存目錄產生必要的 `.aig` 與 log，讀回 AIG 後清除；預設不產生 ASCII `.aag`。每次 SAT/MaxSAT 查詢只在暫存目錄寫入 solver 必須讀取的公式和結果，model 讀完就立即清除；正常返回、timeout、例外都會回收。每輪檔案不會累積，solver 求解仍使用記憶體中的公式及 learned clauses。

需要檢查中間結果時，加上 `--keep-artifacts`，例如：

```bash
./build/bmatch ProblemA_testcase/release/case01/input \
  --abc /home/justin/abc/abc --keep-artifacts \
  --out-dir maxsat_output/debug_case01
```

這個選項才會保留下表的完整紀錄，以及 Verilog 轉換時的 `out-dir/aig/`。之前已產生的歷史資料不會自動刪除。

| 檔案 | 內容 |
| --- | --- |
| `supports.tsv` | 每個 PO 的精確 functional support，含兩電路的 port index 與名稱；空集合也保留一列 |
| `circuits.cnf` | 兩個 AIG 的電路 hard CNF |
| `mapping_variables.tsv` | a/b/z/o/c/d/alpha/beta/S/P/V/q/t/u，以及 q_equal/P_equal 的 DIMACS id；AMO counter 的內部 auxiliary 不列出 |
| `mapping_initial.wcnf` | H^(0) ∪ S |
| `mapping_final.wcnf` | 停止時的 H^(i) ∪ S，包含所有已加入的 learned clauses |
| `iterations.tsv` | 每輪 MaxSAT status、cost、候選 points、miter status、learning 數量與時間 |
| `counterexamples.tsv` | SAT 反例的 PI 值及獨立重播的 PO 值 |
| `learned_clauses.tsv` | 每輪、每個 output pair 的 learned clause；`clause` 欄為 DIMACS literals，以 0 結尾 |
| `iteration-N/mapping/run-*/` | 當輪 `problem.wcnf` 和 Open-WBO log |
| `iteration-N/miter/sat-*/` | 當輪 `problem.cnf`、MiniSAT log 和 model |
| `support/circuit-C/output-O/input-I/sat-*/` | functional support 的 SAT cofactor 公式、log 與 model；使用真值表的 cone 沒有 SAT 檔案 |
| `result.txt` | 狀態、原因、輪數、分數與耗時；另含 functional support 完成狀態、候選／保留 PI-PO pair 數、真值表／SAT 次數及 support 耗時 |
| `matching.out` | 僅在 miter UNSAT 後產生；含 INGROUP / OUTGROUP / CONSTGROUP |

`CONSTGROUP` 遵循競賽規定：`+ name` 為常數 **0**，`- name` 為常數 **1**。每個群組只放一個 Circuit I port，並收集其所有 Circuit II ports；沒有綁定的 inputs 不列入。

新版 `mapping_variables.tsv` 的欄位是 `variable, kind, i, i_prime, j, bit`（以 tab 分隔）。`q` 與 `q_equal` 的 bit index 位於 `bit` 欄；`q_equal` 表示該 PI pair 的單一來源 bit 是否相等，`P_equal` 表示相位是否相等。它們是 Tseitin auxiliary；沒有舊的 r/s pair 變數。

`MATCH_FOUND` 且 `Optimal: yes` 表示最佳 MaxSAT 候選通過 UNSAT miter；由於 learned clauses 保留正確解，該分數為本 formulation 的全域最佳值。若 solver 僅提供 feasible 候選，通過 UNSAT miter 可回傳正確 matching，但標記 `Optimal: no`。逾時、輪數上限、SAT/MaxSAT UNKNOWN 都不會把未驗證候選當成 matching。

Exit code：`0` 為完成（MATCH_FOUND / mapping UNSAT），`2` 為 UNKNOWN，`1` 為輸入、工具或資料格式錯誤。零分最佳 matching 仍回報 MATCH_FOUND；初始 formulation 允許全不配對，所以通常不會發生 mapping hard UNSAT。

## 驗證與程式位置

```bash
make test-matching
make test-functional-support
make test ABC=/home/justin/abc/abc
```

新增測試包含 structural/functional support 差異、相消／reconvergence、稀疏 PI index、很深的 cone、重複／反相 PO，以及 7/12/13 個候選 PI 的方法切換。60 份隨機 AIG 與獨立逐 PI 翻轉窮舉比較，並交叉檢查 SAT 與真值表。Learning 測試使用三組電路各窮舉 1,225 組 mapping，其中包含功能上無關的 PI 和結構上有 PI 的常數輸出。另涵蓋 S/P/V/q、t/u、405 組來源 pair、sequential AMO、miter、求解流程、UNKNOWN gating、檔案清除和 solver 協定檢查。

另以 case01 執行完整流程，得到 `8/8`，再使用既有 verifier 獨立檢查，確認 100%。驗證自己的輸出時，把下例中的 `match-XXXXXX` 換成本次實際目錄：

```bash
python3 verify_matching.py \
  ProblemA_testcase/release/case01/circuit_1.v \
  ProblemA_testcase/release/case01/circuit_2.v \
  maxsat_output/match_case01/match-XXXXXX/matching.out \
  --minisat .tools/minisat
```

早期 case04 的 60 秒測試得到 UNKNOWN，當時保留了公式與反例。現在要保留同樣的紀錄需加上 `--keep-artifacts`。尚未用本 flow 跑完所有大型 benchmarks。

- `include/aig_support.hpp`、`src/aig_support.cpp`：structural support。
- `src/functional_support.cpp`：小 cone 打包真值表、大 cone SAT cofactor、結果重用及時間預算。
- `include/matching.hpp`：mapping 變數、candidate、counterexample 與 flow API。
- `src/matching_formula.cpp`：H/S、解碼、miter、learned clauses。
- `src/matching.cpp`：迴圈、反例重播、紀錄、matching 格式與計分。
- `include/sat.hpp`、`src/sat_solver.cpp`：MiniSAT process adapter。
- `src/main.cpp`：`--match` / `--match-aig` CLI。
- `include/contest_input.hpp`、`src/contest_input.cpp`：競賽 input 檔與 circuit 路徑解析。
- `include/temporary_directory.hpp`：每次 solver 查詢的暫存目錄生命週期。
- `tests/test_matching.cpp`：新流程的 C++ 驗證。
- `tests/test_functional_support.cpp`：functional support 的獨立真值表／SAT／UNKNOWN 驗證。

各建模步驟附中文註解，並標出與 PDF 的對應關係。
