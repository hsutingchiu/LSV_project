# LSV Project：Boolean Matching

主要 C++ 程式已依新版 `reference/Copy of match (2).pdf` 實作 **functional support → Partial MaxSAT mapping → SAT miter → 反例 learning**，略過 preprocess。Support 先求 structural 候選，再用打包真值表／SAT 精確移除無功能相依的 PI。Circuit II 的 PI 綁定關係使用 `S/P/V` 和二進位來源編碼 `q` 判定。完整 formulation、執行指令與輸出請看 [Matching flow 說明](docs/MATCHING_README.md)。電路編碼請看 [AIG→CNF](docs/AIG_CNF_README.md)，通用 solver API 請看 [MaxSAT 介面](docs/MAXSAT_README.md)。

```bash
make
./build/bmatch ProblemA_testcase/release/case01/input \
  --abc /home/justin/abc/abc --out-dir maxsat_output/match_case01
```

直接讀競賽的 `input` 檔，兩份電路的相對路徑以該檔所在目錄為準，bus 資訊目前只讀過、不參與建模。也可以使用競賽的兩參數形式 `./build/bmatch <input> <output>` 指定 matching 輸出位置。

初始 mapping 公式會比較每組 Circuit I output f 與 Circuit II output g 的 functional support 大小；若 `|SUPPORT(f)| > |SUPPORT(g)|`，就以 hard clauses 將對應 c/d 都固定為 false。

預設每次只留下 `result.txt` 與驗證成功的 `matching.out`；ABC、SAT、MaxSAT 的暫存檔用完立即清除。需要公式、反例、support 和各輪 solver logs 時，加上 `--keep-artifacts`。先前執行留下的歷史資料仍保留。

新增的 C++ 實作從 **Verilog → AIG** 開始。請先看 [C++ AIG 轉換工具說明](docs/AIG_README.md)，其中有編譯、執行指令及 AIG 資料結構介紹。

```bash
make
./build/circuit_to_aig \
  ProblemA_testcase/release/case04/circuit_1.v \
  ProblemA_testcase/release/case04/circuit_2.v \
  --abc /home/justin/abc/abc --out-dir aig_output/case04
```

以上指令在 WSL / Linux 中執行，產生兩份標準 `.aig` 與文字 `.aag`，保留 primary input/output 名稱。後續演算法可直接使用 `include/aig.hpp` 的 C++ graph 結構。

以下保留先前 Python matching 驗證器的說明。

## ICCAD 2023 Problem A：Matching 驗證與計分

`verify_matching.py` 讀取 **Circuit I Verilog、Circuit II Verilog、matching output** 三個檔案，以 MiniSAT 檢查輸出是否在給定 input mapping 下恆等，並依競賽規則計分。Python 僅使用標準函式庫，建議 Python 3.10 以上。

## 快速執行

### WSL / Linux（建議）

在 WSL 終端機進入專案，再執行：

```bash
cd /mnt/c/justin/LSV_project
python3 verify_matching.py \
  ProblemA_testcase_release_20230614/release/case01/circuit_1.v \
  ProblemA_testcase_release_20230614/release/case01/circuit_2.v \
  examples/case01.match \
  --minisat ./.tools/minisat
```

本次檢查環境中，WSL 沒有獨立的 `minisat` 指令，ABC 的 `minisat` command 也已停用，因此已將 Ubuntu MiniSAT 套件解壓至專案 `.tools/`，並提供 `.tools/minisat` wrapper 載入套件內的 shared library；沒有安裝或修改系統套件。上面的 command 可直接使用這份本機工具。

如果你的 MiniSAT 已在 PATH，省略 `--minisat` 即可；若在其他地方，改為 `--minisat /你的路徑/minisat`。在另一台 Ubuntu / WSL 重建環境時，可自行安裝：

```bash
sudo apt-get update
sudo apt-get install minisat
```

這時不需要 `.tools/`。程式不需要 Yosys、ABC 或 Python SAT 套件。

### Windows PowerShell，呼叫 WSL MiniSAT

```powershell
cd C:\justin\LSV_project
python -X utf8 .\verify_matching.py `
  .\ProblemA_testcase_release_20230614\release\case01\circuit_1.v `
  .\ProblemA_testcase_release_20230614\release\case01\circuit_2.v `
  .\examples\case01.match `
  --wsl --minisat /mnt/c/justin/LSV_project/.tools/minisat
```

如果 WSL 的 PATH 已有 MiniSAT，使用 `--wsl`，省略 `--minisat`。多個發行版可加 `--wsl-distro Ubuntu`。`--minisat` 在此模式要填 **Linux 路徑**；三個輸入檔與 `--json` 則使用 **Windows 路徑**。Windows 模式會用 WSL 的 GNU `timeout` 控制真正的 Linux solver process。

### 驗證自己的 case04 output

把第三個位置參數換成你的 matching 檔案即可，不需要競賽 `input` 檔：

```bash
python3 verify_matching.py \
  ProblemA_testcase_release_20230614/release/case04/circuit_1.v \
  ProblemA_testcase_release_20230614/release/case04/circuit_2.v \
  output \
  --minisat ./.tools/minisat \
  --json report.json
```

三個位置參數的順序固定為 `circuit_1.v circuit_2.v matching_output`。相對路徑皆以執行 command 時的工作目錄為準；含空白的路徑請加引號。

## Matching output 格式

每個 matching 關係是一個獨立的 `INGROUP ... END` 或 `OUTGROUP ... END`；一個 Circuit I port 可對應多個 Circuit II ports。

```text
INGROUP
1 + a
2 + x
2 - y
END
OUTGROUP
1 + f
2 - g
2 + h
END
CONSTGROUP
+ k0
- k1
END
```

此例代表：

- 輸入：`x = a`，`y = !a`。
- 輸出宣稱：`f = !g = h`。
- 常數：Circuit II 的 `k0 = 0`、`k1 = 1`。**CONSTGROUP 的 `+` 是 0、`-` 是 1。**

一般群組中，`+` 表示原值，`-` 表示取反；所有 signed values 應相等。例如 `1 - a` 搭配 `2 - x` 仍表示 `a = x`。Circuit I 的符號也會參與計算。

支援空白行、`1+x` 這種緊密寫法，以及以 `#` / `//` 開頭的整行註解。群組關鍵字區分大小寫。沒有出現的 ports 可以保持 unmatched；未綁定的輸入保持彼此獨立的自由變數，驗證必須對它們的所有取值成立。

## 合法性與計分

依 2023 競賽論文第 III-C、IV 節及官方 Q&A：

1. 每個 `(電路編號, port 名稱)` 最多出現一次，包含同一組內重複，以及 INGROUP 與 CONSTGROUP 之間的重複。
2. 每個 INGROUP / OUTGROUP 恰好有一個 Circuit I port。
3. INGROUP 僅能使用 primary inputs；OUTGROUP 僅能使用 primary outputs。CONSTGROUP 只能綁 Circuit II primary inputs。
4. 群組格式錯誤、不存在的 port、port 方向錯誤、重複使用 port 等違規，**整個 case 0 分**。
5. 結構合法後，逐個 OUTGROUP 驗證。該組的所有 signed outputs 都等價，才得到該組 port 數的分數，**包含 Circuit I 的一個 port**。有任一成員不等價，該組 0 分，其他正確群組仍可得分。
6. INGROUP / CONSTGROUP 本身不加分，只建立驗證輸出時採用的輸入關係。

```text
max_points = Circuit I 的 primary output 數 + Circuit II 的 primary output 數
points = 所有等價 OUTGROUP 的 port 數總和
score_percent = points / max_points * 100
```

不同 case 的百分比分數相加，才是競賽 `final_score`。本工具一次計算一個 case。比賽的 3600 秒是 **matching 搜尋程式**的時間限制；不屬於此離線驗證器的計分因素，也無法從三個輸入檔推知搜尋時間。

Bus 資訊是搜尋提示，不是合法性限制。Q&A A9、A10、A16、A22、A24 明確允許跨 bus、位元重排及 partial mapping，因此驗證器無需讀競賽的 `input` 檔。

**規格邊界：**書面規則只要求每組恰好一個 Circuit I port，沒有明定至少一個 Circuit II port。因此本工具依字面接受只有一個 Circuit I port 的群組：單點 OUTGROUP 視為平凡等價，給 1 分，並顯示說明。官方 evaluator 未提供，無法保證官方對這個邊界情況的實作；一般 matching 請每組至少提供一個 Circuit II port。空 matching 合法但得到 0 分，`VALID` 不代表已完整匹配或達到滿分。

## 輸出與選項

正確的 `examples/case01.match` 預期得到：

```text
Matching: VALID
  OUTGROUP 1 (line 21): EQUIVALENT; 2/2 points
  OUTGROUP 2 (line 25): EQUIVALENT; 2/2 points
  OUTGROUP 3 (line 29): EQUIVALENT; 2/2 points
  OUTGROUP 4 (line 33): EQUIVALENT; 2/2 points
Points: 8 / 8
Score: 100.000000%
```

`examples/case01_wrong.match` 故意把 `u1` 的 phase 寫錯，預期 `INCORRECT`、`6 / 8`、`75%`，並列出讓該群組輸出不同的輸入反例。SAT 反例會再經 gate-level 模擬重播確認。

| 選項 | 用途 |
| --- | --- |
| `--minisat PATH` | 指定 MiniSAT 執行檔，預設 `minisat` |
| `--wsl` | Windows Python 透過 WSL 呼叫 MiniSAT |
| `--wsl-distro NAME` | 指定 WSL 發行版，同時啟用 `--wsl` |
| `--timeout SECONDS` | 每個 OUTGROUP 的 solver 時限，預設 300 秒 |
| `--json report.json` | 儲存詳細 JSON，包括每組結果與完整反例 |
| `--keep-cnf` | 保留 `.verification-*/` 中的 DIMACS CNF 與 MiniSAT 結果 |
| `--help` | 查看命令列說明 |

| 結果 | 意義 | Exit code |
| --- | --- | --- |
| `VALID` | 結構合法，所有提交的輸出群組等價 | 0 |
| `INVALID` | matching 格式或結構違規，整個 case 0 分 | 1 |
| `INCORRECT` | 至少一個輸出群組不等價，仍計算正確群組的分數 | 1 |
| `UNKNOWN` | 至少一組逾時；最終分數未知，另列 `proven_points` 下界 | 2 |
| `ERROR` | 電路無法解析、檔案/solver 錯誤等，無法完成評分 | 2 |

逾時與 solver 執行失敗不會被冒充為「不等價」或 0 分。JSON 的 `score_percent` 在 `UNKNOWN` / `ERROR` 時為 `null`。

## 程式如何驗證

`verify_matching.py` 中已附中文註解，各步驟如下：

1. `read_circuit`：解析唯一的 `top` module，檢查宣告、driver、未驅動訊號及組合迴圈，再將 gates 拓樸排序。支援競賽所有 scalar primitive：`and/or/nand/nor/not/xor/xnor/buf`，以及 `1'b0`、`1'b1`、一般與 escaped identifiers。亦支援多輸入邏輯 gate、無名 instance 與同一 statement 的多個 instance。
2. `read_matching` / `check_constraints`：解析群組、保留行號、檢查 port 方向與唯一性。不同電路同名 port 是不同的 port。
3. `CNF` / `encode`：以 Tseitin clauses 完整表示 gate 邏輯；加入 INGROUP 的相等/反相關係及 CONSTGROUP 的 unit clauses。
4. `evaluate`：每組 OUTGROUP 的 Circuit I signed output 分別與 Circuit II signed outputs 做 XOR，再要求至少一個 XOR 為 1。MiniSAT 回傳 **UNSAT** 代表不存在差異輸入，所以整組等價；**SAT** 代表有反例。
5. `counterexample` / `simulate`：檢查 SAT model 滿足 CNF，並用 primary inputs 獨立模擬兩個電路，確認反例真的造成 signed outputs 不同。
6. `print_report` / `main`：計分、印出結果、寫 JSON、清除暫存檔。

不同 OUTGROUP 的待驗證相等關係不會被加入假設；只有輸入 mapping 是假設。兩個電路的內部 gate 邏輯始終以完整 CNF 表示。每組重新呼叫一個單執行緒 MiniSAT；大型電路或很多輸出群組時可能需要調整 `--timeout`，並會重複寫入完整 CNF。

此解析器針對題目列出的 **scalar primitive gate-level Verilog**，不支援一般 RTL 的 `always`、`assign`、vector declarations、階層模組、cell library、延遲或 X/Z。遇到超出範圍的語法直接回報 `ERROR`，避免略過邏輯造成誤判。

## 測試

WSL 使用本機 MiniSAT 執行全部測試：

```bash
cd /mnt/c/justin/LSV_project
MINISAT="$PWD/.tools/minisat" python3 -m unittest discover -s tests -v
```

如果 `minisat` 已在 PATH：

```bash
python3 -m unittest discover -s tests -v
```

未找到 MiniSAT 時會明確跳過 SAT 整合測試，仍執行 parser、格式、計分結構與所有 gate CNF truth table 的窮舉檢查。整合測試包含公開 case01 正確/錯誤 matching、常數、雙方反相、一對多、整組給分、自由輸入、JSON 與含空白檔名，以及隨機小電路和全輸入窮舉結果的交叉比對。

## 規格來源

- 已完整閱讀可正常解析的 [2023 競賽論文](reference/Invited_Paper_2023_ICCAD_CAD_Contest_Problem_A_Multi-Bit_Large-Scale_Boolean_Matching.pdf)，格式與計分採第 III、IV 節。
- [iccad10-bm.pdf](reference/iccad10-bm.pdf) 是 2010 年的 *Boolean Matching of Function Vectors with Strengthened Learning*，屬於 SAT miter 與 matching 搜尋的背景資料，沒有 2023 競賽計分規則。
- [競賽官方頁面](https://www.iccad-contest.org/2023/Problems.html)、[官方 Problem A 規格](https://drive.google.com/file/d/1yZzt02oQxjGlzJX8iKOMF0b0Q_UE19T-/view)、[官方 Q&A 2023-08-09](https://drive.google.com/file/d/1LUCr8bYrV8Lg4qszQIrjWjGosQG14tP0/view)。下載副本在 [docs/contest_spec.pdf](docs/contest_spec.pdf)、[docs/contest_qa.pdf](docs/contest_qa.pdf)。

根目錄原本同名的 2023 PDF 壓縮 stream 損壞，未修改原檔；後續使用 `reference/` 的正常版本。這是依書面規則實作的離線 checker，沒有官方 evaluator 的程式碼可供逐項比對。
