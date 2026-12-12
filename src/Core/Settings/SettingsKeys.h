/**
 * @file SettingsKeys.h
 * @brief 设置键名的常量表：每个键只在有真实消费方时才登记在这里
 * @author Gyanis
 * @date 2026-10-09
 * @version 0.0.1
 * @copyright Copyright (c) . All rights reserved.
 */

#pragma once

#include <string_view>

namespace GyanisScribe::Core
{

    /// 截图的全局热键文本，例如 Ctrl+Alt+A
    inline constexpr std::string_view kHotkeyCapture = "Hotkey/Capture";

    /// 录屏的全局热键文本，例如 Ctrl+Alt+R
    inline constexpr std::string_view kHotkeyRecord = "Hotkey/Record";

    /// OCR 的全局热键文本，例如 Ctrl+Alt+O
    inline constexpr std::string_view kHotkeyOcr = "Hotkey/Ocr";

    /// 屏幕取色的全局热键
    inline constexpr std::string_view kHotkeyPick = "Hotkey/Pick";

    /// 滚动长截图的全局热键
    inline constexpr std::string_view kHotkeyCaptureLong = "Hotkey/CaptureLong";

    /// 收起/摆回全部贴图的全局热键
    inline constexpr std::string_view kHotkeyTogglePins = "Hotkey/TogglePins";

    /// 切到下一组贴图的全局热键
    inline constexpr std::string_view kHotkeyNextPinGroup = "Hotkey/NextPinGroup";

    /// 快速保存的全局热键：截图后直接存成文件并复制，不走「截完之后」那一档
    inline constexpr std::string_view kHotkeyQuickSave = "Hotkey/QuickSave";

    /// 回溯截图的全局热键
    inline constexpr std::string_view kHotkeyRewind = "Hotkey/Rewind";

    /// 步骤记录的全局热键；Ctrl+Alt+R 已是录屏，默认用 Ctrl+Alt+T
    inline constexpr std::string_view kHotkeySteps = "Hotkey/Steps";

    /// 元素拾取的全局热键，默认 Ctrl+Alt+E：E 取 element，与现有默认键都不重复
    inline constexpr std::string_view kHotkeyPickElement = "Hotkey/PickElement";

    /// 清场截图的全局热键，默认 Ctrl+Alt+X：与现有默认键都不重复
    inline constexpr std::string_view kHotkeySceneClear = "Hotkey/SceneClear";

    /**
     * @brief 自定义全局热键那一族（`Hotkey/Custom/<功能标识>`），键名不在这里逐个登记
     * @details 一份词表住在 App/CustomHotkeys.h 的 bindableActions()：可绑的功能、标识与配置键都在那一处算，
     *          这里再逐个列一遍就会出现「加一个功能要改两处」。存的文本是组合（如 Ctrl+Alt+F），空即不绑。
     */
    inline constexpr std::string_view kHotkeyCustomPrefix = "Hotkey/Custom/";

    /**
     * @brief 可换键的界面动作那一族（`Ui/Shortcut/<动作标识>`），键名不在这里逐个登记
     * @details 清册住在 Gui/Controls/AppShortcuts.h 的 appShortcutEntries()：默认按键、中文名与配置键都在那一处算，
     *          这里再逐个列一遍就成了第二份真源。存的文本是一颗星键或一个组合（如 R、Ctrl+Shift+Z），
     *          没填过与填了空串都按默认那颗走。
     */
    inline constexpr std::string_view kAppShortcutPrefix = "Ui/Shortcut/";

    /// 主题档位，取值只能是 Light、Dark、System、HighContrast
    inline constexpr std::string_view kThemeMode = "Theme/Mode";

    /// 界面语言，取值只能是 zh 与 en；en 需要随包的语言包，见 Gui/Theme/Language.h
    inline constexpr std::string_view kUiLanguage = "Gui/Theme/Language";

    /// 主窗口几何（位置与大小），存 QWidget::saveGeometry 载荷的 Base64 文本；坏值按默认尺寸走
    inline constexpr std::string_view kMainWindowGeometry = "Ui/MainWindowGeometry";

    /// 上一次成功截图的选区，文本形如「x,y,width,height」；写方与读方都在 Capture 模块
    inline constexpr std::string_view kCaptureLastRegion = "Capture/LastRegion";

    /// 上一次成功截图所在屏幕的名字，「上次区域」要回到那一块屏上
    inline constexpr std::string_view kCaptureLastScreen = "Capture/LastScreen";

    /**
     * @brief 最近若干次截图的选区历史
     * @details 每条「x,y,width,height,屏名」，段间以 ';' 相连、最近的一条在最前；上限与去重见 Core/Capture/RegionHistory.h。
     *          框选时的 R / Shift+R 在这份历史里循环挑，「重复上次选区」与录屏的「上次选区」取第一条。
     *          上面那两把单值键由同一个写点照写一份（记录 = 历史首条），老读法不受升级影响。
     */
    inline constexpr std::string_view kCaptureRegionHistory = "Capture/RegionHistory";

    /**
     * @brief 框选时锁住的长宽比，形如「16:9」；空串表示没锁
     * @details 遮罩上按 A 把当前选区的比例锁上、再按一次解开；锁着的时候它跨轮次记住
     *          （下次开截图还是这一档），解开就清空——用户明确松开的档不该在下一轮里复活。
     *          读端在 Gui::CaptureService（开遮罩时装进去），写端跟着遮罩的信号落盘。
     */
    inline constexpr std::string_view kCaptureAspectRatio = "Capture/AspectRatio";

    /// 截完之后做什么，取值词表在 App::kCaptureIntentChoices；读端在 AppController，写端在设置的截图页
    inline constexpr std::string_view kCaptureAfterAction = "Capture/AfterAction";

    /// 按下截图后等几秒再开始（0 到 60，0 表示不延时）：用来截菜单、提示这类一碰就没的状态
    inline constexpr std::string_view kCaptureDelaySeconds = "Capture/DelaySeconds";

    /// 截图要不要把鼠标指针画进去，读端在 Gui::CaptureService，写端在设置的截图页；
    /// 只有整屏与区域截图吃这一格，滚动长截图按帧接图，画进去会在长图上留下一串指针
    inline constexpr std::string_view kCaptureIncludeCursor = "Capture/IncludeCursor";

    /// 「没填」那一档取不含指针：区域截图刚松手时指针就在选区里，默认画进去会让成品多出一只箭头
    inline constexpr bool kDefaultCaptureIncludeCursor = false;

    /// 区域截图的成品要不要把四角切圆（读端在 Gui::CaptureService，写端在设置的截图页）；
    /// 只作用在区域这一路：整屏、窗口与滚动长截图的成品形状改起来各有各的意外，不做
    inline constexpr std::string_view kCaptureRoundCorners = "Capture/RoundCorners";

    /// 「圆角截图」没填时的默认档：不切
    inline constexpr bool kDefaultCaptureRoundCorners = false;

    /// 圆角截图的半径，逻辑像素（取值范围与默认档见 `Core/Capture/ScreenUtils.h`）；开关开着才起作用
    inline constexpr std::string_view kCaptureCornerRadius = "Capture/CornerRadius";

    /// 每张截图都顺手存一份进截图目录（不进标注、不弹窗）；默认关，开了之后每次截图都会在盘上留一份
    inline constexpr std::string_view kCaptureAutoSave = "Capture/AutoSave";

    /// 截图完成时响一声系统提示音；默认关
    inline constexpr std::string_view kCaptureSound = "Capture/Sound";

    /// 标注窗旁边要不要浮一块截图信息面板（应用、窗口标题、屏幕与捕获时刻）；默认关，读端在 Gui::AnnotationWindow
    inline constexpr std::string_view kCaptureShowInfoPanel = "Capture/ShowInfoPanel";

    /// 框选期间要不要实时刷新遮罩底图（默认开）；关掉即整屏冻结，可截住菜单与悬停提示。读端在 Gui::CaptureService
    inline constexpr std::string_view kCaptureLivePreview = "Capture/LivePreview";

    /// 「实时取景」没填时的默认档：开
    inline constexpr bool kDefaultCaptureLivePreview = true;

    /// 放大镜视野档：off（只留读数条）、narrow（9×9，默认）、medium（15×15）、wide（21×21）；词表在 Core/Pick/PickGeometry.h
    inline constexpr std::string_view kCaptureMagnifierView = "Capture/MagnifierView";
    /// 「不参与窗口检测的程序」：逗号分隔的可执行文件名（如 `chrome.exe, cmd.exe`），大小写不敏感；留空即谁都不排除。
    /// 读端在 CaptureService::windowCandidates，写端在设置的截图页；解析与比对在 Core/Capture/ScreenUtils.h
    inline constexpr std::string_view kCaptureDetectionExcludes = "Capture/DetectionExcludes";

    /// 遮罩上那几处数字按哪种像素量：dip（逻辑像素，默认）或 px（物理像素）；词表在 Core/Capture/ScreenUtils.h，
    /// 读数、`V` 复制与 `S` 尺寸框三处同读这一格
    inline constexpr std::string_view kCaptureSizeUnit = "Capture/SizeUnit";

    /**
     * @brief 截图成功后起跑的一条外部命令，形如「上传工具 --path "%file%"」；留空即不跑
     * @details `%file%` 换成这一轮落盘的成品路径，没落盘时带它的命令会被拒并说明原因。
     *          读端在 DeliveryCoordinator::runAfterCaptureCommand，写端在设置的截图页；命令行的 --exec 压过这一格。
     */
    inline constexpr std::string_view kCaptureExecCommand = "Capture/ExecCommand";

    /// 回溯缓冲：开启后只把最近一段屏幕画面保存在内存里
    inline constexpr std::string_view kRewindEnabled = "Rewind/Enabled";

    /// 回溯缓冲保留多少秒（5–30）
    inline constexpr std::string_view kRewindBufferSeconds = "Rewind/BufferSeconds";

    /// 回溯缓冲的目标帧率（2–10）
    inline constexpr std::string_view kRewindFrameRate = "Rewind/FrameRate";

    /// 回溯缓冲的排除名单：逗号分隔的可执行文件名，大小写不敏感
    inline constexpr std::string_view kRewindExcludeProcesses = "Rewind/ExcludeProcesses";

    /// 成品出程序（存文件或交剪贴板）时加的装饰，两格独立；默认都关，装饰是「要的时候才有」的东西
    inline constexpr std::string_view kOutputBorder = "Save/OutputBorder";
    inline constexpr std::string_view kOutputShadow = "Save/OutputShadow";

    /// 装饰的三格参数：边框宽与投影宽是物理像素的整数，边框色是一段 #RRGGBB 文本（留空即默认的中灰）。
    /// 区间与默认档住在 Core/Image/OutputDecoration.h，读端是 Core::readOutputDecorationStyle
    inline constexpr std::string_view kOutputBorderWidth = "Save/OutputBorderWidth";
    inline constexpr std::string_view kOutputBorderColor = "Save/OutputBorderColor";
    inline constexpr std::string_view kOutputShadowWidth = "Save/OutputShadowWidth";

    /// 成品图片存成什么格式，取值词表在 Core::kImageFormatChoices；读端在 AppController 与 Pin 的保存那两处
    inline constexpr std::string_view kSaveImageFormat = "Save/ImageFormat";

    /// 有损档（JPG 与 WebP）的质量，取值区间见 Core::kMinimumImageQuality 到 kMaximumImageQuality；
    /// PNG 是无损的，这一格对它没有作用，读端与「保存格式」那两格同处
    inline constexpr std::string_view kSaveImageQuality = "Save/ImageQuality";

    /// 成品文件名的模板，变量为 %date%、%time%、%ms%、%app%、%title%、%monitor%（Base::Paths::parseNameTemplate 校验）；
    /// 留空表示默认档，读端见 Core::nameTemplateOrDefault
    inline constexpr std::string_view kSaveNameTemplate = "Save/NameTemplate";

    /// 贴图保存的默认目录，为空时用系统图片目录下的 GyanisScribe
    inline constexpr std::string_view kPathScreenshot = "Paths/Screenshot";

    /// 录屏成品的默认保存目录
    inline constexpr std::string_view kPathRecording = "Paths/Recording";

    /// 贴图的布局记录（JSON 数组文本），重启后按它恢复摆位、缩放、旋转与透明度
    inline constexpr std::string_view kPinLayout = "Pin/Layout";

    /// 当前显示的是第几个贴图分组（从 1 起），与布局一起读写：重启后回到同一组
    inline constexpr std::string_view kPinActiveGroup = "Pin/ActiveGroup";

    /// 贴图分组的名字（JSON 对象文本，形如 {"2":"参照"}），与布局一起读写：没起过名字时这一格是空的
    inline constexpr std::string_view kPinGroupNames = "Pin/GroupNames";

    /// 分组轮换的顺序（十进制组号的列表，顺序就是切组走的那一圈）；空表即按组号升序，没被点名的组补在末尾
    inline constexpr std::string_view kPinGroupRotationOrder = "Pin/GroupRotationOrder";

    /// 「收起 / 摆回全部贴图」的那一档状态，与布局一起读写：退出时收着一整桌，回来还是收着
    inline constexpr std::string_view kPinAllConcealed = "Pin/AllConcealed";

    /// OCR 语言标签，取值见 Core::supportedOcrLanguageTags()
    inline constexpr std::string_view kOcrLanguage = "Ocr/Language";

    /// PaddleOCR 模型目录（检测模型、识别模型与字表三件都放这里）；为空时按程序目录与应用数据目录下的 ppocr 找
    inline constexpr std::string_view kOcrModelDirectory = "Ocr/ModelDirectory";

    /// 取色复制用的写法：Hex、Rgb、Hsl、Hsv、Hsi 或 Decimal（词表在 Core/Pick/ColorFormat.h）
    inline constexpr std::string_view kPickFormat = "Pick/Format";

    /// HEX 里字母那几位用大写（默认开）；关掉是给粘进 CSS 与某些前端工具用的
    inline constexpr std::string_view kPickHexUppercase = "Pick/HexUppercase";

    /// 最近取过的颜色（#RRGGBB 列表，最新在前，上限见 Core::kPickColorHistoryCapacity）；
    /// 屏幕取色与贴图取色共用这一份，取色遮罩底部的色块行按它摆
    inline constexpr std::string_view kPickRecentColors = "Pick/RecentColors";

    /// 历史最多留多少条，0 表示不限条数
    inline constexpr std::string_view kHistoryMaximumEntries = "History/MaximumEntries";

    /// 历史最久留多少天，0 表示不限时长
    inline constexpr std::string_view kHistoryRetentionDays = "History/RetentionDays";

    /// 没存过文件的截图也进历史：像素另存一份到应用数据目录下的 Unsaved（读端在 AppController::handleCaptured，写端在 Core::archiveUnsavedCapture）
    inline constexpr std::string_view kHistoryKeepUnsaved = "History/KeepUnsaved";

    /// 截图记忆是否为新截图建立索引；默认关，手动打开时视为已完成首次授权
    inline constexpr std::string_view kMemoryEnabled = "Memory/Enabled";

    /// 是否已经问过首次授权；不论用户开启还是暂不，问过之后就为 true
    inline constexpr std::string_view kMemoryConsentAsked = "Memory/ConsentAsked";

    /// 不建立索引的进程名列表，保存时归一为小写并去掉 .exe；空列表表示不排除任何程序
    inline constexpr std::string_view kMemoryExcludeProcesses = "Memory/ExcludeProcesses";

    /// 上一次清理失效索引行的时刻（Unix 秒，字符串）；启动时按它判断一天内不再全表复查
    inline constexpr std::string_view kMemoryLastPruneAt = "Memory/LastPruneAt";

    /// 标注色板的最近使用颜色（#RRGGBB 列表，最新的在前），读写都在 Gui::AnnotationToolbar
    inline constexpr std::string_view kAnnotationRecentColors = "Annotation/RecentColors";

    /**
     * @brief 自定义色板（#RRGGBB 列表，顺序就是色板上从左到右）；留空即内置那八格
     * @details 读端在 Core::annotationPalette（工具栏那一排与设置页共用一份换算），
     *          写端是设置页那一格与工具栏上的拖动重排、加色与去色。上限与坏写法都拒，见 Core/Annotation/AnnotationPalette.h。
     */
    inline constexpr std::string_view kAnnotationPalette = "Annotation/Palette";

    /// 标注的默认线宽，取值必须是 Gui::kAnnotationWidths 里的一档；工具栏起点与持久化都读它
    inline constexpr std::string_view kAnnotationDefaultWidth = "Annotation/DefaultWidth";

    /// 标注的默认字号，取值必须是 Gui::kFontSizes 里的一档
    inline constexpr std::string_view kAnnotationDefaultFontSize = "Annotation/DefaultFontSize";

    /// 「新建空白画布标注」用透明底还是白底（默认白）；读端在 AppController 起那张画布的那一处，写端在设置的标注页
    inline constexpr std::string_view kAnnotationBlankCanvasTransparent = "Annotation/BlankCanvasTransparent";

    /// 新建贴图的默认不透明度（1 到 100 的百分比），读端在 Gui::PinWindow，写端在设置的贴图页
    inline constexpr std::string_view kPinDefaultOpacity = "Pin/DefaultOpacity";

    /// 按住 `Shift` 对齐与贴边收起共用的吸附距离，逻辑像素（区间与默认档见 `Core/Pin/PinTransform.h`）；
    /// 读端在 Gui::PinWindow::edgeSnapDistance，写端在设置的贴图页
    inline constexpr std::string_view kPinEdgeSnapDistance = "Pin/EdgeSnapDistance";

    /// 不许拖边/拖手柄改这张的大小：只关掉改尺寸的落点，整张平移与滚轮缩放都不受影响（默认关）
    inline constexpr std::string_view kPinDisableFrameResize = "Pin/DisableFrameResize";

    /// 录屏的默认帧率（1 到 Core::kMaximumFrameRate），读端在 AppController 造参数那一处，写端在设置的录屏页
    inline constexpr std::string_view kRecordDefaultFrameRate = "Record/DefaultFrameRate";

    /// 录屏输出容器：Mp4 / Gif，取值词表在 Core::kRecordFormatChoices；
    /// 读端在 AppController 造参数那一处，写端在设置的录屏页
    inline constexpr std::string_view kRecordFormat = "Record/Format";

    /// 录屏范围：整屏 / 上次选区 / 当前窗口，取值词表在 Core::kRecordScopeChoices；
    /// 读端在 AppController 造参数那一处，写端在设置的录屏页
    inline constexpr std::string_view kRecordScope = "Record/Scope";

    /// 录屏取声的麦克风那一路（dshow 的稳定标识），空表示不取这一路；
    /// 读端在 AppController 造参数那一处，写端在设置的录屏页
    inline constexpr std::string_view kRecordAudioMicrophone = "Record/AudioMicrophoneDevice";

    /// 录屏取声的系统声音那一路，取值形状与上一项相同
    inline constexpr std::string_view kRecordAudioSystemSound = "Record/AudioSystemSoundDevice";

    /// 录屏是否取麦克风这一路声音（默认开）；关掉只是本轮不带这一路，动不了下面的设备选择；
    /// 读端在 RecordingCoordinator::makeConfig，写端在设置的录屏页与录屏工具栏
    inline constexpr std::string_view kRecordAudioMicrophoneEnabled        = "Record/AudioMicrophoneEnabled";
    inline constexpr bool             kDefaultRecordAudioMicrophoneEnabled = true;

    /// 录屏是否取系统声音这一路（默认开）；关掉只是本轮不带这一路，动不了下面的设备选择；
    /// 读端在 RecordingCoordinator::makeConfig，写端在设置的录屏页与录屏工具栏
    inline constexpr std::string_view kRecordAudioSystemSoundEnabled        = "Record/AudioSystemSoundEnabled";
    inline constexpr bool             kDefaultRecordAudioSystemSoundEnabled = true;

    /// 录屏的画面码率，kbps（0 表示按质量优先，交给编码器的 CRF）；
    /// 读端在 AppController 造参数那一处，写端在设置的录屏页
    inline constexpr std::string_view kRecordVideoBitrate = "Record/VideoBitrateKbps";

    /// 一轮录屏最长多少秒（1 到 Core::kMaximumDurationSeconds，缺省 kDefaultMaximumDurationSeconds）；
    /// 到点自动收尾，读端在 AppController 造参数那一处，写端在设置的录屏页
    inline constexpr std::string_view kRecordMaximumDuration = "Record/MaximumDurationSeconds";

    /// 录屏时是否把光标位置圈在帧上，读端在 AppController 造参数那一处，写端在设置的录屏页
    inline constexpr std::string_view kRecordCursorHighlight = "Record/CursorHighlight";

    /// 开始录屏前的倒计时秒数（0 到 10，0 表示立即开始）；读端在 AppController 起录那一处，写端在设置的录屏页
    inline constexpr std::string_view kRecordCountdownSeconds = "Record/CountdownSeconds";

    /// 钉死的视频编码器名（取值来自 Core::kPreferredVideoEncoders），"Auto" 或空表示逐个探测自动选；
    /// 读端在 AppController 造参数那一处，写端在设置的录屏页，选型规则见 FfmpegVideoEncoders
    inline constexpr std::string_view kRecordVideoEncoder = "Record/VideoEncoder";

    /// 允许单键（字母/数字/标点/方向键与 Esc、Enter 那一类）当全局热键；默认关——单键会把别的程序的打字吞掉。
    /// 读端在 HotkeyEdit 与 HotkeyManager（两处都读同一格），写端在设置的快捷键页
    inline constexpr std::string_view kAllowSimpleGlobalHotkeys = "Hotkey/AllowSimpleGlobalHotkeys";

    /// 编码器下拉里「自动」那一项的取值：与「没填」区分开，用户能显式选回自动
    inline constexpr std::string_view kRecordVideoEncoderAutoToken = "Auto";

    /// 托盘图标上那两下鼠标各做什么，存的是动作标记（词表与默认档在 App/TrayClick.h）；
    /// 读端在 TrayController::trayClicked，写端在设置的通用页
    inline constexpr std::string_view kTrayLeftClick   = "Tray/LeftClick";
    inline constexpr std::string_view kTrayMiddleClick = "Tray/MiddleClick";

    /// 美化分享的自定义模板（JSON 字符串，版本 1）；读端/写端都在 Gui/Share/ShareDialog
    inline constexpr std::string_view kShareTemplates = "Share/Templates";

    /// 上次选用的美化模板 id；缺失或指向已删除模板时回落到 light
    inline constexpr std::string_view kShareLastTemplate = "Share/LastTemplate";

    /// 步骤记录的首次说明是否已同意；同意后不再弹说明，拒绝不落盘
    inline constexpr std::string_view kStepsConsentAccepted = "Steps/ConsentAccepted";

    /// 步骤截图自动打码：录制结束后先扫一遍本次截图，命中即打码覆写；默认关闭
    inline constexpr std::string_view kStepsAutoRedact = "Steps/AutoRedact";

    /// 清场标记：清场前写入时刻、恢复成功后清掉；启动时残留说明上次没收尾
    inline constexpr std::string_view kSceneClearMarker = "Scene/ClearedMarker";

} // namespace GyanisScribe::Core
