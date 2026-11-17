# C++：將兩個 Circuit 轉成 AIG

`circuit_to_aig` 接收兩個 scalar gate-level Verilog 檔案，分別呼叫 ABC 轉成 And-Inverter Graph，並將 graph 讀回 C++。兩份電路各自儲存，保留原始 primary input/output 名稱，供後續 Boolean matching 使用。

## 編譯

在 **WSL / Linux** 使用支援 C++17 的 GCC 或 Clang 與 GNU Make。程式以子程序呼叫 ABC 執行檔，無需連結 `libabc`，也沒有使用 Python。

```bash
cd /mnt/c/justin/LSV_project
make
```

產物為 `build/circuit_to_aig`。目前工作機器的 ABC 位於 `/home/justin/abc/abc`。程式使用 POSIX `fork/exec/waitpid`，應在 WSL / Linux 編譯執行。

不使用 Make 也可以直接編譯：

```bash
mkdir -p build
g++ -std=c++17 -O2 -Wall -Wextra -Wpedantic -Iinclude \
  src/circuit_to_aig.cpp src/aig.cpp src/abc_converter.cpp \
  -o build/circuit_to_aig
```

## 執行

```bash
./build/circuit_to_aig \
  ProblemA_testcase/release/case04/circuit_1.v \
  ProblemA_testcase/release/case04/circuit_2.v \
  --abc /home/justin/abc/abc \
  --out-dir aig_output/case04
```

介面：

```text
circuit_to_aig CIRCUIT_1.v CIRCUIT_2.v [--abc PATH] [--out-dir DIR]
```

| 參數 | 說明 |
| --- | --- |
| `CIRCUIT_1.v` | Circuit I 的 Verilog 檔案 |
| `CIRCUIT_2.v` | Circuit II 的 Verilog 檔案 |
| `--abc PATH` | ABC 執行檔；可用絕對路徑、相對路徑或 PATH 中的名稱 |
| `--out-dir DIR` | 輸出目錄，預設 `aig_output`，不存在時自動建立 |
| `--help` | 列出命令格式 |

省略 `--abc` 時，先讀環境變數 `ABC`，沒有設定則尋找 PATH 中的 `abc`：

```bash
export ABC=/home/justin/abc/abc
./build/circuit_to_aig circuit_1.v circuit_2.v
```

檔案路徑皆相對於當前工作目錄，含空白的路徑請用引號包住。相同輸出目錄再次執行會覆寫產物。成功的 exit code 是 `0`；檔案、ABC 執行或 AIGER 格式錯誤回傳 `1` 並輸出錯誤訊息。

若從 Windows PowerShell 使用，先編譯：

```powershell
cd C:\justin\LSV_project
wsl --exec make
wsl --exec ./build/circuit_to_aig `
  ProblemA_testcase/release/case04/circuit_1.v `
  ProblemA_testcase/release/case04/circuit_2.v `
  --abc /home/justin/abc/abc --out-dir aig_output/case04
```

這裡執行的是 WSL 內的 Linux C++ 程式，所以傳入的檔案路徑使用 Linux 語法。

## 輸出

```text
aig_output/case04/
  circuit_1.aig
  circuit_1.aag
  circuit_1.abc.log
  circuit_2.aig
  circuit_2.aag
  circuit_2.abc.log
```

- `.aig`：ABC 產生的標準 **binary AIGER**，供程式讀取。
- `.aag`：相同 graph 的標準 **ASCII AIGER**，可直接用文字編輯器查看。
- `.abc.log`：該次 ABC 的 stdout/stderr；ABC 失敗時也保留，方便檢查。

case04 的實測摘要：

```text
Circuit 1: PI=12 PO=4 AND=69 variables=81
Circuit 2: PI=12 PO=4 AND=70 variables=82
```

AND 數目可能大於原始 Verilog gate 數，因為 XOR、XNOR 等 gate 會分解成數個 AND；NOT 以反相邊表示，不需額外 node。

`.aag` 的 header 格式為 `aag M I L O A`，依序代表最大 variable id、PI 數、latch 數、PO 數、AND 數。本工具只處理組合電路，`L` 必須為 `0`。接下來依序為 PI literals、PO literals、AND definitions，最後是 `iN` / `oN` port 名稱及 comment。

## 轉換流程與程式檔案

1. `src/circuit_to_aig.cpp`：解析兩個 circuit 路徑及選項，呼叫轉換函式，印出 PI/PO/AND 數。
2. `src/abc_converter.cpp`：將兩份來源複製到獨立暫存目錄，以固定檔名產生 ABC script，逐份執行以下指令。
3. `src/aig.cpp`：讀取並檢查 binary AIGER，建立 C++ graph，再寫出 ASCII AIGER。
4. 兩份轉換與檔案檢查都成功後，才開始發布 `.aig` / `.aag`。若第二份轉換失敗，原有 AIG 產物不會因第一份已轉換而被改寫。檔案發布不是跨多檔案的原子交易；磁碟寫入錯誤仍會回報失敗。

ABC script 的核心：

```text
read_verilog circuit_1.v
strash
write_aiger -s circuit_1.aig
```

`strash` 將邏輯拆成 2-input AND 與 complemented edges，並使用 structural hashing 合併相同結構。`write_aiger -s` 保留 PI/PO symbol names。此步驟沒有啟用額外的 `rewrite`、`refactor` 等最佳化，也不改動兩個電路之間的 matching 關係。

原始 Verilog 的內部 wire/gate 名稱不屬於保留的介面；後續 matching 應使用 PI/PO 名稱。即使 PI 沒有影響任何輸出，仍保留該 PI；多個輸出也可能指向同一個 literal，但保有各自的 PO 名稱。

呼叫 ABC 使用 `exec` argument list，不透過 shell。使用者檔名不會直接插進 ABC script；因此包含空白、分號或引號的來源路徑仍能使用。ABC 的初始化檔以 `-s` 關閉，避免本機 `abc.rc` 改變行為。除了 process exit code，也檢查實際產物與 AIGER 結構，因為 ABC 的部分 command 錯誤仍可能回傳 exit code `0`。

輸入以題目使用的單一 `top`、scalar primitive gate-level Verilog 為目標，支援由 ABC 處理的 `and/or/nand/nor/not/xor/xnor/buf` 和常數。未提供 cell library 或 RTL synthesis 前端；不以此工具處理一般 sequential RTL、module hierarchy 或相對路徑的 Verilog includes。

## 後續在 C++ 使用 AIG

`include/aig.hpp` 提供：

```cpp
struct AndGate {
    Literal output;
    Literal first;
    Literal second;
};

struct Aig {
    std::uint32_t max_variable;
    std::vector<Literal> inputs;
    std::vector<Literal> outputs;
    std::vector<AndGate> gates;
    std::vector<std::string> input_names;
    std::vector<std::string> output_names;
    // read_binary(), write_ascii(), evaluate()
};
```

Literal 的編碼：

```cpp
variable_id = literal >> 1;
is_inverted = literal & 1;
negated_literal = literal ^ 1;
// literal 0 = constant false; literal 1 = constant true
```

`inputs[i]` 對應 `input_names[i]`，`outputs[i]` 對應 `output_names[i]`。`gates` 已按拓樸順序排列，可直接依順序模擬。兩個電路的 id 空間各自獨立；不能以相同 id 判斷匹配。也不要假設 ABC 的 PI/PO 順序就是原始 port 宣告順序，應以 symbol names 對應。

讀取及模擬範例：

```cpp
#include "aig.hpp"
#include <iostream>

int main() {
    auto circuit = lsv::Aig::read_binary("aig_output/case04/circuit_1.aig");
    std::vector<bool> values(circuit.inputs.size(), false);
    auto outputs = circuit.evaluate(values);
    for (std::size_t i = 0; i < outputs.size(); ++i) {
        std::cout << circuit.output_names[i] << " = " << outputs[i] << '\n';
    }
}
```

將範例存成 `example.cpp` 後，使用 `g++ -std=c++17 -Iinclude example.cpp src/aig.cpp -o example` 即可編譯。`read_binary` 只讀取 binary `.aig`；`.aag` 在本階段提供人工檢查用途。此 reader 會拒絕 sequential latches、非零 property sections、非法 literal/delta、截斷資料或錯誤 symbol index。

## 測試

所有新增測試也使用 C++：

```bash
make test ABC=/home/justin/abc/abc
```

測試涵蓋：

- 所有八種 primitive 的輸出 truth table，以所有輸入組合交叉檢查 AIG simulation。
- 常數 0/1、反相、buffer、未使用 PI、多個 PO 共用 literal、原始 PI/PO 名稱。
- 含空白及特殊字元的路徑、缺少 ABC、缺少來源、第二份電路失敗時不發布第一份 graph。
- 不合法或截斷的 binary AIGER、latches/properties、symbol table 檢查。
- 掃描 `ProblemA_testcase/` 與 `ProblemA_hidden/` 的電路對，逐份轉換後，以 **ABC CEC（依 port 名稱對應）**檢查 Verilog 與 `.aig` 功能等價。

此專案目前 20 對、40 份 circuit 均已通過轉換與 CEC 驗證。CLI 本身執行轉換與結構檢查；額外的 CEC 功能等價檢查在測試流程中執行。

格式依據：[AIGER 官方格式說明](https://fmv.jku.at/aiger/FORMAT)。
