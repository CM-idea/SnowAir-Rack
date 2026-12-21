#include "EmbeddedAssets.h"
#include "Util.h"

namespace embedded_assets {

View Get(const wchar_t* name)
{
    if (!name || !*name) {
        return {};
    }
    struct Entry { const wchar_t* name; int id; };
    static constexpr Entry kEntries[] = {
        { L"basket.png", 1001 },
        { L"basket_0.png", 1002 },
        { L"basket_1.png", 1003 },
        { L"basket_2.png", 1004 },
        { L"basket_3.png", 1005 },
        { L"envelope.png", 1006 },
        { L"envelope_0_back.png", 1007 },
        { L"envelope_0_front.png", 1008 },
        { L"envelope_1_back.png", 1009 },
        { L"envelope_1_front.png", 1010 },
        { L"envelope_2_back.png", 1011 },
        { L"envelope_2_front.png", 1012 },
        { L"envelope_3_back.png", 1013 },
        { L"envelope_3_front.png", 1014 },
        { L"envelope_back.png", 1015 },
        { L"envelope_front.png", 1016 },
        { L"iconfont.ttf", 1017 },
        { L"letter.png", 1018 },
        { L"NOTICE.txt", 1019 },
        { L"theme_0.png", 1020 },
        { L"theme_1.png", 1021 },
        { L"theme_2.png", 1022 },
        { L"theme_3.png", 1023 },
    };
    int id = 0;
    for (const auto& entry : kEntries) {
        if (_wcsicmp(name, entry.name) == 0) {
            id = entry.id;
            break;
        }
    }
    if (id == 0) {
        return {};
    }
    const HMODULE module = util::GetDllModule();
    if (!module) {
        return {};
    }
    const HRSRC resource = FindResourceW(module, MAKEINTRESOURCEW(id), RT_RCDATA);
    if (!resource) {
        return {};
    }
    const DWORD size = SizeofResource(module, resource);
    const HGLOBAL loaded = LoadResource(module, resource);
    if (size == 0 || !loaded) {
        return {};
    }
    const void* data = LockResource(loaded);
    if (!data) {
        return {};
    }
    return { data, static_cast<size_t>(size) };
}

} /* namespace embedded_assets */
