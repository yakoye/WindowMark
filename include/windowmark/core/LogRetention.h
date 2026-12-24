#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>

namespace windowmark {

struct LogRetentionResult {
    std::size_t removed{};
    std::size_t kept{};
};

// 清理输入法占位的会话日志：按修改时间只留最新的 keepFiles 份，并且总大小不超过 keepBytes。
//
// 只认程序自己起的名字（进程号-时刻.jsonl），目录里的其他文件和子目录一概不动。最新的一份
// 无论多大都留着：它可能就是正在写的那份。删不掉的（正被占用）跳过，下次再说。
LogRetentionResult TrimSessionLogs(const std::filesystem::path& directory, std::size_t keepFiles,
                                   std::uintmax_t keepBytes);

} // namespace windowmark
