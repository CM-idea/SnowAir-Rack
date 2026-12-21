#include "Graphics.h"
#include "Image.h"

bool Graphics::Init()
{
    if (d2d_ && dwrite_ && images_) {
        return true;
    }

    D2D1_FACTORY_OPTIONS options{};
#if defined(_DEBUG)
    options.debugLevel = D2D1_DEBUG_LEVEL_INFORMATION;
#endif
    HRESULT hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory),
                                   &options, reinterpret_cast<void**>(d2d_.GetAddressOf()));
    if (FAILED(hr)) {
        RackLog(L"Graphics: D2D1CreateFactory failed 0x%08X", static_cast<unsigned>(hr));
        return false;
    }

    hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                             reinterpret_cast<IUnknown**>(dwrite_.GetAddressOf()));
    if (FAILED(hr)) {
        RackLog(L"Graphics: DWriteCreateFactory failed 0x%08X", static_cast<unsigned>(hr));
        d2d_.Reset();
        return false;
    }

    // The icon font ships as an RCDATA resource inside rack.dll. Register an in-memory
    // font loader once so RackView and ClipboardBubble can wrap those bytes in an
    // IDWriteFontFile without extracting anything to disk or mapping an external file.
    if (SUCCEEDED(dwrite_.As(&dwrite5_)) && dwrite5_) {
        hr = dwrite5_->CreateInMemoryFontFileLoader(fontLoader_.GetAddressOf());
        if (SUCCEEDED(hr) && fontLoader_ &&
            SUCCEEDED(dwrite_->RegisterFontFileLoader(fontLoader_.Get()))) {
            fontLoaderRegistered_ = true;
        }
        else {
            RackLog(L"Graphics: in-memory font loader unavailable (0x%08X)",
                    static_cast<unsigned>(hr));
            fontLoader_.Reset();
            dwrite5_.Reset();
        }
    }
    else {
        RackLog(L"Graphics: IDWriteFactory5 unavailable; embedded icon font disabled");
        dwrite5_.Reset();
    }

    images_ = std::make_unique<ImageLoader>();
    if (!images_->Init()) {
        RackLog(L"Graphics: WIC initialization failed");
        images_.reset();
        ReleaseFontLoader();
        dwrite_.Reset();
        d2d_.Reset();
        return false;
    }
    return true;
}

void Graphics::Shutdown()
{
    if (images_) {
        images_->Shutdown();
        images_.reset();
    }
    ReleaseFontLoader();
    dwrite_.Reset();
    d2d_.Reset();
}

void Graphics::ReleaseFontLoader()
{
    if (fontLoaderRegistered_ && dwrite_ && fontLoader_) {
        dwrite_->UnregisterFontFileLoader(fontLoader_.Get());
    }
    fontLoaderRegistered_ = false;
    fontLoader_.Reset();
    dwrite5_.Reset();
}

HRESULT Graphics::CreateMemoryFontFile(const void* data, UINT32 size, IDWriteFontFile** out) const
{
    if (!out) {
        return E_POINTER;
    }
    *out = nullptr;
    if (!fontLoader_ || !dwrite_ || !data || size == 0) {
        return E_NOINTERFACE;
    }
    return fontLoader_->CreateInMemoryFontFileReference(
        dwrite_.Get(), data, size, nullptr, out);
}
