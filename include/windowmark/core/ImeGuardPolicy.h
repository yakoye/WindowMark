#pragma once

namespace windowmark {
// 新连接前的映像检查失败，控制程序尚未向 Explorer 请求附加。
inline constexpr unsigned kImeUnsupportedXaml = 9;
// 只允许接回已有端点，而当前 Explorer 里没有。什么都没做就退出了。
inline constexpr unsigned kImeNoEndpoint = 7;
// 允许尝试的任务栏平台，不代表已验收。实际调用仍须通过加载映像身份校验。
constexpr bool ImeGuardPlatformEligible(unsigned build) noexcept {
    return build >= 22000;
}
constexpr bool ImeGuardActuallyActive(bool running, bool stopping, long state,
                                     long restoreFailures) noexcept {
    return running && !stopping && state == 3 && restoreFailures == 0;
}
constexpr bool ImeGuardRestored(bool running, unsigned exitCode, long state,
                               long writes, long restores, long failures) noexcept {
    return !running && exitCode == 0 && state == 5 && writes == restores && failures == 0;
}
}
