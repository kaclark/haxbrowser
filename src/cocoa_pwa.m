// SPDX-License-Identifier: GPL-3.0-or-later
#import <Cocoa/Cocoa.h>
#import <WebKit/WebKit.h>
#include "platform.h"

void pwa_query(Tab *tab, gboolean with_icon, GCancellable *cancel, GAsyncReadyCallback callback,
               gpointer data) {
    g_autofree char *body = resource("/hax/pwa.js");
    WKWebView *view = (__bridge WKWebView *)tab->view;
    GTask *task = g_task_new(NULL, cancel, callback, data);
    g_task_set_task_data(task, GINT_TO_POINTER(tab->id), NULL);
    [view callAsyncJavaScript:@(body)
        arguments:@{
            @"withIcon" : @(with_icon)
        }
        inFrame:nil
        inContentWorld:[WKContentWorld worldWithName:@WORLD]
        completionHandler:^(id result, NSError *error) {
          JsonObject *out = NULL;
          if ([result isKindOfClass:NSDictionary.class] &&
              [NSJSONSerialization isValidJSONObject:result]) {
              NSData *bytes = [NSJSONSerialization dataWithJSONObject:result options:0 error:nil];
              out = parse_object(
                  [[NSString alloc] initWithData:bytes encoding:NSUTF8StringEncoding].UTF8String);
          }
          if (!out) out = failure(error.localizedDescription.UTF8String ?: "Invalid manifest response");
          g_task_return_pointer(task, out, (GDestroyNotify)json_object_unref);
          g_object_unref(task);
        }];
}

JsonObject *pwa_finish(GObject *source, GAsyncResult *res) {
    (void)source;
    GTask *task = G_TASK(res);
    g_autoptr(GError) error = NULL;
    JsonObject *info = g_task_propagate_pointer(task, &error);
    if (!info) return failure(error->message);
    return pwa_validate(info, current_tab() &&
                                  current_tab()->id == GPOINTER_TO_INT(g_task_get_task_data(task)));
}

void install_ready(GObject *source, GAsyncResult *res, gpointer prompt_user) {
    g_autoptr(JsonObject) info = pwa_finish(source, res);
    if (has(info, "error")) return notice("%s", str(info, "error"));
    if (prompt_user) {
        NSAlert *alert = [NSAlert new];
        NSString *verb = json_object_get_boolean_member(info, "installed") ? @"Update" : @"Install";
        alert.messageText = [NSString stringWithFormat:@"%@ %s?", verb, str(info, "name")];
        alert.informativeText =
            [NSString stringWithFormat:@"%s\n\nAdds a launcher to Haxbrowser Apps and shares sign-ins "
                                       @"and agent access with profile %s.",
                                       str(info, "start_url"), browser.profile];
        [alert addButtonWithTitle:[verb stringByAppendingString:@" and open"]];
        [alert addButtonWithTitle:@"Cancel"];
        if ([alert runModal] != NSAlertFirstButtonReturn) return;
        if (!current_tab() || current_tab()->id != GPOINTER_TO_INT(g_task_get_task_data(G_TASK(res))))
            return notice("Page changed while installing");
    }
    g_autoptr(JsonObject) saved = pwa_install(info);
    if (has(saved, "error")) return notice("%s", str(saved, "error"));
    if (prompt_user) pwa_command("app-open", str(info, "app_id"));
}

char *app_logo(const char *identifier, const char *name) {
    g_autofree char *path = pwa_record_path(identifier, "png");
    NSData *icon = [NSData dataWithContentsOfFile:@(path)];
    if (icon.length && icon.length <= 512 * 1024)
        return g_strdup_printf("<img class=logo alt=\"\" src=\"data:image/png;base64,%s\">",
                               [icon base64EncodedStringWithOptions:0].UTF8String);
    g_autofree char *initial = g_utf8_substring(name, 0, 1);
    return g_markup_printf_escaped("<span class=logo>%s</span>", initial);
}
