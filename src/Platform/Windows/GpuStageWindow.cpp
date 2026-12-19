#include "Platform/Windows/GpuStageWindow.h"

#include <d2d1_1helper.h>
#include <d2d1helper.h>
#include <d3d11.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include "Base/Logger.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <iterator>
#include <mutex>
#include <utility>

#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif

using Microsoft::WRL::ComPtr;

namespace GyanisScribe::Platform::Windows
{
    namespace
    {
        constexpr const wchar_t *kWindowClassName = L"GyanisScribeGpuStageWindow";

        /// 窗口类全进程注册一次：每扇窗再注册会撞名
        std::once_flag g_windowClassRegistered;

        LRESULT CALLBACK gpuStageWindowProc(const HWND hwnd, const UINT message, const WPARAM wParam, const LPARAM lParam)
        {
            switch (message)
            {
                case WM_NCHITTEST:
                    // 鼠标从 stage 窗上穿过去：输入一律交给上层的 Qt 标注窗
                    return HTTRANSPARENT;
                case WM_MOUSEACTIVATE:
                    return MA_NOACTIVATE;
                case WM_ERASEBKGND:
                    return 1;
                default:
                    return DefWindowProcW(hwnd, message, wParam, lParam);
            }
        }

        void ensureWindowClassRegistered()
        {
            std::call_once(g_windowClassRegistered,
                           []
                           {
                               WNDCLASSEXW windowClass{};
                               windowClass.cbSize        = sizeof(WNDCLASSEXW);
                               windowClass.lpfnWndProc   = gpuStageWindowProc;
                               windowClass.hInstance     = GetModuleHandleW(nullptr);
                               windowClass.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
                               windowClass.lpszClassName = kWindowClassName;
                               RegisterClassExW(&windowClass);
                           });
        }

        /// 把 QImage 传成 D2D 位图：QImage 的 ARGB32 预乘在内存里就是 BGRA
        [[nodiscard]] ComPtr<ID2D1Bitmap> createBitmapFromImage(ID2D1DeviceContext *context, const QImage &image)
        {
            if (context == nullptr || image.isNull() || image.width() <= 0 || image.height() <= 0)
            {
                return {};
            }
            const QImage premultiplied = image.format() == QImage::Format_ARGB32_Premultiplied ? image : image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
            if (premultiplied.isNull())
            {
                return {};
            }
            ComPtr<ID2D1Bitmap>          bitmap;
            const D2D1_BITMAP_PROPERTIES properties = D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
            const HRESULT hr = context->CreateBitmap(D2D1::SizeU(static_cast<UINT32>(premultiplied.width()), static_cast<UINT32>(premultiplied.height())),
                                                     premultiplied.constBits(), static_cast<UINT32>(premultiplied.bytesPerLine()), properties, bitmap.GetAddressOf());
            return SUCCEEDED(hr) ? bitmap : ComPtr<ID2D1Bitmap>{};
        }

        /// 逻辑矩形换物理像素；right/bottom 取排他边界，和 Qt 的 x+w 对齐
        [[nodiscard]] D2D1_RECT_F physicalRect(const QRectF &logical, const qreal dpr)
        {
            return D2D1::RectF(static_cast<float>(logical.left() * dpr), static_cast<float>(logical.top() * dpr), static_cast<float>(logical.right() * dpr),
                               static_cast<float>(logical.bottom() * dpr));
        }

        [[nodiscard]] D2D1_COLOR_F colorOf(const QColor &color)
        {
            return D2D1::ColorF(static_cast<float>(color.redF()), static_cast<float>(color.greenF()), static_cast<float>(color.blueF()), static_cast<float>(color.alphaF()));
        }

        /// 与 Gui/Annotation/StageFrameRenderer.cpp 的 paintSelectionFrame 同几何：
        /// Qt 用 QRect 闭区间 right()/bottom()（x+w-1），贴窗口左/上沿时线往里让 1px。
        [[nodiscard]] D2D1_RECT_F frameBorderPhysical(const QRect &selection, const qreal dpr)
        {
            const int left = selection.left() == 0 ? 1 : selection.left();
            const int top  = selection.top() == 0 ? 1 : selection.top();
            return D2D1::RectF(static_cast<float>(left * dpr), static_cast<float>(top * dpr), static_cast<float>(selection.right() * dpr),
                               static_cast<float>(selection.bottom() * dpr));
        }

        /// 一把已经建好的纯色画笔按颜色复用：键是 ARGB，0 表示这个颜色不该画
        struct CachedBrush
        {
            ComPtr<ID2D1SolidColorBrush> brush;
            quint64                      key         = 0;
            bool                         initialized = false;
        };

        [[nodiscard]] HRESULT ensureBrush(ID2D1DeviceContext *context, CachedBrush &slot, const QColor &color)
        {
            const bool    drawable = color.isValid() && color.alpha() > 0;
            const quint64 key      = drawable ? ((quint64{1} << 32) | static_cast<quint32>(color.rgba())) : 0;
            if (slot.initialized && slot.key == key)
            {
                return S_OK;
            }
            slot.brush.Reset();
            slot.initialized = false;
            slot.key         = 0;
            if (!drawable)
            {
                slot.initialized = true;
                return S_OK;
            }
            const HRESULT hr = context->CreateSolidColorBrush(colorOf(color), slot.brush.GetAddressOf());
            if (FAILED(hr))
            {
                return hr;
            }
            slot.key         = key;
            slot.initialized = true;
            return S_OK;
        }
    } // namespace

    struct GpuStageWindow::Impl
    {
        HWND hwnd = nullptr; ///< 原生窗口，destroy() 里销毁

        ComPtr<ID3D11Device>       device;     ///< D3D11 设备，BGRA 支持
        ComPtr<IDXGIDevice>        dxgiDevice; ///< 建交换链与 D2D 设备用
        ComPtr<IDXGISwapChain1>    swapChain;  ///< 本窗的 flip-discard 交换链
        ComPtr<ID2D1Factory1>      d2dFactory; ///< D2D 工厂
        ComPtr<ID2D1Device>        d2dDevice;  ///< D2D 设备
        ComPtr<ID2D1DeviceContext> d2dContext; ///< D2D 上下文，画到交换链后缓冲

        QRect               logicalRect;  ///< 本窗的屏幕局部逻辑矩形
        QSize               physicalSize; ///< 交换链物理像素尺寸
        qreal               dpr = 1.0;    ///< 逻辑到物理的缩放
        ComPtr<ID2D1Bitmap> frozenBitmap; ///< 已上传的冻屏
        qint64              frozenCacheKey = 0;
        ComPtr<ID2D1Bitmap> annotationsBitmap;
        qint64              annotationsCacheKey = 0;
        QSize               annotationsPhysicalSize;
        quint64             annotationsRevision      = 0;
        bool                annotationsRevisionValid = false;

        /// 画笔与圆角预览几何跟着设备链走，按 key 复用；设备重建时一并释放
        CachedBrush maskBrush;
        CachedBrush accentBrush;
        CachedBrush gripBrush;
        ComPtr<ID2D1PathGeometry> cornerPreviewGeometry;
        QRect                      cornerPreviewHole;
        int                        cornerPreviewRadius = 0;
        bool                       cornerPreviewGeometryValid = false;

        /// 测试可观测的上传计数：整张重建、子矩形更新各自累计
        quint64 annotationsFullUploadCount    = 0;
        quint64 annotationsPartialUploadCount = 0;
        quint64 annotationsUploadedPixels     = 0;

        /// 上一帧失败时拿到的 HRESULT：判断要不要整条设备链重建
        HRESULT lastFailure = S_OK;

        /// 先放交换链再放设备：交换链还会引用建它的设备
        void releaseDevices()
        {
            frozenBitmap.Reset();
            annotationsBitmap.Reset();
            frozenCacheKey      = 0;
            annotationsCacheKey = 0;
            annotationsPhysicalSize = QSize{};
            annotationsRevision      = 0;
            annotationsRevisionValid = false;
            maskBrush    = CachedBrush{};
            accentBrush  = CachedBrush{};
            gripBrush    = CachedBrush{};
            cornerPreviewGeometry.Reset();
            cornerPreviewHole          = {};
            cornerPreviewRadius        = 0;
            cornerPreviewGeometryValid = false;
            lastFailure         = S_OK;
            d2dContext.Reset();
            d2dDevice.Reset();
            d2dFactory.Reset();
            swapChain.Reset();
            dxgiDevice.Reset();
            device.Reset();
        }
    };

    GpuStageWindow::GpuStageWindow() : m_impl{std::make_unique<Impl>()}
    {
    }

    GpuStageWindow::~GpuStageWindow()
    {
        destroy();
    }

    bool GpuStageWindow::create(const QRect &screenLogical, const qreal dpr)
    {
        destroy();
        if (screenLogical.isEmpty() || !std::isfinite(dpr) || dpr <= 0.0)
        {
            return false;
        }

        const QRect physical{qRound(screenLogical.x() * dpr), qRound(screenLogical.y() * dpr), qRound(screenLogical.width() * dpr), qRound(screenLogical.height() * dpr)};
        if (physical.width() <= 0 || physical.height() <= 0)
        {
            return false;
        }
        m_impl->logicalRect  = screenLogical;
        m_impl->physicalSize = physical.size();
        m_impl->dpr          = dpr;

        ensureWindowClassRegistered();
        m_impl->hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST, kWindowClassName, L"", WS_POPUP, physical.x(), physical.y(), physical.width(),
                                       physical.height(), nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (m_impl->hwnd == nullptr)
        {
            destroy();
            return false;
        }
        // 建窗时给的 WS_EX_TOPMOST 只是请求；再走一次 SetWindowPos 把置顶真正落到窗口上
        if (SetWindowPos(m_impl->hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE) == 0)
        {
            destroy();
            return false;
        }

        if (!createDevices())
        {
            // 设备层没建起来：窗口也不留，isAvailable() 才不会在半个现场上报 true
            destroy();
            return false;
        }
        return true;
    }

    bool GpuStageWindow::createDevices()
    {
        constexpr D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
        HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, static_cast<UINT>(std::size(levels)),
                                       D3D11_SDK_VERSION, m_impl->device.GetAddressOf(), nullptr, nullptr);
        if (FAILED(hr))
        {
            m_impl->releaseDevices();
            return false;
        }
        hr = m_impl->device.As(&m_impl->dxgiDevice);
        if (FAILED(hr))
        {
            m_impl->releaseDevices();
            return false;
        }

        ComPtr<IDXGIAdapter> adapter;
        hr = m_impl->dxgiDevice->GetAdapter(&adapter);
        if (FAILED(hr))
        {
            m_impl->releaseDevices();
            return false;
        }
        ComPtr<IDXGIFactory2> factory;
        hr = adapter->GetParent(IID_PPV_ARGS(&factory));
        if (FAILED(hr))
        {
            m_impl->releaseDevices();
            return false;
        }

        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Width       = static_cast<UINT>(m_impl->physicalSize.width());
        desc.Height      = static_cast<UINT>(m_impl->physicalSize.height());
        desc.Format      = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc  = DXGI_SAMPLE_DESC{1, 0};
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = 2;
        desc.Scaling     = DXGI_SCALING_STRETCH;
        desc.SwapEffect  = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        desc.AlphaMode   = DXGI_ALPHA_MODE_IGNORE;
        hr               = factory->CreateSwapChainForHwnd(m_impl->dxgiDevice.Get(), m_impl->hwnd, &desc, nullptr, nullptr, m_impl->swapChain.GetAddressOf());
        if (FAILED(hr))
        {
            m_impl->releaseDevices();
            return false;
        }

        const D2D1_FACTORY_OPTIONS d2dOptions{};
        hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &d2dOptions, reinterpret_cast<void **>(m_impl->d2dFactory.GetAddressOf()));
        if (FAILED(hr))
        {
            m_impl->releaseDevices();
            return false;
        }
        hr = m_impl->d2dFactory->CreateDevice(m_impl->dxgiDevice.Get(), m_impl->d2dDevice.GetAddressOf());
        if (FAILED(hr))
        {
            m_impl->releaseDevices();
            return false;
        }
        hr = m_impl->d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, m_impl->d2dContext.GetAddressOf());
        if (FAILED(hr))
        {
            m_impl->releaseDevices();
            return false;
        }
        // DIP 与物理像素 1:1：下面绘制坐标全部是物理像素
        m_impl->d2dContext->SetDpi(96.0f, 96.0f);
        return true;
    }

    void GpuStageWindow::destroy()
    {
        if (m_impl == nullptr)
        {
            return;
        }
        if (m_impl->hwnd != nullptr)
        {
            // 交换链引用着这个 HWND：先释放 GPU 对象，再销毁窗口
            ShowWindow(m_impl->hwnd, SW_HIDE);
        }
        m_impl->releaseDevices();
        if (m_impl->hwnd != nullptr)
        {
            DestroyWindow(m_impl->hwnd);
            m_impl->hwnd = nullptr;
        }
    }

    bool GpuStageWindow::setFrame(const GpuStageFrame &frame)
    {
        if (!isAvailable() || frame.frozen.isNull() || frame.frozen.width() <= 0 || frame.frozen.height() <= 0)
        {
            return false;
        }
        if (drawFrame(frame))
        {
            return true;
        }
        // 驱动更新、GPU 复位、远程会话切换都会让整条设备链作废：D2D/DXGI 从此每次都失败，
        // 上层再画多少帧都是黑窗。这里按原尺寸重建一次设备，重画当前这一帧
        if (!deviceNeedsRecreate())
        {
            return false;
        }
        Base::Logger::warning(std::format("GPU stage 的设备丢了（HRESULT 0x{:08X}），按原尺寸重建后重画这一帧",
                                          static_cast<unsigned long>(m_impl->lastFailure)));
        m_impl->releaseDevices();
        if (!createDevices())
        {
            return false;
        }
        return drawFrame(frame);
    }

    bool GpuStageWindow::deviceNeedsRecreate() const
    {
        switch (m_impl->lastFailure)
        {
            case DXGI_ERROR_DEVICE_REMOVED:
            case DXGI_ERROR_DEVICE_RESET:
            case DXGI_ERROR_DEVICE_HUNG:
            case D2DERR_RECREATE_TARGET:
                return true;
            default:
                break;
        }
        // 失败点没带 HRESULT 时（例如建位图返回空）以驱动的判定为准
        return m_impl->device != nullptr && m_impl->device->GetDeviceRemovedReason() != S_OK;
    }

    bool GpuStageWindow::drawFrame(const GpuStageFrame &frame)
    {
        m_impl->lastFailure       = S_OK;
        ID2D1DeviceContext *context = m_impl->d2dContext.Get();
        // 冻屏/标注只在换图时重新上传：cacheKey 相同就还是同一张
        if (m_impl->frozenBitmap == nullptr || m_impl->frozenCacheKey != frame.frozen.cacheKey())
        {
            ComPtr<ID2D1Bitmap> bitmap = createBitmapFromImage(context, frame.frozen);
            if (bitmap == nullptr)
            {
                return false;
            }
            m_impl->frozenBitmap   = std::move(bitmap);
            m_impl->frozenCacheKey = frame.frozen.cacheKey();
        }
        // 标注纹理协议：revision==0 的旧调用方按 cacheKey 换图整建；revision>0 时
        //   - 版本没变且纹理还在：内容没变，不上传；
        //   - 版本变了且 annotationsDirtyPixels 非空、物理尺寸没变：只把这块物理子矩形 copy 进常驻纹理；
        //   - 版本变了但脏矩形为空、尺寸变了、纹理不存在（首帧/设备重建）：整张重建。
        if (!frame.annotations.isNull())
        {
            const QImage &annotations    = frame.annotations;
            const QSize   physicalPixels{annotations.width(), annotations.height()};
            const bool    usesRevision   = frame.annotationsRevision > 0;
            const bool    sameRevision   = usesRevision && m_impl->annotationsRevisionValid && m_impl->annotationsRevision == frame.annotationsRevision;
            const QRect   dirtyRequested = frame.annotationsDirtyPixels.intersected(QRect{QPoint{0, 0}, physicalPixels});
            bool          fullRebuild    = m_impl->annotationsBitmap == nullptr || m_impl->annotationsPhysicalSize != physicalPixels;
            bool          partialUpdate  = false;
            if (!fullRebuild)
            {
                if (usesRevision)
                {
                    if (!sameRevision)
                    {
                        partialUpdate = !dirtyRequested.isEmpty();
                        fullRebuild   = !partialUpdate;
                    }
                } else
                {
                    fullRebuild = m_impl->annotationsCacheKey != annotations.cacheKey();
                }
            }
            if (fullRebuild)
            {
                ComPtr<ID2D1Bitmap> bitmap = createBitmapFromImage(context, annotations);
                if (bitmap == nullptr)
                {
                    m_impl->lastFailure = E_FAIL;
                    return false;
                }
                m_impl->annotationsBitmap        = std::move(bitmap);
                m_impl->annotationsCacheKey      = annotations.cacheKey();
                m_impl->annotationsPhysicalSize  = physicalPixels;
                m_impl->annotationsRevision      = frame.annotationsRevision;
                m_impl->annotationsRevisionValid = usesRevision;
                ++m_impl->annotationsFullUploadCount;
                m_impl->annotationsUploadedPixels += static_cast<quint64>(physicalPixels.width()) * static_cast<quint64>(physicalPixels.height());
            } else if (partialUpdate)
            {
                const QImage premultiplied = annotations.format() == QImage::Format_ARGB32_Premultiplied
                                                     ? annotations
                                                     : annotations.convertToFormat(QImage::Format_ARGB32_Premultiplied);
                if (premultiplied.isNull() || premultiplied.bytesPerLine() <= 0)
                {
                    return false;
                }
                const uchar *source = premultiplied.constBits() + static_cast<qsizetype>(dirtyRequested.y()) * premultiplied.bytesPerLine()
                                      + static_cast<qsizetype>(dirtyRequested.x()) * 4;
                const D2D1_RECT_U region = D2D1::RectU(static_cast<UINT32>(dirtyRequested.x()), static_cast<UINT32>(dirtyRequested.y()),
                                                       static_cast<UINT32>(dirtyRequested.x() + dirtyRequested.width()), static_cast<UINT32>(dirtyRequested.y() + dirtyRequested.height()));
                const HRESULT      hr = m_impl->annotationsBitmap->CopyFromMemory(&region, source, static_cast<UINT32>(premultiplied.bytesPerLine()));
                if (FAILED(hr))
                {
                    m_impl->lastFailure = hr;
                    return false;
                }
                m_impl->annotationsCacheKey = annotations.cacheKey();
                m_impl->annotationsRevision = frame.annotationsRevision;
                ++m_impl->annotationsPartialUploadCount;
                m_impl->annotationsUploadedPixels += static_cast<quint64>(dirtyRequested.width()) * static_cast<quint64>(dirtyRequested.height());
            }
        }

        // 纯色画笔按 ARGB 复用：跨帧不再重复 CreateSolidColorBrush；设备重建时由 releaseDevices 清空
        const auto ensureSlot = [context, this](CachedBrush &slot, const QColor &color) -> bool
        {
            const HRESULT hr = ensureBrush(context, slot, color);
            if (FAILED(hr))
            {
                m_impl->lastFailure = hr;
                return false;
            }
            return true;
        };
        if (!ensureSlot(m_impl->maskBrush, frame.maskColor) || !ensureSlot(m_impl->accentBrush, frame.accentColor) || !ensureSlot(m_impl->gripBrush, frame.gripFillColor))
        {
            return false;
        }
        const ComPtr<ID2D1SolidColorBrush> &maskBrush   = m_impl->maskBrush.brush;
        const ComPtr<ID2D1SolidColorBrush> &accentBrush = m_impl->accentBrush.brush;
        const ComPtr<ID2D1SolidColorBrush> &gripBrush   = m_impl->gripBrush.brush;

        // GpuStageFrame 的矩形都是窗口局部坐标，不能拿屏幕矩形 logicalRect 去裁
        const QRect localRect{QPoint{0, 0}, m_impl->logicalRect.size()};
        const QRect dimLogical = frame.dim.intersected(localRect);
        const bool  fullDim    = frame.dim.isEmpty() || dimLogical.isEmpty();

        // 圆角预览：dim 的洞按半径切掉四角，切掉的角再用压暗色补回去。
        // 几何只由洞与半径决定：key 不变就复用同一份；设备重建后缓存作废再建
        const bool cornerPreviewWanted = !fullDim && frame.cornerRadius > 0 && maskBrush != nullptr && dimLogical.width() > 0 && dimLogical.height() > 0;
        const QRect cornerHole = cornerPreviewWanted ? dimLogical : QRect{};
        bool        cornerPreviewBuilt = m_impl->cornerPreviewGeometryValid && cornerPreviewWanted && m_impl->cornerPreviewHole == cornerHole
                                         && m_impl->cornerPreviewRadius == frame.cornerRadius;
        if (cornerPreviewWanted && !cornerPreviewBuilt)
        {
            m_impl->cornerPreviewGeometry.Reset();
            m_impl->cornerPreviewGeometryValid = false;
            const QRectF hole{dimLogical};
            const qreal  maxRadius = std::min(hole.width(), hole.height()) / 2.0;
            const qreal  radius    = std::min<qreal>(static_cast<qreal>(frame.cornerRadius), maxRadius);
            if (radius > 0.0)
            {
                const D2D1_RECT_F                     holePhysical   = physicalRect(hole, m_impl->dpr);
                const float                           radiusPhysical = static_cast<float>(radius * m_impl->dpr);
                ComPtr<ID2D1RectangleGeometry>        outer;
                ComPtr<ID2D1RoundedRectangleGeometry> rounded;
                ComPtr<ID2D1PathGeometry>             geometry;
                HRESULT                               hr = m_impl->d2dFactory->CreateRectangleGeometry(holePhysical, outer.GetAddressOf());
                if (SUCCEEDED(hr))
                {
                    hr = m_impl->d2dFactory->CreateRoundedRectangleGeometry(D2D1::RoundedRect(holePhysical, radiusPhysical, radiusPhysical), rounded.GetAddressOf());
                }
                if (SUCCEEDED(hr))
                {
                    hr = m_impl->d2dFactory->CreatePathGeometry(geometry.GetAddressOf());
                }
                ComPtr<ID2D1GeometrySink> sink;
                if (SUCCEEDED(hr))
                {
                    hr = geometry->Open(sink.GetAddressOf());
                }
                if (SUCCEEDED(hr))
                {
                    hr = outer->CombineWithGeometry(rounded.Get(), D2D1_COMBINE_MODE_EXCLUDE, nullptr, sink.Get());
                }
                if (SUCCEEDED(hr))
                {
                    hr = sink->Close();
                }
                if (FAILED(hr))
                {
                    m_impl->lastFailure = hr;
                    return false;
                }
                m_impl->cornerPreviewGeometry      = std::move(geometry);
                m_impl->cornerPreviewHole          = cornerHole;
                m_impl->cornerPreviewRadius        = frame.cornerRadius;
                m_impl->cornerPreviewGeometryValid = true;
                cornerPreviewBuilt                 = true;
            }
        }
        ID2D1PathGeometry *cornerPreview = cornerPreviewBuilt ? m_impl->cornerPreviewGeometry.Get() : nullptr;

        ComPtr<IDXGISurface> surface;
        HRESULT              hr = m_impl->swapChain->GetBuffer(0, IID_PPV_ARGS(surface.GetAddressOf()));
        if (FAILED(hr))
        {
            m_impl->lastFailure = hr;
            return false;
        }
        const D2D1_BITMAP_PROPERTIES1 targetProperties = D2D1::BitmapProperties1(static_cast<D2D1_BITMAP_OPTIONS>(D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW),
                                                                                 D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96.0f, 96.0f);
        ComPtr<ID2D1Bitmap1>          target;
        hr = context->CreateBitmapFromDxgiSurface(surface.Get(), &targetProperties, target.GetAddressOf());
        if (FAILED(hr))
        {
            m_impl->lastFailure = hr;
            return false;
        }

        context->SetTarget(target.Get());
        context->BeginDraw();
        context->SetTransform(D2D1::Matrix3x2F::Identity());
        context->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);

        const float       width          = static_cast<float>(m_impl->physicalSize.width());
        const float       height         = static_cast<float>(m_impl->physicalSize.height());
        const D2D1_RECT_F windowPhysical = D2D1::RectF(0.0f, 0.0f, width, height);
        context->Clear(D2D1::ColorF(D2D1::ColorF::Black));
        context->DrawBitmap(m_impl->frozenBitmap.Get(), &windowPhysical, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR, nullptr);

        if (maskBrush != nullptr)
        {
            if (fullDim)
            {
                context->FillRectangle(windowPhysical, maskBrush.Get());
            } else
            {
                const QRectF hole{dimLogical};
                const float  left   = static_cast<float>(hole.left() * m_impl->dpr);
                const float  top    = static_cast<float>(hole.top() * m_impl->dpr);
                const float  right  = static_cast<float>(hole.right() * m_impl->dpr);
                const float  bottom = static_cast<float>(hole.bottom() * m_impl->dpr);
                context->FillRectangle(D2D1::RectF(0.0f, 0.0f, width, top), maskBrush.Get());
                context->FillRectangle(D2D1::RectF(0.0f, bottom, width, height), maskBrush.Get());
                context->FillRectangle(D2D1::RectF(0.0f, top, left, bottom), maskBrush.Get());
                context->FillRectangle(D2D1::RectF(right, top, width, bottom), maskBrush.Get());
            }
        }

        // 标注纹理按画布逻辑尺寸落位；预乘 alpha 由 D2D 直接合成
        if (m_impl->annotationsBitmap != nullptr && !frame.annotations.isNull())
        {
            qreal annotationsDpr = frame.annotations.devicePixelRatio();
            if (!std::isfinite(annotationsDpr) || annotationsDpr <= 0.0)
            {
                annotationsDpr = 1.0;
            }
            const QSizeF      logicalSize{frame.annotations.width() / annotationsDpr, frame.annotations.height() / annotationsDpr};
            const D2D1_RECT_F destination = physicalRect(QRectF{QPointF{frame.canvasOrigin}, logicalSize}, m_impl->dpr);
            context->DrawBitmap(m_impl->annotationsBitmap.Get(), &destination, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR, nullptr);
        }

        if (cornerPreview != nullptr)
        {
            context->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            context->FillGeometry(cornerPreview, maskBrush.Get());
            context->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
        }

        // 边框 2px、抓点 8px：与 Qt 侧 StageFrameRenderer 的 kStageFramePenWidth/kSelectionGripEdge 对齐
        if (accentBrush != nullptr && !frame.selection.isEmpty())
        {
            context->DrawRectangle(frameBorderPhysical(frame.selection, m_impl->dpr), accentBrush.Get(), static_cast<float>(2.0 * m_impl->dpr));
        }
        if (frame.gripsVisible && !frame.selection.isEmpty() && (gripBrush != nullptr || accentBrush != nullptr))
        {
            const QRect  selection = frame.selection;
            const int    middleX   = (selection.left() + selection.right()) / 2;
            const int    middleY   = (selection.top() + selection.bottom()) / 2;
            const QPoint centers[] = {
                    QPoint{selection.left(), selection.top()},     QPoint{middleX, selection.top()},
                    QPoint{selection.right(), selection.top()},    QPoint{selection.right(), middleY},
                    QPoint{selection.right(), selection.bottom()}, QPoint{middleX, selection.bottom()},
                    QPoint{selection.left(), selection.bottom()},  QPoint{selection.left(), middleY},
            };
            const float edge    = static_cast<float>(8.0 * m_impl->dpr);
            const float half    = edge / 2.0f;
            const float outline = static_cast<float>(m_impl->dpr);
            for (const QPoint &center: centers)
            {
                const float       cx       = static_cast<float>(center.x() * m_impl->dpr);
                const float       cy       = static_cast<float>(center.y() * m_impl->dpr);
                const D2D1_RECT_F gripRect = D2D1::RectF(cx - half, cy - half, cx + half, cy + half);
                if (gripBrush != nullptr)
                {
                    context->FillRectangle(gripRect, gripBrush.Get());
                }
                if (accentBrush != nullptr)
                {
                    // Qt 的 drawRect(QRect{center-edge/2, edge×edge}) 用闭区间右下沿，描边落回方块内侧
                    context->DrawRectangle(D2D1::RectF(cx - half, cy - half, cx + half - outline, cy + half - outline), accentBrush.Get(), outline);
                }
            }
        }

        const HRESULT endHr = context->EndDraw();
        context->SetTarget(nullptr);
        target.Reset();
        surface.Reset();
        if (FAILED(endHr))
        {
            m_impl->lastFailure = endHr;
            return false;
        }
        const HRESULT presentHr = m_impl->swapChain->Present(1, 0);
        if (FAILED(presentHr))
        {
            m_impl->lastFailure = presentHr;
        }
        return SUCCEEDED(presentHr);
    }

    bool GpuStageWindow::isAvailable() const noexcept
    {
        return m_impl != nullptr && m_impl->hwnd != nullptr && IsWindow(m_impl->hwnd) != 0 && m_impl->swapChain != nullptr && m_impl->d2dContext != nullptr;
    }

    HWND GpuStageWindow::handleForTesting() const noexcept
    {
        return m_impl != nullptr ? m_impl->hwnd : nullptr;
    }

    bool GpuStageWindow::show()
    {
        if (!isAvailable())
        {
            return false;
        }
        ShowWindow(m_impl->hwnd, SW_SHOWNOACTIVATE);
        if (SetWindowPos(m_impl->hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE) == 0)
        {
            // 置顶没成：收回去，别让上层把「已显示」当真
            ShowWindow(m_impl->hwnd, SW_HIDE);
            return false;
        }
        return true;
    }

    bool GpuStageWindow::hide()
    {
        if (m_impl == nullptr || m_impl->hwnd == nullptr)
        {
            return false;
        }
        ShowWindow(m_impl->hwnd, SW_HIDE);
        return true;
    }

    bool GpuStageWindow::excludeFromCapture()
    {
        if (m_impl == nullptr || m_impl->hwnd == nullptr)
        {
            return false;
        }
        return SetWindowDisplayAffinity(m_impl->hwnd, WDA_EXCLUDEFROMCAPTURE) != 0;
    }

    quint64 GpuStageWindow::annotationsFullUploadCountForTesting() const noexcept
    {
        return m_impl != nullptr ? m_impl->annotationsFullUploadCount : 0;
    }

    quint64 GpuStageWindow::annotationsPartialUploadCountForTesting() const noexcept
    {
        return m_impl != nullptr ? m_impl->annotationsPartialUploadCount : 0;
    }

    quint64 GpuStageWindow::annotationsUploadedPixelsForTesting() const noexcept
    {
        return m_impl != nullptr ? m_impl->annotationsUploadedPixels : 0;
    }

} // namespace GyanisScribe::Platform::Windows
