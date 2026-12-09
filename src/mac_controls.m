#import "mac_controls.h"
#import <objc/runtime.h>
#import <math.h>

static NSString *const kAugmaOpenNotification  = @"org.augma.player.open";
static NSString *const kAugmaQuitNotification  = @"org.augma.player.quit";
static NSString *const kAugmaAudioNotification = @"org.augma.player.audio";
static NSString *const kAugmaOsdNotification   = @"org.augma.player.osd";

static NSString *formatTime(double seconds, BOOL forceHours) {
    if (seconds < 0 || !isfinite(seconds)) seconds = 0;
    int total = (int)seconds;
    int h = total / 3600;
    int m = (total % 3600) / 60;
    int s = total % 60;
    if (h > 0 || forceHours) {
        return [NSString stringWithFormat:@"%d:%02d:%02d", h, m, s];
    }
    return [NSString stringWithFormat:@"%d:%02d", m, s];
}

@interface AugmaSlider : NSSlider
@property (nonatomic, assign) BOOL tracking;
@end

@implementation AugmaSlider
- (void)mouseDown:(NSEvent *)event {
    self.tracking = YES;
    [super mouseDown:event];
    self.tracking = NO;
}
@end

@interface AugmaControls : NSVisualEffectView {
    mpv_handle *player;
    NSButton *pauseButton, *backButton, *forwardButton;
    NSButton *muteButton, *audioButton, *fullscreenButton;
    AugmaSlider *volumeSlider, *seekSlider;
    NSTextField *timeLabel, *durationLabel;
    NSVisualEffectView *osdPill;
    NSTextField *osdLabel;
    NSTimer *timer;
    NSTimer *osdTimer;
    id monitor;
    NSTimeInterval lastActivity;
    BOOL controlsVisible;
    struct recording_timeline timeline;
}
- (id)initWithFrame:(NSRect)frame player:(mpv_handle *)handle;
- (void)attachOsdToView:(NSView *)video;
- (void)showOsd:(NSString *)text;
- (void)togglePause:(id)sender;
- (void)toggleMute:(id)sender;
- (void)nextAudio:(id)sender;
- (void)fullscreen:(id)sender;
- (void)shutdown;
@end

@implementation AugmaControls

static NSButton *makeIconButton(NSString *symbol, CGFloat pointSize, NSString *tooltip, id target, SEL action) {
    NSButton *btn = [[NSButton alloc] initWithFrame:NSZeroRect];
    btn.translatesAutoresizingMaskIntoConstraints = NO;
    [btn setBordered:NO];
    [btn setImagePosition:NSImageOnly];
    [btn setToolTip:tooltip];
    [btn setAccessibilityLabel:tooltip];
    NSImage *img = [NSImage imageWithSystemSymbolName:symbol accessibilityDescription:tooltip];
    if (@available(macOS 11.0, *)) {
        NSImageSymbolConfiguration *cfg = [NSImageSymbolConfiguration configurationWithPointSize:pointSize weight:NSFontWeightMedium];
        img = [img imageWithSymbolConfiguration:cfg];
    }
    [btn setImage:img];
    [btn setContentTintColor:NSColor.whiteColor];
    [btn setTarget:target];
    [btn setAction:action];
    return btn;
}

- (id)initWithFrame:(NSRect)frame player:(mpv_handle *)handle {
    if (!(self = [super initWithFrame:frame])) return nil;
    player = handle;
    controlsVisible = YES;

    self.translatesAutoresizingMaskIntoConstraints = NO;
    self.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
    self.material = NSVisualEffectMaterialHUDWindow;
    self.blendingMode = NSVisualEffectBlendingModeWithinWindow;
    self.state = NSVisualEffectStateActive;
    self.wantsLayer = YES;
    self.layer.cornerRadius = 14;
    self.layer.borderWidth = 1.0;
    self.layer.borderColor = [[NSColor colorWithWhite:1.0 alpha:0.16] CGColor];

    // Time labels
    timeLabel = [[NSTextField alloc] initWithFrame:NSZeroRect];
    timeLabel.translatesAutoresizingMaskIntoConstraints = NO;
    [timeLabel setEditable:NO]; [timeLabel setBordered:NO]; [timeLabel setDrawsBackground:NO];
    [timeLabel setFont:[NSFont monospacedDigitSystemFontOfSize:11 weight:NSFontWeightMedium]];
    [timeLabel setTextColor:[NSColor colorWithWhite:0.92 alpha:1.0]];
    [timeLabel setAlignment:NSTextAlignmentRight];
    [timeLabel setStringValue:@"0:00"];
    [timeLabel setAccessibilityLabel:@"Elapsed time"];
    [self addSubview:timeLabel];

    seekSlider = [[AugmaSlider alloc] initWithFrame:NSZeroRect];
    seekSlider.translatesAutoresizingMaskIntoConstraints = NO;
    [seekSlider setControlSize:NSControlSizeSmall];
    [seekSlider setMinValue:0];
    [seekSlider setMaxValue:1];
    [seekSlider setContinuous:NO];
    [seekSlider setTarget:self];
    [seekSlider setAction:@selector(seek:)];
    [seekSlider setAccessibilityLabel:@"Seek"];
    [self addSubview:seekSlider];

    durationLabel = [[NSTextField alloc] initWithFrame:NSZeroRect];
    durationLabel.translatesAutoresizingMaskIntoConstraints = NO;
    [durationLabel setEditable:NO]; [durationLabel setBordered:NO]; [durationLabel setDrawsBackground:NO];
    [durationLabel setFont:[NSFont monospacedDigitSystemFontOfSize:11 weight:NSFontWeightMedium]];
    [durationLabel setTextColor:[NSColor colorWithWhite:0.78 alpha:1.0]];
    [durationLabel setAlignment:NSTextAlignmentLeft];
    [durationLabel setStringValue:@"--:--"];
    [durationLabel setAccessibilityLabel:@"Duration"];
    [self addSubview:durationLabel];

    // Transport buttons
    muteButton = makeIconButton(@"speaker.wave.2.fill", 13.5, @"Mute (M)", self, @selector(toggleMute:));
    [self addSubview:muteButton];

    volumeSlider = [[AugmaSlider alloc] initWithFrame:NSZeroRect];
    volumeSlider.translatesAutoresizingMaskIntoConstraints = NO;
    [volumeSlider setControlSize:NSControlSizeSmall];
    [volumeSlider setMinValue:0];
    [volumeSlider setMaxValue:100];
    [volumeSlider setContinuous:YES];
    [volumeSlider setTarget:self];
    [volumeSlider setAction:@selector(volume:)];
    [volumeSlider setAccessibilityLabel:@"Volume"];
    [self addSubview:volumeSlider];

    backButton = makeIconButton(@"gobackward.10", 14.5, @"Skip Back 10s (Left)", self, @selector(skipBack:));
    [self addSubview:backButton];

    pauseButton = makeIconButton(@"pause.fill", 18.0, @"Pause (Space)", self, @selector(togglePause:));
    [self addSubview:pauseButton];

    forwardButton = makeIconButton(@"goforward.10", 14.5, @"Skip Forward 10s (Right)", self, @selector(skipForward:));
    [self addSubview:forwardButton];

    audioButton = makeIconButton(@"waveform", 14.0, @"Next Audio Track / Dual-Mono (A)", self, @selector(nextAudio:));
    [self addSubview:audioButton];

    fullscreenButton = makeIconButton(@"arrow.up.left.and.arrow.down.right", 13.5, @"Toggle Fullscreen (F)", self, @selector(fullscreen:));
    [self addSubview:fullscreenButton];

    [NSLayoutConstraint activateConstraints:@[
        // Top seek row
        [timeLabel.leadingAnchor constraintEqualToAnchor:self.leadingAnchor constant:14],
        [timeLabel.topAnchor constraintEqualToAnchor:self.topAnchor constant:12],
        [timeLabel.widthAnchor constraintEqualToConstant:52],

        [seekSlider.leadingAnchor constraintEqualToAnchor:timeLabel.trailingAnchor constant:8],
        [seekSlider.trailingAnchor constraintEqualToAnchor:durationLabel.leadingAnchor constant:-8],
        [seekSlider.centerYAnchor constraintEqualToAnchor:timeLabel.centerYAnchor],

        [durationLabel.trailingAnchor constraintEqualToAnchor:self.trailingAnchor constant:-14],
        [durationLabel.centerYAnchor constraintEqualToAnchor:timeLabel.centerYAnchor],
        [durationLabel.widthAnchor constraintEqualToConstant:52],

        // Bottom control row
        [muteButton.leadingAnchor constraintEqualToAnchor:self.leadingAnchor constant:14],
        [muteButton.bottomAnchor constraintEqualToAnchor:self.bottomAnchor constant:-11],
        [muteButton.widthAnchor constraintEqualToConstant:28],
        [muteButton.heightAnchor constraintEqualToConstant:28],

        [volumeSlider.leadingAnchor constraintEqualToAnchor:muteButton.trailingAnchor constant:4],
        [volumeSlider.centerYAnchor constraintEqualToAnchor:muteButton.centerYAnchor],
        [volumeSlider.widthAnchor constraintEqualToConstant:82],

        [pauseButton.centerXAnchor constraintEqualToAnchor:self.centerXAnchor],
        [pauseButton.centerYAnchor constraintEqualToAnchor:muteButton.centerYAnchor],
        [pauseButton.widthAnchor constraintEqualToConstant:34],
        [pauseButton.heightAnchor constraintEqualToConstant:30],

        [backButton.trailingAnchor constraintEqualToAnchor:pauseButton.leadingAnchor constant:-10],
        [backButton.centerYAnchor constraintEqualToAnchor:pauseButton.centerYAnchor],
        [backButton.widthAnchor constraintEqualToConstant:28],
        [backButton.heightAnchor constraintEqualToConstant:28],

        [forwardButton.leadingAnchor constraintEqualToAnchor:pauseButton.trailingAnchor constant:10],
        [forwardButton.centerYAnchor constraintEqualToAnchor:pauseButton.centerYAnchor],
        [forwardButton.widthAnchor constraintEqualToConstant:28],
        [forwardButton.heightAnchor constraintEqualToConstant:28],

        [fullscreenButton.trailingAnchor constraintEqualToAnchor:self.trailingAnchor constant:-14],
        [fullscreenButton.centerYAnchor constraintEqualToAnchor:muteButton.centerYAnchor],
        [fullscreenButton.widthAnchor constraintEqualToConstant:28],
        [fullscreenButton.heightAnchor constraintEqualToConstant:28],

        [audioButton.trailingAnchor constraintEqualToAnchor:fullscreenButton.leadingAnchor constant:-8],
        [audioButton.centerYAnchor constraintEqualToAnchor:muteButton.centerYAnchor],
        [audioButton.widthAnchor constraintEqualToConstant:28],
        [audioButton.heightAnchor constraintEqualToConstant:28],
    ]];

    lastActivity = [NSDate timeIntervalSinceReferenceDate];
    timer = [[NSTimer scheduledTimerWithTimeInterval:0.1 target:self selector:@selector(update:) userInfo:nil repeats:YES] retain];

    [[NSDistributedNotificationCenter defaultCenter] addObserver:self
                                                        selector:@selector(handleOsdNotification:)
                                                            name:kAugmaOsdNotification
                                                          object:nil];

    __block AugmaControls *view = self;
    monitor = [NSEvent addLocalMonitorForEventsMatchingMask:(NSEventMaskMouseMoved | NSEventMaskLeftMouseDown | NSEventMaskKeyDown)
                                                    handler:^NSEvent *(NSEvent *event) {
        if (event.window != view.window) return event;
        view->lastActivity = [NSDate timeIntervalSinceReferenceDate];
        [view setControlsVisible:YES];

        if (event.type == NSEventTypeKeyDown) {
            NSEventModifierFlags mods = event.modifierFlags & NSEventModifierFlagDeviceIndependentFlagsMask;
            BOOL hasCmd = (mods & (NSEventModifierFlagCommand | NSEventModifierFlagControl | NSEventModifierFlagOption)) != 0;
            if (!hasCmd) {
                unsigned short code = event.keyCode;
                NSString *chars = event.charactersIgnoringModifiers.lowercaseString;
                if (code == 49) { [view togglePause:nil]; return nil; }      // Space
                if (code == 123) { [view skipBy:-10.0]; return nil; }        // Left
                if (code == 124) { [view skipBy:10.0]; return nil; }         // Right
                if (code == 126) { [view adjustVolume:5.0]; return nil; }    // Up
                if (code == 125) { [view adjustVolume:-5.0]; return nil; }   // Down
                if (code == 53) {                                            // Escape
                    if (view.window.styleMask & NSWindowStyleMaskFullScreen) {
                        [view.window toggleFullScreen:nil];
                        return nil;
                    }
                }
                if ([chars isEqualToString:@"m"]) { [view toggleMute:nil]; return nil; }
                if ([chars isEqualToString:@"a"]) { [view nextAudio:nil]; return nil; }
                if ([chars isEqualToString:@"f"]) { [view fullscreen:nil]; return nil; }
            }
        }
        return event;
    }];
    return self;
}

- (void)attachOsdToView:(NSView *)video {
    osdPill = [[NSVisualEffectView alloc] initWithFrame:NSZeroRect];
    osdPill.translatesAutoresizingMaskIntoConstraints = NO;
    osdPill.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
    osdPill.material = NSVisualEffectMaterialHUDWindow;
    osdPill.blendingMode = NSVisualEffectBlendingModeWithinWindow;
    osdPill.state = NSVisualEffectStateActive;
    osdPill.wantsLayer = YES;
    osdPill.layer.cornerRadius = 15;
    osdPill.layer.borderWidth = 1.0;
    osdPill.layer.borderColor = [[NSColor colorWithWhite:1.0 alpha:0.15] CGColor];
    osdPill.alphaValue = 0.0;
    osdPill.hidden = YES;

    osdLabel = [[NSTextField alloc] initWithFrame:NSZeroRect];
    osdLabel.translatesAutoresizingMaskIntoConstraints = NO;
    [osdLabel setEditable:NO]; [osdLabel setBordered:NO]; [osdLabel setDrawsBackground:NO];
    [osdLabel setFont:[NSFont systemFontOfSize:12.5 weight:NSFontWeightMedium]];
    [osdLabel setTextColor:NSColor.whiteColor];
    [osdLabel setAlignment:NSTextAlignmentCenter];
    [osdPill addSubview:osdLabel];
    [video addSubview:osdPill];

    [NSLayoutConstraint activateConstraints:@[
        [osdPill.topAnchor constraintEqualToAnchor:video.topAnchor constant:36],
        [osdPill.centerXAnchor constraintEqualToAnchor:video.centerXAnchor],
        [osdPill.heightAnchor constraintEqualToConstant:30],
        [osdLabel.leadingAnchor constraintEqualToAnchor:osdPill.leadingAnchor constant:14],
        [osdLabel.trailingAnchor constraintEqualToAnchor:osdPill.trailingAnchor constant:-14],
        [osdLabel.centerYAnchor constraintEqualToAnchor:osdPill.centerYAnchor],
    ]];
}

- (void)handleOsdNotification:(NSNotification *)note {
    NSString *text = note.userInfo[@"text"];
    if (text.length > 0) [self showOsd:text];
}

- (void)showOsd:(NSString *)text {
    if (!osdPill || !osdLabel || !text.length) return;
    [osdLabel setStringValue:text];
    osdPill.hidden = NO;
    [NSAnimationContext runAnimationGroup:^(NSAnimationContext *ctx) {
        ctx.duration = 0.14;
        osdPill.animator.alphaValue = 1.0;
    } completionHandler:nil];
    [osdTimer invalidate];
    [osdTimer release];
    osdTimer = [[NSTimer scheduledTimerWithTimeInterval:1.6 target:self selector:@selector(hideOsd:) userInfo:nil repeats:NO] retain];
}

- (void)hideOsd:(NSTimer *)t {
    (void)t;
    [osdTimer invalidate];
    [osdTimer release];
    osdTimer = nil;
    [NSAnimationContext runAnimationGroup:^(NSAnimationContext *ctx) {
        ctx.duration = 0.28;
        osdPill.animator.alphaValue = 0.0;
    } completionHandler:^{
        if (osdPill.alphaValue <= 0.01) osdPill.hidden = YES;
    }];
}

- (void)setControlsVisible:(BOOL)visible {
    if (controlsVisible == visible) return;
    controlsVisible = visible;
    if (visible) self.hidden = NO;
    [NSAnimationContext runAnimationGroup:^(NSAnimationContext *ctx) {
        ctx.duration = visible ? 0.12 : 0.16;
        ctx.allowsImplicitAnimation = YES;
        self.animator.alphaValue = visible ? 1.0 : 0.0;
    } completionHandler:^{
        if (!controlsVisible) self.hidden = YES;
    }];
}

- (void)viewDidMoveToWindow {
    [super viewDidMoveToWindow];
    [self.window setAcceptsMouseMovedEvents:YES];
}

- (void)togglePause:(id)sender {
    (void)sender;
    const char *cmd[] = {"cycle", "pause", NULL};
    mpv_command_async(player, 0, cmd);
}

- (void)toggleMute:(id)sender {
    (void)sender;
    int muted = 0;
    mpv_get_property(player, "mute", MPV_FORMAT_FLAG, &muted);
    int next = muted ? 0 : 1;
    mpv_set_property_async(player, 0, "mute", MPV_FORMAT_FLAG, &next);
    [self showOsd:next ? @"Muted" : @"Unmuted"];
}

- (void)volume:(id)sender {
    double value = [sender doubleValue];
    mpv_set_property_async(player, 0, "volume", MPV_FORMAT_DOUBLE, &value);
    if (value > 0) {
        int muted = 0;
        mpv_set_property_async(player, 0, "mute", MPV_FORMAT_FLAG, &muted);
    }
}

- (void)adjustVolume:(double)delta {
    double vol = 100.0;
    mpv_get_property(player, "volume", MPV_FORMAT_DOUBLE, &vol);
    vol += delta;
    if (vol < 0) vol = 0;
    if (vol > 100) vol = 100;
    mpv_set_property_async(player, 0, "volume", MPV_FORMAT_DOUBLE, &vol);
    if (vol > 0) {
        int muted = 0;
        mpv_set_property_async(player, 0, "mute", MPV_FORMAT_FLAG, &muted);
    }
    [self showOsd:[NSString stringWithFormat:@"Volume %d%%", (int)llround(vol)]];
}

- (void)skipBy:(double)delta {
    if (timeline.seek) {
        double dur = timeline.duration(timeline.ctx);
        if (dur <= 0) return;
        double pos = timeline.position(timeline.ctx) + delta;
        if (pos < 0) pos = 0;
        if (pos > dur) pos = dur;
        timeline.seek(timeline.ctx, pos);
        [self showOsd:delta < 0 ? @"-10s" : @"+10s"];
    } else {
        int seekable = 0;
        mpv_get_property(player, "seekable", MPV_FORMAT_FLAG, &seekable);
        if (!seekable) return;
        char arg[32];
        snprintf(arg, sizeof(arg), "%.1f", delta);
        const char *cmd[] = {"seek", arg, "relative", NULL};
        mpv_command_async(player, 0, cmd);
        [self showOsd:delta < 0 ? @"-10s" : @"+10s"];
    }
}

- (void)skipBack:(id)sender { (void)sender; [self skipBy:-10.0]; }
- (void)skipForward:(id)sender { (void)sender; [self skipBy:10.0]; }

- (void)seek:(id)sender {
    double value = [sender doubleValue];
    if (timeline.seek) timeline.seek(timeline.ctx, value);
    else mpv_set_property_async(player, 0, "time-pos", MPV_FORMAT_DOUBLE, &value);
}

- (void)nextAudio:(id)sender {
    (void)sender;
    [[NSDistributedNotificationCenter defaultCenter] postNotificationName:kAugmaAudioNotification
                                                                   object:nil
                                                                 userInfo:@{}
                                                       deliverImmediately:YES];
}

- (void)setTimeline:(const struct recording_timeline *)value {
    timeline = value ? *value : (struct recording_timeline){0};
}

- (void)fullscreen:(id)sender {
    (void)sender;
    [self.window toggleFullScreen:nil];
}

- (BOOL)cursorInsideWindow {
    if (!self.window || !self.window.contentView) return NO;
    NSPoint winPt = self.window.mouseLocationOutsideOfEventStream;
    return NSPointInRect(winPt, self.window.contentView.bounds);
}

- (BOOL)cursorInsideControls {
    if (!self.window) return NO;
    NSPoint winPt = self.window.mouseLocationOutsideOfEventStream;
    NSPoint local = [self convertPoint:winPt fromView:nil];
    return NSPointInRect(local, self.bounds);
}

- (void)update:(NSTimer *)sender {
    (void)sender;
    int paused = 0, seekable = 0, muted = 0;
    double position = 0, duration = 0, volume = 100;
    mpv_get_property(player, "pause", MPV_FORMAT_FLAG, &paused);
    mpv_get_property(player, "mute", MPV_FORMAT_FLAG, &muted);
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

    BOOL canSeek = seekable && duration > 0;
    BOOL hasHours = duration >= 3600.0 || position >= 3600.0;

    NSString *action = paused ? @"Play (Space)" : @"Pause (Space)";
    NSImage *playImg = [NSImage imageWithSystemSymbolName:paused ? @"play.fill" : @"pause.fill" accessibilityDescription:action];
    if (@available(macOS 11.0, *)) {
        playImg = [playImg imageWithSymbolConfiguration:[NSImageSymbolConfiguration configurationWithPointSize:18.0 weight:NSFontWeightMedium]];
    }
    [pauseButton setImage:playImg];
    [pauseButton setAccessibilityLabel:action];
    [pauseButton setToolTip:action];

    NSString *volSym = (muted || volume <= 0.5) ? @"speaker.slash.fill" : (volume < 50.0 ? @"speaker.wave.1.fill" : @"speaker.wave.2.fill");
    NSImage *volImg = [NSImage imageWithSystemSymbolName:volSym accessibilityDescription:@"Mute"];
    if (@available(macOS 11.0, *)) {
        volImg = [volImg imageWithSymbolConfiguration:[NSImageSymbolConfiguration configurationWithPointSize:13.5 weight:NSFontWeightMedium]];
    }
    [muteButton setImage:volImg];
    [muteButton setContentTintColor:(muted ? [NSColor systemRedColor] : NSColor.whiteColor)];

    BOOL isFS = (self.window.styleMask & NSWindowStyleMaskFullScreen) != 0;
    NSString *fsSym = isFS ? @"arrow.down.right.and.arrow.up.left" : @"arrow.up.left.and.arrow.down.right";
    NSImage *fsImg = [NSImage imageWithSystemSymbolName:fsSym accessibilityDescription:@"Toggle fullscreen"];
    if (@available(macOS 11.0, *)) {
        fsImg = [fsImg imageWithSymbolConfiguration:[NSImageSymbolConfiguration configurationWithPointSize:13.5 weight:NSFontWeightMedium]];
    }
    [fullscreenButton setImage:fsImg];

    [timeLabel setStringValue:formatTime(position, hasHours)];
    if (canSeek) {
        [durationLabel setStringValue:formatTime(duration, hasHours)];
        [durationLabel setTextColor:[NSColor colorWithWhite:0.78 alpha:1.0]];
    } else {
        [durationLabel setStringValue:@"LIVE"];
        [durationLabel setTextColor:[NSColor colorWithRed:1.0 green:0.42 blue:0.42 alpha:1.0]];
    }

    [seekSlider setEnabled:canSeek];
    [seekSlider setAlphaValue:canSeek ? 1.0 : 0.35];
    [backButton setEnabled:canSeek];
    [forwardButton setEnabled:canSeek];
    [backButton setAlphaValue:canSeek ? 1.0 : 0.35];
    [forwardButton setAlphaValue:canSeek ? 1.0 : 0.35];

    [seekSlider setMaxValue:canSeek ? duration : 1.0];
    if (!seekSlider.tracking) [seekSlider setDoubleValue:canSeek ? position : 0.0];
    if (!volumeSlider.tracking) [volumeSlider setDoubleValue:muted ? 0 : volume];

    NSTimeInterval idle = [NSDate timeIntervalSinceReferenceDate] - lastActivity;
    NSTimeInterval timeout = [self cursorInsideWindow] ? 1.4 : 0.3;
    if (idle > timeout && !seekSlider.tracking && !volumeSlider.tracking && ![self cursorInsideControls]) {
        [self setControlsVisible:NO];
    }
}

- (void)shutdown {
    [[NSDistributedNotificationCenter defaultCenter] removeObserver:self];
    [timer invalidate]; [timer release]; timer = nil;
    [osdTimer invalidate]; [osdTimer release]; osdTimer = nil;
    if (monitor) [NSEvent removeMonitor:monitor];
    monitor = nil;
    [osdPill removeFromSuperview];
}

- (void)dealloc {
    [self shutdown];
    [pauseButton release]; [backButton release]; [forwardButton release];
    [muteButton release]; [audioButton release]; [fullscreenButton release];
    [volumeSlider release]; [seekSlider release];
    [timeLabel release]; [durationLabel release];
    [osdLabel release]; [osdPill release];
    [super dealloc];
}
@end

@interface AugmaWorkerMenu : NSObject
@property (nonatomic, assign) AugmaControls *controls;
@end

@implementation AugmaWorkerMenu
- (void)openFile:(id)sender {
    (void)sender;
    NSOpenPanel *panel = [NSOpenPanel openPanel];
    panel.allowedFileTypes = @[@"ts", @"m2ts", @"mts", @"tlv", @"mmts", @"mmt"];
    if ([panel runModal] == NSModalResponseOK) {
        [[NSDistributedNotificationCenter defaultCenter] postNotificationName:kAugmaOpenNotification
                                                                       object:nil
                                                                     userInfo:@{@"source": panel.URL.path}
                                                           deliverImmediately:YES];
    }
}
- (void)openSource:(id)sender {
    (void)sender;
    [[NSDistributedNotificationCenter defaultCenter] postNotificationName:kAugmaOpenNotification
                                                                   object:nil
                                                                 userInfo:@{}
                                                       deliverImmediately:YES];
}
- (void)quit:(id)sender {
    (void)sender;
    [[NSDistributedNotificationCenter defaultCenter] postNotificationName:kAugmaQuitNotification
                                                                   object:nil
                                                                 userInfo:@{}
                                                       deliverImmediately:YES];
}
- (void)pause:(id)sender { [self.controls togglePause:sender]; }
- (void)mute:(id)sender { [self.controls toggleMute:sender]; }
- (void)nextAudio:(id)sender { [self.controls nextAudio:sender]; }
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
    NSArray *titles = @[@"Augma Player", @"File", @"Edit", @"View", @"Playback", @"Window"];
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
    NSMenuItem *fullscreen = menuAction(menus[3], @"Toggle Full Screen", @selector(fullscreen:), @"f", owner);
    fullscreen.keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagControl;
    menuAction(menus[4], @"Play / Pause", @selector(pause:), @" ", owner);
    menuAction(menus[4], @"Mute", @selector(mute:), @"", owner);
    menuAction(menus[4], @"Next Audio Track", @selector(nextAudio:), @"", owner);
    [menus[4] addItem:NSMenuItem.separatorItem];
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
    AugmaControls *controls = [[AugmaControls alloc] initWithFrame:NSZeroRect player:mpv];
    [video addSubview:controls];
    NSLayoutConstraint *preferredWidth = [controls.widthAnchor constraintEqualToConstant:680];
    preferredWidth.priority = NSLayoutPriorityDefaultHigh;
    [NSLayoutConstraint activateConstraints:@[
        [controls.centerXAnchor constraintEqualToAnchor:video.centerXAnchor],
        [controls.bottomAnchor constraintEqualToAnchor:video.bottomAnchor constant:-20],
        [controls.leadingAnchor constraintGreaterThanOrEqualToAnchor:video.leadingAnchor constant:20],
        [controls.trailingAnchor constraintLessThanOrEqualToAnchor:video.trailingAnchor constant:-20],
        preferredWidth,
        [controls.heightAnchor constraintEqualToConstant:76],
    ]];
    [controls attachOsdToView:video];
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
