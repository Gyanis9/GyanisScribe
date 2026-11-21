#include "Platform/Windows/LayeredBorderWindow.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstring>
#include <mutex>

namespace GyanisScribe::Platform::Windows
{
    namespace
    {
        constexpr const wchar_t *kWindowClassName = L"GyanisScribeLayeredBorderWindow";

        /// 窗口类全进程注册一次：每扇窗再注册会撞名
        std::once_flag g_windowClassRegistered;

        LRESULT CALLBACK layeredBorderWindowProc(HWND hwnd, const UINT message, const WPARAM wParam, const LPARAM lParam)
        {
            if (message == WM_NCCREATE)
            {
                const auto *create = reinterpret_cast<const CREATESTRUCTW *>(lParam);
                SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
            }
            switch (message)
            {
            case WM_NCHITTEST:
                // 鼠标从窗上穿过去：边框只是给眼睛看的
                return HTTRANSPARENT;
            case WM_MOUSEACTIVATE:
                return MA_NOACTIVATE;
            case WM_ERASEBKGND:
                return 1;
            default:
                return DefWindowProcW(hwnd, message, wParam, lParam);
            }
        }

        /// 属主窗口的物理屏幕原点；属主为空按 {0,0} 处理，取不到位置则失败
        bool ownerPhysicalOrigin(const HWND owner, POINT &origin)
        {
            origin = POINT{0, 0};
            if (owner == nullptr)
            {
                return true;
            }
            RECT ownerRect{};
            if (GetWindowRect(owner, &ownerRect) == 0)
            {
                return false;
            }
            origin = POINT{ownerRect.left, ownerRect.top};
            return true;
        }

        void ensureWindowClassRegistered()
        {
            std::call_once(g_windowClassRegistered, [] {
                WNDCLASSEXW windowClass{};
                windowClass.cbSize        = sizeof(WNDCLASSEXW);
                windowClass.lpfnWndProc   = layeredBorderWindowProc;
                windowClass.hInstance     = GetModuleHandleW(nullptr);
                windowClass.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
                windowClass.lpszClassName = kWindowClassName;
                RegisterClassExW(&windowClass);
            });
        }
    } // namespace

    struct LayeredBorderWindow::Impl
    {
        HWND hwnd    = nullptr; ///< 原生窗口，析构时 DestroyWindow
        HWND owner   = nullptr; ///< 属主窗口，用于把 owner-relative 坐标换算成屏幕坐标
        bool visible = false;   ///< show()/hide() 之后的状态，仅用于 isVisible()

        // 内容位图常驻：移动时用同一张位图再走 UpdateLayeredWindow。
        // SetWindowPos 只挪窗口、不重新提交表面；分层窗靠它移动时，
        // DWM/覆盖层可能把旧表面多留几帧，这正是“边框拖影”的来源。
        HDC     memoryDc       = nullptr;
        HBITMAP bitmap         = nullptr;
        HGDIOBJ previousBitmap = nullptr;
        void   *bits           = nullptr;
        SIZE    surfaceSize{};

        void releaseSurface()
        {
            if (memoryDc != nullptr)
            {
                if (previousBitmap != nullptr)
                {
                    SelectObject(memoryDc, previousBitmap);
                }
                DeleteDC(memoryDc);
            }
            if (bitmap != nullptr)
            {
                DeleteObject(bitmap);
            }
            memoryDc       = nullptr;
            bitmap         = nullptr;
            previousBitmap = nullptr;
            bits           = nullptr;
            surfaceSize    = SIZE{};
        }

        bool commitSurface(POINT destination)
        {
            if (hwnd == nullptr || memoryDc == nullptr || surfaceSize.cx <= 0 || surfaceSize.cy <= 0)
            {
                return false;
            }
            SIZE          size = surfaceSize;
            POINT         source{0, 0};
            BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
            return UpdateLayeredWindow(hwnd, nullptr, &destination, &size, memoryDc, &source, 0, &blend, ULW_ALPHA) != 0;
        }
    };

    LayeredBorderWindow::LayeredBorderWindow(const quintptr ownerWindow) : m_impl{std::make_unique<Impl>()}
    {
        ensureWindowClassRegistered();
        m_impl->owner = reinterpret_cast<HWND>(ownerWindow);
        m_impl->hwnd  = CreateWindowExW(
                WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
                kWindowClassName,
                L"",
                WS_POPUP,
                0,
                0,
                0,
                0,
                reinterpret_cast<HWND>(ownerWindow),
                nullptr,
                GetModuleHandleW(nullptr),
                m_impl.get());
    }

    LayeredBorderWindow::~LayeredBorderWindow()
    {
        if (m_impl != nullptr && m_impl->hwnd != nullptr)
        {
            ShowWindow(m_impl->hwnd, SW_HIDE);
            DestroyWindow(m_impl->hwnd);
        }
        if (m_impl != nullptr)
        {
            m_impl->releaseSurface();
        }
    }

    bool LayeredBorderWindow::isValid() const noexcept
    {
        return m_impl != nullptr && m_impl->hwnd != nullptr && IsWindow(m_impl->hwnd) != 0;
    }

    quintptr LayeredBorderWindow::handleForTesting() const noexcept
    {
        return m_impl != nullptr ? reinterpret_cast<quintptr>(m_impl->hwnd) : 0;
    }

    bool LayeredBorderWindow::isVisible() const noexcept
    {
        return m_impl != nullptr && m_impl->visible;
    }

    bool LayeredBorderWindow::setContent(const QImage &pixels, const QRect &ownerLocalPhysicalRect)
    {
        if (!isValid() || pixels.format() != QImage::Format_ARGB32_Premultiplied || pixels.size() != ownerLocalPhysicalRect.size() || ownerLocalPhysicalRect.isEmpty())
        {
            return false;
        }

        POINT ownerOrigin{};
        if (!ownerPhysicalOrigin(m_impl->owner, ownerOrigin))
        {
            return false;
        }

        if (m_impl->memoryDc == nullptr || m_impl->surfaceSize.cx != ownerLocalPhysicalRect.width() ||
            m_impl->surfaceSize.cy != ownerLocalPhysicalRect.height())
        {
            m_impl->releaseSurface();

            const HDC screenDc = GetDC(nullptr);
            if (screenDc == nullptr)
            {
                return false;
            }

            BITMAPINFO bitmapInfo{};
            bitmapInfo.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
            bitmapInfo.bmiHeader.biWidth       = ownerLocalPhysicalRect.width();
            bitmapInfo.bmiHeader.biHeight      = -ownerLocalPhysicalRect.height(); // 负高=自上而下，与 QImage 行序一致
            bitmapInfo.bmiHeader.biPlanes      = 1;
            bitmapInfo.bmiHeader.biBitCount    = 32;
            bitmapInfo.bmiHeader.biCompression = BI_RGB;

            void         *bits     = nullptr;
            const HBITMAP bitmap   = CreateDIBSection(screenDc, &bitmapInfo, DIB_RGB_COLORS, &bits, nullptr, 0);
            const HDC     memoryDc = CreateCompatibleDC(screenDc);
            if (bitmap != nullptr && memoryDc != nullptr && bits != nullptr)
            {
                m_impl->memoryDc       = memoryDc;
                m_impl->bitmap         = bitmap;
                m_impl->previousBitmap = SelectObject(memoryDc, bitmap);
                m_impl->bits           = bits;
                m_impl->surfaceSize    = SIZE{ownerLocalPhysicalRect.width(), ownerLocalPhysicalRect.height()};
            } else
            {
                if (memoryDc != nullptr)
                {
                    DeleteDC(memoryDc);
                }
                if (bitmap != nullptr)
                {
                    DeleteObject(bitmap);
                }
            }
            ReleaseDC(nullptr, screenDc);
            if (m_impl->memoryDc == nullptr)
            {
                return false;
            }
        }

        const int rowBytes = ownerLocalPhysicalRect.width() * 4;
        for (int y = 0; y < ownerLocalPhysicalRect.height(); ++y)
        {
            std::memcpy(static_cast<BYTE *>(m_impl->bits) + static_cast<qsizetype>(y) * rowBytes,
                        pixels.constScanLine(y),
                        static_cast<size_t>(rowBytes));
        }

        const POINT destination{ownerOrigin.x + ownerLocalPhysicalRect.x(), ownerOrigin.y + ownerLocalPhysicalRect.y()};
        return m_impl->commitSurface(destination);
    }

    bool LayeredBorderWindow::moveTo(const QRect &ownerLocalPhysicalRect)
    {
        if (!isValid() || m_impl->memoryDc == nullptr)
        {
            return false;
        }
        // 位置变化也必须重新提交整张层表面：SetWindowPos 只挪 HWND，
        // 某些 DWM/MPO 路径下旧表面会多留几帧，形成“边框拖影”。
        POINT ownerOrigin{};
        if (!ownerPhysicalOrigin(m_impl->owner, ownerOrigin))
        {
            return false;
        }
        if (m_impl->surfaceSize.cx != ownerLocalPhysicalRect.width() || m_impl->surfaceSize.cy != ownerLocalPhysicalRect.height())
        {
            return false;
        }
        const POINT destination{ownerOrigin.x + ownerLocalPhysicalRect.x(), ownerOrigin.y + ownerLocalPhysicalRect.y()};
        return m_impl->commitSurface(destination);
    }

    bool LayeredBorderWindow::show()
    {
        if (!isValid())
        {
            return false;
        }
        ShowWindow(m_impl->hwnd, SW_SHOWNOACTIVATE);
        if (SetWindowPos(m_impl->hwnd, HWND_TOP, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER) == 0)
        {
            // 置顶都没成：收回去，别让上层拿 isVisible() 当「已经上屏」
            ShowWindow(m_impl->hwnd, SW_HIDE);
            m_impl->visible = false;
            return false;
        }
        m_impl->visible = true;
        return true;
    }

    void LayeredBorderWindow::hide()
    {
        if (isValid())
        {
            ShowWindow(m_impl->hwnd, SW_HIDE);
        }
        m_impl->visible = false;
    }

} // namespace GyanisScribe::Platform::Windows
