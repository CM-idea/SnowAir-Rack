#pragma once

#include "Common.h"

/* Runtime images / fonts are compiled into rack.dll as RCDATA resources.
   Names are the original file names under assets/ (for example "basket.png"). */
namespace embedded_assets {

struct View {
    const void* data = nullptr;
    size_t size = 0;

    bool valid() const { return data != nullptr && size > 0; }
};

View Get(const wchar_t* name);

} /* namespace embedded_assets */
