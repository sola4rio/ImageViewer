#include "core/image_format.h"

#include <algorithm>
#include <string>

namespace iv {

namespace {

// 小文字にそろえた拡張子。なければ空
std::string Extension(std::string_view fileName)
{
    const size_t dot = fileName.rfind('.');
    if (dot == std::string_view::npos) return {};
    std::string extension(fileName.substr(dot + 1));
    for (char& c : extension)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return extension;
}

} // namespace

bool IsPdf(std::string_view fileName) { return Extension(fileName) == "pdf"; }

bool IsSupportedImage(std::string_view fileName)
{
    const std::string extension = Extension(fileName);
    static constexpr std::string_view kSupported[] = {"jpg", "jpeg", "jpe", "jfif", "png", "bmp", "dib", "gif", "tif", "tiff"};
    return std::ranges::find(kSupported, extension) != std::end(kSupported);
}

} // namespace iv
