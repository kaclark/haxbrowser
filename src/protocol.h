// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <gio/gio.h>
#include <gio/gunixsocketaddress.h>
#include <json-glib/json-glib.h>

// The default browser and both agent clients must choose the same socket.
#ifdef __APPLE__
#define HAX_DEFAULT_PROFILE "quartz"
#else
#define HAX_DEFAULT_PROFILE "default"
#endif

#define REQUEST_LIMIT (128 * 1024)
#define RESPONSE_LIMIT (24 * 1024 * 1024)
#define VERSION "0.3.0"
#define setstr json_object_set_string_member
#define setint json_object_set_int_member
#define setbool json_object_set_boolean_member
#define setobj json_object_set_object_member
#define setarr json_object_set_array_member
#define member json_object_get_member
#define has json_object_has_member
#define getint json_object_get_int_member_with_default
#define eq g_str_equal

static inline const char *str(JsonObject *o, const char *k) {
    JsonNode *v = o ? member(o, k) : NULL;
    return v && json_node_get_value_type(v) == G_TYPE_STRING ? json_node_get_string(v) : "";
}
static inline JsonObject *obj(JsonObject *o, const char *k) {
    JsonNode *v = o ? member(o, k) : NULL;
    return v && JSON_NODE_HOLDS_OBJECT(v) ? json_node_get_object(v) : NULL;
}
JsonObject *parse_object(const char *text);
char *encode(JsonObject *o);
JsonObject *failure(const char *message);
char *socket_path(const char *profile);
JsonArray *tool_list(gboolean eval);
char *validate(const char *method, JsonObject *args);
JsonObject *profile_request(const char *path, const char *method, JsonObject *args);
