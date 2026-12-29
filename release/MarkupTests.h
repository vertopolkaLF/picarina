#pragma once

// The isolated shot harness substitutes screen reads and clipboard writes.
// This suite additionally loads the actual Studio DLL next to the harness.
static void mark_test_key(HWND hwnd, int key, bool ctrl, bool shift) {
    test_ctrl = ctrl;
    test_shift = shift;
    if (ctrl) SendMessageW(hwnd, WM_KEYDOWN, VK_CONTROL, 0);
    SendMessageW(hwnd, WM_KEYDOWN, key, 0);
    SendMessageW(hwnd, WM_KEYUP, key, 0);
    test_ctrl = test_shift = false;
    if (ctrl) SendMessageW(hwnd, WM_KEYUP, VK_CONTROL, 0);
}

static void mark_test_drag(HWND hwnd, int x, int y, int u, int v) {
    SendMessageW(hwnd, WM_MOUSEMOVE, 0, MAKELPARAM(x, y));
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
    SendMessageW(hwnd, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM((x + u) / 2, (y + v) / 2));
    SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(u, v));
}

static void mark_test_click(HWND hwnd, RECT r) {
    int x = (r.left + r.right) / 2, y = (r.top + r.bottom) / 2;
    mark_test_drag(hwnd, x, y, x, y);
}

static int test_markup(void) {
    wchar_t temp[MAX_PATH];
    CHECK(GetTempPathW(ARRAYSIZE(temp), temp) && GetTempFileNameW(temp, L"pic", 0, test_ini));
    CHECK(SetEnvironmentVariableW(L"LOCALAPPDATA", test_ini)); // No real user preferences.
    CHECK(capture(0));
    HWND hwnd = shot_active;
    Screenshot *s = (Screenshot *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    CHECK(s && s->mark.buttons && !s->mark.session && s->help == SHOT_QUIET);
    ShotMarkup *m = &s->mark;
    CHECK(m->active == MARK_REGION && !m->hidden && m->size == 36);
    // The largest setting should wrap evenly and retain every hit target.
    CHECK(markup_large_icon && markup_large_icon(MARK_ERASE, 96));
    RECT monitor = m->monitor;
    m->size = 96;
    int unit = s->ui.unit;
    mark_layout(s, (RECT){0, 0, 164 * unit, 96 * unit}, (POINT){0}, true);
    CHECK(m->tools[0].top == m->tools[9].top && m->tools[9].top < m->tools[10].top);
    CHECK(m->tools[0].left == m->tools[10].left && m->tools[9].right == m->tools[19].right);
    for (int i = 0; i < MARK_UNDO; ++i)
        CHECK(mark_hit(m, (POINT){m->tools[i].left + 2, m->tools[i].top + 2}) == i);
    m->size = 36;
    mark_layout(s, monitor, (POINT){0}, true);
    UpdateWindow(hwnd);
    CHECK(s->ui.toolbar.stamp && s->ui.toolbar.image.pixels);
    // PP_SHOT_TEST has no Blood host. The fallback still needs a blue
    // face, a bright SVG and a visible transition from top to bottom.
    RECT selected = mark_local(m->tools[0], m->bar, s->ui.toolbar.pad);
    int accent = 0, ink = 0, stride = s->ui.toolbar.w + 2 * s->ui.toolbar.pad;
    for (int j = selected.top; j < selected.bottom; ++j)
        for (int i = selected.left; i < selected.right; ++i) {
            uint32_t color = s->ui.toolbar.image.pixels[j * stride + i];
            accent += (color & 255) > (color >> 16 & 255) + 90;
            ink += color == 0xffffffffu;
        }
    CHECK(accent > 16 && ink > 1);
    int middle = (selected.left + selected.right) / 2;
    int edge = (selected.bottom - selected.top) / 5;
    CHECK(s->ui.toolbar.image.pixels[(selected.top + edge) * stride + middle] !=
          s->ui.toolbar.image.pixels[(selected.bottom - edge) * stride + middle]);
    RECT original = m->bar;
    const char *keys = "\tVRELAFTONIDJKHWBPMS";
    CHECK(strlen(keys) == MARK_UNDO);
    for (int i = 0; i < MARK_UNDO; ++i) {
        const MarkButton *b = &m->buttons[i];
        CHECK(b->key == (uint32_t)keys[i] && b->label[0]);
        CHECK(PtInRect(&m->bar, (POINT){m->tools[i].left, m->tools[i].top}));
        mark_test_key(hwnd, keys[i], false, false);
        CHECK(m->active == i && !s->pressed && !s->action);
        if (b->numpad) {
            mark_test_key(hwnd, VK_TAB, false, false);
            mark_test_key(hwnd, b->numpad, false, false);
            CHECK(m->active == i);
        }
        mark_test_key(hwnd, VK_TAB, false, false);
        mark_test_click(hwnd, m->tools[i]);
        CHECK(m->active == i && !m->held && !s->pressed && !copied);
    }
    mark_test_key(hwnd, 'X', false, false);
    CHECK(m->active == MARK_CLONE);
    mark_test_key(hwnd, 'A', false, false);
    CHECK(m->active == MARK_ARROW);
    SendMessageW(hwnd, WM_MBUTTONUP, 0, 0);
    CHECK(m->active == MARK_REGION && !copied);
    SendMessageW(hwnd, WM_MBUTTONUP, 0, 0);
    CHECK(m->active == MARK_ARROW);
    mark_test_key(hwnd, 'H', true, false);
    CHECK(m->hidden && !s->precise && mark_hit(m, (POINT){original.left, original.top}) == MARK_OUTSIDE);
    mark_test_key(hwnd, 'H', true, false);
    CHECK(!m->hidden && m->count > 0);
    int gx = m->grip.left + 3, gy = m->grip.top + 4;
    mark_test_drag(hwnd, gx, gy, gx - 30, gy + 55);
    CHECK(m->locked && m->bar.left == original.left - 30 && m->bar.top == original.top + 55);
    SendMessageW(hwnd, WM_LBUTTONDBLCLK, MK_LBUTTON, MAKELPARAM(m->grip.left + 3, m->grip.top + 4));
    CHECK(!m->locked && EqualRect(&m->bar, &original));
    SendMessageW(hwnd, WM_MOUSEWHEEL, MAKEWPARAM(MK_CONTROL, WHEEL_DELTA),
                 MAKELPARAM(s->x + m->bar.left + 12, s->y + m->bar.top + 12));
    CHECK(m->size == 40);
    mark_test_key(hwnd, 'R', false, false);
    mark_test_drag(hwnd, 250, 210, 530, 380);
    CHECK(m->info.selected == MARK_RECT && m->info.grip_count == 8 && m->info.can_undo);
    CHECK((s->original.pixels[210 * s->w + 320] & 0xffffff) == 0xff535f);
    CHECK(m->controls[3].value == 0x3ad98b);
    mark_test_click(hwnd, m->controls[3].rect);
    CHECK((s->original.pixels[210 * s->w + 320] & 0xffffff) == 0x3ad98b);
    mark_test_key(hwnd, 'Z', true, false);
    CHECK(!s->zoomed && (s->original.pixels[210 * s->w + 320] & 0xffffff) == 0xff535f);
    mark_test_key(hwnd, 'Z', true, true);
    CHECK((s->original.pixels[210 * s->w + 320] & 0xffffff) == 0x3ad98b);
    mark_test_key(hwnd, 'V', false, false);
    mark_test_drag(hwnd, 320, 210, 320, 240);
    CHECK(m->info.bounds.top == 240 && m->info.bounds.bottom == 410);
    mark_test_drag(hwnd, 530, 410, 560, 440);
    CHECK(m->info.bounds.right == 560 && m->info.bounds.bottom == 440);
    mark_test_key(hwnd, VK_RIGHT, false, true);
    CHECK(m->info.bounds.left == 260);
    mark_test_key(hwnd, 'D', true, false);
    CHECK(m->info.bounds.left == 272);
    mark_test_key(hwnd, VK_DELETE, false, false);
    CHECK(!m->info.selected);
    mark_test_key(hwnd, 'T', false, false);
    mark_test_drag(hwnd, 315, 315, 315, 315);
    CHECK(m->input && IsWindow(m->input));
    SetWindowTextW(m->input, L"Test");
    SendMessageW(m->input, WM_KEYDOWN, VK_ESCAPE, 1);
    CHECK(!m->input && !m->info.selected && IsWindow(hwnd));
    mark_test_drag(hwnd, 315, 315, 315, 315);
    CHECK(m->input);
    SetWindowTextW(m->input, L"Test");
    SendMessageW(m->input, WM_KEYDOWN, VK_RETURN, 1);
    CHECK(!m->input && m->info.selected == MARK_TEXT && IsWindow(hwnd));
    mark_test_key(hwnd, 'V', false, false);
    SendMessageW(hwnd, WM_LBUTTONDBLCLK, MK_LBUTTON, MAKELPARAM(335, 326));
    CHECK(m->input && GetWindowTextLengthW(m->input) == 4);
    SendMessageW(m->input, WM_KEYDOWN, VK_ESCAPE, 1);
    mark_test_key(hwnd, 'F', false, false);
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(100, 160));
    SendMessageW(hwnd, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(200, 160));
    CHECK(m->info.drawing && m->held && s->original.pixels[160 * s->w + 142]);
    SendMessageW(hwnd, WM_RBUTTONDOWN, MK_RBUTTON, MAKELPARAM(200, 160));
    SendMessageW(hwnd, WM_RBUTTONUP, 0, MAKELPARAM(200, 160));
    SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(200, 160));
    CHECK(!m->info.drawing && !m->held && !(s->original.pixels[160 * s->w + 142] & 0xffffff));
    mark_test_key(hwnd, 'S', false, false);
    mark_test_drag(hwnd, 130, 240, 130, 240);
    CHECK(!m->info.selected && (s->original.pixels[240 * s->w + 320] & 0xffffff) == 0x3ad98b);
    mark_test_key(hwnd, 'A', false, false);
    SendMessageW(hwnd, WM_RBUTTONDOWN, MK_RBUTTON, MAKELPARAM(320, 240));
    SendMessageW(hwnd, WM_RBUTTONUP, 0, MAKELPARAM(320, 240));
    CHECK(IsWindow(hwnd) && !(s->original.pixels[240 * s->w + 320] & 0xffffff));
    mark_test_key(hwnd, 'Z', true, false);
    CHECK((s->original.pixels[240 * s->w + 320] & 0xffffff) == 0x3ad98b);
    m->failed = true;
    mark_test_key(hwnd, 'V', false, false);
    CHECK(m->failed);
    mark_test_key(hwnd, VK_SPACE, false, false);
    CHECK(!copied && IsWindow(hwnd));
    mark_test_key(hwnd, 'Y', true, false);
    CHECK(!m->failed);
    mark_test_key(hwnd, 'Z', true, false);
    mark_test_key(hwnd, VK_TAB, false, false);
    mark_test_key(hwnd, VK_F2, false, false);
    mark_test_drag(hwnd, 300, 225, 380, 285);
    CHECK(s->fixed && !copied && s->help == SHOT_QUIET);
    mark_test_key(hwnd, 'N', false, false);
    mark_test_drag(hwnd, 360, 265, 360, 265);
    CHECK(s->fixed && m->info.selected == MARK_STEP);
    mark_test_key(hwnd, VK_TAB, false, false);
    mark_test_key(hwnd, VK_RETURN, false, false);
    CHECK(!IsWindow(hwnd) && copied && shot_result.width == 80 && shot_result.height == 60);
    BITMAPINFOHEADER *header = GlobalLock(copied);
    CHECK(header && header->biWidth == 80 && header->biHeight == 60);
    const uint32_t *pixels = (uint32_t *)(header + 1);
    CHECK(pixels[(59 - 15) * 80 + 25] == 0xff3ad98b);
    CHECK(pixels[59 * 80] == 0xff000000); // No selection outline in the DIB.
    CHECK(shot_cards && (shot_cards->pixels[15 * 80 + 25] & 0xffffff) == 0x3ad98b);
    CHECK(!memcmp(shot_result.rgba + 4 * (15 * 80 + 25), (uint8_t[]){0x3a, 0xd9, 0x8b, 255}, 4));
    GlobalUnlock(copied);
    copied = GlobalFree(copied);
    shot_card_drop(&shot_cards);
    uint64_t meta[5];
    uint8_t preview[SHOT_PREVIEW * SHOT_PREVIEW * 4];
    CHECK(shot_poll(meta, preview, sizeof(preview)) > 0);

    // Region drags may cross the toolbar. Never route their release as
    // a button click, and never publish any toolbar pixels to --grab.
    HANDLE reader;
    CHECK(CreatePipe(&reader, &shot_pipe, NULL, 4096));
    shot_sent = false;
    CHECK(capture(0));
    hwnd = shot_active;
    s = (Screenshot *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    m = &s->mark;
    CHECK(m->size == 40 && !m->session && !m->active);
    int x = m->bar.left - 4, y = m->bar.top + 12;
    mark_test_drag(hwnd, x, y, x + 70, y + 4);
    CHECK(!IsWindow(hwnd) && shot_sent && !copied);
    CloseHandle(shot_pipe);
    shot_pipe = NULL;
    int32_t packet[5 + 70 * 4] = {0};
    DWORD got;
    CHECK(ReadFile(reader, packet, sizeof(packet), &got, NULL) && got == sizeof(packet));
    CHECK(packet[2] == 70 && packet[3] == 4 && packet[4] == SHOT_NORMAL);
    for (size_t i = 5; i < ARRAYSIZE(packet); ++i) CHECK(!(packet[i] & 0xffffff));
    CloseHandle(reader);
    CHECK(shot_poll(meta, NULL, 0) == 0 && meta[0] == PP_EV_SHOT_CANCELLED);

    // Explicit copy must bypass the chosen Save action, and apply exactly
    // the fixed crop. No worker is launched by the test.
    CHECK(capture(0));
    hwnd = shot_active;
    s = (Screenshot *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    mark_test_key(hwnd, 'S', true, false);
    CHECK(s->action == SHOT_SAVE);
    mark_test_key(hwnd, VK_F2, false, false);
    mark_test_drag(hwnd, 110, 250, 155, 280);
    // A background-dependent layer uses the document clipboard only.
    // Ctrl+Shift+C must not finalize a capture or expose the original.
    mark_test_key(hwnd, 'B', false, false);
    mark_test_drag(hwnd, 116, 255, 129, 265);
    CHECK(m->info.selected == MARK_BLUR);
    mark_test_key(hwnd, 'C', true, true);
    CHECK(IsWindow(hwnd) && !copied && s->fixed && !m->copy_only);
    mark_test_key(hwnd, 'V', true, false);
    CHECK(m->info.selected == MARK_BLUR && m->info.bounds.left == 128);
    mark_test_key(hwnd, 'N', false, false);
    mark_test_drag(hwnd, 130, 265, 130, 265);
    CHECK(m->info.selected == MARK_STEP);
    mark_test_key(hwnd, 'C', true, false);
    CHECK(copied && !IsWindow(hwnd) && shot_result.width == 45 && shot_result.height == 30);
    CHECK(shot_poll(meta, preview, sizeof(preview)) > 0 && meta[0] == PP_EV_SCREENSHOT);
    copied = GlobalFree(copied);
    shot_card_drop(&shot_cards);
    CHECK(DeleteFileW(test_ini));
    test_ini[0] = 0;
    puts("Capture toolbar, shortcuts, gestures, text, undo, frame, clipboard, thumbnail and pipe passed");
    return 0;
}
