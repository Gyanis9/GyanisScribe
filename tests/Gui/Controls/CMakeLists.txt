add_executable(TestGuiControls
        TestKeyStep.cpp
        TestHotkeyEdit.cpp
        TestAppShortcuts.cpp
        TestToast.cpp)

target_link_libraries(TestGuiControls PRIVATE
        Gui
        Core
        GTest::gtest
        GTest::gtest_main)

if (MSVC)
    target_compile_options(TestGuiControls PRIVATE /W4 /WX)
endif ()

add_dependencies(TestGuiControls DeployQtRuntime)

include(GoogleTest)
gtest_discover_tests(TestGuiControls)

# 控件外观判据单独一个可执行体：TestGuiControls 里的 TestToast 已经持有一份 QApplication，
# 同一进程不能再造第二份。
add_executable(TestControlsChrome
        TestControlsChrome.cpp
        TestFocusRing.cpp
        TestCheckBox.cpp
)

target_link_libraries(TestControlsChrome PRIVATE
        Gui
        Core
        GTest::gtest
        GTest::gtest_main)

if (MSVC)
    target_compile_options(TestControlsChrome PRIVATE /W4 /WX)
endif ()

add_dependencies(TestControlsChrome DeployQtRuntime)

include(GoogleTest)
gtest_discover_tests(TestControlsChrome)

# 连续曲率控件的像素与色板映射判据：SurfaceWidget、Button、Menu 各自要一份 QApplication，
# 因此单独一个可执行体，不并入上面两组
add_executable(TestControlsCorners TestCornerControls.cpp)
target_link_libraries(TestControlsCorners PRIVATE
        Gui
        Core
        GTest::gtest
        GTest::gtest_main
        Qt6::Core
        Qt6::Gui
        Qt6::Widgets)
if (MSVC)
    target_compile_options(TestControlsCorners PRIVATE /W4 /WX)
endif ()
add_dependencies(TestControlsCorners DeployQtRuntime)
include(GoogleTest)
gtest_discover_tests(TestControlsCorners)
# 确认框要驱动模态框与抓图取色，自己持有一份 QApplication：
# 与上面三个可执行体分开，同一进程不能再造第二份
add_executable(TestControlsDialog TestMessageDialog.cpp)
target_link_libraries(TestControlsDialog PRIVATE
        Gui
        Core
        GTest::gtest
        GTest::gtest_main
        Qt6::Core
        Qt6::Gui
        Qt6::Widgets)
if (MSVC)
    target_compile_options(TestControlsDialog PRIVATE /W4 /WX)
endif ()
add_dependencies(TestControlsDialog DeployQtRuntime)
include(GoogleTest)
gtest_discover_tests(TestControlsDialog)
# 截图玻璃包裹层：四边围合、模糊环境光、主题取值与窄窗收缩，独立进程持有一份 QApplication
add_executable(TestControlsGlass TestGlassFrame.cpp)
target_link_libraries(TestControlsGlass PRIVATE
        Gui
        Core
        GTest::gtest
        GTest::gtest_main
        Qt6::Core
        Qt6::Gui
        Qt6::Widgets)
if (MSVC)
    target_compile_options(TestControlsGlass PRIVATE /W4 /WX)
endif ()
add_dependencies(TestControlsGlass DeployQtRuntime)
include(GoogleTest)
gtest_discover_tests(TestControlsGlass)
