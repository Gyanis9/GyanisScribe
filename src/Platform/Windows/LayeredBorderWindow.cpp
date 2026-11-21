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
        bool visible = false;   ///< show()/hide() 之后的状态，仅用于 isVisible()
    };

    LayeredBorderWindow::LayeredBorderWindow(const quintptr ownerWindow) : m_impl{std::make_unique<Impl>()}
    {
        ensureWindowClassRegistered();
        m_impl->hwnd = CreateWindowExW(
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

    bool LayeredBorderWindow::setContent(const QImage &pixels, const QRect &physicalRect)
    {
        if (!isValid() || pixels.format() != QImage::Format_ARGB32_Premultiplied || pixels.size() != physicalRect.size() || physicalRect.isEmpty())
        {
            return false;
        }

        const HDC screenDc = GetDC(nullptr);
        if (screenDc == nullptr)
        {
            return false;
        }

        BITMAPINFO bitmapInfo{};
        bitmapInfo.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
        bitmapInfo.bmiHeader.biWidth       = physicalRect.width();
        bitmapInfo.bmiHeader.biHeight      = -physicalRect.height(); // 负高=自上而下，与 QImage 行序一致
        bitmapInfo.bmiHeader.biPlanes      = 1;
        bitmapInfo.bmiHeader.biBitCount    = 32;
        bitmapInfo.bmiHeader.biCompression = BI_RGB;

        void         *bits     = nullptr;
        const HBITMAP bitmap   = CreateDIBSection(screenDc, &bitmapInfo, DIB_RGB_COLORS, &bits, nullptr, 0);
        const HDC     memoryDc = CreateCompatibleDC(screenDc);
        bool          updated  = false;
        if (bitmap != nullptr && memoryDc != nullptr && bits != nullptr)
        {
            const HGDIOBJ previous = SelectObject(memoryDc, bitmap);
            const int     rowBytes = physicalRect.width() * 4;
            for (int y = 0; y < physicalRect.height(); ++y)
            {
                std::memcpy(static_cast<BYTE *>(bits) + static_cast<qsizetype>(y) * rowBytes,
                            pixels.constScanLine(y),
                            static_cast<size_t>(rowBytes));
            }
            POINT         destination{physicalRect.x(), physicalRect.y()};
            SIZE          size{physicalRect.width(), physicalRect.height()};
            POINT         source{0, 0};
            BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
            updated = UpdateLayeredWindow(m_impl->hwnd, nullptr, &destination, &size, memoryDc, &source, 0, &blend, ULW_ALPHA) != 0;
            SelectObject(memoryDc, previous);
        }
        if (memoryDc != nullptr)
        {
            DeleteDC(memoryDc);
        }
        if (bitmap != nullptr)
        {
            DeleteObject(bitmap);
        }
        ReleaseDC(nullptr, screenDc);
        return updated;
    }

    bool LayeredBorderWindow::moveTo(const QRect &physicalRect)
    {
        if (!isValid())
        {
            return false;
        }
        return SetWindowPos(m_impl->hwnd, HWND_TOP, physicalRect.x(), physicalRect.y(), 0, 0,
                            SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER) != 0;
    }

    void LayeredBorderWindow::show()
    {
        if (!isValid())
        {
            return;
        }
        ShowWindow(m_impl->hwnd, SW_SHOWNOACTIVATE);
        SetWindowPos(m_impl->hwnd, HWND_TOP, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        m_impl->visible = true;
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
