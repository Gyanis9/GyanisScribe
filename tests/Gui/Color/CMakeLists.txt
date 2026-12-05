find_package(Qt6 COMPONENTS Test REQUIRED)

add_executable(TestGuiColor
        TestColorDialog.cpp)

target_link_libraries(TestGuiColor PRIVATE
        Gui
        Core
        GTest::gtest
        GTest::gtest_main
        Qt6::Widgets
        Qt6::Gui
        Qt6::Test)

if (MSVC)
    target_compile_options(TestGuiColor PRIVATE /W4 /WX)
endif ()

add_dependencies(TestGuiColor DeployQtRuntime)

add_custom_command(TARGET TestGuiColor POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:Qt6::Test>"
        "$<TARGET_FILE_DIR:TestGuiColor>/")

include(GoogleTest)
gtest_discover_tests(TestGuiColor PROPERTIES RESOURCE_LOCK clipboardShared)
