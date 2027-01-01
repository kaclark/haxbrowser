// SPDX-License-Identifier: GPL-3.0-or-later
#import "cocoa_content.h"
#include "platform.h"
#include "passwords.h"

static WKContentRuleList *blocklist;
static NSHashTable<WKUserContentController *> *managers;
static NSMutableArray<WKUserScript *> *scripts;
static NSUInteger generation;

static NSString *quoted(id value) {
    NSData *bytes = [NSJSONSerialization dataWithJSONObject:value
                                                    options:NSJSONWritingFragmentsAllowed
                                                      error:nil];
    return [[NSString alloc] initWithData:bytes encoding:NSUTF8StringEncoding];
}
static void add_script(NSString *file) {
    NSString *body = [NSString stringWithContentsOfFile:file encoding:NSUTF8StringEncoding error:nil];
    if (!body) return;
    NSMutableArray *includes = [NSMutableArray array], *excludes = [NSMutableArray array];
    BOOL main = NO, start = NO;
    for (NSString *line in [body componentsSeparatedByString:@"\n"]) {
        NSString *tag = [line stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet];
        if (![tag hasPrefix:@"//"]) continue;
        tag = [[tag substringFromIndex:2]
            stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet];
        if ([tag isEqual:@"==/UserScript=="]) break;
        if ([tag isEqual:@"@noframes"]) main = YES;
        NSRange space = [tag rangeOfCharacterFromSet:NSCharacterSet.whitespaceCharacterSet];
        if (space.location == NSNotFound) continue;
        NSString *name = [tag substringToIndex:space.location];
        NSString *value = [[tag substringFromIndex:NSMaxRange(space)]
            stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceCharacterSet];
        if ([name isEqual:@"@run-at"]) start = [value isEqual:@"document-start"];
        if ([name isEqual:@"@include"] || [name isEqual:@"@match"]) [includes addObject:value];
        if ([name isEqual:@"@exclude"]) [excludes addObject:value];
    }
    if (!includes.count) [includes addObjectsFromArray:@[ @"https://*/*", @"http://*/*" ]];
    NSString *script =
        [NSString stringWithFormat:@"(()=>{const matches=p=>new "
                                   @"RegExp('^'+p.split('*').map(x=>x.replace(/[.*+?^${}()|[\\]\\\\]/"
                                   @"g,'\\\\$&')).join('.*')+'$').test(location.href);"
                                   @"if(!%@.some(matches)||%@.some(matches))return;"
                                   @"const GM_addStyle=css=>{const "
                                   @"el=document.createElement('style');el.textContent=css;document."
                                   @"documentElement.append(el)};\n%@\n})();",
                                   quoted(includes), quoted(excludes), body];
    [scripts
        addObject:[[WKUserScript alloc] initWithSource:script
                                         injectionTime:start ? WKUserScriptInjectionTimeAtDocumentStart
                                                             : WKUserScriptInjectionTimeAtDocumentEnd
                                      forMainFrameOnly:main]];
}
static void apply(WKUserContentController *manager) {
    [manager removeAllContentRuleLists];
    if (blocklist) [manager addContentRuleList:blocklist];
    [manager removeAllUserScripts];
    [manager addUserScript:[[WKUserScript alloc] initWithSource:@(browser.script)
                                                  injectionTime:WKUserScriptInjectionTimeAtDocumentStart
                                               forMainFrameOnly:YES
                                                 inContentWorld:[WKContentWorld worldWithName:@WORLD]]];
    for (WKUserScript *script in scripts)
        [manager addUserScript:script];
}
void content_attach(WKUserContentController *manager) {
    [managers addObject:manager];
    apply(manager);
}
static void reload_rules(void) {
    NSUInteger token = ++generation;
    g_autofree char *json = filter_json();
    if (!json) {
        blocklist = nil;
        for (WKUserContentController *m in managers)
            apply(m);
        return;
    }
    NSString *key = [@"hax-" stringByAppendingString:@(browser.profile)];
    [WKContentRuleListStore.defaultStore
        compileContentRuleListForIdentifier:key
                     encodedContentRuleList:@(json)
                          completionHandler:^(WKContentRuleList *rules, NSError *error) {
                            if (token != generation) return;
                            if (!rules) {
                                notice("Block list: %s", error.localizedDescription.UTF8String);
                                return;
                            }
                            blocklist = rules;
                            for (WKUserContentController *m in managers)
                                apply(m);
                          }];
}
void content_reload(BOOL fetch) {
    if (!managers) managers = [NSHashTable weakObjectsHashTable];
    scripts = [NSMutableArray array];
    NSString *dir = [@(browser.config) stringByAppendingPathComponent:@"greasemonkey"];
    for (NSString *file in [NSFileManager.defaultManager contentsOfDirectoryAtPath:dir error:nil]) {
        if ([file hasSuffix:@".js"]) add_script([dir stringByAppendingPathComponent:file]);
    }
    if (!browser.private_mode && enabled("content.passwords")) {
        g_autofree char *source = resource("/hax/passwords.js");
        [scripts addObject:[[WKUserScript alloc] initWithSource:@(source)
                                                  injectionTime:WKUserScriptInjectionTimeAtDocumentStart
                                               forMainFrameOnly:YES
                                                 inContentWorld:[WKContentWorld worldWithName:@PASSWORD_WORLD]]];
    }
    if (enabled("content.autolinks")) {
        g_autofree char *links = resource("/hax/autolinks.js");
        g_autofree char *style = resource("/hax/autolinks.css");
        NSString *source = [NSString stringWithFormat:
            @"%@\n(()=>{if(!document.body || !/^https?:$/.test(location.protocol))return;"
             @"const s=document.createElement('style');s.textContent=%@;"
             @"document.documentElement.append(s)})();",
            @(links), quoted(@(style))];
        [scripts addObject:[[WKUserScript alloc] initWithSource:source
                                                  injectionTime:WKUserScriptInjectionTimeAtDocumentEnd
                                               forMainFrameOnly:YES
                                                 inContentWorld:[WKContentWorld worldWithName:@WORLD]]];
    }
    NSMutableString *css = [NSMutableString string];
    if (eq(setting("scrolling.bar"), "never"))
        [css appendString:@"::-webkit-scrollbar{display:none!important}"];
    g_auto(GStrv) files = g_strsplit(setting("content.user_stylesheets"), " ", -1);
    for (int i = 0; files[i]; i++) {
        if (!*files[i]) continue;
        g_autofree char *path = g_canonicalize_filename(files[i], browser.config);
        NSString *text = [NSString stringWithContentsOfFile:@(path)
                                                   encoding:NSUTF8StringEncoding
                                                      error:nil];
        if (text) [css appendFormat:@"%@\n", text];
    }
    if (css.length) {
        NSString *source = [NSString stringWithFormat:@"(()=>{const "
                                                      @"s=document.createElement('style');s.textContent="
                                                      @"%@;document.documentElement.append(s)})();",
                                                      quoted(css)];
        [scripts addObject:[[WKUserScript alloc] initWithSource:source
                                                  injectionTime:WKUserScriptInjectionTimeAtDocumentEnd
                                               forMainFrameOnly:NO
                                                 inContentWorld:[WKContentWorld worldWithName:@WORLD]]];
    }
    for (WKUserContentController *manager in managers)
        apply(manager);
    reload_rules();
    if (!fetch || browser.private_mode) return;
    g_auto(GStrv) paths = filter_sources();
    for (int i = 0; paths[i]; i++) {
        if (!web_url(paths[i])) continue;
        NSURL *url = [NSURL URLWithString:@(paths[i])];
        if (!url) continue;
        g_autofree char *path = filter_path(paths[i]);
        NSString *file = @(path);
        NSURLSession *session = [NSURLSession
            sessionWithConfiguration:NSURLSessionConfiguration.ephemeralSessionConfiguration];
        [[session dataTaskWithURL:url
                completionHandler:^(NSData *data, NSURLResponse *resp, NSError *error) {
                  NSInteger code = [(NSHTTPURLResponse *)resp statusCode];
                  BOOL ok =
                      !error && code >= 200 && code < 300 && [data writeToFile:file atomically:YES];
                  dispatch_async(dispatch_get_main_queue(), ^{
                    if (ok)
                        reload_rules();
                    else
                        notice("Could not update filter list");
                  });
                }] resume];
        [session finishTasksAndInvalidate];
    }
}
