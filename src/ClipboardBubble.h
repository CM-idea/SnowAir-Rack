#pragma once

#include "Common.h"
#include "Graphics.h"
#include "Image.h"
#include "LayeredWindow.h"
#include "Theme.h"

#include <functional>
#include <map>
#include <unordered_map>
#include <vector>

/* 信封面板：把轻雪自己的历史（截图 / 录屏 / 文件）和剪贴板历史并成一张
   卡片列表，按分类或自定义标签过滤。数据与标签都在轻雪，插件只负责绘制。 */
class ClipboardBubble : public LayeredWindow {
public:
    ClipboardBubble();
    ~ClipboardBubble() override;
    bool isOpen() const { return visible(); }

    bool Init(Graphics* graphics, const SnowAirHost* host);
    void Open(int screenX, int screenY, float scale, const Theme& theme);
    void Close();
    /* 外点关闭前询问：这个屏幕点是否属于「触发开关的按钮」。
       是的话不关闭，让按钮自己的开关逻辑单链路处理，避免同一次点击
       同时走「外点关闭」和「按钮开关」两条链路造成竞态。 */
    void SetOutsideClickIgnorer(std::function<bool(POINT)> fn) {
        ignoreOutside_ = std::move(fn);
    }
    void ApplyTheme(const Theme& theme);
    bool showing() const { return visible() && !entries_.empty(); }
    /* 屏幕点是否落在面板窗口上：晾衣架只在这块区域里把鼠标让给面板。 */
    bool ContainsPoint(POINT screen) const;
    void SetOnClosed(std::function<void()> callback) { onClosed_ = std::move(callback); }
    /* 条目被删掉后通知晾衣架：信封/篮子的数字角标要马上跟着变。 */
    void SetOnEntriesChanged(std::function<void()> callback) {
        onEntriesChanged_ = std::move(callback);
    }
    void SetOnHangText(std::function<void(const std::wstring&)> callback) { onHangText_ = std::move(callback); }
    void SetOnHangImage(std::function<void(const std::wstring&)> callback) { onHangImage_ = std::move(callback); }
    void SetOnHangEntry(std::function<void(int, const std::wstring&, const std::wstring&,
                                           const std::wstring&, const std::wstring&, long long,
                                           const std::vector<std::wstring>&, bool)> callback) {
        onHangEntry_ = std::move(callback);
    }

protected:
    void Paint(ID2D1RenderTarget* target) override;
    LRESULT HandleMessage(UINT message, WPARAM wParam, LPARAM lParam) override;

private:
    struct Entry {
        std::wstring label;
        /* 文本条目：id + 完整正文，只用于搜索（卡片上仍只显示 label）。 */
        std::wstring id;
        std::wstring text;
        std::wstring path;
        std::vector<std::wstring> paths; /* 多文件条目的全部路径 */
        std::wstring thumb;
        std::wstring time;
        std::vector<std::wstring> tags;
        int hostIndex = -1; /* 在宿主条目列表里的下标（去重后仍要照它调用宿主接口） */
        int kind = 0;     /* SNOWAIR_ENTRY_* */
        int source = 0;   /* SNOWAIR_SOURCE_* */
        int width = 0;
        int height = 0;
        int duration = 0;
        bool animated = false; /* 动图（GIF / 动画 WebP / APNG） */
        /* 剪贴板同一次复制里同时带文字和图片（轻雪的「图文合一」记录）：
           宿主把图片存成 <id>.png / <id>.pN.png；这里只记录附图，正文仍是 label。
           卡片按「左图右文」画成一张双卡片。 */
        struct AttachedImage {
            std::wstring path;
            int width = 0;
            int height = 0;
        };
        std::vector<AttachedImage> attached;
        /* 纯色值 / 链接文字：卡片按轻雪剪切板的样式单独画（色块 + HEX/RGB）。 */
        bool isColor = false;
        uint32_t colorRgb = 0;
        bool colorRgbFirst = false;
        bool isLink = false;
        /* 轻雪剪切板的收藏 / 置顶状态（SnowAirEntryFlags 可选导出）。 */
        bool favorite = false;
        bool pinned = false;
        /* 录屏 / 视频文件：卡片给封面（或视频占位图）+ 播放标志 + 时长/分辨率。 */
        bool isVideo = false;
        std::wstring videoMeta;
        /* 当前 scale 下附图列的像素宽 / 高（MeasureCards 时算，绘制与精测共用）。 */
        float attachedColW = 0.0f;
        float attachedColH = 0.0f;
        long long createdAt = 0;
        float cardHeight = 0.0f;
        /* 文本卡高度：先估算，滚动到可见再精测；cardMeasured = true 表示已精测 */
        bool cardMeasured = false;
    };

    struct Brushes {
        ComPtr<ID2D1SolidColorBrush> fg;
        ComPtr<ID2D1SolidColorBrush> muted;
        ComPtr<ID2D1SolidColorBrush> secondaryFg;
        ComPtr<ID2D1SolidColorBrush> border;
        ComPtr<ID2D1SolidColorBrush> accent;
        ComPtr<ID2D1SolidColorBrush> primary;
        ComPtr<ID2D1SolidColorBrush> primaryFg;
        ComPtr<ID2D1SolidColorBrush> secondary;
        ComPtr<ID2D1SolidColorBrush> card;
        ComPtr<ID2D1SolidColorBrush> cardBg;
        ComPtr<ID2D1SolidColorBrush> panel;
        ComPtr<ID2D1SolidColorBrush> canvas;
        ComPtr<ID2D1SolidColorBrush> dim;
        ComPtr<ID2D1SolidColorBrush> contentBorder;
        ComPtr<ID2D1SolidColorBrush> chipBg;
        ComPtr<ID2D1SolidColorBrush> searchBg;
        ComPtr<ID2D1SolidColorBrush> iconBg;
        ComPtr<ID2D1SolidColorBrush> iconHover;
        ComPtr<ID2D1SolidColorBrush> iconSelected;
        ComPtr<ID2D1SolidColorBrush> hoverBg;
        ComPtr<ID2D1SolidColorBrush> tagBg;
        ComPtr<ID2D1SolidColorBrush> tagHover;
        ComPtr<ID2D1SolidColorBrush> plusBg;
        ComPtr<ID2D1SolidColorBrush> plusHover;
        ComPtr<ID2D1SolidColorBrush> selectedBg;
        ComPtr<ID2D1SolidColorBrush> success;
        ComPtr<ID2D1SolidColorBrush> danger;
        ComPtr<ID2D1SolidColorBrush> dangerHover;
        ComPtr<ID2D1SolidColorBrush> primaryHover;
        ComPtr<ID2D1SolidColorBrush> modalCard;
        ComPtr<ID2D1SolidColorBrush> modalBorder;
        ComPtr<ID2D1SolidColorBrush> modalShadow;
        ComPtr<ID2D1SolidColorBrush> insertion;
        ComPtr<ID2D1SolidColorBrush> disabledBg;
        ComPtr<ID2D1SolidColorBrush> onDanger;
    };

    /* ---- 数据 ---- */
    void LoadEntries(bool refreshHost = true);
    /* 轻雪宿主（新版）支持分页：分类/搜索下推到宿主 SQL；滚到底再取下一页。
       老宿主没有这些导出时自动退回原来的「整份加载 + 本地过滤」。 */
    bool ApplyHostFilter(bool resetScroll);
    bool LoadMoreFromHost();
    int HostFilterKind() const;
    std::wstring HostFilterTag() const;
    int hostEntryCount_ = 0;
    bool hostPagingTried_ = false;
    bool hostHasMore_ = true;
    /* 去重用的内容键：文本按正文，图片按文件内容指纹，其它按路径。 */
    std::wstring EntryContentKey(const Entry& entry);
    std::unordered_map<std::wstring, uint64_t> contentHashes_;
    void LoadCategories();
    void SaveCategories();
    void RebuildShown();
    void MeasureCards();
    /* 估算文本卡行数（不建 DWrite layout），和 MeasureVisibleCard 配对：
       打开面板只估算，滚动到可见再精测。 */
    int EstimateLines(const std::wstring& text, float width) const;
    float MeasureVisibleCard(int row);
    /* 搜索才需要完整正文：打开面板时不逐条取（几万条时那是几十 MB 的 IPC）。 */
    void EnsureSearchTexts();
    bool textsLoaded_ = false;
    void Reload(bool resetScroll);
    void ResizeAndMove();

    /* ---- 布局（已按缩放算好） ---- */
    float SearchTop() const;
    float ChipsTop() const;
    float ListTop() const;
    float ListViewportHeight() const;
    float CardWidth() const;
    float TextContentWidth() const;
    void LayoutChips();
    float TextWidth(const std::wstring& text, IDWriteTextFormat* format) const;
    float RowTop(int row) const;

    /* ---- 命中测试 ---- */
    int HitRow(float x, float y) const;
    int HitChip(float x, float y) const;
    int HitPlus(float x, float y) const;
    int HitAction(float x, float y, int row) const;
    int HitTagChip(float x, float y, int row) const;
    int HitPin(float x, float y, int row) const;
    D2D1_RECT_F PinRect(int row) const;
    /* 1 = 取消, 2 = 确定, 3 = 删除, 4 = 添加标签; 0 = 未命中任何弹窗按钮. */
    int HitModalButton(float x, float y) const;
    /* 与轻雪剪切板一致：一条内容可以有两枚类型标签（例：图文卡 = 图片 + 文字）。 */
    std::vector<std::wstring> TypeTagsFor(const Entry& entry) const;
    bool IsSvgEntry(const Entry& entry) const;

    /* ---- 绘制 ---- */
    void PaintHeader(ID2D1RenderTarget* target, const Brushes& b);
    void PaintCards(ID2D1RenderTarget* target, const Brushes& b);
    void PaintModals(ID2D1RenderTarget* target, const Brushes& b);
    void PaintEmptyState(ID2D1RenderTarget* target, const Brushes& b);

    /* ---- 交互 ---- */
    /* 分类与标签弹窗：完全套用 SnowAir「自定义标签」弹窗的布局与交互。
       标签以 chip 形式内联在输入框里，空格成词、退格删 chip。 */
    struct TagChipRect {
        D2D1_RECT_F rect{};
        int index = -1;       /* catChips：categories_ 下标 */
        std::wstring text;
    };
    struct TagEditorLayout {
        D2D1_RECT_F card{};
        D2D1_RECT_F title{};
        D2D1_RECT_F labelCats{};
        D2D1_RECT_F labelTags{};
        D2D1_RECT_F field{};
        D2D1_RECT_F edit{};   /* 输入框在 field 里的内联位置 */
        D2D1_RECT_F cancel{};
        D2D1_RECT_F save{};
        std::vector<TagChipRect> catChips;
        std::vector<TagChipRect> tagChips;
    };
    TagEditorLayout BuildTagEditorLayout() const;
    void CommitTagText();
    void OpenTagEditor(int entryIndex);
    void CloseTagEditor(bool save);
    void OpenCategoryEditor();
    void CloseCategoryEditor(bool save);
    /* 新建便签：搜索栏的 + 打开，输入文字后点完成直接上绳。 */
    struct NoteEditorLayout {
        D2D1_RECT_F card{};
        D2D1_RECT_F title{};
        D2D1_RECT_F field{};
        D2D1_RECT_F cancel{};
        D2D1_RECT_F save{};
    };
    NoteEditorLayout BuildNoteEditorLayout() const;
    void OpenNoteEditor();
    void CloseNoteEditor(bool save);
    void LayoutEditors();
    /* 弹窗/分类设置打开时把搜索框的 EDIT 窗口藏起来，否则它会浮在遮罩上面。 */
    void UpdateSearchEditVisibility();
    void ClearHover();
    /* 悬停提示：根据鼠标位置返回当前控件的提示文字，空串表示不显示。 */
    std::wstring TooltipAt(float x, float y, D2D1_RECT_F* anchor) const;
    void ScrollToShowChip(int chip);
    void EnsureRowVisible(int row);
    std::vector<int> ActionsFor(const Entry& entry) const;

    /* ---- 搜索框 ---- */
    HWND edit_ = nullptr;
    HFONT editFont_ = nullptr;
    HBRUSH editBrush_ = nullptr;
    COLORREF editBrushColor_ = 0xFFFFFFFF;
    WNDPROC editOldProc_ = nullptr;
    bool syncingEdit_ = false;
    void CreateSearchEdit();
    void DestroySearchEdit();
    static LRESULT CALLBACK SearchEditProc(HWND hwnd, UINT message, WPARAM wParam,
                                           LPARAM lParam);

    /* ---- 弹窗输入框 ---- */
    HWND modalEdit_ = nullptr;
    WNDPROC modalEditOldProc_ = nullptr;
    void CreateModalEdit();
    void DestroyModalEdit();
    static LRESULT CALLBACK ModalEditProc(HWND hwnd, UINT message, WPARAM wParam,
                                          LPARAM lParam);

    /* ---- 便签编辑框（多行） ---- */
    HWND noteEdit_ = nullptr;
    WNDPROC noteEditOldProc_ = nullptr;
    bool noteEditorOpen_ = false;
    void CreateNoteEdit();
    void DestroyNoteEdit();
    static LRESULT CALLBACK NoteEditProc(HWND hwnd, UINT message, WPARAM wParam,
                                         LPARAM lParam);

    /* ---- 状态 ---- */
    std::function<void()> onClosed_;
    std::function<bool(POINT)> ignoreOutside_;
    std::function<void()> onEntriesChanged_;
    std::function<void(const std::wstring&)> onHangText_;
    std::function<void(const std::wstring&)> onHangImage_;
    std::function<void(int, const std::wstring&, const std::wstring&, const std::wstring&,
                       const std::wstring&, long long, const std::vector<std::wstring>&, bool)>
        onHangEntry_;
    const SnowAirHost* host_ = nullptr;
    Theme theme_;
    float scale_ = 1.0f;
    float width_ = 0.0f;
    float height_ = 0.0f;
    int x_ = 0;
    int y_ = 0;
    float anchorX_ = 0.0f;

    std::vector<Entry> entries_;
    std::vector<int> shown_;
    std::vector<float> rowTops_;
    std::vector<float> rowHeights_;
    float scrollY_ = 0.0f;
    float rowsHeight_ = 0.0f;

    int filter_ = 0; /* 0..5 fixed, 6.. custom tag */
    std::vector<D2D1_RECT_F> chipRects_;
    float chipScrollX_ = 0.0f;
    float chipContentWidth_ = 0.0f;
    /* 分类条左右拖拽：按下先记录，移动超过阈值才算拖拽，松手未拖拽才切换分类。 */
    int chipPress_ = -1;
    bool chipDragging_ = false;
    float chipDragStartX_ = 0.0f;
    float chipDragScrollStart_ = 0.0f;

    std::wstring query_;
    bool searchFocused_ = false;
    bool caretVisible_ = true;
    float caretClientX_ = 0.0f;
    float caretClientY_ = 0.0f;
    void PositionIme();
    void ActivateForInput();
    bool positioningIme_ = false;

    int hovered_ = -1;
    int hoveredAction_ = -1;
    int hoveredChip_ = -1;
    int hoveredTag_ = -1;
    bool hoveredPlus_ = false;
    bool hoveredPin_ = false;
    bool hoveredTagBar_ = false;
    bool hoveredGear_ = false;
    int hoveredModalButton_ = 0;
    std::wstring tooltipText_;
    float tooltipX_ = 0.0f;
    float tooltipY_ = 0.0f;
    D2D1_RECT_F tooltipAnchor_{};
    bool trackingLeave_ = false;
    bool searchEditVisible_ = false;
    bool gearPressed_ = false;
    bool captured_ = false;

    /* 标签编辑 */
    bool tagEditorOpen_ = false;
    int tagEditorEntry_ = -1;
    std::vector<std::wstring> tagSelection_;

    /* 分类设置 */
    struct Category {
        std::wstring name;
        /* 轻雪 ClipboardCategory 的内置编号：0 全部 / 1 截图 / 2 文字 / 3 图片 /
           4 文件 / 5 录屏 / 6 其他 / 7 贴图 / 8 收藏 / 9 色值 / 10 链接；-1 = 自定义。 */
        int builtin = -1;
        bool hidden = false;
        /* 轻雪 clipCategories.looks 里的分类外观：emoji 图标 / 是否显示文字。 */
        std::wstring icon;
        bool showTitle = true;
        std::wstring ChipLabel() const
        {
            if (icon.empty()) return name;
            return showTitle ? icon + L" " + name : icon;
        }
    };
    std::vector<Category> categories_;
    std::vector<int> visibleCats_;
    void RefreshVisibleCategories();
    bool CategoryMatches(const Entry& entry, const Category& category) const;

    bool settingsOpen_ = false;
    int settingsDrag_ = -1;
    int settingsDrop_ = -1;
    bool settingsDropHidden_ = false;
    bool settingsDropAfter_ = false;
    int renamingCategory_ = -1;
    int settingsHover_ = -1;
    bool hoveredSettingsAdd_ = false;
    D2D1_RECT_F SettingsAddRect() const;
    ULONGLONG lastCategoryClick_ = 0;
    int lastCategoryRow_ = -1;
    float dragX_ = 0.0f;
    float dragY_ = 0.0f;
    void OpenSettings();
    void CloseSettings();
    void OpenRenameCategory(int index);
    void ToggleCategoryHidden(int index);
    void DeleteCategory(int index);
    D2D1_RECT_F SettingsCardRect() const;
    D2D1_RECT_F SettingsRowRect(int row) const;
    int SettingsRowAt(float x, float y) const;
    void PaintSettings(ID2D1RenderTarget* target, const Brushes& b);
    void PaintCategoryManager(ID2D1RenderTarget* target, const Brushes& b);
    D2D1_RECT_F ManagerCardRect(bool hidden) const;
    D2D1_RECT_F ManagerRowRect(int index) const;
    float ManagerChipWidth(const Category& category) const;
    int ManagerRowAt(float x, float y) const;
    int ManagerDropAt(float x, float y, bool* after) const;
    bool CategoryHasItems(int index) const;
    int deleteConfirm_ = -1;
    bool HitGear(float x, float y) const;

    /* 分类编辑 */
    bool categoryEditorOpen_ = false;
    /* 编辑中的分类外观（确定后写进 clipCategories.looks）。 */
    std::wstring categoryEditorIcon_;
    bool categoryEditorHideTitle_ = false;
    bool categoryEmojiOpen_ = false;
    float categoryEmojiScroll_ = 0.0f;
    D2D1_RECT_F CategoryEditorCardRect() const;
    D2D1_RECT_F CategoryIconChoiceRect(int index) const;
    D2D1_RECT_F CategoryHideTitleRect() const;
    D2D1_RECT_F CategoryIconButtonRect() const;
    D2D1_RECT_F CategoryNameFieldRect() const;
    D2D1_RECT_F CategoryEmojiPanelRect() const;
    float CategoryEmojiMaxScroll() const;

    std::unordered_map<std::wstring, ImageBitmap> thumbs_;
    float titleLineHeight_ = 18.0f;

    ComPtr<IDWriteTextFormat> titleFormat_;
    ComPtr<IDWriteTextFormat> textFormat_;
    ComPtr<IDWriteTextFormat> smallFormat_;
    /* 视频缩略图右下角的时长胶囊：居中对齐，和普通小字（smallFormat_ 左对齐）区分开。 */
    ComPtr<IDWriteTextFormat> durationFormat_;
    /* 确认弹窗的正文：正常字号并允许换行，不用底部标签那种 10px 小字。 */
    ComPtr<IDWriteTextFormat> modalBodyFormat_;
    ComPtr<IDWriteTextFormat> chipFormat_;
    ComPtr<IDWriteTextFormat> emojiFormat_;
    ComPtr<IDWriteTextFormat> metaFormat_;
    ComPtr<IDWriteTextFormat> tagFormat_;
    ComPtr<IDWriteTextFormat> buttonFormat_;
    ComPtr<IDWriteTextFormat> hintFormat_;
    ComPtr<IDWriteTextFormat> bigHintFormat_;
    float formatScale_ = 0.0f;
    void EnsureFormats(float scale);
    /* 标签/分类胶囊的文本宽度缓存：同一串文字不再每帧新建 DWrite layout。 */
    mutable std::unordered_map<std::wstring, float> textWidthCache_;

    static HHOOK mouseHook_;
    static ClipboardBubble* hookOwner_;
    static LRESULT CALLBACK MouseHookProc(int code, WPARAM wParam, LPARAM lParam);

    void LoadIcons();
    void BuildGlyph(uint32_t codepoint, ComPtr<ID2D1PathGeometry>& out);
    void DrawGlyph(ID2D1RenderTarget* target, ID2D1PathGeometry* glyph,
                   D2D1_POINT_2F center, float size, ID2D1Brush* brush);

    ComPtr<IDWriteFontFace> iconFace_;    ComPtr<ID2D1PathGeometry> iconCopy_;
    ComPtr<ID2D1PathGeometry> iconDelete_;
    ComPtr<ID2D1PathGeometry> iconPeg_;
    ComPtr<ID2D1PathGeometry> iconText_;
    ComPtr<ID2D1PathGeometry> iconImage_;
    ComPtr<ID2D1PathGeometry> iconFiles_;
    ComPtr<ID2D1PathGeometry> iconVideo_;
    ComPtr<ID2D1PathGeometry> iconGear_;
    ComPtr<ID2D1PathGeometry> iconDrag_;
    ComPtr<ID2D1PathGeometry> iconStar_;
    ComPtr<ID2D1PathGeometry> iconFavorite_;
    ComPtr<ID2D1PathGeometry> iconPinTop_;
    ComPtr<ID2D1PathGeometry> iconForbid_;
};
