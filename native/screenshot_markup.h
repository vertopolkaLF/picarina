#pragma once
#include "codecs.h"

enum {
    MARK_OUTSIDE = -1,
    MARK_GAP = -2,
    MARK_HANDLE = -3,
    MARK_OPTIONS = 32,
    MARK_TIP_TIMER = 4,
    MARK_LIGHT_TIMER = 5,
    MARK_LIGHT_MS = 112,
    MARK_COMMIT = WM_APP + 95,
    MARK_TEXT_LIMIT = 4096
};
typedef struct {
    RECT rect;
    int icon, property, value;
} MarkControl;

typedef struct {
    const MarkButton *buttons;
    uint32_t swatches[7];
    void *session;
    MarkFeedback info;
    int active, last, hot, down, wheel, size;
    bool busy, failed, hidden, moving, locked, held, ignore_right, copy_only;
    POINT offset;
    RECT monitor, bar, grip, tools[MARK_UNDO], options;
    MarkControl controls[48];
    int count;
    ShotPanel props, tip, input_frame, previous;
    bool motion, bar_shown;
    ULONGLONG light_start;
    RECT tip_box, input_box;
    HWND input;
    HBRUSH brush;
    HFONT font;
} ShotMarkup;

static void mark_release(ShotMarkup *m) {
    if (m->session) {
        MarkEvent ev = {.session = m->session, .op = MARK_RELEASE};
        markup_event(&ev, &m->info, sizeof(m->info));
    }
    if (m->brush) DeleteObject(m->brush);
    if (m->font) DeleteObject(m->font);
    shot_release_surface(&m->props.image);
    shot_release_surface(&m->tip.image);
    shot_release_surface(&m->input_frame.image);
    shot_release_surface(&m->previous.image);
}

static const MarkButton *mark_catalog(PpLang lang, uint32_t *swatches) {
    if (!InitOnceExecuteOnce(&codec_once, load_codecs, NULL, NULL) || !markup_tools || !markup_event) return NULL;
    return markup_tools(lang == PP_LANG_RU, sizeof(MarkButton), MARK_ICONS, swatches);
}
