#include "test.h"

#include <windows.h>

#include <string>
#include <vector>

// VERSIONINFO が CMakeLists.txt の project(VERSION) と一致することを確かめる。
TEST(ExecutableVersionMatchesProject)
{
    DWORD ignored = 0;
    std::vector<char> data(GetFileVersionInfoSizeW(IV_APP_PATH, &ignored));
    CHECK(!data.empty() && GetFileVersionInfoW(IV_APP_PATH, 0, static_cast<DWORD>(data.size()), data.data()));
    if (data.empty()) return;
    VS_FIXEDFILEINFO* fixed = nullptr;
    UINT length = 0;
    CHECK(VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&fixed), &length));
    if (!fixed) return;
    const std::string version = std::to_string(HIWORD(fixed->dwFileVersionMS)) + "." + std::to_string(LOWORD(fixed->dwFileVersionMS)) +
                                "." + std::to_string(HIWORD(fixed->dwFileVersionLS));
    CHECK_EQ(version, IV_PROJECT_VERSION);
}

// アイコンが、小さい表示から大きい表示まで用意されていることを確かめる。
TEST(ExecutableHasIconOfAllSizes)
{
    const HMODULE module = LoadLibraryExW(IV_APP_PATH, nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    CHECK(module != nullptr);
    if (!module) return;
    const HRSRC found = FindResourceW(module, MAKEINTRESOURCEW(1), RT_GROUP_ICON);
    CHECK(found != nullptr);
    if (found) {
        const auto* group = static_cast<const BYTE*>(LockResource(LoadResource(module, found)));
        std::vector<int> sizes;
        for (int i = 0; i < group[4]; ++i) sizes.push_back(group[6 + i * 14] ? group[6 + i * 14] : 256); // 14 バイトごとに、幅から始まる
        CHECK(sizes == (std::vector<int>{16, 20, 24, 32, 40, 48, 64, 256}));
    }
    FreeLibrary(module);
}
