#include "Gui/Annotation/AnnotationToolbarBridge.h"

#include "Gui/Annotation/AnnotationToolbar.h"
#include "Core/Annotation/IAnnotationEngine.h"
#include "Base/Logger.h"

#include <format>

namespace GyanisScribe::Gui
{
    AnnotationToolbarBridge::AnnotationToolbarBridge(AnnotationToolbar &toolbar, Core::IAnnotationEngine &engine, QObject *parent) :
        QObject(parent), m_toolbar(toolbar), m_engine(engine)
    {
        // 起点参数整套照工具栏的初值抄一遍：每一档都必须与工具栏同解，否则第一笔的样式与按钮显示的不一致
        readToolbarParameters();

        QObject::connect(&toolbar, &AnnotationToolbar::toolChanged, this,
                         [this](const Core::ToolKind kind)
                         {
                             if (auto switched = m_engine.setActiveTool(kind); !switched)
                             {
                                 Base::Logger::warning(std::format("切工具没成：{}", switched.error().message));
                             }
                             // 切工具时工具栏会沿用这一档自己记着的颜色：这是「下一笔用什么」，
                             // 不是用户改选中项的样式。重读整套参数后走只改默认值的出口，
                             // 选中图形保持原样，也不多出一步可撤销
                             readToolbarParameters();
                             if (auto applied = m_engine.setDefaultPenParameters(m_penParameters); !applied)
                             {
                                 Base::Logger::warning(std::format("默认画笔参数没下发：{}", applied.error().message));
                             }
                         });
        QObject::connect(&toolbar, &AnnotationToolbar::colorChanged, this,
                         [this](const QColor &color)
                         {
                             m_penParameters.color = color;
                             applyPenParameters();
                         });
        QObject::connect(&toolbar, &AnnotationToolbar::widthChanged, this,
                         [this](const int width)
                         {
                             m_penParameters.lineWidth = width;
                             applyPenParameters();
                         });
        QObject::connect(&toolbar, &AnnotationToolbar::fontSizeChanged, this,
                         [this](const int size)
                         {
                             m_penParameters.fontSize = size;
                             applyPenParameters();
                         });
        QObject::connect(&toolbar, &AnnotationToolbar::fillStyleChanged, this,
                         [this](const int style)
                         {
                             m_penParameters.fillStyle = style;
                             applyPenParameters();
                         });
        QObject::connect(&toolbar, &AnnotationToolbar::roundedRectChanged, this,
                         [this](const bool enabled)
                         {
                             m_penParameters.roundedRect = enabled;
                             applyPenParameters();
                         });
        QObject::connect(&toolbar, &AnnotationToolbar::lineStyleChanged, this,
                         [this](const int style)
                         {
                             m_penParameters.lineStyle = style;
                             applyPenParameters();
                         });
        QObject::connect(&toolbar, &AnnotationToolbar::doubleHeadedChanged, this,
                         [this](const bool enabled)
                         {
                             m_penParameters.doubleHeaded = enabled;
                             applyPenParameters();
                         });
        // 反向箭头与双向各走各的一格：两个开关同时为真时两端都有头，不做互斥回弹
        QObject::connect(&toolbar, &AnnotationToolbar::arrowReversedChanged, this,
                         [this](const bool enabled)
                         {
                             m_penParameters.arrowReversed = enabled;
                             applyPenParameters();
                         });
        QObject::connect(&toolbar, &AnnotationToolbar::ellipticalChanged, this,
                         [this](const bool enabled)
                         {
                             m_penParameters.elliptical = enabled;
                             applyPenParameters();
                         });
        QObject::connect(&toolbar, &AnnotationToolbar::mosaicBlockSizeChanged, this,
                         [this](const int blockSize)
                         {
                             m_penParameters.mosaicBlockSize = blockSize;
                             applyPenParameters();
                         });
        QObject::connect(&toolbar, &AnnotationToolbar::highlightAlphaChanged, this,
                         [this](const int alpha)
                         {
                             m_penParameters.highlightAlpha = alpha;
                             applyPenParameters();
                         });
        QObject::connect(&toolbar, &AnnotationToolbar::highlightWidthFactorChanged, this,
                         [this](const int factor)
                         {
                             m_penParameters.highlightWidthFactor = factor;
                             applyPenParameters();
                         });
        QObject::connect(&toolbar, &AnnotationToolbar::arrowHeadStyleChanged, this,
                         [this](const int style)
                         {
                             m_penParameters.arrowHeadStyle = style;
                             applyPenParameters();
                         });
        QObject::connect(&toolbar, &AnnotationToolbar::arrowHeadScaleChanged, this,
                         [this](const qreal scale)
                         {
                             m_penParameters.arrowHeadScale = scale;
                             applyPenParameters();
                         });
        QObject::connect(&toolbar, &AnnotationToolbar::fontFamilyChanged, this,
                         [this](const QString &family)
                         {
                             m_penParameters.fontFamily = family;
                             applyPenParameters();
                         });
        QObject::connect(&toolbar, &AnnotationToolbar::textBoldChanged, this,
                         [this](const bool enabled)
                         {
                             m_penParameters.textBold = enabled;
                             applyPenParameters();
                         });
        QObject::connect(&toolbar, &AnnotationToolbar::textItalicChanged, this,
                         [this](const bool enabled)
                         {
                             m_penParameters.textItalic = enabled;
                             applyPenParameters();
                         });
        QObject::connect(&toolbar, &AnnotationToolbar::textOutlineChanged, this,
                         [this](const bool enabled)
                         {
                             m_penParameters.textOutline = enabled;
                             applyPenParameters();
                         });
        QObject::connect(&toolbar, &AnnotationToolbar::textBackgroundChanged, this,
                         [this](const bool enabled)
                         {
                             m_penParameters.textBackground = enabled;
                             applyPenParameters();
                         });
        QObject::connect(&toolbar, &AnnotationToolbar::textStrokeColorStepChanged, this,
                         [this](const int step)
                         {
                             m_penParameters.textStrokeColorStep = step;
                             applyPenParameters();
                         });
        QObject::connect(&toolbar, &AnnotationToolbar::textOutlineWidthStepChanged, this,
                         [this](const int step)
                         {
                             m_penParameters.textOutlineWidthStep = step;
                             applyPenParameters();
                         });
        QObject::connect(&toolbar, &AnnotationToolbar::textPlateColorStepChanged, this,
                         [this](const int step)
                         {
                             m_penParameters.textPlateColorStep = step;
                             applyPenParameters();
                         });
        // 计数组不是画笔样式（不进 Core::PenParameters）：它是序号工具自己的计数状态，直接交给引擎
        QObject::connect(&toolbar, &AnnotationToolbar::numberGroupChanged, this,
                         [this](const int group)
                         {
                             if (auto applied = m_engine.setNumberGroup(group); !applied)
                             {
                                 Base::Logger::warning(std::format("切计数组没成：{}", applied.error().message));
                             }
                         });
        QObject::connect(&toolbar, &AnnotationToolbar::undoClicked, this,
                         [this]
                         {
                             if (auto undone = m_engine.undo(); !undone)
                             {
                                 Base::Logger::info(std::format("撤销没做成：{}", undone.error().message));
                             }
                         });
        QObject::connect(&toolbar, &AnnotationToolbar::redoClicked, this,
                         [this]
                         {
                             if (auto redone = m_engine.redo(); !redone)
                             {
                                 Base::Logger::info(std::format("重做没做成：{}", redone.error().message));
                             }
                         });

        // 动作按钮只把意图转出来：按下去做什么由宿主决定，桥不替它挑默认
        QObject::connect(&toolbar, &AnnotationToolbar::copyClicked, this, &AnnotationToolbarBridge::copyRequested);
        QObject::connect(&toolbar, &AnnotationToolbar::saveClicked, this, &AnnotationToolbarBridge::saveRequested);
        QObject::connect(&toolbar, &AnnotationToolbar::shareClicked, this, &AnnotationToolbarBridge::shareRequested);
        QObject::connect(&toolbar, &AnnotationToolbar::pinClicked, this, &AnnotationToolbarBridge::pinRequested);
        QObject::connect(&toolbar, &AnnotationToolbar::ocrClicked, this, &AnnotationToolbarBridge::ocrRequested);
        QObject::connect(&toolbar, &AnnotationToolbar::scanClicked, this, &AnnotationToolbarBridge::scanRequested);
        QObject::connect(&toolbar, &AnnotationToolbar::privacyClicked, this, &AnnotationToolbarBridge::privacyRequested);
        QObject::connect(&toolbar, &AnnotationToolbar::bugReportClicked, this, &AnnotationToolbarBridge::bugReportRequested);

        // 引擎的栈深或工具变了就刷按钮：让用户看见「还能不能撤」而不是点了才知道没得撤；
        // 快捷键切的工具也从这里回灌到按钮上，两处永远同解
        QObject::connect(&engine, &Core::IAnnotationEngine::canvasChanged, this,
                         [this]
                         {
                             m_toolbar.setUndoRedoAvailable(m_engine.canUndo(), m_engine.canRedo());
                             m_toolbar.setActiveTool(m_engine.activeTool());
                         });

        applyPenParameters();
    }

    const Core::PenParameters &AnnotationToolbarBridge::penParameters() const noexcept
    {
        return m_penParameters;
    }

    Base::Expected<void> AnnotationToolbarBridge::activateTool(const Core::ToolKind toolKind)
    {
        if (auto switched = m_engine.setActiveTool(toolKind); !switched)
        {
            return switched;
        }
        // 回灌按钮态：setActiveTool 顺带把这一档自己记着的颜色换到工具栏上（不发 colorChanged）
        m_toolbar.setActiveTool(toolKind);
        // 键盘换工具不经过按钮的 clicked，toolChanged→重读参数那条路不会触发：
        // 这里补一次，落笔的整套参数才与按钮显示的一致
        readToolbarParameters();
        if (auto applied = m_engine.setDefaultPenParameters(m_penParameters); !applied)
        {
            Base::Logger::warning(std::format("默认画笔参数没下发：{}", applied.error().message));
        }
        return {};
    }

    void AnnotationToolbarBridge::readToolbarParameters()
    {
        m_penParameters = Core::PenParameters{.color                = m_toolbar.currentColor(),
                                              .lineWidth            = m_toolbar.currentWidth(),
                                              .fontSize             = m_toolbar.currentFontSize(),
                                              .fillStyle            = m_toolbar.currentFillStyle(),
                                              .lineStyle            = m_toolbar.currentLineStyle(),
                                              .roundedRect          = m_toolbar.currentRoundedRect(),
                                              .doubleHeaded         = m_toolbar.currentDoubleHeaded(),
                                              .arrowReversed        = m_toolbar.currentArrowReversed(),
                                              .elliptical           = m_toolbar.currentElliptical(),
                                              .mosaicBlockSize      = m_toolbar.currentMosaicBlockSize(),
                                              .highlightAlpha       = m_toolbar.currentHighlightAlpha(),
                                              .highlightWidthFactor = m_toolbar.currentHighlightWidthFactor(),
                                              .arrowHeadStyle       = m_toolbar.currentArrowHeadStyle(),
                                              .arrowHeadScale       = m_toolbar.currentArrowHeadScale(),
                                              .fontFamily           = m_toolbar.currentFontFamily(),
                                              .textBold             = m_toolbar.currentTextBold(),
                                              .textItalic           = m_toolbar.currentTextItalic(),
                                              .textOutline          = m_toolbar.currentTextOutline(),
                                              .textBackground       = m_toolbar.currentTextBackground(),
                                              .textStrokeColorStep  = m_toolbar.currentTextStrokeColorStep(),
                                              .textOutlineWidthStep = m_toolbar.currentTextOutlineWidthStep(),
                                              .textPlateColorStep   = m_toolbar.currentTextPlateColorStep()};
    }

    void AnnotationToolbarBridge::applyPenParameters()
    {
        if (auto applied = m_engine.setPenParameters(m_penParameters); !applied)
        {
            Base::Logger::warning(std::format("画笔参数没下发：{}", applied.error().message));
        }
    }

} // namespace GyanisScribe::Gui
