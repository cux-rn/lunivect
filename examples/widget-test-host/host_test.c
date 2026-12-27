/*
 * How a test with the host looks, and at the same time the test of the host itself.
 * SPDX-License-Identifier: MIT
 *
 * Prints one line for each check and returns 0 if all are right. Writes host_test.png into the current folder.
 */
#if defined(_MSC_VER) && !defined(_CRT_SECURE_NO_WARNINGS)
#define _CRT_SECURE_NO_WARNINGS /* fopen */
#endif
#include "host.h"

#include "lunivect/core/fs.h"
#include "lunivect/image.h"

#include <math.h>
#include <string.h>

static int g_failed;

static void check(bool ok, const char *what)
{
    printf("%s %s\n", ok ? "  ok  " : "FAILED", what);
    if (!ok) ++g_failed;
}

static void on_click(LnvUi *ui, LnvUiEvent *event, void *user)
{
    LNV_UNUSED(ui);
    if (((const LnvClickEventArgs *)event->args)->button == LNV_BUTTON_LEFT) ++*(int *)user; /* onClick comes for each button */
}

static struct {
    LnvPointerButton button;
    uint32_t scancode;
    LnvKey key;
    int cancelled;
    int repeats, ups;           /* of a key */
    uint32_t buttons;           /* in the last move */
    LnvKeyMods mods;
    float pinched;
} g_seen;

static void on_input(LnvUi *ui, LnvUiEvent *event, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(user);
    if (event->type == LNV_UI_EVENT_POINTER_DOWN) g_seen.button = event->input->u.pointer.button;
    if (event->type == LNV_UI_EVENT_POINTER_CANCEL) ++g_seen.cancelled;
    if (event->type == LNV_UI_EVENT_KEY_DOWN) {
        g_seen.key = event->input->u.key.key;
        g_seen.scancode = event->input->u.key.scancode;
        if (event->input->u.key.repeat) ++g_seen.repeats;
    }
    if (event->type == LNV_UI_EVENT_KEY_UP) ++g_seen.ups;
    if (event->type == LNV_UI_EVENT_POINTER_MOVE) {
        g_seen.buttons = event->input->u.pointer.buttons;
        g_seen.mods = event->input->u.pointer.mods;
    }
    if (event->type == LNV_UI_EVENT_PINCH) g_seen.pinched = ((const LnvPinchEventArgs *)event->args)->total_scale;
}

static float scrolled(Host *h, LnvNode view)
{
    LnvValue v;
    host_check(h, lnv_node_get(host_ui(h), view, LNV_PROP_SCROLL_OFFSET, &v), "scrollOffset");
    return v.u.vec2.y;
}

static bool is_about(float a, float b) { return fabsf(a - b) < 0.01f; }

int main(void)
{
    Host *h = host_open(400u, 300u, 1.5f, LNV_BUILTIN_THEME_LIGHT);
    LnvUi *ui = host_ui(h);
    LnvNode column, button, field, view, content;
    HostPicture before, after;
    LnvRect box, caret;
    LnvColor8 color;
    int clicks = 0;
    float y;
    uint32_t i;

    /* a button, a text field, and something to scroll */
    host_check(h, lnv_node_create(ui, LNV_WIDGET_COLUMN, &column), "Column");
    host_check(h, lnv_node_append(ui, lnv_ui_root(ui), column), "append");
    host_check(h, lnv_node_create(ui, LNV_WIDGET_BUTTON, &button), "Button");
    host_check(h, lnv_node_set_string(ui, button, LNV_PROP_TEXT, "Press"), "text");
    host_check(h, lnv_node_append(ui, column, button), "append");
    host_check(h, lnv_node_on(ui, button, LNV_UI_EVENT_CLICK, 0u, on_click, &clicks, NULL), "onClick");
    host_check(h, lnv_node_create(ui, LNV_WIDGET_TEXT_FIELD, &field), "TextField");
    host_check(h, lnv_node_append(ui, column, field), "append");
    host_check(h, lnv_node_create(ui, LNV_WIDGET_SCROLL_VIEW, &view), "ScrollView");
    host_check(h, lnv_node_set_length(ui, view, LNV_PROP_HEIGHT, lnv_length_fill(1.0f)), "height");
    host_check(h, lnv_node_append(ui, column, view), "append");
    host_check(h, lnv_node_create(ui, LNV_WIDGET_PANEL, &content), "Panel");
    host_check(h, lnv_node_set_length(ui, content, LNV_PROP_HEIGHT, lnv_length_dp(5000.0f)), "height");
    host_check(h, lnv_node_append(ui, view, content), "append");
    host_frame(h, 16u);
    host_settle(h);
    check(!host_wants_frame(h), "nothing moves by itself");

    /* pictures: the same twice, another one with the pointer over the button */
    before = host_picture(h);
    check(before.width == 600u && before.height == 450u, "the picture has scale 1.5");
    host_frame(h, 16u);
    after = host_picture(h);
    check(host_picture_diff(&before, &after, 0u, NULL) == 0u, "the same frame twice is the same picture");
    host_picture_free(&after);
    box = lnv_node_window_bounds(ui, button);
    host_mouse_move(h, box.x + 5.0f, box.y + 5.0f);
    host_frame(h, 16u);
    host_settle(h);
    after = host_picture(h);
    i = host_picture_diff(&before, &after, 0u, &caret);
    check(i > 0u && caret.x >= box.x * 1.5f && caret.y + caret.h <= (box.y + box.h) * 1.5f,
          "the pointer changes the button and nothing else");

    /* a saved picture is a PNG file with the same pixels */
    host_picture_save(h, &after, "host_test.png");
    {
        LnvImageDecodeDesc desc = lnv_image_decode_desc_default();
        LnvContext *ctx = lnv_ui_context(ui);
        const LnvAllocator *allocator = lnv_context_allocator(ctx);
        LnvImage image;
        HostPicture read;
        void *file = NULL;
        size_t size = 0u;
        host_check(h, lnv_fs_read_all(lnv_native_file_system(), "host_test.png", allocator, 1u << 24, &file, &size),
                   "read host_test.png");
        host_check(h, lnv_image_decode(ctx, file, size, &desc, &image), "decode host_test.png");
        read.width = image.width;
        read.height = image.height;
        read.pixels = image.pixels;
        check(host_picture_diff(&after, &read, 0u, NULL) == 0u, "host_test.png has the same pixels");
        lnv_image_free(&image);
        lnv_free(allocator, file, size + 1u, 1u);
    }
    host_picture_free(&before);
    host_picture_free(&after);

    /* mouse, keyboard, clipboard */
    host_click(h, box.x + 5.0f, box.y + 5.0f, 0u);
    host_frame(h, 16u);
    check(clicks == 1, "a click is a click");
    host_check(h, lnv_node_on(ui, column, LNV_UI_EVENT_POINTER_DOWN, LNV_HANDLER_HANDLED_TOO, on_input, NULL, NULL), "onPointerDown");
    host_check(h, lnv_node_on(ui, column, LNV_UI_EVENT_POINTER_CANCEL, 0u, on_input, NULL, NULL), "onPointerCancel");
    host_check(h, lnv_node_on(ui, column, LNV_UI_EVENT_KEY_DOWN, 0u, on_input, NULL, NULL), "onKeyDown");
    host_right_click(h, box.x + 5.0f, box.y + 5.0f, 0u);
    host_frame(h, 16u);
    check(g_seen.button == LNV_BUTTON_RIGHT && clicks == 1, "the right button is another one");
    {
        static int doubles; /* the handler stays */
        host_check(h, lnv_node_on(ui, column, LNV_UI_EVENT_DOUBLE_CLICK, 0u, on_click, &doubles, NULL), "onDoubleClick");
        host_click(h, box.x + 5.0f, box.y + 5.0f, 0u);
        host_mouse_down(h, box.x + 5.0f, box.y + 5.0f, 2u, 0u);
        host_mouse_up(h, box.x + 5.0f, box.y + 5.0f);
        host_frame(h, 16u);
        check(doubles == 1 && clicks == 3, "a double click is two clicks and a double click");
        clicks = 1;
    }
    host_key_at(h, (LnvKey)'&', 30u, 0u);
    host_frame(h, 16u);
    check(g_seen.key == (LnvKey)'&' && g_seen.scancode == 30u, "a key of another keyboard");
    host_check(h, lnv_node_on(ui, column, LNV_UI_EVENT_KEY_UP, 0u, on_input, NULL, NULL), "onKeyUp");
    host_check(h, lnv_node_on(ui, column, LNV_UI_EVENT_POINTER_MOVE, LNV_HANDLER_HANDLED_TOO, on_input, NULL, NULL), "onPointerMove");
    host_check(h, lnv_node_on(ui, column, LNV_UI_EVENT_PINCH, LNV_HANDLER_HANDLED_TOO, on_input, NULL, NULL), "onPinch");
    g_seen.ups = 0;
    host_key_down(h, (LnvKey)'q', 0u);
    host_frame(h, 16u);
    check(g_seen.key == (LnvKey)'q' && g_seen.repeats == 0 && g_seen.ups == 0, "a key goes down");
    host_key_down(h, (LnvKey)'q', 0u);
    host_frame(h, 16u);
    check(g_seen.repeats == 1 && g_seen.ups == 0, "it is held, and the keyboard repeats it");
    host_key_up(h, (LnvKey)'q', 0u);
    host_key_down(h, (LnvKey)'q', 0u);
    host_key_up(h, (LnvKey)'q', 0u);
    host_frame(h, 16u);
    check(g_seen.repeats == 1 && g_seen.ups == 2, "it goes up, and down again");
    host_button(h, LNV_BUTTON_MIDDLE, true, box.x + 5.0f, box.y + 5.0f, 1u, 0u);
    host_button(h, LNV_BUTTON_LEFT, true, box.x + 5.0f, box.y + 5.0f, 1u, 0u);
    host_mouse_move_with(h, box.x + 6.0f, box.y + 5.0f, LNV_MOD_SHIFT);
    host_frame(h, 16u);
    check(g_seen.buttons == (LNV_BUTTON_MASK(LNV_BUTTON_MIDDLE) | LNV_BUTTON_MASK(LNV_BUTTON_LEFT)) && g_seen.mods == LNV_MOD_SHIFT,
          "two buttons are down, and Shift");
    host_button(h, LNV_BUTTON_LEFT, false, box.x + 6.0f, box.y + 5.0f, 1u, 0u);
    host_mouse_move(h, box.x + 7.0f, box.y + 5.0f);
    host_frame(h, 16u);
    check(g_seen.buttons == LNV_BUTTON_MASK(LNV_BUTTON_MIDDLE) && g_seen.mods == 0u, "and then only one of them");
    host_button(h, LNV_BUTTON_MIDDLE, false, box.x + 7.0f, box.y + 5.0f, 1u, 0u);
    host_pinch(h, LNV_GESTURE_BEGIN, box.x + 5.0f, box.y + 5.0f, 1.0f);
    host_pinch(h, LNV_GESTURE_UPDATE, box.x + 5.0f, box.y + 5.0f, 1.25f);
    host_pinch(h, LNV_GESTURE_UPDATE, box.x + 5.0f, box.y + 5.0f, 2.0f);
    host_frame(h, 16u);
    check(is_about(g_seen.pinched, 2.5f), "two fingers on a touchpad");
    host_pinch(h, LNV_GESTURE_END, box.x + 5.0f, box.y + 5.0f, 1.0f);
    host_frame(h, 16u);
    clicks = 1;
    host_mouse_down(h, box.x + 5.0f, box.y + 5.0f, 1u, 0u);
    host_frame(h, 16u);
    host_window_focus(h, false);
    host_frame(h, 16u);
    host_mouse_up(h, box.x + 5.0f, box.y + 5.0f);
    host_window_focus(h, true);
    host_frame(h, 16u);
    check(clicks == 1, "a press ends when the window loses the focus");
    box = lnv_node_window_bounds(ui, field);
    host_click(h, box.x + 5.0f, box.y + 5.0f, 0u);
    host_frame(h, 16u);
    check(host_cursor(h) == LNV_CURSOR_TEXT, "the cursor over a text field");
    check(host_text_input(h, &caret) && caret.y >= box.y && caret.y < box.y + box.h, "the field with the focus accepts text");
    check(host_next_timer_ms(h) > 0, "its caret will blink");
    host_type(h, "gr\xC3\xBC\xC3\x9F");
    host_key(h, (LnvKey)'a', LNV_MOD_PRIMARY);
    host_key(h, (LnvKey)'c', LNV_MOD_PRIMARY);
    host_frame(h, 16u);
    check(strcmp(host_clipboard(h), "gr\xC3\xBC\xC3\x9F") == 0, "typed, selected and copied");
    host_set_clipboard(h, "pasted");
    host_key(h, (LnvKey)'v', LNV_MOD_PRIMARY);
    host_frame(h, 16u);
    check(strcmp(lnv_node_get_string(ui, field, LNV_PROP_TEXT, NULL), "pasted") == 0, "pasted");
    check(lnv_node_focus(ui, button, LNV_FOCUS_PROGRAM) == LNV_OK && !host_text_input(h, NULL), "a button does not accept text");

    /* wheel, touchpad, finger */
    host_wheel(h, 200.0f, 200.0f, -1.0f, 0u);
    host_frame(h, 16u);
    host_settle(h);
    check(is_about(scrolled(h, view), 48.0f), "one notch");
    host_set_wheel_unit(h, 120.0f);
    host_wheel(h, 200.0f, 200.0f, -1.0f, 0u);
    host_frame(h, 16u);
    host_settle(h);
    check(is_about(scrolled(h, view), 168.0f), "one notch for somebody who likes it faster");
    host_touchpad(h, 200.0f, 200.0f, 0.0f, 30.0f);
    host_frame(h, 16u);
    check(is_about(scrolled(h, view), 138.0f), "a touchpad moves the content at once");
    host_settle(h);
    y = scrolled(h, view);
    host_touch_down(h, 0u, 200.0f, 280.0f);
    host_frame(h, 16u);
    for (i = 1u; i <= 10u; ++i) {
        host_touch_move(h, 0u, 200.0f, 280.0f - 10.0f * (float)i);
        host_frame(h, 16u);
    }
    check(scrolled(h, view) > y + 80.0f && clicks == 1, "a finger moves the content");
    y = scrolled(h, view);
    host_touch_up(h, 0u, 200.0f, 180.0f);
    host_frame(h, 16u);
    host_settle(h);
    check(scrolled(h, view) > y, "which glides on when it lets go");

    /* theme, screen reader */
    host_set_theme(h, LNV_BUILTIN_THEME_HIGH_CONTRAST);
    host_frame(h, 16u);
    host_settle(h);
    before = host_picture(h);
    color = host_picture_at(&before, before.width - 1u, 0u);
    check(color.r == 0u && color.g == 0u && color.b == 0u, "the high contrast theme is black");
    host_picture_free(&before);
    host_print_semantics(h, column, stdout);
    { /* the line of the button, which has the focus, ends with a mark, and no other one */
        FILE *out;
        char line[256];
        bool ok = true;
        host_check(h, lnv_fs_write_all("host_test.txt", "", 0u, LNV_FS_REPLACE), "host_test.txt");
        out = fopen("host_test.txt", "r+b");
        if (out == NULL) return 2;
        host_print_semantics(h, column, out);
        rewind(out);
        for (i = 0u; fgets(line, (int)sizeof(line), out) != NULL; ++i) {
            ok = ok && (strstr(line, "button") != NULL) == (strstr(line, "<- focus") != NULL);
        }
        fclose(out);
        check(ok && i > 2u, "what has the focus is marked");
    }

    host_close(h);
    printf("%d failed\n", g_failed);
    return g_failed == 0 ? 0 : 1;
}
