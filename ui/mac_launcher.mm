#import <AppKit/AppKit.h>
#include "transport.h"
#include <memory>

@interface MacLauncher : NSObject <NSApplicationDelegate, NSMenuItemValidation> {
    std::unique_ptr<Transport> player;
    NSArray *menuObjects;
    NSString *pending;
    BOOL ready, received, playing;
    NSWindow *window;
    NSTextField *sourceInput;
    NSStackView *historyStack;
    NSMutableArray *history;
}
- (void)openFilePanel:(id)sender;
- (void)openURLPanel:(id)sender;
- (void)refreshHistory;
@end

@implementation MacLauncher
- (void)play:(NSString *)source format:(NSString *)format {
    received = YES;
    if (!ready) { pending = [source copy]; return; }
    if (!player->play(source.UTF8String, format.UTF8String)) {
        NSAlert *error = [[NSAlert alloc] init];
        error.messageText = @"Could not open media";
        error.informativeText = source;
        [error runModal];
    } else {
        playing = YES;
        NSString *item = [source copy];
        [history removeObject:item];
        [history insertObject:item atIndex:0];
        [[NSUserDefaults standardUserDefaults] setObject:history forKey:@"recentSources"];
        [self refreshHistory];
    }
}
- (void)stopPlayback:(id)sender {
    (void)sender;
    if (player->stop()) {
        playing = NO;
        [window makeKeyAndOrderFront:nil];
    }
}
- (void)nextAudio:(id)sender { (void)sender; player->audio(); }
- (BOOL)validateMenuItem:(NSMenuItem *)item {
    SEL action = item.action;
    if (action == @selector(stopPlayback:) || action == @selector(nextAudio:)) return playing;
    return YES;
}
- (BOOL)application:(NSApplication *)app openFile:(NSString *)path {
    [self play:path format:@"auto"]; return YES;
}
- (void)openFilePanel:(id)sender {
    NSOpenPanel *panel = [NSOpenPanel openPanel];
    panel.allowedFileTypes = @[@"ts",@"m2ts",@"mts",@"tlv",@"mmts",@"mmt"];
    if ([panel runModal] == NSModalResponseOK)
        [self play:panel.URL.path format:@"auto"];
}
- (void)openURLPanel:(id)sender {
    (void)sender;
    [window makeKeyAndOrderFront:nil];
    [window makeFirstResponder:sourceInput];
}
- (void)workerOpen:(NSNotification *)notification {
    NSString *source = notification.userInfo[@"source"];
    if (source.length) [self play:source format:@"auto"];
    else [self openURLPanel:nil];
    [NSApp activateIgnoringOtherApps:YES];
}
- (void)workerQuit:(NSNotification *)notification {
    (void)notification;
    [NSApp terminate:nil];
}
- (void)openInput:(id)sender {
    (void)sender;
    if (sourceInput.stringValue.length) [self play:sourceInput.stringValue format:@"auto"];
}
- (void)openHistory:(NSButton *)sender {
    [self play:history[sender.tag] format:@"auto"];
}
- (void)removeHistory:(NSButton *)sender {
    [history removeObjectAtIndex:sender.tag];
    [[NSUserDefaults standardUserDefaults] setObject:history forKey:@"recentSources"];
    [self refreshHistory];
}
- (void)clearHistory:(id)sender {
    (void)sender; [history removeAllObjects];
    [[NSUserDefaults standardUserDefaults] setObject:history forKey:@"recentSources"];
    [self refreshHistory];
}
- (void)refreshHistory {
    for (NSView *view in historyStack.arrangedSubviews.copy) {
        [historyStack removeArrangedSubview:view]; [view removeFromSuperview];
    }
    NSUInteger index = 0;
    for (NSString *item in history) {
        NSView *row = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 540, 30)];
        NSButton *open = [[NSButton alloc] initWithFrame:NSMakeRect(0, 0, 494, 28)];
        open.title = item; open.alignment = NSTextAlignmentLeft;
        open.tag = index; open.target = self; open.action = @selector(openHistory:);
        open.autoresizingMask = NSViewWidthSizable;
        NSButton *remove = [[NSButton alloc] initWithFrame:NSMakeRect(500, 0, 40, 28)];
        remove.title = @"×"; remove.tag = index++;
        remove.target = self; remove.action = @selector(removeHistory:);
        remove.autoresizingMask = NSViewMinXMargin;
        [row addSubview:open]; [row addSubview:remove];
        [historyStack addArrangedSubview:row];
        [row.widthAnchor constraintEqualToAnchor:historyStack.widthAnchor].active = YES;
        [row.heightAnchor constraintEqualToConstant:30].active = YES;
    }
    [historyStack setFrameSize:NSMakeSize(historyStack.frame.size.width, MAX(320, history.count * 32))];
}
- (void)createWindow {
    window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 600, 440)
        styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable)
        backing:NSBackingStoreBuffered defer:NO];
    window.title = @"Augma Player";
    window.minSize = NSMakeSize(480, 300);
    NSView *content = window.contentView;
    sourceInput = [[NSTextField alloc] initWithFrame:NSMakeRect(20, 390, 405, 25)];
    sourceInput.placeholderString = @"URL or local path";
    sourceInput.autoresizingMask = NSViewWidthSizable | NSViewMinYMargin;
    sourceInput.target = self; sourceInput.action = @selector(openInput:);
    [content addSubview:sourceInput];
    NSButton *browse = [[NSButton alloc] initWithFrame:NSMakeRect(430, 388, 75, 29)];
    browse.title = @"Browse"; browse.target = self; browse.action = @selector(openFilePanel:);
    browse.autoresizingMask = NSViewMinXMargin | NSViewMinYMargin; [content addSubview:browse];
    NSButton *open = [[NSButton alloc] initWithFrame:NSMakeRect(510, 388, 70, 29)];
    open.title = @"Open"; open.target = self; open.action = @selector(openInput:);
    open.autoresizingMask = NSViewMinXMargin | NSViewMinYMargin; [content addSubview:open];
    NSTextField *label = [NSTextField labelWithString:@"History"];
    label.frame = NSMakeRect(20, 353, 200, 22); label.autoresizingMask = NSViewMinYMargin; [content addSubview:label];
    NSButton *clear = [[NSButton alloc] initWithFrame:NSMakeRect(490, 349, 90, 29)];
    clear.title = @"Clear All"; clear.target = self; clear.action = @selector(clearHistory:);
    clear.autoresizingMask = NSViewMinXMargin | NSViewMinYMargin; [content addSubview:clear];
    NSScrollView *scroll = [[NSScrollView alloc] initWithFrame:NSMakeRect(20, 20, 560, 320)];
    scroll.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    scroll.hasVerticalScroller = YES;
    historyStack = [[NSStackView alloc] initWithFrame:NSMakeRect(0, 0, 540, 320)];
    historyStack.orientation = NSUserInterfaceLayoutOrientationVertical;
    historyStack.alignment = NSLayoutAttributeLeading;
    historyStack.spacing = 2; scroll.documentView = historyStack; [content addSubview:scroll];
    [self refreshHistory];
    [window center]; [window makeKeyAndOrderFront:nil];
}
- (void)applicationDidFinishLaunching:(NSNotification *)notification {
    NSArray *items;
    if (![[NSBundle mainBundle] loadNibNamed:@"MainMenu" owner:self topLevelObjects:&items]) { [NSApp terminate:nil]; return; }
    menuObjects = [items copy];
    for (id obj in items) if ([obj isKindOfClass:[NSMenu class]]) { NSApp.mainMenu = obj; break; }
    NSString *exe = NSBundle.mainBundle.executablePath;
    NSString *path = [NSString stringWithFormat:@"%@:%s",exe.stringByDeletingLastPathComponent,getenv("PATH") ?: ""];
    setenv("PATH",path.fileSystemRepresentation,1);
    player = std::make_unique<Transport>();
    if (!player->start(exe.fileSystemRepresentation)) { [NSApp terminate:nil]; return; }
    ready = YES;
    NSDistributedNotificationCenter *center = [NSDistributedNotificationCenter defaultCenter];
    [center addObserver:self selector:@selector(workerOpen:) name:@"org.augma.player.open" object:nil];
    [center addObserver:self selector:@selector(workerQuit:) name:@"org.augma.player.quit" object:nil];
    history = [[[NSUserDefaults standardUserDefaults] arrayForKey:@"recentSources"] mutableCopy];
    if (!history) history = [[NSMutableArray alloc] init];
    [self createWindow];
    [NSTimer scheduledTimerWithTimeInterval:0.15 target:self selector:@selector(tick:) userInfo:nil repeats:YES];
    if (pending) [self play:pending format:@"auto"];
}
- (BOOL)applicationShouldHandleReopen:(NSApplication *)app hasVisibleWindows:(BOOL)visible {
    if (ready && !visible) [window makeKeyAndOrderFront:nil]; return YES;
}
- (void)tick:(id)sender {
    std::string event = player->poll();
    if (event.rfind("FIRST_FRAME ",0)==0) [window orderOut:nil];
    if (event.rfind("DESKTOP_CLOSED ",0)==0 || event.rfind("CLOSED ",0)==0) { playing = NO; [window makeKeyAndOrderFront:nil]; }
    if (event.rfind("ERROR ",0)==0 || event.rfind("STREAM_ERROR ",0)==0) {
        playing = NO;
        [window makeKeyAndOrderFront:nil];
        NSAlert *alert = [[NSAlert alloc] init];
        alert.messageText = @"Playback failed";
        alert.informativeText = [NSString stringWithUTF8String:event.c_str()];
        [alert addButtonWithTitle:@"Open File…"]; [alert addButtonWithTitle:@"Close"];
        if ([alert runModal] == NSAlertFirstButtonReturn) [self openFilePanel:nil];
    }
}
- (void)applicationWillTerminate:(NSNotification *)n {
    [[NSDistributedNotificationCenter defaultCenter] removeObserver:self];
    player.reset();
}
@end
int main(int argc, const char **argv) {
    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        MacLauncher *delegate = [[MacLauncher alloc] init];
        NSApp.delegate = delegate;
        if (argc==2 && argv[1][0]!='-') [delegate play:[NSString stringWithUTF8String:argv[1]] format:@"auto"];
        [NSApp run];
        NSApp.delegate = nil;
#if !__has_feature(objc_arc)
        [delegate release];
#endif
    }
    return 0;
}
