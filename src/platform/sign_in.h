#pragma once

#include <windows.h>

#include <string>

namespace iv {

enum class SignInResult { Connected, Cancelled, Failed };

// Windows 標準の認証画面を出し、保存場所に接続する。パスワードはアプリに渡らない。
// 利用者の入力と応答を待つので、UI スレッドから呼ばない。
SignInResult SignIn(HWND owner, const std::wstring& path);

// 接続の単位(\\サーバー\共有)。ネットワークの場所でなければ空。応答を待つことがある
std::wstring ShareName(const std::wstring& path);

} // namespace iv
