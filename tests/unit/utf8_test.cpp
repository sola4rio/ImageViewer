#include "core/utf8.h"
#include "test.h"

using namespace iv;

TEST(Utf8RoundTrip)
{
    for (const std::wstring& text : {std::wstring(), std::wstring(L"photo 1.jpg"), std::wstring(L"第1話_表紙.png"),
                                     std::wstring(L"\U0001F4F7.jpg"), std::wstring(L"\u00e9\u07ff\u0800\uffff")})
        CHECK(ToWide(ToUtf8(text)) == text);
    CHECK_EQ(ToUtf8(L"\u3042"), "\xE3\x81\x82");
    CHECK_EQ(ToUtf8(L"\U0001F4F7"), "\xF0\x9F\x93\xB7");
}

TEST(Utf8KeepsUnpairedSurrogates)
{
    for (const std::wstring& text : {std::wstring{L'a', wchar_t(0xD83D), L'b'}, std::wstring{wchar_t(0xDCF7)},
                                     std::wstring{wchar_t(0xDCF7), wchar_t(0xD83D)}})
        CHECK(ToWide(ToUtf8(text)) == text);
}

TEST(Utf8ReplacesInvalidBytes)
{
    CHECK(ToWide("a\xFFz") == L"a\uFFFDz");
    CHECK(ToWide("\xE3\x81") == L"\uFFFD\uFFFD"); // 途中で切れている
    CHECK(ToWide("\xC0\xAF") == L"\uFFFD\uFFFD"); // 冗長な表現
    CHECK(ToWide("\xF5\x80\x80\x80") == L"\uFFFD\uFFFD\uFFFD\uFFFD"); // 範囲外
}
