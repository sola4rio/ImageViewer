#include "core/amount_text.h"
#include "test.h"

using namespace iv;

TEST(CountsAreGrouped)
{
    CHECK_EQ(FormatCount(0), "0");
    CHECK_EQ(FormatCount(999), "999");
    CHECK_EQ(FormatCount(1000), "1,000");
    CHECK_EQ(FormatCount(1234567), "1,234,567");
    CHECK_EQ(FormatCount(UINT64_MAX), "18,446,744,073,709,551,615");
}

TEST(BytesAreShortened)
{
    constexpr uint64_t kMb = 1ull << 20, kGb = 1ull << 30;
    CHECK_EQ(FormatBytes(0), "0 MB");
    CHECK_EQ(FormatBytes(1), "1 MB");
    CHECK_EQ(FormatBytes(kMb), "1 MB");
    CHECK_EQ(FormatBytes(kMb + 1), "2 MB");
    CHECK_EQ(FormatBytes(kGb - kMb), "1023 MB");
    CHECK_EQ(FormatBytes(kGb - 1), "1.0 GB");
    CHECK_EQ(FormatBytes(kGb), "1.0 GB");
    CHECK_EQ(FormatBytes(12 * kGb + 400 * kMb), "12.3 GB");
    CHECK_EQ(FormatBytes(500 * kGb), "500.0 GB");
    CHECK_EQ(FormatBytes(2000 * kGb), "2,000.0 GB");
    CHECK_EQ(FormatBytes(UINT64_MAX), "17,179,869,184.0 GB");
}
