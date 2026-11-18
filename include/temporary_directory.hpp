#pragma once

#include <cstdlib>
#include <filesystem>
#include <stdexcept>
#include <vector>

namespace lsv {

// 僅擁有 mkdtemp 新建的唯一目錄；正常返回、timeout、exception 都會清理。
// 不接受使用者提供的刪除目標，避免誤刪既有資料。
class TemporaryDirectory {
public:
    TemporaryDirectory() {
        const auto pattern = (std::filesystem::temp_directory_path() / "lsv-match-query-XXXXXX").string();
        std::vector<char> buffer(pattern.begin(), pattern.end());
        buffer.push_back('\0');
        const auto created = ::mkdtemp(buffer.data());
        if (!created) throw std::runtime_error("Cannot create temporary solver directory");
        path_ = created;
    }
    ~TemporaryDirectory() {
        std::error_code ignored;
        std::filesystem::remove_all(path_, ignored);
    }
    TemporaryDirectory(const TemporaryDirectory&) = delete;
    TemporaryDirectory& operator=(const TemporaryDirectory&) = delete;
    const std::filesystem::path& path() const { return path_; }
private:
    std::filesystem::path path_;
};

}  // namespace lsv
