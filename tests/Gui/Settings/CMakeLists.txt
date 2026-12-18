add_executable(TestGuiSettings
        TestSettingsPage.cpp)

target_link_libraries(TestGuiSettings PRIVATE
        Gui
        Core
        GTest::gtest
        GTest::gtest_main
        Qt6::Core
        Qt6::Gui
        Qt6::Widgets)

if (MSVC)
    target_compile_options(TestGuiSettings PRIVATE /W4 /WX)
endif ()

add_dependencies(TestGuiSettings DeployQtRuntime)

include(GoogleTest)
gtest_discover_tests(TestGuiSettings)
