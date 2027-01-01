// SPDX-License-Identifier: GPL-3.0-or-later
#import <Cocoa/Cocoa.h>
#include "platform.h"

// Only the generated keyword and locally derived id contribute to a launcher path.
static NSString *launcher(JsonObject *info) {
    NSString *root =
        NSProcessInfo.processInfo.environment[@"HAX_APP_DIR"]
            ?: [NSHomeDirectory() stringByAppendingPathComponent:@"Applications/Haxbrowser Apps"];
    NSString *file =
        [NSString stringWithFormat:@"%s-%.10s.app", str(info, "keyword"), str(info, "app_id")];
    return [root stringByAppendingPathComponent:file];
}
static BOOL owned(NSString *path, JsonObject *info) {
    NSString *plist = [path stringByAppendingPathComponent:@"Contents/Info.plist"];
    NSDictionary *bundle = [NSDictionary dictionaryWithContentsOfFile:plist];
    return [bundle[@"HaxAppID"] isEqual:@(str(info, "app_id"))] &&
           [bundle[@"HaxProfile"] isEqual:@(browser.profile)] &&
           [bundle[@"CFBundleExecutable"] isEqual:@"hax-launch"];
}
gboolean launcher_remove(JsonObject *info) {
    NSString *path = launcher(info);
    NSFileManager *fm = NSFileManager.defaultManager;
    return ![fm fileExistsAtPath:path] || (owned(path, info) && [fm removeItemAtPath:path error:nil]);
}

gboolean launcher_save(JsonObject *info, const char *icon, GError **error) {
    NSString *path = launcher(info);
    NSFileManager *fm = NSFileManager.defaultManager;
    NSString *temp = [path.stringByDeletingLastPathComponent
        stringByAppendingPathComponent:[NSString stringWithFormat:@".%@.app", NSUUID.UUID.UUIDString]];
    NSString *contents = [temp stringByAppendingPathComponent:@"Contents"];
    NSString *bin = [contents stringByAppendingPathComponent:@"MacOS"];
    NSString *helper = [@(browser.executable).stringByDeletingLastPathComponent
        stringByAppendingPathComponent:@"hax-launch"];
    NSString *target = [bin stringByAppendingPathComponent:@"hax-launch"];
    NSString *plist = [contents stringByAppendingPathComponent:@"Info.plist"];
    NSString *identifier = @(str(info, "app_id"));
    NSDictionary *metadata = @{
        @"CFBundleExecutable" : @"hax-launch",
        @"CFBundlePackageType" : @"APPL",
        @"CFBundleIdentifier" : [@"com.kaclark.haxbrowser.webapp." stringByAppendingString:identifier],
        @"CFBundleDisplayName" : @(str(info, "name")),
        @"CFBundleName" : @(str(info, "keyword")),
        @"CFBundleVersion" : @"1",
        @"HaxProfile" : @(browser.profile),
        @"HaxAppID" : identifier,
        @"HaxExecutable" : @(browser.executable),
        @"LSUIElement" : @YES
    };
    NSError *err = nil;
    BOOL exists = [fm fileExistsAtPath:path];
    if (exists && !owned(path, info)) {
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_EXIST, "Launcher path already in use");
        return FALSE;
    }
    BOOL ok = [fm createDirectoryAtPath:bin withIntermediateDirectories:YES attributes:nil error:&err] &&
              [fm copyItemAtPath:helper toPath:target error:&err] &&
              [metadata writeToFile:plist atomically:YES];
    if (ok) {
        NSTask *sign = [NSTask new];
        sign.executableURL = [NSURL fileURLWithPath:@"/usr/bin/codesign"];
        sign.arguments = @[ @"--force", @"--sign", @"-", temp ];
        ok = [sign launchAndReturnError:&err];
        if (ok) {
            [sign waitUntilExit];
            ok = sign.terminationStatus == 0;
        }
    }
    if (ok && icon) {
        NSImage *image = [[NSImage alloc] initWithContentsOfFile:@(icon)];
        if (image) [NSWorkspace.sharedWorkspace setIcon:image forFile:temp options:0];
    }
    if (ok) {
        if (exists)
            ok = [fm replaceItemAtURL:[NSURL fileURLWithPath:path]
                        withItemAtURL:[NSURL fileURLWithPath:temp]
                       backupItemName:nil
                              options:0
                     resultingItemURL:nil
                                error:&err];
        else
            ok = [fm moveItemAtPath:temp toPath:path error:&err];
    }
    if (!ok) {
        [fm removeItemAtPath:temp error:nil];
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_FAILED,
                            err.localizedDescription.UTF8String ?: "Could not sign launcher");
    }
    return ok;
}
