# src 汇总层：各模块先建成自己的库，这里只做「可执行体 + 运行目录接线」，不重复声明依赖
add_subdirectory(Base)
add_subdirectory(Core)
add_subdirectory(Gui)
add_subdirectory(Platform)
add_subdirectory(Plugins)
add_subdirectory(App)
add_subdirectory(Main)

# Debug 档的 Qt DLL 带 d 后缀，Release 不带；这条后缀只在 MSVC + Debug 下成立
set(QT_DEBUG_SUFFIX)
if (MSVC AND CMAKE_BUILD_TYPE MATCHES "Debug")
    set(QT_DEBUG_SUFFIX "d")
endif ()

# Qt 的 DLL 与平台插件属外部不可变产物（不由本构建图产出），按规范例外用拷贝命令部署。
# 待部署清单的唯一出处在本层：新增消费者只 add_dependencies 到同一个目标，不再各自拷第二份。
# 路径一律从导入目标现取（$<TARGET_FILE_DIR:>，构建期求值），不读配置期的 CMAKE_PREFIX_PATH：
# 少了一次带预设的 configure（改了 CMakeLists 之后直接 cmake --build 就会撞上），
# 那个变量展开成空串，清单变成 "/bin/Qt6Cored.dll"，整个部署目标失败而源码一行没改。
add_custom_target(DeployQtRuntime ALL
        COMMENT "把 Qt 运行时副本刷进可执行体所在的目录")

# Windows 才需要把 Qt 的 DLL 与平台插件摆到可执行体旁边：Linux 上 .so 由动态链接器按系统目录找，
# 照抄这些拷贝命令会因为找不到 .dll 把构建判红，所以整个清单包在 WIN32 里。
# 目标本身在两档都存在（各测试可执行体都 add_dependencies 到它），非 Windows 上它是个空操作。
if (WIN32)
add_custom_command(TARGET DeployQtRuntime POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory
        "$<TARGET_FILE_DIR:GyanisScribe>/plugins/platforms")

# ONNX Runtime 与程序分开发布（模型走动态加载），但 DLL 本身必须挨着可执行体：
# 引擎的查找顺序里「程序目录」是随包那一份的落点，缺它就是启动后报「运行库加载失败」
add_custom_command(TARGET DeployQtRuntime POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_SOURCE_DIR}/vendor/OnnxRuntime/bin/onnxruntime.dll"
        "$<TARGET_FILE_DIR:GyanisScribe>/")

# 识别模型也要挨着可执行体：工厂先找程序目录下的 ppocr，开发树缺了这一份就静默落到系统识别，
# 开发树量到的行为（语言支持、置信度）与安装包不一致
add_custom_command(TARGET DeployQtRuntime POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory
        "$<TARGET_FILE_DIR:GyanisScribe>/ppocr"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_SOURCE_DIR}/vendor/PpocrModels/PP-OCRv6_det_small.onnx"
        "${CMAKE_SOURCE_DIR}/vendor/PpocrModels/PP-OCRv6_rec_small.onnx"
        "${CMAKE_SOURCE_DIR}/vendor/PpocrModels/ppocrv6_dict.txt"
        "$<TARGET_FILE_DIR:GyanisScribe>/ppocr/")

# Concurrent 不在这份清单里：Qt 6 的 QtConcurrent::run 是模板代码，跑的是 QtCore 的线程池，
# QFutureWatcher 也在 QtCore 里——实测 Release 成品与测试二进制都不 import Qt6Concurrent / libQt6Concurrent
# （打包那一步的 windeployqt 同样没拷它）。链 Qt6::Concurrent 只是为了拿到头文件，摆一份没人加载的 DLL 进运行目录是死重量。
# PrintSupport 在清单里：打印对话框（标注窗 Ctrl+P）真加载它，缺一个 DLL 的表现是构建期枚举整个 .exe 报 0xc0000135
foreach (QtModule Core Gui Widgets Svg Network PrintSupport Sql)
    add_custom_command(TARGET DeployQtRuntime POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE_DIR:Qt6::${QtModule}>/Qt6${QtModule}${QT_DEBUG_SUFFIX}.dll"
            "$<TARGET_FILE_DIR:GyanisScribe>/")
endforeach ()

# 插件清单唯一出处：packaging/qt-plugins.txt。打包脚本（scripts/WindowsPackage.ps1）读的是同一份文件，
# 所以开发树、测试和产品包对「运行时带哪些 Qt 插件」只有一个答案；新增插件改清单，不在这里加第二份循环。
# 清单缺失、为空或列出的插件在本机 Qt 安装里不存在时，copy_if_different 直接让构建失败，不会静默少拷。
# PNG 编在 Qt6Gui 里；JPG、WebP、GIF、SVG 是插件，设置页摆出来的图片档、识别图片文件过滤器、
# QSS 的 image: url 静态图标和历史动图贴图都依赖它们；qsqlite 是记忆索引的 QSQLITE 驱动；
# qschannelbackend 供 HTTPS 更新检查与图片拉取；qsvgicon 供 QIcon 读 svg；qmodernwindowsstyle 是 Win11 默认样式；
# qnetworklistmanager 是 windeployqt 为 Qt6Network 一并部署的网络状态后端。
set(GYANIS_QT_PLUGIN_MANIFEST "${CMAKE_SOURCE_DIR}/packaging/qt-plugins.txt")
if (NOT EXISTS "${GYANIS_QT_PLUGIN_MANIFEST}")
    message(FATAL_ERROR "缺少 Qt 插件清单 ${GYANIS_QT_PLUGIN_MANIFEST}：运行时插件清单不能是空的")
endif ()
# CMake 的正则不支持在 [] 里嵌 [:space:]（实测匹配 0 条），这里明确写空白字符类
file(STRINGS "${GYANIS_QT_PLUGIN_MANIFEST}" GYANIS_QT_PLUGIN_ENTRIES REGEX "^[^# \t]")
if (NOT GYANIS_QT_PLUGIN_ENTRIES)
    message(FATAL_ERROR "packaging/qt-plugins.txt 里没有任何 Qt 插件条目：运行时插件清单不能是空的")
endif ()
foreach (QtPlugin ${GYANIS_QT_PLUGIN_ENTRIES})
    get_filename_component(QtPluginType "${QtPlugin}" DIRECTORY)
    get_filename_component(QtPluginName "${QtPlugin}" NAME)
    # 开发树的落点保持原样：platforms / imageformats 在 <bin>/plugins/<type>，SQL 驱动在 <bin>/sqldrivers；
    # 产品包由 WindowsPackage.ps1 按同一份清单铺到 staging 根下的 <type>/（windeployqt 的布局）。
    if (QtPluginType STREQUAL "sqldrivers")
        set(QtPluginDest "$<TARGET_FILE_DIR:GyanisScribe>/sqldrivers")
    else ()
        set(QtPluginDest "$<TARGET_FILE_DIR:GyanisScribe>/plugins/${QtPluginType}")
    endif ()
    add_custom_command(TARGET DeployQtRuntime POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "${QtPluginDest}"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE_DIR:Qt6::Gui>/../plugins/${QtPluginType}/${QtPluginName}${QT_DEBUG_SUFFIX}.dll"
            "${QtPluginDest}/")
endforeach ()

# 离屏平台只给开发树用：会真建窗口的用例（贴图、遮罩）把 QT_QPA_PLATFORM 设成 offscreen，
# 否则窗口会弹到用户桌面上并抢前台——并行跑用例时这会咬到别的界面测试。
# 缺这个插件时 Qt 不是报错而是弹出模态的「no platform plugin」消息框，ctest 表现为整条挂住。
# 安装器的 staging 清单是另一处（scripts/WindowsPackage.ps1），产品包里不带这一件。
add_custom_command(TARGET DeployQtRuntime POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE_DIR:Qt6::Gui>/../plugins/platforms/qoffscreen${QT_DEBUG_SUFFIX}.dll"
        "$<TARGET_FILE_DIR:GyanisScribe>/plugins/platforms/")
endif ()

# 语言包：Gui/translations/*.ts 是仓库里的真源，.qm 由 lrelease 在构建期产出。它是本构建图产出的产物，
# 所以按规范挂在 ALL 目标上（不是可执行体的 POST_BUILD），改了 .ts 不重新链接可执行体也会刷新副本。
# lrelease 从 Qt 的 LinguistTools 组件取（Qt6::lrelease 导入目标），不用 find_program：
# Qt 的 bin 目录不在 PATH 上，find_program 会静默找不到，于是这条门变成一个永远空操作的目标——
# 实测「207 条用例全绿」的同时语言包根本没生成。
# 仓库里有 .ts 却找不到 Qt6::lrelease 时必须当场 FATAL_ERROR：以前整条跳过，构建照样绿，
# 运行目录里留着上一份旧 .qm（或干脆没有），英文界面用旧译文或回退中文，没人会发现。
# 只有仓库里根本没有 .ts 时，缺 LinguistTools 才允许无操作。
file(GLOB TRANSLATION_SOURCES CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/src/Gui/translations/*.ts")
find_package(Qt6 COMPONENTS LinguistTools QUIET)

if (TRANSLATION_SOURCES AND NOT TARGET Qt6::lrelease)
    message(FATAL_ERROR "找到 .ts 语言包但 Qt 没有提供 LinguistTools（Qt6::lrelease）：请安装完整的 Qt LinguistTools 组件并确认 QTDIR 指向的 Qt 6.12.0 安装带 bin/lrelease.exe；缺 lrelease 时 .qm 不会刷新")
endif ()

add_custom_target(DeployTranslations ALL
        COMMENT "生成语言包并刷进可执行体所在的目录")

if (TARGET Qt6::lrelease AND TRANSLATION_SOURCES)
    add_custom_command(TARGET DeployTranslations POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:GyanisScribe>/translations")
    foreach (TranslationSource ${TRANSLATION_SOURCES})
        # 输出名取自 .ts 的本名（GyanisScribe_en.ts → GyanisScribe_en.qm）：
        # Gui::Language 按档位找这个文件名，两边必须是同一个算法
        get_filename_component(TranslationBaseName ${TranslationSource} NAME_WE)
        add_custom_command(TARGET DeployTranslations POST_BUILD
                COMMAND $<TARGET_FILE:Qt6::lrelease> ${TranslationSource}
                        -qm "$<TARGET_FILE_DIR:GyanisScribe>/translations/${TranslationBaseName}.qm"
                COMMENT "lrelease ${TranslationSource}")
    endforeach ()
endif ()

# WIN32 子系统：托盘类程序不该带控制台窗口；WinMain 由 Qt 的 EntryPoint 目标桥回 main()。
# 非 WIN32 档（将来别的平台）没有 EntryPointPrivate 这个目标：
# 照抄 WIN32 那一边的写法会在 generate 期报「target was not found」
if (WIN32)
    # 版本资源交给 rc 编译器：它读的不是 C++ 源，target_compile_definitions 传不进去，
    # 只能按源文件挂 COMPILE_DEFINITIONS。版本号的唯一真源仍是 project(... VERSION)，
    # 这里只把它拆成 rc 拼 FILEVERSION 与字符串要用的那几段
    set(gyanis_rc_definitions
            "GYANISSCRIBE_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}"
            "GYANISSCRIBE_VERSION_MINOR=${PROJECT_VERSION_MINOR}"
            "GYANISSCRIBE_VERSION_PATCH=${PROJECT_VERSION_PATCH}"
            "GYANISSCRIBE_VERSION_TEXT=\"${PROJECT_VERSION}\"")
    set_source_files_properties(Gui/Resources/Brand/AppIcon.rc PROPERTIES COMPILE_DEFINITIONS "${gyanis_rc_definitions}")

    add_executable(GyanisScribe WIN32
            Main/Main.cpp
            Gui/Resources/Brand/AppIcon.rc)
else ()
    add_executable(GyanisScribe
            Main/Main.cpp)
endif ()

target_link_libraries(GyanisScribe PRIVATE
        Main
        App
        Core
        Qt6::Widgets)

if (WIN32)
    target_link_libraries(GyanisScribe PRIVATE Qt6::EntryPointPrivate)
endif ()

if (MSVC)
    target_compile_options(GyanisScribe PRIVATE /W4 /WX)
endif ()

# 拷贝依赖「产物已最新」而不是相反：先摆好 DLL 与语言包，用例发现那一步才可能跑起来
add_dependencies(GyanisScribe DeployQtRuntime DeployTranslations)
