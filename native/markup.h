#pragma once

// Synchronous editor ABI. See codecs/src/tools/editor/markup.rs. All strings
// are UTF-16, all coordinates are relative to the selector's top-down DIB.
enum {
    MARK_REGION,
    MARK_SELECT,
    MARK_RECT,
    MARK_ELLIPSE,
    MARK_LINE,
    MARK_ARROW,
    MARK_PEN,
    MARK_TEXT,
    MARK_BALLOON,
    MARK_STEP,
    MARK_IMAGE,
    MARK_CLONE,
    MARK_EMOJI,
    MARK_CURSOR,
    MARK_HIGHLIGHT,
    MARK_ERASE,
    MARK_BLUR,
    MARK_PIXELATE,
    MARK_MAGNIFY,
    MARK_SPOTLIGHT,
    MARK_UNDO,
    MARK_REDO,
    MARK_DELETE,
    MARK_LESS,
    MARK_MORE,
    MARK_GRIP,
    MARK_CHECK,
    MARK_ICONS
};
enum {
    MARK_RELEASE,
    MARK_TOOL,
    MARK_DOWN,
    MARK_MOVE,
    MARK_UP,
    MARK_CANCEL,
    MARK_KEY,
    MARK_PROPERTY,
    MARK_INPUT,
    MARK_EDIT,
    MARK_REMOVE
};

typedef struct {
    uint32_t key, numpad;
    wchar_t label[64];
    uint8_t mask[48 * 48];
} MarkButton;

typedef struct {
    void *session;
    uint8_t *pixels;
    const wchar_t *text;
    uint32_t length, width, height, russian, op;
    int32_t x, y;
    uint32_t flags;
} MarkEvent;

enum { MARK_COLOR = 1, MARK_FILL, MARK_SWITCH, MARK_NUMBER };
typedef struct {
    uint32_t field, kind;
    int32_t value, low, high;
    wchar_t label[48];
} MarkProperty;

typedef struct {
    RECT dirty, bounds;
    POINT grips[8];
    uint32_t grip_count, tool, selected, drawing, can_undo, can_redo, clone_ready;
    POINT source;
    uint32_t count;
    MarkProperty props[10];
    wchar_t error[192];
    uint32_t edit;
    wchar_t text[4097];
} MarkFeedback;

typedef const MarkButton *(*MarkupTools)(uint32_t, size_t, size_t, uint32_t *);
typedef const uint8_t *(*MarkupLargeIcon)(uint32_t, uint32_t);
// Negative blocks export, 0 means unhandled, 1 handled without painting
// (including canceled dialogs), 2 confirms synchronization of the DIB.
enum { MARK_SYNCED = 2 };
typedef int32_t (*MarkupEvent)(MarkEvent *, MarkFeedback *, size_t);
static MarkupTools markup_tools;
static MarkupLargeIcon markup_large_icon;
static MarkupEvent markup_event;
