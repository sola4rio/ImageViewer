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
