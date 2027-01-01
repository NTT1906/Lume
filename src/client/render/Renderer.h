#pragma once
#include "util/DxUtil.h"
#include <algorithm>
#include <atomic>
#include <mutex>
#include <vector>

class Renderer final {
public:
    Renderer() = default;
    Renderer(Renderer&) = delete;
    Renderer(Renderer&&) = delete;
    ~Renderer();

    bool init(IDXGISwapChain* chain);
    bool hasInitialized() const noexcept { return hasInit.load(std::memory_order_acquire); };
    HRESULT reinit();
    void shutdownForEject();
    void setShouldReinit();
    void setShouldInit();
    void beginResize();
    void endResize() noexcept;
    [[nodiscard]] bool isResizeInProgress() const noexcept {
        return activeResizes.load(std::memory_order_acquire) != 0;
    }
    std::unique_lock<std::recursive_mutex> lock();
    void render();
    bool isDX11ByDefault() { return isDX11; }

    int64_t mcePerf;
    int64_t arpPerf;
    int64_t d2dPerf;
    int64_t d3dPerf;

private:
    [[nodiscard]] ID2D1Bitmap1* currentRenderTarget() const {
        if (!swapChain4 || !d2dCtx || renderTargets.empty()) return nullptr;
        const UINT idx = swapChain4->GetCurrentBackBufferIndex();
        if (idx >= renderTargets.size()) return nullptr;
        return renderTargets[idx];
    }

    static bool clampCopyRect(d2d::Rect const& rc, D2D1_SIZE_U bitmapSize, D2D1_POINT_2U& pt, D2D1_RECT_U& urc) {
        if (bitmapSize.width == 0 || bitmapSize.height == 0) return false;

        const float maxW = static_cast<float>(bitmapSize.width);
        const float maxH = static_cast<float>(bitmapSize.height);
        const float left = std::clamp(rc.left, 0.f, maxW);
        const float top = std::clamp(rc.top, 0.f, maxH);
        const float right = std::clamp(rc.right, 0.f, maxW);
        const float bottom = std::clamp(rc.bottom, 0.f, maxH);
        if (right <= left || bottom <= top) return false;

        urc = D2D1::RectU(static_cast<UINT32>(left), static_cast<UINT32>(top), static_cast<UINT32>(right),
                          static_cast<UINT32>(bottom));
        if (urc.right <= urc.left || urc.bottom <= urc.top) return false;

        pt = D2D1::Point2U(urc.left, urc.top);
        return true;
    }

    bool isDX11 = false;

    std::wstring fontFamily = L"Segoe UI";
    std::wstring fontFamily2 = L"Segoe UI";
    void releaseAllResources(bool flush, bool indep = true, bool dispatchCleanup = true);

    void createTextFormats();
    void releaseTextFormats();

    std::atomic_bool hasInit = false;
    std::atomic_bool shouldReinit = false;
    bool firstInit = false;
    std::atomic_bool shouldInit = false;
    std::atomic<std::uint32_t> activeResizes = 0;
    bool reqCommandQueue = false;
    bool dx12Removed = false;
    bool hasCopiedBitmap = false;

    IDXGISwapChain* gameSwapChain = nullptr;
    IDXGISwapChain4* swapChain4 = nullptr;

    ComPtr<IDXGIDevice> dxgiDevice;

    ComPtr<ID3D12Device> gameDevice12;
    ComPtr<ID3D11Device> gameDevice11;
    ComPtr<ID3D11Device> d3dDevice;
    ComPtr<ID3D12CommandQueue> commandQueue;
    ComPtr<ID3D12CommandQueue> lastFailedCommandQueue;

    ComPtr<ID3D11DeviceContext> d3dCtx;
    ComPtr<ID3D11On12Device> d3d11On12Device;

    ComPtr<ID2D1Factory3> d2dFactory;
    ComPtr<ID2D1Device> d2dDevice;
    ComPtr<ID2D1DeviceContext> d2dCtx;
    ComPtr<IDWriteFactory> dWriteFactory;
    ComPtr<IWICImagingFactory2> wicFactory;

    ComPtr<ID2D1SolidColorBrush> solidBrush;
    ComPtr<ID2D1Effect> shadowEffect;
    ComPtr<ID2D1Effect> affineTransformEffect;
    ComPtr<ID2D1Effect> blurEffect;

    ComPtr<IDWriteTextFormat> primaryFont;
    ComPtr<IDWriteTextFormat> primarySemilight;
    ComPtr<IDWriteTextFormat> primaryLight;
    ComPtr<IDWriteTextFormat> secondaryFont;
    ComPtr<IDWriteTextFormat> secondarySemilight;
    ComPtr<IDWriteTextFormat> secondaryLight;

    std::vector<ID3D12Resource*> d3d12Targets = {};
    std::vector<ID3D11Resource*> d3d11Targets = {};
    std::vector<ID2D1Bitmap1*> renderTargets = {};

    std::vector<ID2D1Bitmap1*> blurBuffers = {};

    std::unordered_map<int64_t, std::pair<IDWriteTextFormat*, ComPtr<IDWriteTextLayout>>> cachedLayouts;

    std::recursive_mutex mutex;
    int bufferCount = 3;
    float deltaTime = 1.f;
    std::chrono::system_clock::time_point lastTime;

public:
    ID2D1Bitmap1* testBitmap;

    enum class FontSelection {
        PrimaryRegular,
        PrimarySemilight,
        PrimaryLight,
        SecondaryRegular,
        SecondarySemilight,
        SecondaryLight,
    };

    void createDeviceIndependentResources();
    void createDeviceDependentResources();

    void releaseDeviceIndependentResources();
    void releaseDeviceResources();

    void updateSecondaryFont(std::wstring family) {
        fontFamily2 = std::move(family);

        refreshTextFormats();
    }

    void refreshTextFormats() {
        if (!dWriteFactory) return;
        auto mutex = lock();
        clearTextCache();
        releaseTextFormats();
        createTextFormats();
    }

    void setDevice11(ID3D11Device* dev) { gameDevice11 = dev; }

    void setDevice12(ID3D12Device* dev) { gameDevice12 = dev; }

    void setCommandQueue(ID3D12CommandQueue* queue);

    void setSwapChain(IDXGISwapChain* chain) noexcept { gameSwapChain = chain; }

    [[nodiscard]] bool isGameSwapChain(IDXGISwapChain* chain) const noexcept { return gameSwapChain == chain; }

    void clearTextCache() { this->cachedLayouts.clear(); }

    [[nodiscard]] std::wstring getFontFamily() { return this->fontFamily; }

    void setFontFamily(std::wstring ws) { this->fontFamily = ws; }

    [[nodiscard]] std::wstring getFontFamily2() { return this->fontFamily2; }

    void setFontFamily2(std::wstring const& f2) { fontFamily2 = f2; }

    [[nodiscard]] D2D1_SIZE_F getScreenSize() {
        return { (float)d2dCtx->GetPixelSize().width, (float)d2dCtx->GetPixelSize().height };
    }

    [[nodiscard]] float getDeltaTime() { return deltaTime; }

    [[nodiscard]] IDWriteTextFormat* getTextFormat(FontSelection selection) {
        switch (selection) {
        case FontSelection::PrimaryRegular:
            return primaryFont.Get();
        case FontSelection::PrimarySemilight:
            return primarySemilight.Get();
        case FontSelection::PrimaryLight:
            return primaryLight.Get();
        case FontSelection::SecondaryRegular:
            return secondaryFont.Get();
        case FontSelection::SecondarySemilight:
            return secondarySemilight.Get();
        case FontSelection::SecondaryLight:
            return secondaryLight.Get();
        default:
            return nullptr;
        }
    }

    [[nodiscard]] ID2D1DeviceContext* getDeviceContext() { return d2dCtx.Get(); }

    [[nodiscard]] ID2D1Device* getDevice() { return d2dDevice.Get(); }

    [[nodiscard]] ID2D1SolidColorBrush* getSolidBrush() { return solidBrush.Get(); }

    [[nodiscard]] ID2D1Factory3* getFactory() { return d2dFactory.Get(); }

    [[nodiscard]] IDWriteFactory* getDWriteFactory() { return dWriteFactory.Get(); }

    // Returns a borrowed pointer to the internal blur buffer, or nullptr on failure.
    [[nodiscard]] ID2D1Bitmap1* getCopiedBitmap() {
        ID2D1Bitmap1* myBitmap = currentRenderTarget();
        if (!myBitmap || blurBuffers.empty() || !blurBuffers[0]) return nullptr;

        ID2D1Bitmap1* newBitmap = blurBuffers[0];
        if (!hasCopiedBitmap) {
            if (FAILED(newBitmap->CopyFromBitmap(nullptr, myBitmap, nullptr))) return nullptr;
            hasCopiedBitmap = true;
        }
        return newBitmap;
    }

    // Returns a new owned bitmap (caller must Release), or nullptr on failure.
    [[nodiscard]] ID2D1Bitmap1* copyCurrentBitmap() {
        ID2D1Bitmap1* myBitmap = currentRenderTarget();
        if (!myBitmap) return nullptr;

        D2D1_SIZE_U bitmapSize = myBitmap->GetPixelSize();
        D2D1_PIXEL_FORMAT pixelFormat = myBitmap->GetPixelFormat();

        ID2D1Bitmap1* newBitmap = nullptr;
        HRESULT hr = d2dCtx->CreateBitmap(bitmapSize, nullptr, 0,
                                          D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, pixelFormat), &newBitmap);
        if (FAILED(hr) || !newBitmap) return nullptr;

        hr = newBitmap->CopyFromBitmap(nullptr, myBitmap, nullptr);
        if (FAILED(hr)) {
            SafeRelease(&newBitmap);
            return nullptr;
        }
        return newBitmap;
    }

    // Returns a new owned bitmap (caller must Release), or nullptr on failure.
    [[nodiscard]] ID2D1Bitmap1* getCopiedBitmap(d2d::Rect const& rc) {
        ID2D1Bitmap1* myBitmap = currentRenderTarget();
        if (!myBitmap) return nullptr;

        D2D1_SIZE_U bitmapSize = myBitmap->GetPixelSize();
        D2D1_POINT_2U pt {};
        D2D1_RECT_U urc {};
        if (!clampCopyRect(rc, bitmapSize, pt, urc)) return nullptr;

        D2D1_PIXEL_FORMAT pixelFormat = myBitmap->GetPixelFormat();
        ID2D1Bitmap1* newBitmap = nullptr;
        HRESULT hr = d2dCtx->CreateBitmap(bitmapSize, nullptr, 0,
                                          D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, pixelFormat), &newBitmap);
        if (FAILED(hr) || !newBitmap) return nullptr;

        hr = newBitmap->CopyFromBitmap(&pt, myBitmap, &urc);
        if (FAILED(hr)) {
            SafeRelease(&newBitmap);
            return nullptr;
        }
        return newBitmap;
    }

    bool getCopiedBitmap(ID2D1Bitmap1*& bmp, d2d::Rect const& rc) {
        ID2D1Bitmap1* myBitmap = currentRenderTarget();
        if (!myBitmap || !bmp) return false;

        D2D1_POINT_2U pt {};
        D2D1_RECT_U urc {};
        if (!clampCopyRect(rc, myBitmap->GetPixelSize(), pt, urc)) return false;

        return SUCCEEDED(bmp->CopyFromBitmap(&pt, myBitmap, &urc));
    }

    bool getCopiedBitmap(ID2D1Bitmap1*& bmp) {
        ID2D1Bitmap1* myBitmap = currentRenderTarget();
        if (!myBitmap || !bmp) return false;
        return SUCCEEDED(bmp->CopyFromBitmap(nullptr, myBitmap, nullptr));
    }

    [[nodiscard]] ID2D1Effect*& getShadowEffect() { return *shadowEffect.GetAddressOf(); }

    [[nodiscard]] ID2D1Effect*& getAffineTransformEffect() { return *affineTransformEffect.GetAddressOf(); }

    [[nodiscard]] ID2D1Effect*& getBlurEffect() { return *blurEffect.GetAddressOf(); }

    [[nodiscard]] ID2D1Bitmap1* getBitmap() {
        auto buf = swapChain4->GetCurrentBackBufferIndex();
        return this->renderTargets[buf];
    }

    [[nodiscard]] ID2D1Bitmap1* getBlurBitmap() { return getCopiedBitmap(); }

    [[nodiscard]] IWICImagingFactory2* getImagingFactory() { return this->wicFactory.Get(); }

    [[nodiscard]] ComPtr<IDWriteTextLayout> getLayout(IDWriteTextFormat* fmt, std::wstring const& str,
                                                      bool cache = false);
};
