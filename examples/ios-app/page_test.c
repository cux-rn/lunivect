/*
 * The page of HelloC/main.c on a desktop, without a window: does it register its widgets, is it made, and does the button answer?
 * SPDX-License-Identifier: MIT
 */
#define main hello_main /* the program itself needs iOS */
#include "HelloC/main.c"
#undef main

#include "host.h"

#include <string.h>

int main(void)
{
    Host *h = host_open_bare(390u, 844u, 3.0f, LNV_BUILTIN_THEME_LIGHT);
    LnvUi *ui = host_ui(h);
    LnvRect at;
    const char *said;
    bool right;
    host_check(h, make_page(ui), "make_page");
    host_settle(h);

    host_check(h, lnv_node_focus(ui, g_name, LNV_FOCUS_PROGRAM), "lnv_node_focus");
    host_type(h, "Ada");
    at = lnv_node_bounds(ui, g_answer);
    host_click(h, at.x + 40.0f, at.y - 16.0f - 12.0f, 0u);   /* the button is above the answer, with the gap of the page between them */
    host_settle(h);
    said = lnv_node_get_string(ui, g_answer, LNV_PROP_TEXT, NULL);
    printf("the answer: \"%s\"\n", said != NULL ? said : "");
    right = said != NULL && strcmp(said, "Hello, Ada!") == 0;
    host_close(h);
    return right && hello_main(0, NULL) == 1 ? 0 : 1;        /* 1: there is no iOS here */
}
