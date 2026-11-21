# Gui/Annotation：工具栏、工具条桥、布局几何、标注视图、标注窗与截图信息面板
set_property(GLOBAL APPEND PROPERTY GyanisScribeGuiSources
        ${CMAKE_CURRENT_LIST_DIR}/AnnotationToolbar.cpp
        ${CMAKE_CURRENT_LIST_DIR}/AnnotationToolbar.h
        ${CMAKE_CURRENT_LIST_DIR}/AnnotationToolbarBridge.cpp
        ${CMAKE_CURRENT_LIST_DIR}/AnnotationToolbarBridge.h
        ${CMAKE_CURRENT_LIST_DIR}/AnnotationToolbarGeometry.cpp
        ${CMAKE_CURRENT_LIST_DIR}/AnnotationToolbarGeometry.h
        ${CMAKE_CURRENT_LIST_DIR}/AnnotationView.cpp
        ${CMAKE_CURRENT_LIST_DIR}/AnnotationView.h
        ${CMAKE_CURRENT_LIST_DIR}/AnnotationWindow.cpp
        ${CMAKE_CURRENT_LIST_DIR}/AnnotationWindow.h
        ${CMAKE_CURRENT_LIST_DIR}/CaptureInfoPanel.cpp
        ${CMAKE_CURRENT_LIST_DIR}/CaptureInfoPanel.h
        ${CMAKE_CURRENT_LIST_DIR}/StageBorderWindow.cpp
        ${CMAKE_CURRENT_LIST_DIR}/StageBorderWindow.h
        ${CMAKE_CURRENT_LIST_DIR}/StageFrameRenderer.cpp
        ${CMAKE_CURRENT_LIST_DIR}/StageFrameRenderer.h
        ${CMAKE_CURRENT_LIST_DIR}/StageGpuPresenter.cpp
        ${CMAKE_CURRENT_LIST_DIR}/StageGpuPresenter.h)
