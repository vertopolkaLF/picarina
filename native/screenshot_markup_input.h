#pragma once

static void mark_position(Screenshot *s, bool save) {
    ShotMarkup *m = &s->mark;
    wchar_t ini[4096], value[96];
    if (!shot_ini(ini, ARRAYSIZE(ini))) return;
    if (save) {
        swprintf(value, ARRAYSIZE(value), L"%d,%ld,%ld,%d", m->locked, m->bar.left + s->x, m->bar.top + s->y,
                 m->size);
        WritePrivateProfileStringW(L"Capture", L"Toolbar", value, ini);
    } else if (GetPrivateProfileStringW(L"Capture", L"Toolbar", L"", value, ARRAYSIZE(value), ini)) {
        int fixed, size;
        POINT p;
        if (swscanf(value, L"%d,%ld,%ld,%d", &fixed, &p.x, &p.y, &size) != 4) return;
        m->size = shot_clamp(size, 16, 96);
        MONITORINFO info = {.cbSize = sizeof(info)};
        if (fixed && GetMonitorInfoW(MonitorFromPoint(p, MONITOR_DEFAULTTONULL), &info)) {
            OffsetRect(&info.rcMonitor, -s->x, -s->y);
            mark_layout(s, info.rcMonitor, (POINT){p.x - s->x, p.y - s->y}, false);
            m->locked = true;
        }
    }
}

static void mark_start(Screenshot *s) {
    if (s->mode != 0 && s->mode != 5 && s->mode != 8) return;
    ShotMarkup *m = &s->mark;
    m->buttons = mark_catalog(s->ui.lang, m->swatches);
    if (!m->buttons) return; // A bare dev EXE can still take a plain screenshot.
    BOOL animate = FALSE;
    m->motion = !GetSystemMetrics(SM_REMOTESESSION) &&
                SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animate, 0) && animate;
    m->hot = m->down = MARK_OUTSIDE;
    m->size = 36;
    m->last = MARK_SELECT;
    mark_position(s, false);
    if (!m->locked) mark_layout(s, shot_monitor(s), (POINT){0}, true);
}

static void mark_dirty_decorations(HWND hwnd, Screenshot *s) {
    const MarkFeedback *f = &s->mark.info;
    if (mark_grips(&s->mark) || (f->drawing && (f->selected == MARK_TEXT || f->selected == MARK_EMOJI))) {
        RECT selection = f->bounds;
        InflateRect(&selection, 1, 1); // Horizontal and vertical lines have a zero extent.
        mark_invalidate(hwnd, s, selection);
    }
    if (f->clone_ready) {
        int d = s->ui.unit;
        mark_invalidate(hwnd, s, (RECT){f->source.x - d, f->source.y - d, f->source.x + d, f->source.y + d});
    }
}

static int mark_send(HWND hwnd, Screenshot *s, unsigned op, int x, int y, unsigned flags, const wchar_t *text) {
    ShotMarkup *m = &s->mark;
    if (m->busy || s->closing) return 0;
    // The DIB is the composited photograph. Studio holds the immutable
    // source, so every existing output path, including --grab, sees edits.
    shot_finish_prefill(s, NULL);
    GdiFlush();
    MarkEvent ev = {.session = m->session,
                    .pixels = (uint8_t *)s->original.pixels,
                    .width = s->w,
                    .height = s->h,
                    .russian = s->ui.lang == PP_LANG_RU,
                    .op = op,
                    .x = x,
                    .y = y,
                    .flags = flags,
                    .text = text,
                    .length = text ? (uint32_t)wcslen(text) : 0};
    MarkFeedback *f = &m->info;
    mark_dirty_decorations(hwnd, s);
    m->busy = true;
    int result = markup_event(&ev, f, sizeof(*f));
    m->session = ev.session;
    m->busy = false;
    if (s->closing) return 0;
    if (result < 0)
        m->failed = true;
    else if (result == MARK_SYNCED)
        m->failed = false;
    if (!IsRectEmpty(&f->dirty)) InvalidateRect(hwnd, &f->dirty, FALSE);
    mark_dirty_decorations(hwnd, s);
    if (op != MARK_MOVE) {
        mark_invalidate(hwnd, s, m->options);
        if (m->active && op != MARK_TOOL && m->active != (int)f->tool) {
            m->active = m->last = (int)f->tool;
            mark_invalidate(hwnd, s, m->bar);
        }
        mark_options(s);
        mark_invalidate(hwnd, s, m->options);
        if (m->failed || f->error[0]) {
            mark_tip(hwnd, s, m->bar, f->error[0] ? f->error : tr_capture_overlay_annotation_failed(s->ui.lang),
                     NULL);
        }
    }
    return result;
}

static void mark_select(HWND hwnd, Screenshot *s, int tool) {
    ShotMarkup *m = &s->mark;
    mark_tip_clear(hwnd, s);
    s->help = SHOT_QUIET;
    s->precise = s->zoomed = s->whole = false;
    if (tool != MARK_REGION || m->session) {
        m->active = tool;
        mark_send(hwnd, s, MARK_TOOL, tool, 0, 0, NULL);
        if (s->closing) return;
    }
    if (tool != MARK_REGION) {
        m->last = tool;
        KillTimer(hwnd, SHOT_PROBE_TIMER);
        s->probe_queued = false;
        if (tool == MARK_CLONE) mark_tip(hwnd, s, m->tools[tool], tr_capture_overlay_clone_source(s->ui.lang), NULL);
    } else if (!s->fixed)
        shot_hover(hwnd, s, s->pointer);
    InvalidateRect(hwnd, NULL, FALSE);
}

static void mark_key(HWND hwnd, Screenshot *s, int key, bool ctrl, bool shift) {
    ShotMarkup *m = &s->mark;
    mark_tip_clear(hwnd, s);
    if (!m->session && key != 'V') return;
    if (ctrl && key == 'V' && !m->active) mark_select(hwnd, s, MARK_SELECT);
    mark_send(hwnd, s, MARK_KEY, s->pointer.x, s->pointer.y, key | (ctrl ? 256 : 0) | (shift ? 512 : 0), NULL);
    mark_invalidate(hwnd, s, m->bar);
}

// A child EDIT receives IME, clipboard, selection and undo natively. It
// never creates a second top-level window or passes typing to tool hotkeys.
static LRESULT CALLBACK mark_edit_proc(HWND child, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data) {
    (void)id;
    (void)data;
    if (msg == WM_KEYDOWN && (wp == VK_ESCAPE || wp == VK_TAB || (wp == VK_RETURN && GetKeyState(VK_SHIFT) >= 0))) {
        SendMessageW(GetParent(child), MARK_COMMIT, wp, 0);
        return 0;
    }
    return DefSubclassProc(child, msg, wp, lp);
}

static void mark_begin_input(HWND hwnd, Screenshot *s) {
    ShotMarkup *m = &s->mark;
    if (!m->info.edit || m->input || s->closing) return;
    RECT r = m->info.bounds, mon = shot_monitor(s);
    int u = s->ui.unit;
    int w = shot_clamp(r.right - r.left + 2 * u, 30 * u, mon.right - mon.left - 2 * u);
    int h = shot_clamp(r.bottom - r.top + 2 * u, 7 * u, 18 * u);
    int x = shot_clamp(r.left - u, mon.left + u, mon.right - w - u);
    int y = shot_clamp(r.top - u, mon.top + u, mon.bottom - h - u);
    if (!m->brush) m->brush = CreateSolidBrush(native_color(s->ui.palette.card));
    if (!m->font) m->font = native_font(u, 32, FW_MEDIUM, L"Segoe UI");
    m->input = CreateWindowExW(0, L"EDIT", m->info.text,
                               WS_CHILD | ES_MULTILINE | ES_WANTRETURN | ES_AUTOVSCROLL | ES_AUTOHSCROLL, x + u,
                               y + u, w - 2 * u, h - 2 * u, hwnd, NULL, GetModuleHandleW(NULL), NULL);
    if (!m->input || !SetWindowSubclass(m->input, mark_edit_proc, 1, 0)) {
        if (m->input) DestroyWindow(m->input);
        m->input = NULL;
        mark_send(hwnd, s, MARK_CANCEL, 0, 0, 0, NULL);
        return;
    }
    m->input_box = (RECT){x, y, x + w, y + h};
    SendMessageW(m->input, WM_SETFONT, (WPARAM)(m->font ? m->font : s->ui.body), FALSE);
    SendMessageW(m->input, EM_SETLIMITTEXT, MARK_TEXT_LIMIT, 0);
    SendMessageW(m->input, EM_SETSEL, 0, -1);
    ShowWindow(m->input, SW_SHOWNOACTIVATE);
    SetFocus(m->input);
    mark_tip(hwnd, s, (RECT){x, y, x + w, y + h},
             m->info.selected == MARK_EMOJI ? tr_capture_overlay_add_emoji(s->ui.lang)
                                            : tr_capture_overlay_edit_text(s->ui.lang),
             NULL);
    InvalidateRect(hwnd, NULL, FALSE);
}

static void mark_end_input(HWND hwnd, Screenshot *s, WPARAM key) {
    ShotMarkup *m = &s->mark;
    if (!m->input) return;
    wchar_t text[MARK_TEXT_LIMIT + 1] = {0};
    GetWindowTextW(m->input, text, ARRAYSIZE(text));
    HWND input = m->input;
    m->input = NULL;
    SetFocus(hwnd);
    DestroyWindow(input);
    mark_tip_clear(hwnd, s);
    mark_send(hwnd, s, key == VK_ESCAPE ? MARK_CANCEL : MARK_INPUT, 0, 0, 0, text);
    if (key == VK_TAB) mark_select(hwnd, s, MARK_REGION);
    InvalidateRect(hwnd, NULL, FALSE);
}

static void mark_control_click(HWND hwnd, Screenshot *s, int hit, int steps) {
    ShotMarkup *m = &s->mark;
    if (hit < MARK_OPTIONS || hit >= MARK_OPTIONS + m->count) return;
    MarkControl c = m->controls[hit - MARK_OPTIONS];
    if (c.property < 0) {
        if (steps || !mark_enabled(&m->info, c.icon)) return;
        if (c.icon == MARK_DELETE)
            mark_key(hwnd, s, VK_DELETE, false, false);
        else
            mark_key(hwnd, s, c.icon == MARK_UNDO ? 'Z' : 'Y', true, false);
        return;
    }
    MarkProperty p = m->info.props[c.property];
    int value = c.value;
    if (p.kind == MARK_NUMBER) {
        int delta = steps ? steps : c.value;
        if (GetKeyState(VK_SHIFT) < 0) delta *= 10;
        value = shot_clamp(p.value + delta, p.low, p.high);
    } else if (steps || value < 0)
        return;
    if (value != p.value) mark_send(hwnd, s, MARK_PROPERTY, p.field, value, 0, NULL);
}

static void mark_hot(HWND hwnd, Screenshot *s, int hit) {
    ShotMarkup *m = &s->mark;
    if (m->hot == hit) return;
    mark_tip_clear(hwnd, s);
    if (!m->active && (m->hot == MARK_OUTSIDE || hit == MARK_OUTSIDE)) InvalidateRect(hwnd, NULL, FALSE);
    m->hot = hit;
    mark_invalidate(hwnd, s, m->bar);
    mark_invalidate(hwnd, s, m->options);
    if (hit != MARK_OUTSIDE && hit != MARK_GAP && !m->held) SetTimer(hwnd, MARK_TIP_TIMER, 360, NULL);
}

static void mark_release_mouse(HWND hwnd, ShotMarkup *m) {
    m->held = m->moving = false;
    m->down = MARK_OUTSIDE;
    if (GetCapture() == hwnd) ReleaseCapture();
}

static void mark_abort(HWND hwnd, Screenshot *s) {
    ShotMarkup *m = &s->mark;
    if (s->grip) s->region = s->original_region;
    s->pressed = s->dragging = s->square = false;
    s->grip = 0;
    mark_release_mouse(hwnd, m);
    if (m->info.drawing || m->info.selected || m->info.clone_ready) mark_send(hwnd, s, MARK_CANCEL, 0, 0, 0, NULL);
    InvalidateRect(hwnd, NULL, FALSE);
}

static void mark_screen(HWND hwnd, Screenshot *s, bool monitor) {
    RECT r = monitor ? shot_monitor(s) : (RECT){0, 0, s->w, s->h};
    shot_finish(hwnd, s, &r);
}

static bool mark_keyboard(HWND hwnd, Screenshot *s, WPARAM key, LPARAM lp) {
    ShotMarkup *m = &s->mark;
    bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
    bool repeat = (lp & (1L << 30)) != 0;
    if (key == VK_ESCAPE) {
        if (repeat) return true;
        if (s->help == SHOT_SHORTCUTS) {
            s->help = SHOT_QUIET;
            InvalidateRect(hwnd, NULL, FALSE);
        } else if (s->pressed || s->grip || m->held || m->info.selected || m->info.clone_ready)
            mark_abort(hwnd, s);
        else
            shot_finish(hwnd, s, NULL);
        return true;
    }
    if (ctrl && key != VK_CONTROL && s->precise) {
        s->precise = false;
        SetCursor(LoadCursorW(NULL, IDC_CROSS));
    }
    if (ctrl && key == 'L') {
        if (!repeat) {
            s->hide_lens = !s->hide_lens;
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return true;
    }
    if (s->pressed || s->grip || m->held) return key != VK_SHIFT;
    if (ctrl && key == 'H') {
        if (!repeat) {
            mark_tip_clear(hwnd, s);
            m->hidden = !m->hidden;
            m->hot = MARK_OUTSIDE;
            mark_options(s);
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return true;
    }
    if (!ctrl) {
        int choice = key == 'X' ? MARK_CLONE : -1;
        for (int i = 0; i < MARK_UNDO; ++i)
            if (key == m->buttons[i].key || (key && key == m->buttons[i].numpad)) choice = i;
        if (choice >= 0) {
            if (!repeat) mark_select(hwnd, s, choice);
            return true;
        }
    }
    if (key == VK_SPACE || key == VK_OEM_3) {
        if (!repeat) mark_screen(hwnd, s, key == VK_OEM_3);
        return true;
    }
    // Ctrl+C copies the composed capture, even with a selected layer.
    // Ctrl+Shift+C belongs to the shared editor's annotation clipboard.
    bool copy = ctrl && !shift && key == 'C';
    if (key == VK_RETURN || copy) {
        if (!repeat) {
            RECT r = shot_selection(s);
            if (!IsRectEmpty(&r)) {
                // A failed render leaves the selector open for recovery.
                m->copy_only = copy && !m->failed;
                shot_finish(hwnd, s, &r);
            }
        }
        return true;
    }
    if (key == VK_F1 || key == VK_F3) return false;
    if (key == VK_F2) {
        if (!repeat && m->active) mark_select(hwnd, s, MARK_REGION);
        return false;
    }
    if (ctrl && key == VK_TAB) return false;
    unsigned action = ctrl && key == 'E'   ? SHOT_EDIT
                      : ctrl && key == 'O' ? SHOT_OCR
                      : ctrl && key == 'P' ? SHOT_PIN
                      : ctrl && key == 'S' ? SHOT_SAVE
                      : key == 'Q'         ? SHOT_QR
                      : key == VK_APPS     ? SHOT_QUICK
                                           : 0;
    if (action) {
        if (!repeat) {
            if (m->active) mark_select(hwnd, s, MARK_REGION);
            s->action = s->action == action ? SHOT_NORMAL : action;
            if (s->fixed)
                shot_finish(hwnd, s, &s->region);
            else {
                mark_tip_clear(hwnd, s);
                mark_tip(hwnd, s, m->bar, shot_hint_title(s), NULL);
                InvalidateRect(hwnd, NULL, FALSE);
            }
        }
        return true;
    }
    if (ctrl &&
        (key == 'Z' || key == 'Y' || key == 'V' || key == 'C' || key == 'X' || key == 'D' || (shift && key == 'F'))) {
        if (!repeat) mark_key(hwnd, s, (int)key, true, shift);
        return true;
    }
    if (key == VK_DELETE && !m->active && !shift) return false;
    if (key == VK_DELETE || (m->active && key >= VK_PRIOR && key <= VK_DOWN)) {
        mark_key(hwnd, s, (int)key, ctrl, shift);
        return true;
    }
    if (m->active) return true;
    return ctrl && key != 'Z' && key != VK_CONTROL && !(key >= VK_LEFT && key <= VK_DOWN);
}

static bool mark_dispatch(HWND hwnd, Screenshot *s, UINT msg, WPARAM wp, LPARAM lp, POINT p) {
    ShotMarkup *m = &s->mark;
    if (m->busy) {
        // An owned file dialog can synchronously deactivate, disable and
        // repaint the selector. Never re-enter the Rust document mid-call.
        return msg == WM_ACTIVATE || msg == WM_CANCELMODE || msg == WM_CAPTURECHANGED ||
               (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) || (msg >= WM_KEYFIRST && msg <= WM_KEYLAST);
    }
    if (msg == MARK_COMMIT) {
        mark_end_input(hwnd, s, wp);
        return true;
    }
    if (msg == WM_TIMER && wp == MARK_TIP_TIMER) {
        mark_tooltip(hwnd, s);
        return true;
    }
    if (msg == WM_TIMER && wp == MARK_LIGHT_TIMER) {
        if (!m->light_start || m->hidden || GetTickCount64() - m->light_start >= MARK_LIGHT_MS) {
            m->light_start = 0;
            KillTimer(hwnd, MARK_LIGHT_TIMER);
        }
        if (!m->hidden) InvalidateRect(hwnd, &m->bar, FALSE);
        return true;
    }
    if (msg == WM_KEYDOWN) return mark_keyboard(hwnd, s, wp, lp);
    if (msg == WM_SYSKEYDOWN && wp != VK_F4) return true;
    if (msg == WM_SETCURSOR) {
        if ((HWND)wp != hwnd) return false;
        if (m->hot == MARK_OUTSIDE && mark_grips(m)) {
            static const LPCWSTR cursors[] = {IDC_SIZENWSE, IDC_SIZENS,   IDC_SIZENESW, IDC_SIZEWE,
                                              IDC_SIZEWE,   IDC_SIZENESW, IDC_SIZENS,   IDC_SIZENWSE};
            for (unsigned i = 0; i < m->info.grip_count; ++i) {
                POINT at = m->info.grips[i];
                if (abs(at.x - s->pointer.x) <= 6 && abs(at.y - s->pointer.y) <= 6) {
                    SetCursor(LoadCursorW(NULL, m->info.grip_count == 2 ? IDC_SIZEALL : cursors[i]));
                    return true;
                }
            }
        }
        if (m->hot != MARK_OUTSIDE || m->moving || m->active) {
            LPCWSTR cursor = m->hot == MARK_HANDLE || m->moving                    ? IDC_SIZEALL
                             : m->hot >= 0                                         ? IDC_HAND
                             : m->active == MARK_SELECT                            ? IDC_ARROW
                             : m->active == MARK_TEXT || m->active == MARK_BALLOON ? IDC_IBEAM
                                                                                   : IDC_CROSS;
            SetCursor(LoadCursorW(NULL, cursor));
            return true;
        }
        return false;
    }
    if (msg == WM_CAPTURECHANGED && m->held) {
        mark_abort(hwnd, s);
        return true;
    }
    if (msg < WM_MOUSEFIRST || msg > WM_MOUSELAST) return false;
    if (m->input) {
        if (msg == WM_RBUTTONDOWN) {
            mark_end_input(hwnd, s, VK_ESCAPE);
            m->ignore_right = true;
            return true;
        }
        if (msg != WM_LBUTTONDOWN) return true;
        mark_end_input(hwnd, s, VK_RETURN);
        if (s->closing || mark_hit(m, p) == MARK_OUTSIDE) return true;
    }
    if (msg == WM_RBUTTONDOWN) {
        m->ignore_right = m->held || s->pressed || s->grip;
        if (m->ignore_right) mark_abort(hwnd, s);
        return true;
    }
    if (msg == WM_RBUTTONUP) {
        if (m->ignore_right) {
            m->ignore_right = false;
            return true;
        }
        if (mark_hit(m, p) != MARK_OUTSIDE) return true;
        if (!m->active && s->fixed && PtInRect(&s->region, p)) {
            s->fixed = false;
            InvalidateRect(hwnd, NULL, FALSE);
        } else if (!m->session || !mark_send(hwnd, s, MARK_REMOVE, p.x, p.y, 0, NULL))
            shot_finish(hwnd, s, NULL);
        return true;
    }
    if (s->pressed || s->grip || s->zoomed) return false;
    if (msg == WM_MBUTTONUP && !m->held) {
        mark_select(hwnd, s, m->active ? MARK_REGION : m->last);
        return true;
    }
    if (msg == WM_XBUTTONUP && !m->held) {
        mark_screen(hwnd, s, GET_XBUTTON_WPARAM(wp) == XBUTTON2);
        return true;
    }
    if (msg == WM_MOUSEWHEEL) {
        p = (POINT){(short)LOWORD(lp) - s->x, (short)HIWORD(lp) - s->y};
        int hit = mark_hit(m, p);
        if (m->held) return true;
        if (hit == MARK_OUTSIDE) return m->active != 0;
        m->wheel += GET_WHEEL_DELTA_WPARAM(wp);
        int steps = m->wheel / WHEEL_DELTA;
        m->wheel %= WHEEL_DELTA;
        if (steps && (wp & MK_CONTROL) && PtInRect(&m->bar, p)) {
            m->size = shot_clamp(m->size + 4 * steps, 16, 96);
            mark_layout(s, m->monitor, (POINT){m->bar.left, m->bar.top}, !m->locked);
            mark_position(s, true);
            mark_options(s);
            mark_hot(hwnd, s, mark_hit(m, p));
            InvalidateRect(hwnd, NULL, FALSE);
        } else if (steps)
            mark_control_click(hwnd, s, hit, steps);
        return true;
    }
    if (msg != WM_MOUSEMOVE && msg != WM_LBUTTONDOWN && msg != WM_LBUTTONDBLCLK && msg != WM_LBUTTONUP) return false;
    if (!m->locked && !m->held && !PtInRect(&m->monitor, p)) {
        POINT prev = s->pointer;
        s->pointer = p;
        RECT monitor = shot_monitor(s);
        s->pointer = prev;
        if (!EqualRect(&monitor, &m->monitor)) {
            mark_layout(s, monitor, (POINT){0}, true);
            mark_options(s);
            mark_tip_clear(hwnd, s);
            InvalidateRect(hwnd, NULL, FALSE);
        }
    }
    unsigned flags = (wp & MK_CONTROL ? 1u : 0) | (wp & MK_SHIFT ? 2u : 0);
    if (m->held) {
        s->pointer = p;
        if (m->moving) {
            mark_layout(s, shot_monitor(s), (POINT){p.x - m->offset.x, p.y - m->offset.y}, false);
            mark_options(s);
            InvalidateRect(hwnd, NULL, FALSE);
        } else if (m->info.drawing) {
            mark_send(hwnd, s, msg == WM_LBUTTONUP ? MARK_UP : MARK_MOVE, p.x, p.y, flags, NULL);
        }
        if (msg == WM_LBUTTONUP && !s->closing) {
            if (m->moving) mark_position(s, true);
            int down = m->down;
            mark_release_mouse(hwnd, m);
            int hit = mark_hit(m, p);
            mark_hot(hwnd, s, hit);
            if (down == hit && hit >= 0 && hit < MARK_UNDO)
                mark_select(hwnd, s, hit);
            else if (down == hit && hit >= MARK_OPTIONS)
                mark_control_click(hwnd, s, hit, 0);
            if (down != MARK_OUTSIDE) {
                mark_invalidate(hwnd, s, m->bar);
                mark_invalidate(hwnd, s, m->options);
            }
            if (m->info.edit) mark_begin_input(hwnd, s);
        }
        return true;
    }
    int hit = mark_hit(m, p);
    if (hit == MARK_OUTSIDE && m->hot != MARK_OUTSIDE) mark_hot(hwnd, s, hit);
    if (hit == MARK_OUTSIDE && !m->active) return false;
    s->pointer = p;
    mark_hot(hwnd, s, hit);
    if (msg == WM_MOUSEMOVE || msg == WM_LBUTTONUP) return true;
    mark_tip_clear(hwnd, s);
    if (s->help != SHOT_QUIET) {
        s->help = SHOT_QUIET;
        InvalidateRect(hwnd, NULL, FALSE);
    }
    if (msg == WM_LBUTTONDBLCLK && hit == MARK_HANDLE) {
        m->locked = false;
        mark_layout(s, shot_monitor(s), (POINT){0}, true);
        mark_position(s, true);
        mark_options(s);
        InvalidateRect(hwnd, NULL, FALSE);
        return true;
    }
    if (hit == MARK_OUTSIDE) {
        if (msg == WM_LBUTTONDBLCLK && mark_send(hwnd, s, MARK_EDIT, p.x, p.y, flags, NULL)) {
            mark_begin_input(hwnd, s);
            return true;
        }
        mark_send(hwnd, s, MARK_DOWN, p.x, p.y, flags, NULL);
        if (s->closing) return true;
        if (!m->info.drawing) {
            if (m->active == MARK_CLONE && m->info.clone_ready)
                mark_tip(hwnd, s, m->tools[MARK_CLONE], tr_editor_status_clone_destination(s->ui.lang), NULL);
            return true;
        }
    } else if (hit == MARK_HANDLE) {
        m->offset = (POINT){p.x - m->bar.left, p.y - m->bar.top};
        m->moving = m->locked = true;
    }
    m->down = hit;
    m->held = true;
    SetCapture(hwnd);
    if (hit != MARK_OUTSIDE) {
        mark_invalidate(hwnd, s, m->bar);
        mark_invalidate(hwnd, s, m->options);
    }
    return true;
}
