#pragma once

#include "Common.h"
#include <dwrite_3.h>

class ImageLoader;

class Graphics {
public:
    bool Init();
    void Shutdown();

    ID2D1Factory* d2d() const { return d2d_.Get(); }
    IDWriteFactory* dwrite() const { return dwrite_.Get(); }
    ImageLoader& images() { return *images_; }
    /* Wraps bytes embedded in rack.dll as an IDWriteFontFile without touching disk. */
    HRESULT CreateMemoryFontFile(const void* data, UINT32 size, IDWriteFontFile** out) const;

private:
    void ReleaseFontLoader();
    ComPtr<ID2D1Factory> d2d_;
    ComPtr<IDWriteFactory> dwrite_;
    ComPtr<IDWriteFactory5> dwrite5_;
    ComPtr<IDWriteInMemoryFontFileLoader> fontLoader_;
    bool fontLoaderRegistered_ = false;
    std::unique_ptr<ImageLoader> images_;
};
