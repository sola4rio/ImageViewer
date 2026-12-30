#include "platform/page_loader.h"

#include "platform/folder_reader.h"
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

} // namespace

PageLoader::PageLoader(std::function<void()> notify, LoadImageFunction load)
    : mailbox_(std::make_shared<Mailbox>()), load_(std::move(load))
{
    mailbox_->notify = std::move(notify);
}

PageLoader::~PageLoader()
{
    const std::scoped_lock lock(mailbox_->mutex);
    mailbox_->closed = true;
}

void PageLoader::OpenFolder(uint64_t id, std::wstring path)
{
    pages_.Submit([](const std::stop_token&) {}); // 前のフォルダーの読み込みを止める
    folders_.Submit([mailbox = mailbox_, id, path = std::move(path)](const std::stop_token& stop) {
        LoadedFolder result{id};
        result.error = Guard([&] {
            result.pages = std::make_shared<const std::vector<PageInfo>>(ReadFolder(path, stop));
            result.readConcurrency = ReadConcurrency(path);
        });
        mailbox->Post(mailbox->folders, std::move(result), stop);
    });
}

void PageLoader::RequestPages(std::vector<PageRequest> pages)
{
    pages_.Submit([mailbox = mailbox_, load = load_, pages = std::move(pages)](const std::stop_token& stop) {
        for (const PageRequest& page : pages) {
            if (stop.stop_requested()) return;
            LoadedPage result{page.id};
            result.error = Guard([&] { result.image = page.file ? DecodeImage(*page.file, page.area) : load(page.path, page.area, stop); });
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
