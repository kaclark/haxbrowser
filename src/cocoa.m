// SPDX-License-Identifier: GPL-3.0-or-later
#import <Cocoa/Cocoa.h>
#import <WebKit/WebKit.h>
#include "platform.h"
#include "passwords.h"
#import "cocoa_content.h"
#include <glib/gstdio.h>
#include <sys/file.h>
#include <signal.h>
#include <unistd.h>

@interface Controller
    : NSObject <NSApplicationDelegate, NSWindowDelegate, WKNavigationDelegate, WKUIDelegate,
                WKScriptMessageHandler, WKScriptMessageHandlerWithReply, NSTextFieldDelegate,
                WKDownloadDelegate>
- (void)toggle:(id)sender;
- (void)select:(id)sender;
- (void)enter:(id)sender;
- (BOOL)key:(NSEvent *)event;
@end

static Controller *controller;
static WKWebsiteDataStore *store;
@interface BrowserWindow : NSWindow
@property(strong) NSTextField *entry, *status, *activity;
@property(strong) NSButton *agent, *installButton;
@property(strong) NSSegmentedControl *strip;
@property(copy) NSString *pending, *hint, *search;
@property BOOL inserting, caret, passthrough;
@property(copy) NSString *mark, *lastAction;
@property(strong) NSMutableArray<NSString *> *history;
@property NSInteger historyIndex, count;
@property NSTimeInterval lastKey;
@property int serial, previous;
@property GPtrArray *tabs;
@property Tab *selected;
@end
@implementation BrowserWindow
@end
static NSMutableArray<BrowserWindow *> *windows;
static BrowserWindow *window;

static void setup_window(void);
static void apply_view(Tab *t);
static char *socket_file;
static NSMutableArray<WKDownload *> *transfers;
static NSMutableArray<NSMutableDictionary *> *reports;

static WKWebView *view(Tab *t) {
    return t ? (__bridge WKWebView *)t->view : nil;
}
static WKContentWorld *world(void) {
    return [WKContentWorld worldWithName:@WORLD];
}
static NSString *ns(const char *text) {
    return text ? [NSString stringWithUTF8String:text] : @"";
}
static JsonObject *object(NSDictionary *value) {
    if (![NSJSONSerialization isValidJSONObject:value]) return NULL;
    NSData *data = [NSJSONSerialization dataWithJSONObject:value options:0 error:nil];
    return parse_object([[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding].UTF8String);
}
static Tab *at(guint i) {
    return i < window.tabs->len ? g_ptr_array_index(window.tabs, i) : NULL;
}
static BrowserWindow *tab_window(Tab *tab) {
    for (BrowserWindow *w in windows)
        if (g_ptr_array_find(w.tabs, tab, NULL)) return w;
    return nil;
}
static Tab *owner(WKWebView *v) {
    for (BrowserWindow *w in windows)
        for (guint i = 0; i < w.tabs->len; i++) {
            Tab *t = g_ptr_array_index(w.tabs, i);
            if (view(t) == v) return t;
        }
    return NULL;
}
Tab *current_tab(void) {
    return window.selected;
}
Tab *find_tab(int number) {
    for (BrowserWindow *w in windows)
        for (guint i = 0; i < w.tabs->len; i++) {
            Tab *t = g_ptr_array_index(w.tabs, i);
            if (t->id == number) return t;
        }
    return NULL;
}
const char *uri(Tab *t) {
    return view(t).URL.absoluteString.UTF8String ?: "about:blank";
}
const char *tab_title(Tab *t) {
    return view(t).title.UTF8String ?: "";
}
gboolean view_loading(Tab *t) {
    return view(t).loading;
}
gboolean view_back(Tab *t) {
    return [view(t) goBack] != nil;
}
gboolean view_forward(Tab *t) {
    return [view(t) goForward] != nil;
}
void view_stop(Tab *t) {
    [view(t) stopLoading];
}
void view_reload(Tab *t) {
    [view(t) reload];
}
void view_zoom(Tab *t, double level) {
    view(t).pageZoom = CLAMP(level, .25, 5);
}
gboolean user_busy(void) {
    if (browser.dialog) return TRUE;
    for (BrowserWindow *w in windows)
        if (!w.entry.hidden || w.hint || w.mark || w.attachedSheet) return TRUE;
    return !window.selected;
}

void view_evaluate(Tab *t, const char *script, gboolean page_world, GCancellable *cancel, ViewReply done,
                   gpointer data) {
    [view(t) evaluateJavaScript:ns(script)
                        inFrame:nil
                 inContentWorld:page_world ? WKContentWorld.pageWorld : world()
              completionHandler:^(id result, NSError *error) {
                NSString *message =
                    error.userInfo[@"WKJavaScriptExceptionMessage"] ?: error.localizedDescription;
                JsonObject *out =
                    !g_cancellable_is_cancelled(cancel) && [result isKindOfClass:NSDictionary.class]
                        ? object(result)
                        : NULL;
                done(out, message.UTF8String, data);
              }];
}
void view_capture(Tab *t, GCancellable *cancel, ViewReply done, gpointer data) {
    [view(t) takeSnapshotWithConfiguration:nil
                         completionHandler:^(NSImage *image, NSError *error) {
                           if (!image || g_cancellable_is_cancelled(cancel))
                               return done(NULL, error.localizedDescription.UTF8String, data);
                           NSBitmapImageRep *rep =
                               [NSBitmapImageRep imageRepWithData:image.TIFFRepresentation];
                           NSData *png = [rep representationUsingType:NSBitmapImageFileTypePNG
                                                           properties:@{}];
                           if (!png || png.length > 16 * 1024 * 1024)
                               return done(NULL, "Cannot encode PNG or image exceeds 16 MiB", data);
                           JsonObject *out = json_object_new();
                           setstr(out, "png", [png base64EncodedStringWithOptions:0].UTF8String);
                           done(out, NULL, data);
                         }];
}

// Address only the web view, without synthesizing global input or moving the system cursor.
void view_press(Tab *t, const char *key) {
    NSDictionary *keys = @{
        @"Enter" : @[ @"\r", @36 ],
        @"Tab" : @[ @"\t", @48 ],
        @"Escape" : @[ @"\033", @53 ],
        @"BackSpace" : @[ @"\177", @51 ],
        @"Delete" : @[ @"\uf728", @117 ],
        @"Left" : @[ @"\uf702", @123 ],
        @"Right" : @[ @"\uf703", @124 ],
        @"Up" : @[ @"\uf700", @126 ],
        @"Down" : @[ @"\uf701", @125 ],
        @"space" : @[ @" ", @49 ]
    };
    NSArray *pair = keys[ns(key)];
    if (!pair) return;
    for (int i = 0; i < 2; i++) {
        NSEvent *event = [NSEvent keyEventWithType:i ? NSEventTypeKeyUp : NSEventTypeKeyDown
                                          location:NSZeroPoint
                                     modifierFlags:0
                                         timestamp:NSProcessInfo.processInfo.systemUptime
                                      windowNumber:window.windowNumber
                                           context:nil
                                        characters:pair[0]
                       charactersIgnoringModifiers:pair[0]
                                         isARepeat:NO
                                           keyCode:[pair[1] unsignedShortValue]];
        if (i)
            [view(t) keyUp:event];
        else
            [view(t) keyDown:event];
    }
}
gboolean view_pointer(Tab *t, JsonObject *args) {
    WKWebView *v = view(t);
    NSPoint p = NSMakePoint(getint(args, "x", -1), getint(args, "y", -1));
    if (!v.window || !NSPointInRect(p, v.bounds)) return FALSE;
    if (!v.isFlipped) p.y = NSHeight(v.bounds) - p.y;
    p = [v convertPoint:p toView:nil];
    NSEventType types[] = {NSEventTypeMouseMoved, NSEventTypeLeftMouseDown, NSEventTypeLeftMouseUp};
    for (int i = 0; i < (eq(str(args, "action"), "click") ? 3 : 1); i++) {
        NSEvent *e = [NSEvent mouseEventWithType:types[i]
                                        location:p
                                   modifierFlags:0
                                       timestamp:NSProcessInfo.processInfo.systemUptime
                                    windowNumber:window.windowNumber
                                         context:nil
                                     eventNumber:0
                                      clickCount:i ? 1 : 0
                                        pressure:i == 1 ? 1 : 0];
        if (!i)
            [v mouseMoved:e];
        else if (i == 1)
            [v mouseDown:e];
        else
            [v mouseUp:e];
    }
    return TRUE;
}

JsonObject *tab_info(Tab *t) {
    WKWebView *v = view(t);
    JsonObject *o = object(@{
        @"id" : @(t->id),
        @"window" : @(tab_window(t).serial),
        @"url" : ns(uri(t)),
        @"title" : ns(tab_title(t)),
        @"active" : @((BOOL)(t == window.selected)),
        @"pinned" : @((BOOL)t->pinned),
        @"loading" : @(v.loading),
        @"zoom" : @(v.pageZoom),
        @"back" : @(v.canGoBack),
        @"forward" : @(v.canGoForward)
    });
    if (t->manifest) setbool(o, "manifest", TRUE);
    if (t->pwa) {
        setstr(o, "app_id", str(t->pwa, "app_id"));
        setstr(o, "keyword", str(t->pwa, "keyword"));
        setbool(o, "in_scope", pwa_in_scope(t));
    }
    if (t == window.selected) {
        setint(o, "width", NSWidth(v.bounds));
        setint(o, "height", NSHeight(v.bounds));
        setint(o, "scale", window.backingScaleFactor);
    }
    if (t->load_error) setstr(o, "loadError", t->load_error);
    return o;
}
JsonObject *list_tabs(void) {
    JsonObject *o = json_object_new();
    JsonArray *array = json_array_new();
    for (BrowserWindow *w in windows)
        for (guint i = 0; i < w.tabs->len; i++)
            json_array_add_object_element(array, tab_info(g_ptr_array_index(w.tabs, i)));
    setarr(o, "tabs", array);
    setbool(o, "private", browser.private_mode);
    setstr(o, "profile", browser.profile);
    return o;
}
static void refresh(void) {
    if (!window.selected) return;
    BOOL standalone = window.tabs->len == 1 && pwa_in_scope(window.selected);
    window.strip.hidden = standalone;
    window.installButton.hidden = !pwa_available(window.selected);
    WKWebView *active = view(window.selected);
    active.frame = NSMakeRect(0, 36, NSWidth(window.contentView.bounds),
                              NSHeight(window.contentView.bounds) - (standalone ? 36 : 76));
    NSRect frame = window.strip.frame;
    frame.size.width = NSWidth(window.contentView.bounds) - (window.installButton.hidden ? 16 : 132);
    window.strip.frame = frame;
    window.strip.segmentCount = window.tabs->len;
    CGFloat width = MAX(35, (NSWidth(window.strip.bounds) - 12) / window.tabs->len - 4);
    for (guint i = 0; i < window.tabs->len; i++) {
        WKWebView *v = view(at(i));
        NSString *label = v.title.length ? v.title : @"New tab";
        [window.strip setLabel:at(i)->pinned ? [@"• " stringByAppendingString:label] : label
                    forSegment:i];
        [window.strip setWidth:width forSegment:i];
        if (at(i) == window.selected) window.strip.selectedSegment = i;
    }
    window.title =
        [NSString stringWithFormat:@"%@ — Haxbrowser [%s]%@", view(window.selected).title ?: @"New tab",
                                   browser.profile, browser.private_mode ? @" · Private" : @""];
    if (standalone) window.title = ns(str(window.selected->pwa, "name"));
    window.status.stringValue = [NSString stringWithFormat:@"%@  %@  %s",
                                                           window.hint          ? @"HINT"
                                                           : window.caret       ? @"CARET"
                                                           : window.passthrough ? @"PASS"
                                                           : window.inserting   ? @"INSERT"
                                                                                : @"NORMAL",
                                                           window.pending, uri(window.selected)];
}
void notice(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    g_autofree char *text = g_strdup_vprintf(fmt, args);
    va_end(args);
    window.status.stringValue = ns(text);
}
void show_action(const char *method, int number) {
    for (BrowserWindow *w in windows)
        w.activity.stringValue =
            number ? [NSString stringWithFormat:@"%s · tab %d", method, number] : ns(method);
}
static void show_pause(BrowserWindow *w) {
    w.agent.title = browser.paused ? @"Paused · Resume  F8" : @"Agent on · Pause  F8";
    w.agent.contentTintColor = browser.paused ? NSColor.systemOrangeColor : NSColor.systemGreenColor;
    w.activity.stringValue = browser.paused ? @"User control" : @"Agent ready";
}
static void pause_agent(BOOL paused) {
    if (!paused && browser.paused) passwords_resume();
    browser.paused = paused;
    control_pause(paused);
    for (BrowserWindow *w in windows)
        show_pause(w);
}
void handoff(void) {
    pause_agent(YES);
}
static void page(NSString *op, NSDictionary *params) {
    NSData *json = [NSJSONSerialization dataWithJSONObject:params options:0 error:nil];
    NSString *script = [NSString stringWithFormat:@"hax('%@',%@)", op,
                                                  [[NSString alloc] initWithData:json
                                                                        encoding:NSUTF8StringEncoding]];
    [view(window.selected) evaluateJavaScript:script
                                      inFrame:nil
                               inContentWorld:world()
                            completionHandler:nil];
}
void focus_tab(Tab *t) {
    BrowserWindow *target = tab_window(t);
    if (!target) return;
    if (target != window) {
        window = target;
        [window makeKeyAndOrderFront:nil];
    }
    if (t == window.selected) return;
    window.previous = window.selected ? window.selected->id : 0;
    if (window.hint) page(@"unhint", @{});
    [view(window.selected) removeFromSuperview];
    window.selected = t;
    window.caret = window.passthrough = NO;
    window.count = 0;
    window.mark = nil;
    window.hint = nil;
    window.pending = @"";
    window.inserting = NO;
    window.entry.hidden = YES;
    WKWebView *v = view(t);
    NSRect bounds = window.contentView.bounds;
    v.frame = NSMakeRect(0, 36, NSWidth(bounds), NSHeight(bounds) - 76);
    v.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    [window.contentView addSubview:v];
    [window makeFirstResponder:v];
    refresh();
}
void load_url(Tab *t, const char *url) {
    g_clear_pointer(&t->load_error, g_free);
    if (!url || !*url || eq(url, "about:blank"))
        [view(t) loadHTMLString:ns(browser.home) baseURL:nil];
    else if (web_url(url) && [NSURL URLWithString:ns(url)])
        [view(t) loadRequest:[NSURLRequest requestWithURL:[NSURL URLWithString:ns(url)]]];
    else
        notice("Expected an HTTP(S) URL");
}
Tab *new_tab(const char *url, void *related) {
    WKWebViewConfiguration *cfg = (__bridge WKWebViewConfiguration *)related;
    if (!cfg) {
        cfg = [WKWebViewConfiguration new];
        cfg.websiteDataStore = store;
        cfg.mediaTypesRequiringUserActionForPlayback =
            enabled("content.autoplay") ? WKAudiovisualMediaTypeNone : WKAudiovisualMediaTypeAll;
        WKUserContentController *content = cfg.userContentController;
        [content addScriptMessageHandler:controller contentWorld:world() name:@"hax"];
        if (!browser.private_mode)
            [content addScriptMessageHandlerWithReply:controller
                                         contentWorld:[WKContentWorld worldWithName:@PASSWORD_WORLD]
                                                 name:@"login"];
        content_attach(content);
    }
    WKWebView *v = [[WKWebView alloc] initWithFrame:NSZeroRect configuration:cfg];
    v.navigationDelegate = controller;
    v.UIDelegate = controller;
    v.allowsBackForwardNavigationGestures = YES;
    Tab *t = g_new0(Tab, 1);
    t->id = ++browser.last_id;
    t->view = (__bridge_retained void *)v;
    apply_view(t);
    view_zoom(t, CLAMP(atoi(setting("zoom.default")), 25, 500) / 100.);
    g_ptr_array_add(window.tabs, t);
    focus_tab(t);
    if (url) load_url(t, url);
    return t;
}
JsonObject *save_tab(Tab *t, gboolean history) {
    JsonObject *out = object(
        @{@"url" : web_url(uri(t)) ? ns(uri(t)) : @"",
          @"zoom" : @(view(t).pageZoom)});
    setbool(out, "pinned", t->pinned);
    if (history && web_url(uri(t))) {
        id state = view(t).interactionState;
        if ([state isKindOfClass:NSData.class])
            setstr(out, "cocoa_state", [state base64EncodedStringWithOptions:0].UTF8String);
    }
    return out;
}
Tab *restore_tab(JsonObject *state) {
    Tab *t = new_tab(NULL, NULL);
    t->pinned = json_object_get_boolean_member_with_default(state, "pinned", FALSE);
    const char *url = str(state, "url");
    NSData *saved = [[NSData alloc] initWithBase64EncodedString:ns(str(state, "cocoa_state")) options:0];
    if (saved.length && web_url(url))
        view(t).interactionState = saved;
    else
        load_url(t, web_url(url) ? url : "");
    view_zoom(t, json_object_get_double_member_with_default(state, "zoom", 1));
    return t;
}
static void release_tab(Tab *t) {
    control_closed(t->id);
    WKWebView *v = (__bridge_transfer WKWebView *)t->view;
    v.navigationDelegate = nil;
    v.UIDelegate = nil;
    [v stopLoading];
    g_queue_clear_full(&t->events, (GDestroyNotify)json_object_unref);
    g_clear_pointer(&t->pwa, json_object_unref);
    g_free(t->load_error);
    g_free(t);
}
void close_tab(Tab *t) {
    BrowserWindow *target = tab_window(t);
    if (!target) return;
    if (target != window) focus_tab(t);
    if (window.tabs->len == 1 && windows.count > 1) {
        [window close];
        return;
    }
    if (!t->pwa && web_url(uri(t))) {
        g_queue_push_head(&browser.closed, save_tab(t, TRUE));
        if (browser.closed.length > 50) json_object_unref(g_queue_pop_tail(&browser.closed));
    }
    guint i = 0;
    g_ptr_array_find(window.tabs, t, &i);
    g_ptr_array_remove_index(window.tabs, i);
    if (t == window.selected) {
        if (!window.tabs->len)
            new_tab("", NULL);
        else
            focus_tab(at(MIN(i, window.tabs->len - 1)));
    }
    release_tab(t);
    refresh();
}
Tab *launcher_open(JsonObject *info, const char *icon) {
    if (window.selected) setup_window();
    (void)icon;
    Tab *t = new_tab(str(info, "start_url"), NULL);
    t->pwa = json_object_ref(info);
    [window makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
    refresh();
    return t;
}
void show_text(const char *title, const char *content) {
    g_autofree char *body = g_markup_printf_escaped("<pre>%s</pre>", content);
    show_page(title, body);
}
void show_page(const char *title, const char *html) {
    Tab *t = new_tab(NULL, NULL);
    NSString *source = [NSString
        stringWithFormat:@"<meta charset=utf-8><title>%s</title><style>body{font:16px "
                         @"system-ui;max-width:800px;margin:4em auto;overflow-wrap:anywhere}</style>%s",
                         title, html];
    [view(t) loadHTMLString:source baseURL:nil];
}
void open_input(const char *input, gboolean fresh) {
    NSString *s =
        [ns(input) stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
    if (s.length && !web_url(s.UTF8String) && ![s isEqual:@"about:blank"]) {
        if (![s containsString:@" "] && ([s containsString:@"."] || [s hasPrefix:@"localhost"])) {
            NSString *url = [@"https://" stringByAppendingString:s];
            if (web_url(url.UTF8String)) s = url;
        }
        if (!web_url(s.UTF8String)) {
            g_autofree char *url = search_url(s.UTF8String);
            s = ns(url);
        }
    }
    if (fresh || !window.selected)
        new_tab(s.UTF8String, NULL);
    else
        load_url(window.selected, s.UTF8String);
}

static void track(WKDownload *d) {
    [transfers addObject:d];
    [reports addObject:[@{@"id" : @(transfers.count), @"state" : @"running"} mutableCopy]];
    d.delegate = controller;
}
JsonObject *downloads(void) {
    [transfers enumerateObjectsUsingBlock:^(WKDownload *d, NSUInteger i, BOOL *stop) {
      (void)stop;
      reports[i][@"bytes"] = @(d.progress.completedUnitCount);
      reports[i][@"percent"] = @((int)(100 * d.progress.fractionCompleted));
    }];
    return object(@{@"items" : reports});
}
void download_url(const char *url) {
    if (!web_url(url) || ![NSURL URLWithString:ns(url)]) return notice("Expected an HTTP(S) URL");
    [view(window.selected)
        startDownloadUsingRequest:[NSURLRequest requestWithURL:[NSURL URLWithString:ns(url)]]
                completionHandler:^(WKDownload *d) {
                  if (d) track(d);
                }];
}
gboolean cancel_download(int number) {
    if (number < 1 || (NSUInteger)number > transfers.count ||
        ![reports[number - 1][@"state"] isEqual:@"running"])
        return FALSE;
    reports[number - 1][@"state"] = @"cancelled";
    [transfers[number - 1] cancel:nil];
    return TRUE;
}

static void copy_text(NSString *text) {
    [NSPasteboard.generalPasteboard clearContents];
    [NSPasteboard.generalPasteboard setString:text forType:NSPasteboardTypeString];
}
void prompt(const char *initial) {
    window.historyIndex = window.history.count;
    window.entry.hidden = NO;
    window.entry.stringValue = ns(initial);
    [window makeFirstResponder:window.entry];
    window.entry.currentEditor.selectedRange = NSMakeRange(window.entry.stringValue.length, 0);
}
static NSMutableArray *suggestions;
void suggest(const char *value, const char *detail) {
    (void)detail;
    [suggestions addObject:ns(value)];
}
static void find_text(BOOL reverse) {
    if (!window.search.length) return;
    WKFindConfiguration *cfg = [WKFindConfiguration new];
    cfg.backwards = reverse;
    cfg.wraps = YES;
    [view(window.selected) findString:window.search
                    withConfiguration:cfg
                    completionHandler:^(WKFindResult *result) {
                      if (!result.matchFound) notice("No match");
                    }];
}
static void hints(void) {
    page(
        @"hint", @{
            @"cmd" : window.hint,
            @"prefix" : window.pending,
            @"chars" : eq(setting("hints.mode"), "number") ? @"0123456789" : ns(setting("hints.chars")),
            @"bg" : ns(setting("colors.hints.bg")),
            @"fg" : ns(setting("colors.hints.fg")),
            @"upper" : @((BOOL)enabled("hints.uppercase")),
            @"width" : @(CLAMP(atoi(setting("hints.min_chars")), 1, 6)),
            @"scatter" : @((BOOL)enabled("hints.scatter"))
        });
}
void new_window(void) {
    setup_window();
    [window makeKeyAndOrderFront:nil];
}

void session_collect(JsonObject *state, JsonArray *tabs, gboolean history) {
    for (BrowserWindow *w in windows) {
        for (guint i = 0; i < w.tabs->len; i++) {
            Tab *t = g_ptr_array_index(w.tabs, i);
            if (t->pwa) continue;
            JsonObject *item = save_tab(t, history);
            setint(item, "window", w.serial);
            setbool(item, "selected", t == w.selected);
            if (t == current_tab()) setint(state, "active", json_array_get_length(tabs));
            json_array_add_object_element(tabs, item);
        }
    }
}

static void apply_view(Tab *t) {
    WKWebView *v = view(t);
    const char *ua = scoped("content.headers.user_agent", uri(t));
    v.customUserAgent = *ua ? ns(ua) : nil;
    v.configuration.preferences.minimumFontSize = MAX(0, atoi(setting("fonts.web.size.minimum")));
    v.configuration.preferences.javaScriptCanOpenWindowsAutomatically =
        enabled("content.javascript.can_open_tabs_automatically");
}
void apply_all(void) {
    content_reload(NO);
    for (BrowserWindow *w in windows)
        for (guint i = 0; i < w.tabs->len; i++)
            apply_view(g_ptr_array_index(w.tabs, i));
}

static void command(NSString *line) {
    if ([line hasPrefix:@"/"] || [line hasPrefix:@"?"]) {
        window.search = [line substringFromIndex:1];
        find_text([line hasPrefix:@"?"]);
        return;
    }
    if ([line hasPrefix:@":"]) line = [line substringFromIndex:1];
    dispatch_command(line.UTF8String, (int)window.count, !window.caret && !window.inserting);
}

void remember_action(const char *line) {
    window.lastAction = ns(line);
}

void choose_register(const char *cmd) {
    window.mark = ns(cmd);
}

void execute_action(const char *action, int repeat) {
    NSString *line = ns(action);
    NSString *cmd = [line componentsSeparatedByString:@" "].firstObject;
    NSString *arg = line.length > cmd.length ? [line substringFromIndex:cmd.length + 1] : @"";
    NSInteger count = MAX(1, repeat);
    if ([cmd isEqual:@"cmd-repeat-last"]) {
        if (window.lastAction) command(window.lastAction);
        return;
    }
    if ([cmd isEqual:@"mode-enter"]) {
        window.caret = [arg hasPrefix:@"caret"];
        window.passthrough = [arg isEqual:@"passthrough"];
        window.inserting = [arg isEqual:@"insert"];
        if (window.caret) {
            page(@"caret", @{@"cmd" : @"enter"});
            if ([arg containsString:@"--line"]) page(@"caret", @{@"cmd" : @"selection-toggle --line"});
        } else if ([arg isEqual:@"set_mark"])
            choose_register("set-mark");
        else if ([arg isEqual:@"jump_mark"])
            choose_register("jump-mark");
        refresh();
        return;
    }
    if ([cmd isEqual:@"set-mark"] || [cmd isEqual:@"jump-mark"]) {
        if (arg.length)
            page([cmd isEqual:@"set-mark"] ? @"mark" : @"jump", @{@"cmd" : arg});
        else
            choose_register(cmd.UTF8String);
        return;
    }
    if ([cmd hasPrefix:@"selection-"] || [cmd hasPrefix:@"move-to-"]) {
        page(@"caret", @{@"cmd" : line, @"count" : @(count)});
        return;
    }
    if ([cmd isEqual:@"yank"] && [arg hasPrefix:@"selection"]) {
        page(@"copy", @{@"cmd" : @"yank"});
        return;
    }
    if ([@[ @"password-fill", @"password-save", @"password-forget" ] containsObject:cmd])
        return password_command(cmd.UTF8String);
    if (configure(cmd.UTF8String, arg.UTF8String)) return;
    if ([cmd isEqual:@"greasemonkey-reload"] || [cmd isEqual:@"adblock-update"]) {
        content_reload([cmd isEqual:@"adblock-update"]);
        notice("Reloaded content rules and scripts");
        return;
    }
    if ([cmd isEqual:@"session-list"] || [cmd isEqual:@"session-delete"]) {
        session(cmd.UTF8String, arg.UTF8String, TRUE);
        return;
    }
    if ([cmd isEqual:@"open"] && ([arg isEqual:@"-p"] || [arg hasPrefix:@"-p "])) {
        NSTask *task = [NSTask new];
        task.executableURL = [NSURL fileURLWithPath:ns(browser.executable)];
        NSString *name =
            [@"private-" stringByAppendingString:[NSUUID.UUID.UUIDString substringToIndex:12]];
        NSMutableArray *args = [@[ @"--private", @"--paused", @"--profile", name ] mutableCopy];
        if (arg.length > 3) [args addObject:[arg substringFromIndex:3]];
        task.arguments = args;
        if (![task launchAndReturnError:nil]) notice("Cannot open private window");
        return;
    }
    BOOL background = [arg isEqual:@"-b"] || [arg hasPrefix:@"-b "];
    BOOL separate = [arg hasPrefix:@"-w "] || [arg isEqual:@"-w"];
    BOOL fresh = background || [arg hasPrefix:@"-t "] || [arg isEqual:@"-t"] || separate;
    if (fresh) arg = arg.length > 2 ? [arg substringFromIndex:3] : @"";
    if ([arg hasPrefix:@"-r "]) arg = [arg substringFromIndex:3];
    if ([arg hasPrefix:@"-- "]) arg = [arg substringFromIndex:3];
    if ([arg isEqual:@"{clipboard}"] || [arg isEqual:@"{primary}"])
        arg = [NSPasteboard.generalPasteboard stringForType:NSPasteboardTypeString] ?: @"";
    if ([@[ @"app-install", @"apps", @"app-open", @"app-remove" ] containsObject:cmd]) {
        pwa_command(cmd.UTF8String, arg.UTF8String);
        return;
    }
    if ([cmd isEqual:@"cmd-set-text"]) {
        BOOL space = [arg hasPrefix:@"-s"];
        if (space && [arg containsString:@" "])
            arg = [arg substringFromIndex:[arg rangeOfString:@" "].location + 1];
        arg = [arg stringByReplacingOccurrencesOfString:@"{url:pretty}"
                                             withString:ns(uri(window.selected))];
        prompt((space ? [arg stringByAppendingString:@" "] : arg).UTF8String);
    } else if ([cmd isEqual:@"open"] || [cmd isEqual:@"o"]) {
        if (separate) setup_window();
        Tab *previous = window.selected;
        open_input(arg.UTF8String, fresh);
        if (background && previous) focus_tab(previous);
        if (separate) [window makeKeyAndOrderFront:nil];
    } else if ([cmd isEqual:@"q"] || [cmd isEqual:@"close"])
        [window close];
    else if ([cmd isEqual:@"quit"] || [cmd isEqual:@"wq"]) {
        if ([cmd isEqual:@"wq"] || [arg isEqual:@"--save"]) session("session-save", "", TRUE);
        [NSApp terminate:nil];
    } else if ([cmd isEqual:@"session-save"] || [cmd isEqual:@"w"])
        session("session-save", arg.UTF8String, TRUE);
    else if ([cmd isEqual:@"session-load"])
        session("session-load", arg.UTF8String, TRUE);
    else if ([cmd isEqual:@"tab-close"]) {
        if (!window.selected->pinned)
            close_tab(window.selected);
        else
            notice("Tab is pinned");
    } else if ([cmd isEqual:@"tab-pin"]) {
        window.selected->pinned = !window.selected->pinned;
        refresh();
    } else if ([cmd isEqual:@"tab-only"]) {
        for (guint i = window.tabs->len; i > 0; i--) {
            Tab *other = at(i - 1);
            if (other != window.selected && !other->pinned) close_tab(other);
        }
    } else if ([cmd isEqual:@"tab-move"]) {
        guint i = 0;
        g_ptr_array_find(window.tabs, window.selected, &i);
        gint target = [arg isEqual:@"-"]   ? (gint)i - 1
                      : [arg isEqual:@"+"] ? (gint)i + 1
                                           : (int)arg.integerValue - 1;
        g_ptr_array_remove_index(window.tabs, i);
        g_ptr_array_insert(window.tabs, CLAMP(target, 0, (int)window.tabs->len), window.selected);
        refresh();
    } else if ([cmd isEqual:@"home"])
        load_url(window.selected, setting("url.default_page"));
    else if ([cmd isEqual:@"downloads"]) {
        g_autoptr(JsonObject) items = downloads();
        g_autofree char *json = encode(items);
        show_text("Downloads", json);
    } else if ([cmd isEqual:@"download-cancel"]) {
        if (!cancel_download(arg.length ? arg.intValue : (int)transfers.count))
            notice("No running download");
    } else if ([cmd isEqual:@"help"]) {
        g_autofree char *text =
            resource([arg isEqual:@"bindings"] ? "/hax/bindings.tsv" : "/hax/commands.tsv");
        show_text("Haxbrowser commands", text);
    } else if ([cmd isEqual:@"tab-next"] || [cmd isEqual:@"tab-prev"] || [cmd isEqual:@"tab-focus"]) {
        if ([arg isEqual:@"last"]) {
            Tab *last = find_tab(window.previous);
            if (last) focus_tab(last);
            return;
        }
        NSInteger n = [cmd isEqual:@"tab-focus"]
                          ? (arg.integerValue < 0 ? arg.integerValue : arg.integerValue - 1)
                          : window.strip.selectedSegment + ([cmd isEqual:@"tab-next"] ? count : -count);
        focus_tab(at((guint)((n % (NSInteger)window.tabs->len + window.tabs->len) % window.tabs->len)));
    } else if ([cmd isEqual:@"tab-clone"] || [cmd isEqual:@"undo"]) {
        g_autoptr(JsonObject) state =
            [cmd isEqual:@"undo"] ? g_queue_pop_head(&browser.closed) : save_tab(window.selected, TRUE);
        if (state) restore_tab(state);
    } else if ([cmd isEqual:@"reload"]) {
        if ([arg isEqual:@"-f"])
            [view(window.selected) reloadFromOrigin];
        else
            view_reload(window.selected);
    } else if ([cmd isEqual:@"stop"])
        view_stop(window.selected);
    else if ([cmd isEqual:@"back"])
        view_back(window.selected);
    else if ([cmd isEqual:@"forward"])
        view_forward(window.selected);
    else if ([cmd isEqual:@"fullscreen"])
        [window toggleFullScreen:nil];
    else if ([cmd isEqual:@"zoom"])
        view_zoom(window.selected, arg.length ? arg.doubleValue / 100 : 1);
    else if ([cmd isEqual:@"zoom-in"] || [cmd isEqual:@"zoom-out"])
        view_zoom(window.selected,
                  view(window.selected).pageZoom + ([cmd isEqual:@"zoom-in"] ? .1 : -.1));
    else if ([cmd hasPrefix:@"scroll"])
        page(@"motion", @{@"cmd" : line, @"count" : @(repeat)});
    else if ([cmd isEqual:@"navigate"])
        page(@"navigate", @{@"cmd" : arg, @"count" : @(count)});
    else if ([cmd isEqual:@"download"])
        download_url(arg.length ? arg.UTF8String : uri(window.selected));
    else if ([cmd isEqual:@"yank"])
        copy_text([arg hasPrefix:@"title"] ? ns(tab_title(window.selected)) : ns(uri(window.selected)));
    else if ([cmd isEqual:@"search-next"] || [cmd isEqual:@"search-prev"])
        find_text([cmd hasSuffix:@"prev"]);
    else if ([cmd isEqual:@"hint"]) {
        if ([arg containsString:@"--first"])
            page(@"first", @{});
        else {
            window.hint = arg;
            hints();
            refresh();
        }
    } else if (!library_command(cmd.UTF8String, arg.UTF8String, fresh))
        notice("Unsupported command: %s", cmd.UTF8String);
}

char *password_site(Tab *tab) {
    if (!tab || browser.private_mode || !web_url(uri(tab))) return NULL;
    NSURL *url = view(tab).URL;
    NSString *scheme = url.scheme.lowercaseString, *host = url.host.lowercaseString;
    if (!host.length) return NULL;
    BOOL https = [scheme isEqual:@"https"];
    if (!https && ![@[ @"localhost", @"127.0.0.1", @"::1", @"[::1]" ] containsObject:host])
        return NULL;
    if ([host containsString:@":"] && ![host hasPrefix:@"["])
        host = [NSString stringWithFormat:@"[%@]", host];
    if (url.port && url.port.intValue != (https ? 443 : 80))
        return g_strdup_printf("%s://%s:%d", scheme.UTF8String, host.UTF8String, url.port.intValue);
    return g_strdup_printf("%s://%s", scheme.UTF8String, host.UTF8String);
}

gboolean password_confirm(const char *action, const char *origin) {
    if (browser.dialog || !window) return FALSE;
    browser.dialog = TRUE;
    NSAlert *alert = [NSAlert new];
    alert.messageText = [NSString stringWithFormat:@"%s password for %s?", action, origin];
    alert.informativeText = [NSString stringWithFormat:
        @"Keychain · Profile %s\nOne login is kept per site in this profile.", browser.profile];
    [alert addButtonWithTitle:@"Cancel"];
    [alert addButtonWithTitle:ns(action)];
    BOOL approved = [alert runModal] == NSAlertSecondButtonReturn;
    browser.dialog = FALSE;
    return approved;
}

void password_invoke(Tab *tab, const char *code) {
    [view(tab) evaluateJavaScript:ns(code)
                          inFrame:nil
                   inContentWorld:[WKContentWorld worldWithName:@PASSWORD_WORLD]
                completionHandler:nil];
}

void password_clear_views(void) {
    for (BrowserWindow *w in windows)
        for (guint i = 0; i < w.tabs->len; i++)
            password_invoke(g_ptr_array_index(w.tabs, i), "globalThis.loginAction?.('clear')");
}

typedef void (^LoginReply)(id, NSString *);
static void respond_login(gpointer data, const char *login) {
    LoginReply reply = (__bridge_transfer LoginReply)data;
    reply(login ? ns(login) : nil, nil);
}

@implementation Controller
- (void)userContentController:(WKUserContentController *)content
      didReceiveScriptMessage:(WKScriptMessage *)msg
                 replyHandler:(LoginReply)reply {
    Tab *tab = owner(msg.webView);
    if (!tab || !msg.frameInfo.mainFrame || ![msg.name isEqual:@"login"] ||
        ![msg.body isKindOfClass:NSDictionary.class]) {
        reply(nil, nil);
        return;
    }
    NSDictionary *body = msg.body;
    NSString *origin = body[@"origin"], *op = body[@"op"], *candidate = body[@"login"];
    if (![origin isKindOfClass:NSString.class] || ![op isKindOfClass:NSString.class] ||
        (candidate && ![candidate isKindOfClass:NSString.class])) {
        reply(nil, nil);
        return;
    }
    password_message(tab, origin.UTF8String, op.UTF8String, [body[@"manual"] isEqual:@YES],
                     candidate.UTF8String, respond_login, (__bridge_retained void *)[reply copy]);
}

- (void)install:(id)sender {
    pwa_prompt();
}
- (void)toggle:(id)sender {
    pause_agent(!browser.paused);
}
- (void)select:(id)sender {
    if (window.strip.selectedSegment >= 0) focus_tab(at((guint)window.strip.selectedSegment));
}
- (void)enter:(id)sender {
    NSString *line = window.entry.stringValue;
    if (line.length > 1 && ![line isEqual:window.history.lastObject]) {
        [window.history addObject:line];
        if (window.history.count > 100) [window.history removeObjectAtIndex:0];
    }
    window.entry.hidden = YES;
    [window makeFirstResponder:view(window.selected)];
    command(line);
}
- (BOOL)key:(NSEvent *)e {
    if (e.window != window) return NO;
    NSString *key = e.charactersIgnoringModifiers;
    if (!key.length) return NO;
    unichar ch = [key characterAtIndex:0];
    if (ch == NSF8FunctionKey) {
        [self toggle:nil];
        return YES;
    }
    if (window.attachedSheet) return NO;
    if (e.modifierFlags & NSEventModifierFlagCommand) {
        if ([key isEqual:@"N"])
            command(@"open -p");
        else if ([key isEqual:@"n"])
            command(@"open -w");
        else if ([key isEqual:@"l"])
            prompt(":open ");
        else if ([key isEqual:@"t"])
            new_tab("", NULL);
        else if ([key isEqual:@"w"])
            command(@"tab-close");
        else if ([key isEqual:@"r"])
            view_reload(window.selected);
        else if ([key isEqual:@"f"])
            prompt("/");
        else
            return NO;
        return YES;
    }
    if (window.passthrough && !(ch == 27 && (e.modifierFlags & NSEventModifierFlagShift))) return NO;
    if (ch == 27) {
        if (window.caret) page(@"caret", @{@"cmd" : @"leave"});
        window.caret = window.passthrough = NO;
        window.mark = nil;
        window.count = 0;
        window.entry.hidden = YES;
        window.inserting = NO;
        window.hint = nil;
        window.pending = @"";
        [window makeFirstResponder:view(window.selected)];
        page(@"clear", @{});
        refresh();
        return YES;
    }
    if (!window.entry.hidden) {
        if (ch == NSUpArrowFunctionKey || ch == NSDownArrowFunctionKey) {
            window.historyIndex =
                MAX(0, MIN((NSInteger)window.history.count,
                           window.historyIndex + (ch == NSUpArrowFunctionKey ? -1 : 1)));
            NSString *line = window.historyIndex == (NSInteger)window.history.count
                                 ? @":"
                                 : window.history[window.historyIndex];
            window.entry.stringValue = line;
            window.entry.currentEditor.selectedRange = NSMakeRange(line.length, 0);
            return YES;
        }
        if (ch == '\t') {
            NSRange space = [window.entry.stringValue rangeOfString:@" "];
            if (space.location != NSNotFound && space.location > 0) {
                NSString *cmd =
                    [window.entry.stringValue substringWithRange:NSMakeRange(1, space.location - 1)];
                suggestions = [NSMutableArray array];
                if ([cmd isEqual:@"set"])
                    settings_complete(
                        [window.entry.stringValue substringFromIndex:space.location + 1].UTF8String);
                else if ([cmd hasPrefix:@"app-"])
                    pwa_complete(
                        [window.entry.stringValue substringFromIndex:space.location + 1].UTF8String);
                else
                    library_complete(
                        cmd.UTF8String,
                        [window.entry.stringValue substringFromIndex:space.location + 1].UTF8String);
                if (suggestions.count)
                    prompt(
                        [NSString stringWithFormat:@":%@ %@", cmd, suggestions.firstObject].UTF8String);
            }
            return YES;
        }
        return NO;
    }
    if (window.inserting) return NO;
    if (ch == NSF11FunctionKey) {
        [window toggleFullScreen:nil];
        return YES;
    }
    if (window.mark) {
        NSString *action = window.mark;
        window.mark = nil;
        refresh();
        command([NSString stringWithFormat:@"%@ %@", action, key]);
        return YES;
    }
    if (ch == 13)
        key = @"<Return>";
    else if (ch == ' ')
        key = @"<Space>";
    else if (e.modifierFlags & NSEventModifierFlagControl)
        key = [NSString stringWithFormat:@"<Ctrl-%@%@>",
                                         (e.modifierFlags & NSEventModifierFlagShift) ? @"Shift-" : @"",
                                         ch == 9 ? @"Tab" : key.uppercaseString];
    else if (e.modifierFlags & NSEventModifierFlagOption)
        key = [NSString stringWithFormat:@"<Alt-%@>", key];

    else if (ch >= 0xf700 || ch < 32)
        return NO;
    if (!window.hint) {
        double timeout = atoi(setting("input.partial_timeout")) / 1000.;
        if (timeout > 0 && e.timestamp - window.lastKey > timeout) {
            window.pending = @"";
            window.count = 0;
        }
        window.lastKey = e.timestamp;
        if (enabled("input.match_counts") && !window.pending.length && ch >= '0' && ch <= '9' &&
            (ch != '0' || window.count)) {
            window.count = MIN(9999, window.count * 10 + ch - '0');
            notice("Count %ld", (long)window.count);
            return YES;
        }
    }
    window.pending = [window.pending stringByAppendingString:key];
    if (window.hint) {
        hints();
        refresh();
        return YES;
    }
    gboolean partial = FALSE;
    const char *action = binding(window.caret ? "caret" : "normal", window.pending.UTF8String, &partial);
    if (action) {
        window.pending = @"";
        refresh();
        command(ns(action));
        window.count = 0;
        return YES;
    }
    if (partial) {
        refresh();
        return YES;
    }
    window.pending = @"";
    refresh();
    return YES;
}
- (void)userContentController:(WKUserContentController *)content
      didReceiveScriptMessage:(WKScriptMessage *)msg {
    Tab *t = owner(msg.webView);
    if (!t || !msg.frameInfo.mainFrame || ![msg.body isKindOfClass:NSDictionary.class]) return;
    NSString *type = msg.body[@"type"], *detail = msg.body[@"detail"];
    if (![type isKindOfClass:NSString.class] || ![detail isKindOfClass:NSString.class]) return;
    if ([type isEqual:@"error"]) record(t, "error", detail.UTF8String, 0);
    if ([type isEqual:@"manifest"]) {
        t->manifest = [detail isEqual:@"yes"];
        refresh();
    }
    if (t == window.selected && t->app_menu && eq(uri(t), "about:blank") && [type isEqual:@"launch"])
        pwa_command("app-open", detail.UTF8String);
    if (t != window.selected || !window.entry.hidden || window.passthrough) return;
    if ([type isEqual:@"insert"] && !enabled("input.insert_mode.auto_enter")) return;
    if (window.inserting && [type isEqual:@"normal"] && !enabled("input.insert_mode.auto_leave")) return;
    if ([type isEqual:@"insert"] || [type isEqual:@"normal"]) {
        window.inserting = [type isEqual:@"insert"];
        window.hint = nil;
        window.pending = @"";
        refresh();
    } else if ([type isEqual:@"yank"] || [type isEqual:@"primary"])
        copy_text(detail);
    else if ([type isEqual:@"notice"])
        notice("%s", detail.UTF8String);
    else if (web_url(detail.UTF8String)) {
        if ([type isEqual:@"download"])
            download_url(detail.UTF8String);
        else if ([type isEqual:@"fill"])
            prompt([@":open " stringByAppendingString:detail].UTF8String);
        else if ([@[ @"new", @"window", @"background" ] containsObject:type]) {
            if ([type isEqual:@"window"]) setup_window();
            new_tab(detail.UTF8String, NULL);
            if ([type isEqual:@"window"]) [window makeKeyAndOrderFront:nil];
            if ([type isEqual:@"background"]) focus_tab(t);
        }
    }
}
- (WKWebView *)webView:(WKWebView *)v
    createWebViewWithConfiguration:(WKWebViewConfiguration *)cfg
               forNavigationAction:(WKNavigationAction *)action
                    windowFeatures:(WKWindowFeatures *)features {
    if (!owner(v)) return nil;
    return view(new_tab(NULL, (__bridge void *)cfg));
}
- (void)webViewDidClose:(WKWebView *)v {
    if (owner(v)) close_tab(owner(v));
}
- (void)webView:(WKWebView *)v didStartProvisionalNavigation:(WKNavigation *)nav {
    Tab *t = owner(v);
    if (t) g_clear_pointer(&t->load_error, g_free);
}
- (void)webView:(WKWebView *)v didCommitNavigation:(WKNavigation *)nav {
    Tab *t = owner(v);
    if (!t) return;
    t->manifest = FALSE;
    if (!eq(uri(t), "about:blank")) t->app_menu = FALSE;
    record(t, "navigation", uri(t), 0);
    if (t == window.selected) {
        window.caret = NO;
        window.mark = nil;
        window.hint = nil;
        window.pending = @"";
        window.inserting = NO;
    }
    refresh();
}
- (void)webView:(WKWebView *)v didFinishNavigation:(WKNavigation *)nav {
    Tab *t = owner(v);
    if (!t) return;
    record(t, "finished", uri(t), 0);
    visit(t);
    refresh();
}
- (void)webView:(WKWebView *)v didFailNavigation:(WKNavigation *)nav withError:(NSError *)error {
    Tab *t = owner(v);
    if (!t || error.code == NSURLErrorCancelled ||
        ([error.domain isEqual:WKErrorDomain] && error.code == 102))
        return;
    g_free(t->load_error);
    t->load_error = g_strdup(error.localizedDescription.UTF8String);
    record(t, "load-error", t->load_error, 0);
    if (t == window.selected) notice("%s", t->load_error);
}
- (void)webView:(WKWebView *)v
    didFailProvisionalNavigation:(WKNavigation *)nav
                       withError:(NSError *)error {
    [self webView:v didFailNavigation:nav withError:error];
}
- (void)webView:(WKWebView *)v
    decidePolicyForNavigationAction:(WKNavigationAction *)a
                        preferences:(WKWebpagePreferences *)prefs
                    decisionHandler:(void (^)(WKNavigationActionPolicy, WKWebpagePreferences *))done {
    NSURL *url = a.request.URL;
    if (a.targetFrame.isMainFrame && web_url(url.absoluteString.UTF8String)) {
        prefs.allowsContentJavaScript = !g_ascii_strcasecmp(
            scoped("content.javascript.enabled", url.absoluteString.UTF8String), "true");
    }
    BOOL ok =
        [@[ @"http", @"https", @"about", @"blob", @"data" ] containsObject:url.scheme.lowercaseString];
    done(!ok                       ? WKNavigationActionPolicyCancel
         : a.shouldPerformDownload ? WKNavigationActionPolicyDownload
                                   : WKNavigationActionPolicyAllow,
         prefs);
}
- (void)webView:(WKWebView *)v
    decidePolicyForNavigationResponse:(WKNavigationResponse *)r
                      decisionHandler:(void (^)(WKNavigationResponsePolicy))done {
    Tab *t = owner(v);
    if (t && [r.response isKindOfClass:NSHTTPURLResponse.class]) {
        g_autofree char *url = g_strdup(r.response.URL.absoluteString.UTF8String);
        url[strcspn(url, "?#")] = 0;
        record(t, "response", url, (int)((NSHTTPURLResponse *)r.response).statusCode);
    }
    done(r.canShowMIMEType ? WKNavigationResponsePolicyAllow : WKNavigationResponsePolicyDownload);
}
- (void)webView:(WKWebView *)v
     navigationAction:(WKNavigationAction *)a
    didBecomeDownload:(WKDownload *)d {
    track(d);
}
- (void)webView:(WKWebView *)v
    navigationResponse:(WKNavigationResponse *)r
     didBecomeDownload:(WKDownload *)d {
    track(d);
}
- (void)download:(WKDownload *)d
    decideDestinationUsingResponse:(NSURLResponse *)r
                 suggestedFilename:(NSString *)name
                 completionHandler:(void (^)(NSURL *))done {
    NSURL *dir = [NSFileManager.defaultManager URLsForDirectory:NSDownloadsDirectory
                                                      inDomains:NSUserDomainMask]
                     .firstObject;
    name = name.lastPathComponent;
    if (!name.length || [name hasPrefix:@"."] || [name containsString:@"/"]) name = @"download";
    NSURL *url = [dir URLByAppendingPathComponent:name];
    for (int i = 1; [NSFileManager.defaultManager fileExistsAtPath:url.path]; i++)
        url = [dir URLByAppendingPathComponent:[NSString stringWithFormat:@"%d-%@", i, name]];
    reports[[transfers indexOfObject:d]][@"path"] = url.path;
    done(url);
}
- (void)downloadDidFinish:(WKDownload *)d {
    reports[[transfers indexOfObject:d]][@"state"] = @"finished";
}
- (void)download:(WKDownload *)d didFailWithError:(NSError *)error resumeData:(NSData *)data {
    NSMutableDictionary *item = reports[[transfers indexOfObject:d]];
    item[@"state"] = @"failed";
    item[@"error"] = error.localizedDescription;
}
- (void)windowDidBecomeKey:(NSNotification *)note {
    if ([windows containsObject:note.object]) {
        window = note.object;
        refresh();
    }
}
- (void)windowDidResize:(NSNotification *)note {
    if (note.object == window) refresh();
}
- (void)windowWillClose:(NSNotification *)note {
    BrowserWindow *w = note.object;
    if (![windows containsObject:w]) return;
    [windows removeObject:w];
    if (w == window) window = windows.lastObject;
    for (guint i = 0; i < w.tabs->len; i++)
        release_tab(g_ptr_array_index(w.tabs, i));
    g_ptr_array_free(w.tabs, TRUE);
    w.tabs = NULL;
    w.selected = NULL;
    if (window) {
        [window makeKeyAndOrderFront:nil];
        refresh();
    }
}
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)app {
    return YES;
}
- (void)applicationWillTerminate:(NSNotification *)note {
    if (enabled("auto_save.session") && window.selected) session("session-save", "", TRUE);
    g_unlink(socket_file);
}
@end

static void setup_menu(void) {
    NSApp.mainMenu = [NSMenu new];
    NSMenu *main = [[NSMenu alloc] initWithTitle:@"Haxbrowser"];
    [NSApp.mainMenu addItem:[NSMenuItem new]];
    NSApp.mainMenu.itemArray.lastObject.submenu = main;
    [main addItemWithTitle:@"Quit Haxbrowser" action:@selector(terminate:) keyEquivalent:@"q"];
    NSMenu *edit = [[NSMenu alloc] initWithTitle:@"Edit"];
    [NSApp.mainMenu addItem:[NSMenuItem new]];
    NSApp.mainMenu.itemArray.lastObject.submenu = edit;
    [edit addItemWithTitle:@"Undo" action:@selector(undo:) keyEquivalent:@"z"];
    [edit addItemWithTitle:@"Cut" action:@selector(cut:) keyEquivalent:@"x"];
    [edit addItemWithTitle:@"Copy" action:@selector(copy:) keyEquivalent:@"c"];
    [edit addItemWithTitle:@"Paste" action:@selector(paste:) keyEquivalent:@"v"];
    [edit addItemWithTitle:@"Select All" action:@selector(selectAll:) keyEquivalent:@"a"];
    [NSEvent addLocalMonitorForEventsMatchingMask:NSEventMaskKeyDown
                                          handler:^NSEvent *(NSEvent *e) {
                                            return [controller key:e] ? nil : e;
                                          }];
}
static void setup_window(void) {
    NSRect screen = NSScreen.mainScreen.visibleFrame;
    CGFloat w = MIN(1160, NSWidth(screen) - 60), h = MIN(780, NSHeight(screen) - 75);
    window = [[BrowserWindow alloc]
        initWithContentRect:NSMakeRect(0, 0, w, h)
                  styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                            NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable
                    backing:NSBackingStoreBuffered
                      defer:NO];
    window.tabs = g_ptr_array_new();
    window.pending = @"";
    window.history = [NSMutableArray array];
    window.serial = ++browser.last_window;
    [windows addObject:window];
    window.delegate = controller;
    window.releasedWhenClosed = NO;
    window.contentMinSize = NSMakeSize(630, 350);
    [window center];
    if (windows.count > 1) {
        NSRect prev = windows[windows.count - 2].frame;
        [window cascadeTopLeftFromPoint:NSMakePoint(prev.origin.x + 22, NSMaxY(prev) - 22)];
    }
    window.strip = [[NSSegmentedControl alloc] initWithFrame:NSMakeRect(8, h - 35, w - 16, 30)];
    window.strip.autoresizingMask = NSViewWidthSizable | NSViewMinYMargin;
    window.strip.target = controller;
    window.strip.action = @selector(select:);
    [window.contentView addSubview:window.strip];
    window.installButton = [NSButton buttonWithTitle:@"Install app"
                                              target:controller
                                              action:@selector(install:)];
    window.installButton.frame = NSMakeRect(w - 120, h - 35, 112, 30);
    window.installButton.autoresizingMask = NSViewMinXMargin | NSViewMinYMargin;
    window.installButton.hidden = YES;
    [window.contentView addSubview:window.installButton];
    window.status = [NSTextField labelWithString:@""];
    window.status.font = [NSFont monospacedSystemFontOfSize:12 weight:NSFontWeightRegular];
    window.status.frame = NSMakeRect(10, 9, w - 360, 18);
    window.status.lineBreakMode = NSLineBreakByTruncatingMiddle;
    window.status.autoresizingMask = NSViewWidthSizable;
    [window.contentView addSubview:window.status];
    window.activity = [NSTextField labelWithString:@""];
    window.activity.frame = NSMakeRect(w - 340, 9, 153, 18);
    window.activity.alignment = NSTextAlignmentRight;
    window.activity.autoresizingMask = NSViewMinXMargin;
    [window.contentView addSubview:window.activity];
    window.entry = [[NSTextField alloc] initWithFrame:NSMakeRect(7, 5, w - 192, 26)];
    window.entry.autoresizingMask = NSViewWidthSizable;
    window.entry.target = controller;
    window.entry.action = @selector(enter:);
    window.entry.hidden = YES;
    [window.contentView addSubview:window.entry];
    window.agent = [NSButton buttonWithTitle:@"Resume" target:controller action:@selector(toggle:)];
    window.agent.frame = NSMakeRect(w - 182, 3, 176, 30);
    window.agent.autoresizingMask = NSViewMinXMargin;
    [window.contentView addSubview:window.agent];
    show_pause(window);
}

static int lock_file(const char *path) {
    int fd = open(path, O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
    return fd >= 0 && !flock(fd, LOCK_EX | LOCK_NB);
}

int main(int argc, char **argv) {
    @autoreleasepool {
        signal(SIGPIPE, SIG_IGN);
        umask(0077);
        gboolean paused = FALSE, allow_eval = FALSE, version = FALSE, restore = FALSE;
        char *name = NULL, *app_id = NULL;
        GOptionEntry options[] = {
            {"app", 0, 0, G_OPTION_ARG_STRING, &app_id, "Open a web app by keyword or ID", "APP"},
            {"version", 0, 0, G_OPTION_ARG_NONE, &version, "Print version", NULL},
            {"profile", 0, 0, G_OPTION_ARG_STRING, &browser.profile, "Profile", "NAME"},
            {"private", 0, 0, G_OPTION_ARG_NONE, &browser.private_mode, "Ephemeral website data", NULL},
            {"paused", 0, 0, G_OPTION_ARG_NONE, &paused, "Start with agent access paused", NULL},
            {"allow-eval", 0, 0, G_OPTION_ARG_NONE, &allow_eval, "Enable trusted evaluation", NULL},
            {"restore", 0, 0, G_OPTION_ARG_NONE, &restore, "Restore default session", NULL},
            {"session", 0, 0, G_OPTION_ARG_STRING, &name, "Restore session", "NAME"},
            {0}};
        g_autoptr(GOptionContext) parser = g_option_context_new("[URL ...]");
        g_option_context_add_main_entries(parser, options, NULL);
        g_autoptr(GError) error = NULL;
        if (!g_option_context_parse(parser, &argc, &argv, &error)) {
            g_printerr("%s\n", error->message);
            return 2;
        }
        if (version) {
            g_print("Haxbrowser %s (Cocoa)\n", VERSION);
            return 0;
        }
        browser.executable = g_strdup(NSBundle.mainBundle.executablePath.UTF8String);
        if (app_id && (name || restore || browser.private_mode || argc != 1)) {
            g_printerr("--app requires a persistent profile without session or URL arguments\n");
            return 2;
        }
        if (!browser.profile) browser.profile = g_strdup("default");
        socket_file = socket_path(browser.profile);
        if (!socket_file) {
            g_printerr("Invalid profile or private runtime directory\n");
            return 2;
        }
        browser.dir = g_build_filename(g_get_user_data_dir(), "haxbrowser", browser.profile, NULL);
        g_autofree char *lock = g_build_filename(browser.dir, "lock", NULL);
        g_autofree char *runtime = g_strconcat(socket_file, ".lock", NULL);
        if (g_mkdir_with_parents(browser.dir, 0700) || !lock_file(lock) || !lock_file(runtime)) {
            if (app_id && errno == EWOULDBLOCK && !allow_eval) {
                g_autoptr(JsonObject) args = json_object_new();
                setstr(args, "app_id", app_id);
                g_autoptr(JsonObject) out = profile_request(socket_file, "pwa_launch", args);
                if (!has(out, "error")) return 0;
                g_printerr("%s\n", str(out, "error"));
                return 1;
            }
            g_printerr("Profile busy or unavailable. Choose another --profile.\n");
            return 1;
        }
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        controller = [Controller new];
        NSApp.delegate = controller;
        if (browser.private_mode)
            store = WKWebsiteDataStore.nonPersistentDataStore;
        else {
            NSString *path = [ns(browser.dir) stringByAppendingPathComponent:@"webkit.uuid"];
            NSUUID *uuid = [[NSUUID alloc]
                initWithUUIDString:[NSString stringWithContentsOfFile:path
                                                             encoding:NSUTF8StringEncoding
                                                                error:nil]
                                       ?: @""];
            if (!uuid) {
                uuid = NSUUID.UUID;
                if (![uuid.UUIDString writeToFile:path
                                       atomically:YES
                                         encoding:NSUTF8StringEncoding
                                            error:nil])
                    return 1;
            }
            store = [WKWebsiteDataStore dataStoreForIdentifier:uuid];
        }
        windows = [NSMutableArray array];
        setup_menu();
        transfers = [NSMutableArray array];
        reports = [NSMutableArray array];
        library_init();
        browser.script = resource("/hax/page.js");
        g_autofree char *home = resource("/hax/home.html");
        g_autofree char *logo = resource("/hax/icons/scalable/apps/haxbrowser.svg");
        browser.home = g_strdup([ns(home) stringByReplacingOccurrencesOfString:@"<!-- logo -->"
                                                                    withString:ns(logo)]
                                    .UTF8String);
        browser.config = g_build_filename(g_get_user_config_dir(), "haxbrowser", browser.profile, NULL);
        if (g_mkdir_with_parents(browser.config, 0700)) return 1;
        settings_init();
        content_reload(NO);
        setup_window();
        if (app_id) {
            g_autoptr(JsonObject) out = pwa_manage("pwa_launch", app_id);
            if (has(out, "error")) {
                g_printerr("%s\n", str(out, "error"));
                return 1;
            }
        }
        pause_agent(paused);
        if (!app_id && (name || restore || enabled("auto_save.session")))
            session("session-load", name ? name : "", TRUE);
        for (int i = 1; i < argc; i++) {
            if (argv[i][0] == ':' && !browser.private_mode) {
                if (!window.selected) new_tab("", NULL);
                command(ns(argv[i]));
            } else
                open_input(argv[i], TRUE);
        }
        if (!window.selected && *setting("url.start_pages")) {
            g_auto(GStrv) urls = g_strsplit(setting("url.start_pages"), " ", -1);
            for (int i = 0; urls[i]; i++)
                open_input(urls[i], TRUE);
        }
        if (!window.selected) new_tab("", NULL);
        [window makeKeyAndOrderFront:nil];
        [NSApp activateIgnoringOtherApps:YES];
        control_start(socket_file, paused, allow_eval);
        // Keep GIO callbacks on the same UI thread as AppKit and WebKit.
        [NSTimer scheduledTimerWithTimeInterval:.01
                                        repeats:YES
                                          block:^(NSTimer *timer) {
                                            (void)timer;
                                            for (int i = 0;
                                                 i < 32 && g_main_context_iteration(NULL, FALSE); i++) {
                                            }
                                          }];
        [NSApp run];
    }
    return 0;
}
