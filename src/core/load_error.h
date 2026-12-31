#pragma once

namespace iv {

// 利用者に示す失敗の理由(docs/spec.md 8.2)。エラーコードはログにだけ残す。
enum class LoadError {
    None,
    Authentication, // 認証エラー
    Unreachable,    // 接続不可、切断
    DriveMissing,   // ドライブがない
    Download,       // クラウド同期のダウンロード失敗
    AccessDenied,   // 権限なし
    NotFound,       // 見つからない
    InUse,          // 使用中
    ReadFailed,     // 読み取りエラー
    NotFolder,      // フォルダーではない
    NoImages,       // 対象の画像がない
    BadImage,       // 画像が壊れている
    BadPdf,         // PDF が壊れている
    PasswordNeeded, // パスワード付きの PDF
    TooLarge,       // 大きすぎる
    OutOfMemory,
    Cancelled,      // 利用者が中止した
    NotRecycled,    // ごみ箱へ移せない
};

// ログに書く名前
constexpr const char* ErrorName(LoadError error)
{
    switch (error) {
    case LoadError::None: return "None";
    case LoadError::Authentication: return "Authentication";
    case LoadError::Unreachable: return "Unreachable";
    case LoadError::DriveMissing: return "DriveMissing";
    case LoadError::Download: return "Download";
    case LoadError::AccessDenied: return "AccessDenied";
    case LoadError::NotFound: return "NotFound";
    case LoadError::InUse: return "InUse";
    case LoadError::ReadFailed: return "ReadFailed";
    case LoadError::NotFolder: return "NotFolder";
    case LoadError::NoImages: return "NoImages";
    case LoadError::BadImage: return "BadImage";
    case LoadError::BadPdf: return "BadPdf";
    case LoadError::PasswordNeeded: return "PasswordNeeded";
    case LoadError::TooLarge: return "TooLarge";
    case LoadError::OutOfMemory: return "OutOfMemory";
    case LoadError::Cancelled: return "Cancelled";
    }
    return "Unknown";
}

} // namespace iv
