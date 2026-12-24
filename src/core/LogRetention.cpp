#include "windowmark/core/LogRetention.h"

#include <algorithm>
#include <string>
#include <system_error>
#include <vector>

namespace windowmark {
namespace {

// 进程号-时刻.jsonl，两段都是纯数字。
[[nodiscard]] bool IsSessionLog(const std::filesystem::path& path) {
    if (path.extension() != ".jsonl") return false;
    const auto stem = path.stem().native();
    const auto dash = stem.find(static_cast<std::filesystem::path::value_type>('-'));
    if (dash == stem.npos || dash == 0 || dash + 1 == stem.size()) return false;
    for (std::size_t i = 0; i < stem.size(); ++i) {
        if (i != dash && (stem[i] < '0' || stem[i] > '9')) return false;
    }
    return true;
}

} // namespace

LogRetentionResult TrimSessionLogs(const std::filesystem::path& directory, std::size_t keepFiles,
                                   std::uintmax_t keepBytes) {
    struct Item {
        std::filesystem::path path;
        std::filesystem::file_time_type time;
        std::uintmax_t size{};
    };
    LogRetentionResult result;
    std::vector<Item> items;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code one;
        if (!it->is_regular_file(one) || one || !IsSessionLog(it->path())) continue;
        const auto time = it->last_write_time(one);
        if (one) continue;
        const auto size = it->file_size(one);
        if (one) continue;
        items.push_back({it->path(), time, size});
    }
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.time > b.time; });

    std::uintmax_t total = 0;
    for (std::size_t i = 0; i < items.size(); ++i) {
        total += items[i].size;
        if (i == 0 || (i < keepFiles && total <= keepBytes)) {
            ++result.kept;
            continue;
        }
        std::error_code one;
        if (std::filesystem::remove(items[i].path, one) && !one) ++result.removed;
        else ++result.kept;
    }
    return result;
}

} // namespace windowmark
