// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "protocol.h"
#include <webkit2/webkit2.h>

#define WORLD "hax.controls"
typedef struct {
    int id;
    WebKitWebView *view;
    GtkWidget *label;
    GQueue events;
    int seq;
    char *load_error;
} Tab;

Tab *current_tab(void);
Tab *find_tab(int id);
Tab *new_tab(const char *url, WebKitWebView *related);
void focus_tab(Tab *tab);
void close_tab(Tab *tab);
void load_url(Tab *tab, const char *url);
gboolean web_url(const char *url);
JsonObject *tab_info(Tab *tab);
JsonObject *list_tabs(void);
gboolean user_busy(void);
void handoff(void);
void show_action(const char *method, int id);
void control_start(const char *path, gboolean paused, gboolean allow_eval);
void control_pause(gboolean paused);
void control_closed(int id);
