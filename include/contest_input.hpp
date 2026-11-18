#pragma once

#include <array>
#include <filesystem>

namespace lsv {

// 依競賽 input 格式讀兩份 circuit 路徑；bus 區段只讀過、不參與建模。
// 相對 circuit 路徑以 input 檔所在目錄解析，與執行時 cwd 無關。
std::array<std::filesystem::path, 2> read_contest_input(const std::filesystem::path& input);

}  // namespace lsv
