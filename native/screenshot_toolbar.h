#pragma once

// The toolbar and the inspector are decorations on the existing window.
// Screen-space bounds are shared by drawing, hit testing and invalidation.
static void mark_invalidate(HWND hwnd, const Screenshot *s, RECT r) {
    if (IsRectEmpty(&r)) return;
    InflateRect(&r, 2 * s->ui.unit, 2 * s->ui.unit);
    InvalidateRect(hwnd, &r, FALSE);
}

static bool mark_panel(ShotPanel *panel, const ShotStyle *ui, int w, int h) {
    if (panel->w != w || panel->h != h) {
        shot_release_surface(&panel->image);
        *panel = (ShotPanel){.w = w, .h = h, .pad = 2 * ui->unit};
    }
    return shot_prepare_card(panel, ui);
}

static RECT mark_square(RECT r, int side) {
    int x = (r.left + r.right - side) / 2, y = (r.top + r.bottom - side) / 2;
    return (RECT){x, y, x + side, y + side};
}

static RECT mark_local(RECT box, RECT panel, int pad) {
    OffsetRect(&box, pad - panel.left, pad - panel.top);
    return box;
}

static void mark_layout(Screenshot *s, RECT monitor, POINT at, bool centered) {
    ShotMarkup *m = &s->mark;
    int u = s->ui.unit, pad = 3 * u / 4, gap = (u + 1) / 2, grip = 2 * u;
    int width = monitor.right - monitor.left - 2 * u, height = monitor.bottom - monitor.top - 2 * u;
    int side = MulDiv(m->size, u, 8);
    // Keep every tool accessible even on a narrow portrait monitor. Prefer
    // a single row, then wrap before shrinking below a usable button size.
    int fit = (width - grip - 2 * pad - 3 * u + gap) / MARK_UNDO - gap;
    if (side > fit && fit >= 3 * u && m->size <= 36) side = fit;
    int cols = shot_clamp((width - grip - 2 * pad - 3 * u + gap) / (side + gap), 1, MARK_UNDO);
    int rows = (MARK_UNDO + cols - 1) / cols;
    while (rows * (side + gap) - gap + 2 * pad > height && side > 12) {
        --side;
        cols = shot_clamp((width - grip - 2 * pad - 3 * u + gap) / (side + gap), 1, MARK_UNDO);
        rows = (MARK_UNDO + cols - 1) / cols;
    }
    int groups = cols == MARK_UNDO ? 3 : 0;
    int w = 2 * pad + grip + cols * (side + gap) - gap + groups * u, h = 2 * pad + rows * (side + gap) - gap;
    if (centered) at = (POINT){(monitor.left + monitor.right - w) / 2, monitor.top + u};
    int x = shot_clamp(at.x, monitor.left, monitor.right - w);
    int y = shot_clamp(at.y, monitor.top, monitor.bottom - h);
    m->monitor = monitor;
    m->bar = (RECT){x, y, x + w, y + h};
    m->grip = (RECT){x, y, x + pad + grip, y + h};
    for (int i = 0; i < MARK_UNDO; ++i) {
        int space = groups ? u * ((i >= 1) + (i >= 7) + (i >= 14)) : 0;
        int l = x + pad + grip + (i % cols) * (side + gap) + space;
        int t = y + pad + (i / cols) * (side + gap);
        m->tools[i] = (RECT){l, t, l + side, t + side};
    }
}

// Rows of swatches, steppers and toggles use the actual Studio inspector
// fields. The same field index goes back to Editor::inspect on interaction.
static void mark_control(ShotMarkup *m, int x, int y, int w, int h, int icon, int prop, int value) {
    if (m->count >= (int)ARRAYSIZE(m->controls)) return;
    m->controls[m->count++] = (MarkControl){{x, y, x + w, y + h}, icon, prop, value};
}

static int mark_row_count(const int *widths, int count, int gap, int limit) {
    int rows = 1, used = 0;
    for (int i = 0; i < count; ++i) {
        if (widths[i] > limit) return count + 1;
        if (used + widths[i] > limit) {
            ++rows;
            used = 0;
        }
        used += widths[i] + gap;
    }
    return rows;
}

static void mark_options(Screenshot *s) {
    ShotMarkup *m = &s->mark;
    MarkFeedback *info = &m->info;
    m->options = (RECT){0};
    m->count = 0;
    if (!m->active || m->hidden) return;
    int u = s->ui.unit, pad = 3 * u / 4, h = 4 * u, gap = u / 2, x = pad, y = pad, right = 0;
    int limit = m->monitor.right - m->monitor.left - 4 * u - 2 * pad;
    int widths[ARRAYSIZE(info->props) + 1];
    HGDIOBJ old = SelectObject(s->frame.dc, s->ui.body);
    for (unsigned i = 0; i <= info->count; ++i) {
        bool commands = i == info->count;
        const MarkProperty *p = commands ? NULL : &info->props[i];
        int label = commands ? 0 : shot_width(s->frame.dc, p->label);
        widths[i] = commands                 ? 3 * h + 2 * gap
                    : p->kind == MARK_NUMBER ? label + 2 * h + 6 * u
                    : p->kind == MARK_SWITCH
                        ? label + 5 * u
                        : (int)ARRAYSIZE(m->swatches) * 3 * u + (p->kind == MARK_FILL ? label + u : 0);
    }
    SelectObject(s->frame.dc, old);
    // Minimize the longest row without adding a row. Never split a stepper
    // or a palette across lines, even at the largest UI scale.
    int groups = (int)info->count + 1;
    int rows = mark_row_count(widths, groups, u, limit);
    if (rows > 1 && rows <= groups) {
        int lo = 0;
        while (lo < limit) {
            int mid = lo + (limit - lo) / 2;
            if (mark_row_count(widths, groups, u, mid) > rows)
                lo = mid + 1;
            else
                limit = mid;
        }
    }
    for (unsigned i = 0; i <= info->count; ++i) {
        bool commands = i == info->count;
        const MarkProperty *p = commands ? NULL : &info->props[i];
        int width = widths[i];
        if (x > pad && x + width - pad > limit) {
            x = pad;
            y += h + gap;
        }
        if (commands) {
            for (int j = 0; j < 3; ++j) mark_control(m, x + j * (h + gap), y, h, h, MARK_UNDO + j, -1, 0);
        } else if (p->kind == MARK_NUMBER) {
            mark_control(m, x, y, h, h, MARK_LESS, i, -1);
            mark_control(m, x + h, y, width - 2 * h, h, -1, i, 0);
            mark_control(m, x + width - h, y, h, h, MARK_MORE, i, 1);
        } else if (p->kind == MARK_SWITCH) {
            mark_control(m, x, y, width, h, MARK_CHECK, i, !p->value);
        } else {
            int start = x;
            if (p->kind == MARK_FILL) {
                int prefix = width - (int)ARRAYSIZE(m->swatches) * 3 * u;
                mark_control(m, x, y, prefix, h, -1, i, -1);
                start += prefix;
            }
            for (int j = 0; j < (int)ARRAYSIZE(m->swatches); ++j)
                mark_control(m, start + j * 3 * u, y, 3 * u, h, -1, i, (int)m->swatches[j]);
        }
        if (right < x + width) right = x + width;
        x += width + u;
    }
    int w = right + pad, height = y + h + pad;
    int left = (m->monitor.left + m->monitor.right - w) / 2;
    int top = m->monitor.bottom - height - 2 * u;
    if (top < m->bar.bottom + u && m->bar.top > m->monitor.top + height + 2 * u) top = m->monitor.top + u;
    m->options = (RECT){left, top, left + w, top + height};
    for (int i = 0; i < m->count;) {
        int end = i + 1;
        while (end < m->count && m->controls[end].rect.top == m->controls[i].rect.top) ++end;
        int shift = (right - m->controls[end - 1].rect.right) / 2;
        while (i < end) OffsetRect(&m->controls[i++].rect, left + shift, top);
    }
    m->props.stamp = 0;
}

static int mark_hit(const ShotMarkup *m, POINT at) {
    if (!m->buttons || m->hidden) return MARK_OUTSIDE;
    if (PtInRect(&m->bar, at)) {
        if (PtInRect(&m->grip, at)) return MARK_HANDLE;
        for (int i = 0; i < MARK_UNDO; ++i)
            if (PtInRect(&m->tools[i], at)) return i;
        return MARK_GAP;
    }
    if (PtInRect(&m->options, at)) {
        for (int i = 0; i < m->count; ++i)
            if (PtInRect(&m->controls[i].rect, at)) return MARK_OPTIONS + i;
        return MARK_GAP;
    }
    return MARK_OUTSIDE;
}

static bool mark_enabled(const MarkFeedback *f, int icon) {
    return icon == MARK_UNDO     ? f->can_undo
           : icon == MARK_REDO   ? f->can_redo
           : icon == MARK_DELETE ? f->selected
                                 : true;
}

static void mark_button(BloodPaint *paint, const Screenshot *s, RECT r, int icon, bool active, bool hot, bool down) {
    int side = r.bottom - r.top, u = s->ui.unit;
    const NativePalette *p = &s->ui.palette;
    bool enabled = mark_enabled(&s->mark.info, icon);
    uint32_t fill = active ? p->accent : native_mix(p->card, p->rim, hot && enabled ? .79f : .32f);
    uint32_t ink = active ? p->deep : !enabled ? native_mix(p->muted, p->card, .53f) : hot ? p->text : p->key_text;
    if (down && hot && enabled) fill = native_mix(fill, p->text, .14f);
    bp_rect(paint, r, native_color(fill), side / 4);
    int glyph = MulDiv(side, icon >= MARK_UNDO ? 18 : 21, 36);
    bp_icon(paint, mark_square(r, glyph), s->mark.buttons[icon].mask, 48, native_color(ink));
    if (!active && icon == MARK_HIGHLIGHT) {
        RECT line = mark_square(r, glyph * 2 / 3);
        line.top = r.bottom - u;
        line.bottom = line.top + (u + 3) / 4;
        bp_rect(paint, line, RGB(255, 224, 82), u / 8);
    }
}

static void mark_paint_bar(Screenshot *s) {
    ShotMarkup *m = &s->mark;
    ShotPanel *panel = &s->ui.toolbar;
    RECT r = m->bar;
    if (!mark_panel(panel, &s->ui, r.right - r.left, r.bottom - r.top)) return;
    unsigned stamp = 1u + (unsigned)m->active + ((unsigned)(m->hot + 4) << 6) + ((unsigned)(m->down + 4) << 14);
    if (panel->stamp != stamp) {
        int a = panel->pad, u = s->ui.unit;
        const NativePalette *p = &s->ui.palette;
        BloodPaint paint;
        shot_ui_begin(&paint, NULL, &s->ui, panel, a, a);
        RECT grip = mark_square(mark_local(m->grip, r, a), 5 * u / 2);
        COLORREF color = native_color(m->hot == MARK_HANDLE ? p->text : p->muted);
        bp_icon(&paint, grip, m->buttons[MARK_GRIP].mask, 48, color);
        for (int i = 0; i < MARK_UNDO; ++i) {
            RECT item = mark_local(m->tools[i], r, a);
            if (i && m->tools[i].left - m->tools[i - 1].right > u) {
                int x = item.left - (m->tools[i].left - m->tools[i - 1].right) / 2;
                bp_rect(&paint, (RECT){x, item.top + u, x + 1, item.bottom - u}, native_color(p->rim), 0);
            }
            mark_button(&paint, s, item, i, i == m->active, i == m->hot, i == m->down);
        }
        if (shot_ui_submit(&paint, panel->image.dc, &s->ui, panel)) panel->stamp = stamp;
    }
    shot_place(s->frame.dc, panel, r.left, r.top);
}

static void mark_paint_options(Screenshot *s) {
    ShotMarkup *m = &s->mark;
    ShotPanel *panel = &m->props;
    RECT r = m->options;
    if (IsRectEmpty(&r) || !mark_panel(panel, &s->ui, r.right - r.left, r.bottom - r.top)) return;
    unsigned stamp = 1u + ((unsigned)(m->hot + 4) << 4) + ((unsigned)(m->down + 4) << 12);
    if (panel->stamp != stamp) {
        int a = panel->pad, u = s->ui.unit;
        const NativePalette *p = &s->ui.palette;
        BloodPaint paint;
        shot_ui_begin(&paint, NULL, &s->ui, panel, a, a);
        for (int i = 0; i < m->count; ++i) {
            const MarkControl *c = &m->controls[i];
            RECT box = mark_local(c->rect, r, a);
            bool hot = m->hot == MARK_OPTIONS + i;
            if (c->icon >= 0 && c->icon != MARK_CHECK) {
                mark_button(&paint, s, box, c->icon, false, hot, m->down == MARK_OPTIONS + i);
                continue;
            }
            const MarkProperty *prop = &m->info.props[c->property];
            if (prop->kind == MARK_SWITCH) {
                int side = 2 * u;
                RECT tick = {box.left + u, box.top + u, box.left + u + side, box.bottom - u};
                bp_rect(&paint, tick, native_color(prop->value ? p->accent : hot ? p->muted : p->rim), u / 2);
                if (prop->value) bp_icon(&paint, tick, m->buttons[MARK_CHECK].mask, 48, native_color(p->deep));
                box.left += 4 * u;
                shot_text(&paint, s->ui.body, box, prop->label, p->text, DT_LEFT);
            } else if (prop->kind == MARK_NUMBER) {
                wchar_t text[70];
                swprintf(text, ARRAYSIZE(text), L"%ls  %d", prop->label, prop->value);
                shot_text(&paint, s->ui.body, box, text, hot ? p->tint : p->text, DT_CENTER);
            } else if (c->value < 0) {
                shot_text(&paint, s->ui.body, box, prop->label, p->secondary, DT_LEFT);
            } else {
                bool selected = prop->value == c->value;
                if (hot || selected) {
                    bp_rect(&paint, mark_square(box, 3 * u - 1), native_color(selected ? p->accent : p->muted),
                            2 * u);
                    bp_rect(&paint, mark_square(box, 5 * u / 2), native_color(p->floating), 2 * u);
                }
                bp_rect(&paint, mark_square(box, 2 * u), native_color(c->value), u);
            }
        }
        if (shot_ui_submit(&paint, panel->image.dc, &s->ui, panel)) panel->stamp = stamp;
    }
    shot_place(s->frame.dc, panel, r.left, r.top);
}

static void mark_tip_clear(HWND hwnd, Screenshot *s) {
    KillTimer(hwnd, MARK_TIP_TIMER);
    mark_invalidate(hwnd, s, s->mark.tip_box);
    s->mark.tip_box = (RECT){0};
}

static void mark_tip(HWND hwnd, Screenshot *s, RECT item, const wchar_t *label, const wchar_t *key) {
    ShotMarkup *m = &s->mark;
    ShotPanel *panel = &m->tip;
    int u = s->ui.unit, h = 5 * u;
    HDC dc = s->frame.dc;
    HGDIOBJ old = SelectObject(dc, s->ui.body);
    int text = shot_width(dc, label);
    SelectObject(dc, s->ui.key);
    int cap = key ? shot_width(dc, key) + 2 * u : 0;
    SelectObject(dc, old);
    int w = shot_clamp(text + 4 * u + cap, 6 * u, m->monitor.right - m->monitor.left - 2 * u);
    if (!mark_panel(panel, &s->ui, w, h)) return;
    int a = panel->pad;
    BloodPaint paint;
    shot_ui_begin(&paint, NULL, &s->ui, panel, a, a);
    shot_text(&paint, s->ui.body, (RECT){a + 3 * u / 2, a, a + w - cap - u, a + h}, label, s->ui.palette.text,
              DT_LEFT);
    if (key) {
        ShotPanel k = {.w = cap, .h = 3 * u};
        shot_key(&paint, &s->ui, &k, a + w - u - cap, a + u, key);
    }
    if (!shot_ui_submit(&paint, panel->image.dc, &s->ui, panel)) return;
    int x = shot_clamp((item.left + item.right - w) / 2, m->monitor.left + u, m->monitor.right - w - u);
    int y = item.bottom + u;
    if (y + h > m->monitor.bottom - u) y = item.top - u - h;
    m->tip_box = (RECT){x, y, x + w, y + h};
    mark_invalidate(hwnd, s, m->tip_box);
}

static void mark_tooltip(HWND hwnd, Screenshot *s) {
    ShotMarkup *m = &s->mark;
    KillTimer(hwnd, MARK_TIP_TIMER);
    int i = m->hot;
    if (m->hidden || m->moving || m->held) return;
    if (i >= 0 && i < MARK_UNDO) {
        wchar_t key[] = {(wchar_t)m->buttons[i].key, 0};
        mark_tip(hwnd, s, m->tools[i], m->buttons[i].label, i == MARK_REGION ? L"Tab" : key);
    } else if (i == MARK_HANDLE) {
        mark_tip(hwnd, s, m->grip, tr_capture_overlay_move_toolbar(s->ui.lang), L"Ctrl+H");
    } else if (i >= MARK_OPTIONS && i - MARK_OPTIONS < m->count) {
        MarkControl c = m->controls[i - MARK_OPTIONS];
        if (c.icon >= MARK_UNDO && c.icon <= MARK_DELETE)
            mark_tip(hwnd, s, c.rect, m->buttons[c.icon].label,
                     c.icon == MARK_UNDO   ? L"Ctrl+Z"
                     : c.icon == MARK_REDO ? L"Ctrl+Y"
                                           : L"Del");
        else if (c.property >= 0 && c.value >= 0 && m->info.props[c.property].kind <= MARK_FILL) {
            wchar_t code[8];
            swprintf(code, ARRAYSIZE(code), L"#%06X", c.value);
            mark_tip(hwnd, s, c.rect, m->info.props[c.property].label, code);
        }
    }
}

static bool mark_grips(const ShotMarkup *m) {
    return m->active && m->active != MARK_PEN && m->active != MARK_CLONE && m->info.selected && !m->input &&
           !m->info.drawing;
}

static void mark_paint(Screenshot *s) {
    ShotMarkup *m = &s->mark;
    const MarkFeedback *f = &m->info;
    HDC dc = s->frame.dc;
    if (mark_grips(m)) {
        if (f->grip_count > 2) shot_frame(dc, f->bounds, &s->ui.palette);
        for (unsigned i = 0; i < f->grip_count; ++i) shot_handle(dc, f->grips[i].x, f->grips[i].y, s);
    } else if (f->drawing && (f->selected == MARK_TEXT || f->selected == MARK_EMOJI)) {
        shot_frame(dc, f->bounds, &s->ui.palette);
    }
    if (m->active && f->clone_ready) {
        int d = s->ui.unit;
        RECT src = {f->source.x - d, f->source.y - d, f->source.x + d, f->source.y + d};
        shot_frame(dc, src, &s->ui.palette);
    }
    if (!m->hidden) {
        mark_paint_bar(s);
        mark_paint_options(s);
    }
    if (m->input) {
        RECT box = m->input_box;
        ShotPanel *panel = &m->input_frame;
        if (mark_panel(panel, &s->ui, box.right - box.left, box.bottom - box.top)) {
            if (!panel->stamp) {
                int a = panel->pad;
                BloodPaint paint;
                bp_begin(&paint, (RECT){a, a, a + panel->w, a + panel->h}, native_color(s->ui.palette.card));
                if (shot_ui_submit(&paint, panel->image.dc, &s->ui, panel)) panel->stamp = 1;
            }
            shot_place(dc, &m->input_frame, box.left, box.top);
        }
    }
    if (!IsRectEmpty(&m->tip_box)) shot_place(dc, &m->tip, m->tip_box.left, m->tip_box.top);
}
