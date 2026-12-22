#pragma once

#include <windows.h>

namespace windowmark::win {

// 自动量出「自绘阴影」的窗口看得见的边缘在哪儿。
//
// 只管用 UpdateLayeredWindow 画自己的窗口：它们的阴影画在窗口矩形里面，系统报的边界都含着
// 那一圈，边框就离界面远远的。其余窗口（包括普通分层窗口）一律不碰。
//
// 抓一帧窗口内容要 20 到 40 毫秒，还可能被卡死的程序拖住，所以在后台线程做；结果按窗口记着，
// 尺寸变了才重量。没量完之前先按原来的边界画，量完通知边框重画一次。

// 量完并且结果有变化时，往这个窗口投递 message。传空窗口就是不再通知。
void SetShadowProbeNotify(HWND window, UINT message);

// rect 是窗口的边界。已经量到阴影就把它收到看得见的边缘；还没量过就安排一次。
// 最大化的窗口由调用方排除。
void ApplyMeasuredShadow(HWND hwnd, RECT& rect);

} // namespace windowmark::win
