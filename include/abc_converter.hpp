#pragma once

#include "aig.hpp"

#include <array>
#include <filesystem>
#include <string>

namespace lsv {

struct ConversionResult {
    std::filesystem::path binary_path;
    std::filesystem::path ascii_path;
    Aig aig;
};

// 呼叫外部 ABC，無需連結 libabc。兩個電路各自轉換，不合併 variable 空間。
// 兩份轉換及 AIGER 檢查都成功後才發布輸出。既有產物會被覆寫。
std::array<ConversionResult, 2> convert_circuits(
    const std::filesystem::path& circuit_1,
    const std::filesystem::path& circuit_2,
    const std::filesystem::path& output_directory,
    const std::string& abc_executable,
    bool keep_artifacts = true); // false 時只回傳記憶體中的 AIG，path 欄位為空。

}  // namespace lsv
