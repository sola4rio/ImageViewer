#pragma once

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace iv::test {

struct PdfSample {
    int pages = 1;
    bool encrypted = false; // 開くにはパスワードが要る
    size_t padding = 0;     // ページごとに足す、意味のないデータの大きさ
};

// 奇数ページは 600x400 で赤、偶数ページは 400x600 で青に塗った PDF を作る。
inline std::vector<uint8_t> MakePdf(const PdfSample& sample)
{
    std::string file = "%PDF-1.4\n";
    std::vector<size_t> offsets;
    const auto add = [&](const std::string& body) {
        offsets.push_back(file.size());
        file += std::to_string(offsets.size()) + " 0 obj\n" + body + "\nendobj\n";
    };
    std::string kids;
    for (int i = 0; i < sample.pages; ++i) kids += std::to_string(3 + 2 * i) + " 0 R ";
    add("<</Type/Catalog/Pages 2 0 R>>");
    add("<</Type/Pages/Count " + std::to_string(sample.pages) + "/Kids[" + kids + "]>>");
    for (int i = 0; i < sample.pages; ++i) {
        add(std::string("<</Type/Page/Parent 2 0 R/MediaBox[0 0 ") + (i % 2 ? "400 600" : "600 400") + "]/Resources<<>>/Contents " + std::to_string(4 + 2 * i) + " 0 R>>");
        std::string content = i % 2 ? "0 0 1 rg 0 0 400 600 re f" : "1 0 0 rg 0 0 600 400 re f";
        content.append(sample.padding, ' ');
        add("<</Length " + std::to_string(content.size()) + ">>stream\n" + content + "\nendstream");
    }
    const size_t table = file.size();
    file += "xref\n0 " + std::to_string(offsets.size() + 1) + "\n0000000000 65535 f \n";
    for (const size_t offset : offsets) {
        char line[32];
        sprintf_s(line, "%010zu 00000 n \n", offset);
        file += line;
    }
    const std::string id = "<" + std::string(32, '1') + ">";
    file += "trailer<</Size " + std::to_string(offsets.size() + 1) + "/Root 1 0 R";
    if (sample.encrypted) file += "/Encrypt<</Filter/Standard/V 1/R 2/P -44/O<" + std::string(64, 'A') + ">/U<" + std::string(64, 'B') + ">>>/ID[" + id + id + "]";
    file += ">>\nstartxref\n" + std::to_string(table) + "\n%%EOF\n";
    return {file.begin(), file.end()};
}

} // namespace iv::test
