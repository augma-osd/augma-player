#import "mac_controls.h"
#import <objc/runtime.h>

@interface AugmaSlider : NSSlider
@property BOOL tracking;
@end
@implementation AugmaSlider
- (void)mouseDown:(NSEvent *)event { self.tracking = YES; [super mouseDown:event]; self.tracking = NO; }
@end

@interface AugmaControls : NSView {
    mpv_handle *player;
    NSButton *pauseButton, *fullscreenButton;
    AugmaSlider *volumeSlider, *seekSlider;
    NSTextField *timeLabel, *durationLabel;
    NSTimer *timer;
    id monitor;
    NSTimeInterval lastActivity;
    struct recording_timeline timeline;
}
- (id)initWithFrame:(NSRect)frame player:(mpv_handle *)handle;
- (void)shutdown;
@end

@implementation AugmaControls
- (id)initWithFrame:(NSRect)frame player:(mpv_handle *)handle {
    if (!(self = [super initWithFrame:frame])) return nil;
    player = handle;
    self.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
    self.wantsLayer = YES;
    self.layer.backgroundColor = [[NSColor colorWithWhite:0.08 alpha:0.82] CGColor];
    self.layer.cornerRadius = 10;
    self.autoresizingMask = NSViewWidthSizable | NSViewMaxYMargin;
    pauseButton = [[NSButton alloc] initWithFrame:NSMakeRect(8, 10, 32, 28)];
    [pauseButton setBordered:NO]; [pauseButton setImagePosition:NSImageOnly]; [pauseButton setToolTip:@"Pause"];
    [pauseButton setImage:[NSImage imageWithSystemSymbolName:@"pause.fill" accessibilityDescription:@"Pause"]];
    [pauseButton setTarget:self]; [pauseButton setAction:@selector(togglePause:)];
    [pauseButton setAccessibilityLabel:@"Play or pause"];
    [self addSubview:pauseButton];
    timeLabel = [[NSTextField alloc] initWithFrame:NSMakeRect(47, 13, 48, 20)];
    [timeLabel setEditable:NO]; [timeLabel setBordered:NO]; [timeLabel setDrawsBackground:NO];
    [timeLabel setTextColor:NSColor.whiteColor]; [timeLabel setStringValue:@"0:00"];
    [timeLabel setAccessibilityLabel:@"Elapsed time"]; [self addSubview:timeLabel];
    seekSlider = [[AugmaSlider alloc] initWithFrame:NSMakeRect(100, 12, frame.size.width - 310, 24)];
    seekSlider.autoresizingMask = NSViewWidthSizable;
    [seekSlider setMinValue:0]; [seekSlider setMaxValue:1]; [seekSlider setTarget:self]; [seekSlider setAction:@selector(seek:)];
    [seekSlider setContinuous:NO];
    [seekSlider setAccessibilityLabel:@"Seek"]; [self addSubview:seekSlider];
    durationLabel = [[NSTextField alloc] initWithFrame:NSMakeRect(frame.size.width - 205, 13, 48, 20)];
    durationLabel.autoresizingMask = NSViewMinXMargin;
    [durationLabel setEditable:NO]; [durationLabel setBordered:NO]; [durationLabel setDrawsBackground:NO];
    [durationLabel setTextColor:NSColor.whiteColor]; [durationLabel setStringValue:@"--:--"];
    [durationLabel setAccessibilityLabel:@"Duration"]; [self addSubview:durationLabel];
    volumeSlider = [[AugmaSlider alloc] initWithFrame:NSMakeRect(frame.size.width - 150, 12, 100, 24)];
    volumeSlider.autoresizingMask = NSViewMinXMargin;
    [volumeSlider setMinValue:0]; [volumeSlider setMaxValue:100]; [volumeSlider setTarget:self]; [volumeSlider setAction:@selector(volume:)];
    [volumeSlider setAccessibilityLabel:@"Volume"]; [self addSubview:volumeSlider];
    fullscreenButton = [[NSButton alloc] initWithFrame:NSMakeRect(frame.size.width - 40, 10, 32, 28)];
    fullscreenButton.autoresizingMask = NSViewMinXMargin;
    [fullscreenButton setBordered:NO]; [fullscreenButton setImagePosition:NSImageOnly];
    [fullscreenButton setImage:[NSImage imageWithSystemSymbolName:@"arrow.up.left.and.arrow.down.right" accessibilityDescription:@"Toggle fullscreen"]];
    [fullscreenButton setAccessibilityLabel:@"Toggle fullscreen"]; [fullscreenButton setToolTip:@"Toggle fullscreen"];
    [fullscreenButton setTarget:self]; [fullscreenButton setAction:@selector(fullscreen:)];
    [self addSubview:fullscreenButton];
    lastActivity = [NSDate timeIntervalSinceReferenceDate];
    timer = [[NSTimer scheduledTimerWithTimeInterval:0.25 target:self selector:@selector(update:) userInfo:nil repeats:YES] retain];
    __block AugmaControls *view = self;
    monitor = [NSEvent addLocalMonitorForEventsMatchingMask:(NSEventMaskMouseMoved | NSEventMaskLeftMouseDown | NSEventMaskKeyDown) handler:^NSEvent *(NSEvent *event) {
        if (event.window == view.window) { view->lastActivity = [NSDate timeIntervalSinceReferenceDate]; view.hidden = NO; }
        return event;
    }];
    [self.window setAcceptsMouseMovedEvents:YES];
    return self;
}
- (void)viewDidMoveToWindow { [super viewDidMoveToWindow]; [self.window setAcceptsMouseMovedEvents:YES]; }
- (void)togglePause:(id)sender { (void)sender; const char *cmd[] = {"cycle", "pause", NULL}; mpv_command_async(player, 0, cmd); }
- (void)volume:(id)sender { double value = [sender doubleValue]; mpv_set_property_async(player, 0, "volume", MPV_FORMAT_DOUBLE, &value); }
- (void)seek:(id)sender {
    double value = [sender doubleValue];
    if (timeline.seek) timeline.seek(timeline.ctx, value);
    else mpv_set_property_async(player, 0, "time-pos", MPV_FORMAT_DOUBLE, &value);
}
- (void)setTimeline:(const struct recording_timeline *)value {
    timeline = value ? *value : (struct recording_timeline){0};
}
- (void)fullscreen:(id)sender { (void)sender; [self.window toggleFullScreen:nil]; }
- (void)update:(NSTimer *)sender {
    (void)sender;
    int paused = 0, seekable = 0;
    double position = 0, duration = 0, volume = 0;
    mpv_get_property(player, "pause", MPV_FORMAT_FLAG, &paused);
    if (timeline.seek) {
        position = timeline.position(timeline.ctx);
        duration = timeline.duration(timeline.ctx);
        seekable = duration > 0;
    } else {
        mpv_get_property(player, "seekable", MPV_FORMAT_FLAG, &seekable);
        mpv_get_property(player, "time-pos", MPV_FORMAT_DOUBLE, &position);
        mpv_get_property(player, "duration", MPV_FORMAT_DOUBLE, &duration);
    }
    mpv_get_property(player, "volume", MPV_FORMAT_DOUBLE, &volume);
    NSString *action = paused ? @"Play" : @"Pause";
    [pauseButton setImage:[NSImage imageWithSystemSymbolName:paused ? @"play.fill" : @"pause.fill" accessibilityDescription:action]];
    [pauseButton setAccessibilityLabel:action]; [pauseButton setToolTip:action];
    [timeLabel setStringValue:[NSString stringWithFormat:@"%d:%02d", (int)position / 60, (int)position % 60]];
    [durationLabel setStringValue:duration > 0 ? [NSString stringWithFormat:@"%d:%02d", (int)duration / 60, (int)duration % 60] : @"--:--"];
    [seekSlider setEnabled:seekable && duration > 0];
    [seekSlider setMaxValue:duration > 0 ? duration : 1];
    if (!seekSlider.tracking) [seekSlider setDoubleValue:position];
    if (!volumeSlider.tracking) [volumeSlider setDoubleValue:volume];
    if ([NSDate timeIntervalSinceReferenceDate] - lastActivity > 3 && !seekSlider.tracking && !volumeSlider.tracking) self.hidden = YES;
}
- (void)shutdown { [timer invalidate]; [timer release]; timer = nil; if (monitor) [NSEvent removeMonitor:monitor]; monitor = nil; }
- (void)dealloc { [self shutdown]; [pauseButton release]; [fullscreenButton release]; [volumeSlider release]; [seekSlider release]; [timeLabel release]; [durationLabel release]; [super dealloc]; }
@end

@interface AugmaWorkerMenu : NSObject
@property(nonatomic, assign) AugmaControls *controls;
@end
@implementation AugmaWorkerMenu
- (void)openFile:(id)sender {
    (void)sender;
    NSOpenPanel *panel = [NSOpenPanel openPanel];
    if ([panel runModal] == NSModalResponseOK)
        [[NSDistributedNotificationCenter defaultCenter] postNotificationName:@"org.augma.player.open"
            object:nil userInfo:@{@"source":panel.URL.path} deliverImmediately:YES];
}
- (void)openSource:(id)sender {
    (void)sender;
    [[NSDistributedNotificationCenter defaultCenter] postNotificationName:@"org.augma.player.open"
        object:nil userInfo:@{} deliverImmediately:YES];
}
- (void)quit:(id)sender {
    (void)sender;
    [[NSDistributedNotificationCenter defaultCenter] postNotificationName:@"org.augma.player.quit"
        object:nil userInfo:@{} deliverImmediately:YES];
}
- (void)pause:(id)sender { [self.controls togglePause:sender]; }
- (void)fullscreen:(id)sender { [self.controls fullscreen:sender]; }
@end

static NSMenuItem *menuAction(NSMenu *menu, NSString *title, SEL action, NSString *key, id target) {
    NSMenuItem *item = [[NSMenuItem alloc] initWithTitle:title action:action keyEquivalent:key];
    item.target = target;
    [menu addItem:item];
    [item release];
    return item;
}
static void installWorkerMenu(AugmaControls *controls) {
    AugmaWorkerMenu *owner = [[AugmaWorkerMenu alloc] init];
    owner.controls = controls;
    objc_setAssociatedObject(controls, @selector(installWorkerMenu), owner, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    [owner release];
    NSMenu *bar = [[NSMenu alloc] init];
    NSArray *titles = @[@"Augma Player", @"File", @"Edit", @"View", @"Go", @"Window"];
    NSMutableArray *menus = [NSMutableArray array];
    for (NSString *title in titles) {
        NSMenuItem *top = [[NSMenuItem alloc] initWithTitle:title action:nil keyEquivalent:@""];
        NSMenu *menu = [[NSMenu alloc] initWithTitle:title];
        top.submenu = menu; [bar addItem:top]; [menus addObject:menu];
        [top release]; [menu release];
    }
    menuAction(menus[0], @"Quit Augma Player", @selector(quit:), @"q", owner);
    menuAction(menus[1], @"Open File…", @selector(openFile:), @"o", owner);
    menuAction(menus[1], @"Open URL…", @selector(openSource:), @"l", owner);
    menuAction(menus[1], @"Close", @selector(performClose:), @"w", nil);
    menuAction(menus[2], @"Undo", @selector(undo:), @"z", nil);
    menuAction(menus[2], @"Redo", @selector(redo:), @"Z", nil);
    [menus[2] addItem:NSMenuItem.separatorItem];
    menuAction(menus[2], @"Cut", @selector(cut:), @"x", nil);
    menuAction(menus[2], @"Copy", @selector(copy:), @"c", nil);
    menuAction(menus[2], @"Paste", @selector(paste:), @"v", nil);
    menuAction(menus[2], @"Select All", @selector(selectAll:), @"a", nil);
    NSMenuItem *fullscreen = menuAction(menus[3], @"Enter Full Screen", @selector(fullscreen:), @"f", owner);
    fullscreen.keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagControl;
    menuAction(menus[4], @"Play / Pause", @selector(pause:), @" ", owner);
    menuAction(menus[4], @"Go to Source", @selector(openSource:), @"", owner);
    menuAction(menus[5], @"Minimize", @selector(performMiniaturize:), @"m", nil);
    menuAction(menus[5], @"Zoom", @selector(performZoom:), @"", nil);
    menuAction(menus[5], @"Bring All to Front", @selector(arrangeInFront:), @"", NSApp);
    NSApp.mainMenu = bar;
    NSApp.windowsMenu = menus[5];
    [bar release];
}

static char controlKey;
void mac_controls_set_timeline(NSWindow *window, const struct recording_timeline *timeline) {
    AugmaControls *controls = objc_getAssociatedObject(window, &controlKey);
    [controls setTimeline:timeline];
}
void mac_controls_attach(NSWindow *window, NSView *video, mpv_handle *mpv) {
    NSRect bounds = video.bounds;
    AugmaControls *controls = [[AugmaControls alloc] initWithFrame:NSMakeRect(20, 20, bounds.size.width - 40, 48) player:mpv];
    [video addSubview:controls];
    installWorkerMenu(controls);
    objc_setAssociatedObject(window, &controlKey, controls, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    [controls release];
}
void mac_controls_detach(NSWindow *window) {
    AugmaControls *controls = objc_getAssociatedObject(window, &controlKey);
    [controls shutdown];
    [controls removeFromSuperview];
    objc_setAssociatedObject(window, &controlKey, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
}
