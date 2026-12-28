cmake_minimum_required(VERSION 3.21)
project(WindowMark VERSION 0.8.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(WINDOWMARK_BUILD_TESTS "Build WindowMark tests" ON)

# 源码是无 BOM 的 UTF-8，满是中文注释。MSVC 不加 /utf-8 就按系统代码页读——简体中文
# Windows 是 936（GBK），中文注释行尾的字节会和换行拼成一个 GBK 字符，**把下一行代码
# 一起吞进注释里**，报出来的错误和真正的原因毫不相干（「border 不是 Settings 的成员」）。
#
# 以前是逐个 target 加的，核心库 windowmark_core 恰好漏了。开发机开着系统级 UTF-8
# （代码页 65001）把它掩盖了，换到一台代码页 936 的机器上第一次编译就炸。放在这里
# 全局生效，新加的 target 不会再漏。
if(MSVC)
    add_compile_options(/utf-8)
    # 资源编译器是同一个坑，而且 /utf-8 管不到它。ClipKeeper.rc 里「剪贴板守护」五个字
    # 15 个字节，按 GBK 两两一读，落单的最后一个字节把收尾的引号吃掉，下一行跟着报
    # RC2133。WindowMark.rc.in 里的中文字节数恰好是偶数才没炸——同一个隐患，只是没踩到。
    set(CMAKE_RC_FLAGS "${CMAKE_RC_FLAGS} /c65001")
endif()

# C/C++ 运行库静态链接进每个 exe，不依赖系统里装没装 VC++ 运行库。
#
# 动态链接（CMake 默认的 /MD）要求目标机器上有 MSVCP140.dll、VCRUNTIME140.dll、
# VCRUNTIME140_1.dll。全新安装的 Windows 10/11、LTSC、IoT 版上常常没有，双击直接报
# 「找不到 VCRUNTIME140.dll」。用 dumpbin 核对过，从 0.4.1 到 0.5.2 每个发布版的这三项
# 依赖完全相同，所以在没装运行库的机器上一个版本都起不来。对一个解压即用的托盘小工具，
# 让用户先去装运行库说不过去；每个 exe 大几百 KB 是值得的。
#
# 必须在任何 target 创建之前设：它是 MSVC_RUNTIME_LIBRARY 属性的初始值，target 建好了
# 再设不生效。需要 CMP0091（3.15+），cmake_minimum_required 已经保证了。
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_library(windowmark_core STATIC
    src/core/BorderGeometry.cpp
    src/core/BorderOcclusion.cpp
    src/core/ConfigLocation.cpp
    src/core/Coordinator.cpp
    src/core/DragGeometry.cpp
    src/core/DragModifiers.cpp
    src/core/Hotkey.cpp
    src/core/LayoutEngine.cpp
    src/core/LogRetention.cpp
    src/core/MagneticDock.cpp
    src/core/PinRegistry.cpp
    src/core/PointerTrail.cpp
    src/core/PreviewStack.cpp
    src/core/Settings.cpp
    src/core/ShadowMeasure.cpp
    src/core/ThemeSchedule.cpp
    src/core/Types.cpp
)

target_include_directories(windowmark_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(windowmark_core PUBLIC cxx_std_20)

# /WX：警告即错误。C4129（非法转义）曾把 L"Software\Microsoft..." 悄悄折成
# "SoftwareMicrosoft..."，注册表读不到，强调色一直走兜底分支却没人发现。
# 这类问题编译器本来就报了，只是没人把它当回事，所以直接让它拦下构建。
if(MSVC)
    target_compile_options(windowmark_core PRIVATE /W4 /WX /permissive-)
else()
    target_compile_options(windowmark_core PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

if(WIN32)
    # A build stamp regenerated on every build. The version string alone cannot answer
    # "is the thing I am running the thing you just built?" - it only changes when someone
    # remembers to change it, and that is exactly the step that gets forgotten. The stamp
    # is written by the build itself, so it cannot be stale or wrong.
    set(WINDOWMARK_STAMP_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
    add_custom_target(windowmark_stamp
        COMMAND ${CMAKE_COMMAND}
                -DOUT=${WINDOWMARK_STAMP_DIR}/BuildStamp.h
                -DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}
                -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/WriteBuildStamp.cmake
        BYPRODUCTS ${WINDOWMARK_STAMP_DIR}/BuildStamp.h
        COMMENT "Writing build stamp")

    # Swap in a different icon by replacing this file - nothing else changes. It has to be
    # a real multi-size .ico (16/20/24/32/48/256 at minimum, 32bpp with alpha): Windows
    # picks the size it wants, and the tray and title bar take 16.
    set(WINDOWMARK_ICON "${CMAKE_CURRENT_SOURCE_DIR}/res/wmiicon.ico")
    if(NOT EXISTS "${WINDOWMARK_ICON}")
        message(FATAL_ERROR "找不到图标 ${WINDOWMARK_ICON}")
    endif()
    # The version has exactly one source of truth: kProductVersion in AppIdentity.h, which
    # is the string the About box and the tray menu show. Read it here rather than repeat
    # it, and fail loudly if project(VERSION) has drifted from it - a release binary whose
    # properties page disagrees with its own About box is worse than one with no version.
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/shared/AppIdentity.h")
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/src/shared/AppIdentity.h" WINDOWMARK_APPIDENTITY)
    string(REGEX MATCH "kProductVersion\\[\\][ \t]*=[ \t]*L\"([^\"]+)\""
           WINDOWMARK_VERSION_MATCH "${WINDOWMARK_APPIDENTITY}")
    set(WINDOWMARK_VERSION_STRING "${CMAKE_MATCH_1}")
    set(WINDOWMARK_VERSION_FLAGS "0x0L")
    if(WINDOWMARK_VERSION_STRING MATCHES "-")
        set(WINDOWMARK_VERSION_FLAGS "0x2L")
    endif()
    if(NOT WINDOWMARK_VERSION_STRING)
        message(FATAL_ERROR "读不出 src/shared/AppIdentity.h 里的 kProductVersion")
    endif()
    if(NOT WINDOWMARK_VERSION_STRING MATCHES "^${PROJECT_VERSION}")
        message(FATAL_ERROR
            "版本不一致: project() 写的是 ${PROJECT_VERSION}，"
            "AppIdentity.h 写的是 ${WINDOWMARK_VERSION_STRING}")
    endif()
    # VERSIONINFO needs four integers; a suffix like -rc1 has no place in them.
    string(REGEX MATCH "^([0-9]+)\\.([0-9]+)\\.([0-9]+)"
           WINDOWMARK_VERSION_PARTS "${WINDOWMARK_VERSION_STRING}")
    set(WINDOWMARK_VERSION_COMMA "${CMAKE_MATCH_1},${CMAKE_MATCH_2},${CMAKE_MATCH_3},0")

    # 收款码：放了就编进 exe，没放就当没这回事（关于框里那行脚注也不出现）。
    # 不用外挂图片，因为发出去的那份是单独一个 exe 的绿色版。
    set(WINDOWMARK_DONATE_RC "")
    foreach(donate_pair "100;donate.png" "101;donate-wechat.png" "102;donate-alipay.png")
        list(GET donate_pair 0 donate_id)
        list(GET donate_pair 1 donate_file)
        set(donate_path "${CMAKE_CURRENT_SOURCE_DIR}/res/${donate_file}")
        if(EXISTS "${donate_path}")
            string(APPEND WINDOWMARK_DONATE_RC
                   "${donate_id} RCDATA \"${donate_path}\"\n")
            message(STATUS "收款码已编入: ${donate_file}")
        endif()
    endforeach()

    configure_file(res/WindowMark.rc.in "${CMAKE_CURRENT_BINARY_DIR}/WindowMark.rc" @ONLY)
    set(WINDOWMARK_RC "${CMAKE_CURRENT_BINARY_DIR}/WindowMark.rc")

    add_executable(WindowMark WIN32
        src/shared/EmbeddedTools.cpp
        src/platform/windows/WinMouseControl.cpp
        src/platform/windows/WinMouseSettings.cpp
        src/platform/windows/WinPointerTrail.cpp
        src/platform/windows/WinThemeSwitch.cpp
        src/platform/windows/WinThemeSettings.cpp
        src/platform/windows/WinImeTrayGuard.cpp
        tools/ime-tray-guard/ImeGuardClient.cpp
        src/platform/windows/WinMain.cpp
        src/platform/windows/WinBorderBackend.cpp
        src/platform/windows/WinDesktopSnapshot.cpp
        src/platform/windows/WinBorderPlan.cpp
        src/platform/windows/WinDragBackend.cpp
        src/platform/windows/WinDragSettingsDialog.cpp
        src/platform/windows/WinOverlay.cpp
        src/platform/windows/WinWindowBackend.cpp
        src/platform/windows/WinOverlayBackend.cpp
        src/platform/windows/WinPinBackend.cpp
        src/platform/windows/WinPreviewBackend.cpp
        src/platform/windows/WinPreviewTitle.cpp
        src/platform/windows/WinControlWindow.cpp
        src/platform/windows/WinHomePanel.cpp
        src/platform/windows/WinDonate.cpp
        src/platform/windows/WinConfigPathDialog.cpp
        src/platform/windows/WinRenameDialog.cpp
        src/platform/windows/WinSelectionDialog.cpp
        src/platform/windows/WinSettingsDialog.cpp
        src/platform/windows/WinShadowProbe.cpp
        src/platform/windows/WinUtil.cpp
        # 安装和卸载是 WindowMark.exe 自己的两个模式（--install / --uninstall），不再有
        # 独立的安装程序 exe。发布包里只有一个 exe，用户不用猜该双击哪个。
        src/installer/SelfInstall.cpp
        src/installer/InstallerCommon.cpp
        ${WINDOWMARK_RC}
    )

    add_dependencies(WindowMark windowmark_stamp)

    target_include_directories(WindowMark PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tools/ime-tray-guard
        ${CMAKE_CURRENT_SOURCE_DIR}/src/platform/windows
        ${CMAKE_CURRENT_SOURCE_DIR}/src/installer
        ${WINDOWMARK_STAMP_DIR}
    )

    target_compile_definitions(WindowMark PRIVATE
        UNICODE
        _UNICODE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
    )

    if(MSVC)
        target_compile_options(WindowMark PRIVATE /W4 /WX /permissive- /EHsc /utf-8)
    endif()

    target_link_libraries(WindowMark PRIVATE
        windowmark_core
        user32
        gdi32
        shell32
        comctl32
        comdlg32
        ole32
        advapi32
        dwmapi
        d2d1
        dwrite
        shcore
        wtsapi32
        oleaut32
        shlwapi
        windowscodecs
        bcrypt
    )

    target_include_directories(WindowMark PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/shared
    )

    # 原生占位组件随主程序构建，不包含独立预览界面。
    add_executable(WindowMarkXamlContainerTrial tools/ime-tray-guard/XamlContainerTrial.cpp)
    add_library(WindowMarkXamlContainerTap SHARED
        tools/ime-tray-guard/XamlContainerTap.cpp tools/ime-tray-guard/XamlContainerTap.def)
    foreach(target IN ITEMS WindowMarkXamlContainerTrial WindowMarkXamlContainerTap)
        target_compile_features(${target} PRIVATE cxx_std_20)
        target_compile_definitions(${target} PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
        target_link_libraries(${target} PRIVATE windowsapp user32 ole32 oleaut32 uuid advapi32)
        if(MSVC)
            target_compile_options(${target} PRIVATE /W4 /WX /permissive- /EHsc /utf-8)
            target_link_options(${target} PRIVATE "/MANIFESTINPUT:${CMAKE_CURRENT_SOURCE_DIR}/tools/ime-tray-guard/lab.manifest")
        endif()
    endforeach()
    add_dependencies(WindowMark WindowMarkXamlContainerTrial WindowMarkXamlContainerTap)
    add_custom_command(TARGET WindowMark POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:WindowMark>/tools"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:WindowMarkXamlContainerTrial>" "$<TARGET_FILE:WindowMarkXamlContainerTap>"
            "$<TARGET_FILE_DIR:WindowMark>/tools")

    # Diagnostic tool. Console subsystem so its report is just stdout, and like the
    # installers it does not link windowmark_core - it inspects the running app from the
    # outside, through the window list, rather than sharing any of its code.
    add_executable(WindowMarkInspect src/tools/InspectMain.cpp ${WINDOWMARK_RC})
    target_include_directories(WindowMarkInspect PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/shared)
    # NOMINMAX matters here: windows.h defines max as a macro and this file uses std::max.
    target_compile_definitions(WindowMarkInspect PRIVATE
        UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
    target_link_libraries(WindowMarkInspect PRIVATE user32 gdi32 dwmapi)
    if(MSVC)
        target_compile_options(WindowMarkInspect PRIVATE /W4 /WX /permissive- /EHsc /utf-8)
    endif()

    # 诊断工具：出了问题让用户双击运行，把报告贴回来。
    #
    # 和上面的 Inspect 相反，它**链接** WindowMark 自己的快照、规划和配置解析代码：报告里
    # 「WindowMark 会怎么判断」的部分必须和程序一字不差，另写一份规则迟早会漂移。
    # WIN32 子系统：双击时不该冒出一个黑色控制台窗口。
    add_executable(WindowMarkDiag WIN32
        src/tools/DiagMain.cpp
        src/platform/windows/WinDesktopSnapshot.cpp
        src/platform/windows/WinBorderPlan.cpp
        src/platform/windows/WinShadowProbe.cpp
        src/platform/windows/WinUtil.cpp
        ${WINDOWMARK_RC}
    )
    target_include_directories(WindowMarkDiag PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/platform/windows
        ${CMAKE_CURRENT_SOURCE_DIR}/src/shared
    )
    target_compile_definitions(WindowMarkDiag PRIVATE
        UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(WindowMarkDiag PRIVATE
        windowmark_core user32 gdi32 shell32 ole32 advapi32 dwmapi shcore version)
    if(MSVC)
        target_compile_options(WindowMarkDiag PRIVATE /W4 /WX /permissive- /EHsc)
    endif()

    # 剪贴板守护。独立进程而不是 WindowMark 的一部分，两条理由都是硬的：
    #   1. 它抢占 Clipboard Viewer Chain 的链头，而链头是「谁最后注册谁在前面」。
    #      WindowMark 开机自启，必然早于 ToDesk；排在后面就来不及在剪贴板被清空前
    #      存下内容，救援直接失效。独立进程才能在连上 ToDesk 之后再启动。
    #   2. 它每次剪贴板变化都要 SendMessageTimeout 往下游传（超时 250ms）。放进
    #      WindowMark 的主消息循环，下游一卡边框刷新就跟着卡。
    # 版本号独立于 WindowMark，用它自己的 .rc，不接 configure_file 那套版本注入。
    add_executable(ClipKeeper WIN32
        src/clipkeeper/main.cpp
        src/clipkeeper/clipboard.cpp
        src/clipkeeper/ClipKeeper.rc
    )
    target_include_directories(ClipKeeper PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/clipkeeper
        ${CMAKE_CURRENT_SOURCE_DIR}/src/shared
    )
    target_compile_definitions(ClipKeeper PRIVATE
        UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(ClipKeeper PRIVATE user32 gdi32 shell32 advapi32 comctl32)
    if(MSVC)
        target_compile_options(ClipKeeper PRIVATE /W4 /WX /permissive- /EHsc /utf-8)
    endif()

    set(EMBEDDED_TOOLS_RC "${CMAKE_CURRENT_BINARY_DIR}/EmbeddedTools-$<CONFIG>.rc")
    add_custom_command(OUTPUT "${EMBEDDED_TOOLS_RC}"
        COMMAND ${CMAKE_COMMAND} "-DOUT=${EMBEDDED_TOOLS_RC}"
            "-DCLIP=$<TARGET_FILE:ClipKeeper>" "-DDIAG=$<TARGET_FILE:WindowMarkDiag>"
            "-DINSPECT=$<TARGET_FILE:WindowMarkInspect>"
            "-DTRIAL=$<TARGET_FILE:WindowMarkXamlContainerTrial>"
            "-DTAP=$<TARGET_FILE:WindowMarkXamlContainerTap>"
            "-DLICENSE=${CMAKE_CURRENT_SOURCE_DIR}/LICENSE"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedTools.cmake"
        DEPENDS ClipKeeper WindowMarkDiag WindowMarkInspect
            WindowMarkXamlContainerTrial WindowMarkXamlContainerTap
            "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE"
            "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedTools.cmake")
    target_sources(WindowMark PRIVATE "${EMBEDDED_TOOLS_RC}")

elseif(APPLE)
    enable_language(OBJCXX)
    add_executable(WindowMark
        src/platform/macos/MacMain.mm
        src/platform/macos/MacBackendStubs.mm
    )
    target_include_directories(WindowMark PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/platform/macos
    )
    find_library(COCOA_FRAMEWORK Cocoa REQUIRED)
    target_link_libraries(WindowMark PRIVATE windowmark_core ${COCOA_FRAMEWORK})
else()
    add_executable(WindowMark src/platform/stub/StubMain.cpp)
    target_link_libraries(WindowMark PRIVATE windowmark_core)
endif()

if(WINDOWMARK_BUILD_TESTS)
    enable_testing()
    add_executable(windowmark_core_tests tests/core_tests.cpp)
    target_link_libraries(windowmark_core_tests PRIVATE windowmark_core)
    add_test(NAME windowmark_core_tests COMMAND windowmark_core_tests)

    if(WIN32)
        # Overlay 方案的性能关卡工具，只在开发时手工跑，不进安装包。
        add_executable(OverlayBench tools/overlay-bench/OverlayBench.cpp)
        target_link_libraries(OverlayBench PRIVATE user32 gdi32)

        # 三段式预览栈的离屏检查：四个方向画成 PNG，同时断言互不重叠。不开窗口、不动鼠标，
        # 开发时手工跑，不进安装包。标题用的是和程序里同一份 WinPreviewTitle。
        add_executable(StackCheck
            tools/stack-check/StackCheck.cpp
            src/platform/windows/WinPreviewTitle.cpp)
        target_include_directories(StackCheck PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src/platform/windows)
        target_compile_definitions(StackCheck PRIVATE
            UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
        target_link_libraries(StackCheck PRIVATE windowmark_core d2d1 dwrite windowscodecs ole32)
        if(MSVC)
            target_compile_options(StackCheck PRIVATE /W4 /WX /permissive- /EHsc /utf-8)
        endif()
    endif()

    if(WIN32)
        add_executable(windowmark_autostart_tests tests/autostart_tests.cpp)
        add_executable(windowmark_about_link_tests tests/about_link_tests.cpp)
        target_include_directories(windowmark_about_link_tests PRIVATE src/platform/windows)
        target_compile_definitions(windowmark_about_link_tests PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
        target_link_libraries(windowmark_about_link_tests PRIVATE user32 comctl32)
        if(MSVC)
            target_compile_options(windowmark_about_link_tests PRIVATE /W4 /WX /permissive- /EHsc /utf-8)
        endif()
        add_test(NAME windowmark_about_link_tests COMMAND windowmark_about_link_tests)
        add_executable(windowmark_border_overlay_tests tests/border_overlay_tests.cpp
            src/platform/windows/WinBorderPlan.cpp src/platform/windows/WinUtil.cpp
            src/platform/windows/WinShadowProbe.cpp)
        target_include_directories(windowmark_border_overlay_tests PRIVATE include src/platform/windows src/shared)
        target_compile_definitions(windowmark_border_overlay_tests PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
        target_link_libraries(windowmark_border_overlay_tests PRIVATE windowmark_core user32 gdi32 dwmapi shell32 ole32 advapi32)
        if(MSVC)
            target_compile_options(windowmark_border_overlay_tests PRIVATE /W4 /WX /permissive- /EHsc /utf-8)
        endif()
        add_test(NAME windowmark_border_overlay_tests COMMAND windowmark_border_overlay_tests)
        add_executable(windowmark_drag_tests tests/drag_windows_tests.cpp
            src/platform/windows/WinUtil.cpp src/platform/windows/WinDragBackend.cpp)
        target_include_directories(windowmark_drag_tests PRIVATE include src/platform/windows src/shared)
        target_compile_definitions(windowmark_drag_tests PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
        target_link_libraries(windowmark_drag_tests PRIVATE windowmark_core user32 shell32 ole32 dwmapi)
        if(MSVC)
            target_compile_options(windowmark_drag_tests PRIVATE /W4 /WX /permissive- /EHsc /utf-8)
        endif()
        add_test(NAME windowmark_drag_tests COMMAND windowmark_drag_tests)
        add_executable(windowmark_drag_dialog_tests tests/drag_dialog_tests.cpp)
        target_include_directories(windowmark_drag_dialog_tests PRIVATE include src/platform/windows)
        target_compile_definitions(windowmark_drag_dialog_tests PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
        target_link_libraries(windowmark_drag_dialog_tests PRIVATE windowmark_core user32 gdi32 shcore)
        if(MSVC)
            target_compile_options(windowmark_drag_dialog_tests PRIVATE /W4 /WX /permissive- /EHsc /utf-8)
        endif()
        add_test(NAME windowmark_drag_dialog_tests COMMAND windowmark_drag_dialog_tests)
        set_tests_properties(windowmark_drag_dialog_tests PROPERTIES TIMEOUT 15)
        add_executable(windowmark_mouse_tests tests/mouse_tests.cpp src/platform/windows/WinMouseControl.cpp
            src/platform/windows/WinPointerTrail.cpp)
        target_include_directories(windowmark_mouse_tests PRIVATE include src/platform/windows)
        target_compile_definitions(windowmark_mouse_tests PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
        target_link_libraries(windowmark_mouse_tests PRIVATE windowmark_core user32 gdi32 advapi32)
        if(MSVC)
            target_compile_options(windowmark_mouse_tests PRIVATE /W4 /WX /permissive- /EHsc /utf-8)
        endif()
        add_test(NAME windowmark_mouse_tests COMMAND windowmark_mouse_tests)
        add_executable(windowmark_theme_tests tests/theme_tests.cpp src/platform/windows/WinThemeSwitch.cpp)
        target_include_directories(windowmark_theme_tests PRIVATE include src/platform/windows)
        target_compile_definitions(windowmark_theme_tests PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
        target_link_libraries(windowmark_theme_tests PRIVATE windowmark_core user32 advapi32)
        if(MSVC)
            target_compile_options(windowmark_theme_tests PRIVATE /W4 /WX /permissive- /EHsc /utf-8)
        endif()
        add_test(NAME windowmark_theme_tests COMMAND windowmark_theme_tests)
        add_executable(windowmark_ime_width_tests tests/ime_width_tests.cpp)
        target_include_directories(windowmark_ime_width_tests PRIVATE tools/ime-tray-guard)
        target_compile_definitions(windowmark_ime_width_tests PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
        target_link_libraries(windowmark_ime_width_tests PRIVATE user32)
        if(MSVC)
            target_compile_options(windowmark_ime_width_tests PRIVATE /W4 /WX /permissive- /EHsc /utf-8)
        endif()
        add_test(NAME windowmark_ime_width_tests COMMAND windowmark_ime_width_tests)
        target_include_directories(windowmark_autostart_tests PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src/shared)
        target_compile_definitions(windowmark_autostart_tests PRIVATE
            UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
        target_link_libraries(windowmark_autostart_tests PRIVATE advapi32)
        if(MSVC)
            target_compile_options(windowmark_autostart_tests PRIVATE
                /W4 /WX /permissive- /EHsc /utf-8)
        endif()
        add_test(NAME windowmark_autostart_tests COMMAND windowmark_autostart_tests)
    endif()
endif()
