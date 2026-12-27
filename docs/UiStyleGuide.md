# 界面样式说明

本文说明界面样式的三个方面：每个窗口的样式与状态、深浅主题的对照、高 DPI 与多屏适配。文中每条规则都能在代码或用例中找到对应落点；标注「由用例钉住」之处，指本仓库的 ctest 用例。

浅色与深色两档采用微明度分层：窗口底、卡片、控件三档中性色之间仅差少量明度，控件不再依赖描边区分边界；选中与勾选改用填充，覆盖在其他内容之上的浮层保留一条 1px 微边缘，焦点在输入面上绘制双环。高对比度档保持独立的无障碍契约：纯黑、纯白、2px 描边与纯黄选区。

## 1. 令牌与真源

### 语义色

真源为 `src/Gui/Theme/DesignTokens.h` 中的 `ThemePalette`、`kLightPalette`、`kDarkPalette` 与 `kHighContrastPalette`。

绘制代码只识别角色名（`windowBackground`、`surface`、`controlFill`、`text`、`secondaryText`、`border`、`accent`、`onAccent`、`selection`、`icon`、`success`、`danger`、`mutedFill`、`hover`、`pressed`、`accentHover`、`accentSoft`、`borderStrong`），不识别十六进制色值。其中，`controlFill` 是按钮与输入框的静息填充；`mutedFill` 用于禁用底、只读底、滑块槽与微调框上下按钮的悬停底；`border` 是分隔线；`borderStrong` 是浮层微边缘与高对比度档的描边。

### 应用调色板映射

真源同上：`buildApplicationPalette`，落点为 `ThemeManager::refresh`。

样式表无法覆盖的原生部分（表头、占位与禁用文字）只识别 `QPalette`；自绘微调框的悬停底也从 `QPalette::AlternateBase` 取值。两份上色路径必须同源，否则深色档会引入一批浅色原生控件。

### 排版档位

真源同上：`TextRole`、`kTextRolePointSize*`、`applyTextRole` 与 `applyTabularFigures`。

共三档：页标题 15pt、正文 10pt、读数 13pt。刻意不设「比正文更小」的一档：小字号与次要色是两个独立的弱化手段，同时使用会使「灰一点」变成「看不清」；说明行只降低颜色强度，不减小字号。字号使用点值而非样式表的 px（px 不随系统 DPI 缩放），正文档由 `Main::Application` 设为应用字体。读数另外启用 tabular figures；暗色档的纯 ASCII 读数更换可变字族并降低 40 字重，含中文的读数不更换字族，也不降低字重。

### 间距阶梯

真源同上：`kSpacingTiny/Small/Medium/Large`、`kSpacingHairline`、`kFieldMaximumWidth`、`kComboFieldMaximumWidth`、`kNumericFieldMaximumWidth` 与 `kIntroMaximumWidth`。

界面中出现的每个间距均取自 2/4/8/12/16。字段与说明行的宽度上限约束「一行长句」与「整窗宽的输入框」。设置窗口最小宽度 840、最小高度 480，导航宽 148，使每行都是便于扫读的单行，并保证记忆库页的两排动作在最小宽度下不出界；实际打开时的宽度由最长的那一页内容列定，比最小宽度宽出几十像素。设置页的标题、说明与表单共用一条从卡片左边起排的内容列，同一窗口内宽度一致，标签列取十一页里最宽的一条、各页同宽，字段列因此跨页落在同一条左缘；字段按类型收窄：下拉框 260、数字框 120、长文本框 340。设置页表单的纵向间距为 `kSpacingSmall`(8)，为 6px 外扩的焦点环留出空间；仅标注工具栏继续使用 `kSpacingHairline`(2) 的紧凑档。

### 跨模块绘制常量

真源同上：`kCaptureMaskColor`、`kAccentColor`、`kCaptureHintTextColor`、`kCaptureHintBackgroundColor`、`kCrosshairColor`、`kHintFontSize`、`kHintPadding`、`kToolbarSliderWidth` 与 `kSelectionBorderWidth`。

这些是遮罩、选区读数与工具栏滑块等「两个模块都要使用」的尺寸与颜色。录屏光标高亮一族（`kCursorHighlight*`）随绘制代码位于 `Core/Record/CursorHighlight.h`，其与 `accent` 同值的关系由 `DesignTokens.CursorHighlightColorFollowsTheAccent` 钉住。

### 字号与线宽阶梯

真源同上：`kFontSizes`（12/13/14/16/20/24）、`kAnnotationWidths`（2/4/6/8）、默认档位下标 `kDefaultAnnotationWidthStep` / `kDefaultAnnotationFontSizeIndex`，以及查找函数 `stepIndexOf`。

界面只允许使用阶梯值。配置中存有阶梯之外的值时，`stepIndexOf` 返回空，调用方记录日志后回落默认档，不就近取一档。

### 标注色板

真源为 `Core/Annotation/AnnotationPalette.h`：`kAnnotationPaletteColors` 八色、`defaultAnnotationPalette()`、`annotationPalette(settings)`、`paletteToTokens` 与 `removePaletteColor`。

越界序号原样返回，而不是夹取到最后一名，以便发现少画一个色块；蓝色项与主色同值由 `DesignTokens.AnnotationPaletteBlueFollowsTheAccent` 钉住。

### 模块自身几何常量

真源与消费者位于同一目录：`Core/History/HistoryThumbnail.h` 的 `kThumbnailEdge`、`Gui/Pick/ColorPickerOverlay.cpp` 的 `kMagnifier*` / `kInfoStripHeight`、`Gui/Record/RecordingHud.cpp` 的 `kHudEdgeGap` / `kCountdownFontPointSize`、`Gui/Ocr/OcrResultWindow.cpp` 的 `kPreviewMinimum*`。

只有一个消费者的尺寸不提升为全局常量，以避免产生无人使用的键。

### 控件外观度量与边框占位

真源为 `src/Gui/Resources/Styles/Light.qss`、`Dark.qss` 与 `HighContrast.qss`。

样式表只保留文字色、选区色、内边距、`min-width` / `min-height` / `margin`、分隔线，以及 `1px` / `2px solid transparent` 的边框占位；填充、描边与圆角由自绘代码按第 3 节的角色绘制。浅色与深色两份样式表逐条同构，仅色值与占位宽度不同。高对比度档的可见 2px 描边同样由自绘代码绘制。下拉箭头是 `src/Gui/Resources/Styles/` 下的三份 `ComboChevron*.svg`；对勾已由 `Gui::CheckBox` 自绘，`CheckmarkOnAccent.svg` 仅保留为测试用的形状参照。

### 动效

真源为 `src/Gui/Theme/Motion.h/.cpp`：`kSnapSpring`(1200/80)、`kPopSpring`(380/18)、`kSpringFrameMs`、`springProgress` / `springSettleMs`、`cubicBezier`、`SpringValue` 与 `animationsEnabled`。

这是一份白名单，而非「全仓库没有动画」：Toast 入场与出场各走一次位移加透明度；设置页复选框勾选时微弹（取消勾选不弹）；贴图松手吸附屏边与贴边收展使用几何弹簧。截图选框、标注画布与工具栏、录屏控制条一律不加动画，贴图的拖动与改大小也不插入动画，以跟手为优先。系统「显示动画」关闭时全部瞬时到位（见第 7 节）。

### 样式表挂载与裸 QWidget 边界

样式表的挂载点位于 `src/Gui/Theme/ThemeManager.cpp`：解算出档位后，一次调用 `application->setStyleSheet(...)` 与 `application->setPalette(buildApplicationPalette(...))`；`styleSheetFor` 读取 `:/styles/<档>.qss` 资源。资源缺失时返回空串并记录一条包含资源路径的错误日志，不伪装成「已应用」；该行为由 `ThemeManagerFixture.MissingStyleSheetYieldsEmptyTextNotAFakeTheme` 钉住。同一次 `refresh` 还会把新档位写入文字排版，并遍历 `allWidgets` 重放文字角色与等宽数字；若不重放，控件会停留在旧档的字体与字重上。

样式表不铺裸 `QWidget`：QSS 只为顶层 `#appRoot` 与多选对话框的 `#dialogSurface` 铺设窗口底；`#pageCard` 设置页、`#hudRoot` 录屏控制条、`#AnnotationToolbar` 标注工具栏的底色与形状由自绘类绘制，`#settingsScroll` 与视口保持透明。为裸 `QWidget` 铺底等于让每个子控件各画一块自己的底，表单中会排出一条条灰带。`QWidget` 子类若要使用样式表的背景，必须调用 `setAttribute(Qt::WA_StyledBackground, true)`；目前 `#appRoot` 与 `#dialogSurface` 采用这种方式，另外三个具名容器由各自的 `paintEvent` 提供可见像素。

## 2. 视觉语言：微明度分层

浅色与深色两档共用同一套骨架，仅替换色值。

- **分层**：窗口底 `windowBackground`、卡片 `surface`、控件 `controlFill` 三档之间仅差少量明度。浅色档由 `#F6F8F7` 到 `#FBFCFC`，深色档由 `#121517` 到 `#1B1F21`；两档的窗口底都比卡片略深，连续曲率圆角外不露出与卡片同色的缺口。悬停 `hover` 与按下 `pressed` 在各自档位上再加重一档；禁用与只读使用 `mutedFill`，滑块槽与微调框上下按钮的悬停底也取该角色。卡片圆角按 `Card` 档（20px、平滑度 0.80，见第 3 节），内边距为 `kSpacingMedium`，边界由一圈 1px `borderStrong` 给出。
- **容器**：仅设置页阅读面（`#pageCard`）有一圈静息描边。浅色和深色档均由窗口底与卡片底的明度差和这圈线共同划出圆角边界；`borderStrong` 与 `surface` 至少在颜色通道上相差 16 级。按钮、工具按钮与列表仍不描边。输入类（行编辑、下拉框、微调框、快捷键框、标注行内编辑器与文本区）静息带一条 1px `borderStrong` 边：`controlFill` 与卡片 `surface` 仅差一档微明度，没有边时输入框会融入卡片；禁用与只读退一档到 `border`，高对比度档仍按契约使用 2px。浅色与深色为按钮和输入类保留一条 1px 透明边框占位（数字框不带占位，改为抬高内容最小高度），使控件总高一律 28——按钮、输入框与下拉框在样式表里各写 26，加上 1px 透明边框刚好 28；数字框不带占位，内容高按 22 写，sizeHint 量到 26、落进表单行才是 28。换色只换底，不换尺寸。高对比度档的 2px 描边是契约，不按此归一化：按钮、输入框与下拉框一律 30，数字框 sizeHint 28，由 `ThemeManagerFixture.ControlHeightsStayPinnedPerTheme` 按档钉住。
- **浮层微边缘**：覆盖在其他内容之上的面板在自绘时保留一圈 `borderStrong` 边缘（浅色与深色 1px、高对比度 2px）。使用该边缘的包括 `Gui::Menu`、`QToolTip`、`QComboBox QAbstractItemView`、`#hudRoot`、`#AnnotationToolbar` 与 Toast 气泡。菜单在边缘之外另画一圈 12px 的柔和投影（浅色与深色），让自绘面板从阅读面上浮起；高对比度档不留阴影，只保留 2px 描边。
- **选中与勾选**：导航当前项、列表选中项、勾选的工具按钮使用 `accentSoft` 填充；复选框指示器勾选时使用 `accent` 填充，对勾按 `onAccent` 自绘（勾选且禁用时改用次要文本色，见第 4 节）。
- **形状**：圆角半径与平滑度按 `Core::CornerRole` 分档（见第 3 节），QSS 不再写 `border-radius`；可见形状由 `Core::continuousCornerPath` 与 `Gui` 的自绘控件绘制。标注工具栏为 26px 紧凑档（图标 20），节距使用 `kSpacingHairline`(2)；所有工具档的宽度不超过 1536，由 `ToolbarFixture.EveryToolStaysWithinTheCommonScreenWidth` 钉死。
- **按钮**：次级按钮静息为 `controlFill` 填充，悬停 `hover`、按下 `pressed`、禁用 `mutedFill`；主按钮（`:default`）使用 `accent` 填充，悬停 `accentHover`，禁用同样落回 `mutedFill`。静息按钮与卡片底必须有可测量的明度差，否则「导出配置」这类次级按钮只剩一串文字（`ThemeManagerFixture.SecondaryButtonsStayDistinguishableAtRest`）。铺在 `surface` 上的对话框（如 Bug 报告）里这一档差会被压到 1.09:1，此时按钮可开 `Button::setOutlineVisible(true)` 补一圈 1px `borderStrong`，与 `ListWidget`、`SurfaceWidget` 的同名开关同义；设置页分组卡的底是 `mutedFill`，页内的「浏览…」「导出配置…」「恢复默认」等按钮同样开这一档；控制区因此不必靠加重填充抢视觉权重，主次仍由 `:default` 的 `accent` 填充表达（`ThemeManagerFixture.OutlinedButtonsGetAnEdgeInEveryTheme`）。
- **菜单**：字号 9pt（`kMenuTextPointSize`），行高 32（`kMenuItemHeight`），面板内边距 6（`kMenuPanelPadding`），分隔线行高 9（`kMenuSeparatorHeight`）。行内不写 QSS 内边距，所有度量由 `Gui::SquircleStyle` 在 `sizeFromContents` 里给出：左侧 10 起排图标（16px，与文字间距 8）或勾选标记，右侧 10 收尾；快捷键与文字至少隔 24，用次要文本色右对齐；带子菜单的行预留 20 的箭头槽；内容超出屏幕时顶部/底部各留 24 的滚动提示行。分隔线是一条从行左 10 到行右 10 的 `border` 实色横线（高对比度 2px），垂直居中于 9px 行内。高对比度档的悬停项与面板一样加 2px 主色描边。托盘、主窗口「更多」与贴图右键菜单共用这一档。
- **焦点**：输入面使用双环（2px 主色内环、2px 空隙、32% 透明度的 2px 外环），按钮与复选框使用单环，由 `Gui::FocusRingController` 的覆盖层绘制，环的轮廓按目标控件取连续曲率角色。浅色与深色档的标注工具栏不安装焦点环，聚焦边由控件自绘 1px 主色边。高对比度档不安装覆盖层，2px 主色边同样由自绘代码绘制（见第 7 节）。
- **rgba 例外**：滚动条滑块在色板中没有角色，按 rgba 字面量写在 `Gui::ScrollBar` 的 `handleColor()` 中（浅色档 16%/32%、深色档 14%/28% 透明度的中性色）。同解门禁只扫描 `#RRGGBB`，修改时需连同该段注释一并检查。其余线条（勾选框指示器的悬停边、菜单分隔符、工具栏竖线）一律使用实色角色。
- **高对比度档**：不随微明度分层，使用纯黑、纯白、2px 描边与纯黄选区；标注工具栏处将内容尺寸各让 1px，节距与另两档保持同宽，否则一排工具会将宽度顶破 1536。

## 3. 连续曲率圆角

界面与内容的圆角统一按 Figma 的 corner smoothing 构造：每个角依次为一段三次贝塞尔曲线、一段圆弧、再一段三次贝塞尔曲线，直边以零曲率接入，曲率沿角部连续过渡。路径、掩膜与描边均位于 `Core/Geometry/ContinuousCorner`。

- `CornerShape` 包含名义半径与 0–1 平滑度；`CornerRole` 是尺寸分档（见下表），`cornerShapeFor` 返回档位形状，`cornerShapeFor(role, size)` 额外处理 `Handle` 档，取短边一半。
- `cornerPathParameters` 按 Figma 的 `getPathParamsForCorner` 计算 `a/b/c/d/p`、夹取后的半径与圆弧角。默认 `preserveSmoothing = false`：半径先夹到 `budget = min(w, h) / 2`，平滑度再夹到 `budget / r - 1`，角部总占位 `p = min((1 + s) * r, budget)`，圆弧角为 `90° * (1 - s)`。
- `continuousCornerPath` 在矩形内生成闭合路径；`paintContinuousCorner` 的描边按笔宽一半内缩，1px/2px 笔画不越出矩形；`applyCornerMask` 使用 `DestinationIn` 将图片四角清成透明。
- 半径达到半尺寸时，预算夹取会把平滑度压到 0；`Handle` 档因此保持正圆形状（滑块手柄为正圆），不会被强行拉成变形圆角。内容层没有具体控件角色时，按 `cornerShapeForRadius` 取平滑度（≤6 / ≤12 / ≤20 / ≤32 / >32 分别为 0.30 / 0.50 / 0.65 / 0.75 / 0.85）；截图成品、标注圆角矩形与文字底板使用该路径，历史缩略图取 `Thumbnail` 档的平滑度。

角色与使用位置如下：

| 角色 | 名义半径 | 平滑度 | 使用位置 |
| --- | ---: | ---: | --- |
| `Card` | 20 | 0.80 | 设置页阅读面（`Gui::SurfaceWidget`）、关于页品牌底板（`Gui::SurfaceLabel`） |
| `Panel` | 16 | 0.70 | 标注工具栏、录屏控制条、长截图 HUD、菜单面板、列表容器、识别结果文本区、右下角 Toast 卡片 |
| `Control` | 12 | 0.50 | 按钮、行编辑、下拉框、微调框、快捷键显示框、标注行内编辑器、下拉弹层 |
| `Compact` | 8 | 0.35 | 工具按钮、菜单项、列表项与弹层项、工具提示 |
| `Thumbnail` | 6 | 0.30 | 历史缩略图、微调框上下按钮的悬停底 |
| `Indicator` | 5 | 0.25 | 勾选框指示器 |
| `Hairline` | 4 | 0.20 | 滑块槽与已走过段、滚动条手柄 |
| `Handle` | 短边一半 | 0 | 滑块手柄 |
| `ContentTiny` | 3 | 0.20 | 标注工具栏色块、贴图取色读数框 |

自绘职责如下：

- `Gui::SurfaceWidget` / `SurfaceLabel` 绘制具名容器与品牌底板的底和边；`Gui::Button` / `ToolButton`、`LineEdit`、`ComboBox`、`FontComboBox`、`TextEdit`、`ListWidget`、`Menu`、`Slider`、`ScrollBar`、`CheckBox`、`SpinBox` 分别在各自的绘制入口先画形状，再交给基类绘制内容；`Gui::ListView` 与 `ItemDelegate` 负责下拉弹层的面板与项高亮。
- `Gui::FocusRingController` 的覆盖层按目标控件取 `Indicator`、`Compact` 或 `Control` 形状，内外环均由 `continuousCornerPath` 生成。
- `Gui/Theme/ControlPalette` 的 `buttonColors` / `toolButtonColors` / `inputColors` 将状态映射为填充与描边；`Gui::themeBorderWidth` 返回 1px（浅色、深色）或 2px（高对比度）；`Gui::SquircleStyle` 作为代理样式，置空自绘菜单与提示弹层的原生面板，并置空自绘输入类的原生输入面板与边框，避免方形底盖住连续曲率。`Gui::Menu` 的 `paintEvent` 负责面板、描边与阴影，`SquircleStyle` 负责每一项（高亮、图标、勾选、文字、快捷键、子菜单箭头、分隔线）与滚动提示的尺寸和绘制；系统文本控件的标准右键菜单为原生 `QMenu`，面板与悬停高亮仍交给原生风格。

QSS 只保留颜色、排版与透明边框占位：

- 三份样式表均没有 `border-radius`，也不为形状类控件写可见的 `background-color` 或 `border-color`；文字色、选区色、下拉箭头资源、内边距、`min-width` / `min-height` / `margin` / `spacing` 仍保留在样式表中。
- 浅色与深色的按钮、行编辑与下拉框保留 `1px solid transparent`，高对比度档保留 `2px solid transparent` 的边框占位；控件总高按档不变（按钮、输入框与下拉框一律 28，高对比度档一律 30），由 `ThemeManagerFixture.ControlHeightsStayPinnedPerTheme` 钉住。
- 数字框不带边框占位：Qt 6.12 的 `QStyleSheetStyle` 在关闭原生按钮后，会按微调框自身的边框与内边距裁剪内部行编辑，把行编辑收成 1px 宽，导致数值文本存在却无法绘制。因此内容最小高度按 22 写（高对比度档 24），叠加微调框上下各 2px 的自有边框后 sizeHint 量到 26 与 28，落进表单行才是 28 与 30；内部行编辑的规则只给出文字色、透明底与左右 12px 缩进。
- 按钮与输入类的透明底、透明边与内边距只应用于带 `squircle` 属性的自绘类，微调框的内部行编辑只继承透明底；`QMessageBox`、`QInputDialog`、`QColorDialog` 中的原生按钮与 `QLineEdit` / `QComboBox` / `QSpinBox` 保持系统外观。`QToolTip` 规则不能声明任何 `border`，否则样式引擎会自行绘制完提示面板，`SquircleStyle` 收不到 `PE_PanelTipLabel`。
- 菜单与下拉弹层的顶层窗口关闭自动填底并开启透明背景；菜单窗口四周留出 12px 透明边放阴影，面板由 `Gui::Menu::paintEvent` 逐层叠画半透明投影后填充 `surface`、描一圈 `borderStrong`，`SquircleStyle` 自绘菜单项与滚动提示，标准右键菜单（原生 `QMenu`）保留原生面板与悬停高亮。根菜单显示时窗口整体左上移一格阴影，使面板左上角落在调用方请求的坐标上；子菜单只横向让出阴影，纵坐标跟随 Qt 的「首项与父项齐头」位置。面板内边距（`PM_MenuHMargin` / `PM_MenuVMargin`）因此是 `kMenuPanelPadding + menuShadowMargin()`，QMenu 排项与滚动区才都落在面板内侧。下拉弹层由 `Gui::ListView` 在容器底上描一圈 `borderStrong` 微边缘（浅色与深色 1px、高对比度 2px）。提示弹层由 `SquircleStyle` 在 `PE_PanelTipLabel` 上重画面板；`polish` 时为提示窗开启透明底并关闭自动填底，`SH_ToolTip_Mask` 返回 0，原生方形窗口底与掩膜不会切掉连续曲率的角。
- 上述不变量分别由 `StyleSheetsHaveNoBorderRadius`、`SourceHasNoRawShapeWidgetConstruction`、`SourceHasNoRoundedRectDrawingOrInlineRadii`、`TooltipRuleKeepsNoBorderDeclaration`、`InputTransparencyStaysScopedToTheSquircleClasses`、`ButtonRulesStayScopedToTheSquircleClasses`、`MenuRulesStayScopedToTheSquircleMenus` 与 `MenuRuleClearsTheStyleSheetWindowBackground` 钉住。

## 4. 每个窗口的样式与状态

状态命名沿用 Qt 的伪状态语义：`:hover`、`:pressed`、`:focus`、`:disabled`、`:checked`。迁移后，样式表不再为这些状态写形状规则，填充与描边由自绘类按同一套语义取得，子控件只剩尺寸与透明边框占位。

浅色与深色两份 QSS 逐条同构，覆盖同一批选择器：`QPushButton[squircle="true"]` / `QToolButton[squircle="true"]`、`QLineEdit[squircle="true"]` / `QComboBox[squircle="true"]` / `QSpinBox[squircle="true"]`、`QMenu[squircle="true"]`、`QCheckBox`、`QToolTip`、`QListWidget`、`QTextEdit`，以及具名容器 `#appRoot` / `#dialogSurface` / `#hudRoot` / `#AnnotationToolbar` / `#annotationTextEditor` / `#settingsScroll` / `#settingsNav` / `#hotkeyDisplay` / `#annotationColorButton` 与文字角色 `#pageHint` / `#metricValue`，差异仅在色值与占位宽度。不带 `squircle` 属性的原生 `QPushButton` / `QToolButton` / `QMenu` 匹配不到按钮与菜单规则，系统对话框与标准右键菜单按原生外观绘制。滑块与滚动条完全自绘，样式表中没有它们的选择器；`#pageCard` 也不再由样式表铺底。

下文中的悬停、选中与焦点描述默认指浅色与深色两档。高对比度档的样式表覆盖同一批选择器，但只保留颜色、2px 透明占位与文字色；选中与焦点由自绘代码用 2px 主色边表达：导航与列表的选中项、标注工具栏与工具按钮的选中/聚焦、输入类与勾选框指示器的聚焦均为 2px 主色边，快捷键框录制态同理。该档不安装焦点环覆盖层，滑块的焦点反转仍由 `Gui::Slider` 绘制（见第 7 节）。

`#settingsScroll` 是设置页的滚动区，其自身与视口都必须透明，否则卡片 `#pageCard` 四周会多出一圈与主题不符的底色。应用中未使用的控件（`QGroupBox`、`QRadioButton`、`QProgressBar`、`QTabBar`）刻意不写规则，因为无人使用的样式表与无人使用的配置键同样是技术债。`#annotationTextEditor`（标注窗中的多行行内输入框）单独列出一档，不并入 `QTextEdit` 规则：识别结果区的规则带 8px 内边距，而标注输入框的上下内边距必须为零，其高度由代码按行数计算（`AnnotationView::resizeTextEditorToContent` 只补边框与余量），存在上下内边距会裁掉半行。

### 主窗口（设置 / 历史 / 关于入口）

- **类与文件**：`src/Main/MainWindow.cpp`。
- **样式来源**：根 `#appRoot` 由 QSS 铺设窗口底。窗口主体是 `SettingsBrowser`：左侧 `SettingsDirectory`（`surface` 底 + 右侧 1px `border` 竖线，宽 224，紧宽档 176）内放 `SettingsSearchEdit` 与分组目录 `SettingsNavigation`，右侧 `QStackedWidget` 承载 11 页 `SettingsPage`。顶部动作条 `#actionBar` 仅在托盘不可用时出现：顶层动作为 `Gui::Button`，其余条目收在 `Gui::ToolButton`「更多」的 `Gui::Menu` 中，清单取自托盘菜单表。每页由固定标题区（`#pageTitle` 15pt 600、`#pageHint` 次要色说明）与可滚动阅读面 `#settingsScroll` 组成；内容列上限 820，两侧内缩 32（紧宽档 24）。设置内容的分组 `SettingsSection` 画成 `CornerRole::Panel` 圆角卡片（`surface` 底、1px `borderStrong` 边，高对比度 2px 黑边），卡片上方是次要色 600 字重的标题；`SettingsRow` 在卡片内左列标题、右列字段，行间用 `border` 细线分隔（首行不画），复选项只显示右侧自绘指示器，点标题整行可切换。
- **目录层级**：`SettingsNavigation` 是二级分组目录，自绘委托按行绘制。一级分类（常规 / 采集与识别 / 数据）读作分组标题：正文主色、比子项大一档并加粗，左侧是 22px 的展开箭头底座，点标题行任意处切换展开或折叠；子项缩进一档（图标列与文字列），静息用次要色，选中、悬停与按下各自是一枚内缩 8px 的 `CornerRole::Compact` 圆角胶囊（`accentSoft` / `hover` / `pressed`）。当前页所在分组始终保持展开，并以 `accentSoft` 的箭头底座、主色箭头与右侧 6px 圆点标出归属，父级本身不铺整行高亮。高对比度档的选中态保留满宽 2px 主色描边，父级的归属提示改用主色描边箭头底座。键盘上下键只在子项间移动，焦点环由公共覆盖层环绕目录；搜索只按页名与别名过滤，匹配项被选中时自动展开所属分组。

### 托盘右键菜单

- **类与文件**：`src/App/TrayController.cpp`。
- **样式来源**：不设「更多」，全部动作平铺在一层，用分隔线按功能族分组：截屏与拾取（截图 / 整屏截图 / 重复上次选区 / 截取当前窗口 / 滚动长截图 / 清场截图 / 拾取界面元素）、贴图（贴图 / 新建空白画布标注 / 关闭全部贴图 / 收起 · 显示全部贴图 / 取消全部贴图穿透 / 重新贴出 / 下一组贴图 / 贴图组管理）、记录与识别（步骤记录 / 识别文字 / 识别图片文件 / 屏幕取色）、录屏、窗口出口（设置 / 关于智录 / 退出）。常用动作因此留在第一层，不为低频动作把整族推进子菜单。条目、图标名、快捷键键位同居于 `trayMenuEntries()` 一张表，表里的先后即菜单先后，空条目落成一条分隔线；平台能力过滤只作用于 `visibleTrayMenuEntries`。多屏时「整屏截图」就地换成带屏名的子菜单，位置不变。
- **状态**：动作带真实快捷键提示，菜单项图标随主题重新获取。`TrayMenuPlacement` 只服务无托盘时的动作条：`Primary` 摆成常设按钮，其余进动作条的「更多」；托盘菜单不看这一档，一律整条铺出去。
- **面板**：底色与描边只由 `Gui::Menu::paintEvent` 按 `activePalette().surface` / `borderStrong` 自绘，项与分隔线由 `SquircleStyle` 用 `activePalette()` 绘制，不再在 QSS 里写项内边距或分隔线。三份 QSS 的 `QMenu[squircle="true"]` 只声明 `background: none`。不能写成 `transparent`：`QStyleSheetStyle::drawControl(CE_MenuItem)` 认为任何背景（哪怕全透明）都「可画」，会用自己的分支吞掉菜单项与分隔线，`SquircleStyle` 的 `CE_MenuItem` / `CE_MenuScroller` 就收不到绘制请求，行高与占位还在但什么都画不出来。也不能删掉整条规则，否则样式引擎会用自己的调色板铺满整块（那份调色板可能落后当前主题一档），并叠加原生菜单项。

### 标注窗

- **类与文件**：`src/Gui/Annotation/AnnotationWindow.cpp`。
- **样式来源**：画布 `AnnotationView` 自绘底图与图形。画布边界的 2px 主色提示线与八枚抓点（「选择」档，光标距边界 8 像素内才显形）仅显示在屏幕上，不进入成品；工具栏单独计算。
- **状态**：快捷键动作表包含复制、保存、贴图、识别、撤销与重做，不可撤销时按钮为 `:disabled`。普通截图（交互框选、整屏、最近区域）铺满捕获屏成静止选框层：窗口一步不挪，选框在冻屏上移动与缩放（「选择」档框内拖动移动；任意工具在边框 8 像素内拖动缩放，最小 8×8，只在本屏内），压暗区吞掉按下；选框移动时标注跟框，缩放时标注钉在屏幕原位置，松手才换画布并记账；工具栏与信息面板在全屏层里是本窗子控件，只随选框重摆。F5 重抓整屏并换冻屏。圆角预览在选框四角用与交付同一份连续曲率遮罩。长图、空白画布与窗口截图没有冻屏，仍按原位小窗：画布一比一、空白拖动搬窗（溢出时平移）、四边只向内本地裁剪，工具栏与信息面板是独立顶层窗。

### 标注工具栏

- **类与文件**：`src/Gui/Annotation/AnnotationToolbar.cpp`。
- **样式来源**：`Gui::AnnotationToolbar::paintEvent` 按 `CornerRole::Panel` 自绘卡片（`surface` 底，加 `themeBorderWidth` 的 `borderStrong` 微边缘：浅色与深色 1px、高对比度 2px；QSS 只保留同宽透明占位），使用 `kSpacingHairline` 间距与 26px 按钮档（`Gui::ToolButton` 按 `CornerRole::Compact` 自绘，图标 20；所有工具档宽度 ≤1536 由用例钉死）。段与段之间为自绘的 `ToolbarSeparator`（5px 宽，中间 1px `border` 色，两侧各 2px）。字体下拉 `#annotationFontCombo` 关闭可编辑行编辑，自绘族名与 chevron，与同排 `QComboBox` / `QSpinBox` 同高。颜色按钮右下角叠加一枚 6px 自绘 chevron，提示可弹出色板；`kToolbarSliderWidth` = 56，字体下拉上限 120。颜色只占一枚按钮，弹出菜单中才包含 `kAnnotationPaletteColors` 八色块、`RecentColors.h` 的 `kRecentColorCapacity`(6) 最近用色与「自定义颜色…」。最右侧是关闭标注的 `X`，与 `Esc` 走同一条收场路径。
- **状态**：默认为「选择」档（`V`，不落笔；点中已有图形才选中，按住可拖动）。当前工具按钮（`:checked`）使用 `accentSoft` 填充（高对比度档另加 2px 主色边），线宽与字号只走阶梯；颜色按钮上的色块即当前形状的颜色，滚轮落在其上时才调整不透明度；标注窗画布上的无修饰键纵向滚轮优先调当前工具线宽（仅指针在画布内且工具使用线宽时，滚轮向上增大、向下减小、两端夹住，滑块提示实时显示像素读数），`Shift` 横滚、带修饰键、指针在画布外或工具不使用线宽时仍走平移；可见段按当前工具收放（`updateContextVisibility`）。该档不安装焦点环覆盖层（6px 外扩会压到相邻的 26px 按钮），聚焦边由 `buttonColors` / `toolButtonColors` 自绘（浅色与深色 1px、高对比度 2px 主色），尺寸不跳。

### 截图遮罩

- **类与文件**：`src/Gui/Capture/CaptureOverlay.cpp`。
- **样式来源**：自绘。`kCaptureMaskColor` 压暗背景，`kSelectionBorderWidth` + `kAccentColor` 绘制选区框，`kCrosshairColor` 绘制十字虚线，读数使用 `kHintFontSize` / `kHintPadding` 压在 `kCaptureHintBackgroundColor` 上。
- **状态**：光标亮起后放大镜持续跟随（`isMagnifierVisible()`，悬停、拖框、拉手柄三处使用同一判据），读数条显示坐标与颜色，裸按 `C` 轮换颜色写法（仅影响本次）；拖拽过程中另显示尺寸与坐标读数；`Esc` 取消，鼠标拖框松手即交付（键盘创建的选区仍走 `Enter` / 双击）。范围调整在标注窗中完成：普通截图的静止选框层里，选框可整块移动、四边内外缩放，不重抓桌面；长图、空白与窗口小窗仍只向内本地裁剪。该层不添加任何动画。

### 贴图窗口

- **类与文件**：`src/Gui/Pin/PinWindow.cpp`。
- **样式来源**：无边框、置顶。悬停或正在拖动时绘制 1px 主色边框（`kBorderWidth`），被选中时绘制 2px（`kSelectedBorderWidth`），平时为一张不带装饰的干净图像。
- **状态**：支持缩放（滚轮）、旋转、透明度、鼠标穿透与右键菜单；键盘 `R` / `Shift+R` 转正一档，`0` 回到原始比例与角度（统一由 `resetScaleAndRotation()` 出口处理），左键双击关闭当前贴图，`Esc` 关闭。窗口标志为 `Qt::Tool | FramelessWindowHint | WindowStaysOnTopHint`；穿透态下不抢焦点。松手吸附屏边、贴边收起与悬停展开使用 `kSnapSpring`（过阻尼、单调逼近，约 250ms）；拖动与改大小逐帧跟手，按下即停止进行中的弹簧，快速进出时从当前几何重定向，标注期间不收起。

### 截图玻璃包裹层（原图与标注成品共用）

- **类与文件**：`src/Gui/Controls/GlassFrame.h`、`GlassFrame.cpp`；消费方为识别结果窗（`OcrResultWindow`，`GlassFrameWidget`）、美化分享对话框（`ShareDialog`，`GlassImagePreview`）与 Bug 报告对话框（`BugReportDialog`，`GlassImagePreview`）。
- **样式来源**：`paintGlassFrame` 在给定边界内按图片宽高比算出玻璃孔 `glassImageRect`，并在四周等宽（`glassFrameMetrics().band`，随短边 0.55–1.0 缩放）围出整圈玻璃带；外围留 `shadowMargin` 的柔和投影。玻璃带以整幅截图的模糊缩微（`kAmbientSide`，两次滑窗均值）作环境光，叠 `surface` 半透明罩与自上而下的白色高光（深色减弱），外沿走 `borderStrong` 的 `themeBorderWidth` 描边，内沿沿孔边再补一圈细亮线；投影在浅色取 `text`、深色取黑色。图片本体整幅画进玻璃孔，不做圆角裁切也不叠色。
- **状态**：高对比度档关闭高光与柔化投影，玻璃带改为不透明 `hover` 底加 2px 实线描边，保证围合清晰；主题切换时在 `paintEvent` 现取 `activePalette()`，不缓存旧主题颜色。识别行的定位高亮仍取调用方给的主色，坐标为在玻璃孔内的偏移。原图与标注后成品走同一入口，因此四边玻璃、投影与圆角完全一致。回归用例为 `tests/Gui/Controls/TestGlassFrame.cpp`（`TestControlsGlass`）。

### 识别结果窗

- **类与文件**：`src/Gui/Ocr/OcrResultWindow.cpp`。
- **样式来源**：根 `#appRoot` 铺底，`kSpacingLarge` 边距，`kSpacingMedium` 分栏间距；预览区为 `Gui::GlassFrameWidget`，最小尺寸为 `kPreviewMinimumWidth` / `kPreviewMinimumHeight`，原始截图由玻璃包裹层整幅呈现；右侧文本区为 `Gui::TextEdit`，按 `CornerRole::Panel` 自绘底与边。
- **状态**：左侧原图、右侧文本，点击一行即在图上圈出该行；置信度单元格在后端不提供时显示「未提供」，而非 0%；摘要读数启用 tabular figures。

### 录屏控制条

- **类与文件**：`src/Gui/Record/RecordingHud.cpp`。
- **样式来源**：无边框悬浮卡片 `#hudRoot`，面板与边缘由 `RecordingHud::paintEvent` 按 `CornerRole::Panel` 自绘（`surface` 底，加 `themeBorderWidth` 的 `borderStrong` 微边缘：浅色与深色 1px、高对比度 2px；QSS 只保留透明占位）。按钮使用 `Gui::Button` 的 `CornerRole::Control`；`kHudEdgeGap` 控制屏幕边距，`kSpacingSmall` / `kSpacingTiny` 控制内间距，`kCountdownFontPointSize` 控制倒计时字号。
- **状态**：倒计时 → 录制中 → 暂停 → 停止；按钮可用状态随服务状态切换；时长单元格为 `#metricValue`（13pt 半粗，加等宽数字，秒数跳动不改变宽度）；控制条本身不添加动画。

### 取色器

- **类与文件**：`src/Gui/Pick/ColorPickerOverlay.cpp`。
- **样式来源**：自绘放大镜。`kMagnifierSampleEdge` / `kMagnifierViewEdge` 控制取样与显示格数，`kMagnifierPenWidth` 控制边框，`kInfoStripHeight` 控制信息条。
- **状态**：逐像素网格与十字线；颜色格式按 `Pick` 的词表切换；取色时按物理像素取样再折算；HEX/RGB 读数启用 tabular figures。

### Toast 通知

- **类与文件**：`src/Gui/Controls/Toast.cpp`。
- **样式来源**：文字色与图标描边仍由色板角色现算（`palette.success` / `danger` / `secondaryText`；`success` 与 `danger` 不进入 QSS，用例按消费方名单核对）。气泡由 `Toast::Bubble::paintEvent` 使用 `CornerRole::Panel` 自绘圆角卡（16px、平滑度 0.70），填充 `surface`、描边 `borderStrong`、宽度取 `themeBorderWidth`（浅色与深色 1px、高对比度 2px），顶层窗透明背景，四角外不铺系统底。语义色只落在左侧 16px 图标上，正文与标题取正文色，脚注取次要色，标题另取 600 字重（`QLabel#toastTitle`）；卡片型另有标题行与右上角 24px 关闭按钮。
- **状态**：分为 Information / Success / Danger 三类。紧凑提示 3 秒、卡片 5 秒后自动收起；光标停在气泡上暂停计时，移出后按剩余时间继续。入场为 0→1 淡入并从下方 8px 上移 160ms（OutCubic），出场为向下 4px 淡出 100ms（InCubic）；系统关闭动画时直接到位。新提示顶掉旧提示时先停掉上一段动效再换内容；卡片可点关闭按钮收起。显示时会向读屏发一条公告（错误 Assertive、其余 Polite），气泡的可访问描述带完整文字；主题切换时可见气泡即时换底与换图标色。

### 复选框（设置页全部勾选项）

- **类与文件**：`src/Gui/Controls/CheckBox.cpp` 与 QSS 的 `QCheckBox::indicator`。
- **样式来源**：指示器由 `Gui::CheckBox::paintEvent` 按 `CornerRole::Indicator`（5px/0.25）自绘：静息 `controlFill`，悬停 `hover` 加 1px `borderStrong` 边，勾选 `accent` 填充，禁用 `mutedFill`；高对比度档一律 2px 边（焦点、勾选与悬停取 `accent`，静息与禁用取 `borderStrong`）。对勾在同一处自绘：启用时取 `onAccent`，勾选且禁用时取 `secondaryText`（禁用指示器底已落 `mutedFill`，白色对勾不可见）；QSS 只保留 18px 的 `::indicator` 尺寸与同宽透明边框占位。
- **状态**：启用且勾选时从 0.55 弹性到 1.0（`kPopSpring`，约 450ms，过冲约 19.5%），取消勾选不弹；三档启用态的勾均取 `onAccent`（高对比度档为蓝底白勾，与另两档使用同一套取色）；勾选且禁用时勾取 `secondaryText`，不播放弹簧（控件本来就没有可操作的确认）；减少动效时直接到 1.0。

### 焦点态（所有可聚焦控件）

- **类与文件**：`src/Gui/Controls/FocusRing.cpp`。
- **样式来源**：`FocusRingController` 作为应用事件过滤器，首次聚焦时创建覆盖层；宿主为能装下目标矩形外扩 6px 的最近祖先，几何按宿主坐标系计算；内外两环均由 `continuousCornerPath` 生成，形状按目标控件取 `Indicator`（复选框）、`Compact`（工具按钮）或 `Control`（其余）。
- **状态**：输入框（`QLineEdit`、`QComboBox`、`QSpinBox`、标注行内 `QTextEdit`、`HotkeyEdit`）使用双环；按钮、工具按钮与复选框使用单环（复选框的环套在 indicator 上）；可编辑下拉框与微调框内部的行编辑映射回外层；只读、禁用与标注工具栏内的控件不安装；滑块走手柄反转（见第 7 节）；高对比度档不安装覆盖层，焦点边由控件自绘 2px 主色；切换到高对比度档时立即撤环，切回时为当前焦点补环。

### 快捷键输入框

- **类与文件**：`src/Gui/Controls/HotkeyEdit.cpp`。
- **样式来源**：显示框为 `Gui::SurfaceLabel`，按 `CornerRole::Control` 自绘底与边：静息 `controlFill` 加 `borderStrong` 边（浅色与深色 1px、高对比度 2px），录制态 `accentSoft` 加主色边（宽度取 `themeBorderWidth`），禁用 `mutedFill` 加弱一档 `border`。QSS 只保留文字色、内边距、最小高度与同宽透明边框占位。
- **状态**：闲置态显示已保存的组合，悬浮说明写明「点击这一格后按下组合键即可替换，按 Esc 取消」；进入录制态后换成「请按下快捷键（Esc 取消）」的提示。

### 数字输入框

- **类与文件**：`src/Gui/Controls/SpinBox.cpp`。
- **样式来源**：继承 `QSpinBox`，面板按 `CornerRole::Control` 自绘；关闭原生上下按钮，右边缘叠加两枚自绘 chevron，悬停底取 `QPalette::AlternateBase`（即 `mutedFill`），并按 `CornerRole::Thumbnail`（6px/0.30）自绘。
- **状态**：点击加/减，范围、后缀与 `不限` 等语义仍由 `QSpinBox` 负责；键盘上下键照常可用；数值启用 tabular figures。

### 历史列表

- **类与文件**：`src/Gui/History/HistoryView.cpp`。
- **样式来源**：缩略图边长为 `kThumbnailEdge`（96），圆角 `kThumbnailCornerRadius`（6）由 `Core::makeThumbnail` 按 `CornerRole::Thumbnail`（6px/0.30）掩膜；列表容器为 `Gui::ListWidget`，按 `CornerRole::Panel` 自绘底与边；列表项与导航共用 `ItemDelegate` 的 `Compact` 档高亮。
- **状态**：顶部第一行是搜索框（按文件名、类别或日期）与类别筛选下拉框，第二行是五枚动作按钮；两行分开是因为挤在一行时本页最小宽要 715，设置窗收到最小宽也放不下，横向滚动条又关着，最右一枚会被窗口右缘切掉。顺序固定为时间倒序；保留策略位于「通用」页的两格设置中，该页不重复显示读数。「删除」与「清空列表」是页内仅有的两个不可逆动作，走 `Button::setDestructive` 的危险档，与重新贴图、重新识别、打开所在目录三枚分开。缩略图无法读取时显示类别图标（`Record` / `CaptureRegion`），不留空白方块；时间与尺寸读数启用 tabular figures。

### 记忆库

- **类与文件**：`src/Gui/Memory/MemoryView.cpp`。
- **样式来源**：卡片列表为 `Gui::ListWidget` 的 IconMode：格宽 220、格高 200、缩略图 96，两行卡片文字（OCR 摘要与应用/标题/时间/尺寸）；重复组头使用 DemiBold，且与列表正文同字号；空态与统计行取 `secondaryText`。
- **状态**：顶部为搜索、应用/时间筛选、合并开关与导入；动作排每项一枚图标（Power、RebuildIndex、Import、Pin、OpenFile、Folder、Ocr、Delete、Refresh、Block、Eraser），同一排不重复；页脚「排除应用…」「清空索引」使用 Block/Eraser；切换主题时图标层按名称重新获取。

### 取色对话框

- **类与文件**：`src/Gui/Color/ColorDialog.cpp`、`ColorField.cpp`、`ColorSwatchGrid.cpp`。
- **样式来源**：根对象名 `#dialogSurface`，QSS 铺设 `surface`。左为自绘色域 `ColorField`（232×160：饱和度×明度方块 + 右侧 16px 竖直色相条，`CornerRole::ContentTiny` 圆角，焦点边自绘，高对比度档 2px `accent`）；右为 `QFormLayout` 的 HSV 与 RGB 六个 `SpinBox`（宽 72，标签 `AlignLeft | AlignVCenter`）与一行十六进制 `LineEdit`。色格 `ColorSwatchGrid` 固定八列、格 24×24、间距 `kSpacingSmall`，悬停 `accent` 边、当前色 `accent` 2px 圈、键盘焦点 `text` 2px 圈。
- **按钮层次**：「确定」为主操作，`setDefault(true)` 走 `accent` 填充；「屏幕取色」「加入色板」「取消」为次级，铺 `controlFill` 并开 `setOutlineVisible(true)`。
- **状态**：色域、六个数值框与十六进制框双向同步；十六进制只在回车或离焦时解析，认不出退回当前色的写法；「加入色板」写 `kAnnotationPalette`（≤16、按值去重），满 16 格置灰；「屏幕取色」开 `ColorPickerOverlay` 全屏遮罩，选定后回填本对话框而不直接收场。

### 报告对话框（Bug 报告）

- **类与文件**：`src/Gui/BugReport/BugReportDialog.cpp`。
- **样式来源**：根对象名 `#dialogSurface`，QSS 铺设 `surface`。右侧五字段（标题 + 四个多行框）走 `QFormLayout` 的 `AllNonFixedFieldsGrow`，左缘与右缘由表单列宽统一，不按各自 `sizeHint` 收窄；标签列统一 `AlignLeft | AlignVCenter`，短标签不贴字段右缘、整列不歪。
- **按钮层次**：「复制报告」是主操作，`setDefault(true)` 走 `accent` 填充；「调整打码…」「保存报告…」「关闭」为次级，铺 `controlFill` 并开 `setOutlineVisible(true)` 保留 1px 边界，避免控制区在浅灰底上只剩文字。
- **预览**：`#bugReportPreviewImage` 为 `Gui::GlassImagePreview`，显示的报告截图副本（含自动打码）整幅落在与识别结果窗相同的玻璃包裹层内；`ShareDialog` 的美化预览同理。

### 多选清单对话框（隐私审核、排除应用）

- **类与文件**：`src/Gui/Privacy/PrivacyReviewDialog.cpp`、`src/Gui/Memory/MemoryExcludeDialog.cpp`。
- **样式来源**：根对象名 `#dialogSurface`，QSS 铺设 `surface`；清单为 `Gui::ListWidget`，且 `setOutlineVisible(true)`（浅色与深色 1px `borderStrong`、高对比度 2px）。对话框底与清单同色后，圆角外不会露出异色缺口，1px 边负责保留清单边界。
- **状态**：隐私审核逐项勾选，支持全选/取消全选与选择打码方式；排除应用列出应用与已排除项，可新增进程，保存前按索引条数确认。

## 5. 深浅主题对照

共三档：浅色、深色与高对比度。浅色与深色的语义角色取自本地参考前端的令牌色板，透明叠色按各档表面底合成为不透明 RGB，表面统一使用实色。`Gui/Theme/ThemeKind` 另有 System，解算为前两者之一，解算失败时兜底到浅色。浅色与深色是同一套微明度阶梯的两侧，高对比度档是本仓库自定义的无障碍契约档，色值保持原样。

逐角色对照如下，十六进制以 `DesignTokens.h` 为准：

| 角色 | 浅色 | 深色 | 高对比度 | 用途 |
| --- | --- | --- | --- | --- |
| windowBackground | `#F6F8F7` | `#121517` | 纯白 | 窗口底（比卡片略深，由边框与明度差划出圆角） |
| surface | `#FBFCFC` | `#1B1F21` | 纯白 | 卡片、弹层 |
| controlFill | `#FEFEFE` | `#24282A` | 纯白 | 按钮、输入框、勾选框方框的静息填充；也用作关于页品牌底板，比深色卡片亮一档 |
| hover | `#F2F3F3` | `#262A2C` | `#E0E0E0` | 中性悬停底 |
| pressed | `#ECEDEE` | `#2D3133` | `#C8C8C8` | 中性按下底 |
| mutedFill | `#EEF2F1` | `#15181A` | 纯白（该档不靠底色分层次） | 禁用底、只读底、滑块槽底、微调框上下按钮的悬停底 |
| text | `#101418` | `#EEF2F1` | 纯黑 | 正文 |
| secondaryText | `#465156`（对窗口底 7.66:1、对卡片底 7.94:1、对静默底 7.23:1） | `#B0BABD` | 纯黑（刻意不比正文弱） | 说明行、占位与禁用文字；三档均达到 7:1（AAA），因为承载的是「改了要不要重启」这类关键信息 |
| border | `#EAECEC` | `#2B2F31` | 纯黑 + 2px（该档反过来要求使用纯黑） | 分隔线：菜单分隔符、工具栏竖线、滑块槽描边；不做容器描边 |
| borderStrong | `#E4E7E7` | `#323537` | 纯黑 + 2px | 浮层微边缘（菜单、提示、下拉弹层、控制条、标注工具栏、Toast）、输入类静息描边与高对比度档的控件描边 |
| accent | `#236DE9` | `#4C8DFF` | `#0B57D0` | 焦点环、主按钮、勾选与滑块的强调色（深色档更亮，以压住深底） |
| onAccent | `#FFFFFF` | `#101418` | 纯白 | 压在主色上的文字与自绘对勾；深色档主色偏亮，配深色文字才达到 AA |
| selection | `#E5EEFA` | `#233145` | 纯黄（纯黑正文压上去仍保持最强对比） | 文本选区 |
| icon | `#1A1A19` | `#8D979A` | `#0B0B0A` | SVG `currentColor` 的替换色 |
| success / danger | `#367514` / `#C8322A` | `#9BE35A` / `#FF5A50` | `#006400` / `#B00000` | Toast 与状态色（不进入样式表） |
| accentHover / accentSoft | `#1D61D5` / `#E5EEFA` | `#3D7FF2` / `#233145` | `#08449E` / `#D6E4FB` | 主按钮悬停；导航当前项与勾选的工具按钮 |

浅色与深色中不出现不透明纯黑；半透明色只出现在截图遮罩（`kCaptureMaskColor`、`kCaptureHintBackgroundColor` 与 `kCrosshairColor`，这三支为固定值，不随主题更换）与滚动条滑块。滑块的 rgba 已移入 `Gui::ScrollBar`（浅色档半透明黑、深色档半透明白），样式表中不再包含 rgba；`LightAndDarkSheetsUseNoOpaqueBlack` 只扫描样式表中的不透明纯黑。

对比要求由用例计算：`ThemeManagerFixture` 中的 `contrastRatio` 逐角色核对 WCAG。正文压在本档窗口底与卡片底上须 ≥4.5（AA），**次要文本三档均须 ≥7.0（AAA）**（说明行与正文同字号，弱化只能依靠颜色），焦点环/主按钮描边与图标色须 ≥3.0（非文本对比）；图标还要压得住它实际所在的选中底 `accentSoft`、悬停底 `hover` 与按下底 `pressed`，同样须 ≥3.0（浅色档图标因此用深色 `#1A1A19`，灰调 `#7E888C` 在这些底上会退到 3:1 附近）。选区上的正文与主按钮上的文字须 ≥4.5。状态色另行核对：次要文本压在 `hover` / `pressed` / `mutedFill` / `controlFill` 上须 ≥4.5，正文与主色描边压在 `accentSoft` 上分别须 ≥4.5 与 ≥3.0（选中项的底与其强调色不得混为一片），主按钮悬停时 `onAccent` 须 ≥4.5。高对比度档另加要求：正文对窗口底、次要文本对卡片底、选区上的正文均须 ≥7.0（AAA 级）。

「截图对比」给出的是可复现的做法与一条渲染判据，而不是静态图片：

- **人工核对**：在设置 → 主题中三档各切换一次（切换即时生效），在每档下查看主窗口、标注工具栏、截图遮罩与 Toast 四处；色值差异以上表为准。
- **机器判据**：`ThemeManagerFixture.WidgetsRenderThePaletteSurfacePerTheme` 使用 `Gui::SurfaceWidget` 创建一张 `#pageCard`，按当前档渲染为位图并取中部像素，断言浅色画出 `kLightPalette.surface`、深色画出 `kDarkPalette.surface`，且两档像素不同。卡片本身就是 `surface` 角色；按钮平时为 `controlFill`，用其取中部像素测到的是另一档角色。将自绘底改回写死色或档位未对齐时，两条断言会失败。该判据替代「肉眼看截图」的意义在于：文本比对全部通过而界面仍是原生灰这类问题，只有实际绘制出来才能发现。

## 6. 高 DPI 与多屏适配

- **抓帧形状**：物理像素存于 `QImage`，倍比存于 `Base::CapturedImage.devicePixelRatio` 与 `logicalSize`。`src/Plugins/CaptureSources/QScreenCaptureSource.cpp` 刻意将 `QImage` 自身的倍比标记为 1.0，避免同一事实存在两处读数。
- **逻辑到物理的唯一换算**：`ScreenUtils::toPhysicalRect` 对左上角向下取整、对右下角向上取整，保证裁出的框不丢边；倍比 ≤0 时直接拒绝，并给出「dpr 不该由调用方自己猜」的中文原因。
- **标注倍比实时计算**：`AnnotationEngine` 使用「物理宽 ÷ 逻辑宽」得到 `pixelScale`，不读取屏幕的 `devicePixelRatio`；用户缩放窗口后，两者才是同一笔账。屏显与导出共用这套算法，否则马赛克会在一个位置显示、在另一个位置保存。
- **导出带倍比**：`exportImage()` 在 `pixelScale != 1.0` 时将倍比标记回图像，贴图开窗时据此反推逻辑尺寸（`PinWindow` 构造中的 `m_logicalSize`）。该环节一旦丢失，150% 屏幕上截取的图像会被打开为放大 1.5 倍的窗口；判据位于跨模块集成入口 `tests/Main/TestModuleFlow.cpp`。
- **贴图坐标**：窗口位置为全局逻辑坐标（截取何处即贴到何处，回到上一次选区的左上角），尺寸由 `windowSizeFor(逻辑尺寸, 缩放)` 得出；旋转后的外接框另行计算（`PinTransform`）。
- **多显示器**：抓帧与取色均按屏幕名进行（空屏幕名表示「光标所在屏幕」），屏幕消失或几何无效时返回 `ScreenUnavailable` 并指明是哪块屏幕，不静默退回主屏。
- **录屏光标高亮**：半径 `kCursorHighlightRadius` 按逻辑像素给出，乘以缩放因子得到物理半径，200% 屏幕上圈的视觉大小与 100% 屏幕一致；主圈 `kCursorHighlightColor` 使用主色，衬圈 `kCursorHighlightHaloColor` 为半透明白色，压在深色画面上才可见。
- **焦点环覆盖层不做 DPR 换算**：它是普通子控件，几何（目标矩形外扩 6px）与两环的 2px 笔宽均按逻辑像素给出，由 Qt 按控件所在屏幕的 `devicePixelRatio` 折算为物理像素。若自行再乘一次倍比，6px 外扩在 150% 屏幕上会变成 9 逻辑像素，收缩时与目标对不上。覆盖层也不读取屏幕倍比做缓存，窗口拖到另一块屏幕后，下一次重绘即按新屏幕的倍比绘制。
- **焦点环覆盖层的坐标系**：目标控件与宿主之间可能隔着零边距的行容器。覆盖层先将目标矩形 `mapTo(宿主, ...)`，再作为宿主的子控件按宿主坐标 `setGeometry`；绘制时再将几何平移回覆盖层本地坐标。因此环随内容一起滚动（滚动区中宿主是内容祖先而非视口），目标或其所在零边距行移动、缩放时，覆盖层随之重定位。
- **界面缩放不在代码中覆盖**：本仓库不调用 `QApplication::setAttribute` 一类的高 DPI 开关，Qt 6 默认按系统缩放运行，每块屏幕按各自的 `devicePixelRatio` 报告几何。离屏读数环境使用 Qt 的 offscreen 平台插件。
- **倍比结论的验证条件**：本节中的倍比结论均在 dpr 1.0 的屏幕上叠加合成倍比验证得出。几何与像素的换算按 `devicePixelRatio` 的分母判断，用例将 1.5、2.0 这类倍比直接传入被测函数（`windowSizeFor`、裁框与高亮半径等），因此「200% 屏幕上圈的视觉大小与 100% 一致」描述的是算法形状。本机仅有一块 dpr 1.0 的屏幕，非整数缩放（125%/150%）下系统如何合成、字体 Hinting 与 1px 边框是否会落进半个像素，均未在真实屏幕上验证；这需要一块实际缩放的屏幕，仅靠修改设置无法构造该现场。
- **排版使用点值而非样式表 px**：`TextRole` 的三档均使用 `QFont::setPointSize`，Qt 按逻辑 DPI 换算，200% 缩放的屏幕上字号随系统一起放大。样式表中的 `font-size: Npx` 不随 DPI 缩放，因此当前版本将颜色交给语义色板与自绘代码、将度量保留在 QSS、将字号交给 `applyTextRole`（用例 `Style.SourceConventions` 不覆盖这一条，依靠的是「QSS 中没有 font-size」这一形状；若要添加字号，须补充一份点值映射，不可退回 px）。
- **表单行距 8px 同样服务于高 DPI**：6px 外扩的焦点环在 125% 屏幕上按逻辑像素计算仍为 6px，行距为 8px 时，环落在相邻两行之间的空隙中，不会被下一个控件压住；标注工具栏的 2px 紧凑档是例外，该档不安装覆盖层。

换主题要当场生效，以下四项须各自跟上：

- 样式表整片更换（Qt 会重新抛光）。
- `QPalette` 落到应用，并且逐个控件重设。`QApplication::setPalette` 只规定之后新建控件的用色，已创建的标签会停留在旧档颜色上；实测深色档下等于看不见字，判据为 `ExistingWidgetsRepaintWithTheNewThemeText`。
- 文字角色与等宽数字按新档重放（`reapplyTextRole` / `reapplyTabularFigures`）。
- 图标按名称重新获取。`QIcon` 是取色时刻的快照，`IconProvider::applyIcon` 将名称记录在控件上，`refreshIcons` 在换档时重新获取，判据为 `AppliedIconsReResolveAfterTheTintChanges` 与 `IconsReResolveWhenTheThemeChangesLive`。

托盘在 `themeChanged` 时重新执行一次 `install()`；焦点环控制器在同一条通知上更换颜色，并在从高对比度档切回时为当前焦点补一个环。

## 7. 键盘与可访问性

- **键盘路径**：每个动作都有键盘路径。全局热键见 README 的热键表；界面内的 `Enter` / `Esc` / `Tab` 顺序由焦点可见性与控件顺序体现，`QPushButton[squircle="true"]:default` 为主操作单独配色。
- **焦点可见性**（硬性要求，分三档落地）：
  - 浅色与深色：输入面（行编辑、下拉框、微调框、标注行内编辑器、快捷键框）使用双环，即贴控件边缘的 2px 主色内环、2px 空隙、位于 4–6px 处且透明度 32% 的 2px 外环；按钮、工具按钮与复选框使用单环，复选框的环套在 indicator 上而不是整行文字。环由 `FocusRingController` 的透明覆盖层自绘，像素判据位于 `tests/Gui/Controls/TestFocusRing.cpp`。
  - 高对比度：不安装覆盖层，2px 主色焦点边由 `inputColors`、按钮族与 `CheckBox` 自绘，滑块走手柄反转（2px 正文色圈）；样式表只保留同宽透明占位，`ThemeManagerFixture` 核对 `2PX SOLID` 占位仍在，可见边不再由 QSS 绘制。
  - 标注工具栏（浅色与深色）：26px 紧凑档不安装 6px 外扩的环，聚焦边由 `buttonColors` / `toolButtonColors` 自绘（浅色与深色 1px、高对比度 2px 主色），尺寸不跳。
- **双环不使用 QSS `outline`**：`outline` 只在 `PE_FrameFocusRect` 分支中落笔，`QLineEdit` 不走该路径；三份样式表均不含 `:focus` 规则（`AllSheetsDropTheControlLevelFocusOutlines` 逐档检查）。标注工具栏与高对比度档的焦点边由自绘代码绘制，样式表只保留 `1px` / `2px` 透明占位。
- **滑块完全自绘**：槽、已走过段与手柄均由 `Gui::Slider` 绘制，焦点反转（底色芯加正文色圈）在同一处完成，不依赖 QSS 的 `::handle`；三份样式表均没有滑块规则。判据为 `CheckboxAndSliderShowAKeyboardFocusRing` 中统计手柄矩形内的主色像素。
- **动效白名单**：仅 Toast 的滑入淡出、设置页复选框的对勾、贴图的松手吸附与贴边收展三处存在动画；截图选框、标注画布与工具栏、录屏控制条、焦点环一律不动画。系统「显示动画」关闭时（Windows 的 `SPI_GETCLIENTAREAANIMATION`，入口为 `Platform::animationsEnabled`，在 `Main::Application` 启动时读取一次），Toast 直接显示，弹簧直接到终值，复选框直接绘制到 1.0。非 Windows 平台或查询失败时按「允许动画」处理，不将取不到值视为用户关闭了动画。测试通过 `setAnimationsEnabledForTesting` 注入，不依赖运行测试机器的设置。
- **无障碍名称**：每个可操作控件都必须写 `accessibleName`。仅有按钮文本不算，图标按钮、滚动区与可聚焦文本同样必须填写。`EveryInteractiveControlInTheMainWindowHasAnAccessibleName` 扫描整棵控件树；Tab 序由 `TabWalkVisitsVisibleNamedControlsWithoutTraps` 逐页检查：焦点每一步都切换，落点可见且有名称，每页至少四个落点后绕回起点。焦点环覆盖层自身无焦点策略、无无障碍名称（`setAccessibleName` 为空），不接收鼠标事件。
- **图标来源与画法规格**：图标统一取自 Lucide 的线性字形（24 视框、2px 圆头描边、`stroke="currentColor"`、`fill="none"`），颜色一律由 `IconProvider` 按主题注入。用例 `IconProviderFixture` 统计实际绘制的像素，而非文件名。整套图标的画法规格如下：
  - **网格与安全区**：24 视框、2px 描边；墨迹外接框中心与几何中心相差不超过 2 格。判据为 `BundledIconsStayInsideTheSafeZoneAtEveryDevicePixelRatio` 与 `BundledIconsSitNearTheOpticalCenter`。
  - **源码约束**：源码中只允许 `stroke="currentColor"` 与 `stroke-width="2"`，须声明 `fill="none"`，不得出现写死的色值。判据为 `BundledSourcesFollowTheSvgContract` 与 `BundledSourcesKeepOneStrokeStyleAndThemeColorsOnly`。
  - **族内共用几何**：截图族与录屏族的选区、窗口、全屏三组源码逐字一致，修改家族时只改一处。判据为 `CaptureAndRecordFamiliesShareFrameGeometry`。
  - **高 DPI 渲染边界**：必须显式提供逻辑边界 `render(painter, QRectF{0,0,size,size})`。不带边界的 `render()` 会将 viewBox 按物理像素铺满画家视口，再叠加一次位图缩放比；dpr=2 实测绘制成两倍大且右下半被裁（修复同批完成，判据钉住 2×/3× 两档）。
  - **尺寸阶梯**：共八档，16/16/24/32/48/64/96/128（16 一档由小图标与紧凑控件共用）。96 用于历史列表类别图标，48/64/128 为同族大尺寸输出；导航、动作条与标注工具栏取 16 一档，对话框大图取 24。`QIcon` 备齐八档，并按已连接屏幕的实际倍率（含 1.25/1.5/1.75）生成副本。判据为 `EveryBundledIconPaintsAtEveryLadderSize`、`FractionalScreenRatiosGetExactPixmaps` 与 `HistoryLadderIncludesNinetySix`。
   - **品牌图**：位于 `src/Gui/Resources/Brand/`，包含 `#151515` 砖、`#F5F5F3` C 框与 `#5BE37A` 录点；应用图标提供八档原生 PNG，`.ico` 包含七档（512 单独保留）。品牌图走固定色入口，不参与 `currentColor` 替换，不随主题色板换色。关于页的 64px 品牌图垫在 `controlFill` 的圆角底板上：深色档的卡片 `#1B1F21` 比砖底亮一档，底板再亮一档到 `#24282A`，底板与砖形都能分辨。判据为 `BrandIconAssetTest`、`BrandPixmapKeepsNativeSizesAndIgnoresTheTint`、`BrandIconExposesTheEightNativeSizes`、`BrandIconAndNavMetricsAreWired`、`AboutBrandTileKeepsItsLayerOnTheDarkCard` 与 `CategoryFallbackIconCarriesNinetySix`。
  - **命名**：`App` / `AppIcon` 不再属于界面图标集；`Tray` 保留给录制 HUD 的「最小化到托盘」。

## 图标来源署名

界面图标几何取自 Lucide（lucide-static 0.462.0，ISC 许可），按本仓库契约归一为 24 视框、2px 圆头描边与 `currentColor` 单色；署名与许可原文见 <https://lucide.dev/license>。

## 文案体例

界面文案一律使用正式书面语，不出现口语、感叹号与表情符号；按钮使用动宾短语且不加句号；说明与错误按「原因 + 下一步」书写。术语表如下，新增文案必须沿用：

| 术语 | 含义 | 不使用 |
| --- | --- | --- |
| 截图 | 一次捕获的静态图像 | 截屏图片、抓图 |
| 整屏截图 / 选区截图 / 窗口截图 | 三种截图范围 | 全屏截图、区域截图 |
| 标注 | 在截图上绘制与编辑 | 编辑图片、画图 |
| 贴图 | 固定在桌面上的截图 | 钉图、置顶图 |
| 回溯 | 从缓冲区取回过去的帧 | 回放、时光机 |
| 文字识别 | OCR 功能 | OCR 识别、识图 |
| 记忆库 | 本机截图索引 | 记忆功能、数据库 |
| 设置 | 配置界面 | 选项、首选项 |

门禁 `Style.CopyStyle` 扫描翻译目录中的全部界面原文：命中口语词表、感叹号、重复标点、表情符号，或非拼接用途的首尾留白即失败；译文完整度由 `Style.TranslationCatalog` 把关。
