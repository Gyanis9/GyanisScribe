add_executable(TestGuiSettings
        TestSettingsBrowser.cpp
        TestSettingsNavigation.cpp
        TestSettingsPage.cpp
        TestSettingsRows.cpp)

target_link_libraries(TestGuiSettings PRIVATE
        Gui
        Core
        GTest::gtest
        GTest::gtest_main
        Qt6::Core
        Qt6::Gui
        Qt6::Widgets
        Qt6::Test)
find_package(Qt6 COMPONENTS Test REQUIRED)

# QtTest 不在产品部署清单内，测试可执行体需要它自己的这份 DLL。
add_custom_command(TARGET TestGuiSettings POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:Qt6::Test>"
        "$<TARGET_FILE_DIR:TestGuiSettings>/")

if (MSVC)
    target_compile_options(TestGuiSettings PRIVATE /W4 /WX)
endif ()

add_dependencies(TestGuiSettings DeployQtRuntime)

include(GoogleTest)
gtest_discover_tests(TestGuiSettings)
