# 一条不编译源码的风格门禁：扫 src 里的 Qt 占位符写法。
# 混用 {} 与 %1 在编译期什么都看不出来，运行时也只留一条 QString::arg 告警，
# 界面上却会把「选择{}的目录」原样摆给用户。
add_test(NAME Style.QtStringPlaceholders
        COMMAND ${CMAKE_COMMAND}
        -DPLACEHOLDER_SCAN_ROOT=${CMAKE_SOURCE_DIR}/src
        -P ${CMAKE_SOURCE_DIR}/scripts/check-string-placeholders.cmake)

find_program(PYTHON3_EXECUTABLE NAMES python3 python)

# 界面文案与翻译目录的对照门禁：源码里每一条走 Base::uiText 的文案都必须在 .ts 里有非空译文。
# 少了这条，英文档下漏掉的那几处会安静地显示中文——没人会把每条菜单、每个报错都点一遍发现它。
# 用 Python 而不是 CMake 脚本：穷举要把「被 clang-format 断成相邻字面量的长文案」按编译期的规则拼回去，
# CMake 的正则在跨语句时给出了错误的匹配（实测把十条不相关的文案拼成一条），而这条门一旦误判就是永久假绿。
if (PYTHON3_EXECUTABLE)
    add_test(NAME Style.TranslationCatalog
            COMMAND ${PYTHON3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/check-translation-catalog.py
                    --scan-root ${CMAKE_SOURCE_DIR}/src
                    --catalog ${CMAKE_SOURCE_DIR}/src/Gui/translations/GyanisScribe_en.ts)

    # 源码约定门禁：路径不许走窄串（Windows 上码页装不下的字会当场抛 std::system_error，
    # 抛出点还在承诺返回 expected 的通道里），以及按枚举分派的开关要覆盖每个值
    # （MSVC 不报这种漏项，漏一支就是菜单上一条按了没反应的项）。
    add_test(NAME Style.SourceConventions
            COMMAND ${PYTHON3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/check-source-conventions.py
                    --scan-root ${CMAKE_SOURCE_DIR}/src)

    # 文案体例门禁：界面文案一律正式书面语，术语统一，不许口语词、感叹号与表情符号
    add_test(NAME Style.CopyStyle
            COMMAND ${PYTHON3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/check-copy-style.py
                    --catalog ${CMAKE_SOURCE_DIR}/src/Gui/translations/GyanisScribe_en.ts)

    # 安装器清单读取门禁：ReadManifestLine 必须把 EOF 收进显式标志，调用方据此退出循环。
    # 0.1.4 用 NSIS 错误标志传 EOF，宏内的 ${IfNot} ${Errors} 会把它清掉，读到文件尾后死循环。
    add_test(NAME Style.InstallerManifest
            COMMAND ${PYTHON3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/check-installer-manifest.py
                    --packaging ${CMAKE_SOURCE_DIR}/packaging)
else ()
    # 没有 Python 就当场配置失败，不再 WARNING 后放行：以前三条 Python 门禁（文案译文对照、
    # 路径窄串/枚举分派约定、文案体例）全部静默缺席，configure 仍然绿。
    # 显式传 -DPYTHON3_EXECUTABLE=<python 路径> 可以指定解释器。
    message(FATAL_ERROR "没找到 python3/python：Style.TranslationCatalog、Style.SourceConventions、Style.CopyStyle、Style.InstallerManifest 这四条 Python 门禁无法注册；请安装 Python 3 并加入 PATH，或传 -DPYTHON3_EXECUTABLE=<python 路径>")
endif ()
