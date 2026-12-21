#include "ClipboardBubble.h"
#include "CardType.h"
#include "EmbeddedAssets.h"
#include "Storage.h"
#include "MiniJson.h"
#include "Util.h"
#include "ClipEmojiData.h"

#include <commctrl.h>
#include <imm.h>

#include <chrono>
#include <ctime>
#include <cwctype>
#include <filesystem>
#include <set>

namespace {

/* 可选宿主导出：多文件条目返回 '\n' 分隔的全部路径。旧宿主没有就回退单 path。 */
using EntryPathsFn = int (*)(void* user, int index, wchar_t* out, int capacity);

EntryPathsFn HostEntryPaths()
{
    static EntryPathsFn fn = []() -> EntryPathsFn {
        HMODULE host = GetModuleHandleW(nullptr);
        return host ? reinterpret_cast<EntryPathsFn>(
                          GetProcAddress(host, "SnowAirEntryPaths"))
                    : nullptr;
    }();
    return fn;
}

/* 可选宿主导出：该条目是否为动图。旧宿主没有就按文件头自己判。 */
using EntryAnimatedFn = int (*)(void* user, int index);
EntryAnimatedFn HostEntryAnimated()
{
    static EntryAnimatedFn fn = []() -> EntryAnimatedFn {
        HMODULE host = GetModuleHandleW(nullptr);
        return host ? reinterpret_cast<EntryAnimatedFn>(
                          GetProcAddress(host, "SnowAirEntryAnimated"))
                    : nullptr;
    }();
    return fn;
}

/* 可选宿主导出：条目附带的图片（图文合一记录）路径，'\n' 分隔。
   旧宿主 / 正式版 SnowAir 暂时没有这个导出，回退到按 id 扫描缓存 Clipboard 目录。 */
using EntryAttachedFn = int (*)(void* user, int index, wchar_t* out, int capacity);
EntryAttachedFn HostEntryAttached()
{
    static EntryAttachedFn fn = []() -> EntryAttachedFn {
        HMODULE host = GetModuleHandleW(nullptr);
        return host ? reinterpret_cast<EntryAttachedFn>(
                          GetProcAddress(host, "SnowAirEntryAttachedImages"))
                    : nullptr;
    }();
    return fn;
}

/* 可选宿主导出：轻雪剪切板的收藏 / 置顶标志与切换（bit0 收藏，bit1 置顶）。
   旧宿主没有这两个导出就不显示这两个按钮，不把状态存到插件自己的数据里。 */
using EntryFlagsFn = int (*)(void* user, int index);
using EntrySetFlagFn = int (*)(void* user, int index, int flag, int on);
EntryFlagsFn HostEntryFlags()
{
    static EntryFlagsFn fn = []() -> EntryFlagsFn {
        HMODULE host = GetModuleHandleW(nullptr);
        return host ? reinterpret_cast<EntryFlagsFn>(
                          GetProcAddress(host, "SnowAirEntryFlags"))
                    : nullptr;
    }();
    return fn;
}
EntrySetFlagFn HostEntrySetFlag()
{
    static EntrySetFlagFn fn = []() -> EntrySetFlagFn {
        HMODULE host = GetModuleHandleW(nullptr);
        return host ? reinterpret_cast<EntrySetFlagFn>(
                          GetProcAddress(host, "SnowAirEntrySetFlag"))
                    : nullptr;
    }();
    return fn;
}
bool HostEntryFlagsAvailable()
{
    return HostEntryFlags() != nullptr && HostEntrySetFlag() != nullptr;
}

/* 可选宿主导出：分类/搜索下推到宿主的 SQLite，滚到底再取下一页。
   返回值统一是「当前宿主里有多少条」（已加载窗口），老宿主没有就是 nullptr。 */
using ClipFilterFn = int (*)(void* user, int kind, const wchar_t* tag, const wchar_t* query);
using ClipLoadMoreFn = int (*)(void* user);
using ClipHasMoreFn = int (*)(void* user);

ClipFilterFn HostClipFilter()
{
    static ClipFilterFn fn = []() -> ClipFilterFn {
        HMODULE host = GetModuleHandleW(nullptr);
        return host ? reinterpret_cast<ClipFilterFn>(
                          GetProcAddress(host, "SnowAirClipboardApplyFilter"))
                    : nullptr;
    }();
    return fn;
}

ClipLoadMoreFn HostClipLoadMore()
{
    static ClipLoadMoreFn fn = []() -> ClipLoadMoreFn {
        HMODULE host = GetModuleHandleW(nullptr);
        return host ? reinterpret_cast<ClipLoadMoreFn>(
                          GetProcAddress(host, "SnowAirClipboardLoadMore"))
                    : nullptr;
    }();
    return fn;
}

ClipHasMoreFn HostClipHasMore()
{
    static ClipHasMoreFn fn = []() -> ClipHasMoreFn {
        HMODULE host = GetModuleHandleW(nullptr);
        return host ? reinterpret_cast<ClipHasMoreFn>(
                          GetProcAddress(host, "SnowAirClipboardHasMore"))
                    : nullptr;
    }();
    return fn;
}

/* 宿主缓存里的 512px 缩略图（<Cache>\Images\Thumb\<id>.png，和轻雪剪切板面板
   用的是同一份）。卡片优先加载它，省得每次为小卡片解一张原图；找不到再退回原图。 */
std::wstring HostCachedThumb(const std::wstring& id)
{
    if (id.empty() || id.find_first_of(L"\\/:") != std::wstring::npos) {
        return {};
    }
    const std::wstring root = util::SnowAirCacheRoot();
    if (root.empty()) {
        return {};
    }
    const std::wstring path = util::JoinPath(
        util::JoinPath(util::JoinPath(root, L"Images"), L"Thumb"), id + L".png");
    return util::FileExists(path) ? path : std::wstring{};
}

constexpr float kBubbleW = 380.0f;
constexpr float kArrowH = 9.0f;
constexpr float kPad = 12.0f;
constexpr float kSearchH = 32.0f;
constexpr float kPlusW = 32.0f;
constexpr float kPlusGap = 8.0f;
constexpr float kChipH = 28.0f;
constexpr float kChipGap = 6.0f;
constexpr float kChipPadX = 10.0f;
constexpr float kGap = 10.0f;
constexpr float kCardGap = 8.0f;
constexpr float kCardPadX = 10.0f;
constexpr float kCardPadY = 10.0f;
constexpr float kCardHeaderH = 20.0f;
constexpr float kCardHeaderTop = 10.0f;
constexpr float kCardHeaderGap = 2.0f;
constexpr float kCardTagH = 16.0f;
constexpr float kCardTagGap = 12.0f;
constexpr float kTagChipGap = 6.0f;
constexpr float kActionSize = 20.0f;
constexpr float kActionGap = 4.0f;
constexpr float kThumbW = 96.0f;
constexpr float kThumbH = 48.0f;
constexpr float kPanelH = 550.0f;
constexpr UINT_PTR kCaretTimer = 0x51;
/* 搜索用的完整正文上限（字符）；卡片显示仍用宿主给的 240 字 label。 */
constexpr int kSearchTextCap = 16384;
/* 多文件路径 / 条目 id 的取回缓冲区。 */
constexpr int kEntryPathsCap = 16384;
constexpr int kEntryIdCap = 128;

/* 轻雪 clipboard 的内置分类（和宿主 ClipboardCategory.h 的 builtin 编号完全一致）。
   chip 文案也沿用宿主中文默认名（ClipCategories 里的 names 改名会覆盖它）。 */
struct BuiltinChipDef {
    int builtin;
    const wchar_t* key;
    const wchar_t* name;
};
constexpr BuiltinChipDef kBuiltinChips[] = {
    {0, L"all", L"全部"},       {1, L"screenshot", L"截图"},
    {2, L"text", L"文字"},       {3, L"image", L"图片"},
    {4, L"files", L"文件"},      {5, L"record", L"录屏"},
    {6, L"other", L"其他"},      {7, L"pin", L"贴图"},
    {8, L"favorite", L"收藏"},   {9, L"color", L"色值"},
    {10, L"link", L"链接"},
};
constexpr int kBuiltinChipCount = static_cast<int>(sizeof(kBuiltinChips) / sizeof(kBuiltinChips[0]));
/* 宿主 BuildCategories 的默认顺序和默认隐藏组。 */
constexpr int kDefaultBuiltinOrder[] = {0, 1, 2, 3, 4, 8, 5, 6, 7, 9, 10};

const BuiltinChipDef* BuiltinChipById(int builtin)
{
    for (const auto& def : kBuiltinChips) {
        if (def.builtin == builtin) return &def;
    }
    return nullptr;
}

int BuiltinIdFromKey(const std::wstring& key)
{
    for (const auto& def : kBuiltinChips) {
        if (key == def.key) return def.builtin;
    }
    return -1;
}

std::wstring BuiltinKeyOf(int builtin)
{
    const BuiltinChipDef* def = BuiltinChipById(builtin);
    return def ? std::wstring(def->key) : std::wstring{};
}

std::wstring BuiltinDefaultName(int builtin)
{
    const BuiltinChipDef* def = BuiltinChipById(builtin);
    return def ? std::wstring(def->name) : std::wstring{};
}

std::wstring Lower(std::wstring text)
{
    for (auto& ch : text) ch = static_cast<wchar_t>(towlower(ch));
    return text;
}

std::wstring Trim(std::wstring text)
{
    while (!text.empty() && (text.back() == L' ' || text.back() == L'\r' || text.back() == L'\n'))
        text.pop_back();
    size_t start = 0;
    while (start < text.size() && (text[start] == L' ' || text[start] == L'\r' || text[start] == L'\n'))
        ++start;
    return text.substr(start);
}

std::vector<std::wstring> SplitLines(const std::wstring& text)
{
    std::vector<std::wstring> out;
    size_t start = 0;
    while (start <= text.size()) {
        size_t pos = text.find(L'\n', start);
        if (pos == std::wstring::npos) pos = text.size();
        std::wstring part = Trim(text.substr(start, pos - start));
        if (!part.empty()) out.push_back(std::move(part));
        if (pos == text.size()) break;
        start = pos + 1;
    }
    return out;
}

std::wstring JoinLines(const std::vector<std::wstring>& items)
{
    std::wstring out;
    for (const auto& item : items) {
        if (item.empty()) continue;
        if (!out.empty()) out.push_back(L'\n');
        out += item;
    }
    return out;
}

/* clipCategories 里的 custom / order / hidden 都是逗号分隔的字符串。 */
std::vector<std::wstring> SplitCommaList(const std::wstring& text)
{
    std::vector<std::wstring> names;
    size_t start = 0;
    while (start <= text.size()) {
        const size_t comma = text.find(L',', start);
        const std::wstring part = Trim(text.substr(
            start, comma == std::wstring::npos ? std::wstring::npos : comma - start));
        if (!part.empty()) names.push_back(part);
        if (comma == std::wstring::npos) break;
        start = comma + 1;
    }
    return names;
}

std::wstring FormatWhen(long long ms)
{
    if (ms <= 0) return L"";
    const time_t tt = static_cast<time_t>(ms / 1000);
    struct tm local {};
    localtime_s(&local, &tt);
    const long long now =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count();
    wchar_t buf[64]{};
    if (now - ms < 365LL * 24 * 3600 * 1000) {
        wcsftime(buf, 64, L"%Y-%m-%d %H:%M", &local);
    } else {
        wcsftime(buf, 64, L"%Y-%m-%d", &local);
    }
    return buf;
}

std::wstring FormatDuration(int seconds)
{
    if (seconds <= 0) return L"";
    wchar_t buf[32]{};
    if (seconds >= 3600) {
        swprintf_s(buf, L"%d:%02d:%02d", seconds / 3600, (seconds % 3600) / 60, seconds % 60);
    } else {
        swprintf_s(buf, L"%02d:%02d", seconds / 60, seconds % 60);
    }
    return buf;
}

/* 录屏 / 视频卡片的元信息：1920×1080 · 00:42（和轻雪剪切板一致）。 */
std::wstring FormatVideoMeta(int width, int height, int duration)
{
    std::wstring out;
    if (width > 0 && height > 0) {
        out = std::to_wstring(width) + L"×" + std::to_wstring(height);
    }
    if (duration > 0) {
        if (!out.empty()) out += L" · ";
        out += FormatDuration(duration);
    }
    return out;
}

/* 图文卡里单张图片的缩略图尺寸（逻辑像素，未乘 scale）：
   按原图比例装进 80×80 以内，极扁 / 极窄的图保一个最小边，保证还点得中。 */
D2D1_SIZE_F AttachedThumbSize(int width, int height)
{
    constexpr float kMax = 80.0f;
    constexpr float kMinSide = 28.0f;
    float fw = static_cast<float>(width > 0 ? width : 4);
    float fh = static_cast<float>(height > 0 ? height : 3);
    const float fit = std::min(kMax / fw, kMax / fh);
    float tw = fw * fit;
    float th = fh * fit;
    if (tw < kMinSide) { th *= kMinSide / tw; tw = kMinSide; }
    if (th < kMinSide) { tw *= kMinSide / th; th = kMinSide; }
    return D2D1::SizeF(std::min(tw, kMax), std::min(th, kMax));
}

std::wstring FileNameOf(const std::wstring& path)
{
    if (path.empty()) return L"";
    return std::filesystem::path(path).filename().wstring();
}

std::wstring FolderNameOf(const std::wstring& path)
{
    if (path.empty()) return L"";
    const auto parent = std::filesystem::path(path).parent_path();
    if (parent.empty()) return L"";
    return parent.filename().wstring();
}

void DrawTextLayoutBlock(IDWriteFactory* dwrite, ID2D1RenderTarget* target,
                         const std::wstring& text, IDWriteTextFormat* format,
                         const D2D1_RECT_F& rect, ID2D1Brush* brush, bool wrap)
{
    if (!dwrite || !format || text.empty()) return;
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(dwrite->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()),
                                        format, rect.right - rect.left,
                                        rect.bottom - rect.top,
                                        layout.GetAddressOf())) ||
        !layout) {
        return;
    }
    layout->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
    layout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    DWRITE_TRIMMING trimming{};
    trimming.granularity = DWRITE_TRIMMING_GRANULARITY_CHARACTER;
    ComPtr<IDWriteInlineObject> ellipsis;
    if (SUCCEEDED(dwrite->CreateEllipsisTrimmingSign(format, ellipsis.GetAddressOf())) &&
        ellipsis) {
        layout->SetTrimming(&trimming, ellipsis.Get());
    }
    target->DrawTextLayout(D2D1::Point2F(rect.left, rect.top), layout.Get(), brush,
                           D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

} /* namespace */

HHOOK ClipboardBubble::mouseHook_ = nullptr;
ClipboardBubble* ClipboardBubble::hookOwner_ = nullptr;

ClipboardBubble::ClipboardBubble() = default;

ClipboardBubble::~ClipboardBubble()
{
    Close();
    DestroyModalEdit();
    DestroyNoteEdit();
    DestroySearchEdit();
    if (editBrush_) {
        DeleteObject(editBrush_);
        editBrush_ = nullptr;
    }
    if (mouseHook_) {
        UnhookWindowsHookEx(mouseHook_);
        mouseHook_ = nullptr;
    }
    if (hookOwner_ == this) hookOwner_ = nullptr;
}

LRESULT CALLBACK ClipboardBubble::MouseHookProc(int code, WPARAM wParam, LPARAM lParam)
{
    if (code == HC_ACTION && (wParam == WM_LBUTTONDOWN || wParam == WM_RBUTTONDOWN) &&
        hookOwner_ && hookOwner_->hwnd()) {
        const auto* mouse = reinterpret_cast<MSLLHOOKSTRUCT*>(lParam);
        RECT rc{};
        GetWindowRect(hookOwner_->hwnd(), &rc);
        if (mouse && !PtInRect(&rc, mouse->pt)) {
            /* 点的是开关按钮（信封）：交给按钮自己的开关逻辑，外点关闭不介入。 */
            if (hookOwner_->ignoreOutside_ && hookOwner_->ignoreOutside_(mouse->pt)) {
                return CallNextHookEx(nullptr, code, wParam, lParam);
            }
            PostMessageW(hookOwner_->hwnd(), WM_APP + 1,
                         0, 0);
        }
    }
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

bool ClipboardBubble::Init(Graphics* graphics, const SnowAirHost* host)
{
    host_ = host;
    if (!Create(graphics, util::GetDllModule(), L"SnowAirClipBubble", L"SnowAir Clipboard")) {
        return false;
    }
    LoadIcons();
    CreateSearchEdit();
    LoadCategories();
    return true;
}

void ClipboardBubble::LoadIcons()
{
    if (iconFace_ || !graphics_ || !graphics_->dwrite()) return;
    const auto font = embedded_assets::Get(L"iconfont.ttf");
    if (!font.valid()) {
        RackLog(L"ClipboardBubble: embedded iconfont.ttf missing");
        return;
    }
    ComPtr<IDWriteFontFile> file;
    if (FAILED(graphics_->CreateMemoryFontFile(
            font.data, static_cast<UINT32>(font.size), file.GetAddressOf())) || !file) {
        return;
    }
    IDWriteFontFile* files[] = {file.Get()};
    if (FAILED(graphics_->dwrite()->CreateFontFace(
            DWRITE_FONT_FACE_TYPE_TRUETYPE, 1, files, 0, DWRITE_FONT_SIMULATIONS_NONE,
            iconFace_.GetAddressOf())) ||
        !iconFace_) {
        return;
    }
    BuildGlyph(0xE647, iconCopy_);    // copy
    BuildGlyph(0xE65B, iconDelete_);  // delete
    BuildGlyph(0xE612, iconPeg_);     // hang on the rack
    BuildGlyph(0xE61D, iconText_);    // text
    BuildGlyph(0xE675, iconImage_);   // image
    BuildGlyph(0xE61C, iconFiles_);   // folder
    BuildGlyph(0xE686, iconVideo_);   // 视频（与晾衣架视频卡片同一个字形）
    BuildGlyph(0xE66D, iconGear_);    // filter（分类设置）
    BuildGlyph(0xE640, iconDrag_);    // drag handle
    BuildGlyph(0xE681, iconStar_);    // 未收藏（空心星）
    BuildGlyph(0xE69B, iconFavorite_);// 已收藏（实心星）
    BuildGlyph(0xE69C, iconPinTop_);  // 置顶（和剪切板卡片右下角同一个字形）
    BuildGlyph(0xE672, iconForbid_);  // 无图标（禁止）
}

void ClipboardBubble::BuildGlyph(uint32_t codepoint, ComPtr<ID2D1PathGeometry>& out)
{
    if (!iconFace_ || !graphics_ || !graphics_->d2d()) return;
    ComPtr<ID2D1PathGeometry> geometry;
    if (FAILED(graphics_->d2d()->CreatePathGeometry(geometry.GetAddressOf())) || !geometry) {
        return;
    }
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(geometry->Open(sink.GetAddressOf())) || !sink) return;
    UINT16 glyph = 0;
    if (iconFace_->GetGlyphIndices(&codepoint, 1, &glyph) != S_OK) return;
    FLOAT advance = 0.0f;
    auto* writeSink = reinterpret_cast<IDWriteGeometrySink*>(sink.Get());
    const HRESULT hr = iconFace_->GetGlyphRunOutline(100.0f, &glyph, &advance, nullptr, 1,
                                                     FALSE, FALSE, writeSink);
    sink->Close();
    if (SUCCEEDED(hr)) out = geometry;
}

void ClipboardBubble::DrawGlyph(ID2D1RenderTarget* target, ID2D1PathGeometry* glyph,
                                D2D1_POINT_2F center, float size, ID2D1Brush* brush)
{
    if (!target || !glyph || !brush) return;
    D2D1_RECT_F bounds{};
    if (FAILED(glyph->GetBounds(D2D1::Matrix3x2F::Identity(), &bounds))) return;
    const float width = std::max(1.0f, bounds.right - bounds.left);
    const float height = std::max(1.0f, bounds.bottom - bounds.top);
    const float scale = size / std::max(width, height);
    D2D1_MATRIX_3X2_F saved{};
    target->GetTransform(&saved);
    target->SetTransform(D2D1::Matrix3x2F::Scale(scale, scale) *
                         D2D1::Matrix3x2F::Translation(
                             center.x - (bounds.left + bounds.right) * 0.5f * scale,
                             center.y - (bounds.top + bounds.bottom) * 0.5f * scale));
    target->FillGeometry(glyph, brush);
    target->SetTransform(saved);
}

/* ------------------------------------------------------------------ */
/* 数据 */
/* ------------------------------------------------------------------ */

std::wstring ClipboardBubble::EntryContentKey(const Entry& entry)
{
    if (entry.kind == SNOWAIR_ENTRY_TEXT) {
        return L"t|" + (entry.text.empty() ? entry.label : entry.text);
    }
    if (entry.kind == SNOWAIR_ENTRY_IMAGE && !entry.path.empty()) {
        const auto cached = contentHashes_.find(entry.path);
        if (cached != contentHashes_.end()) {
            return L"i|" + std::to_wstring(cached->second);
        }
        /* 文件指纹：只读头部 64 KB 参与哈希，再混进文件大小。
         *
         * 以前整文件读一遍做 FNV：记录一多（几百张 2K/3K 截图）就要在打开面板时
         * 同步读几百 MB，机械盘 / 网络盘上直接卡到秒级。去重只需要区分「同一张图」，
         * 图片头 64 KB + 文件大小已经足够 —— 不同截图同时满足这两个条件的概率极低，
         * 而同内容的两份副本（截图历史 + 剪贴板缓存）一定相同。
         */
        constexpr uint64_t kHashProbeBytes = 64ull * 1024ull;
        std::error_code ec;
        const uintmax_t fileSize = std::filesystem::file_size(entry.path, ec);
        uint64_t hash = 0;
        if (!ec && fileSize > 0) {
            std::vector<BYTE> head;
            if (util::ReadFileHead(entry.path, kHashProbeBytes, head) && !head.empty()) {
                hash = 1469598103934665603ull; /* FNV-1a 64 */
                for (BYTE value : head) {
                    hash ^= value;
                    hash *= 1099511628211ull;
                }
                hash ^= static_cast<uint64_t>(fileSize);
                hash *= 1099511628211ull;
            }
        }
        if (hash == 0) {
            return L"p|" + entry.path;
        }
        contentHashes_[entry.path] = hash;
        return L"i|" + std::to_wstring(hash);
    }
    if (!entry.path.empty()) {
        return L"p|" + entry.path;
    }
    return L"l|" + entry.label;
}

void ClipboardBubble::LoadEntries(bool refreshHost)
{
    entries_.clear();
    thumbs_.clear();
    if (!host_ || !host_->entry_count || !host_->entry_get) {
        RackLog(L"ClipboardBubble: host has no entry_* API");
        return;
    }
    if (refreshHost) host_->entry_refresh(host_->user);
    const int count = host_->entry_count(host_->user);
    hostEntryCount_ = count;
    if (HostClipFilter()) {
        hostPagingTried_ = true;
        if (const ClipHasMoreFn hasMore = HostClipHasMore())
            hostHasMore_ = hasMore(host_->user) != 0;
    }
    if (count <= 0) return;
    entries_.reserve(static_cast<size_t>(count));
    /* 按内容去重时记住已有项的下标：同一段录屏可能同时出现在
       「录屏历史」（MEDIA，带封面/宽高/时长）和「剪贴板文件」（FILES）里。
       后者时间戳通常晚几百毫秒，但它是没有封面也没有尺寸的裸文件卡，不能让它
       把信息完整的录屏卡顶掉。 */
    std::unordered_map<std::wstring, size_t> seen;
    /* 缓冲区在循环外复用：逐条新建 32 KB 的 wchar 数组在记录多时纯属浪费。 */
    const EntryPathsFn pathsFn = HostEntryPaths();
    const EntryAnimatedFn animatedFn = HostEntryAnimated();
    const EntryFlagsFn flagsFn = HostEntryFlags();
    std::vector<wchar_t> paths(kEntryPathsCap, L'\0');
    std::vector<wchar_t> idBuffer(kEntryIdCap, L'\0');
    for (int i = 0; i < count; ++i) {
        SnowAirEntry raw{};
        if (!host_->entry_get(host_->user, i, &raw)) continue;
        Entry entry;
        entry.hostIndex = i;
        entry.label = raw.label;
        entry.path = raw.path;
        if (pathsFn) {
            paths[0] = L'\0';
            const int length = pathsFn(host_->user, i, paths.data(),
                                       static_cast<int>(paths.size()));
            if (length > 0) entry.paths = SplitLines(paths.data());
        }
        if (entry.paths.empty() && !entry.path.empty()) entry.paths.push_back(entry.path);
        entry.thumb = raw.thumb;
        entry.kind = raw.kind;
        entry.source = raw.source;
        entry.width = raw.width;
        entry.height = raw.height;
        entry.duration = raw.duration_sec;
        entry.animated = animatedFn ? (animatedFn(host_->user, i) != 0)
                                    : util::IsAnimatedImage(entry.path);
        if (flagsFn) {
            const int flags = flagsFn(host_->user, i);
            entry.favorite = (flags & 1) != 0;
            entry.pinned = (flags & 2) != 0;
        }
        entry.createdAt = raw.created_at;
        entry.time = FormatWhen(raw.created_at);
        entry.tags = SplitLines(raw.tags);
        /* 卡片上的 label 只有前 240 个字符（宿主截断过）。完整正文只在搜索时按需取
           （EnsureSearchTexts）：打开面板时逐条取正文，几万条就是几十 MB 的跨 DLL 拷贝。 */
        if (host_->entry_id) {
            idBuffer[0] = L'\0';
            if (host_->entry_id(host_->user, i, idBuffer.data(),
                                static_cast<int>(idBuffer.size())) > 0) {
                entry.id = idBuffer.data();
            }
        }
        /* 图片 / 录屏记录优先用宿主缓存的小图；宿主没给独立缩略图（或旧版宿主
           直接把原图路径塞进 thumb）时，按记录 id 找到同一份缩略图缓存。 */
        if ((entry.kind == SNOWAIR_ENTRY_IMAGE || entry.kind == SNOWAIR_ENTRY_MEDIA) &&
            (entry.thumb.empty() || util::SamePath(entry.thumb, entry.path))) {
            const std::wstring cached = HostCachedThumb(entry.id);
            if (!cached.empty()) entry.thumb = cached;
        }
        /* —— 卡片样式（对齐轻雪剪切板 v0.1.31+）—— */
        if (entry.kind == SNOWAIR_ENTRY_MEDIA && !entry.animated) {
            entry.isVideo = true;
            entry.videoMeta = FormatVideoMeta(entry.width, entry.height, entry.duration);
        }
        if (entry.kind == SNOWAIR_ENTRY_FILES && !entry.paths.empty() &&
            card::FileType(entry.paths) == card::Type::Video) {
            entry.isVideo = true;
            entry.videoMeta = FormatVideoMeta(entry.width, entry.height, entry.duration);
        }
        if (entry.kind == SNOWAIR_ENTRY_TEXT && !IsSvgEntry(entry)) {
            std::vector<card::Rgba> colors;
            if (card::ParseColors(entry.label, colors) && colors.size() == 1) {
                entry.isColor = true;
                entry.colorRgb = (static_cast<uint32_t>(colors[0].r) << 16) |
                                 (static_cast<uint32_t>(colors[0].g) << 8) |
                                 static_cast<uint32_t>(colors[0].b);
                entry.colorRgbFirst = card::ColorTextIsRgb(entry.label);
            } else if (card::IsLink(entry.label)) {
                entry.isLink = true;
            }
            /* 图文合一：轻雪把同一次复制里的附图写到
               <Cache>\Images\Clipboard\<id>.png / <id>.p2.png…。
               旧宿主 / 没有附图的记录这里什么也找不到，仍按普通文字卡画。 */
            if (!entry.isColor && !entry.id.empty() && graphics_) {
                auto addAttachedPath = [&](const std::wstring& path) {
                    if (path.empty() || !util::FileExists(path)) return;
                    Entry::AttachedImage image;
                    image.path = path;
                    UINT iw = 0, ih = 0;
                    if (SUCCEEDED(graphics_->images().GetSize(path, iw, ih))) {
                        image.width = static_cast<int>(iw);
                        image.height = static_cast<int>(ih);
                    }
                    entry.attached.push_back(std::move(image));
                };
                /* 新宿主可直接给出附图清单（HostSim / 后续 SnowAir）。 */
                if (const EntryAttachedFn attachedFn = HostEntryAttached()) {
                    std::vector<wchar_t> buffer(kEntryPathsCap, L'\0');
                    if (attachedFn(host_->user, entry.hostIndex, buffer.data(),
                                   static_cast<int>(buffer.size())) > 0) {
                        for (const auto& path : SplitLines(buffer.data())) addAttachedPath(path);
                    }
                }
                /* 正式版 SnowAir 暂时没有上面的导出：按约定文件名扫描缓存目录。 */
                if (entry.attached.empty()) {
                    const std::wstring root = util::SnowAirCacheRoot();
                    if (!root.empty()) {
                        const std::wstring dir = util::JoinPath(
                            util::JoinPath(util::JoinPath(root, L"Images"), L"Clipboard"), L"");
                        const auto tryName = [&](const std::wstring& name) -> bool {
                            const std::wstring path = util::JoinPath(dir, name);
                            if (!util::FileExists(path)) return false;
                            addAttachedPath(path);
                            return true;
                        };
                        if (tryName(entry.id + L".png")) {
                            for (int n = 2; n < 33; ++n) {
                                if (!tryName(entry.id + L".p" + std::to_wstring(n) + L".png")) {
                                    break;
                                }
                            }
                        }
                    }
                }
            }
        }
        /* 同一个内容只保留一条（一般列表是新的在前，先遇到的留下）。
           图片按文件内容识别：同一张图即使存在电脑上不同位置，也只出现一次；
           文本按正文、其它按路径/名称。唯一的例外：剪贴板里那条「录屏成片被
           自动复制生成的裸文件卡」要换回录屏历史里带封面和尺寸的那条。 */
        const std::wstring key = EntryContentKey(entry);
        const auto existing = seen.find(key);
        if (existing != seen.end()) {
            Entry& kept = entries_[existing->second];
            const bool keptIsBareClipboardFile =
                kept.source == SNOWAIR_SOURCE_CLIPBOARD && kept.kind == SNOWAIR_ENTRY_FILES;
            const bool incomingIsHistoryRecord = entry.source == SNOWAIR_SOURCE_RECORD;
            const bool incomingHasThumb = !entry.thumb.empty() && kept.thumb.empty();
            if ((keptIsBareClipboardFile && incomingIsHistoryRecord) || incomingHasThumb) {
                /* hostIndex 跟着换成历史那条：复制 / 定位 / 删除都走它。 */
                kept = std::move(entry);
            }
            continue;
        }
        seen.emplace(key, entries_.size());
        entries_.push_back(std::move(entry));
    }
    if (flagsFn) {
        /* 和剪切板一致：置顶的排在最前，其余保持宿主给的先后顺序。 */
        std::stable_sort(entries_.begin(), entries_.end(),
                         [](const Entry& a, const Entry& b) {
                             return a.pinned && !b.pinned;
                         });
    }
    textsLoaded_ = false;
    MeasureCards();
}

/* 搜索需要完整正文：只在用户真的开始搜索时取一次，之后缓存在 entries_ 里。 */
void ClipboardBubble::EnsureSearchTexts()
{
    if (textsLoaded_ || !host_ || !host_->entry_text) {
        textsLoaded_ = true;
        return;
    }
    std::vector<wchar_t> textBuffer(kSearchTextCap, L'\0');
    for (auto& entry : entries_) {
        if (entry.kind != SNOWAIR_ENTRY_TEXT || entry.id.empty() || !entry.text.empty()) continue;
        textBuffer[0] = L'\0';
        const int length = host_->entry_text(host_->user, entry.id.c_str(), textBuffer.data(),
                                             static_cast<int>(textBuffer.size()));
        if (length > 0) {
            const size_t keep = std::min<size_t>(static_cast<size_t>(length),
                                                 textBuffer.size() - 1);
            entry.text.assign(textBuffer.data(), keep);
        }
    }
    textsLoaded_ = true;
}

bool ClipboardBubble::ContainsPoint(POINT screen) const
{
    if (!hwnd()) {
        return false;
    }
    RECT rect{};
    if (!GetWindowRect(hwnd(), &rect)) {
        return false;
    }
    return screen.x >= rect.left && screen.x < rect.right && screen.y >= rect.top &&
           screen.y < rect.bottom;
}

void ClipboardBubble::RefreshVisibleCategories()
{
    visibleCats_.clear();
    for (int i = 0; i < static_cast<int>(categories_.size()); ++i) {
        if (!categories_[static_cast<size_t>(i)].hidden) visibleCats_.push_back(i);
    }
    if (filter_ < 0 || filter_ >= static_cast<int>(visibleCats_.size())) filter_ = 0;
    LayoutChips();
}

bool ClipboardBubble::IsSvgEntry(const Entry& entry) const
{
    /* 轻雪把剪切板里的 SVG 代码渲染成 PNG，并通过 thumb 交给插件；
       kind 仍然是 TEXT（复制/删除还是按轻雪的文本记录走），只是显示按图片。 */
    return entry.kind == SNOWAIR_ENTRY_TEXT && !entry.thumb.empty();
}

bool ClipboardBubble::CategoryMatches(const Entry& entry, const Category& category) const
{
    /* 内置分类的成员规则对齐轻雪 WinClipboard::InBuiltinCategory：
       截图/文字/图片/文件/录屏 这些分类可以重合（例如同一段录屏同时属于
       录屏和文件；图片也包含截图），和剪切板面板切分类时看到的一致。 */
    switch (category.builtin) {
    case 0: return true;   /* 全部 */
    case 1:                /* 截图：历史里的截图/图片（不含剪贴板里的图片条目） */
        return entry.kind == SNOWAIR_ENTRY_IMAGE && entry.source != SNOWAIR_SOURCE_CLIPBOARD;
    case 2:                /* 文字：文字、色值、链接（含以文字存放的 SVG） */
        return entry.kind == SNOWAIR_ENTRY_TEXT;
    case 3:                /* 图片：图片、截图，以及动图录屏 */
        return entry.kind == SNOWAIR_ENTRY_IMAGE || IsSvgEntry(entry) ||
               (entry.kind == SNOWAIR_ENTRY_MEDIA && entry.animated);
    case 4:                /* 文件：普通文件 + 非动图录屏/视频 */
        return entry.kind == SNOWAIR_ENTRY_FILES ||
               (entry.source == SNOWAIR_SOURCE_RECORD && !entry.animated);
    case 5:                /* 录屏：所有屏幕录制 */
        return entry.source == SNOWAIR_SOURCE_RECORD;
    case 8: return entry.favorite;
    case 9: return entry.isColor;
    case 10: return entry.isLink;
    /* 6 其他 / 7 贴图：插件 ABI 没带这些状态（来源 enum 无 pin），
       没有可靠数据时宁可空着也不猜。它们默认在隐藏组。 */
    case 6:
    case 7:
        return false;
    default: break;
    }
    /* 自定义分类 = 轻雪里的同名标签（和宿主剪切板的行为一致）。 */
    for (const auto& tag : entry.tags) {
        if (tag == category.name) return true;
    }
    return false;
}

void ClipboardBubble::LoadCategories()
{
    /* 分类列表 / 顺序 / 隐藏 / 内置改名 / 自定义分类 / 外观全部来自轻雪的
       local.json → clipCategories（宿主剪切板面板写的那份）。晾衣架不再读写自己的
       rack.categories / rack.categoryPrefs，改分类就是改轻雪的同一份数据。 */
    categories_.clear();
    for (int orderIndex = 0; orderIndex < kBuiltinChipCount; ++orderIndex) {
        const int builtin = kDefaultBuiltinOrder[orderIndex];
        Category category;
        category.builtin = builtin;
        category.name = BuiltinDefaultName(builtin);
        category.hidden = builtin == 8 || builtin == 5 || builtin == 6 || builtin == 7 ||
                          builtin == 9 || builtin == 10;
        if (builtin == 8) {
            /* 宿主默认：收藏是一颗星，不显示「收藏」文字。looks 会再覆盖。 */
            category.icon = L"⭐";
            category.showTitle = false;
        }
        categories_.push_back(std::move(category));
    }

    auto findBuiltin = [&](int builtin) -> Category* {
        for (auto& category : categories_) {
            if (category.builtin == builtin) return &category;
        }
        return nullptr;
    };
    auto findCustomByName = [&](const std::wstring& name) -> Category* {
        for (auto& category : categories_) {
            if (category.builtin < 0 && category.name == name) return &category;
        }
        return nullptr;
    };
    auto categoryKey = [](const Category& category) {
        return category.builtin >= 0 ? BuiltinKeyOf(category.builtin) : category.name;
    };

    json::Value root;
    bool haveShared = false;
    std::string shared;
    if (RackHostDataLoad(host_, L"clipCategories", shared) && !shared.empty()) {
        if (shared.size() >= 3 && static_cast<unsigned char>(shared[0]) == 0xEF) shared.erase(0, 3);
        if (json::Parse(shared, root)) haveShared = true;
    }
    if (haveShared) {
        /* 内置分类改名：{k: 稳定key, n: 名字}。 */
        if (const json::Value* names = root.Get("names");
            names && names->type == json::Type::Array) {
            for (const auto& item : names->array) {
                if (item.type != json::Type::Object) continue;
                const json::Value* key = item.Get("k");
                const json::Value* name = item.Get("n");
                if (!key || key->type != json::Type::String || !name ||
                    name->type != json::Type::String) {
                    continue;
                }
                const int builtin = BuiltinIdFromKey(util::Utf8ToWide(key->text));
                if (builtin < 0) continue;
                const std::wstring renamed = Trim(util::Utf8ToWide(name->text));
                if (Category* category = findBuiltin(builtin); category && !renamed.empty()) {
                    category->name = renamed;
                }
            }
        }
        /* 自定义分类：和宿主一样接在内置分类后面；重名的丢掉（以内置为准）。 */
        if (const json::Value* custom = root.Get("custom");
            custom && custom->type == json::Type::String) {
            for (const auto& name : SplitCommaList(util::Utf8ToWide(custom->text))) {
                bool exists = false;
                for (const auto& category : categories_) {
                    if (category.name == name) { exists = true; break; }
                }
                if (exists) continue;
                Category category;
                category.name = name;
                categories_.push_back(std::move(category));
            }
        }
        /* 分类外观：{k, icon?, title?}。 */
        if (const json::Value* looks = root.Get("looks");
            looks && looks->type == json::Type::Array) {
            for (const auto& item : looks->array) {
                if (item.type != json::Type::Object) continue;
                const json::Value* key = item.Get("k");
                if (!key || key->type != json::Type::String) continue;
                const std::wstring keyText = util::Utf8ToWide(key->text);
                const int builtin = BuiltinIdFromKey(keyText);
                Category* category = builtin >= 0 ? findBuiltin(builtin)
                                                   : findCustomByName(keyText);
                if (!category) continue;
                if (const json::Value* icon = item.Get("icon");
                    icon && icon->type == json::Type::String) {
                    category->icon = util::Utf8ToWide(icon->text);
                }
                if (const json::Value* title = item.Get("title");
                    title && title->type == json::Type::Bool) {
                    category->showTitle = title->boolean;
                }
            }
        }
        /* 顺序：按宿主保存的 order 排，没出现的（新分类等）补在后面。 */
        if (const json::Value* order = root.Get("order");
            order && order->type == json::Type::String) {
            const std::vector<std::wstring> keys =
                SplitCommaList(util::Utf8ToWide(order->text));
            if (!keys.empty()) {
                std::vector<Category> sorted;
                sorted.reserve(categories_.size());
                std::vector<bool> used(categories_.size(), false);
                for (const auto& key : keys) {
                    for (size_t i = 0; i < categories_.size(); ++i) {
                        if (used[i]) continue;
                        if (categoryKey(categories_[i]) != key) continue;
                        sorted.push_back(std::move(categories_[i]));
                        used[i] = true;
                        break;
                    }
                }
                for (size_t i = 0; i < categories_.size(); ++i) {
                    if (!used[i]) sorted.push_back(std::move(categories_[i]));
                }
                categories_ = std::move(sorted);
            }
        }
        /* 隐藏组：有 hidden 字段就以它为准（先把默认隐藏清掉，再标 hidden 里的）。 */
        if (const json::Value* hidden = root.Get("hidden");
            hidden && hidden->type == json::Type::String) {
            for (auto& category : categories_) category.hidden = false;
            for (const auto& key : SplitCommaList(util::Utf8ToWide(hidden->text))) {
                const int builtin = BuiltinIdFromKey(key);
                for (auto& category : categories_) {
                    if (builtin >= 0 ? category.builtin == builtin
                                     : (category.builtin < 0 && category.name == key)) {
                        category.hidden = true;
                    }
                }
            }
        }
    }
    /* 全部永远可见；至少留一个可见分类（宿主 EnsureVisibleCategory 同款兜底）。 */
    for (auto& category : categories_) {
        if (category.builtin == 0) category.hidden = false;
    }
    bool anyVisible = false;
    for (const auto& category : categories_) {
        if (!category.hidden) { anyVisible = true; break; }
    }
    if (!anyVisible && !categories_.empty()) categories_.front().hidden = false;

    RefreshVisibleCategories();
}

void ClipboardBubble::SaveCategories()
{
    /* 只写轻雪的 clipCategories —— 和宿主面板共用一份数据，不再有自己的
       rack.categories / rack.categoryPrefs。 */
    std::wstring custom;
    std::wstring order;
    std::wstring hidden;
    auto appendKey = [](std::wstring& target, const std::wstring& key) {
        if (key.empty()) return;
        if (!target.empty()) target.push_back(L',');
        target += key;
    };
    for (const auto& category : categories_) {
        if (category.builtin < 0) appendKey(custom, category.name);
    }
    for (const auto& category : categories_) {
        appendKey(order, category.builtin >= 0 ? BuiltinKeyOf(category.builtin)
                                               : category.name);
    }
    for (const auto& category : categories_) {
        if (!category.hidden || category.builtin == 0) continue;
        appendKey(hidden, category.builtin >= 0 ? BuiltinKeyOf(category.builtin)
                                                : category.name);
    }

    auto quote = [](const std::wstring& text) {
        return json::Quote(util::WideToUtf8(text));
    };
    std::string output = "{\"custom\":" + quote(custom);
    output += ",\"order\":" + quote(order);
    output += ",\"hidden\":" + quote(hidden);
    output += ",\"names\":[";
    bool first = true;
    for (const auto& category : categories_) {
        if (category.builtin < 0) continue;
        if (category.name == BuiltinDefaultName(category.builtin)) continue;
        if (!first) output += ",";
        first = false;
        output += "{\"k\":" + quote(BuiltinKeyOf(category.builtin));
        output += ",\"n\":" + quote(category.name) + "}";
    }
    output += "],\"looks\":[";
    first = true;
    for (const auto& category : categories_) {
        if (category.icon.empty() && category.showTitle) continue;
        if (!first) output += ",";
        first = false;
        output += "{\"k\":";
        output += quote(category.builtin >= 0 ? BuiltinKeyOf(category.builtin)
                                              : category.name);
        if (!category.icon.empty()) output += ",\"icon\":" + quote(category.icon);
        if (!category.showTitle) output += ",\"title\":false";
        output += "}";
    }
    output += "]}";
    if (!RackHostDataSave(host_, L"clipCategories", output)) {
        RackLog(L"ClipboardBubble: host rejected clipCategories, kept in memory only");
    }
}

void ClipboardBubble::RebuildShown()
{
    shown_.clear();
    const std::wstring needle = Lower(query_);
    /* 新宿主把剪切板的关键词筛选（含图片 OCR 文本）下推到了 SQL：
       匹配依据可能是 ocrText，插件这边拿不到，不能再拿 label / 正文 / 标签二次过滤。 */
    const bool hostFilteredClipboard = hostPagingTried_ && HostClipFilter() != nullptr;
    // 只有真的要搜索时才去取完整正文（打开面板时只带了 240 字 label）
    if (!needle.empty()) EnsureSearchTexts();
    for (int i = 0; i < static_cast<int>(entries_.size()); ++i) {
        const Entry& entry = entries_[static_cast<size_t>(i)];
        const bool hostHandled = hostFilteredClipboard &&
                                 entry.source == SNOWAIR_SOURCE_CLIPBOARD;
        bool match = true;
        if (filter_ >= 0 && filter_ < static_cast<int>(visibleCats_.size())) {
            match = CategoryMatches(entry, categories_[static_cast<size_t>(visibleCats_[static_cast<size_t>(filter_)])]);
        }
        if (!match) continue;
        if (!needle.empty() && !hostHandled) {
            bool hit = Lower(entry.label).find(needle) != std::wstring::npos;
            /* SVG 记录只按类型标签 / 自定义标签命中，代码本体不参与搜索。 */
            if (!hit && !entry.text.empty() && !IsSvgEntry(entry)) {
                hit = Lower(entry.text).find(needle) != std::wstring::npos;
            }
            if (!hit) {
                for (const auto& tag : entry.tags) {
                    if (Lower(tag).find(needle) != std::wstring::npos) {
                        hit = true;
                        break;
                    }
                }
            }
            if (!hit) continue;
        }
        shown_.push_back(i);
    }
    hovered_ = -1;
    hoveredAction_ = -1;
    hoveredTag_ = -1;
}

/* 文本卡按字符宽度粗估行数（不建 DWrite layout）：打开面板时给所有卡一个高度，
   真正精确测量只做滚动到可见的那几行（见 PaintCards）。 */
int ClipboardBubble::EstimateLines(const std::wstring& text, float width) const
{
    if (text.empty() || width <= 1.0f) return 1;
    float x = 0.0f;
    int lines = 1;
    for (size_t i = 0; i < text.size() && lines < 3; ++i) {
        const wchar_t ch = text[i];
        if (ch == L'\r') continue;
        const bool wide = (ch >= 0x2E80 && ch <= 0x9FFF) || (ch >= 0xA000 && ch <= 0xFFEF);
        x += wide ? 13.0f * scale_ : 6.5f * scale_;
        while (x >= width * lines && lines < 3) ++lines;
    }
    return lines;
}

void ClipboardBubble::MeasureCards()
{
    const float s = scale_;
    for (auto& entry : entries_) {
        float contentH = kThumbH * s;
        float textW = TextContentWidth();
        if (IsSvgEntry(entry)) {
            /* SVG 代码：卡片按图片的缩略图高度排，不再按文字行数撑高。 */
            contentH = kThumbH * s;
        } else if (entry.kind == SNOWAIR_ENTRY_TEXT) {
            if (entry.isColor) {
                contentH = 36.0f * s;
            } else {
                /* 图文双卡片：左列附图按比例排（最多 80 DIP 一张），右侧正文让出列宽。 */
                entry.attachedColW = 0.0f;
                entry.attachedColH = 0.0f;
                if (!entry.attached.empty()) {
                    float colW = 0.0f;
                    float colH = 0.0f;
                    int images = 0;
                    for (const auto& image : entry.attached) {
                        const D2D1_SIZE_F size = AttachedThumbSize(image.width, image.height);
                        colW = std::max(colW, size.width);
                        if (images++ > 0) colH += 6.0f;
                        colH += size.height;
                    }
                    entry.attachedColW = colW * s;
                    entry.attachedColH = colH * s;
                    textW = std::max(24.0f * s, TextContentWidth() - (colW + 6.0f) * s);
                }
                const int lines = EstimateLines(entry.label, textW);
                const float textH = static_cast<float>(std::max(lines, 1)) * titleLineHeight_;
                contentH = std::max(textH, entry.attachedColH);
            }
        } else if (entry.kind == SNOWAIR_ENTRY_MEDIA ||
                   (entry.kind == SNOWAIR_ENTRY_FILES && entry.isVideo)) {
            /* 视频卡片：封面 / 占位图有和图片卡一样的 96×48 槽位。 */
            contentH = kThumbH * s;
        } else if (entry.kind == SNOWAIR_ENTRY_FILES) {
            contentH = 40.0f * s;
        }
        const float cardH = (kCardHeaderTop + kCardHeaderH + kCardHeaderGap) * s + contentH +
                            (kCardTagGap + kCardTagH + kCardPadY) * s;
        entry.cardHeight = cardH;
        entry.cardMeasured = false;
    }
}

/* 可见行精测：返回该行修正后的卡高，并把后面的行 top 一起平移。 */
float ClipboardBubble::MeasureVisibleCard(int row)
{
    if (row < 0 || row >= static_cast<int>(shown_.size())) return 0.0f;
    Entry& entry = entries_[static_cast<size_t>(shown_[static_cast<size_t>(row)])];
    if (entry.cardMeasured || entry.kind != SNOWAIR_ENTRY_TEXT || IsSvgEntry(entry) ||
        entry.isColor) {
        return rowHeights_[static_cast<size_t>(row)];
    }
    const float s = scale_;
    float textWidth = TextContentWidth();
    if (!entry.attached.empty()) {
        textWidth = std::max(24.0f * s, textWidth - entry.attachedColW - 6.0f * s);
    }
    float contentH = titleLineHeight_;
    if (textFormat_ && graphics_ && graphics_->dwrite() && !entry.label.empty()) {
        ComPtr<IDWriteTextLayout> layout;
        if (SUCCEEDED(graphics_->dwrite()->CreateTextLayout(
                entry.label.c_str(), static_cast<UINT32>(entry.label.size()),
                textFormat_.Get(), std::max(24.0f, textWidth), 3.0f * 20.0f * s,
                layout.GetAddressOf())) &&
            layout) {
            layout->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
            UINT32 lineCount = 0;
            layout->GetLineMetrics(nullptr, 0, &lineCount);
            if (lineCount > 0) {
                std::vector<DWRITE_LINE_METRICS> metrics(lineCount);
                if (SUCCEEDED(layout->GetLineMetrics(metrics.data(), lineCount, &lineCount)) &&
                    !metrics.empty()) {
                    titleLineHeight_ = metrics.front().height;
                    contentH = static_cast<float>(std::min<UINT32>(lineCount, 3)) *
                               titleLineHeight_;
                }
            }
        }
    }
    if (!entry.attached.empty()) contentH = std::max(contentH, entry.attachedColH);
    const float cardH = (kCardHeaderTop + kCardHeaderH + kCardHeaderGap) * s + contentH +
                        (kCardTagGap + kCardTagH + kCardPadY) * s;
    entry.cardHeight = cardH;
    entry.cardMeasured = true;
    const size_t k = static_cast<size_t>(row);
    const float delta = cardH - rowHeights_[k];
    if (std::fabs(delta) > 0.01f) {
        rowHeights_[k] = cardH;
        for (size_t n = k + 1; n < rowTops_.size(); ++n) rowTops_[n] += delta;
        rowsHeight_ = rowTops_.empty() ? 0.0f
            : rowTops_.back() + rowHeights_.back();
    }
    return cardH;
}

int ClipboardBubble::HostFilterKind() const
{
    if (filter_ < 0 || filter_ >= static_cast<int>(visibleCats_.size())) return 0;
    const auto& category = categories_[static_cast<size_t>(visibleCats_[static_cast<size_t>(filter_)])];
    switch (category.builtin) {
    case 1:            /* 截图：只有历史库 */
    case 5:            /* 录屏：只有历史库 */
    case 6:            /* 其他：只有历史库 */
    case 7: return -1; /* 贴图：只有历史库 */
    case 2: return 2;  /* 文字 */
    case 3: return 3;  /* 图片 */
    case 4: return 4;  /* 文件 */
    case 9: return 9;  /* 色值 */
    case 10: return 10; /* 链接 */
    case 8: return 0;   /* 收藏：插件拿不到收藏标记，先取全集，本地再筛 */
    default: return 0;
    }
}

std::wstring ClipboardBubble::HostFilterTag() const
{
    if (filter_ < 0 || filter_ >= static_cast<int>(visibleCats_.size())) return {};
    const auto& category = categories_[static_cast<size_t>(visibleCats_[static_cast<size_t>(filter_)])];
    return category.builtin >= 0 ? std::wstring{} : category.name;
}

bool ClipboardBubble::ApplyHostFilter(bool resetScroll)
{
    const ClipFilterFn filterFn = HostClipFilter();
    if (!filterFn || !host_) {
        Reload(resetScroll);   /* 老宿主：列表已经在内存里，本地过滤即可 */
        return false;
    }
    filterFn(host_->user, HostFilterKind(), HostFilterTag().c_str(), query_.c_str());
    LoadEntries(false);
    hostPagingTried_ = true;
    if (const ClipHasMoreFn hasMore = HostClipHasMore())
        hostHasMore_ = hasMore(host_->user) != 0;
    Reload(resetScroll);
    return true;
}

bool ClipboardBubble::LoadMoreFromHost()
{
    const ClipLoadMoreFn loadMore = HostClipLoadMore();
    if (!loadMore || !host_ || !hostPagingTried_ || !hostHasMore_) return false;
    const int before = hostEntryCount_;
    const int after = loadMore(host_->user);
    if (after <= before) {
        hostHasMore_ = false;
        return false;
    }
    const float keepScroll = scrollY_;
    LoadEntries(false);
    Reload(false);
    if (const ClipHasMoreFn hasMore = HostClipHasMore())
        hostHasMore_ = hasMore(host_->user) != 0;
    scrollY_ = keepScroll;
    const float maxScroll = std::max(0.0f, rowsHeight_ - ListViewportHeight());
    scrollY_ = rack::Clamp(scrollY_, 0.0f, maxScroll);
    Render();
    return true;
}

void ClipboardBubble::Reload(bool resetScroll)
{    RebuildShown();
    rowTops_.clear();
    rowHeights_.clear();
    float y = 0.0f;
    for (int index : shown_) {
        const float h = entries_[static_cast<size_t>(index)].cardHeight;
        rowTops_.push_back(y);
        rowHeights_.push_back(h);
        y += h + kCardGap * scale_;
    }
    rowsHeight_ = rowTops_.empty() ? 0.0f : y - kCardGap * scale_;

    height_ = kPanelH * scale_;
    const float maxScroll = std::max(0.0f, rowsHeight_ - ListViewportHeight());
    if (resetScroll) scrollY_ = 0.0f;
    scrollY_ = rack::Clamp(scrollY_, 0.0f, maxScroll);
    ResizeAndMove();
}

void ClipboardBubble::ResizeAndMove()
{
    if (!hwnd()) return;
    const int w = static_cast<int>(std::lround(width_));
    const int h = static_cast<int>(std::lround(height_));
    MONITORINFO mi{sizeof(MONITORINFO)};
    const HMONITOR monitor = MonitorFromPoint(POINT{x_, y_}, MONITOR_DEFAULTTONEAREST);
    if (monitor) GetMonitorInfoW(monitor, &mi);
    if (mi.rcWork.bottom > mi.rcWork.top) {
        const int loX = static_cast<int>(mi.rcWork.left) + 8;
        const int hiX = static_cast<int>(mi.rcWork.right) - w - 8;
        const int loY = static_cast<int>(mi.rcWork.top) + 8;
        const int hiY = static_cast<int>(mi.rcWork.bottom) - h - 8;
        x_ = hiX >= loX ? std::clamp(x_, loX, hiX) : loX;
        y_ = hiY >= loY ? std::clamp(y_, loY, hiY) : loY;
    }
    MoveTo(x_, y_, w, h);
    Render();
    LayoutEditors();
}

/* ------------------------------------------------------------------ */
/* 布局 */
/* ------------------------------------------------------------------ */

float ClipboardBubble::SearchTop() const
{
    return (kArrowH + kPad) * scale_;
}

float ClipboardBubble::ChipsTop() const
{
    return SearchTop() + (kSearchH + kGap) * scale_;
}

float ClipboardBubble::ListTop() const
{
    return ChipsTop() + (kChipH + kGap) * scale_;
}

float ClipboardBubble::ListViewportHeight() const
{
    return std::max(0.0f, height_ - ListTop() - kPad * scale_);
}

float ClipboardBubble::CardWidth() const
{
    return width_ - 2.0f * kPad * scale_;
}

float ClipboardBubble::TextContentWidth() const
{
    return CardWidth() - 2.0f * kCardPadX * scale_;
}

float ClipboardBubble::RowTop(int row) const
{
    if (row < 0 || row >= static_cast<int>(rowTops_.size())) return 0.0f;
    return ListTop() + rowTops_[static_cast<size_t>(row)] - scrollY_;
}

void ClipboardBubble::LayoutChips()
{
    chipRects_.clear();
    const float s = scale_;
    const float h = kChipH * s;
    const float top = ChipsTop();
    const float left = kPad * s;
    float x = left - chipScrollX_;
    auto add = [&](const std::wstring& text) {
        const float w = TextWidth(text, chipFormat_.Get()) + 2.0f * kChipPadX * s;
        chipRects_.push_back(D2D1::RectF(x, top, x + w, top + h));
        x += w + kChipGap * s;
    };
    for (int index : visibleCats_) add(categories_[static_cast<size_t>(index)].ChipLabel());
    chipContentWidth_ = std::max(0.0f, x - left + chipScrollX_ - kChipGap * s);
    const float available = width_ - 2.0f * kPad * s;
    const float maxScroll = std::max(0.0f, chipContentWidth_ - available);
    chipScrollX_ = rack::Clamp(chipScrollX_, 0.0f, maxScroll);
}

float ClipboardBubble::TextWidth(const std::wstring& text, IDWriteTextFormat* format) const
{
    if (text.empty()) return 0.0f;
    if (!format || !graphics_ || !graphics_->dwrite()) return 0.0f;
    /* 胶囊 / 标签的宽度每帧都要算：同一格式 + 同一串文字缓存起来，
       避免滚动、悬停重绘时反复建 DWrite layout。 */
    wchar_t prefix = 0;
    if (format == chipFormat_.Get()) prefix = L'c';
    else if (format == tagFormat_.Get()) prefix = L't';
    else if (format == smallFormat_.Get()) prefix = L's';
    else if (format == durationFormat_.Get()) prefix = L'd';
    std::wstring cacheKey;
    if (prefix != 0) {
        cacheKey.reserve(text.size() + 1);
        cacheKey.push_back(prefix);
        cacheKey += text;
        const auto cached = textWidthCache_.find(cacheKey);
        if (cached != textWidthCache_.end()) return cached->second;
    }
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(graphics_->dwrite()->CreateTextLayout(
            text.c_str(), static_cast<UINT32>(text.size()), format, 4096.0f, 100.0f,
            layout.GetAddressOf())) ||
        !layout) {
        return 0.0f;
    }
    DWRITE_TEXT_METRICS metrics{};
    layout->GetMetrics(&metrics);
    const float width = metrics.widthIncludingTrailingWhitespace;
    if (prefix != 0) textWidthCache_.emplace(std::move(cacheKey), width);
    return width;
}

void ClipboardBubble::ScrollToShowChip(int chip)
{
    if (chip < 0 || chip >= static_cast<int>(chipRects_.size())) return;
    const float left = kPad * scale_;
    const float right = width_ - kPad * scale_;
    const D2D1_RECT_F rect = chipRects_[static_cast<size_t>(chip)];
    if (rect.left < left) chipScrollX_ -= (left - rect.left);
    if (rect.right > right) chipScrollX_ += (rect.right - right);
    const float available = right - left;
    const float maxScroll = std::max(0.0f, chipContentWidth_ - available);
    chipScrollX_ = rack::Clamp(chipScrollX_, 0.0f, maxScroll);
    LayoutChips();
}

void ClipboardBubble::EnsureRowVisible(int row)
{
    if (row < 0 || row >= static_cast<int>(rowTops_.size())) return;
    const float top = rowTops_[static_cast<size_t>(row)];
    const float height = rowHeights_[static_cast<size_t>(row)];
    const float viewport = ListViewportHeight();
    if (top < scrollY_) scrollY_ = top;
    if (top + height > scrollY_ + viewport) scrollY_ = top + height - viewport;
    const float maxScroll = std::max(0.0f, rowsHeight_ - viewport);
    scrollY_ = rack::Clamp(scrollY_, 0.0f, maxScroll);
}

/* ------------------------------------------------------------------ */
/* 命中测试 */
/* ------------------------------------------------------------------ */

int ClipboardBubble::HitRow(float x, float y) const
{
    const float left = kPad * scale_;
    const float right = width_ - kPad * scale_;
    if (x < left || x > right) return -1;
    const float local = y - ListTop() + scrollY_;
    if (local < 0.0f || local >= rowsHeight_) return -1;
    /* rows 很多时（长文本 / 大页）每次鼠标移动都线性扫太浪费：rowTops_ 单调递增，直接二分。 */
    const auto it = std::upper_bound(rowTops_.begin(), rowTops_.end(), local);
    if (it == rowTops_.begin()) return -1;
    const int i = static_cast<int>(it - rowTops_.begin()) - 1;
    if (i >= 0 && i < static_cast<int>(rowHeights_.size()) &&
        local < rowTops_[static_cast<size_t>(i)] + rowHeights_[static_cast<size_t>(i)]) {
        return i;
    }
    return -1;
}

int ClipboardBubble::HitChip(float x, float y) const
{
    if (y < ChipsTop() || y > ChipsTop() + kChipH * scale_) return -1;
    if (x < kPad * scale_ || x > width_ - kPad * scale_) return -1;
    for (int i = 0; i < static_cast<int>(chipRects_.size()); ++i) {
        if (rack::PointIn(chipRects_[static_cast<size_t>(i)], x, y)) return i;
    }
    return -1;
}

int ClipboardBubble::HitPlus(float x, float y) const
{
    const D2D1_RECT_F rect = D2D1::RectF(
        width_ - (kPad + kPlusW) * scale_, SearchTop(),
        width_ - kPad * scale_, SearchTop() + kSearchH * scale_);
    return rack::PointIn(rect, x, y) ? 1 : 0;
}

bool ClipboardBubble::HitGear(float x, float y) const
{
    const float s = scale_;
    const float right = width_ - (kPad + 2.0f * kPlusW + kPlusGap) * s;
    const D2D1_RECT_F rect = D2D1::RectF(right, SearchTop(), right + kPlusW * s,
                                         SearchTop() + kSearchH * s);
    return rack::PointIn(rect, x, y);
}

D2D1_RECT_F ClipboardBubble::CategoryEditorCardRect() const
{
    const float s = scale_;
    const float w = 320.0f * s;
    const float padX = 18.0f * s;
    const float padY = 16.0f * s;
    const float titleH = 20.0f * s;
    const float fieldH = 32.0f * s;
    const float buttonH = 30.0f * s;
    const float baseH = padY * 2.0f + titleH + 14.0f * s + fieldH + 14.0f * s + buttonH;
    const float gridH = (38.0f * 4.0f + 2.0f * 3.0f) * s;
    const float cardH = categoryEmojiOpen_ ? (baseH + 12.0f * s + gridH + 12.0f * s - 14.0f * s)
                                           : baseH;
    const float left = (width_ - w) * 0.5f;
    float top = (height_ - baseH) * 0.5f;
    if (top + cardH > height_ - 6.0f * s) top = height_ - 6.0f * s - cardH;
    if (top < 6.0f * s) top = 6.0f * s;
    return D2D1::RectF(left, top, left + w, top + cardH);
}

D2D1_RECT_F ClipboardBubble::CategoryHideTitleRect() const
{
    const float s = scale_;
    const D2D1_RECT_F card = CategoryEditorCardRect();
    const float switchH = 18.0f * s;
    const float switchW = 44.0f * (switchH / (24.0f * s)) * s;
    return D2D1::RectF(card.right - 18.0f * s - switchW,
                       card.top + 16.0f * s + (20.0f * s - switchH) * 0.5f,
                       card.right - 18.0f * s,
                       card.top + 16.0f * s + (20.0f * s + switchH) * 0.5f);
}

D2D1_RECT_F ClipboardBubble::CategoryIconButtonRect() const
{
    const float s = scale_;
    const D2D1_RECT_F card = CategoryEditorCardRect();
    const float top = card.top + 16.0f * s + 20.0f * s + 14.0f * s;
    return D2D1::RectF(card.left + 18.0f * s, top, card.left + 50.0f * s, top + 32.0f * s);
}

D2D1_RECT_F ClipboardBubble::CategoryNameFieldRect() const
{
    const float s = scale_;
    const D2D1_RECT_F icon = CategoryIconButtonRect();
    const D2D1_RECT_F card = CategoryEditorCardRect();
    return D2D1::RectF(icon.right + 8.0f * s, icon.top, card.right - 18.0f * s,
                       icon.bottom);
}

D2D1_RECT_F ClipboardBubble::CategoryEmojiPanelRect() const
{
    if (!categoryEmojiOpen_) return D2D1::RectF();
    const float s = scale_;
    const D2D1_RECT_F card = CategoryEditorCardRect();
    const D2D1_RECT_F field = CategoryNameFieldRect();
    return D2D1::RectF(card.left + 18.0f * s, field.bottom + 12.0f * s,
                       card.right - 18.0f * s, field.bottom + 12.0f * s + 158.0f * s);
}

float ClipboardBubble::CategoryEmojiMaxScroll() const
{
    if (!categoryEmojiOpen_) return 0.0f;
    const float s = scale_;
    const float cell = 38.0f * s, gap = 2.0f * s, headerH = 22.0f * s;
    float contentY = cell + gap; /* 无图标 */
    for (int g = 0; g < ClipEmoji::kGroupCount; ++g) {
        contentY += headerH;
        const int rows = (ClipEmoji::kGroups[g].count + 6) / 7;
        contentY += rows * (cell + gap);
    }
    const float viewH = (158.0f - 8.0f - 4.0f) * s;
    return std::max(0.0f, contentY - viewH);
}

D2D1_RECT_F ClipboardBubble::CategoryIconChoiceRect(int index) const
{
    if (!categoryEmojiOpen_ || index < 0) return D2D1::RectF();
    const float s = scale_;
    const D2D1_RECT_F panel = CategoryEmojiPanelRect();
    if (panel.right <= panel.left) return D2D1::RectF();
    const float cell = 38.0f * s, gap = 2.0f * s, headerH = 22.0f * s;
    const float x0 = panel.left + (panel.right - panel.left - (7.0f * cell + 6.0f * gap)) * 0.5f;
    const float viewTop = panel.top + 4.0f * s;
    const float scroll = categoryEmojiScroll_;
    if (index == 0) {
        return D2D1::RectF(x0, viewTop - scroll, x0 + cell, viewTop - scroll + cell);
    }
    float y = viewTop - scroll + cell + gap;
    int flat = 1;
    for (int g = 0; g < ClipEmoji::kGroupCount; ++g) {
        y += headerH;
        const auto& group = ClipEmoji::kGroups[g];
        for (int i = 0; i < group.count; ++i) {
            const int col = i % 7;
            const float left = x0 + col * (cell + gap);
            const float top = y + (i / 7) * (cell + gap);
            if (flat == index) return D2D1::RectF(left, top, left + cell, top + cell);
            ++flat;
        }
        y += ((group.count + 6) / 7) * (cell + gap);
    }
    return D2D1::RectF();
}

int ClipboardBubble::HitModalButton(float x, float y) const
{
    const float s = scale_;
    /* 所有弹窗的按钮几何只在这里定义一次：绘制、悬停和点击共用同一份，
       避免改了尺寸之后按钮画在一处、命中在另一处。 */
    if (deleteConfirm_ >= 0) {
        const float w = 300.0f * s;
        const float h = 150.0f * s;
        const float left = (width_ - w) * 0.5f;
        const float top = (height_ - h) * 0.5f;
        const float btnY = top + h - 44.0f * s;
        if (rack::PointIn(D2D1::RectF(left + w - 148.0f * s, btnY, left + w - 84.0f * s,
                                      btnY + 28.0f * s), x, y)) {
            return 1;
        }
        if (rack::PointIn(D2D1::RectF(left + w - 76.0f * s, btnY, left + w - 16.0f * s,
                                      btnY + 28.0f * s), x, y)) {
            return 3;
        }
        return 0;
    }
    if (noteEditorOpen_) {
        const NoteEditorLayout layout = BuildNoteEditorLayout();
        if (rack::PointIn(layout.cancel, x, y)) return 1;
        if (rack::PointIn(layout.save, x, y)) return 2;
        return 0;
    }
    if (!tagEditorOpen_ && !categoryEditorOpen_) {
        return 0;
    }
    if (tagEditorOpen_) {
        const TagEditorLayout layout = BuildTagEditorLayout();
        if (rack::PointIn(layout.cancel, x, y)) return 1;
        if (rack::PointIn(layout.save, x, y)) return 2;
        return 0;
    }
    const D2D1_RECT_F card = CategoryEditorCardRect();
    const float pad = 18.0f * s;
    const float right = card.right;
    const float buttonTop = card.bottom - 16.0f * s - 30.0f * s;
    const D2D1_RECT_F ok = D2D1::RectF(right - pad - 72.0f * s, buttonTop, right - pad,
                                       buttonTop + 30.0f * s);
    const D2D1_RECT_F cancel = D2D1::RectF(ok.left - 8.0f * s - 72.0f * s, buttonTop,
                                           ok.left - 8.0f * s, buttonTop + 30.0f * s);
    if (rack::PointIn(cancel, x, y)) return 1;
    if (rack::PointIn(ok, x, y)) return 2;
    if (rack::PointIn(CategoryHideTitleRect(), x, y)) return 99;
    if (rack::PointIn(CategoryIconButtonRect(), x, y)) return 98;
    if (categoryEmojiOpen_ && rack::PointIn(CategoryEmojiPanelRect(), x, y)) {
        int total = 1;
        for (int g = 0; g < ClipEmoji::kGroupCount; ++g) total += ClipEmoji::kGroups[g].count;
        for (int i = 0; i < total; ++i) {
            const D2D1_RECT_F cell = CategoryIconChoiceRect(i);
            if (cell.right > cell.left && rack::PointIn(cell, x, y)) return 200 + i;
        }
    }
    return 0;
}

ClipboardBubble::TagEditorLayout ClipboardBubble::BuildTagEditorLayout() const
{
    /* 布局对齐 SnowAir 的「自定义标签」弹窗：
       标题 + 一条内联输入框（标签 chip 与输入光标同一行、自动换行）+ 右下角取消/确定。 */
    const float s = scale_;
    const float cardW = 320.0f * s;
    const float padX = 18.0f * s;
    const float padY = 16.0f * s;
    const float innerRight = cardW - padX;
    const float chipH = 20.0f * s;
    const float chipGap = 4.0f * s;
    const float labelH = 15.0f * s;
    const float buttonH = 30.0f * s;
    const float buttonW = 72.0f * s;
    const float fieldPadX = 6.0f * s;
    const float fieldPadY = 5.0f * s;
    const float editW = 96.0f * s;

    bool hasCats = false;
    for (const auto& category : categories_) {
        if (category.builtin < 0) {
            hasCats = true;
            break;
        }
    }

    TagEditorLayout layout;
    float y = padY;
    layout.title = D2D1::RectF(padX, y, innerRight, y + 20.0f * s);
    y = layout.title.bottom + 10.0f * s;

    if (hasCats) {
        layout.labelCats = D2D1::RectF(padX, y, innerRight, y + labelH);
        y = layout.labelCats.bottom + 4.0f * s;
        float x = padX;
        float rowTop = y;
        for (int i = 0; i < static_cast<int>(categories_.size()); ++i) {
            const Category& category = categories_[static_cast<size_t>(i)];
            if (category.builtin >= 0) continue;
            const float w = TextWidth(category.name, chipFormat_.Get()) + 10.0f * s;
            if (x + w > innerRight) {
                x = padX;
                rowTop += chipH + chipGap;
            }
            TagChipRect chip;
            chip.rect = D2D1::RectF(x, rowTop, x + w, rowTop + chipH);
            chip.text = category.name;
            chip.index = i;
            layout.catChips.push_back(std::move(chip));
            x += w + chipGap;
        }
        y = rowTop + chipH + 10.0f * s;
    }

    layout.labelTags = D2D1::RectF(padX, y, innerRight, y + labelH);
    const float fieldTop = layout.labelTags.bottom + 4.0f * s;
    float x = padX + fieldPadX;
    float rowTop = fieldTop + fieldPadY;
    for (const auto& tag : tagSelection_) {
        const float w = TextWidth(tag, chipFormat_.Get()) + 10.0f * s;
        if (x + w > innerRight - fieldPadX) {
            x = padX + fieldPadX;
            rowTop += chipH + chipGap;
        }
        TagChipRect chip;
        chip.rect = D2D1::RectF(x, rowTop, x + w, rowTop + chipH);
        chip.text = tag;
        layout.tagChips.push_back(std::move(chip));
        x += w + chipGap;
    }
    if (x + editW > innerRight - fieldPadX) {
        x = padX + fieldPadX;
        rowTop += chipH + chipGap;
    }
    layout.edit = D2D1::RectF(x, rowTop, x + editW, rowTop + chipH);
    const float fieldBottom = rowTop + chipH + fieldPadY;
    layout.field = D2D1::RectF(padX, fieldTop, innerRight, fieldBottom);

    y = fieldBottom + 10.0f * s;
    layout.save = D2D1::RectF(innerRight - buttonW, y, innerRight, y + buttonH);
    layout.cancel = D2D1::RectF(layout.save.left - 8.0f * s - buttonW, y,
                                layout.save.left - 8.0f * s, y + buttonH);
    y += buttonH;
    const float cardH = y + padY;

    const float left = (width_ - cardW) * 0.5f;
    const float top = (height_ - cardH) * 0.5f;
    auto shift = [&](D2D1_RECT_F& r) {
        r.left += left;
        r.right += left;
        r.top += top;
        r.bottom += top;
    };
    shift(layout.title);
    shift(layout.labelCats);
    shift(layout.labelTags);
    shift(layout.field);
    shift(layout.edit);
    shift(layout.cancel);
    shift(layout.save);
    for (auto& chip : layout.catChips) shift(chip.rect);
    for (auto& chip : layout.tagChips) shift(chip.rect);
    layout.card = D2D1::RectF(left, top, left + cardW, top + cardH);
    return layout;
}

std::wstring ClipboardBubble::TooltipAt(float x, float y, D2D1_RECT_F* anchor) const
{
    const float s = scale_;
    if (anchor) *anchor = D2D1::RectF(x, y, x, y);
    /* 弹窗按钮都写着取消/确定/完成/删除，不再额外弹提示。 */
    if (noteEditorOpen_ || categoryEditorOpen_ || deleteConfirm_ >= 0) {
        return L"";
    }
    if (tagEditorOpen_) {
        const TagEditorLayout layout = BuildTagEditorLayout();
        for (const auto& chip : layout.catChips) {
            if (rack::PointIn(chip.rect, x, y)) {
                if (anchor) *anchor = chip.rect;
                return L"点选分类";
            }
        }
        for (const auto& chip : layout.tagChips) {
            if (rack::PointIn(chip.rect, x, y)) {
                if (anchor) *anchor = chip.rect;
                return L"移除标签";
            }
        }
        return L"";
    }
    const D2D1_RECT_F plus =
        D2D1::RectF(width_ - (kPad + kPlusW) * s, SearchTop(), width_ - kPad * s,
                    SearchTop() + kSearchH * s);
    const float gearRight = width_ - (kPad + 2.0f * kPlusW + kPlusGap) * s;
    const D2D1_RECT_F gear = D2D1::RectF(gearRight, SearchTop(), gearRight + kPlusW * s,
                                         SearchTop() + kSearchH * s);
    if (settingsOpen_) {
        if (HitPlus(x, y)) {
            if (anchor) *anchor = plus;
            return L"新建便签";
        }
        if (HitGear(x, y)) {
            if (anchor) *anchor = gear;
            return L"退出分类设置";
        }
        const int row = ManagerRowAt(x, y);
        if (row >= 0 && row < static_cast<int>(categories_.size()) &&
            categories_[static_cast<size_t>(row)].builtin < 0) {
            const D2D1_RECT_F rr = ManagerRowRect(row);
            const float cx = rr.right - 4.0f * s;
            const float cy = rr.top + 4.0f * s;
            const float dx = x - cx;
            const float dy = y - cy;
            if (dx * dx + dy * dy <= 100.0f * s * s) {
                if (anchor) *anchor = D2D1::RectF(cx - 10.0f * s, cy - 10.0f * s,
                                                  cx + 10.0f * s, cy + 10.0f * s);
                return L"删除分类";
            }
        }
        return L"";
    }
    if (HitPlus(x, y)) {
        if (anchor) *anchor = plus;
        return L"新建便签";
    }
    if (HitGear(x, y)) {
        if (anchor) *anchor = gear;
        return L"分类设置";
    }
    const int row = HitRow(x, y);
    if (row >= 0) {
        const int action = HitAction(x, y, row);
        if (action >= 0 && row < static_cast<int>(shown_.size())) {
            const Entry& entry =
                entries_[static_cast<size_t>(shown_[static_cast<size_t>(row)])];
            const std::vector<int> actions = ActionsFor(entry);
            if (action < static_cast<int>(actions.size())) {
                const float top = RowTop(row) + kCardHeaderTop * s +
                                  (kCardHeaderH - kActionSize) * 0.5f * s;
                const float right = width_ - kPad * s - kCardPadX * s;
                const int count = static_cast<int>(actions.size());
                const float groupW =
                    count * kActionSize * s + (count - 1) * kActionGap * s;
                const float bx =
                    right - groupW + action * (kActionSize + kActionGap) * s;
                if (anchor) *anchor = D2D1::RectF(bx, top, bx + kActionSize * s,
                                                  top + kActionSize * s);
                switch (actions[static_cast<size_t>(action)]) {
                case 0: return L"复制";
                case 1: return L"在文件夹中显示";
                case 2: return L"晾起来";
                case 3: return L"删除";
                default: break;
                }
            }
        }
        const int tagIndex = HitTagChip(x, y, row);
        if (tagIndex >= 0) {
            const Entry& entry =
                entries_[static_cast<size_t>(shown_[static_cast<size_t>(row)])];
            const float bottom =
                RowTop(row) + rowHeights_[static_cast<size_t>(row)] - kCardPadY * s;
            const float top = bottom - kCardTagH * s;
            float cx = kPad * s + kCardPadX * s;
            const std::vector<std::wstring> typeTags = TypeTagsFor(entry);
            int slot = 0;
            for (const auto& typeTag : typeTags) {
                const float typeW = TextWidth(typeTag, tagFormat_.Get()) + 8.0f * s;
                if (tagIndex == slot && anchor) {
                    *anchor = D2D1::RectF(cx, top, cx + typeW, bottom);
                }
                cx += typeW + 6.0f * s;
                ++slot;
            }
            for (int i = 0; i < static_cast<int>(entry.tags.size()); ++i) {
                const float w =
                    TextWidth(entry.tags[static_cast<size_t>(i)], tagFormat_.Get()) +
                    8.0f * s;
                if (tagIndex == slot && anchor) {
                    *anchor = D2D1::RectF(cx, top, cx + w, bottom);
                }
                cx += w + 6.0f * s;
                ++slot;
            }
            if (tagIndex == slot && anchor) {
                const float plusW = 16.0f * s;
                *anchor = D2D1::RectF(cx, top, cx + plusW, bottom);
            }
            return L"新增标签";
        }
    }
    return L"";
}

void ClipboardBubble::ClearHover()
{
    hovered_ = -1;
    hoveredAction_ = -1;
    hoveredChip_ = -1;
    hoveredTag_ = -1;
    hoveredPlus_ = false;
    hoveredPin_ = false;
    hoveredTagBar_ = false;
    hoveredModalButton_ = 0;
    settingsHover_ = -1;
    hoveredSettingsAdd_ = false;
}

D2D1_RECT_F ClipboardBubble::SettingsCardRect() const
{
    const float s = scale_;
    const float w = 340.0f * s;
    const float h = 430.0f * s;
    return D2D1::RectF((width_ - w) * 0.5f, (height_ - h) * 0.5f,
                       (width_ + w) * 0.5f, (height_ + h) * 0.5f);
}

D2D1_RECT_F ClipboardBubble::SettingsRowRect(int row) const
{
    const float s = scale_;
    const D2D1_RECT_F card = SettingsCardRect();
    const float top = card.top + 46.0f * s + static_cast<float>(row) * 44.0f * s;
    return D2D1::RectF(card.left + 14.0f * s, top, card.right - 14.0f * s, top + 38.0f * s);
}

int ClipboardBubble::SettingsRowAt(float x, float y) const
{
    for (int i = 0; i < static_cast<int>(categories_.size()); ++i) {
        if (rack::PointIn(SettingsRowRect(i), x, y)) return i;
    }
    return -1;
}

void ClipboardBubble::OpenSettings()
{
    settingsOpen_ = true;
    settingsDrag_ = -1;
    settingsHover_ = -1;
    hoveredGear_ = true;
    if (edit_) ShowWindow(edit_, SW_HIDE);
    ActivateForInput();
    Render();
}

void ClipboardBubble::CloseSettings()
{
    settingsOpen_ = false;
    settingsDrag_ = -1;
    if (edit_) ShowWindow(edit_, SW_SHOWNOACTIVATE);

    LayoutEditors();
    Render();
    SetFocus(hwnd());
}

void ClipboardBubble::ToggleCategoryHidden(int index)
{
    if (index < 0 || index >= static_cast<int>(categories_.size())) return;
    categories_[static_cast<size_t>(index)].hidden = !categories_[static_cast<size_t>(index)].hidden;
    SaveCategories();
    RefreshVisibleCategories();
    RebuildShown();
    Reload(true);
}

void ClipboardBubble::DeleteCategory(int index)
{
    if (index < 0 || index >= static_cast<int>(categories_.size())) return;
    if (categories_[static_cast<size_t>(index)].builtin >= 0) return;
    const std::wstring name = categories_[static_cast<size_t>(index)].name;
    /* 分类是导航、标签是卡片内容：删分类只删导航，不碰条目上的标签。 */
    categories_.erase(categories_.begin() + index);
    SaveCategories();
    RefreshVisibleCategories();
    RebuildShown();
    Reload(true);
}

void ClipboardBubble::OpenRenameCategory(int index)
{
    if (index < 0 || index >= static_cast<int>(categories_.size())) return;
    categoryEditorIcon_ = categories_[static_cast<size_t>(index)].icon;
    categoryEditorHideTitle_ = !categories_[static_cast<size_t>(index)].showTitle;
    categoryEmojiOpen_ = false;
    categoryEmojiScroll_ = 0.0f;
    hoveredModalButton_ = 0;
    settingsDrag_ = -1;
    settingsDrop_ = -1;
    if (GetCapture() == hwnd()) ReleaseCapture();
    renamingCategory_ = index;
    categoryEditorOpen_ = true;
    tagEditorOpen_ = false;
    if (edit_) ShowWindow(edit_, SW_HIDE);
    CreateModalEdit();
    if (modalEdit_) {
        SetWindowTextW(modalEdit_, categories_[static_cast<size_t>(index)].name.c_str());
        ActivateForInput();
        SetFocus(modalEdit_);
        SendMessageW(modalEdit_, EM_SETSEL, 0, -1);
    }
    LayoutEditors();
    Render();
}

void ClipboardBubble::PaintSettings(ID2D1RenderTarget* target, const Brushes& b)
{
    const float s = scale_;
    target->FillRoundedRectangle(
        D2D1::RoundedRect(D2D1::RectF(0.0f, kArrowH * s, width_, height_), 10.0f * s,
                          10.0f * s),
        b.dim.Get());
    const D2D1_RECT_F card = SettingsCardRect();
    target->FillRoundedRectangle(D2D1::RoundedRect(card, 16.0f * s, 16.0f * s),
                                 b.card.Get());
    target->DrawRoundedRectangle(D2D1::RoundedRect(card, 16.0f * s, 16.0f * s),
                                 b.border.Get(), 1.0f * s);
    if (titleFormat_) {
        target->DrawText(L"分类设置", 4, titleFormat_.Get(),
                         D2D1::RectF(card.left + 16.0f * s, card.top + 10.0f * s,
                                     card.right - 16.0f * s, card.top + 32.0f * s),
                         b.fg.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
    for (int i = 0; i < static_cast<int>(categories_.size()); ++i) {
        const D2D1_RECT_F row = SettingsRowRect(i);
        if (row.bottom > card.bottom - 54.0f * s) break;
        const bool hidden = categories_[static_cast<size_t>(i)].hidden;
        const bool custom = categories_[static_cast<size_t>(i)].builtin < 0;
        target->FillRoundedRectangle(D2D1::RoundedRect(row, 8.0f * s, 8.0f * s),
                                     b.secondary.Get());
        if (iconDrag_) {
            DrawGlyph(target, iconDrag_.Get(),
                      D2D1::Point2F(row.left + 14.0f * s, (row.top + row.bottom) * 0.5f),
                      12.0f * s, b.muted.Get());
        }
        if (textFormat_) {
            target->DrawText(categories_[static_cast<size_t>(i)].name.c_str(),
                             static_cast<UINT32>(categories_[static_cast<size_t>(i)].name.size()),
                             textFormat_.Get(),
                             D2D1::RectF(row.left + 30.0f * s, row.top,
                                         row.right - 112.0f * s, row.bottom),
                             hidden ? b.muted.Get() : b.fg.Get(),
                             D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
        /* 开关 */
        const D2D1_RECT_F track = D2D1::RectF(row.right - 106.0f * s,
                                              (row.top + row.bottom) * 0.5f - 9.0f * s,
                                              row.right - 72.0f * s,
                                              (row.top + row.bottom) * 0.5f + 9.0f * s);
        target->FillRoundedRectangle(D2D1::RoundedRect(track, 9.0f * s, 9.0f * s),
                                     hidden ? b.secondaryFg.Get() : b.success.Get());
        const float knobX = hidden ? track.left + 7.0f * s : track.right - 7.0f * s;
        target->FillEllipse(D2D1::Ellipse(D2D1::Point2F(knobX, (track.top + track.bottom) * 0.5f),
                                          7.0f * s, 7.0f * s),
                            b.card.Get());
        if (custom) {
            if (buttonFormat_) {
                target->DrawText(L"改", 1, buttonFormat_.Get(),
                                 D2D1::RectF(row.right - 66.0f * s, row.top,
                                             row.right - 44.0f * s, row.bottom),
                                 b.secondaryFg.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
            }
            if (iconDelete_) {
                DrawGlyph(target, iconDelete_.Get(),
                          D2D1::Point2F(row.right - 26.0f * s, (row.top + row.bottom) * 0.5f),
                          12.0f * s, b.secondaryFg.Get());
            }
        }
    }
    if (buttonFormat_) {
        const D2D1_RECT_F done = D2D1::RectF(card.right - 84.0f * s,
                                             card.bottom - 42.0f * s,
                                             card.right - 14.0f * s,
                                             card.bottom - 12.0f * s);
        target->FillRoundedRectangle(D2D1::RoundedRect(done, 8.0f * s, 8.0f * s),
                                     b.primary.Get());
        target->DrawText(L"完成", 2, buttonFormat_.Get(), done, b.primaryFg.Get(),
                         D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
}

D2D1_RECT_F ClipboardBubble::SettingsAddRect() const
{
    const float s = scale_;
    const D2D1_RECT_F card = ManagerCardRect(false);
    const float pad = 8.0f * s, gap = 5.0f * s, tileH = 38.0f * s;
    const int firstVisible = visibleCats_.empty() ? -1 : visibleCats_.front();
    float x = card.left + pad, y = card.top + pad;
    for (int i = 0; i < static_cast<int>(categories_.size()); ++i) {
        const Category& category = categories_[static_cast<size_t>(i)];
        if (category.hidden) continue;
        const float w = ManagerChipWidth(category);
        if (x + w > card.right - pad) { x = card.left + pad; y += tileH + gap; }
        x += w + (i == firstVisible ? 10.5f * s : gap);
    }
    if (x + tileH > card.right - pad) { x = card.left + pad; y += tileH + gap; }
    if (y + tileH > card.bottom - pad) return D2D1::RectF();
    return D2D1::RectF(x, y, x + tileH, y + tileH);
}

D2D1_RECT_F ClipboardBubble::ManagerCardRect(bool hidden) const
{
    const float s = scale_;
    const float top = SearchTop() + kSearchH * s + 10.0f * s;
    const float bottom = height_ - kPad * s;
    const float gap = 10.0f * s;
    const float total = bottom - top - gap;
    const float topH = total * 0.5f;
    return hidden ? D2D1::RectF(kPad * s, top + topH + gap, width_ - kPad * s, bottom)
                  : D2D1::RectF(kPad * s, top, width_ - kPad * s, top + topH);
}

float ClipboardBubble::ManagerChipWidth(const Category& category) const
{
    const float s = scale_;
    const std::wstring label = category.ChipLabel();
    return std::max(38.0f * s, TextWidth(label, chipFormat_.Get()) + 24.0f * s);
}

D2D1_RECT_F ClipboardBubble::ManagerRowRect(int index) const
{
    if (index < 0 || index >= static_cast<int>(categories_.size())) return D2D1::RectF();
    const float s = scale_;
    const bool hidden = categories_[static_cast<size_t>(index)].hidden;
    const D2D1_RECT_F card = ManagerCardRect(hidden);
    const float pad = 8.0f * s, gap = 5.0f * s, tileH = 38.0f * s;
    const int firstVisible = visibleCats_.empty() ? -1 : visibleCats_.front();
    float x = card.left + pad, y = card.top + pad;
    for (int i = 0; i < static_cast<int>(categories_.size()); ++i) {
        const Category& category = categories_[static_cast<size_t>(i)];
        if (category.hidden != hidden) continue;
        const float w = ManagerChipWidth(category);
        if (x + w > card.right - pad) {
            x = card.left + pad;
            y += tileH + gap;
        }
        if (y + tileH > card.bottom - pad) return D2D1::RectF();
        if (i == index) return D2D1::RectF(x, y, x + w, y + tileH);
        x += w + (i == firstVisible && !hidden ? 10.5f * s : gap);
    }
    return D2D1::RectF();
}

int ClipboardBubble::ManagerDropAt(float x, float y, bool* after) const
{
    if (after) *after = false;
    const D2D1_RECT_F bottomCard = ManagerCardRect(true);
    const bool hidden = y >= bottomCard.top - 6.0f * scale_;
    int best = -1;
    int last = -1;
    float bestDist = 1e9f;
    for (int i = 0; i < static_cast<int>(categories_.size()); ++i) {
        const Category& category = categories_[static_cast<size_t>(i)];
        if (category.hidden != hidden) continue;
        const D2D1_RECT_F row = ManagerRowRect(i);
        if (row.right <= row.left) continue;
        const float cx = (row.left + row.right) * 0.5f;
        const float cy = (row.top + row.bottom) * 0.5f;
        const float d = (cx - x) * (cx - x) + (cy - y) * (cy - y);
        if (d < bestDist) {
            bestDist = d;
            best = i;
        }
        last = i;
    }
    if (last >= 0 && after) {
        const D2D1_RECT_F tail = ManagerRowRect(last);
        if (tail.right > tail.left && (x > tail.right - 8.0f * scale_ ||
                                       y > tail.bottom - 8.0f * scale_)) {
            *after = true;
            return last;
        }
    }
    return best;
}

int ClipboardBubble::ManagerRowAt(float x, float y) const
{
    for (int i = 0; i < static_cast<int>(categories_.size()); ++i) {
        const D2D1_RECT_F row = ManagerRowRect(i);
        if (row.right <= row.left) continue;
        if (rack::PointIn(row, x, y)) return i;
    }
    return -1;
}

bool ClipboardBubble::CategoryHasItems(int index) const
{
    if (index < 0 || index >= static_cast<int>(categories_.size())) return false;
    const std::wstring& name = categories_[static_cast<size_t>(index)].name;
    for (const auto& entry : entries_) {
        for (const auto& tag : entry.tags) {
            if (tag == name) return true;
        }
    }
    return false;
}

void ClipboardBubble::PaintCategoryManager(ID2D1RenderTarget* target, const Brushes& b)
{
    const float s = scale_;
    for (int cardIndex = 0; cardIndex < 2; ++cardIndex) {
        const bool hiddenCard = cardIndex == 1;
        const D2D1_RECT_F card = ManagerCardRect(hiddenCard);
        target->FillRoundedRectangle(D2D1::RoundedRect(card, 8.0f * s, 8.0f * s),
                                     b.cardBg.Get());
    }
    const int firstVisible = visibleCats_.empty() ? -1 : visibleCats_.front();
    for (int i = 0; i < static_cast<int>(categories_.size()); ++i) {
        const Category& category = categories_[static_cast<size_t>(i)];
        const D2D1_RECT_F row = ManagerRowRect(i);
        if (row.right <= row.left) continue;
        const bool custom = category.builtin < 0;
        const bool active = i == settingsHover_;
        /* 深色：行用 #262626、卡片 #1A1A1A；浅色对应地行用白色、卡片 #F5F4F4，
           让分类行和卡片底色拉开一层。 */
        ID2D1Brush* rowFill = active ? b.tagHover.Get() : b.tagBg.Get();
        target->FillRoundedRectangle(D2D1::RoundedRect(row, 8.0f * s, 8.0f * s), rowFill);
        const std::wstring label = category.ChipLabel();
        if (chipFormat_) {
            target->DrawText(label.c_str(),
                             static_cast<UINT32>(label.size()), chipFormat_.Get(),
                             D2D1::RectF(row.left + 6.0f * s, row.top,
                                         row.right - 6.0f * s, row.bottom),
                             category.hidden ? b.muted.Get() : b.fg.Get(),
                             D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
        /* 默认（第一个可见）分类右侧的分割线：和剪切板分类设置同款极浅竖线。 */
        if (!category.hidden && i == firstVisible) {
            const float sepX = row.right + 5.0f * s;
            target->DrawLine(D2D1::Point2F(sepX, row.top + 5.0f * s),
                             D2D1::Point2F(sepX, row.bottom - 5.0f * s),
                             b.border.Get(), 0.5f * s);
        }
        if (custom && i == settingsHover_) {
            const float bx = row.right - 4.0f * s;
            const float by = row.top + 4.0f * s;
            target->FillEllipse(D2D1::Ellipse(D2D1::Point2F(bx, by), 8.0f * s, 8.0f * s),
                                b.danger.Get());
            target->DrawLine(D2D1::Point2F(bx - 3.0f * s, by - 3.0f * s),
                             D2D1::Point2F(bx + 3.0f * s, by + 3.0f * s),
                             b.onDanger.Get(), 1.4f * s);
            target->DrawLine(D2D1::Point2F(bx - 3.0f * s, by + 3.0f * s),
                             D2D1::Point2F(bx + 3.0f * s, by - 3.0f * s),
                             b.onDanger.Get(), 1.4f * s);
        }
    }
    if (settingsDrag_ >= 0 && settingsDrag_ < static_cast<int>(categories_.size())) {
        D2D1_RECT_F slot = settingsDrop_ >= 0 ? ManagerRowRect(settingsDrop_)
                                                  : D2D1::RectF();
        if (slot.right <= slot.left) {
            const D2D1_RECT_F card = ManagerCardRect(settingsDropHidden_);
            slot = D2D1::RectF(card.left + 6.0f * s, card.top + 6.0f * s,
                               card.left + 66.0f * s, card.top + 40.0f * s);
        }
        if (slot.right > slot.left) {
            float barX = settingsDropAfter_ ? slot.right + 1.0f * s : slot.left - 3.0f * s;
            const D2D1_RECT_F bar = D2D1::RectF(barX, slot.top + 3.0f * s, barX + 2.0f * s,
                                                slot.top + 31.0f * s);
            target->FillRoundedRectangle(D2D1::RoundedRect(bar, 6.0f * s, 6.0f * s),
                                         b.insertion.Get());
        }
        float w = slot.right - slot.left;
        float h = slot.bottom - slot.top;
        if (w <= 0.0f) { w = 110.0f * s; h = 34.0f * s; }
        const D2D1_RECT_F ghost = D2D1::RectF(dragX_ - w * 0.5f, dragY_ - h * 0.5f,
                                              dragX_ + w * 0.5f, dragY_ + h * 0.5f);
        target->FillRoundedRectangle(D2D1::RoundedRect(ghost, 8.0f * s, 8.0f * s),
                                     b.plusBg.Get());
        target->DrawRoundedRectangle(D2D1::RoundedRect(ghost, 8.0f * s, 8.0f * s),
                                     b.plusHover.Get(), 1.0f * s);
        if (chipFormat_) {
            const std::wstring& name = categories_[static_cast<size_t>(settingsDrag_)].name;
            target->DrawText(name.c_str(), static_cast<UINT32>(name.size()),
                             chipFormat_.Get(), ghost, b.fg.Get(),
                             D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
    }
    {
        const D2D1_RECT_F add = SettingsAddRect();
        if (add.right > add.left) {
            target->FillRoundedRectangle(
                D2D1::RoundedRect(add, 8.0f * s, 8.0f * s),
                hoveredSettingsAdd_ ? b.tagHover.Get() : b.tagBg.Get());
            const float cx = (add.left + add.right) * 0.5f;
            const float cy = (add.top + add.bottom) * 0.5f;
            ID2D1Brush* ink = hoveredSettingsAdd_ ? b.fg.Get() : b.muted.Get();
            target->DrawLine(D2D1::Point2F(cx - 5.0f * s, cy),
                             D2D1::Point2F(cx + 5.0f * s, cy), ink, 1.4f * s);
            target->DrawLine(D2D1::Point2F(cx, cy - 5.0f * s),
                             D2D1::Point2F(cx, cy + 5.0f * s), ink, 1.4f * s);
        }
    }
    {
        /* 剪切板同款提示文案：没有隐藏分类，或隐藏分类还没排到提示位置时显示；
           胶囊盖到文案位置才收起。 */
        const D2D1_RECT_F card = ManagerCardRect(true);
        const float pad = 8.0f * s, gap = 5.0f * s, tileH = 38.0f * s;
        float x = card.left + pad, y = card.top + pad, contentBottom = y;
        for (int i = 0; i < static_cast<int>(categories_.size()); ++i) {
            const Category& category = categories_[static_cast<size_t>(i)];
            if (!category.hidden) continue;
            const float w = ManagerChipWidth(category);
            if (x + w > card.right - pad) { x = card.left + pad; y += tileH + gap; }
            x += w + gap;
            contentBottom = y + tileH;
        }
        const float hintTop = (card.top + card.bottom) * 0.5f - 10.0f * s;
        if (chipFormat_ && contentBottom < hintTop) {
            const wchar_t* hint = L"拖拽排序，拖入此处隐藏；双击编辑分类名称";
            target->DrawText(hint, static_cast<UINT32>(wcslen(hint)), chipFormat_.Get(),
                             D2D1::RectF(card.left + 12.0f * s, card.top,
                                         card.right - 12.0f * s, card.bottom),
                             b.muted.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
    }
}

std::vector<int> ClipboardBubble::ActionsFor(const Entry& entry) const
{
    std::vector<int> actions;
    actions.push_back(0); /* copy */
    /* 图片分类里也有「剪贴板图片」：它们同样落盘在剪贴板缓存目录，宿主能直接
       在资源管理器里定位。和截图/图片历史卡一样给「在文件夹中显示」。 */
    const bool reveal = entry.kind == SNOWAIR_ENTRY_FILES ||
                        entry.kind == SNOWAIR_ENTRY_MEDIA ||
                        entry.kind == SNOWAIR_ENTRY_IMAGE;
    if (reveal) actions.push_back(1);
    /* 所有类型都能上绳：文字/图片/录屏/文件各有自己的卡片形态。 */
    actions.push_back(2);
    if (HostEntryFlagsAvailable()) actions.push_back(4); /* 收藏（和剪切板共用数据） */
    actions.push_back(3); /* delete */
    return actions;
}

int ClipboardBubble::HitAction(float x, float y, int row) const
{
    if (row < 0 || row >= static_cast<int>(shown_.size())) return -1;
    const Entry& entry = entries_[static_cast<size_t>(shown_[static_cast<size_t>(row)])];
    const std::vector<int> actions = ActionsFor(entry);
    if (actions.empty()) return -1;
    const float s = scale_;
    const float top = RowTop(row) + kCardHeaderTop * s + (kCardHeaderH - kActionSize) * 0.5f * s;
    const float right = width_ - kPad * s - kCardPadX * s;
    const int count = static_cast<int>(actions.size());
    const float groupW = count * kActionSize * s + (count - 1) * kActionGap * s;
    const float start = right - groupW;
    if (y < top || y > top + kActionSize * s) return -1;
    for (int i = 0; i < count; ++i) {
        const float bx = start + i * (kActionSize + kActionGap) * s;
        if (x >= bx && x <= bx + kActionSize * s) return i;
    }
    return -1;
}

D2D1_RECT_F ClipboardBubble::PinRect(int row) const
{
    if (row < 0 || row >= static_cast<int>(shown_.size())) return D2D1::RectF();
    const float s = scale_;
    const float top = RowTop(row);
    const float bottom = top + rowHeights_[static_cast<size_t>(row)];
    const float size = kCardTagH * s;
    const float right = width_ - kPad * s - kCardPadX * s;
    return D2D1::RectF(right - size, bottom - kCardPadY * s - size, right,
                       bottom - kCardPadY * s);
}

int ClipboardBubble::HitPin(float x, float y, int row) const
{
    if (!HostEntryFlagsAvailable()) return -1;
    const D2D1_RECT_F rect = PinRect(row);
    if (rect.right <= rect.left) return -1;
    return rack::PointIn(rect, x, y) ? 1 : 0;
}

int ClipboardBubble::HitTagChip(float x, float y, int row) const
{
    if (row < 0 || row >= static_cast<int>(shown_.size())) return -1;
    const Entry& entry = entries_[static_cast<size_t>(shown_[static_cast<size_t>(row)])];
    const float s = scale_;
    const float bottom = RowTop(row) + rowHeights_[static_cast<size_t>(row)] - kCardPadY * s;
    const float top = bottom - kCardTagH * s;
    if (y < top || y > bottom) return -1;
    float cx = kPad * s + kCardPadX * s;
    const float pinReserve =
        HostEntryFlagsAvailable() ? (kCardTagH * s + 6.0f * s) : 0.0f;
    const float right = width_ - kPad * s - kCardPadX * s - pinReserve;
    const float plusW = 16.0f * s;
    const float tagLimit = right - plusW - 6.0f * s;
    float w = 0.0f;
    int slot = 0;
    for (const auto& typeTag : TypeTagsFor(entry)) {
        w = TextWidth(typeTag, tagFormat_.Get()) + 8.0f * s;
        if (cx + w > tagLimit) return -1;
        if (x >= cx && x <= cx + w) return slot;
        cx += w + 6.0f * s;
        ++slot;
    }
    for (int i = 0; i < static_cast<int>(entry.tags.size()); ++i) {
        w = TextWidth(entry.tags[static_cast<size_t>(i)], tagFormat_.Get()) + 8.0f * s;
        if (cx + w > tagLimit) return -1;
        if (x >= cx && x <= cx + w) return slot;
        cx += w + 6.0f * s;
        ++slot;
    }
    if (cx + plusW <= right && x >= cx && x <= cx + plusW) {
        return slot;
    }
    return -1;
}

std::vector<std::wstring> ClipboardBubble::TypeTagsFor(const Entry& entry) const
{
    /* 类型标签的文案 / 拆分规则对齐轻雪 WinClipboard 的 MakeClipboardEntry /
       MakeHistoryEntry：屏幕录制叫「屏幕录制」、色值叫「色值」；图文合一卡在
       宿主里是两枚标签「图片」+「文字/链接/色值」，这里也一样画两枚。 */
    std::vector<std::wstring> tags;
    auto sourceTag = [&]() -> std::wstring {
        switch (entry.source) {
        case SNOWAIR_SOURCE_FULLSCREEN: return L"截取全屏";
        case SNOWAIR_SOURCE_FOCUSED:    return L"焦点窗口";
        case SNOWAIR_SOURCE_LONG:       return L"长截图";
        case SNOWAIR_SOURCE_AUTOSAVE:   return L"自动保存";
        case SNOWAIR_SOURCE_CAPTURE:    return L"截图";
        default:                        return std::wstring();
        }
    };
    if (entry.kind == SNOWAIR_ENTRY_TEXT) {
        if (!entry.attached.empty()) {
            tags.push_back(L"图片");
            if (entry.isColor) tags.push_back(L"色值");
            else if (entry.isLink) tags.push_back(L"链接");
            else tags.push_back(L"文字");
        } else if (entry.isColor) {
            tags.push_back(L"色值");
        } else if (entry.isLink) {
            tags.push_back(L"链接");
        } else {
            /* 普通文字、便签和以文字存放的 SVG 都和剪切板一样标「文字」。 */
            tags.push_back(L"文字");
        }
        return tags;
    }
    if (entry.animated) {
        tags.push_back(entry.source == SNOWAIR_SOURCE_RECORD ? L"动图录制" : L"动图");
        return tags;
    }
    if (entry.source == SNOWAIR_SOURCE_RECORD) {
        /* 宿主里的录屏历史来源标签叫「屏幕录制」（设置→分类里仍叫「录屏」）。 */
        tags.push_back(L"屏幕录制");
        return tags;
    }
    if (entry.kind == SNOWAIR_ENTRY_MEDIA) {
        tags.push_back(L"屏幕录制");
        return tags;
    }
    if (entry.kind == SNOWAIR_ENTRY_IMAGE) {
        if (entry.source == SNOWAIR_SOURCE_CLIPBOARD || entry.source == SNOWAIR_SOURCE_OTHER) {
            tags.push_back(L"图片");
        } else {
            std::wstring src = sourceTag();
            tags.push_back(src.empty() ? std::wstring(L"图片") : std::move(src));
        }
        return tags;
    }
    if (entry.kind == SNOWAIR_ENTRY_FILES) {
        if (entry.source == SNOWAIR_SOURCE_CLIPBOARD || entry.source == SNOWAIR_SOURCE_OTHER) {
            /* 剪切板里的普通文件：即使文件是视频，宿主剪切板也只标「文件」+ 分辨率/时长。 */
            tags.push_back(L"文件");
        } else {
            std::wstring src = sourceTag();
            tags.push_back(src.empty() ? std::wstring(L"文件") : std::move(src));
        }
        return tags;
    }
    return tags;
}

/* ------------------------------------------------------------------ */
/* 绘制 */
/* ------------------------------------------------------------------ */

void ClipboardBubble::UpdateSearchEditVisibility()
{
    if (!edit_) return;
    const bool modal = noteEditorOpen_ || categoryEditorOpen_ || tagEditorOpen_ ||
                       deleteConfirm_ >= 0;
    const bool show = !modal && !settingsOpen_;
    if (show == searchEditVisible_) return;
    searchEditVisible_ = show;
    ShowWindow(edit_, show ? SW_SHOWNOACTIVATE : SW_HIDE);
}

void ClipboardBubble::Paint(ID2D1RenderTarget* target)
{
    UpdateSearchEditVisibility();
    if (!target) return;
    const float s = scale_;
    const float w = width_;
    const float h = height_;

    Brushes b;
    auto make = [&](const D2D1_COLOR_F& color, ComPtr<ID2D1SolidColorBrush>& out) {
        target->CreateSolidColorBrush(color, out.GetAddressOf());
    };
    make(theme_.fg, b.fg);
    make(theme_.fgTertiary, b.muted);
    make(theme_.fgSecondary, b.secondaryFg);
    make(theme_.border, b.border);
    make(theme_.accent, b.accent);
    make(theme_.primary, b.primary);
    make(theme_.primaryFg, b.primaryFg);
    make(theme_.secondary, b.secondary);
    make(theme_.card, b.card);
    make(theme_.bg, b.panel);
    make(theme_.canvas.a > 0.01f ? theme_.canvas : theme_.bg, b.canvas);
    make(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.35f), b.dim);
    make(theme_.contentBorder.a > 0.01f ? theme_.contentBorder : theme_.border,
         b.contentBorder);
    make(theme_.dark ? util::Rgb(0x4A4A4A) : util::Rgb(0xF5F4F4), b.chipBg);
    /* 搜索框是主输入区，比面板明显一档；右侧 +/齿轮是辅助按钮，浅色下压到接近面板。 */
    make(theme_.dark ? util::Rgb(0x1A1A1A) : util::Rgb(0xF5F4F4), b.searchBg);
    make(theme_.dark ? util::Rgb(0x3A3A3A) : util::Rgb(0xF5F4F4), b.iconBg);
    make(theme_.dark ? util::Rgb(0x4A4A4A) : util::Rgb(0xE5E5E5), b.iconHover);
    /* 分类设置处于选中态时常驻一个更明显的底，图标同时变绿。 */
    make(theme_.dark ? util::Rgb(0x4A4A4A) : util::Rgb(0xE5E5E5), b.iconSelected);
    make(theme_.dark ? util::Rgb(0x3A3A3A) : util::Rgb(0xE5E5E5), b.hoverBg);
    /* 深色：面板 #262626、卡片 #1A1A1A，靠深浅差分层；浅色对应地用
       比白面板深一档的灰（#F5F4F4）填充卡片，而不是和面板同色只剩描边。 */
    make(theme_.dark ? util::Rgb(0x1A1A1A) : util::Rgb(0xF5F4F4), b.cardBg);
    make(theme_.dark ? util::Rgb(0x3A3A3A) : util::Rgb(0xE5E5E5), b.tagBg);
    make(theme_.dark ? util::Rgb(0x4A4A4A) : util::Rgb(0xD4D4D4), b.tagHover);
    make(theme_.dark ? util::Rgb(0x3A3A3A) : util::Rgb(0xE5E5E5), b.plusBg);
    make(theme_.dark ? util::Rgb(0x4A4A4A) : util::Rgb(0xD4D4D4), b.plusHover);
    make(theme_.dark ? util::Rgb(0x4A4A4A) : util::Rgb(0xE5E5E5), b.selectedBg);
    make(util::Rgb(0x34C759), b.success);
    make(util::Rgb(0xEF4444), b.danger);
    auto lighten = [](D2D1_COLOR_F color, float delta) {
        color.r = std::min(1.0f, color.r + delta);
        color.g = std::min(1.0f, color.g + delta);
        color.b = std::min(1.0f, color.b + delta);
        return color;
    };
    /* 弹窗实心按钮的悬停色：在本体色上提亮一点，避免再用一套颜色。 */
    make(lighten(theme_.primary, 0.09f), b.primaryHover);
    make(lighten(util::Rgb(0xEF4444), 0.09f), b.dangerHover);
    /* 弹窗（新建/重命名/删除分类）用独立底色，和面板拉开层次。 */
    make(theme_.dark ? util::Rgb(0x2C2C2C) : util::Rgb(0xFFFFFF), b.modalCard);
    make(theme_.dark ? util::Rgb(0x4A4A4A) : theme_.border, b.modalBorder);
    make(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.10f), b.modalShadow);
    make(util::Rgb(0x34C759), b.insertion);
    make(theme_.dark ? util::Rgb(0x333333) : util::Rgb(0xEFEFEF), b.disabledBg);
    make(util::Rgb(0xFFFFFF), b.onDanger);

    const float oy = kArrowH * s;
    if (graphics_ && graphics_->d2d()) {
        ComPtr<ID2D1PathGeometry> shape;
        if (SUCCEEDED(graphics_->d2d()->CreatePathGeometry(shape.GetAddressOf())) && shape) {
            ComPtr<ID2D1GeometrySink> sink;
            if (SUCCEEDED(shape->Open(sink.GetAddressOf())) && sink) {
                const float r = 16.0f * s;
                const float left = 1.0f * s;
                const float right = w - 1.0f * s;
                const float top = oy + 1.0f * s;
                const float bottom = h - 1.0f * s;
                const float half = 8.0f * s;
                const float apexY = 0.5f * s;
                auto arc = [&](D2D1_POINT_2F to) {
                    D2D1_ARC_SEGMENT segment{};
                    segment.point = to;
                    segment.size = D2D1::SizeF(r, r);
                    segment.rotationAngle = 0.0f;
                    segment.sweepDirection = D2D1_SWEEP_DIRECTION_CLOCKWISE;
                    segment.arcSize = D2D1_ARC_SIZE_SMALL;
                    sink->AddArc(segment);
                };
                sink->SetFillMode(D2D1_FILL_MODE_WINDING);
                sink->BeginFigure(D2D1::Point2F(left + r, top), D2D1_FIGURE_BEGIN_FILLED);
                sink->AddLine(D2D1::Point2F(anchorX_ - half, top));
                sink->AddLine(D2D1::Point2F(anchorX_, apexY));
                sink->AddLine(D2D1::Point2F(anchorX_ + half, top));
                sink->AddLine(D2D1::Point2F(right - r, top));
                arc(D2D1::Point2F(right, top + r));
                sink->AddLine(D2D1::Point2F(right, bottom - r));
                arc(D2D1::Point2F(right - r, bottom));
                sink->AddLine(D2D1::Point2F(left + r, bottom));
                arc(D2D1::Point2F(left, bottom - r));
                sink->AddLine(D2D1::Point2F(left, top + r));
                arc(D2D1::Point2F(left + r, top));
                sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                sink->Close();
                target->FillGeometry(shape.Get(), b.panel.Get());
                target->DrawGeometry(shape.Get(), b.border.Get(), 1.0f * s);
            }
        }
    }

    PaintHeader(target, b);
    if (settingsOpen_) {
        PaintCategoryManager(target, b);
    } else {
        target->PushAxisAlignedClip(
            D2D1::RectF(0.0f, ListTop() - 2.0f * s, w, h - kPad * s),
            D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        PaintCards(target, b);
        target->PopAxisAlignedClip();
        if (shown_.empty()) PaintEmptyState(target, b);
    }
    PaintModals(target, b);

    if (!tooltipText_.empty() && chipFormat_) {
        const float padX = 8.0f * s;
        const float tipH = 22.0f * s;
        const float triH = 6.0f * s;
        const float triHalf = 5.5f * s;
        const float gap = 4.0f * s;
        const float tipW = TextWidth(tooltipText_, chipFormat_.Get()) + 2.0f * padX;
        const D2D1_RECT_F anchor = tooltipAnchor_;
        const float centerX = (anchor.left + anchor.right) * 0.5f;
        float x = rack::Clamp(centerX - tipW * 0.5f, 4.0f * s,
                              std::max(4.0f * s, width_ - tipW - 4.0f * s));
        const bool above = anchor.top - gap - triH - tipH >= 4.0f * s;
        float y = above ? anchor.top - gap - triH - tipH : anchor.bottom + gap + triH;
        y = rack::Clamp(y, 4.0f * s,
                        std::max(4.0f * s, height_ - tipH - triH - 4.0f * s));
        const float margin = 6.0f * s + triHalf + 2.0f * s;
        float apexX = centerX;
        if (x + margin <= x + tipW - margin) {
            apexX = rack::Clamp(centerX, x + margin, x + tipW - margin);
        } else {
            apexX = x + tipW * 0.5f;
        }
        const float l = x;
        const float t = y;
        const float r = x + tipW;
        const float tipBottom = y + tipH;
        const float rad = 6.0f * s;

        ComPtr<ID2D1SolidColorBrush> fill;
        ComPtr<ID2D1SolidColorBrush> edge;
        ComPtr<ID2D1SolidColorBrush> ink;
        // 提示与背景反色：深色界面用浅色气泡，浅色界面用深色气泡。
        const D2D1_COLOR_F fillColor = theme_.dark
            ? D2D1::ColorF(0.98f, 0.98f, 0.98f)
            : D2D1::ColorF(0.149f, 0.149f, 0.149f);
        const D2D1_COLOR_F inkColor = theme_.dark
            ? D2D1::ColorF(0.09f, 0.09f, 0.09f)
            : D2D1::ColorF(0.98f, 0.98f, 0.98f);
        const D2D1_COLOR_F edgeColor = theme_.dark
            ? D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.12f)
            : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.18f);
        if (FAILED(target->CreateSolidColorBrush(fillColor, fill.GetAddressOf())) ||
            FAILED(target->CreateSolidColorBrush(edgeColor, edge.GetAddressOf())) ||
            FAILED(target->CreateSolidColorBrush(inkColor, ink.GetAddressOf()))) {
            return;
        }

        /* 气泡和三角合成一条路径，再统一描边，避免三角底座多出一条横线。 */
        ComPtr<ID2D1PathGeometry> bubble;
        bool built = false;
        if (SUCCEEDED(graphics_->d2d()->CreatePathGeometry(bubble.GetAddressOf())) &&
            bubble) {
            ComPtr<ID2D1GeometrySink> sink;
            if (SUCCEEDED(bubble->Open(sink.GetAddressOf())) && sink) {
                const auto arcTo = [&](float px, float py) {
                    D2D1_ARC_SEGMENT arc{};
                    arc.point = D2D1::Point2F(px, py);
                    arc.size = D2D1::SizeF(rad, rad);
                    arc.rotationAngle = 0.0f;
                    arc.sweepDirection = D2D1_SWEEP_DIRECTION_CLOCKWISE;
                    arc.arcSize = D2D1_ARC_SIZE_SMALL;
                    sink->AddArc(arc);
                };
                sink->BeginFigure(D2D1::Point2F(l + rad, t), D2D1_FIGURE_BEGIN_FILLED);
                if (above) {
                    sink->AddLine(D2D1::Point2F(r - rad, t));
                    arcTo(r, t + rad);
                    sink->AddLine(D2D1::Point2F(r, tipBottom - rad));
                    arcTo(r - rad, tipBottom);
                    sink->AddLine(D2D1::Point2F(apexX + triHalf, tipBottom));
                    sink->AddLine(D2D1::Point2F(apexX, tipBottom + triH));
                    sink->AddLine(D2D1::Point2F(apexX - triHalf, tipBottom));
                    sink->AddLine(D2D1::Point2F(l + rad, tipBottom));
                    arcTo(l, tipBottom - rad);
                    sink->AddLine(D2D1::Point2F(l, t + rad));
                    arcTo(l + rad, t);
                } else {
                    sink->AddLine(D2D1::Point2F(apexX - triHalf, t));
                    sink->AddLine(D2D1::Point2F(apexX, t - triH));
                    sink->AddLine(D2D1::Point2F(apexX + triHalf, t));
                    sink->AddLine(D2D1::Point2F(r - rad, t));
                    arcTo(r, t + rad);
                    sink->AddLine(D2D1::Point2F(r, tipBottom - rad));
                    arcTo(r - rad, tipBottom);
                    sink->AddLine(D2D1::Point2F(l + rad, tipBottom));
                    arcTo(l, tipBottom - rad);
                    sink->AddLine(D2D1::Point2F(l, t + rad));
                    arcTo(l + rad, t);
                }
                sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                sink->Close();
                built = true;
            }
        }
        if (built) {
            target->FillGeometry(bubble.Get(), fill.Get());
            target->DrawGeometry(bubble.Get(), edge.Get(), 1.0f * s);
        } else {
            const D2D1_ROUNDED_RECT rr =
                D2D1::RoundedRect(D2D1::RectF(l, t, r, tipBottom), rad, rad);
            target->FillRoundedRectangle(rr, fill.Get());
            target->DrawRoundedRectangle(rr, edge.Get(), 1.0f * s);
        }

        target->DrawText(tooltipText_.c_str(),
                         static_cast<UINT32>(tooltipText_.size()), chipFormat_.Get(),
                         D2D1::RectF(l, t, r, tipBottom), ink.Get(),
                         D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
}

void ClipboardBubble::PaintHeader(ID2D1RenderTarget* target, const Brushes& b)
{
    const float s = scale_;
    const float w = width_;
    const float searchTop = SearchTop();
    const float searchH = kSearchH * s;

    const D2D1_RECT_F searchRect = D2D1::RectF(
        kPad * s, searchTop,
        w - (kPad + 2.0f * kPlusW + 2.0f * kPlusGap) * s, searchTop + searchH);
    target->FillRoundedRectangle(D2D1::RoundedRect(searchRect, 8.0f * s, 8.0f * s),
                                 b.searchBg.Get());
    const bool modalOpen = noteEditorOpen_ || categoryEditorOpen_ || tagEditorOpen_ ||
                           deleteConfirm_ >= 0;
    if ((settingsOpen_ || modalOpen) && hintFormat_ && query_.empty()) {
        target->DrawText(L"请输入关键词...", 9, hintFormat_.Get(),
                         D2D1::RectF(searchRect.left + 10.0f * s, searchRect.top,
                                     searchRect.right - 10.0f * s, searchRect.bottom),
                         b.muted.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }

    const D2D1_RECT_F plusRect = D2D1::RectF(
        w - (kPad + kPlusW) * s, searchTop, w - kPad * s, searchTop + searchH);
    target->FillRoundedRectangle(D2D1::RoundedRect(plusRect, 8.0f * s, 8.0f * s),
                                 hoveredPlus_ ? b.iconHover.Get() : b.iconBg.Get());

    const D2D1_RECT_F gearRect = D2D1::RectF(
        plusRect.left - kPlusGap * s - kPlusW * s, searchTop,
        plusRect.left - kPlusGap * s, searchTop + searchH);
    target->FillRoundedRectangle(
        D2D1::RoundedRect(gearRect, 8.0f * s, 8.0f * s),
        settingsOpen_ ? b.iconSelected.Get()
                      : (hoveredGear_ ? b.iconHover.Get() : b.iconBg.Get()));
    {
        const D2D1_POINT_2F center = D2D1::Point2F(
            (gearRect.left + gearRect.right) * 0.5f, (gearRect.top + gearRect.bottom) * 0.5f);
        ID2D1Brush* ink = settingsOpen_ ? b.success.Get()
                                         : (hoveredGear_ ? b.fg.Get() : b.secondaryFg.Get());
        if (iconGear_) {
            DrawGlyph(target, iconGear_.Get(), center, 14.0f * s, ink);
        }
    }
    const float cx = (plusRect.left + plusRect.right) * 0.5f;
    const float cy = (plusRect.top + plusRect.bottom) * 0.5f;
    ID2D1Brush* plusInk = hoveredPlus_ ? b.fg.Get() : b.secondaryFg.Get();
    target->DrawLine(D2D1::Point2F(cx - 5.5f * s, cy), D2D1::Point2F(cx + 5.5f * s, cy),
                     plusInk, 1.4f * s);
    target->DrawLine(D2D1::Point2F(cx, cy - 5.5f * s), D2D1::Point2F(cx, cy + 5.5f * s),
                     plusInk, 1.4f * s);

    if (!settingsOpen_) {
        LayoutChips();
        const float left = kPad * s;
        const float right = w - kPad * s;
        target->PushAxisAlignedClip(D2D1::RectF(left, ChipsTop() - 2.0f * s, right,
                                                ChipsTop() + kChipH * s + 2.0f * s),
                                    D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        for (int i = 0; i < static_cast<int>(chipRects_.size()); ++i) {
        const D2D1_RECT_F rect = chipRects_[static_cast<size_t>(i)];
        const bool selected = i == filter_;
        const bool hovered = i == hoveredChip_;
        const std::wstring label =
            (i >= 0 && i < static_cast<int>(visibleCats_.size()))
                ? categories_[static_cast<size_t>(visibleCats_[static_cast<size_t>(i)])].ChipLabel()
                : std::wstring();
        if (selected) {
            target->FillRoundedRectangle(D2D1::RoundedRect(rect, 8.0f * s, 8.0f * s),
                                         b.selectedBg.Get());
        } else if (hovered) {
            target->FillRoundedRectangle(D2D1::RoundedRect(rect, 8.0f * s, 8.0f * s),
                                         b.hoverBg.Get());
        }
        if (chipFormat_) {
            target->DrawText(label.c_str(), static_cast<UINT32>(label.size()), chipFormat_.Get(),
                             rect, b.fg.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
    }
    target->PopAxisAlignedClip();
    }
}

void ClipboardBubble::PaintCards(ID2D1RenderTarget* target, const Brushes& b)
{
    const float s = scale_;
    for (int row = 0; row < static_cast<int>(shown_.size()); ++row) {
        float top = RowTop(row);
        float height = rowHeights_[static_cast<size_t>(row)];
        if (top + height < ListTop() - 4.0f * s || top > height_ - kPad * s) continue;
        // 可见的文本卡才精测（打开面板时只有估算高度，几万条也不必逐条建 layout）
        height = MeasureVisibleCard(row);
        top = RowTop(row);
        const Entry& entry = entries_[static_cast<size_t>(shown_[static_cast<size_t>(row)])];
        const D2D1_RECT_F card =
            D2D1::RectF(kPad * s, top, width_ - kPad * s, top + height);
        target->FillRoundedRectangle(D2D1::RoundedRect(card, 8.0f * s, 8.0f * s),
                                     b.cardBg.Get());
        if (entry.pinned) {
            /* 和剪切板一致：置顶卡片外圈一圈绿边。 */
            target->DrawRoundedRectangle(D2D1::RoundedRect(card, 8.0f * s, 8.0f * s),
                                         b.success.Get(), 1.5f * s);
        }

        const float headerTop = top + kCardHeaderTop * s;
        if (metaFormat_ && !entry.time.empty()) {
            // 时间这一行贴着卡片顶部画：放进 22 DIP 的表头里垂直居中，
            // 文字上方会空出一截。
            const D2D1_RECT_F timeRect = D2D1::RectF(
                card.left + kCardPadX * s, headerTop - 2.0f * s,
                card.right - kCardPadX * s - 134.0f * s, headerTop + 16.0f * s);
            DrawTextLayoutBlock(graphics_ ? graphics_->dwrite() : nullptr, target,
                                entry.time, metaFormat_.Get(), timeRect, b.muted.Get(),
                                false);
        }

        if (row == hovered_) {
            const std::vector<int> actions = ActionsFor(entry);
            const int count = static_cast<int>(actions.size());
            const float right = card.right - kCardPadX * s;
            const float groupW = count * kActionSize * s + (count - 1) * kActionGap * s;
            const float start = right - groupW;
            const float iconTop =
                headerTop + (kCardHeaderH - kActionSize) * 0.5f * s;
            ComPtr<ID2D1SolidColorBrush> favoriteInk;
            target->CreateSolidColorBrush(D2D1::ColorF(0xF5A623u, 1.0f),
                                          favoriteInk.GetAddressOf());
            for (int i = 0; i < count; ++i) {
                const D2D1_RECT_F btn = D2D1::RectF(
                    start + i * (kActionSize + kActionGap) * s, iconTop,
                    start + i * (kActionSize + kActionGap) * s + kActionSize * s,
                    iconTop + kActionSize * s);
                target->FillRoundedRectangle(
                    D2D1::RoundedRect(btn, 6.0f * s, 6.0f * s),
                    i == hoveredAction_ ? b.plusHover.Get() : b.plusBg.Get());
                ID2D1PathGeometry* glyph = nullptr;
                switch (actions[static_cast<size_t>(i)]) {
                case 0: glyph = iconCopy_.Get(); break;
                case 1: glyph = iconFiles_.Get(); break;
                case 2: glyph = iconPeg_.Get(); break;
                case 4:
                    glyph = entry.favorite ? iconFavorite_.Get() : iconStar_.Get();
                    break;
                default: glyph = iconDelete_.Get(); break;
                }
                const D2D1_POINT_2F center =
                    D2D1::Point2F((btn.left + btn.right) * 0.5f, (btn.top + btn.bottom) * 0.5f);
                if (glyph) {
                    ID2D1Brush* ink =
                        i == hoveredAction_ ? b.fg.Get() : b.muted.Get();
                    if (actions[static_cast<size_t>(i)] == 4 && entry.favorite &&
                        favoriteInk)
                        ink = favoriteInk.Get();
                    DrawGlyph(target, glyph, center, 12.0f * s, ink);
                }
            }
        }

        const float contentTop = headerTop + (kCardHeaderH + kCardHeaderGap) * s;
        const float contentLeft = card.left + kCardPadX * s;
        const float contentWidth = card.right - card.left - 2.0f * kCardPadX * s;
        if (entry.kind == SNOWAIR_ENTRY_TEXT && !IsSvgEntry(entry)) {
            const float contentH = height - (kCardHeaderTop + kCardHeaderH + kCardHeaderGap +
                                             kCardTagGap + kCardTagH + kCardPadY) * s;
            if (entry.isColor) {
                /* 色值卡（和轻雪剪切板同款）：左边 36 圆角色块 + 右侧 HEX / RGB 两行。 */
                card::Rgba color;
                color.r = static_cast<uint8_t>((entry.colorRgb >> 16) & 0xFF);
                color.g = static_cast<uint8_t>((entry.colorRgb >> 8) & 0xFF);
                color.b = static_cast<uint8_t>(entry.colorRgb & 0xFF);
                color.a = 255;
                const float slot = 36.0f * s;
                const D2D1_RECT_F swatch =
                    D2D1::RectF(contentLeft, contentTop, contentLeft + slot, contentTop + slot);
                ComPtr<ID2D1SolidColorBrush> swatchBrush;
                ComPtr<ID2D1SolidColorBrush> swatchEdge;
                if (SUCCEEDED(target->CreateSolidColorBrush(
                        D2D1::ColorF(color.r / 255.0f, color.g / 255.0f, color.b / 255.0f, 1.0f),
                        swatchBrush.GetAddressOf())) &&
                    SUCCEEDED(target->CreateSolidColorBrush(
                        D2D1::ColorF(0.f, 0.f, 0.f, theme_.dark ? 0.20f : 0.15f),
                        swatchEdge.GetAddressOf()))) {
                    target->FillRoundedRectangle(
                        D2D1::RoundedRect(swatch, 6.0f * s, 6.0f * s), swatchBrush.Get());
                    target->DrawRoundedRectangle(
                        D2D1::RoundedRect(swatch, 6.0f * s, 6.0f * s), swatchEdge.Get(), 1.0f * s);
                }
                const std::wstring hex = card::HexText(color);
                const std::wstring rgb = card::RgbText(color);
                const std::wstring& topText = entry.colorRgbFirst ? rgb : hex;
                const std::wstring& bottomText = entry.colorRgbFirst ? hex : rgb;
                const float textLeft = contentLeft + slot + 8.0f * s;
                const float line1H = 18.0f * s;
                const float line2H = 15.0f * s;
                const float textTop = contentTop + (slot - (line1H + line2H)) * 0.5f;
                if (textFormat_) {
                    target->DrawText(topText.c_str(), static_cast<UINT32>(topText.size()),
                                     textFormat_.Get(),
                                     D2D1::RectF(textLeft, textTop,
                                                 contentLeft + contentWidth, textTop + line1H),
                                     b.fg.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
                }
                if (smallFormat_) {
                    target->DrawText(bottomText.c_str(), static_cast<UINT32>(bottomText.size()),
                                     smallFormat_.Get(),
                                     D2D1::RectF(textLeft, textTop + line1H,
                                                 contentLeft + contentWidth,
                                                 textTop + line1H + line2H),
                                     b.muted.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
                }
            } else if (!entry.attached.empty()) {
                /* 图文双卡片：左侧按原顺序竖排附图，右侧是文字（和轻雪的图文合一卡片一致）。 */
                float imageY = contentTop;
                for (size_t ai = 0; ai < entry.attached.size(); ++ai) {
                    const Entry::AttachedImage& image = entry.attached[ai];
                    const D2D1_SIZE_F size = AttachedThumbSize(image.width, image.height);
                    const D2D1_RECT_F chip = D2D1::RectF(
                        contentLeft, imageY, contentLeft + size.width * s, imageY + size.height * s);
                    ImageBitmap* bitmap = nullptr;
                    if (!image.path.empty() && graphics_) {
                        auto it = thumbs_.find(image.path);
                        if (it == thumbs_.end()) {
                            ImageBitmap loaded;
                            graphics_->images().Load(image.path, 160.0f * s, target, loaded);
                            it = thumbs_.emplace(image.path, std::move(loaded)).first;
                        }
                        if (it->second.valid()) bitmap = &it->second;
                    }
                    target->FillRoundedRectangle(
                        D2D1::RoundedRect(chip, 6.0f * s, 6.0f * s), b.tagBg.Get());
                    if (bitmap) {
                        ComPtr<ID2D1RoundedRectangleGeometry> clip;
                        if (SUCCEEDED(graphics_->d2d()->CreateRoundedRectangleGeometry(
                                D2D1::RoundedRect(chip, 6.0f * s, 6.0f * s),
                                clip.GetAddressOf())) &&
                            clip) {
                            target->PushLayer(
                                D2D1::LayerParameters(D2D1::InfiniteRect(), clip.Get()), nullptr);
                        }
                        const UINT iw = bitmap->width;
                        const UINT ih = bitmap->height;
                        if (iw > 0 && ih > 0) {
                            /* 按原始比例完整装进缩略图槽，不裁掉内容。 */
                            const float fit = std::min(
                                (size.width * s) / static_cast<float>(iw),
                                (size.height * s) / static_cast<float>(ih));
                            const float dw = static_cast<float>(iw) * fit;
                            const float dh = static_cast<float>(ih) * fit;
                            const float dx = chip.left + (size.width * s - dw) * 0.5f;
                            const float dy = chip.top + (size.height * s - dh) * 0.5f;
                            target->DrawBitmap(bitmap->bitmap.Get(),
                                               D2D1::RectF(dx, dy, dx + dw, dy + dh), 1.0f,
                                               D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                        }
                        if (clip) target->PopLayer();
                    } else if (iconImage_) {
                        DrawGlyph(target, iconImage_.Get(),
                                  D2D1::Point2F((chip.left + chip.right) * 0.5f,
                                                (chip.top + chip.bottom) * 0.5f),
                                  18.0f * s, b.muted.Get());
                    }
                    imageY += size.height * s + 6.0f * s;
                }
                const float textLeft = contentLeft + entry.attachedColW + 6.0f * s;
                const float textW = contentLeft + contentWidth - textLeft;
                DrawTextLayoutBlock(
                    graphics_ ? graphics_->dwrite() : nullptr, target, entry.label,
                    textFormat_.Get(),
                    D2D1::RectF(textLeft, contentTop, textLeft + textW,
                                contentTop + std::max(contentH, 16.0f * s)),
                    b.fg.Get(), true);
            } else {
                DrawTextLayoutBlock(
                    graphics_ ? graphics_->dwrite() : nullptr, target, entry.label,
                    textFormat_.Get(),
                    D2D1::RectF(contentLeft, contentTop, contentLeft + contentWidth,
                                contentTop + std::max(contentH, 16.0f * s)),
                    b.fg.Get(), true);
            }
        } else if (entry.kind == SNOWAIR_ENTRY_IMAGE || entry.kind == SNOWAIR_ENTRY_MEDIA ||
                   IsSvgEntry(entry) ||
                   (entry.kind == SNOWAIR_ENTRY_FILES && entry.isVideo)) {
            const bool svgPreview = IsSvgEntry(entry);
            const bool imageBacked =
                entry.kind == SNOWAIR_ENTRY_IMAGE || entry.kind == SNOWAIR_ENTRY_MEDIA ||
                IsSvgEntry(entry);
            std::wstring thumbPath = entry.thumb;
            if (thumbPath.empty() && imageBacked) thumbPath = entry.path;
            /* 缩略图缓存被清理或指向已删除文件时，回退到原图（和轻雪剪切板一致）。 */
            if (!thumbPath.empty() && !util::FileExists(thumbPath) &&
                imageBacked && !entry.path.empty() && util::FileExists(entry.path)) {
                thumbPath = entry.path;
            }
            const D2D1_RECT_F thumbRect = D2D1::RectF(
                contentLeft, contentTop, contentLeft + kThumbW * s, contentTop + kThumbH * s);
            /* SVG 预览已经裁到墨迹边缘，缩略图里再留一圈，别顶满 96×48。 */
            const D2D1_RECT_F contentRect =
                svgPreview ? rack::Inset(thumbRect, 8.0f * s, 8.0f * s) : thumbRect;
            target->FillRoundedRectangle(D2D1::RoundedRect(thumbRect, 6.0f * s, 6.0f * s),
                                         b.accent.Get());
            ImageBitmap* bitmap = nullptr;
            if (!thumbPath.empty() && graphics_) {
                auto it = thumbs_.find(thumbPath);
                if (it == thumbs_.end()) {
                    ImageBitmap loaded;
                    graphics_->images().Load(thumbPath, 160.0f * s, target, loaded);
                    it = thumbs_.emplace(thumbPath, std::move(loaded)).first;
                }
                if (it->second.valid()) bitmap = &it->second;
            }
            if (bitmap) {
                ComPtr<ID2D1RoundedRectangleGeometry> clip;
                if (SUCCEEDED(graphics_->d2d()->CreateRoundedRectangleGeometry(
                        D2D1::RoundedRect(thumbRect, 6.0f * s, 6.0f * s),
                        clip.GetAddressOf())) &&
                    clip) {
                    target->PushLayer(
                        D2D1::LayerParameters(D2D1::InfiniteRect(), clip.Get()), nullptr);
                }
                const UINT iw = bitmap->width;
                const UINT ih = bitmap->height;
                if (svgPreview) {
                    /* 完整显示（不裁切），在 contentRect 里居中 */
                    if (iw > 0 && ih > 0) {
                        const float fit = std::min(
                            (contentRect.right - contentRect.left) / static_cast<float>(iw),
                            (contentRect.bottom - contentRect.top) / static_cast<float>(ih));
                        const float w = static_cast<float>(iw) * fit;
                        const float h = static_cast<float>(ih) * fit;
                        const float cx = (contentRect.left + contentRect.right) * 0.5f;
                        const float cy = (contentRect.top + contentRect.bottom) * 0.5f;
                        const D2D1_RECT_F dest = D2D1::RectF(
                            cx - w * 0.5f, cy - h * 0.5f, cx + w * 0.5f, cy + h * 0.5f);
                        target->DrawBitmap(bitmap->bitmap.Get(), dest, 1.0f,
                                           D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                    }
                } else {
                    float cropW = std::min(static_cast<float>(iw), ih * 2.0f);
                    float cropH = cropW * 0.5f;
                    if (cropH > ih) {
                        cropH = static_cast<float>(ih);
                        cropW = cropH * 2.0f;
                    }
                    const D2D1_RECT_F src{(iw - cropW) * 0.5f, (ih - cropH) * 0.5f,
                                          (iw + cropW) * 0.5f, (ih + cropH) * 0.5f};
                    target->DrawBitmap(bitmap->bitmap.Get(), thumbRect, 1.0f,
                                       D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, src);
                }
                if (clip) target->PopLayer();
            } else if (entry.isVideo && iconVideo_) {
                DrawGlyph(target, iconVideo_.Get(),
                          D2D1::Point2F((thumbRect.left + thumbRect.right) * 0.5f,
                                        (thumbRect.top + thumbRect.bottom) * 0.5f),
                          20.0f * s, b.muted.Get());
            } else if (iconImage_ && !entry.isVideo) {
                DrawGlyph(target, iconImage_.Get(),
                          D2D1::Point2F((thumbRect.left + thumbRect.right) * 0.5f,
                                        (thumbRect.top + thumbRect.bottom) * 0.5f),
                          18.0f * s, b.muted.Get());
            }
            if (entry.isVideo) {
                /* 视频标志：封面中央的播放圆片 + 右下角时长胶囊。 */
                const D2D1_POINT_2F center =
                    D2D1::Point2F((thumbRect.left + thumbRect.right) * 0.5f,
                                  (thumbRect.top + thumbRect.bottom) * 0.5f);
                ComPtr<ID2D1SolidColorBrush> playBg;
                ComPtr<ID2D1SolidColorBrush> playInk;
                if (SUCCEEDED(target->CreateSolidColorBrush(D2D1::ColorF(0.f, 0.f, 0.f, 0.52f),
                                                            playBg.GetAddressOf())) &&
                    SUCCEEDED(target->CreateSolidColorBrush(D2D1::ColorF(1.f, 1.f, 1.f, 1.f),
                                                            playInk.GetAddressOf()))) {
                    const float radius = 11.0f * s;
                    target->FillEllipse(D2D1::Ellipse(center, radius, radius), playBg.Get());
                    ComPtr<ID2D1PathGeometry> tri;
                    if (graphics_ && graphics_->d2d() &&
                        SUCCEEDED(graphics_->d2d()->CreatePathGeometry(tri.GetAddressOf())) &&
                        tri) {
                        ComPtr<ID2D1GeometrySink> sink;
                        if (SUCCEEDED(tri->Open(sink.GetAddressOf())) && sink) {
                            sink->BeginFigure(
                                D2D1::Point2F(center.x - 3.6f * s, center.y - 5.6f * s),
                                D2D1_FIGURE_BEGIN_FILLED);
                            sink->AddLine(D2D1::Point2F(center.x + 5.8f * s, center.y));
                            sink->AddLine(D2D1::Point2F(center.x - 3.6f * s, center.y + 5.6f * s));
                            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                            sink->Close();
                            target->FillGeometry(tri.Get(), playInk.Get());
                        }
                    }
                }
                if (entry.duration > 0 && durationFormat_) {
                    const std::wstring dur = FormatDuration(entry.duration);
                    const float durW =
                        std::max(30.0f * s, TextWidth(dur, durationFormat_.Get()) + 10.0f * s);
                    const D2D1_RECT_F pill = D2D1::RectF(
                        thumbRect.right - durW - 4.0f * s, thumbRect.bottom - 19.0f * s,
                        thumbRect.right - 4.0f * s, thumbRect.bottom - 4.0f * s);
                    ComPtr<ID2D1SolidColorBrush> pillBg;
                    if (SUCCEEDED(target->CreateSolidColorBrush(
                            D2D1::ColorF(0.f, 0.f, 0.f, 0.58f), pillBg.GetAddressOf()))) {
                        target->FillRoundedRectangle(
                            D2D1::RoundedRect(pill, 4.0f * s, 4.0f * s), pillBg.Get());
                    }
                    target->DrawText(dur.c_str(), static_cast<UINT32>(dur.size()),
                                     durationFormat_.Get(), pill, playInk.Get(),
                                     D2D1_DRAW_TEXT_OPTIONS_CLIP);
                }
            }
            const float textLeft = thumbRect.right + 10.0f * s;
            const float textW = card.right - kCardPadX * s - textLeft;
            const float lineH = 17.0f * s;
            const float subH = 14.0f * s;
            const float blockH = lineH + 3.0f * s + subH;
            const float blockTop = contentTop + (kThumbH * s - blockH) * 0.5f;
            DrawTextLayoutBlock(graphics_ ? graphics_->dwrite() : nullptr, target,
                                entry.label, textFormat_.Get(),
                                D2D1::RectF(textLeft, blockTop, textLeft + textW,
                                            blockTop + lineH),
                                b.fg.Get(), false);
            std::wstring sub;
            if (entry.kind == SNOWAIR_ENTRY_MEDIA) {
                sub = entry.videoMeta;
                if (sub.empty() && entry.width > 0 && entry.height > 0) {
                    sub = std::to_wstring(entry.width) + L"×" +
                          std::to_wstring(entry.height);
                }
                if (sub.empty()) sub = FormatDuration(entry.duration);
            } else if (entry.kind == SNOWAIR_ENTRY_FILES) {
                sub = FolderNameOf(entry.path);
            } else if (entry.width > 0 && entry.height > 0) {
                sub = std::to_wstring(entry.width) + L"×" +
                      std::to_wstring(entry.height);
            }
            if (!sub.empty() && smallFormat_) {
                target->DrawText(sub.c_str(), static_cast<UINT32>(sub.size()),
                                 smallFormat_.Get(),
                                 D2D1::RectF(textLeft, blockTop + lineH + 3.0f * s,
                                             textLeft + textW,
                                             blockTop + lineH + 3.0f * s + subH),
                                 b.muted.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
            }
        } else {
            const float lineH = 17.0f * s;
            const float subH = 14.0f * s;
            const float blockH = lineH + 3.0f * s + subH;
            const float blockTop = contentTop + (40.0f * s - blockH) * 0.5f;
            DrawTextLayoutBlock(graphics_ ? graphics_->dwrite() : nullptr, target,
                                entry.label, textFormat_.Get(),
                                D2D1::RectF(contentLeft, blockTop, contentLeft + contentWidth,
                                            blockTop + lineH),
                                b.fg.Get(), false);
            std::wstring sub;
            if (entry.kind == SNOWAIR_ENTRY_MEDIA) {
                sub = FormatDuration(entry.duration);
                if (sub.empty() && entry.width > 0 && entry.height > 0) {
                    sub = std::to_wstring(entry.width) + L"×" + std::to_wstring(entry.height);
                }
            } else {
                sub = FolderNameOf(entry.path);
            }
            if (!sub.empty() && smallFormat_) {
                target->DrawText(sub.c_str(), static_cast<UINT32>(sub.size()),
                                 smallFormat_.Get(),
                                 D2D1::RectF(contentLeft, blockTop + lineH + 3.0f * s,
                                             contentLeft + contentWidth,
                                             blockTop + lineH + 3.0f * s + subH),
                                 b.muted.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
            }
        }

        /* 标签行：类型标签、自定义标签，最后是「+」 */
        const float tagTop = card.bottom - kCardPadY * s - kCardTagH * s;
        const bool flagsAvailable = HostEntryFlagsAvailable();
        const float pinReserve = flagsAvailable ? (kCardTagH * s + 6.0f * s) : 0.0f;
        const float tagRight = card.right - kCardPadX * s - pinReserve;
        const float plusW = 16.0f * s;
        const float tagLimit = tagRight - plusW - 6.0f * s;
        float cx = card.left + kCardPadX * s;
        const float tagH = kCardTagH * s;
        const bool sameRow = row == hovered_;
        auto drawTagChip = [&](const std::wstring& text, bool hovered) {
            const float w = TextWidth(text, tagFormat_.Get()) + 8.0f * s;
            if (cx + w > tagLimit) return;
            const D2D1_RECT_F chip = D2D1::RectF(cx, tagTop, cx + w, tagTop + tagH);
            target->FillRoundedRectangle(D2D1::RoundedRect(chip, 4.0f * s, 4.0f * s),
                                         hovered ? b.tagHover.Get() : b.tagBg.Get());
            target->DrawText(text.c_str(), static_cast<UINT32>(text.size()),
                             tagFormat_.Get(), chip,
                             hovered ? b.fg.Get() : b.muted.Get(),
                             D2D1_DRAW_TEXT_OPTIONS_CLIP);
            cx += w + 6.0f * s;
        };
        const std::vector<std::wstring> typeTags = TypeTagsFor(entry);
        int tagSlot = 0;
        for (const auto& typeTag : typeTags) {
            drawTagChip(typeTag, sameRow && hoveredTag_ == tagSlot);
            ++tagSlot;
        }
        for (int i = 0; i < static_cast<int>(entry.tags.size()); ++i) {
            drawTagChip(entry.tags[static_cast<size_t>(i)],
                        sameRow && hoveredTag_ == tagSlot);
            ++tagSlot;
        }
        if (cx + plusW <= tagRight) {
            const D2D1_RECT_F chip = D2D1::RectF(cx, tagTop, cx + plusW, tagTop + tagH);
            const bool hovered = sameRow && hoveredTag_ == tagSlot;
            target->FillRoundedRectangle(D2D1::RoundedRect(chip, 4.0f * s, 4.0f * s),
                                         hovered ? b.tagHover.Get() : b.tagBg.Get());
            target->DrawText(L"+", 1, tagFormat_.Get(), chip,
                             hovered ? b.fg.Get() : b.muted.Get(),
                             D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
        if (flagsAvailable && sameRow && (hoveredTagBar_ || hoveredPin_)) {
            /* 卡片右下角：和剪切板共用数据的置顶按钮。和剪切板一样，光标进入
               底部标签栏或压在按钮上才显示；已置顶时绿底白图钉，平时只留绿边。 */
            const D2D1_RECT_F pin = PinRect(row);
            if (pin.right > pin.left) {
                const bool hovered = hoveredPin_;
                if (entry.pinned) {
                    target->FillRoundedRectangle(D2D1::RoundedRect(pin, 4.0f * s, 4.0f * s),
                                                 b.success.Get());
                } else if (hovered) {
                    target->FillRoundedRectangle(D2D1::RoundedRect(pin, 4.0f * s, 4.0f * s),
                                                 b.tagHover.Get());
                } else {
                    target->FillRoundedRectangle(D2D1::RoundedRect(pin, 4.0f * s, 4.0f * s),
                                                 b.tagBg.Get());
                }
                if (iconPinTop_) {
                    ID2D1Brush* ink = entry.pinned
                                          ? b.onDanger.Get()
                                          : (hovered ? b.fg.Get() : b.muted.Get());
                    DrawGlyph(target, iconPinTop_.Get(),
                              D2D1::Point2F((pin.left + pin.right) * 0.5f,
                                            (pin.top + pin.bottom) * 0.5f),
                              12.0f * s, ink);
                }
            }
        }
    }

    /* 细滚动条 */
    const float viewport = ListViewportHeight();
    if (rowsHeight_ > viewport + 1.0f && viewport > 10.0f) {
        const float trackTop = ListTop();
        const float trackH = viewport;
        float thumbH = std::max(24.0f * s, trackH * viewport / rowsHeight_);
        const float maxScroll = rowsHeight_ - viewport;
        const float t = maxScroll > 0.0f ? scrollY_ / maxScroll : 0.0f;
        const float thumbTop = trackTop + t * (trackH - thumbH);
        const D2D1_RECT_F thumb = D2D1::RectF(width_ - 4.0f * s, thumbTop,
                                              width_ - 2.0f * s, thumbTop + thumbH);
        target->FillRoundedRectangle(D2D1::RoundedRect(thumb, 1.0f * s, 1.0f * s),
                                     b.border.Get());
    }
}

void ClipboardBubble::PaintEmptyState(ID2D1RenderTarget* target, const Brushes& b)
{
    const wchar_t* text = entries_.empty() ? L"还没有内容" : L"这个分类下还没有内容";
    const D2D1_RECT_F rect = D2D1::RectF(kPad * scale_, ListTop(),
                                         width_ - kPad * scale_,
                                         height_ - kPad * scale_);
    target->DrawText(text, static_cast<UINT32>(wcslen(text)), chipFormat_.Get(), rect,
                     b.muted.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

void ClipboardBubble::PaintModals(ID2D1RenderTarget* target, const Brushes& b)
{
    const float s = scale_;
    /* 弹窗统一底色 + 柔和投影，让卡片从变暗的面板上明显浮起来。 */
    auto paintModalCard = [&](const D2D1_RECT_F& card) {
        const float radius = 16.0f * s;
        target->FillRoundedRectangle(D2D1::RoundedRect(card, radius, radius),
                                     b.modalCard.Get());
    };

    if (noteEditorOpen_) {
        target->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(0.0f, kArrowH * s, width_, height_), 16.0f * s,
                              16.0f * s),
            b.dim.Get());
        const NoteEditorLayout layout = BuildNoteEditorLayout();
        paintModalCard(layout.card);
        if (titleFormat_) {
            target->DrawText(L"新建便签", 4, titleFormat_.Get(), layout.title, b.fg.Get(),
                             D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
        target->FillRoundedRectangle(D2D1::RoundedRect(layout.field, 6.0f * s, 6.0f * s),
                                     b.searchBg.Get());
        target->FillRoundedRectangle(
            D2D1::RoundedRect(layout.cancel, 6.0f * s, 6.0f * s),
            hoveredModalButton_ == 1 ? b.tagHover.Get() : b.card.Get());
        target->FillRoundedRectangle(
            D2D1::RoundedRect(layout.save, 6.0f * s, 6.0f * s),
            hoveredModalButton_ == 2 ? b.primaryHover.Get() : b.primary.Get());
        if (buttonFormat_) {
            target->DrawText(L"取消", 2, buttonFormat_.Get(), layout.cancel, b.fg.Get(),
                             D2D1_DRAW_TEXT_OPTIONS_CLIP);
            target->DrawText(L"完成", 2, buttonFormat_.Get(), layout.save, b.primaryFg.Get(),
                             D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
        return;
    }

    if (deleteConfirm_ >= 0) {
        target->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(0.0f, kArrowH * s, width_, height_), 10.0f * s,
                              10.0f * s),
            b.dim.Get());
        const float w = 300.0f * s;
        const float h = 150.0f * s;
        const float left = (width_ - w) * 0.5f;
        const float top = (height_ - h) * 0.5f;
        const D2D1_RECT_F card = D2D1::RectF(left, top, left + w, top + h);
        paintModalCard(card);
        if (titleFormat_) {
            target->DrawText(L"删除分类", 4, titleFormat_.Get(),
                             D2D1::RectF(left + 16.0f * s, top + 12.0f * s,
                                         left + w - 16.0f * s, top + 34.0f * s),
                             b.fg.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
        if (modalBodyFormat_) {
            const wchar_t* message = L"该分类下还有条目，\n删除后这些条目会移出该分类。";
            target->DrawText(message, static_cast<UINT32>(wcslen(message)),
                             modalBodyFormat_.Get(),
                             D2D1::RectF(left + 16.0f * s, top + 44.0f * s,
                                         left + w - 16.0f * s, top + 86.0f * s),
                             b.secondaryFg.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
        if (buttonFormat_) {
            const D2D1_RECT_F cancel = D2D1::RectF(left + w - 148.0f * s, top + h - 44.0f * s,
                                                   left + w - 84.0f * s, top + h - 16.0f * s);
            const D2D1_RECT_F del = D2D1::RectF(left + w - 76.0f * s, top + h - 44.0f * s,
                                                left + w - 16.0f * s, top + h - 16.0f * s);
            target->FillRoundedRectangle(
                D2D1::RoundedRect(cancel, 8.0f * s, 8.0f * s),
                hoveredModalButton_ == 1 ? b.tagHover.Get() : b.card.Get());
            target->DrawRoundedRectangle(D2D1::RoundedRect(cancel, 8.0f * s, 8.0f * s),
                                         b.modalBorder.Get(), 1.0f * s);
            target->FillRoundedRectangle(D2D1::RoundedRect(del, 8.0f * s, 8.0f * s),
                                         hoveredModalButton_ == 3 ? b.dangerHover.Get()
                                                                  : b.danger.Get());
            target->DrawText(L"取消", 2, buttonFormat_.Get(), cancel, b.fg.Get(),
                             D2D1_DRAW_TEXT_OPTIONS_CLIP);
            target->DrawText(L"删除", 2, buttonFormat_.Get(), del, b.primaryFg.Get(),
                             D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
        return;
    }
    if (!tagEditorOpen_ && !categoryEditorOpen_) return;
    target->FillRoundedRectangle(
        D2D1::RoundedRect(D2D1::RectF(0.0f, kArrowH * s, width_, height_), 16.0f * s,
                          16.0f * s),
        b.dim.Get());

    if (categoryEditorOpen_) {
        const D2D1_RECT_F card = CategoryEditorCardRect();
        paintModalCard(card);
        const D2D1_RECT_F switchRect = CategoryHideTitleRect();
        if (titleFormat_) {
            target->DrawText(renamingCategory_ >= 0 ? L"修改分类" : L"新建分类", 4, titleFormat_.Get(),
                             D2D1::RectF(card.left + 18.0f * s, card.top + 16.0f * s,
                                         switchRect.left - 10.0f * s, card.top + 36.0f * s),
                             b.fg.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
        /* 标题右侧开关：和剪切板 SettingUi::styleToggle 同尺寸 / 配色（无文字、无悬停变色）。
           44×24 轨道 + 20×20 白色滑块，分类弹窗里高度 18 → 33×18 轨道 + 15×15 滑块。 */
        {
            ComPtr<ID2D1SolidColorBrush> trackBrush;
            ComPtr<ID2D1SolidColorBrush> thumbBrush;
            const D2D1_COLOR_F trackColor =
                categoryEditorHideTitle_ ? D2D1::ColorF(0x0FDC78u, 1.0f)
                    : (theme_.dark ? D2D1::ColorF(0x424242u, 1.0f)
                                   : D2D1::ColorF(0xE5E5E5u, 1.0f));
            target->CreateSolidColorBrush(trackColor, trackBrush.GetAddressOf());
            target->CreateSolidColorBrush(D2D1::ColorF(0xFFFFFFu, 1.0f),
                                          thumbBrush.GetAddressOf());
            if (trackBrush) {
                target->FillRoundedRectangle(
                    D2D1::RoundedRect(switchRect, (switchRect.bottom - switchRect.top) * 0.5f,
                                      (switchRect.bottom - switchRect.top) * 0.5f),
                    trackBrush.Get());
            }
            const float knobR = 7.5f * s;
            const float knobX = categoryEditorHideTitle_
                                    ? switchRect.right - knobR - 1.5f * s
                                    : switchRect.left + knobR + 1.5f * s;
            if (thumbBrush) {
                target->FillEllipse(
                    D2D1::Ellipse(D2D1::Point2F(
                                      knobX, (switchRect.top + switchRect.bottom) * 0.5f),
                                  knobR, knobR), thumbBrush.Get());
            }
        }

        /* 图标按钮在名字输入框左边；点它展开 / 收起下面的 emoji 选择层。 */
        const D2D1_RECT_F iconBtn = CategoryIconButtonRect();
        target->FillRoundedRectangle(
            D2D1::RoundedRect(iconBtn, 8.0f * s, 8.0f * s),
            hoveredModalButton_ == 98 ? b.tagHover.Get() : b.card.Get());
        IDWriteTextFormat* emojiFmt = emojiFormat_ ? emojiFormat_.Get() : chipFormat_.Get();
        if (!categoryEditorIcon_.empty() && emojiFmt) {
            target->DrawText(categoryEditorIcon_.c_str(),
                             static_cast<UINT32>(categoryEditorIcon_.size()), emojiFmt, iconBtn,
                             b.fg.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        } else if (iconForbid_) {
            DrawGlyph(target, iconForbid_.Get(),
                      D2D1::Point2F((iconBtn.left + iconBtn.right) * 0.5f,
                                    (iconBtn.top + iconBtn.bottom) * 0.5f),
                      18.0f * s, b.muted.Get());
        }
        const D2D1_RECT_F field = CategoryNameFieldRect();
        target->FillRoundedRectangle(D2D1::RoundedRect(field, 6.0f * s, 6.0f * s),
                                     b.searchBg.Get());
        if (categoryEmojiOpen_) {
            const D2D1_RECT_F panel = CategoryEmojiPanelRect();
            ComPtr<ID2D1SolidColorBrush> pickerBg;
            target->CreateSolidColorBrush(
                theme_.dark ? D2D1::ColorF(0x232323u, 1.0f) : D2D1::ColorF(0xF3F2F2u, 1.0f),
                pickerBg.GetAddressOf());
            ComPtr<ID2D1SolidColorBrush> emojiHover;
            target->CreateSolidColorBrush(
                theme_.dark ? D2D1::ColorF(0x2E2E2Eu, 1.0f) : D2D1::ColorF(0xEDECECu, 1.0f),
                emojiHover.GetAddressOf());
            target->FillRoundedRectangle(D2D1::RoundedRect(panel, 8.0f * s, 8.0f * s),
                                         pickerBg ? pickerBg.Get() : b.chipBg.Get());
            target->PushAxisAlignedClip(panel, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            const float scroll = categoryEmojiScroll_;
            const float cell = 38.0f * s, gap = 2.0f * s, headerH = 22.0f * s;
            const float gridW = 7.0f * cell + 6.0f * gap;
            const float x0 = panel.left + (panel.right - panel.left - gridW) * 0.5f;
            const float viewTop = panel.top + 4.0f * s;
            auto drawEmoji = [&](int flat, const std::wstring& text) {
                const D2D1_RECT_F r = CategoryIconChoiceRect(flat);
                if (r.bottom <= panel.top || r.top >= panel.bottom) return;
                if (hoveredModalButton_ == 200 + flat) {
                    target->FillRoundedRectangle(D2D1::RoundedRect(r, 6.0f * s, 6.0f * s),
                                                 emojiHover ? emojiHover.Get() : b.tagHover.Get());
                }
                if (text.empty()) {
                    if (iconForbid_) {
                        DrawGlyph(target, iconForbid_.Get(),
                                  D2D1::Point2F((r.left + r.right) * 0.5f,
                                                (r.top + r.bottom) * 0.5f),
                                  22.0f * s, b.muted.Get());
                    }
                } else if (emojiFmt) {
                    target->DrawText(text.c_str(), static_cast<UINT32>(text.size()), emojiFmt,
                                     r, b.fg.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
                }
            };
            drawEmoji(0, std::wstring());
            float contentY = cell + gap;
            int flat = 1;
            static const wchar_t* const kGroupLabels[] = {
                L"表情", L"手势", L"动物自然", L"食物", L"物品", L"符号"};
            for (int g = 0; g < ClipEmoji::kGroupCount; ++g) {
                const auto& group = ClipEmoji::kGroups[g];
                const float headerTop = viewTop + contentY - scroll;
                if (headerTop + headerH > panel.top && headerTop < panel.bottom && metaFormat_) {
                    target->DrawText(g < 6 ? kGroupLabels[g] : L"", static_cast<UINT32>(
                                         wcslen(g < 6 ? kGroupLabels[g] : L"")),
                                     metaFormat_.Get(),
                                     D2D1::RectF(x0 + 2.0f * s, headerTop,
                                                 x0 + gridW, headerTop + headerH),
                                     b.muted.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
                }
                contentY += headerH;
                for (int i = 0; i < group.count; ++i) {
                    drawEmoji(flat, std::wstring(group.items[i]));
                    ++flat;
                }
                contentY += ((group.count + 6) / 7) * (cell + gap);
            }
            const float viewH = (158.0f - 8.0f - 4.0f) * s;
            const float contentH = viewH + CategoryEmojiMaxScroll();
            if (contentH > viewH + 1.0f) {
                const float maxScroll = contentH - viewH;
                const float thumbH = std::max(24.0f * s, viewH * viewH / (contentH + 1.0f));
                const float t = maxScroll > 0.0f ? rack::Clamp(scroll / maxScroll, 0.0f, 1.0f) : 0.0f;
                const float thumbTop = panel.top + 4.0f * s + t * (viewH - thumbH);
                const D2D1_RECT_F thumb(panel.right - 5.0f * s, thumbTop,
                                        panel.right - 2.0f * s, thumbTop + thumbH);
                target->FillRoundedRectangle(
                    D2D1::RoundedRect(thumb, 1.5f * s, 1.5f * s),
                    b.muted.Get());
            }
            target->PopAxisAlignedClip();
        }
        const float buttonTop = card.bottom - 16.0f * s - 30.0f * s;
        const D2D1_RECT_F ok = D2D1::RectF(card.right - 18.0f * s - 72.0f * s, buttonTop,
                                           card.right - 18.0f * s, buttonTop + 30.0f * s);
        const D2D1_RECT_F cancel = D2D1::RectF(ok.left - 8.0f * s - 72.0f * s, buttonTop,
                                               ok.left - 8.0f * s, buttonTop + 30.0f * s);
        target->FillRoundedRectangle(
            D2D1::RoundedRect(cancel, 6.0f * s, 6.0f * s),
            hoveredModalButton_ == 1 ? b.tagHover.Get() : b.card.Get());
        target->FillRoundedRectangle(
            D2D1::RoundedRect(ok, 6.0f * s, 6.0f * s),
            hoveredModalButton_ == 2 ? b.primaryHover.Get() : b.primary.Get());
        if (buttonFormat_) {
            target->DrawText(L"取消", 2, buttonFormat_.Get(), cancel, b.fg.Get(),
                             D2D1_DRAW_TEXT_OPTIONS_CLIP);
            target->DrawText(L"确定", 2, buttonFormat_.Get(), ok, b.primaryFg.Get(),
                             D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
        return;
    }

    const TagEditorLayout layout = BuildTagEditorLayout();
    paintModalCard(layout.card);
    if (titleFormat_) {
        target->DrawText(L"分类与标签", 5, titleFormat_.Get(), layout.title, b.fg.Get(),
                         D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
    auto label = [&](const D2D1_RECT_F& r, const wchar_t* text) {
        if (r.right <= r.left || !smallFormat_) return;
        target->DrawText(text, static_cast<UINT32>(wcslen(text)), smallFormat_.Get(), r,
                         b.muted.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    };
    label(layout.labelCats, L"分类");
    label(layout.labelTags, L"标签");

    auto chipText = [&](const TagChipRect& c, ID2D1Brush* ink) {
        if (!chipFormat_) return;
        target->DrawText(c.text.c_str(), static_cast<UINT32>(c.text.size()),
                         chipFormat_.Get(), c.rect, ink, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    };
    /* 分类：选中=实心主色，未选中=描边（SnowAir 选中胶囊的写法），可明确区分。 */
    for (const auto& c : layout.catChips) {
        const bool selected =
            std::find(tagSelection_.begin(), tagSelection_.end(), c.text) != tagSelection_.end();
        const D2D1_ROUNDED_RECT rounded = D2D1::RoundedRect(c.rect, 4.0f * s, 4.0f * s);
        if (selected) {
            target->FillRoundedRectangle(rounded, b.primary.Get());
            chipText(c, b.primaryFg.Get());
        } else {
            target->FillRoundedRectangle(rounded, b.tagBg.Get());
            chipText(c, b.secondaryFg.Get());
        }
    }

    /* 内联输入框：标签 chip 与输入光标共用一条流；输入框本体由 modalEdit_ 覆盖。 */
    target->FillRoundedRectangle(D2D1::RoundedRect(layout.field, 6.0f * s, 6.0f * s),
                                 b.searchBg.Get());
    for (const auto& c : layout.tagChips) {
        const D2D1_ROUNDED_RECT rounded = D2D1::RoundedRect(c.rect, 4.0f * s, 4.0f * s);
        target->FillRoundedRectangle(rounded, b.tagBg.Get());
        chipText(c, b.fg.Get());
    }

    target->FillRoundedRectangle(
        D2D1::RoundedRect(layout.cancel, 6.0f * s, 6.0f * s),
        hoveredModalButton_ == 1 ? b.tagHover.Get() : b.card.Get());
    target->FillRoundedRectangle(
        D2D1::RoundedRect(layout.save, 6.0f * s, 6.0f * s),
        hoveredModalButton_ == 2 ? b.primaryHover.Get() : b.primary.Get());
    if (buttonFormat_) {
        target->DrawText(L"取消", 2, buttonFormat_.Get(), layout.cancel, b.fg.Get(),
                         D2D1_DRAW_TEXT_OPTIONS_CLIP);
        target->DrawText(L"确定", 2, buttonFormat_.Get(), layout.save, b.primaryFg.Get(),
                         D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
}

/* ------------------------------------------------------------------ */
/* 打开 / 关闭 */
/* ------------------------------------------------------------------ */

void ClipboardBubble::Open(int screenX, int screenY, float scale, const Theme& theme)
{
    if (!hwnd()) return;
    theme_ = theme;
    if (editBrush_) {
        DeleteObject(editBrush_);
        editBrush_ = nullptr;
    }
    scale_ = std::max(0.75f, scale);
    filter_ = 0;
    hovered_ = -1;
    hoveredAction_ = -1;
    hoveredChip_ = -1;
    hoveredTag_ = -1;
    hoveredPlus_ = false;
    hoveredModalButton_ = 0;
    query_.clear();
    searchFocused_ = false;
    caretVisible_ = true;
    chipScrollX_ = 0.0f;
    chipPress_ = -1;
    chipDragging_ = false;
    tooltipText_.clear();
    trackingLeave_ = false;
    scrollY_ = 0.0f;
    tagEditorOpen_ = false;
    categoryEditorOpen_ = false;
    noteEditorOpen_ = false;
    if (noteEdit_) ShowWindow(noteEdit_, SW_HIDE);
    tagEditorEntry_ = -1;
    tagSelection_.clear();
    settingsOpen_ = false;
    settingsDrag_ = -1;
    settingsDrop_ = -1;
    settingsHover_ = -1;
    hoveredSettingsAdd_ = false;
    deleteConfirm_ = -1;
    renamingCategory_ = -1;
    hoveredGear_ = false;
    gearPressed_ = false;
    if (edit_) {
        syncingEdit_ = true;
        SetWindowTextW(edit_, L"");
        syncingEdit_ = false;
    }
    if (modalEdit_) ShowWindow(modalEdit_, SW_HIDE);

    width_ = kBubbleW * scale_;
    EnsureFormats(scale_);
/* 分类列表 / 顺序 / 隐藏 / 改名 / 自定义分类每次打开都从轻雪的 clipCategories 重读。 */
    LoadCategories();
    /* 新宿主支持分页：打开时显式 ApplyFilter，让宿主切到「首屏 100 + 滚动补页」；
       老宿主没有导出则退回整份加载（行为同旧版）。 */
    if (!ApplyHostFilter(false)) {
        LoadEntries();
        RebuildShown();
    }

    const int w = static_cast<int>(std::lround(width_));
    MONITORINFO mi{sizeof(MONITORINFO)};
    const HMONITOR monitor = MonitorFromPoint(POINT{screenX, screenY}, MONITOR_DEFAULTTONEAREST);
    if (monitor) GetMonitorInfoW(monitor, &mi);
    x_ = screenX - w + static_cast<int>(80.0f * scale_);
    y_ = screenY + static_cast<int>(5.0f * scale_);
    if (mi.rcWork.right > mi.rcWork.left) {
        x_ = std::clamp(x_, static_cast<int>(mi.rcWork.left) + 8,
                        static_cast<int>(mi.rcWork.right) - w - 8);
        y_ = std::max(y_, static_cast<int>(mi.rcWork.top) + 8);
    }
    anchorX_ = rack::Clamp(static_cast<float>(screenX - x_), 24.0f * scale_,
                           width_ - 24.0f * scale_);
    Reload(true);
    ShowNoActivate();
    LONG_PTR ex = GetWindowLongPtrW(hwnd(), GWL_EXSTYLE);
    SetWindowLongPtrW(hwnd(), GWL_EXSTYLE, ex & ~static_cast<LONG_PTR>(WS_EX_NOACTIVATE));
    ShowWindow(hwnd(), SW_SHOW);
    ActivateForInput();
    ImmAssociateContextEx(hwnd(), nullptr, IACE_DEFAULT);
    captured_ = true;
    hookOwner_ = this;
    if (!mouseHook_) {
        mouseHook_ = SetWindowsHookExW(WH_MOUSE_LL, MouseHookProc, GetModuleHandleW(nullptr),
                                       0);
    }
    Render();
    syncingEdit_ = true;
    SetWindowTextW(edit_, L"");
    syncingEdit_ = false;
    LayoutEditors();
    ShowWindow(edit_, SW_SHOWNOACTIVATE);
    PositionIme();
}

void ClipboardBubble::ApplyTheme(const Theme& theme)
{
    theme_ = theme;
    if (editBrush_) {
        DeleteObject(editBrush_);
        editBrush_ = nullptr;
    }
    if (visible()) {
        Render();
        if (edit_) InvalidateRect(edit_, nullptr, TRUE);
        if (modalEdit_) InvalidateRect(modalEdit_, nullptr, TRUE);
    }
}

void ClipboardBubble::Close()
{
    const bool wasVisible = visible();
    if (mouseHook_) {
        UnhookWindowsHookEx(mouseHook_);
        mouseHook_ = nullptr;
    }
    if (hookOwner_ == this) hookOwner_ = nullptr;
    if (hwnd()) KillTimer(hwnd(), kCaretTimer);
    searchFocused_ = false;
    caretVisible_ = false;
    tagEditorOpen_ = false;
    categoryEditorOpen_ = false;
    noteEditorOpen_ = false;
    tagEditorEntry_ = -1;
    tagSelection_.clear();
    chipPress_ = -1;
    chipDragging_ = false;
    tooltipText_.clear();
    trackingLeave_ = false;
    ClearHover();
    if (captured_ && hwnd()) ReleaseCapture();
    captured_ = false;
    if (edit_) ShowWindow(edit_, SW_HIDE);
    if (modalEdit_) ShowWindow(modalEdit_, SW_HIDE);
    if (noteEdit_) ShowWindow(noteEdit_, SW_HIDE);
    entries_.clear();
    shown_.clear();
    rowTops_.clear();
    rowHeights_.clear();
    thumbs_.clear();
    rowsHeight_ = 0.0f;
    scrollY_ = 0.0f;
    Hide();
    if (wasVisible && onClosed_) onClosed_();
}

void ClipboardBubble::ActivateForInput()
{
    if (!hwnd()) return;
    const HWND foreground = GetForegroundWindow();
    const DWORD foregroundThread =
        foreground ? GetWindowThreadProcessId(foreground, nullptr) : 0;
    const DWORD currentThread = GetCurrentThreadId();
    const bool attach = foregroundThread && foregroundThread != currentThread;
    if (attach) AttachThreadInput(currentThread, foregroundThread, TRUE);
    BringWindowToTop(hwnd());
    SetForegroundWindow(hwnd());
    SetActiveWindow(hwnd());
    SetFocus(hwnd());
    if (attach) AttachThreadInput(currentThread, foregroundThread, FALSE);
}

void ClipboardBubble::PositionIme()
{
    if (!hwnd() || positioningIme_) return;
    HWND source = nullptr;
    POINT pt{};
    if (tagEditorOpen_ || categoryEditorOpen_) {
        if (!modalEdit_) return;
        source = modalEdit_;
        RECT rc{};
        GetWindowRect(modalEdit_, &rc);
        pt = POINT{rc.left, rc.bottom};
    } else {
        if (!edit_) return;
        source = edit_;
        RECT rc{};
        GetWindowRect(edit_, &rc);
        pt = POINT{rc.left, rc.bottom};
    }
    if (!source) return;
    positioningIme_ = true;
    HIMC imc = ImmGetContext(hwnd());
    if (!imc) {
        positioningIme_ = false;
        return;
    }
    COMPOSITIONFORM composition{};
    composition.dwStyle = CFS_POINT;
    composition.ptCurrentPos = pt;
    ImmSetCompositionWindow(imc, &composition);
    CANDIDATEFORM candidate{};
    candidate.dwIndex = 0;
    candidate.dwStyle = CFS_CANDIDATEPOS;
    candidate.ptCurrentPos = pt;
    ImmSetCandidateWindow(imc, &candidate);
    ImmReleaseContext(hwnd(), imc);
    positioningIme_ = false;
}

/* ------------------------------------------------------------------ */
/* 编辑框 */
/* ------------------------------------------------------------------ */

void ClipboardBubble::CreateSearchEdit()
{
    if (edit_ || !hwnd()) return;
    edit_ = CreateWindowExW(WS_EX_TOOLWINDOW, L"EDIT", L"",
                            WS_POPUP | ES_LEFT | ES_AUTOHSCROLL | ES_NOHIDESEL, 0, 0, 100, 32,
                            hwnd(), nullptr, util::GetDllModule(), nullptr);
    if (!edit_) return;
    SetWindowLongPtrW(edit_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    editOldProc_ = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
        edit_, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(SearchEditProc)));
    SendMessageW(edit_, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(8, 8));
}

void ClipboardBubble::DestroySearchEdit()
{
    if (edit_) {
        DestroyWindow(edit_);
        edit_ = nullptr;
    }
    if (editFont_) {
        DeleteObject(editFont_);
        editFont_ = nullptr;
    }
}

void ClipboardBubble::CreateModalEdit()
{
    if (modalEdit_ || !hwnd()) return;
    modalEdit_ = CreateWindowExW(WS_EX_TOOLWINDOW, L"EDIT", L"",
                                 WS_POPUP | ES_LEFT | ES_AUTOHSCROLL | ES_NOHIDESEL, 0, 0, 100,
                                 28, hwnd(), nullptr, util::GetDllModule(), nullptr);
    if (!modalEdit_) return;
    SetWindowLongPtrW(modalEdit_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    modalEditOldProc_ = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
        modalEdit_, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(ModalEditProc)));
    SendMessageW(modalEdit_, EM_SETCUEBANNER, TRUE,
                 reinterpret_cast<LPARAM>(L"输入后回车"));
    SendMessageW(modalEdit_, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(8, 8));
}

void ClipboardBubble::DestroyModalEdit()
{
    if (modalEdit_) {
        DestroyWindow(modalEdit_);
        modalEdit_ = nullptr;
    }
}

void ClipboardBubble::LayoutEditors()
{
    if (!hwnd()) return;
    if (editFont_) {
        DeleteObject(editFont_);
        editFont_ = nullptr;
    }
    editFont_ = CreateFontW(-static_cast<int>(std::lround(12.0f * scale_)), 0, 0, 0, FW_NORMAL,
                            FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                            CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                            DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");

    if (edit_ && !tagEditorOpen_ && !categoryEditorOpen_ && !noteEditorOpen_ &&
        deleteConfirm_ < 0 && !settingsOpen_) {
        const float s = scale_;
        const float editH = 20.0f * s;
        const float editTop = SearchTop() + (kSearchH * s - editH) * 0.5f;
        const D2D1_RECT_F pill = D2D1::RectF(
            kPad * s + 2.0f * s, editTop,
            width_ - (kPad + 2.0f * kPlusW + 2.0f * kPlusGap) * s - 2.0f * s,
            editTop + editH);
        POINT pt{static_cast<LONG>(std::lround(pill.left)),
                 static_cast<LONG>(std::lround(pill.top))};
        ClientToScreen(hwnd(), &pt);
        const int ew = static_cast<int>(std::lround(pill.right - pill.left));
        const int eh = static_cast<int>(std::lround(pill.bottom - pill.top));
        SetWindowPos(edit_, HWND_TOPMOST, pt.x, pt.y, ew, eh,
                     SWP_NOACTIVATE | SWP_SHOWWINDOW);
        SetWindowRgn(edit_, CreateRoundRectRgn(0, 0, ew + 1, eh + 1, 16, 16), TRUE);
        SendMessageW(edit_, WM_SETFONT, reinterpret_cast<WPARAM>(editFont_), TRUE);
        SendMessageW(edit_, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN,
                     MAKELPARAM(static_cast<int>(std::lround(8.0f * s)),
                                static_cast<int>(std::lround(8.0f * s))));
    }

    if (modalEdit_) {
        float left = 0.0f;
        float top = 0.0f;
        float ew = 0.0f;
        float eh = 0.0f;
        if (categoryEditorOpen_) {
            const float s = scale_;
            const D2D1_RECT_F field = CategoryNameFieldRect();
            left = field.left + 4.0f * s;
            top = field.top + 5.0f * s;
            ew = field.right - field.left - 8.0f * s;
            eh = field.bottom - field.top - 10.0f * s;
        } else if (tagEditorOpen_) {
            const TagEditorLayout layout = BuildTagEditorLayout();
            const float s = scale_;
            left = layout.edit.left + 1.0f * s;
            top = layout.edit.top;
            ew = (layout.edit.right - layout.edit.left) - 2.0f * s;
            eh = layout.edit.bottom - layout.edit.top;
        }
        if (ew > 4.0f && eh > 4.0f) {
            POINT pt{static_cast<LONG>(std::lround(left)), static_cast<LONG>(std::lround(top))};
            ClientToScreen(hwnd(), &pt);
            SetWindowPos(modalEdit_, HWND_TOPMOST, pt.x, pt.y, static_cast<int>(std::lround(ew)),
                         static_cast<int>(std::lround(eh)), SWP_NOACTIVATE | SWP_SHOWWINDOW);
            SetWindowRgn(modalEdit_,
                         CreateRoundRectRgn(0, 0, static_cast<int>(std::lround(ew)) + 1,
                                            static_cast<int>(std::lround(eh)) + 1, 16, 16),
            TRUE);
            SendMessageW(modalEdit_, WM_SETFONT, reinterpret_cast<WPARAM>(editFont_), TRUE);
            const int margin = static_cast<int>(std::lround((tagEditorOpen_ ? 2.0f : 8.0f) * scale_));
            SendMessageW(modalEdit_, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN,
                         MAKELPARAM(margin, margin));
            if (tagEditorOpen_ || categoryEditorOpen_) {
                ShowWindow(modalEdit_, SW_SHOWNOACTIVATE);
            }
        }
    }

    if (noteEdit_ && noteEditorOpen_) {
        const NoteEditorLayout layout = BuildNoteEditorLayout();
        const float s = scale_;
        const float left = layout.field.left + 4.0f * s;
        const float top = layout.field.top + 4.0f * s;
        const float ew = (layout.field.right - layout.field.left) - 8.0f * s;
        const float eh = (layout.field.bottom - layout.field.top) - 8.0f * s;
        POINT pt{static_cast<LONG>(std::lround(left)), static_cast<LONG>(std::lround(top))};
        ClientToScreen(hwnd(), &pt);
        SetWindowPos(noteEdit_, HWND_TOPMOST, pt.x, pt.y, static_cast<int>(std::lround(ew)),
                     static_cast<int>(std::lround(eh)), SWP_NOACTIVATE | SWP_SHOWWINDOW);
        SendMessageW(noteEdit_, WM_SETFONT, reinterpret_cast<WPARAM>(editFont_), TRUE);
        SendMessageW(noteEdit_, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN,
                     MAKELPARAM(static_cast<int>(std::lround(4.0f * s)),
                                static_cast<int>(std::lround(4.0f * s))));
        ShowWindow(noteEdit_, SW_SHOWNOACTIVATE);
    }
}

/* ------------------------------------------------------------------ */
/* 交互 */
/* ------------------------------------------------------------------ */

void ClipboardBubble::OpenTagEditor(int entryIndex)
{
    if (entryIndex < 0 || entryIndex >= static_cast<int>(entries_.size())) return;
    ClearHover();
    noteEditorOpen_ = false;
    if (noteEdit_) ShowWindow(noteEdit_, SW_HIDE);
    tagEditorOpen_ = true;
    categoryEditorOpen_ = false;
    tagEditorEntry_ = entryIndex;
    tagSelection_ = entries_[static_cast<size_t>(entryIndex)].tags;
    /* 分类 chip 的选中状态直接看标签：分类名就是标签名，两边共用同一份数据 */
    if (edit_) ShowWindow(edit_, SW_HIDE);
    CreateModalEdit();
    if (modalEdit_) {
        SetWindowTextW(modalEdit_, L"");
        SendMessageW(modalEdit_, EM_SETCUEBANNER, TRUE,
                     reinterpret_cast<LPARAM>(L"输入标签，空格分隔"));
        ActivateForInput();
        SetFocus(modalEdit_);
    }
    LayoutEditors();
    Render();
}

void ClipboardBubble::CloseTagEditor(bool save)
{
    if (!tagEditorOpen_) return;
    if (save) CommitTagText();
    const int entryIndex = tagEditorEntry_;
    if (save && entryIndex >= 0 && entryIndex < static_cast<int>(entries_.size())) {
        const std::wstring joined = JoinLines(tagSelection_);
        if (host_ && host_->entry_tags_set) {
            host_->entry_tags_set(host_->user,
                                  entries_[static_cast<size_t>(entryIndex)].hostIndex,
                                  joined.c_str());
        }
        entries_[static_cast<size_t>(entryIndex)].tags = tagSelection_;
    }
    tagEditorOpen_ = false;
    tagEditorEntry_ = -1;
    tagSelection_.clear();
    hoveredModalButton_ = 0;
    if (modalEdit_) {
        ShowWindow(modalEdit_, SW_HIDE);
        SetWindowTextW(modalEdit_, L"");
    }

    Reload(false);
    SetFocus(hwnd());
}

void ClipboardBubble::OpenCategoryEditor()
{
    ClearHover();
    categoryEditorIcon_.clear();
    categoryEditorHideTitle_ = false;
    categoryEmojiOpen_ = false;
    categoryEmojiScroll_ = 0.0f;
    renamingCategory_ = -1;
    hoveredModalButton_ = 0;
    noteEditorOpen_ = false;
    if (noteEdit_) ShowWindow(noteEdit_, SW_HIDE);
    categoryEditorOpen_ = true;
    tagEditorOpen_ = false;
    if (edit_) ShowWindow(edit_, SW_HIDE);
    CreateModalEdit();
    if (modalEdit_) {
        SetWindowTextW(modalEdit_, L"");
        SendMessageW(modalEdit_, EM_SETCUEBANNER, TRUE,
                     reinterpret_cast<LPARAM>(L"输入分类名称"));
        ActivateForInput();
        SetFocus(modalEdit_);
    }
    LayoutEditors();
    Render();
}

void ClipboardBubble::CloseCategoryEditor(bool save)
{
    if (!categoryEditorOpen_) return;
    if (renamingCategory_ >= 0) {
        const int index = renamingCategory_;
        renamingCategory_ = -1;
        if (save && modalEdit_ && index >= 0 && index < static_cast<int>(categories_.size())) {
            const int length = GetWindowTextLengthW(modalEdit_);
            std::wstring text(static_cast<size_t>(length) + 1, L'\0');
            if (length > 0) GetWindowTextW(modalEdit_, text.data(), length + 1);
            text.resize(static_cast<size_t>(length));
            text = Trim(text);
            Category& category = categories_[static_cast<size_t>(index)];
            bool changed = false;
            if (!text.empty() && text != category.name) {
                bool exists = false;
                for (size_t i = 0; i < categories_.size(); ++i) {
                    if (i != static_cast<size_t>(index) && categories_[i].name == text) {
                        exists = true; break;
                    }
                }
                if (!exists) {
                    /* 分类是导航、标签是卡片内容：改名只改导航名，不碰标签。 */
                    category.name = text;
                    changed = true;
                }
            }
            const bool showTitle = !categoryEditorHideTitle_;
            if (category.icon != categoryEditorIcon_ || category.showTitle != showTitle) {
                category.icon = categoryEditorIcon_;
                category.showTitle = showTitle;
                changed = true;
            }
            if (changed) {
                SaveCategories();
                RefreshVisibleCategories();
                RebuildShown();
            }
        }
        categoryEditorOpen_ = false;
        settingsOpen_ = true;
        hoveredModalButton_ = 0;
        if (modalEdit_) {
            ShowWindow(modalEdit_, SW_HIDE);
            SetWindowTextW(modalEdit_, L"");
        }
        if (edit_) ShowWindow(edit_, SW_HIDE);
        Render();
        return;
    }
    if (save && modalEdit_) {
        const int length = GetWindowTextLengthW(modalEdit_);
        std::wstring text(static_cast<size_t>(length) + 1, L'\0');
        if (length > 0) GetWindowTextW(modalEdit_, text.data(), length + 1);
        text.resize(static_cast<size_t>(length));
        text = Trim(text);
        if (!text.empty()) {
            bool exists = false;
            for (const auto& known : categories_) {
                if (known.name == text) {
                    exists = true;
                    break;
                }
            }
            if (!exists) {
                Category category;
                category.name = text;
                category.icon = categoryEditorIcon_;
                category.showTitle = !categoryEditorHideTitle_;
                categories_.push_back(std::move(category));
                SaveCategories();
                RefreshVisibleCategories();
                for (int i = 0; i < static_cast<int>(visibleCats_.size()); ++i) {
                    if (categories_[static_cast<size_t>(visibleCats_[static_cast<size_t>(i)])].name == text) {
                        ScrollToShowChip(i);
                        break;
                    }
                }
            }
        }
    }
    categoryEditorOpen_ = false;
    hoveredModalButton_ = 0;
    if (modalEdit_) {
        ShowWindow(modalEdit_, SW_HIDE);
        SetWindowTextW(modalEdit_, L"");
    }

    LayoutEditors();
    Render();
}

ClipboardBubble::NoteEditorLayout ClipboardBubble::BuildNoteEditorLayout() const
{
    const float s = scale_;
    const float w = 320.0f * s;
    const float h = 222.0f * s;
    const float pad = 18.0f * s;
    const float left = (width_ - w) * 0.5f;
    const float top = (height_ - h) * 0.5f;
    const float right = left + w;

    NoteEditorLayout layout;
    layout.card = D2D1::RectF(left, top, right, top + h);
    layout.title = D2D1::RectF(left + pad, top + 16.0f * s, right - pad, top + 36.0f * s);
    layout.field = D2D1::RectF(left + pad, top + 46.0f * s, right - pad, top + 166.0f * s);
    layout.save = D2D1::RectF(right - pad - 72.0f * s, top + 176.0f * s, right - pad,
                              top + 206.0f * s);
    layout.cancel = D2D1::RectF(layout.save.left - 8.0f * s - 72.0f * s, top + 176.0f * s,
                                layout.save.left - 8.0f * s, top + 206.0f * s);
    return layout;
}

void ClipboardBubble::CreateNoteEdit()
{
    if (noteEdit_ || !hwnd()) return;
    noteEdit_ = CreateWindowExW(WS_EX_TOOLWINDOW, L"EDIT", L"",
                                WS_POPUP | ES_LEFT | ES_MULTILINE | ES_AUTOVSCROLL |
                                    ES_NOHIDESEL | ES_WANTRETURN,
                                0, 0, 100, 80, hwnd(), nullptr, util::GetDllModule(),
                                nullptr);
    if (!noteEdit_) return;
    SetWindowLongPtrW(noteEdit_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    noteEditOldProc_ = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
        noteEdit_, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(NoteEditProc)));
    SendMessageW(noteEdit_, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(6, 6));
}

void ClipboardBubble::DestroyNoteEdit()
{
    if (noteEdit_) {
        DestroyWindow(noteEdit_);
        noteEdit_ = nullptr;
    }
}

LRESULT CALLBACK ClipboardBubble::NoteEditProc(HWND hwnd, UINT message, WPARAM wParam,
                                               LPARAM lParam)
{
    auto* self = reinterpret_cast<ClipboardBubble*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!self) return DefWindowProcW(hwnd, message, wParam, lParam);
    if (message == WM_KEYDOWN && wParam == VK_ESCAPE) {
        self->CloseNoteEditor(false);
        return 0;
    }
    return CallWindowProcW(self->noteEditOldProc_ ? self->noteEditOldProc_ : DefWindowProcW,
                           hwnd, message, wParam, lParam);
}

void ClipboardBubble::OpenNoteEditor()
{
    ClearHover();
    noteEditorOpen_ = true;
    categoryEditorOpen_ = false;
    tagEditorOpen_ = false;
    if (edit_) ShowWindow(edit_, SW_HIDE);
    if (modalEdit_) ShowWindow(modalEdit_, SW_HIDE);
    CreateNoteEdit();
    if (noteEdit_) {
        SetWindowTextW(noteEdit_, L"");
        ActivateForInput();
        SetFocus(noteEdit_);
    }
    LayoutEditors();
    Render();
    if (noteEdit_) SetFocus(noteEdit_);
}

void ClipboardBubble::CloseNoteEditor(bool save)
{
    if (!noteEditorOpen_) return;
    std::wstring text;
    if (save && noteEdit_) {
        const int length = GetWindowTextLengthW(noteEdit_);
        if (length > 0) {
            text.resize(static_cast<size_t>(length) + 1, L'\0');
            GetWindowTextW(noteEdit_, text.data(), length + 1);
            text.resize(static_cast<size_t>(length));
            text = Trim(text);
        }
    }
    noteEditorOpen_ = false;
    hoveredModalButton_ = 0;
    if (noteEdit_) {
        ShowWindow(noteEdit_, SW_HIDE);
        SetWindowTextW(noteEdit_, L"");
    }
    Render();
    if (save) {
        if (!text.empty() && onHangText_) onHangText_(text);
        Close();
    }
}

void ClipboardBubble::CommitTagText()
{
    /* 与 SnowAir 自定义标签弹窗一致：空格把当前输入变成一个 chip。 */
    if (!tagEditorOpen_ || !modalEdit_) return;
    const int length = GetWindowTextLengthW(modalEdit_);
    if (length <= 0) return;
    std::wstring text(static_cast<size_t>(length) + 1, L'\0');
    GetWindowTextW(modalEdit_, text.data(), length + 1);
    text.resize(static_cast<size_t>(length));
    text = Trim(text);
    SetWindowTextW(modalEdit_, L"");
    if (text.empty()) {
        LayoutEditors();
        return;
    }
    for (const auto& tag : tagSelection_) {
        if (_wcsicmp(tag.c_str(), text.c_str()) == 0) {
            LayoutEditors();
            return;
        }
    }
    tagSelection_.push_back(text);
    Render();
    LayoutEditors();
}

/* ------------------------------------------------------------------ */
/* 窗口消息 */
/* ------------------------------------------------------------------ */

LRESULT CALLBACK ClipboardBubble::SearchEditProc(HWND hwnd, UINT message, WPARAM wParam,
                                                 LPARAM lParam)
{
    auto* self = reinterpret_cast<ClipboardBubble*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (message == WM_KEYDOWN && wParam == VK_ESCAPE) {
        if (self) self->Close();
        return 0;
    }
    if (message == WM_SETFOCUS || message == WM_KILLFOCUS) {
        InvalidateRect(hwnd, nullptr, TRUE);
    }
    if (message == WM_PAINT) {
        const LRESULT result =
            CallWindowProcW(self ? self->editOldProc_ : DefWindowProcW, hwnd, message, wParam,
                            lParam);
        if (self && GetWindowTextLengthW(hwnd) == 0 && GetFocus() != hwnd) {
            HDC dc = GetDC(hwnd);
            if (dc) {
                RECT rc{};
                GetClientRect(hwnd, &rc);
                rc.left += static_cast<LONG>(std::lround(8.0f * self->scale_));
                rc.right -= static_cast<LONG>(std::lround(8.0f * self->scale_));
                SetBkMode(dc, TRANSPARENT);
                SetTextColor(dc, RGB(static_cast<BYTE>(self->theme_.fgTertiary.r * 255.0f),
                                     static_cast<BYTE>(self->theme_.fgTertiary.g * 255.0f),
                                     static_cast<BYTE>(self->theme_.fgTertiary.b * 255.0f)));
                HGDIOBJ old = SelectObject(dc, self->editFont_);
                DrawTextW(dc, L"请输入关键词...", -1, &rc,
                          DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
                SelectObject(dc, old);
                ReleaseDC(hwnd, dc);
            }
        }
        return result;
    }
    return CallWindowProcW(self ? self->editOldProc_ : DefWindowProcW, hwnd, message, wParam,
                           lParam);
}

LRESULT CALLBACK ClipboardBubble::ModalEditProc(HWND hwnd, UINT message, WPARAM wParam,
                                                LPARAM lParam)
{
    auto* self = reinterpret_cast<ClipboardBubble*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!self) return DefWindowProcW(hwnd, message, wParam, lParam);
    /* 分类弹窗的 Emoji 选择层：焦点在名称输入框（EDIT 子窗口）上，真实鼠标滚轮
       会发给焦点窗口，所以这里转给信封窗口统一滚选择层（和剪切板一样可翻完整列表）。 */
    if (message == WM_MOUSEWHEEL && self->categoryEditorOpen_ && self->categoryEmojiOpen_) {
        return SendMessageW(self->hwnd(), message, wParam, lParam);
    }
    if (message == WM_KEYDOWN) {
        if (wParam == VK_ESCAPE) {
            if (self->tagEditorOpen_) self->CloseTagEditor(false);
            else if (self->categoryEditorOpen_) self->CloseCategoryEditor(false);
            return 0;
        }
        if (self->tagEditorOpen_) {
            /* 空格成 chip；输入为空时退格删掉最后一个 chip —— 与 SnowAir 一致。 */
            if (wParam == VK_SPACE) {
                if (GetWindowTextLengthW(hwnd) > 0) {
                    self->CommitTagText();
                }
                return 0;
            }
            if ((wParam == VK_BACK || wParam == VK_DELETE) &&
                GetWindowTextLengthW(hwnd) == 0) {
                if (!self->tagSelection_.empty()) {
                    self->tagSelection_.pop_back();
                    self->Render();
                    self->LayoutEditors();
                }
                return 0;
            }
            if (wParam == VK_RETURN) {
                self->CommitTagText();
                self->CloseTagEditor(true);
                return 0;
            }
        } else if (wParam == VK_RETURN) {
            self->CloseCategoryEditor(true);
            return 0;
        }
    }
    return CallWindowProcW(self->modalEditOldProc_ ? self->modalEditOldProc_ : DefWindowProcW,
                           hwnd, message, wParam, lParam);
}

LRESULT ClipboardBubble::HandleMessage(UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message) {
    case WM_CTLCOLOREDIT: {
        const HWND source = reinterpret_cast<HWND>(lParam);
        if (source == edit_ || source == modalEdit_ || source == noteEdit_) {
            HDC dc = reinterpret_cast<HDC>(wParam);
            SetTextColor(dc, RGB(static_cast<BYTE>(theme_.fg.r * 255.0f),
                                 static_cast<BYTE>(theme_.fg.g * 255.0f),
                                 static_cast<BYTE>(theme_.fg.b * 255.0f)));
            const bool modalField = (source == modalEdit_ || source == noteEdit_);
            const D2D1_COLOR_F fill =
                theme_.dark ? util::Rgb(0x1A1A1A) : util::Rgb(0xF5F4F4);
            (void)modalField;
            const COLORREF bg = RGB(static_cast<BYTE>(fill.r * 255.0f),
                                    static_cast<BYTE>(fill.g * 255.0f),
                                    static_cast<BYTE>(fill.b * 255.0f));
            SetBkColor(dc, bg);
            if (!editBrush_ || editBrushColor_ != bg) {
                if (editBrush_) DeleteObject(editBrush_);
                editBrush_ = CreateSolidBrush(bg);
                editBrushColor_ = bg;
            }
            return reinterpret_cast<LRESULT>(editBrush_);
        }
        return LayeredWindow::HandleMessage(message, wParam, lParam);
    }
    case WM_COMMAND:
        if (reinterpret_cast<HWND>(lParam) == edit_ && HIWORD(wParam) == EN_CHANGE &&
            !syncingEdit_ && !settingsOpen_) {
            const int length = GetWindowTextLengthW(edit_);
            std::wstring text(static_cast<size_t>(length) + 1, L'\0');
            if (length > 0) GetWindowTextW(edit_, text.data(), length + 1);
            text.resize(static_cast<size_t>(length));
            query_ = std::move(text);
            ApplyHostFilter(true);
        }
        return 0;
    case WM_LBUTTONDBLCLK: {
        const float dblX = static_cast<float>(GET_X_LPARAM(lParam));
        const float dblY = static_cast<float>(GET_Y_LPARAM(lParam));
        if (HitGear(dblX, dblY)) {
            if (settingsOpen_) CloseSettings();
            else OpenSettings();
            return 0;
        }
        if (settingsOpen_) {
            const int row = ManagerRowAt(dblX, dblY);
            if (row >= 0) OpenRenameCategory(row);
            return 0;
        }
        return 0;
    }
    case WM_LBUTTONDOWN: {
        const float mx = static_cast<float>(GET_X_LPARAM(lParam));
        const float my = static_cast<float>(GET_Y_LPARAM(lParam));
        if (!tooltipText_.empty()) {
            tooltipText_.clear();
            Render();
        }
        if (mx < 0 || my < 0 || mx > width_ || my > height_) {
            Close();
            return 0;
        }

        if (deleteConfirm_ >= 0) {
            const float s = scale_;
            const float w = 300.0f * s;
            const float h = 150.0f * s;
            const float left = (width_ - w) * 0.5f;
            const float top = (height_ - h) * 0.5f;
            const int button = HitModalButton(mx, my);
            if (button == 3) {
                DeleteCategory(deleteConfirm_);
                deleteConfirm_ = -1;
                ClearHover();
                Render();
                return 0;
            }
            if (button == 1 || !rack::PointIn(D2D1::RectF(left, top, left + w, top + h), mx,
                                              my)) {
                deleteConfirm_ = -1;
                ClearHover();
                Render();
            }
            return 0;
        }

        if (settingsOpen_ && !categoryEditorOpen_ && !tagEditorOpen_ && !noteEditorOpen_) {
            if (HitGear(mx, my)) {
                gearPressed_ = true;
                return 0;
            }
            if (HitPlus(mx, my)) {
                OpenNoteEditor();
                return 0;
            }
            if (rack::PointIn(SettingsAddRect(), mx, my)) {
                OpenCategoryEditor();
                return 0;
            }
            const int row = ManagerRowAt(mx, my);
            if (row >= 0 && row < static_cast<int>(categories_.size())) {
                const D2D1_RECT_F rr = ManagerRowRect(row);
                const bool custom = categories_[static_cast<size_t>(row)].builtin < 0;
                if (custom) {
                    const float dx = mx - (rr.right - 4.0f * scale_);
                    const float dy = my - (rr.top + 4.0f * scale_);
                    if (dx * dx + dy * dy <= 100.0f * scale_ * scale_) {
                    if (CategoryHasItems(row)) {
                        deleteConfirm_ = row;
                        ClearHover();
                        Render();
                    } else {
                        DeleteCategory(row);
                    }
                    return 0;
                    }
                }
                const ULONGLONG now = GetTickCount64();
                if (row == lastCategoryRow_ && now - lastCategoryClick_ < 400) {
                    lastCategoryRow_ = -1;
                    OpenRenameCategory(row);
                    return 0;
                }
                lastCategoryClick_ = now;
                lastCategoryRow_ = row;
                settingsDrag_ = row;
                SetCapture(hwnd());
                settingsDrop_ = row;
                settingsDropHidden_ = categories_[static_cast<size_t>(row)].hidden;
                dragX_ = mx;
                dragY_ = my;
                return 0;
            }
            return 0;
        }

        if (HitGear(mx, my)) {
            gearPressed_ = true;
            return 0;
        }

        if (tagEditorOpen_ || categoryEditorOpen_ || noteEditorOpen_) {
            const float s = scale_;
            D2D1_RECT_F card{};
            TagEditorLayout tagLayout;
            NoteEditorLayout noteLayout;
            if (noteEditorOpen_) {
                noteLayout = BuildNoteEditorLayout();
                card = noteLayout.card;
            } else if (tagEditorOpen_) {
                tagLayout = BuildTagEditorLayout();
                card = tagLayout.card;
            } else {
                card = CategoryEditorCardRect();
            }
            if (!rack::PointIn(card, mx, my)) {
                if (noteEditorOpen_) CloseNoteEditor(false);
                else if (tagEditorOpen_) CloseTagEditor(false);
                else CloseCategoryEditor(false);
                return 0;
            }
            const int button = HitModalButton(mx, my);
            if (button == 2) {
                if (noteEditorOpen_) CloseNoteEditor(true);
                else if (tagEditorOpen_) CloseTagEditor(true);
                else CloseCategoryEditor(true);
                return 0;
            }
            if (button == 1) {
                if (noteEditorOpen_) CloseNoteEditor(false);
                else if (tagEditorOpen_) CloseTagEditor(false);
                else CloseCategoryEditor(false);
                return 0;
            }
            if (categoryEditorOpen_) {
                if (button == 98) {
                    categoryEmojiOpen_ = !categoryEmojiOpen_;
                    categoryEmojiScroll_ = 0.0f;
                    LayoutEditors();
                    Render();
                    return 0;
                }
                if (button == 99) {
                    categoryEditorHideTitle_ = !categoryEditorHideTitle_;
                    Render();
                    return 0;
                }
                if (button >= 200) {
                    const int pick = button - 200;
                    if (pick == 0) {
                        categoryEditorIcon_.clear();
                    } else {
                        int flat = 1;
                        for (int g = 0; g < ClipEmoji::kGroupCount; ++g) {
                            const auto& group = ClipEmoji::kGroups[g];
                            if (pick < flat + group.count) {
                                categoryEditorIcon_ = group.items[pick - flat];
                                break;
                            }
                            flat += group.count;
                        }
                    }
                    categoryEmojiOpen_ = false;
                    LayoutEditors();
                    Render();
                    return 0;
                }
            }
            if (tagEditorOpen_) {
                for (const auto& chip : tagLayout.catChips) {
                    if (!rack::PointIn(chip.rect, mx, my)) continue;
                    auto it = std::find(tagSelection_.begin(), tagSelection_.end(), chip.text);
                    if (it == tagSelection_.end()) tagSelection_.push_back(chip.text);
                    else tagSelection_.erase(it);
                    Render();
                    return 0;
                }
                for (const auto& chip : tagLayout.tagChips) {
                    if (!rack::PointIn(chip.rect, mx, my)) continue;
                    auto it = std::find(tagSelection_.begin(), tagSelection_.end(), chip.text);
                    if (it != tagSelection_.end()) tagSelection_.erase(it);
                    Render();
                    LayoutEditors();
                    return 0;
                }
            }
            return 0;
        }

        if (HitPlus(mx, my)) {
            OpenNoteEditor();
            return 0;
        }
        const D2D1_RECT_F pill = D2D1::RectF(
            kPad * scale_, SearchTop(), width_ - (kPad + 2.0f * kPlusW + 2.0f * kPlusGap) * scale_,
            SearchTop() + kSearchH * scale_);
        if (rack::PointIn(pill, mx, my)) {
            if (edit_) {
                ActivateForInput();
                SetFocus(edit_);
            }
            return 0;
        }

        const int chip = HitChip(mx, my);
        if (chip >= 0) {
            /* 先不急着切分类：左右拖动是滚动分类条，松手没拖动才算点击。 */
            chipPress_ = chip;
            chipDragging_ = false;
            chipDragStartX_ = mx;
            chipDragScrollStart_ = chipScrollX_;
            SetCapture(hwnd());
            return 0;
        }

        const int row = HitRow(mx, my);
        if (row >= 0) {
            const int action = HitAction(mx, my, row);
            if (action >= 0) {
                const int entryIndex = shown_[static_cast<size_t>(row)];
                const Entry& entry = entries_[static_cast<size_t>(entryIndex)];
                const std::vector<int> actions = ActionsFor(entry);
                if (action < static_cast<int>(actions.size())) {
                    switch (actions[static_cast<size_t>(action)]) {
                    case 0:
                        if (host_ && host_->entry_copy) host_->entry_copy(host_->user, entry.hostIndex);
                        Close();
                        break;
                    case 1:
                        if (host_ && host_->entry_reveal) host_->entry_reveal(host_->user, entry.hostIndex);
                        break;
                    case 2:
                        if (onHangEntry_) {
                            /* 文本条目要把轻雪的记录 id 带上去：卡片只记 id，正文从轻雪读 */
                            std::wstring entryId;
                            if (host_ && host_->entry_id) {
                                wchar_t id[128]{};
                                if (host_->entry_id(host_->user, entry.hostIndex, id,
                                                    static_cast<int>(std::size(id)))) {
                                    entryId = id;
                                }
                            }
                            const bool isNote =
                                std::find(entry.tags.begin(), entry.tags.end(), L"便签") !=
                                entry.tags.end();
                            onHangEntry_(entry.kind, entry.label, entry.path, entry.thumb,
                                         entryId, entry.createdAt, entry.paths, isNote);
                            Close();
                        } else if (entry.kind == SNOWAIR_ENTRY_TEXT && onHangText_) {
                            onHangText_(entry.label);
                            Close();
                        } else if (entry.kind == SNOWAIR_ENTRY_IMAGE && onHangImage_ &&
                                   !entry.path.empty()) {
                            onHangImage_(entry.path);
                            Close();
                        } else if (host_ && host_->entry_hang &&
                                   host_->entry_hang(host_->user, entry.hostIndex)) {
                            Close();
                        }
                        break;
                    case 4: {
                        const bool next = !entry.favorite;
                        if (host_ && HostEntrySetFlag() &&
                            HostEntrySetFlag()(host_->user, entry.hostIndex, 1, next ? 1 : 0)) {
                            for (auto& item : entries_) {
                                if (item.hostIndex == entry.hostIndex) item.favorite = next;
                            }
                            Reload(false);
                            Render();
                        }
                        break;
                    }
                    default: {
                        /* 删掉一行后不要跳回列表顶部：本来滚到中间找东西，一跳回去就得重滚。
                           记住被删那行的位置，删完按它调整滚动量，视线落在原处。 */
                        const float removedTop =
                            row < static_cast<int>(rowTops_.size())
                                ? rowTops_[static_cast<size_t>(row)]
                                : scrollY_;
                        const float removedHeight =
                            row < static_cast<int>(rowHeights_.size())
                                ? rowHeights_[static_cast<size_t>(row)] + kCardGap * scale_
                                : 0.0f;
                        const float keepScroll = scrollY_;
                        if (host_ && host_->entry_delete) {
                            host_->entry_delete(host_->user, entry.hostIndex);
                        }
                        LoadEntries();
                        Reload(false);
                        /* 删的是视口上方的行：内容整体上移，滚动量跟着减掉这一行；
                           删视口里的行则保持滚动量，下面的卡片顺次上移一格。 */
                        if (removedTop + removedHeight <= keepScroll + 0.5f) {
                            scrollY_ = rack::Clamp(keepScroll - removedHeight, 0.0f,
                                                   std::max(0.0f, rowsHeight_ - ListViewportHeight()));
                        }
                        /* 删除后轻雪的剪切板计数已经变了，但晾衣架是另一个窗口，
                           不会自己重绘；不通知的话信封角标会一直显示旧数字。 */
                        if (onEntriesChanged_) onEntriesChanged_();
                        break;
                    }
                    }
                }
                return 0;
            }
            if (row >= 0 && HitPin(mx, my, row) > 0) {
                const Entry& entry = entries_[static_cast<size_t>(shown_[static_cast<size_t>(row)])];
                const bool next = !entry.pinned;
                if (host_ && HostEntrySetFlag() &&
                    HostEntrySetFlag()(host_->user, entry.hostIndex, 2, next ? 1 : 0)) {
                    LoadEntries(true);
                    Reload(true);
                    Render();
                }
                return 0;
            }
            const int tag = HitTagChip(mx, my, row);
            if (tag >= 0) {
                OpenTagEditor(shown_[static_cast<size_t>(row)]);
                return 0;
            }
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        const float mx = static_cast<float>(GET_X_LPARAM(lParam));
        const float my = static_cast<float>(GET_Y_LPARAM(lParam));
        if (chipPress_ >= 0) {
            const bool wasDragging = chipDragging_;
            chipPress_ = -1;
            chipDragging_ = false;
            if (GetCapture() == hwnd()) ReleaseCapture();
            if (!wasDragging) {
                const int chip = HitChip(mx, my);
                if (chip >= 0) {
                    filter_ = chip;
                    scrollY_ = 0.0f;
                    ScrollToShowChip(chip);
                    ApplyHostFilter(true);
                }
            } else {
                Render();
            }
            return 0;
        }
        if (gearPressed_) {
            gearPressed_ = false;
            if (HitGear(mx, my)) {
                if (settingsOpen_) CloseSettings();
                else OpenSettings();
            }
            return 0;
        }
        if (settingsOpen_ && !categoryEditorOpen_ && HitPlus(mx, my)) {
            OpenNoteEditor();
            return 0;
        }
        if (settingsDrag_ >= 0) {
            const int drag = settingsDrag_;
            const int target = settingsDrop_;
            const bool toHidden = settingsDropHidden_;
            settingsDrag_ = -1;
            settingsDrop_ = -1;
            ReleaseCapture();
            if (drag >= 0 && drag < static_cast<int>(categories_.size())) {
                Category moved = categories_[static_cast<size_t>(drag)];
                /* 「全部」和剪切板一样不能被拖进隐藏区。 */
                if (moved.builtin == 0 && toHidden) return 0;
                moved.hidden = toHidden;
                int insert = target;
                if (insert < 0) {
                    insert = 0;
                    for (int i = static_cast<int>(categories_.size()) - 1; i >= 0; --i) {
                        if (categories_[static_cast<size_t>(i)].hidden == toHidden) {
                            insert = i + 1;
                            break;
                        }
                    }
                } else if (settingsDropAfter_) {
                    insert = target + 1;
                }
                categories_.erase(categories_.begin() + drag);
                if (insert > drag) --insert;
                if (insert < 0) insert = 0;
                if (insert > static_cast<int>(categories_.size()))
                    insert = static_cast<int>(categories_.size());
                categories_.insert(categories_.begin() + insert, std::move(moved));
                SaveCategories();
                RefreshVisibleCategories();
                RebuildShown();
                Reload(true);
            }
            return 0;
        }
        return 0;
    }
    case WM_MOUSEMOVE: {
        const float mx = static_cast<float>(GET_X_LPARAM(lParam));
        const float my = static_cast<float>(GET_Y_LPARAM(lParam));
        {
            D2D1_RECT_F anchor{};
            const std::wstring tip = TooltipAt(mx, my, &anchor);
            if (tip != tooltipText_) {
                tooltipText_ = tip;
                tooltipAnchor_ = anchor;
                tooltipX_ = mx;
                tooltipY_ = my;
                Render();
            }
        }
        if (!trackingLeave_) {
            TRACKMOUSEEVENT tme{};
            tme.cbSize = sizeof(tme);
            tme.dwFlags = TME_LEAVE;
            tme.hwndTrack = hwnd();
            if (TrackMouseEvent(&tme)) trackingLeave_ = true;
        }
        if (deleteConfirm_ >= 0 || tagEditorOpen_ || categoryEditorOpen_ ||
            noteEditorOpen_) {
            /* 弹窗打开时鼠标只在弹窗上活动：下面的列表不再跟着悬停，
               否则会隔着遮罩亮起来，看起来像是点穿到了下层。 */
            const int button = HitModalButton(mx, my);
            if (button != hoveredModalButton_) {
                hoveredModalButton_ = button;
                Render();
            }
            return 0;
        }
        if (settingsOpen_) {
            if (settingsDrag_ >= 0) {
                dragX_ = mx;
                dragY_ = my;
                bool dropAfter = false;
                settingsDrop_ = ManagerDropAt(mx, my, &dropAfter);
                settingsDropAfter_ = dropAfter;
                settingsDropHidden_ = my >= ManagerCardRect(true).top - 6.0f * scale_;
                Render();
                return 0;
            }
            const int hover = ManagerRowAt(mx, my);
            const bool plus = HitPlus(mx, my) != 0;
            const bool gear = HitGear(mx, my) != 0;
            const bool add = rack::PointIn(SettingsAddRect(), mx, my);
            if (hover != settingsHover_ || plus != hoveredPlus_ || gear != hoveredGear_ ||
                add != hoveredSettingsAdd_) {
                settingsHover_ = hover;
                hoveredPlus_ = plus;
                hoveredGear_ = gear;
                hoveredSettingsAdd_ = add;
                Render();
            }
            return 0;
        }
        if (chipPress_ >= 0) {
            const float dx = mx - chipDragStartX_;
            if (!chipDragging_ && std::abs(dx) > 6.0f * scale_) {
                chipDragging_ = true;
            }
            if (chipDragging_) {
                const float available = width_ - 2.0f * kPad * scale_;
                const float maxScroll = std::max(0.0f, chipContentWidth_ - available);
                chipScrollX_ =
                    rack::Clamp(chipDragScrollStart_ - dx, 0.0f, maxScroll);
                LayoutChips();
                Render();
            }
            return 0;
        }
        const bool gear = HitGear(mx, my) != 0;
        const int row = HitRow(mx, my);
        const int action = HitAction(mx, my, row);
        const int chip = HitChip(mx, my);
        const int tag = HitTagChip(mx, my, row);
        const bool plus = HitPlus(mx, my) != 0;
        const bool pin = row >= 0 && HitPin(mx, my, row) > 0;
        const bool tagBar =
            row >= 0 && row < static_cast<int>(rowTops_.size()) &&
            my >= RowTop(row) + rowHeights_[static_cast<size_t>(row)] -
                       (kCardPadY + kCardTagH) * scale_ &&
            my <= RowTop(row) + rowHeights_[static_cast<size_t>(row)] - kCardPadY * scale_;
        if (row != hovered_ || action != hoveredAction_ || chip != hoveredChip_ ||
            tag != hoveredTag_ || plus != hoveredPlus_ || pin != hoveredPin_ ||
            tagBar != hoveredTagBar_ || gear != hoveredGear_) {
            hovered_ = row;
            hoveredAction_ = action;
            hoveredChip_ = chip;
            hoveredTag_ = (row >= 0) ? tag : -1;
            hoveredPlus_ = plus;
            hoveredPin_ = pin;
            hoveredTagBar_ = tagBar;
            hoveredGear_ = gear;
            Render();
        }
        return 0;
    }
    case WM_MOUSEWHEEL: {
        if (tagEditorOpen_ || categoryEditorOpen_) {
            if (categoryEditorOpen_ && categoryEmojiOpen_) {
                const int wheel = GET_WHEEL_DELTA_WPARAM(wParam) / WHEEL_DELTA;
                categoryEmojiScroll_ = rack::Clamp(
                    categoryEmojiScroll_ - wheel * 40.0f * scale_, 0.0f,
                    CategoryEmojiMaxScroll());
                if (hoveredModalButton_ >= 200) hoveredModalButton_ = 0;
                Render();
            }
            return 0;
        }
        POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        ScreenToClient(hwnd(), &pt);
        const int delta = GET_WHEEL_DELTA_WPARAM(wParam) / WHEEL_DELTA;
        const float step = 56.0f * scale_;
        if (pt.y >= ChipsTop() - 4.0f * scale_ &&
            pt.y <= ChipsTop() + (kChipH + 4.0f) * scale_) {
            chipScrollX_ -= delta * step;
            const float available = width_ - 2.0f * kPad * scale_;
            const float maxScroll = std::max(0.0f, chipContentWidth_ - available);
            chipScrollX_ = rack::Clamp(chipScrollX_, 0.0f, maxScroll);
            LayoutChips();
        } else {
            scrollY_ -= delta * step;
            const float maxScroll = std::max(0.0f, rowsHeight_ - ListViewportHeight());
            scrollY_ = rack::Clamp(scrollY_, 0.0f, maxScroll);
            /* 快到底：向宿主再要一页（新版宿主才有分页；老宿主直接返回 false） */
            if (scrollY_ + ListViewportHeight() + 600.0f * scale_ >= rowsHeight_)
                LoadMoreFromHost();
        }
        Render();
        return 0;
    }
    case WM_MOUSELEAVE:
        trackingLeave_ = false;
        if (!tooltipText_.empty()) {
            tooltipText_.clear();
            Render();
        }
        return 0;
    case WM_MOUSEACTIVATE:
        return MA_ACTIVATE;
    case WM_SETCURSOR: {
        POINT pt{};
        GetCursorPos(&pt);
        ScreenToClient(hwnd(), &pt);
        bool hand = false;
        if (tagEditorOpen_) {
            const TagEditorLayout layout = BuildTagEditorLayout();
            hand = rack::PointIn(layout.cancel, static_cast<float>(pt.x), static_cast<float>(pt.y)) ||
                   rack::PointIn(layout.save, static_cast<float>(pt.x), static_cast<float>(pt.y));
            for (const auto& chip : layout.catChips) {
                if (rack::PointIn(chip.rect, static_cast<float>(pt.x), static_cast<float>(pt.y))) {
                    hand = true;
                    break;
                }
            }
            for (const auto& chip : layout.tagChips) {
                if (rack::PointIn(chip.rect, static_cast<float>(pt.x), static_cast<float>(pt.y))) {
                    hand = true;
                    break;
                }
            }
        } else if (deleteConfirm_ >= 0 || categoryEditorOpen_ || noteEditorOpen_) {
            hand = HitModalButton(static_cast<float>(pt.x), static_cast<float>(pt.y)) != 0;
        } else if (!settingsOpen_) {
            /* 只有真正能点的东西才出手型光标：卡片本体点了没反应，
               整卡变手型会让人以为卡片是可点按钮。 */
            const float mx = static_cast<float>(pt.x);
            const float my = static_cast<float>(pt.y);
            const int row = HitRow(mx, my);
            hand = HitPlus(mx, my) != 0 || HitGear(mx, my) || HitChip(mx, my) >= 0 ||
                   (row >= 0 && (HitAction(mx, my, row) >= 0 || HitTagChip(mx, my, row) >= 0 ||
                                 HitPin(mx, my, row) > 0));
        } else {
            hand = HitPlus(static_cast<float>(pt.x), static_cast<float>(pt.y)) != 0 ||
                   HitGear(static_cast<float>(pt.x), static_cast<float>(pt.y)) ||
                   rack::PointIn(SettingsAddRect(), static_cast<float>(pt.x),
                                 static_cast<float>(pt.y));
        }
        if (chipDragging_) {
            SetCursor(LoadCursorW(nullptr, IDC_SIZEWE));
        } else {
            SetCursor(LoadCursorW(nullptr, hand ? IDC_HAND : IDC_ARROW));
        }
        return TRUE;
    }
    case WM_SETFOCUS:
        return 0;
    case WM_IME_STARTCOMPOSITION:
    case WM_IME_COMPOSITION:
        PositionIme();
        return LayeredWindow::HandleMessage(message, wParam, lParam);
    case WM_TIMER:
        if (wParam == kCaretTimer) {
            if (searchFocused_) {
                caretVisible_ = !caretVisible_;
                Render();
            }
            return 0;
        }
        return LayeredWindow::HandleMessage(message, wParam, lParam);
    case WM_KILLFOCUS:
        searchFocused_ = false;
        caretVisible_ = false;
        KillTimer(hwnd(), kCaretTimer);
        Render();
        return 0;
    case WM_KEYDOWN:
        if (wParam == VK_ESCAPE) {
            if (noteEditorOpen_) CloseNoteEditor(false);
            else if (tagEditorOpen_) CloseTagEditor(false);
            else if (categoryEditorOpen_) CloseCategoryEditor(false);
            else if (settingsOpen_) CloseSettings();
            else Close();
        }
        return 0;
    case WM_APP + 1:
        Close();
        return 0;
    case WM_CAPTURECHANGED:
        captured_ = false;
        if (chipPress_ >= 0) {
            chipPress_ = -1;
            chipDragging_ = false;
            Render();
        }
        if (settingsDrag_ >= 0) {
            settingsDrag_ = -1;
            settingsDrop_ = -1;
            Render();
        }
        return 0;
    default:
        return LayeredWindow::HandleMessage(message, wParam, lParam);
    }
}

/* ------------------------------------------------------------------ */
/* 字体 */
/* ------------------------------------------------------------------ */

void ClipboardBubble::EnsureFormats(float scale)
{
    if (!graphics_ || !graphics_->dwrite()) return;
    if (titleFormat_ && std::abs(formatScale_ - scale) < 0.001f) return;
    textWidthCache_.clear();
    auto make = [&](float size) {
        ComPtr<IDWriteTextFormat> fmt;
        graphics_->dwrite()->CreateTextFormat(L"Microsoft YaHei UI", nullptr,
                                              DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                              DWRITE_FONT_STRETCH_NORMAL, size * scale, L"zh-CN",
                                              fmt.GetAddressOf());
        if (fmt) {
            fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
            fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
        return fmt;
    };
    titleFormat_ = make(14.0f);
    textFormat_ = make(12.5f);
    smallFormat_ = make(10.0f);
    durationFormat_ = make(10.0f);
    modalBodyFormat_ = make(12.5f);
    chipFormat_ = make(12.0f);
    metaFormat_ = make(11.0f);
    tagFormat_ = make(11.0f);
    buttonFormat_ = make(12.0f);
    hintFormat_ = make(12.0f);
    if (graphics_ && graphics_->dwrite()) {
        graphics_->dwrite()->CreateTextFormat(
            L"Segoe UI Emoji", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 22.0f * scale, L"zh-CN", emojiFormat_.GetAddressOf());
        if (emojiFormat_) {
            emojiFormat_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            emojiFormat_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            emojiFormat_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
    }
    if (hintFormat_) hintFormat_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    bigHintFormat_ = make(13.5f);
    if (bigHintFormat_) {
        bigHintFormat_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        bigHintFormat_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }
    if (chipFormat_) {
        chipFormat_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        chipFormat_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }
    if (metaFormat_) metaFormat_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    if (tagFormat_) {
        tagFormat_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        tagFormat_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }
    if (smallFormat_) smallFormat_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    if (durationFormat_) {
        /* 时长是写在缩略图角落的小胶囊里：水平、垂直都居中，不能沿用左对齐。 */
        durationFormat_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        durationFormat_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }
    if (modalBodyFormat_) {
        /* 删除分类等确认弹窗的提示正文：正常字号，不够宽时自然折行。 */
        modalBodyFormat_->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        modalBodyFormat_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        modalBodyFormat_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }
    if (buttonFormat_) {
        buttonFormat_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        buttonFormat_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }
    titleLineHeight_ = 17.0f * scale;
    formatScale_ = scale;
}
