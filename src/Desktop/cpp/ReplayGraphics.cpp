#include "ReplayGraphics.h"

#include <QGuiApplication>
#include <algorithm>

#ifdef Q_OS_WIN
#include <memory>
#include <rhi/qrhi.h>
#include <rhi/qrhi_platform.h>
#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>
#endif

namespace mr {

int replayAdapterIndex(const QList<ReplayAdapter> &adapters,
                       const std::function<bool(int)> &usableIntegrated)
{
    const bool hasNvidia = std::ranges::any_of(adapters, [](const auto &adapter) {
        return adapter.hardware && adapter.vendor == 0x10de && adapter.dedicatedMemory;
    });
    if (hasNvidia) {
        for (const auto &adapter : adapters) {
            if (adapter.hardware && (adapter.vendor == 0x8086 || adapter.vendor == 0x1002)
                && usableIntegrated(adapter.index))
                return adapter.index;
        }
    }
    return -1;
}

#ifdef Q_OS_WIN
namespace {
using Microsoft::WRL::ComPtr;

bool isUsableIntegratedAdapter(IDXGIFactory1 *factory, int index)
{
    ComPtr<IDXGIAdapter1> adapter;
    if (FAILED(factory->EnumAdapters1(UINT(index), &adapter)))
        return false;

    DXGI_ADAPTER_DESC1 desc{};
    if (FAILED(adapter->GetDesc1(&desc)))
        return false;
    // Test the same RHI and shader requirements as the Quick scene graph.
    // A missing LUID may silently select another adapter, so verify the result.
    QRhiD3D11InitParams params;
    QRhiD3D11NativeHandles requested;
    requested.adapterLuidLow = desc.AdapterLuid.LowPart;
    requested.adapterLuidHigh = desc.AdapterLuid.HighPart;
    std::unique_ptr<QRhi> rhi(QRhi::create(QRhi::D3D11, &params, QRhi::SuppressSmokeTestWarnings, &requested));
    if (!rhi)
        return false;
    const auto *actual = static_cast<const QRhiD3D11NativeHandles *>(rhi->nativeHandles());
    if (!actual || !actual->dev || actual->adapterLuidLow != requested.adapterLuidLow
        || actual->adapterLuidHigh != requested.adapterLuidHigh)
        return false;
    // Both Intel and AMD also make discrete GPUs.
    auto *device = static_cast<ID3D11Device *>(actual->dev);
    D3D11_FEATURE_DATA_D3D11_OPTIONS2 options{};
    return SUCCEEDED(device->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS2, &options, sizeof(options)))
        && options.UnifiedMemoryArchitecture;
}
} // namespace
#endif

bool preferIntegratedGraphicsForReplay()
{
#ifdef Q_OS_WIN
    if (QGuiApplication::platformName() != QLatin1String("windows")
        || qEnvironmentVariableIsSet("QT_D3D_ADAPTER_INDEX")
        || qEnvironmentVariableIsSet("QSG_RHI_PREFER_SOFTWARE_RENDERER")
        || qEnvironmentVariableIsSet("QSG_RHI_BACKEND")
        || (!qEnvironmentVariableIsEmpty("QT_QUICK_BACKEND") && qgetenv("QT_QUICK_BACKEND") != "rhi"))
        return false;

    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
        return false;

    QList<ReplayAdapter> adapters;
    for (int i = 0; ; ++i) {
        ComPtr<IDXGIAdapter1> adapter;
        const HRESULT hr = factory->EnumAdapters1(static_cast<UINT>(i), &adapter);
        if (hr == DXGI_ERROR_NOT_FOUND)
            break;
        DXGI_ADAPTER_DESC1 desc{};
        if (FAILED(hr) || FAILED(adapter->GetDesc1(&desc)))
            return false;
        const bool hardware = !(desc.Flags & (DXGI_ADAPTER_FLAG_SOFTWARE | DXGI_ADAPTER_FLAG_REMOTE));
        adapters.append({.index = i, .vendor = desc.VendorId, .hardware = hardware,
                         .dedicatedMemory = desc.DedicatedVideoMemory > 0});
    }
    const int index = replayAdapterIndex(adapters, [&](int i) {
        return isUsableIntegratedAdapter(factory.Get(), i);
    });
    if (index >= 0 && factory->IsCurrent())
        return qputenv("QT_D3D_ADAPTER_INDEX", QByteArray::number(index));
#endif
    return false;
}

} // namespace mr
