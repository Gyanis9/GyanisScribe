#include "Platform/Windows/GpuStageWindow.h"

#include <d2d1_1.h>
#include <d3d11.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <iterator>
#include <mutex>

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
    } // namespace

    struct GpuStageWindow::Impl
    {
        HWND hwnd = nullptr; ///< 原生窗口，destroy() 里销毁

        ComPtr<ID3D11Device>       device;     ///< D3D11 设备，BGRA 支持
        ComPtr<IDXGIDevice>        dxgiDevice; ///< 建交换链与 D2D 设备用
        ComPtr<IDXGISwapChain1>    swapChain;  ///< 本窗的 flip-discard 交换链
        ComPtr<ID2D1Factory1>      d2dFactory; ///< D2D 工厂
        ComPtr<ID2D1Device>        d2dDevice;  ///< D2D 设备
        ComPtr<ID2D1DeviceContext> d2dContext; ///< D2D 上下文，后续任务往这里画

        /// 先放交换链再放设备：交换链还会引用建它的设备
        void releaseDevices()
        {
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
        if (screenLogical.isEmpty() || dpr <= 0.0)
        {
            return false;
        }

        const QRect physical{qRound(screenLogical.x() * dpr), qRound(screenLogical.y() * dpr), qRound(screenLogical.width() * dpr), qRound(screenLogical.height() * dpr)};
        if (physical.width() <= 0 || physical.height() <= 0)
        {
            return false;
        }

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

        constexpr D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
        HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, static_cast<UINT>(std::size(levels)),
                                       D3D11_SDK_VERSION, m_impl->device.GetAddressOf(), nullptr, nullptr);
        if (FAILED(hr))
        {
            destroy();
            return false;
        }
        hr = m_impl->device.As(&m_impl->dxgiDevice);
        if (FAILED(hr))
        {
            destroy();
            return false;
        }

        ComPtr<IDXGIAdapter> adapter;
        hr = m_impl->dxgiDevice->GetAdapter(&adapter);
        if (FAILED(hr))
        {
            destroy();
            return false;
        }
        ComPtr<IDXGIFactory2> factory;
        hr = adapter->GetParent(IID_PPV_ARGS(&factory));
        if (FAILED(hr))
        {
            destroy();
            return false;
        }

        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Width       = static_cast<UINT>(physical.width());
        desc.Height      = static_cast<UINT>(physical.height());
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
            destroy();
            return false;
        }

        const D2D1_FACTORY_OPTIONS d2dOptions{};
        hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &d2dOptions, reinterpret_cast<void **>(m_impl->d2dFactory.GetAddressOf()));
        if (FAILED(hr))
        {
            destroy();
            return false;
        }
        hr = m_impl->d2dFactory->CreateDevice(m_impl->dxgiDevice.Get(), m_impl->d2dDevice.GetAddressOf());
        if (FAILED(hr))
        {
            destroy();
            return false;
        }
        hr = m_impl->d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, m_impl->d2dContext.GetAddressOf());
        if (FAILED(hr))
        {
            destroy();
            return false;
        }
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

} // namespace GyanisScribe::Platform::Windows
