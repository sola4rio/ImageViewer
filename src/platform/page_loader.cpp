#include "platform/page_loader.h"

#include "platform/folder_reader.h"
#include "platform/location.h"
#include "platform/win_error.h"

#include <new>

namespace iv {

struct PageLoader::Mailbox {
    std::mutex mutex;
    std::function<void()> notify;
    std::vector<LoadedFolder> folders;
    std::vector<LoadedPage> pages;
    bool closed = false;

    template <class T>
    void Post(std::vector<T>& box, T item, const std::stop_token& stop)
    {
        const std::scoped_lock lock(mutex);
        if (closed || stop.stop_requested()) return;
        box.push_back(std::move(item));
        notify();
    }
};

namespace {

// ワーカーの入口。すべての例外を、利用者に示せる理由に変える。
template <class Function>
LoadError Guard(Function&& function) noexcept
{
    try {
        function();
        return LoadError::None;
    } catch (const LoadFailure& e) {
        return e.Reason();
    } catch (const std::bad_alloc&) {
        return LoadError::OutOfMemory;
    } catch (const std::exception& e) {
        LogFailure(e.what(), 0);
    } catch (...) {
        LogFailure("PageLoader: unknown exception", 0);
    }
    return LoadError::ReadFailed;
}

// 拡大した PDF のページ
Image RenderPdf(const PageRequest& page, const PageLoader::LoadPdfFunction& load, const std::stop_token& stop)
{
    const PdfDocument document(page.pdf ? page.pdf : std::make_shared<const PdfSource>(load(page.path, page.direct, stop)));
    if (stop.stop_requested()) throw LoadFailure(LoadError::ReadFailed, "RenderPdf: stopped");
    return document.Render(page.pdfPage, Fit(document.PageSize(page.pdfPage), page.area));
}

// 画像を含むサブフォルダーを、見つけるたびに、残りの数と一緒に post へ渡す。1件もなければ、その理由を返す。
// unread は、読めなかった数。
template <class Post>
LoadError ReadEachSubfolder(const std::wstring& path, const PageLoader::ReadFolderFunction& read, const std::stop_token& stop, size_t& unread, Post&& post)
{
    LoadError reason = LoadError::NoImages;
    bool found = false;
    const std::vector<std::wstring> names = ReadSubfolders(path, stop);
    size_t remaining = names.size();
    for (const std::wstring& name : names) {
        --remaining;
        if (stop.stop_requested()) return LoadError::ReadFailed;
        std::wstring folder = JoinPath(path, name);
        PageList pages;
        const LoadError error = Guard([&] { pages = std::make_shared<const std::vector<PageInfo>>(read(folder, stop)); });
        if (error == LoadError::OutOfMemory) throw std::bad_alloc();
        if (error != LoadError::None) ++unread;
        if (error != LoadError::None && reason == LoadError::NoImages) reason = error; // 読めないものは飛ばす
        if (error != LoadError::None || pages->empty()) continue;
        found = true;
        post(std::move(folder), std::move(pages), remaining);
    }
    return found ? LoadError::None : reason;
}

} // namespace

PageLoader::PageLoader(std::function<void()> notify, LoadImageFunction load, ReadFolderFunction readFolder, LoadPdfFunction loadPdf)
    : mailbox_(std::make_shared<Mailbox>()), load_(std::move(load)), readFolder_(std::move(readFolder)), loadPdf_(std::move(loadPdf))
{
    mailbox_->notify = std::move(notify);
}

PageLoader::~PageLoader()
{
    const std::scoped_lock lock(mailbox_->mutex);
    mailbox_->closed = true;
}

void PageLoader::OpenFolder(uint64_t id, std::wstring path, FolderOptions options)
{
    std::wstring group = ConnectionName(path);
    folders_.Submit({id, std::move(group), options.urgent, [mailbox = mailbox_, read = readFolder_, id, path = std::move(path), options](const std::stop_token& stop) {
        LoadedFolder result{id, LoadError::None, path};
        result.error = Guard([&] {
            result.pages = std::make_shared<const std::vector<PageInfo>>(read(path, stop));
            result.readConcurrency = ReadConcurrency(path);
            result.external = IsExternalLocation(path);
            if (!options.subfolders || !result.pages->empty()) return;
            const LoadError reason = ReadEachSubfolder(path, read, stop, result.unread, [&](std::wstring folder, PageList pages, size_t remaining) {
                mailbox->Post(mailbox->folders, {id, LoadError::None, std::move(folder), false, std::move(pages), result.readConcurrency, result.external, remaining, result.unread}, stop);
            });
            if (reason != LoadError::None) throw LoadFailure(reason, "ReadEachSubfolder");
        });
        if (options.subfolders && result.pages && result.pages->empty()) result.pages.reset();
        mailbox->Post(mailbox->folders, std::move(result), stop);
    }});
}

void PageLoader::RequestPages(std::vector<PageRequest> pages)
{
    pages_.Submit([mailbox = mailbox_, load = load_, loadPdf = loadPdf_, pages = std::move(pages)](const std::stop_token& stop) {
        for (const PageRequest& page : pages) {
            if (stop.stop_requested()) return;
            LoadedPage result{page.id};
            result.error = Guard([&] { result.image = page.pdfPage ? RenderPdf(page, loadPdf, stop) : page.file ? DecodeImage(*page.file, page.area) : load(page.path, page.area, stop); });
            mailbox->Post(mailbox->pages, std::move(result), stop);
        }
    });
}

std::vector<LoadedFolder> PageLoader::TakeFolders()
{
    const std::scoped_lock lock(mailbox_->mutex);
    return std::exchange(mailbox_->folders, {});
}

std::vector<LoadedPage> PageLoader::TakePages()
{
    const std::scoped_lock lock(mailbox_->mutex);
    return std::exchange(mailbox_->pages, {});
}

} // namespace iv
