# Gui/Color：取色对话框（色域、色块网格与对话框本体），标注工具栏「自定义颜色…」用它
set_property(GLOBAL APPEND PROPERTY GyanisScribeGuiSources
        ${CMAKE_CURRENT_LIST_DIR}/ColorDialog.h
        ${CMAKE_CURRENT_LIST_DIR}/ColorDialog.cpp
        ${CMAKE_CURRENT_LIST_DIR}/ColorField.h
        ${CMAKE_CURRENT_LIST_DIR}/ColorField.cpp
        ${CMAKE_CURRENT_LIST_DIR}/ColorSwatchGrid.h
        ${CMAKE_CURRENT_LIST_DIR}/ColorSwatchGrid.cpp)
