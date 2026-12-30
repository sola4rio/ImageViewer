#pragma once

#include <windows.h>

#include <filesystem>
#include <fstream>
#include <span>
#include <string>

namespace iv::test {

// テストごとの一時フォルダー。終了時に中身ごと消す。
class TempFolder {
public:
    TempFolder()
    {
        static int serial = 0;
        path_ = std::filesystem::temp_directory_path() /
                (L"ImageViewerTest-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(++serial));
        std::filesystem::create_directories(path_);
    }
    ~TempFolder()
    {
        std::error_code ignored;
        std::filesystem::remove_all(L"\\\\?\\" + path_.wstring(), ignored);
    }
    TempFolder(const TempFolder&) = delete;
    TempFolder& operator=(const TempFolder&) = delete;

    const std::filesystem::path& Path() const { return path_; }

    std::wstring Write(const std::wstring& name, std::span<const uint8_t> data = {}) const
    {
        const auto file = path_ / name;
        std::ofstream(file, std::ios::binary)
            .write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
        return file.wstring();
    }

private:
    std::filesystem::path path_;
};

// なくなっていれば true。削除の完了を待っている間は、確かめられずに失敗するので、まだあるものとして扱う
inline bool Gone(const std::filesystem::path& path)
{
    std::error_code error;
    return !std::filesystem::exists(path, error) && !error;
}

} // namespace iv::test
