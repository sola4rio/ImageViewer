#include "core/app_update.h"
#include "test.h"

using namespace iv;

TEST(VersionsAreComparedAsNumbers)
{
    CHECK(ParseVersion("1.10.0") > ParseVersion("1.9.9"));
    CHECK(ParseVersion("0.9.1") > ParseVersion("0.9.0") && ParseVersion("1.0.0") > ParseVersion("0.99.99"));
    CHECK(ParseVersion("1.2.3") == ParseVersion("1.2.3.0") && ParseVersion("1.2.3.1") > ParseVersion("1.2.3"));
    CHECK_EQ(FormatVersion(*ParseVersion("1.2.3.0")), "1.2.3");
    CHECK_EQ(FormatVersion(*ParseVersion("1.2.3.4")), "1.2.3.4");
    CHECK(ParseVersion("65535.65535.65535.65535").has_value());
}

TEST(BrokenVersionsAreRefused)
{
    for (const char* text : {"", "1", "1.2", "1.2.", "1.2.3.", "1.2.3.4.5", "1.2.3.4.", ".1.2.3", "1..2.3", "1.2.x", "1.2.3 ", " 1.2.3", "-1.2.3", "+1.2.3", "1.2.65536", "1.2.99999999999999999999", "v1.2.3"})
        if (!CHECK(!ParseVersion(text))) std::cerr << "  " << text << "\n";
}

TEST(UpdateIsAnnouncedOnlyWhenNewer)
{
    const AppVersion current = *ParseVersion("1.2.0");
    UpdateState checking{UpdateStatus::Checking};
    const UpdateState newer = AfterCheck(checking, current, ParseVersion("1.10.0"));
    CHECK(newer.status == UpdateStatus::Available && newer.latest == ParseVersion("1.10.0"));
    CHECK(AfterCheck(checking, current, current).status == UpdateStatus::Latest);
    CHECK(AfterCheck(checking, current, ParseVersion("1.1.9")).status == UpdateStatus::Latest); // 前の版には戻さない
    CHECK(AfterCheck(checking, current, std::nullopt).status == UpdateStatus::Unreachable);
    checking.postponed = true;
    CHECK(AfterCheck(checking, current, ParseVersion("1.3.0")).postponed);
}
