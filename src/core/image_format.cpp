#include "core/image_format.h"

#include <algorithm>
#include <string>

namespace iv {

bool IsSupportedImage(std::string_view fileName)
{
    const size_t dot = fileName.rfind('.');
    if (dot == std::string_view::npos) return false;
    std::string extension(fileName.substr(dot + 1));
    for (char& c : extension)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    static constexpr std::string_view kSupported[] = {"jpg", "jpeg", "jpe", "jfif", "png", "bmp", "dib", "gif", "tif", "tiff"};
    return std::ranges::find(kSupported, extension) != std::end(kSupported);
}

} // namespace iv
