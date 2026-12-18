# 设置页的公共显示组件：不读取业务配置，由设置窗与测试宿主装配。
set_property(GLOBAL APPEND PROPERTY GyanisScribeGuiSources
        ${CMAKE_CURRENT_LIST_DIR}/SettingsNavigation.h
        ${CMAKE_CURRENT_LIST_DIR}/SettingsBrowser.h
        ${CMAKE_CURRENT_LIST_DIR}/SettingsBrowser.cpp
        ${CMAKE_CURRENT_LIST_DIR}/SettingsSearchEdit.h
        ${CMAKE_CURRENT_LIST_DIR}/SettingsSearchEdit.cpp
        ${CMAKE_CURRENT_LIST_DIR}/SettingsNavigation.cpp
        ${CMAKE_CURRENT_LIST_DIR}/SettingsPage.h
        ${CMAKE_CURRENT_LIST_DIR}/SettingsPage.cpp
        ${CMAKE_CURRENT_LIST_DIR}/SettingsRow.h
        ${CMAKE_CURRENT_LIST_DIR}/SettingsRow.cpp
        ${CMAKE_CURRENT_LIST_DIR}/SettingsSection.h
        ${CMAKE_CURRENT_LIST_DIR}/SettingsSection.cpp)
