#include "core/saved_state.h"
#include "test.h"

using namespace iv;

TEST(SavedStateRoundTrips)
{
    const SavedState state{{{"C:\\写真\\旅行", "10.jpg"}, {"\\\\nas\\a\tb\nc", ""}, {"D:\\\\t", "x\\n"}}, 1};
    const ParsedState parsed = ParseState(FormatState(state));
    CHECK(parsed.status == StateStatus::Ok);
    CHECK(parsed.state == state);
    const ParsedState empty = ParseState(FormatState({}));
    CHECK(empty.status == StateStatus::Ok && empty.state == SavedState{});
}

TEST(DamagedStateIsDetected)
{
    const std::string text = FormatState({{{"C:\\a", "1.jpg"}, {"C:\\b", "2.jpg"}}, 0});
    for (size_t length = 0; length < text.size(); ++length) // どこで途切れても気付く
        CHECK(ParseState(text.substr(0, length)).status == StateStatus::Damaged);
    CHECK(ParseState(text + "extra\n").status == StateStatus::Damaged);
    CHECK(ParseState(std::string(1000, '\0')).status == StateStatus::Damaged);
    std::string badEscape = text;
    badEscape.replace(badEscape.find("\\\\"), 2, "\\q");
    CHECK(ParseState(badEscape).status == StateStatus::Damaged);
}

TEST(NewerStateIsNotMisread)
{
    std::string text = FormatState({{{"C:\\a", ""}}, 0});
    text.replace(text.find(" 1\n"), 3, " 2\n");
    CHECK(ParseState(text).status == StateStatus::Newer);
}

TEST(CurrentFolderIsKeptInRange)
{
    CHECK_EQ(ParseState(FormatState({{{"C:\\a", ""}}, 5})).state.current, 0u);
}
