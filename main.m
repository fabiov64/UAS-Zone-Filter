/*
 * UAS Zone Filter — native macOS front-end
 *
 * Reads an ED-269 or ED-318 UAS-zone JSON file, shows every zone on an
 * interactive Leaflet map inside a native macOS window (WKWebView), lets the
 * user draw a circle, and on "Save" writes the filtered zones to filtered.json
 * in ED-318 format.
 *
 * No browser, no HTTP server.  Uses Cocoa + WebKit (macOS 11+).
 * All non-UI logic lives in the portable core (core.c / core.h).
 *
 * Modes:
 *   (no args / double-clicked)   open file picker, then show the map window
 *   <input.json>                 show the map window on the given file
 *   --convert <in269> <out318>   headless ED-269 -> ED-318 conversion, then exit
 *   --filter  <in> <lat> <lon> <r>  headless filter, prints zone ids, then exit
 */

#import <Cocoa/Cocoa.h>
#import <WebKit/WebKit.h>

#include "core.h"
#include "json.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ================= platform error dialog (used by the core) ================= */

void show_error(const char *msg) {
    char esc[2048];
    size_t j = 0;
    for (size_t i = 0; msg[i] && j + 5 < sizeof esc; i++) {
        if (msg[i] == '\'') {
            esc[j++] = '\''; esc[j++] = '\\'; esc[j++] = '\''; esc[j++] = '\'';
        } else {
            esc[j++] = msg[i];
        }
    }
    esc[j] = 0;
    char cmd[4096];
    snprintf(cmd, sizeof cmd,
             "osascript -e 'display dialog \"%s\" buttons {\"OK\"} with icon stop'"
             " >/dev/null 2>&1", esc);
    system(cmd);
    fprintf(stderr, "%s\n", msg);
}

/* ================================================================
 * Objective-C — WKScriptMessageHandler + AppDelegate
 * ================================================================ */

/* Receives messages posted from the WebView's JavaScript via
 * window.webkit.messageHandlers.<name>.postMessage(...). */
@interface UASScriptHandler : NSObject <WKScriptMessageHandler>
@property (nonatomic, weak) WKWebView *webView;
- (void)reloadMap;
@end

@implementation UASScriptHandler

- (void)userContentController:(WKUserContentController *)ctrl
      didReceiveScriptMessage:(WKScriptMessage *)message
{
    (void)ctrl;
    if ([message.name isEqualToString:@"filter"]) {
        NSDictionary *body = (NSDictionary *)message.body;
        double lat    = [body[@"lat"]    doubleValue];
        double lon    = [body[@"lon"]    doubleValue];
        double radius = [body[@"radius"] doubleValue];
        filter_apply(lat, lon, radius);
        if (!write_filtered_file()) {
            NSAlert *a = [[NSAlert alloc] init];
            a.messageText = @"Error";
            a.informativeText = @"Could not write filtered.json.";
            [a runModal];
        }
        [self reloadMap];
    } else if ([message.name isEqualToString:@"reset"]) {
        g_filtered = 0;
        [self reloadMap];
    } else if ([message.name isEqualToString:@"quit"]) {
        [NSApp terminate:nil];
    }
}

- (void)reloadMap {
    size_t hlen;
    char *html = build_map_html(&hlen);
    NSString *s = [[NSString alloc] initWithBytes:html
                                           length:hlen
                                         encoding:NSUTF8StringEncoding];
    free(html);
    /* Use a data URL as base so that absolute CDN script/link tags load normally. */
    [self.webView loadHTMLString:s baseURL:[NSURL URLWithString:@"about:blank"]];
}

@end


@interface AppDelegate : NSObject <NSApplicationDelegate, NSWindowDelegate>
@property (nonatomic, strong) NSWindow        *window;
@property (nonatomic, strong) WKWebView       *webView;
@property (nonatomic, strong) UASScriptHandler *handler;
@end

@implementation AppDelegate

- (void)applicationDidFinishLaunching:(NSNotification *)note
{
    (void)note;

    char inpath[4096] = "";

    /* Use the first non-flag argument (skip -psn_xxx inserted by Finder). */
    NSArray<NSString *> *args = [[NSProcessInfo processInfo] arguments];
    for (NSUInteger i = 1; i < args.count; i++) {
        if (![args[i] hasPrefix:@"-"]) {
            strlcpy(inpath, args[i].UTF8String, sizeof inpath);
            break;
        }
    }

    /* No path argument: show a native Open panel. */
    if (!inpath[0]) {
        NSOpenPanel *panel = [NSOpenPanel openPanel];
        panel.message  = @"Select an ED-269 or ED-318 file (.json or .json.gz)";
        panel.prompt   = @"Open";
        panel.canChooseFiles       = YES;
        panel.canChooseDirectories = NO;
        panel.allowsMultipleSelection = NO;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        panel.allowedFileTypes = @[@"json", @"gz"];
#pragma clang diagnostic pop
        if ([panel runModal] != NSModalResponseOK || !panel.URL) {
            [NSApp terminate:nil];
            return;
        }
        strlcpy(inpath, panel.URL.fileSystemRepresentation, sizeof inpath);
    }

    if (!load_input(inpath)) {
        [NSApp terminate:nil];
        return;
    }

    [self createWindow];
}

- (void)createWindow
{
    NSRect frame = NSMakeRect(0, 0, 1280, 820);
    NSWindowStyleMask style =
        NSWindowStyleMaskTitled         |
        NSWindowStyleMaskClosable       |
        NSWindowStyleMaskMiniaturizable |
        NSWindowStyleMaskResizable;

    self.window = [[NSWindow alloc] initWithContentRect:frame
                                              styleMask:style
                                                backing:NSBackingStoreBuffered
                                                  defer:NO];
    NSString *title = g_base_title[0]
        ? [NSString stringWithUTF8String:g_base_title]
        : @"UAS Zone Filter";
    self.window.title    = title;
    self.window.delegate = self;
    self.window.minSize  = NSMakeSize(640, 480);

    /* Configure the WKWebView with script-message handlers for the three
     * actions the HTML page can trigger. */
    WKWebViewConfiguration *cfg = [[WKWebViewConfiguration alloc] init];
    self.handler = [[UASScriptHandler alloc] init];

    for (NSString *name in @[@"filter", @"reset", @"quit"])
        [cfg.userContentController addScriptMessageHandler:self.handler name:name];

    self.webView = [[WKWebView alloc] initWithFrame:self.window.contentView.bounds
                                      configuration:cfg];
    self.webView.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    self.handler.webView = self.webView;

    [self.window.contentView addSubview:self.webView];

    [self.handler reloadMap];

    [self.window center];
    [self.window makeKeyAndOrderFront:nil];
}

/* Close the app when the last (only) window is closed. */
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)sender
{
    (void)sender;
    return YES;
}

@end

/* ================= main ================= */

int main(int argc, char **argv)
{
    /* Headless conversion mode: --convert <in269> <out318> */
    if (argc >= 2 && strcmp(argv[1], "--convert") == 0) {
        if (argc < 4) { fprintf(stderr, "usage: %s --convert <in.json> <out.json>\n", argv[0]); return 2; }
        if (!load_input(argv[2])) return 1;
        FILE *f = fopen(argv[3], "wb");
        if (!f) { fprintf(stderr, "cannot write %s\n", argv[3]); return 1; }
        const char *name = g_base_title[0] ? g_base_title : "UAS GeoZones (ED-318)";
        write_ed318(f, name, 0);
        fclose(f);
        fprintf(stderr, "wrote %s (%zu features)\n", argv[3], jarr_len(g_features));
        return 0;
    }

    /* Headless filter mode: --filter <in269> <lat> <lon> <radius_m> */
    if (argc >= 2 && strcmp(argv[1], "--filter") == 0) {
        if (argc < 6) { fprintf(stderr, "usage: %s --filter <in.json> <lat> <lon> <radius_m>\n", argv[0]); return 2; }
        if (!load_input(argv[2])) return 1;
        filter_apply(atof(argv[3]), atof(argv[4]), atof(argv[5]));
        for (size_t i = 0; i < g_nsel; i++) {
            const char *id = jstr(jobj_get(jarr_at(g_features, g_sel[i]), "identifier"));
            printf("%s\n", id ? id : "");
        }
        return 0;
    }

    /* Interactive GUI mode. */
    @autoreleasepool {
        NSApplication *app = [NSApplication sharedApplication];
        [app setActivationPolicy:NSApplicationActivationPolicyRegular];
        AppDelegate *delegate = [[AppDelegate alloc] init];
        [app setDelegate:delegate];
        [app activateIgnoringOtherApps:YES];
        [app run];
    }
    return 0;
}
