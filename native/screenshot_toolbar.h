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
    // Redistribute the last few tools instead of leaving an almost empty
    // bottom row. A 12-column fit becomes two equal rows of ten.
    cols = (MARK_UNDO + rows - 1) / rows;
    int groups = rows == 1 ? 3 : 0;
    int w = 2 * pad + grip + cols * (side + gap) - gap + groups * u, h = 2 * pad + rows * (side + gap) - gap;
    if (centered) at = (POINT){(monitor.left + monitor.right - w) / 2, monitor.top + u};
    int x = shot_clamp(at.x, monitor.left, monitor.right - w);
    int y = shot_clamp(at.y, monitor.top, monitor.bottom - h);
    m->monitor = monitor;
    m->bar = (RECT){x, y, x + w, y + h};
    m->grip = (RECT){x, y, x + pad + grip, y + h};
    int i = 0;
    for (int row = 0; row < rows; ++row) {
        int count = MARK_UNDO / rows + (row < MARK_UNDO % rows);
        int left = x + pad + grip + (cols - count) * (side + gap) / 2;
        int t = y + pad + row * (side + gap);
        for (int col = 0; col < count; ++col, ++i) {
            int space = groups ? u * ((i >= 1) + (i >= 7) + (i >= 14)) : 0;
            int l = left + col * (side + gap) + space;
            m->tools[i] = (RECT){l, t, l + side, t + side};
        }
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
                        ? label + 6 * u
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

static void mark_begin(BloodPaint *paint, const ShotStyle *ui, const ShotPanel *panel) {
    int a = panel->pad;
    RECT r = {a, a, a + panel->w, a + panel->h};
    const NativePalette *p = &ui->palette;
    // A recessed graphite rail picks up a narrow reflection at its top.
    bp_begin(paint, r, native_color(p->deep));
    bp_add(paint, 3, r, native_color(native_mix(p->card, p->rim, .11f)), 0, p->deep, 0);
    ++r.top;
    r.bottom = r.top + 1;
    bp_rect(paint, r, native_color(native_mix(p->rim, p->tint, .06f)), 0);
}

static int mark_state(bool active, bool hot, bool down) {
    return (active ? SHOT_ON : 0) | (hot ? SHOT_HOT : 0) | (down && hot ? SHOT_DOWN : 0);
}

static void mark_button(BloodPaint *paint, const Screenshot *s, RECT r, int icon, bool active, bool hot, bool down) {
    int side = r.bottom - r.top;
    const NativePalette *p = &s->ui.palette;
    bool enabled = mark_enabled(&s->mark.info, icon);
    bool tile = icon < MARK_UNDO;
    ShotFace face = tile ? SHOT_TILE : icon == MARK_DELETE ? SHOT_DELETE : SHOT_COMMAND;
    uint32_t hue = mark_hue(p, icon);
    int state = enabled ? mark_state(active, hot, down) : SHOT_DISABLED;
    shot_face(paint, r, face, hue, state);
    uint32_t ink = !enabled ? native_mix(p->muted, p->card, .49f)
                   : active || hot ? 0xffffff
                   : tile ? native_mix(hue, p->text, icon == MARK_HIGHLIGHT ? .20f : .55f)
                   : icon == MARK_DELETE ? 0xffaba5 : p->key_text;
    int glyph = MulDiv(side, tile ? 21 : 18, 36);
    if (state & SHOT_DOWN) glyph = MulDiv(glyph, 9, 10);
    RECT art = mark_square(r, glyph);
    int relief = MulDiv(side, 1, 36);
    if (tile) OffsetRect(&art, 0, state & SHOT_DOWN ? relief : -relief);
    const uint8_t *mask = s->mark.buttons[icon].mask;
    int resolution = 48;
    if (tile && glyph > 48 && markup_large_icon) {
        int large = glyph > 96 ? 192 : 96;
        const uint8_t *hd = markup_large_icon(icon, large);
        if (hd) {
            mask = hd;
            resolution = large;
        }
    }
    if (active || (hot && enabled)) {
        RECT shade = art;
        OffsetRect(&shade, 0, relief);
        bp_icon(paint, shade, mask, resolution, native_color(active ? 0x1b438c : p->deep));
    }
    bp_icon(paint, art, mask, resolution, native_color(ink));
}

// Only blend the opaque key strip. The screen and its annotations never
// enter the animation cache, and the Blood scene is submitted just once
// per change, even when hovering across the entire toolbar.
static void mark_blend_light(const ShotMarkup *m, HDC target, int x, int y) {
    if (!m->light_start) return;
    float remaining = 1.f - (float)(GetTickCount64() - m->light_start) / MARK_LIGHT_MS;
    if (remaining <= 0.f) return;
    const ShotPanel *old = &m->previous;
    BYTE opacity = (BYTE)(255 * remaining * remaining);
    GdiAlphaBlend(target, x, y, old->w, old->h, old->image.dc, 0, 0, old->w, old->h,
                  (BLENDFUNCTION){AC_SRC_OVER, 0, opacity, 0});
}

static bool mark_save_light(ShotMarkup *m, const ShotPanel *panel, int inset) {
    ShotPanel *old = &m->previous;
    int w = panel->w - 2 * inset, h = panel->h - 2 * inset, start = panel->pad + inset;
    if (!m->motion || !m->bar_shown || !panel->stamp || m->held || !shot_active ||
        w < 1 || h < 1 || (size_t)w * h > 512 * 1024)
        return false;
    if (w != old->w || h != old->h) {
        shot_release_surface(&old->image);
        *old = (ShotPanel){.w = w, .h = h};
        if (!shot_surface(&old->image, NULL, w, h)) {
            shot_release_surface(&old->image);
            *old = (ShotPanel){0};
            return false;
        }
    } else {
        // A rapid reversal starts at the current brightness.
        mark_blend_light(m, panel->image.dc, start, start);
    }
    return BitBlt(old->image.dc, 0, 0, w, h, panel->image.dc, start, start, SRCCOPY);
}

static void mark_paint_bar(Screenshot *s) {
    ShotMarkup *m = &s->mark;
    ShotPanel *panel = &s->ui.toolbar;
    RECT r = m->bar;
    if (!mark_panel(panel, &s->ui, r.right - r.left, r.bottom - r.top)) return;
    int hot = m->hot >= MARK_OPTIONS ? MARK_OUTSIDE : m->hot;
    int down = m->down >= MARK_OPTIONS ? MARK_OUTSIDE : m->down;
    unsigned stamp = 1u + (unsigned)m->active + ((unsigned)(hot + 4) << 6) + ((unsigned)(down + 4) << 14);
    int margin = 3 * s->ui.unit / 4;
    if (panel->stamp != stamp) {
        bool fade = mark_save_light(m, panel, margin);
        m->light_start = 0;
        int a = panel->pad, u = s->ui.unit;
        const NativePalette *p = &s->ui.palette;
        BloodPaint paint;
        mark_begin(&paint, &s->ui, panel);
        RECT grip = mark_square(mark_local(m->grip, r, a), 9 * u / 4);
        COLORREF color = native_color(m->hot == MARK_HANDLE ? p->text : p->muted);
        bp_icon(&paint, grip, m->buttons[MARK_GRIP].mask, 48, color);
        for (int i = 0; i < MARK_UNDO; ++i) {
            RECT item = mark_local(m->tools[i], r, a);
            if (i && m->tools[i].left - m->tools[i - 1].right > u) {
                int x = item.left - (m->tools[i].left - m->tools[i - 1].right) / 2;
                int inset = (item.bottom - item.top) / 5;
                bp_rect(&paint, (RECT){x - 1, item.top + inset, x, item.bottom - inset}, native_color(p->deep), 0);
                bp_rect(&paint, (RECT){x, item.top + inset, x + 1, item.bottom - inset}, native_color(p->rim), 0);
            }
            mark_button(&paint, s, item, i, i == m->active, i == m->hot, i == m->down);
        }
        if (shot_ui_submit(&paint, panel->image.dc, &s->ui, panel)) {
            panel->stamp = stamp;
            if (fade && SetTimer(shot_active, MARK_LIGHT_TIMER, 16, NULL)) m->light_start = GetTickCount64();
        }
    }
    m->bar_shown = true;
    shot_place(s->frame.dc, panel, r.left, r.top);
    mark_blend_light(m, s->frame.dc, r.left + margin, r.top + margin);
}

static void mark_paint_options(Screenshot *s) {
    ShotMarkup *m = &s->mark;
    ShotPanel *panel = &m->props;
    RECT r = m->options;
    if (IsRectEmpty(&r) || !mark_panel(panel, &s->ui, r.right - r.left, r.bottom - r.top)) return;
    unsigned hover = m->hot >= MARK_OPTIONS ? (unsigned)m->hot : 0;
    unsigned press = m->down >= MARK_OPTIONS ? (unsigned)m->down : 0;
    unsigned stamp = 1u + (hover << 4) + (press << 12);
    if (panel->stamp != stamp) {
        int a = panel->pad, u = s->ui.unit;
        const NativePalette *p = &s->ui.palette;
        BloodPaint paint;
        mark_begin(&paint, &s->ui, panel);
        for (int i = 0; i < m->count; ++i) {
            const MarkControl *c = &m->controls[i];
            RECT box = mark_local(c->rect, r, a);
            bool hot = m->hot == MARK_OPTIONS + i;
            bool down = m->down == MARK_OPTIONS + i;
            if (c->property >= 0 && (!i || c->property != m->controls[i - 1].property) && c->icon != MARK_CHECK) {
                int end = i;
                while (end + 1 < m->count && m->controls[end + 1].property == c->property) ++end;
                RECT track = box;
                track.right = mark_local(m->controls[end].rect, r, a).right;
                if (c->icon == MARK_LESS) {
                    InflateRect(&track, 0, -u / 5);
                } else {
                    InflateRect(&track, u / 3, -u / 5);
                }
                shot_face(&paint, track, SHOT_WELL, p->deep, 0);
            }
            if (c->icon >= 0 && c->icon != MARK_CHECK) {
                if (c->property >= 0) InflateRect(&box, -u / 3, -u / 3);
                mark_button(&paint, s, box, c->icon, false, hot, down);
                continue;
            }
            const MarkProperty *prop = &m->info.props[c->property];
            if (prop->kind == MARK_SWITCH) {
                int h = MulDiv(20, u, 8), y = (box.top + box.bottom - h) / 2;
                RECT toggle = {box.left, y, box.left + MulDiv(36, u, 8), y + h};
                shot_face(&paint, toggle, SHOT_SWITCH, p->accent, mark_state(prop->value, hot, down));
                box.left = toggle.right + u;
                shot_text(&paint, s->ui.body, box, prop->label, hot ? p->text : p->key_text, DT_LEFT);
            } else if (prop->kind == MARK_NUMBER) {
                wchar_t number[16];
                swprintf(number, ARRAYSIZE(number), L"%d", prop->value);
                HGDIOBJ old = SelectObject(s->frame.dc, s->ui.body);
                int label_width = shot_width(s->frame.dc, prop->label);
                SelectObject(s->frame.dc, s->ui.title);
                int number_width = shot_width(s->frame.dc, number);
                SelectObject(s->frame.dc, old);
                int start = (box.left + box.right - label_width - u - number_width) / 2;
                RECT label = {start, box.top, start + label_width + u / 2, box.bottom};
                shot_text(&paint, s->ui.body, label, prop->label, hot ? p->text : p->secondary, DT_LEFT);
                box.left = start + label_width + u;
                shot_text(&paint, s->ui.title, box, number, hot ? p->text : p->tint, DT_LEFT);
            } else if (c->value < 0) {
                shot_text(&paint, s->ui.body, box, prop->label, p->secondary, DT_CENTER);
            } else {
                bool selected = prop->value == c->value;
                shot_face(&paint, mark_square(box, 3 * u - 1), SHOT_SWATCH, c->value, mark_state(selected, hot, down));
                if (selected) {
                    int luma = 3 * (c->value >> 16) + 6 * ((c->value >> 8) & 255) + (c->value & 255);
                    bp_icon(&paint, mark_square(box, 3 * u / 2), m->buttons[MARK_CHECK].mask, 48,
                            native_color(luma >= 1350 ? p->deep : 0xffffff));
                }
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
        RECT k = {a + w - u - cap, a + u, a + w - u, a + 4 * u};
        mark_keycap(&paint, &s->ui, k, key, m->hot, true);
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
