#pragma once
#include <algorithm>
#include <cmath>
#include <vector>

namespace proto {

// 最近順位法。空なら 0 を返す。
inline double Percentile(std::vector<double> values, double percent)
{
    if (values.empty()) return 0.0;
    std::sort(values.begin(), values.end());
    const double rank = std::ceil(percent / 100.0 * static_cast<double>(values.size()));
    const size_t index = rank < 1.0 ? 0 : static_cast<size_t>(rank) - 1;
    return values[std::min(index, values.size() - 1)];
}

} // namespace proto
