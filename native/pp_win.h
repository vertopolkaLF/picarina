#ifndef PP_WIN_H
#define PP_WIN_H

#include <stdint.h>
#include "localized.h"
#include <stddef.h>

int32_t pp_win_inherited_lang(void);
int32_t pp_win_system_ru(void);
int32_t pp_win_set_ui_lang(int32_t ru);

typedef int32_t (*OcrEmit)(void *, uint32_t, const float *, const uint16_t *, size_t);
int32_t pp_viewer_qr(const uint8_t *gray, uint32_t w, uint32_t h, uint16_t *out, size_t capacity);
int32_t pp_viewer_ocr(const uint8_t *gray, uint32_t w, uint32_t h, void *ctx, OcrEmit emit);

#ifdef __cplusplus
extern "C" {
#endif

// Event kinds returned in meta[0] by pp_win_poll_event.
#define PP_EV_NONE               0u
#define PP_EV_TRAY_PASTE_PNG     2u
#define PP_EV_TRAY_CHECK_UPDATES 3u
#define PP_EV_TRAY_EXIT          4u
#define PP_EV_HOTKEY_FIRED       5u
#define PP_EV_IPC_COMMAND        6u
#define PP_EV_RECORD_LIVE        7u
#define PP_EV_RECORD_CAPTURED    8u
#define PP_EV_RECORD_CANCELLED   9u
#define PP_EV_TRAY_CLICK        10u
#define PP_EV_IMAGE_DROP        11u
#define PP_EV_CHOOSER_KEY       12u
#define PP_EV_TRAY_REGION       13u
#define PP_EV_TRAY_DESKTOP      14u
#define PP_EV_SCREENSHOT        15u
#define PP_EV_SHOT_CANCELLED    16u
#define PP_EV_SHOT_FAILED       17u
#define PP_EV_TRAY_CAPTURE_SETTINGS 18u

// Clipboard kinds written to out_kind[0] by pp_win_clipboard_read.
#define PP_CLIP_EMPTY 0
#define PP_CLIP_PNG   1
#define PP_CLIP_BMP   2
#define PP_CLIP_SVG   3
#define PP_CLIP_FILE  4
#define PP_MAX_CLIP_BYTES (256u * 1024u * 1024u)

// Known directories for pp_win_get_known_dir.
#define PP_DIR_APPDATA   0
#define PP_DIR_DOWNLOADS 1
#define PP_DIR_TEMP      2

int32_t pp_win_try_become_primary(void);
int32_t pp_win_viewer_registration(int32_t action);
int32_t pp_win_view_file(const uint8_t *path, size_t len);
void pp_win_viewer_options(int32_t sort_by, int32_t descending, int32_t wrap, int32_t wheel_browse,
                           int32_t fullscreen, int32_t actual_size, int32_t keep_zoom, int32_t explorer_order,
                           int32_t watch_folder, int32_t preload, int32_t hide_controls);
void pp_win_viewer_theme(const uint32_t *theme, size_t count, const uint8_t *fonts, size_t fonts_len);
int32_t pp_win_gallery_init(void);
void pp_win_gallery_stop(void);
void pp_win_gallery_close(void);
int32_t pp_win_gallery_next(uint8_t *path, size_t cap);
void pp_win_gallery_supply(const uint8_t *rgba, size_t size, uint32_t w, uint32_t h, const uint8_t *label, size_t len);
int32_t pp_win_view_pixels(const uint8_t *path, size_t len, uint8_t *rgba, size_t size,
                           uint32_t w, uint32_t h, const uint8_t *label, size_t label_len);
uint32_t pp_win_drag_count(int32_t enabled);
int64_t pp_win_convert(uint32_t format, uint32_t quality, const uint8_t *bytes, size_t len, uint32_t *dims, size_t count);
int32_t pp_win_take_pixels(uint8_t *bytes, size_t len);
int32_t pp_win_update_control(int32_t action, const uint8_t *version, size_t len, uint8_t *result, size_t cap);
int32_t pp_win_send_ipc(const uint8_t *msg, size_t len);
int32_t pp_win_init(void);
int32_t pp_win_shutdown(void);
int32_t pp_win_attach_session(uint64_t handle);
int32_t pp_win_save_session(const uint8_t *data, size_t len);
int64_t pp_win_load_session(uint8_t *data, size_t cap);
int32_t pp_win_save_image(uint32_t slot, const uint8_t *src, size_t len);
int32_t pp_win_load_image(uint32_t slot, uint8_t *dst, size_t len);
int32_t pp_win_run_session(void);
int32_t pp_win_wait_event(uint32_t timeout);
void pp_win_end_local_ui(void);
int32_t pp_win_session_update(int32_t action, const uint8_t *version, size_t len, uint8_t *result, size_t cap);

int32_t pp_win_set_hotkeys(const uint8_t *packed, size_t len, uint32_t count);
int32_t pp_win_set_tray_clicks(uint32_t mask);
int32_t pp_win_set_recording(int32_t enabled);
int64_t pp_win_poll_event(uint64_t *meta, size_t meta_cap, uint8_t *buf, size_t buf_cap);

int64_t pp_win_clipboard_read(int32_t *out_kind, size_t kind_cap, uint8_t *buf, size_t buf_cap);
int32_t pp_win_clipboard_write_file(const uint8_t *path_utf8, size_t path_len);
int64_t pp_win_studio_menu_data(int32_t tray, uint8_t *buf, size_t cap);
int32_t pp_win_studio_for_window(uint32_t task, uint64_t foreground);
int32_t pp_win_tray_monitor_area(int32_t px, int32_t py, int32_t use_cursor, int32_t *out, size_t cap);
uint64_t pp_win_setup_tray_menu(const uint8_t *title, size_t len, uint32_t width, uint32_t radius, uint32_t inset);
int32_t pp_win_reveal_tray_menu(uint64_t handle);
uint32_t pp_win_tray_menu_state(uint64_t handle);
void pp_win_close_tray_menu(uint64_t handle, uint64_t restore_foreground);
int32_t pp_win_studio(uint32_t task);
int64_t pp_win_studio_ui(const uint8_t *key, size_t len, uint32_t op, uint64_t window, uint8_t *buf, size_t cap);
int32_t pp_win_shot_card(uint64_t id, uint32_t action);
int32_t pp_win_tool_worker(void);
int32_t pp_win_studio_cli(const uint8_t *key, size_t len, const uint8_t *path, size_t path_len);
int32_t pp_win_grab(int32_t mode, const uint32_t *theme, size_t count, const uint8_t *icon, size_t icon_len,
                    const uint8_t *fonts, size_t fonts_len);
int32_t pp_win_screenshot(int32_t desktop, const uint32_t *theme, size_t count,
    const uint8_t *icon, size_t icon_len, const uint8_t *fonts, size_t fonts_len);
int32_t pp_win_capture_tool(uint32_t task, const uint32_t *theme, size_t count,
    const uint8_t *icon, size_t icon_len, const uint8_t *fonts, size_t fonts_len);
void pp_win_prepare_capture(const uint32_t *theme, size_t count,
    const uint8_t *icon, size_t icon_len, const uint8_t *fonts, size_t fonts_len);
void pp_win_release_capture(void);

int32_t pp_win_wait_keys_released(uint32_t timeout_ms);
int32_t pp_win_send_ctrl_v(void);

int32_t pp_win_get_autostart(void);
int32_t pp_win_configure_menu(int32_t mode, uint32_t mask, const uint8_t *names, size_t len);
int32_t pp_win_explorer_menu(int32_t mode);
int32_t pp_win_previews(int32_t group, int32_t mode);
int32_t pp_win_refresh_thumbnails(int32_t group);
int32_t pp_win_set_autostart(int32_t enabled);
int64_t pp_win_get_known_dir(int32_t which, uint8_t *buf, size_t buf_cap);
int32_t pp_win_get_work_area(int32_t *xywh_dpi, size_t cap);
uint32_t pp_win_get_win_build(void);
int32_t pp_win_focus_window_by_title(const uint8_t *title_utf8, size_t title_len);
uint64_t pp_win_setup_card(const uint8_t *title, size_t len, uint32_t width, uint32_t radius, uint32_t inset);
uint64_t pp_win_overlay_window(const uint8_t *title, size_t len, uint32_t mode, int32_t top, int32_t smooth);
void pp_win_record_frame(uint64_t handle, uint64_t target, int32_t x, int32_t y, int32_t w, int32_t h, int32_t status);
int32_t pp_win_overlay_state(uint64_t handle, int32_t *info, size_t count);
void pp_win_reveal_card(uint64_t handle);
uint32_t pp_win_card_input(uint64_t handle);
int32_t pp_win_card_file(uint64_t handle, const uint8_t *path, size_t len);
uint64_t pp_win_foreground(void);
int32_t pp_win_card_focus(const uint8_t *title, size_t len, uint64_t target, int32_t activate);
int32_t pp_win_chooser_keys(uint64_t handle, int32_t enabled);
int32_t pp_win_tool_fullscreen(uint64_t handle, int32_t full);
int32_t pp_win_canvas_modifiers(uint64_t handle);
uint64_t pp_win_tool_window(const uint8_t *title, size_t len, uint32_t scale, int32_t drop, uint64_t owner);
int64_t pp_win_tool_drop(uint64_t handle, uint8_t *dst, size_t cap);
int32_t pp_win_setup_frameless(const uint8_t *title_utf8, size_t title_len);
uint64_t pp_win_take_edit_menu(int32_t *point, size_t count);
int32_t pp_win_show_edit_menu(uint64_t owner, int32_t selected);
void pp_win_set_drag_regions(float bottom, const float *buttons, size_t len);
int32_t pp_win_start_drag(const uint8_t *title_utf8, size_t title_len);
int32_t pp_win_minimize(const uint8_t *title_utf8, size_t title_len);
int32_t pp_win_toggle_maximize(const uint8_t *title_utf8, size_t title_len);
int32_t pp_win_is_maximized(const uint8_t *title_utf8, size_t title_len);
int32_t pp_win_get_settings_client_size(int32_t *wh, size_t cap);
int64_t pp_win_capture_config(int32_t save, const uint8_t *data, size_t len);
int32_t pp_win_capture_links(int32_t mode);
int32_t pp_win_capture_color(uint32_t rgb);
int64_t pp_win_capture_audio(uint8_t *result, size_t cap);
int64_t pp_win_capture_example(const uint8_t *pattern, size_t len, uint8_t *result, size_t cap);
int32_t pp_win_settings_motion(void);
uint32_t pp_win_upload_wave(uint64_t host, uint32_t image, uint32_t w, uint32_t h,
                            float scale, float sidebar, float margin, uint32_t phase, float nav_y);
int32_t pp_win_background(uint8_t *rgba, size_t cap, uint32_t width, uint32_t height,
                          float scale, float sidebar, float margin, uint32_t phase_ms, float nav_y);
int32_t pp_win_set_settings_window_size(int32_t w, int32_t h);
int32_t pp_win_sync_settings_client_size(void);
int64_t pp_win_get_app_icon_rgba(uint8_t *buf, size_t buf_cap);

int64_t pp_win_open_file_dialog(int32_t filter_kind, uint8_t *buf, size_t buf_cap);
int64_t pp_win_choose_folder(const uint8_t *initial, size_t len, uint8_t *buf, size_t cap);
int32_t pp_win_write_new(const uint8_t *path, size_t len, const uint8_t *data, size_t size);
int64_t pp_win_save_file_dialog(
    const uint8_t *default_name,
    size_t default_len,
    uint8_t *buf,
    size_t buf_cap
);
int32_t pp_win_open_url(const uint8_t *url_utf8, size_t url_len);
int32_t pp_win_rename_file(
    const uint8_t *old_utf8,
    size_t old_len,
    const uint8_t *new_utf8,
    size_t new_len
);
uint64_t pp_win_unix_secs(void);
void pp_win_sleep_ms(uint32_t ms);
int64_t pp_win_get_exe_dir(uint8_t *buf, size_t buf_cap);
int64_t pp_win_get_cwd(uint8_t *buf, size_t buf_cap);

#ifdef __cplusplus
}
#endif

#endif // PP_WIN_H
