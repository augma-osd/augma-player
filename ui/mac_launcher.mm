#import <AppKit/AppKit.h>
#include "transport.h"
#include <memory>
#include <sstream>
#include <string>

static NSString *const kAugmaOpenNotification  = @"org.augma.player.open";
static NSString *const kAugmaQuitNotification  = @"org.augma.player.quit";
static NSString *const kAugmaAudioNotification = @"org.augma.player.audio";
static NSString *const kAugmaOsdNotification   = @"org.augma.player.osd";

static BOOL isStreamURL(NSString *source) {
    return [source rangeOfString:@"://"].location != NSNotFound;
}

static NSString *sourceBadge(NSString *source) {
    if (isStreamURL(source)) {
        NSURL *url = [NSURL URLWithString:source];
        NSString *scheme = url.scheme.uppercaseString;
        return scheme.length ? scheme : @"URL";
    }
    NSString *ext = source.pathExtension.uppercaseString;
    return ext.length ? ext : @"FILE";
}

static NSString *sourceTitle(NSString *source) {
    if (isStreamURL(source)) {
        NSURL *url = [NSURL URLWithString:source];
        if (url.host.length) {
            NSString *path = url.path;
            if (path.length > 1) {
                return [NSString stringWithFormat:@"%@%@", url.host, path];
            }
            return url.host;
        }
        return source;
    }
    NSString *name = source.lastPathComponent;
    return name.length ? name : source;
}

static NSString *sourceSubtitle(NSString *source) {
    if (isStreamURL(source)) return source;
    NSString *dir = source.stringByDeletingLastPathComponent;
    return dir.length ? dir.stringByAbbreviatingWithTildeInPath : source;
}

static NSString *humanErrorSummary(const std::string &event) {
    std::istringstream in(event);
    std::string type;
    unsigned long seq = 0;
    std::string code;
    in >> type >> seq >> code;
    std::string detail;
    std::getline(in, detail);
    if (!detail.empty() && detail.front() == ' ') detail.erase(0, 1);

    NSString *nsCode = code.empty() ? @"ERR_PLAYBACK" : [NSString stringWithUTF8String:code.c_str()];
    NSString *reason = nil;
    NSString *next = @"Press Open to retry.";

    if (code == "ERR_SCRAMBLED") {
        reason = @"Stream is scrambled and cannot be decrypted";
        next = @"Check your CAS/descrambler setup, then retry.";
    } else if (code == "ERR_HTTP") {
        reason = detail.empty()
            ? @"Server returned an HTTP error"
            : [NSString stringWithFormat:@"Server returned %s", detail.c_str()];
        next = @"Verify the stream URL and server status, then retry.";
    } else if (code == "ERR_NETWORK") {
        reason = @"Could not connect to the stream";
        next = @"Check network access and URL, then retry.";
    } else if (code == "ERR_STREAM_EOF") {
        reason = @"Live stream ended unexpectedly";
        next = @"Press Open to reconnect.";
    } else if (code == "ERR_NO_SIGNAL") {
        reason = @"No broadcast signal received";
        next = @"Check tuner or channel availability, then retry.";
    } else if (code == "ERR_PLAYER_EXIT") {
        reason = @"Playback worker exited unexpectedly";
        next = @"Press Open to retry.";
    } else if (!detail.empty()) {
        reason = [NSString stringWithUTF8String:detail.c_str()];
    } else {
        reason = @"Unable to play this media source";
        next = @"Verify the file or URL and press Open to retry.";
    }
    return [NSString stringWithFormat:@"%@ [%@] — %@", reason, nsCode, next];
}

typedef NS_ENUM(NSInteger, LauncherState) {
    LauncherStateIdle = 0,
    LauncherStateOpening,
    LauncherStatePlaying,
    LauncherStateStalled,
    LauncherStateError
};

@protocol AugmaDropDelegate <NSObject>
- (void)dropViewDidReceiveSource:(NSString *)source;
@end

@interface AugmaDropView : NSVisualEffectView
@property (nonatomic, weak) id<AugmaDropDelegate> dropDelegate;
@property (nonatomic, strong) NSView *dropOverlay;
@end

@implementation AugmaDropView
- (instancetype)initWithFrame:(NSRect)frameRect {
    if (!(self = [super initWithFrame:frameRect])) return nil;
    self.material = NSVisualEffectMaterialUnderWindowBackground;
    self.blendingMode = NSVisualEffectBlendingModeBehindWindow;
    self.state = NSVisualEffectStateFollowsWindowActiveState;
    [self registerForDraggedTypes:@[NSPasteboardTypeFileURL, NSPasteboardTypeString]];

    _dropOverlay = [[NSView alloc] initWithFrame:NSZeroRect];
    _dropOverlay.translatesAutoresizingMaskIntoConstraints = NO;
    _dropOverlay.wantsLayer = YES;
    _dropOverlay.layer.cornerRadius = 10;
    _dropOverlay.layer.borderWidth = 2;
    _dropOverlay.layer.borderColor = NSColor.controlAccentColor.CGColor;
    _dropOverlay.layer.backgroundColor = [NSColor.controlAccentColor colorWithAlphaComponent:0.10].CGColor;
    _dropOverlay.hidden = YES;

    NSTextField *hint = [NSTextField labelWithString:@"Drop file or stream URL to open"];
    hint.translatesAutoresizingMaskIntoConstraints = NO;
    hint.font = [NSFont systemFontOfSize:15 weight:NSFontWeightMedium];
    hint.textColor = NSColor.labelColor;
    [_dropOverlay addSubview:hint];
    [NSLayoutConstraint activateConstraints:@[
        [hint.centerXAnchor constraintEqualToAnchor:_dropOverlay.centerXAnchor],
        [hint.centerYAnchor constraintEqualToAnchor:_dropOverlay.centerYAnchor],
    ]];
    return self;
}

- (void)installOverlayOnTop {
    [_dropOverlay removeFromSuperview];
    [self addSubview:_dropOverlay];
    [NSLayoutConstraint activateConstraints:@[
        [_dropOverlay.leadingAnchor constraintEqualToAnchor:self.leadingAnchor constant:12],
        [_dropOverlay.trailingAnchor constraintEqualToAnchor:self.trailingAnchor constant:-12],
        [_dropOverlay.topAnchor constraintEqualToAnchor:self.topAnchor constant:36],
        [_dropOverlay.bottomAnchor constraintEqualToAnchor:self.bottomAnchor constant:-12],
    ]];
}

- (NSString *)extractSourceFromPasteboard:(NSPasteboard *)pb {
    NSArray<NSURL *> *urls = [pb readObjectsForClasses:@[[NSURL class]]
                                               options:@{NSPasteboardURLReadingFileURLsOnlyKey: @YES}];
    if (urls.count > 0 && urls.firstObject.path.length > 0) {
        return urls.firstObject.path;
    }
    NSString *str = [pb stringForType:NSPasteboardTypeString];
    str = [str stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
    if (str.length > 0) return str;
    return nil;
}

- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)sender {
    if ([self extractSourceFromPasteboard:sender.draggingPasteboard]) {
        _dropOverlay.layer.borderColor = NSColor.controlAccentColor.CGColor;
        _dropOverlay.hidden = NO;
        return NSDragOperationCopy;
    }
    return NSDragOperationNone;
}

- (void)draggingExited:(id<NSDraggingInfo>)sender {
    (void)sender;
    _dropOverlay.hidden = YES;
}

- (BOOL)performDragOperation:(id<NSDraggingInfo>)sender {
    _dropOverlay.hidden = YES;
    NSString *source = [self extractSourceFromPasteboard:sender.draggingPasteboard];
    if (source.length > 0) {
        [self.dropDelegate dropViewDidReceiveSource:source];
        return YES;
    }
    return NO;
}
@end

@protocol AugmaHistoryTableDelegate <NSObject>
- (void)historyTableOpenSelected;
- (void)historyTableRemoveSelected;
@end

@interface AugmaHistoryTableView : NSTableView
@property (nonatomic, weak) id<AugmaHistoryTableDelegate> keyDelegate;
@end

@implementation AugmaHistoryTableView
- (void)keyDown:(NSEvent *)event {
    unichar ch = event.charactersIgnoringModifiers.length
        ? [event.charactersIgnoringModifiers characterAtIndex:0] : 0;
    if (ch == '\r' || ch == '\n' || ch == NSEnterCharacter) {
        [self.keyDelegate historyTableOpenSelected];
        return;
    }
    if (ch == NSDeleteCharacter || ch == NSBackspaceCharacter || ch == NSDeleteFunctionKey) {
        [self.keyDelegate historyTableRemoveSelected];
        return;
    }
    [super keyDown:event];
}
@end

@interface MacLauncher : NSObject <NSApplicationDelegate, NSMenuItemValidation,
                                   NSTableViewDataSource, NSTableViewDelegate,
                                   AugmaDropDelegate, AugmaHistoryTableDelegate> {
    std::unique_ptr<Transport> player;
    NSArray *menuObjects;
    NSString *pending;
    NSString *lastSource;
    BOOL ready, received, playing;
    LauncherState currentState;

    NSWindow *window;
    AugmaDropView *rootView;
    NSTextField *sourceInput;
    NSButton *openButton;
    NSButton *clearButton;
    AugmaHistoryTableView *historyTable;
    NSView *emptyStateView;
    NSMutableArray<NSString *> *history;

    NSView *statusDot;
    NSProgressIndicator *statusSpinner;
    NSTextField *statusLabel;
    NSButton *statusActionButton;
    NSView *statusBar;
}
- (void)openFilePanel:(id)sender;
- (void)openURLPanel:(id)sender;
- (void)refreshHistory;
@end

@implementation MacLauncher

- (void)setState:(LauncherState)state message:(NSString *)message {
    currentState = state;
    statusLabel.stringValue = message ?: @"Ready";
    statusLabel.toolTip = message ?: @"Ready";

    NSColor *dotColor = NSColor.tertiaryLabelColor;
    NSColor *barTint = [NSColor.labelColor colorWithAlphaComponent:0.03];
    BOOL spinning = NO;
    NSString *actionTitle = nil;

    switch (state) {
        case LauncherStateIdle:
            dotColor = NSColor.tertiaryLabelColor;
            break;
        case LauncherStateOpening:
            dotColor = NSColor.systemBlueColor;
            spinning = YES;
            break;
        case LauncherStatePlaying:
            dotColor = NSColor.systemGreenColor;
            actionTitle = @"Stop";
            break;
        case LauncherStateStalled:
            dotColor = NSColor.systemOrangeColor;
            barTint = [NSColor.systemOrangeColor colorWithAlphaComponent:0.10];
            actionTitle = @"Stop";
            break;
        case LauncherStateError:
            dotColor = NSColor.systemRedColor;
            barTint = [NSColor.systemRedColor colorWithAlphaComponent:0.10];
            actionTitle = @"Retry";
            break;
    }

    statusDot.layer.backgroundColor = dotColor.CGColor;
    statusDot.hidden = spinning;
    if (spinning) {
        statusSpinner.hidden = NO;
        [statusSpinner startAnimation:nil];
    } else {
        [statusSpinner stopAnimation:nil];
        statusSpinner.hidden = YES;
    }
    statusBar.layer.backgroundColor = barTint.CGColor;
    statusLabel.textColor = (state == LauncherStateError) ? NSColor.systemRedColor : NSColor.secondaryLabelColor;

    if (actionTitle) {
        statusActionButton.title = actionTitle;
        statusActionButton.hidden = NO;
    } else {
        statusActionButton.hidden = YES;
    }
}

- (void)play:(NSString *)source format:(NSString *)format {
    NSString *trimmed = [source stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
    if (trimmed.length == 0) return;
    received = YES;
    if (!ready) { pending = [trimmed copy]; return; }

    lastSource = [trimmed copy];
    sourceInput.stringValue = trimmed;
    [self setState:LauncherStateOpening message:[NSString stringWithFormat:@"Opening %@…", sourceTitle(trimmed)]];

    if (!player->play(trimmed.UTF8String, format.UTF8String)) {
        playing = NO;
        NSString *msg = isStreamURL(trimmed)
            ? @"Could not open stream [ERR_OPEN] — Verify the URL and press Open to retry."
            : @"Could not open local file [ERR_OPEN] — Check that the file exists and is readable.";
        [self setState:LauncherStateError message:msg];
        [window makeKeyAndOrderFront:nil];
    } else {
        playing = YES;
        [history removeObject:trimmed];
        [history insertObject:trimmed atIndex:0];
        if (history.count > 50) [history removeLastObject];
        [[NSUserDefaults standardUserDefaults] setObject:history forKey:@"recentSources"];
        [self refreshHistory];
    }
}

- (void)stopPlayback:(id)sender {
    (void)sender;
    if (player->stop()) {
        playing = NO;
        [self setState:LauncherStateIdle message:@"Stopped"];
        [window makeKeyAndOrderFront:nil];
    }
}

- (void)statusActionClicked:(id)sender {
    (void)sender;
    if (currentState == LauncherStateError) {
        if (lastSource.length > 0) [self play:lastSource format:@"auto"];
        else if (sourceInput.stringValue.length > 0) [self play:sourceInput.stringValue format:@"auto"];
    } else if (playing) {
        [self stopPlayback:nil];
    }
}

- (void)nextAudio:(id)sender {
    (void)sender;
    if (playing) player->audio();
}

- (BOOL)validateMenuItem:(NSMenuItem *)item {
    SEL action = item.action;
    if (action == @selector(stopPlayback:) || action == @selector(nextAudio:)) return playing;
    return YES;
}

- (BOOL)application:(NSApplication *)app openFile:(NSString *)path {
    (void)app;
    [self play:path format:@"auto"];
    return YES;
}

- (void)openFilePanel:(id)sender {
    (void)sender;
    NSOpenPanel *panel = [NSOpenPanel openPanel];
    panel.allowedFileTypes = @[@"ts", @"m2ts", @"mts", @"tlv", @"mmts", @"mmt"];
    panel.message = @"Select a TS or MMT/TLV recording to play";
    if ([panel runModal] == NSModalResponseOK && panel.URL.path.length > 0) {
        [self play:panel.URL.path format:@"auto"];
    }
}

- (void)openURLPanel:(id)sender {
    (void)sender;
    [window makeKeyAndOrderFront:nil];
    [window makeFirstResponder:sourceInput];
    [sourceInput selectText:nil];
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

- (void)workerAudio:(NSNotification *)notification {
    (void)notification;
    [self nextAudio:nil];
}

- (void)dropViewDidReceiveSource:(NSString *)source {
    [self play:source format:@"auto"];
}

- (void)openInput:(id)sender {
    (void)sender;
    if (sourceInput.stringValue.length > 0) {
        [self play:sourceInput.stringValue format:@"auto"];
    }
}

- (void)removeRowClicked:(NSButton *)sender {
    NSInteger row = [historyTable rowForView:sender];
    if (row >= 0 && (NSUInteger)row < history.count) {
        [history removeObjectAtIndex:(NSUInteger)row];
        [[NSUserDefaults standardUserDefaults] setObject:history forKey:@"recentSources"];
        [self refreshHistory];
    }
}

- (void)clearHistory:(id)sender {
    (void)sender;
    if (history.count == 0) return;
    [history removeAllObjects];
    [[NSUserDefaults standardUserDefaults] setObject:history forKey:@"recentSources"];
    [self refreshHistory];
}

- (void)refreshHistory {
    [historyTable reloadData];
    BOOL empty = (history.count == 0);
    emptyStateView.hidden = !empty;
    clearButton.enabled = !empty;
}

- (void)tableDoubleClick:(id)sender {
    (void)sender;
    NSInteger row = historyTable.clickedRow;
    if (row < 0) row = historyTable.selectedRow;
    if (row >= 0 && (NSUInteger)row < history.count) {
        [self play:history[(NSUInteger)row] format:@"auto"];
    }
}

- (void)historyTableOpenSelected {
    NSInteger row = historyTable.selectedRow;
    if (row >= 0 && (NSUInteger)row < history.count) {
        [self play:history[(NSUInteger)row] format:@"auto"];
    }
}

- (void)historyTableRemoveSelected {
    NSInteger row = historyTable.selectedRow;
    if (row >= 0 && (NSUInteger)row < history.count) {
        [history removeObjectAtIndex:(NSUInteger)row];
        [[NSUserDefaults standardUserDefaults] setObject:history forKey:@"recentSources"];
        [self refreshHistory];
    }
}

#pragma mark - Context Menu

- (NSInteger)contextRow {
    NSInteger row = historyTable.clickedRow;
    if (row < 0) row = historyTable.selectedRow;
    return row;
}

- (void)contextOpen:(id)sender {
    (void)sender;
    NSInteger row = [self contextRow];
    if (row >= 0 && (NSUInteger)row < history.count) {
        [self play:history[(NSUInteger)row] format:@"auto"];
    }
}

- (void)contextCopy:(id)sender {
    (void)sender;
    NSInteger row = [self contextRow];
    if (row >= 0 && (NSUInteger)row < history.count) {
        NSPasteboard *pb = NSPasteboard.generalPasteboard;
        [pb clearContents];
        [pb setString:history[(NSUInteger)row] forType:NSPasteboardTypeString];
    }
}

- (void)contextReveal:(id)sender {
    (void)sender;
    NSInteger row = [self contextRow];
    if (row >= 0 && (NSUInteger)row < history.count) {
        NSString *item = history[(NSUInteger)row];
        if (!isStreamURL(item)) {
            [NSWorkspace.sharedWorkspace activateFileViewerSelectingURLs:@[[NSURL fileURLWithPath:item]]];
        }
    }
}

- (void)contextRemove:(id)sender {
    (void)sender;
    NSInteger row = [self contextRow];
    if (row >= 0 && (NSUInteger)row < history.count) {
        [history removeObjectAtIndex:(NSUInteger)row];
        [[NSUserDefaults standardUserDefaults] setObject:history forKey:@"recentSources"];
        [self refreshHistory];
    }
}

- (void)menuNeedsUpdate:(NSMenu *)menu {
    NSInteger row = [self contextRow];
    BOOL valid = (row >= 0 && (NSUInteger)row < history.count);
    BOOL isLocal = valid && !isStreamURL(history[(NSUInteger)row]);
    for (NSMenuItem *item in menu.itemArray) {
        if (item.action == @selector(contextReveal:)) item.enabled = isLocal;
        else if (!item.isSeparatorItem) item.enabled = valid;
    }
}

#pragma mark - NSTableViewDataSource / Delegate

- (NSInteger)numberOfRowsInTableView:(NSTableView *)tableView {
    (void)tableView;
    return (NSInteger)history.count;
}

- (CGFloat)tableView:(NSTableView *)tableView heightOfRow:(NSInteger)row {
    (void)tableView; (void)row;
    return 50.0;
}

- (void)tableViewSelectionDidChange:(NSNotification *)notification {
    (void)notification;
    NSInteger row = historyTable.selectedRow;
    if (row >= 0 && (NSUInteger)row < history.count) {
        sourceInput.stringValue = history[(NSUInteger)row];
    }
}

- (NSView *)tableView:(NSTableView *)tableView viewForTableColumn:(NSTableColumn *)tableColumn row:(NSInteger)row {
    (void)tableColumn;
    NSString *item = history[(NSUInteger)row];
    static NSString *const cellId = @"RecentSourceCell";
    NSTableCellView *cell = [tableView makeViewWithIdentifier:cellId owner:self];

    NSImageView *iconView;
    NSTextField *titleField;
    NSTextField *subtitleField;
    NSTextField *badgeField;
    NSButton *removeBtn;

    if (!cell) {
        cell = [[NSTableCellView alloc] initWithFrame:NSMakeRect(0, 0, 500, 50)];
        cell.identifier = cellId;

        iconView = [[NSImageView alloc] initWithFrame:NSZeroRect];
        iconView.translatesAutoresizingMaskIntoConstraints = NO;
        iconView.tag = 101;
        iconView.symbolConfiguration = [NSImageSymbolConfiguration configurationWithPointSize:16 weight:NSFontWeightRegular];
        iconView.contentTintColor = NSColor.secondaryLabelColor;

        titleField = [NSTextField labelWithString:@""];
        titleField.translatesAutoresizingMaskIntoConstraints = NO;
        titleField.tag = 102;
        titleField.font = [NSFont systemFontOfSize:13 weight:NSFontWeightMedium];
        titleField.textColor = NSColor.labelColor;
        titleField.lineBreakMode = NSLineBreakByTruncatingMiddle;
        [titleField setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow forOrientation:NSLayoutConstraintOrientationHorizontal];

        badgeField = [NSTextField labelWithString:@""];
        badgeField.translatesAutoresizingMaskIntoConstraints = NO;
        badgeField.tag = 103;
        badgeField.font = [NSFont monospacedSystemFontOfSize:10 weight:NSFontWeightSemibold];
        badgeField.textColor = NSColor.secondaryLabelColor;
        badgeField.alignment = NSTextAlignmentCenter;
        badgeField.wantsLayer = YES;
        badgeField.layer.cornerRadius = 4;
        badgeField.layer.backgroundColor = [NSColor.labelColor colorWithAlphaComponent:0.08].CGColor;
        [badgeField setContentHuggingPriority:NSLayoutPriorityRequired forOrientation:NSLayoutConstraintOrientationHorizontal];

        subtitleField = [NSTextField labelWithString:@""];
        subtitleField.translatesAutoresizingMaskIntoConstraints = NO;
        subtitleField.tag = 104;
        subtitleField.font = [NSFont systemFontOfSize:11 weight:NSFontWeightRegular];
        subtitleField.textColor = NSColor.secondaryLabelColor;
        subtitleField.lineBreakMode = NSLineBreakByTruncatingMiddle;
        [subtitleField setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow forOrientation:NSLayoutConstraintOrientationHorizontal];

        removeBtn = [[NSButton alloc] initWithFrame:NSZeroRect];
        removeBtn.translatesAutoresizingMaskIntoConstraints = NO;
        removeBtn.tag = 105;
        removeBtn.bordered = NO;
        removeBtn.imagePosition = NSImageOnly;
        removeBtn.image = [NSImage imageWithSystemSymbolName:@"xmark.circle.fill" accessibilityDescription:@"Remove"];
        removeBtn.contentTintColor = NSColor.tertiaryLabelColor;
        removeBtn.toolTip = @"Remove from history";
        removeBtn.target = self;
        removeBtn.action = @selector(removeRowClicked:);

        [cell addSubview:iconView];
        [cell addSubview:titleField];
        [cell addSubview:badgeField];
        [cell addSubview:subtitleField];
        [cell addSubview:removeBtn];

        [NSLayoutConstraint activateConstraints:@[
            [iconView.leadingAnchor constraintEqualToAnchor:cell.leadingAnchor constant:10],
            [iconView.centerYAnchor constraintEqualToAnchor:cell.centerYAnchor],
            [iconView.widthAnchor constraintEqualToConstant:22],
            [iconView.heightAnchor constraintEqualToConstant:22],

            [titleField.leadingAnchor constraintEqualToAnchor:iconView.trailingAnchor constant:10],
            [titleField.topAnchor constraintEqualToAnchor:cell.topAnchor constant:8],
            [titleField.trailingAnchor constraintLessThanOrEqualToAnchor:badgeField.leadingAnchor constant:-8],

            [badgeField.centerYAnchor constraintEqualToAnchor:titleField.centerYAnchor],
            [badgeField.trailingAnchor constraintEqualToAnchor:removeBtn.leadingAnchor constant:-8],
            [badgeField.widthAnchor constraintGreaterThanOrEqualToConstant:38],
            [badgeField.heightAnchor constraintEqualToConstant:16],

            [subtitleField.leadingAnchor constraintEqualToAnchor:titleField.leadingAnchor],
            [subtitleField.topAnchor constraintEqualToAnchor:titleField.bottomAnchor constant:2],
            [subtitleField.trailingAnchor constraintEqualToAnchor:removeBtn.leadingAnchor constant:-8],

            [removeBtn.trailingAnchor constraintEqualToAnchor:cell.trailingAnchor constant:-8],
            [removeBtn.centerYAnchor constraintEqualToAnchor:cell.centerYAnchor],
            [removeBtn.widthAnchor constraintEqualToConstant:22],
            [removeBtn.heightAnchor constraintEqualToConstant:22],
        ]];
    } else {
        iconView = [cell viewWithTag:101];
        titleField = [cell viewWithTag:102];
        badgeField = [cell viewWithTag:103];
        subtitleField = [cell viewWithTag:104];
    }

    BOOL stream = isStreamURL(item);
    iconView.image = [NSImage imageWithSystemSymbolName:(stream ? @"antenna.radiowaves.left.and.right" : @"film")
                               accessibilityDescription:(stream ? @"Stream" : @"File")];
    titleField.stringValue = sourceTitle(item);
    subtitleField.stringValue = sourceSubtitle(item);
    badgeField.stringValue = [NSString stringWithFormat:@" %@ ", sourceBadge(item)];
    cell.toolTip = item;
    return cell;
}

#pragma mark - Window Construction

- (void)createWindow {
    NSWindowStyleMask style = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                              NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable |
                              NSWindowStyleMaskFullSizeContentView;
    window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 620, 470)
                                         styleMask:style
                                           backing:NSBackingStoreBuffered
                                             defer:NO];
    window.title = @"Augma Player";
    window.titleVisibility = NSWindowTitleHidden;
    window.titlebarAppearsTransparent = YES;
    window.releasedWhenClosed = NO;
    window.minSize = NSMakeSize(500, 360);

    rootView = [[AugmaDropView alloc] initWithFrame:window.contentView.bounds];
    rootView.dropDelegate = self;
    window.contentView = rootView;

    // Header
    NSTextField *appTitle = [NSTextField labelWithString:@"Augma Player"];
    appTitle.translatesAutoresizingMaskIntoConstraints = NO;
    appTitle.font = [NSFont systemFontOfSize:17 weight:NSFontWeightSemibold];
    appTitle.textColor = NSColor.labelColor;
    [rootView addSubview:appTitle];

    // Input bar container
    NSView *inputRow = [[NSView alloc] initWithFrame:NSZeroRect];
    inputRow.translatesAutoresizingMaskIntoConstraints = NO;
    [rootView addSubview:inputRow];

    sourceInput = [[NSTextField alloc] initWithFrame:NSZeroRect];
    sourceInput.translatesAutoresizingMaskIntoConstraints = NO;
    sourceInput.placeholderString = @"Stream URL or local recording (.ts, .m2ts, .tlv, .mmts)";
    sourceInput.bezelStyle = NSTextFieldRoundedBezel;
    sourceInput.font = [NSFont systemFontOfSize:13];
    sourceInput.lineBreakMode = NSLineBreakByTruncatingHead;
    sourceInput.target = self;
    sourceInput.action = @selector(openInput:);
    [inputRow addSubview:sourceInput];

    NSButton *browseBtn = [NSButton buttonWithTitle:@"Browse…" target:self action:@selector(openFilePanel:)];
    browseBtn.translatesAutoresizingMaskIntoConstraints = NO;
    browseBtn.bezelStyle = NSBezelStyleRounded;
    browseBtn.controlSize = NSControlSizeRegular;
    [inputRow addSubview:browseBtn];

    openButton = [NSButton buttonWithTitle:@"Open" target:self action:@selector(openInput:)];
    openButton.translatesAutoresizingMaskIntoConstraints = NO;
    openButton.bezelStyle = NSBezelStyleRounded;
    openButton.keyEquivalent = @"\r";
    [inputRow addSubview:openButton];

    // Section header for Recent
    NSTextField *recentLabel = [NSTextField labelWithString:@"Recent"];
    recentLabel.translatesAutoresizingMaskIntoConstraints = NO;
    recentLabel.font = [NSFont systemFontOfSize:12 weight:NSFontWeightSemibold];
    recentLabel.textColor = NSColor.secondaryLabelColor;
    [rootView addSubview:recentLabel];

    clearButton = [NSButton buttonWithTitle:@"Clear All" target:self action:@selector(clearHistory:)];
    clearButton.translatesAutoresizingMaskIntoConstraints = NO;
    clearButton.bordered = NO;
    clearButton.font = [NSFont systemFontOfSize:12 weight:NSFontWeightRegular];
    clearButton.contentTintColor = NSColor.secondaryLabelColor;
    [rootView addSubview:clearButton];

    // Recent TableView inside rounded container
    NSScrollView *scroll = [[NSScrollView alloc] initWithFrame:NSZeroRect];
    scroll.translatesAutoresizingMaskIntoConstraints = NO;
    scroll.hasVerticalScroller = YES;
    scroll.autohidesScrollers = YES;
    scroll.drawsBackground = NO;
    scroll.borderType = NSNoBorder;
    scroll.wantsLayer = YES;
    scroll.layer.cornerRadius = 10;
    scroll.layer.borderWidth = 1;
    scroll.layer.borderColor = [NSColor.separatorColor colorWithAlphaComponent:0.5].CGColor;
    scroll.layer.backgroundColor = [NSColor.controlBackgroundColor colorWithAlphaComponent:0.55].CGColor;

    historyTable = [[AugmaHistoryTableView alloc] initWithFrame:NSZeroRect];
    historyTable.keyDelegate = self;
    historyTable.dataSource = self;
    historyTable.delegate = self;
    historyTable.headerView = nil;
    historyTable.backgroundColor = NSColor.clearColor;
    historyTable.usesAlternatingRowBackgroundColors = NO;
    historyTable.selectionHighlightStyle = NSTableViewSelectionHighlightStyleRegular;
    if (@available(macOS 11.0, *)) {
        historyTable.style = NSTableViewStyleInset;
    }
    historyTable.intercellSpacing = NSMakeSize(0, 2);
    historyTable.doubleAction = @selector(tableDoubleClick:);
    historyTable.target = self;

    NSTableColumn *col = [[NSTableColumn alloc] initWithIdentifier:@"source"];
    col.resizingMask = NSTableColumnAutoresizingMask;
    [historyTable addTableColumn:col];

    NSMenu *ctxMenu = [[NSMenu alloc] initWithTitle:@"History"];
    ctxMenu.delegate = (id<NSMenuDelegate>)self;
    [ctxMenu addItemWithTitle:@"Open" action:@selector(contextOpen:) keyEquivalent:@""];
    [ctxMenu addItemWithTitle:@"Copy Path / URL" action:@selector(contextCopy:) keyEquivalent:@""];
    [ctxMenu addItemWithTitle:@"Reveal in Finder" action:@selector(contextReveal:) keyEquivalent:@""];
    [ctxMenu addItem:NSMenuItem.separatorItem];
    [ctxMenu addItemWithTitle:@"Remove" action:@selector(contextRemove:) keyEquivalent:@""];
    for (NSMenuItem *mi in ctxMenu.itemArray) {
        if (!mi.isSeparatorItem) mi.target = self;
    }
    historyTable.menu = ctxMenu;

    scroll.documentView = historyTable;
    [rootView addSubview:scroll];

    // Empty state centered over scroll view
    emptyStateView = [[NSView alloc] initWithFrame:NSZeroRect];
    emptyStateView.translatesAutoresizingMaskIntoConstraints = NO;
    NSImageView *emptyIcon = [[NSImageView alloc] initWithFrame:NSZeroRect];
    emptyIcon.translatesAutoresizingMaskIntoConstraints = NO;
    emptyIcon.image = [NSImage imageWithSystemSymbolName:@"film.stack" accessibilityDescription:@"No recent media"];
    emptyIcon.symbolConfiguration = [NSImageSymbolConfiguration configurationWithPointSize:28 weight:NSFontWeightLight];
    emptyIcon.contentTintColor = NSColor.tertiaryLabelColor;

    NSTextField *emptyTitle = [NSTextField labelWithString:@"No recent media"];
    emptyTitle.translatesAutoresizingMaskIntoConstraints = NO;
    emptyTitle.font = [NSFont systemFontOfSize:13 weight:NSFontWeightMedium];
    emptyTitle.textColor = NSColor.secondaryLabelColor;

    NSTextField *emptySub = [NSTextField labelWithString:@"Open a recording, paste a stream URL, or drop a file here"];
    emptySub.translatesAutoresizingMaskIntoConstraints = NO;
    emptySub.font = [NSFont systemFontOfSize:11.5];
    emptySub.textColor = NSColor.tertiaryLabelColor;

    [emptyStateView addSubview:emptyIcon];
    [emptyStateView addSubview:emptyTitle];
    [emptyStateView addSubview:emptySub];
    [rootView addSubview:emptyStateView];

    // Reserved bottom status bar
    statusBar = [[NSView alloc] initWithFrame:NSZeroRect];
    statusBar.translatesAutoresizingMaskIntoConstraints = NO;
    statusBar.wantsLayer = YES;
    statusBar.layer.cornerRadius = 8;
    statusBar.layer.backgroundColor = [NSColor.labelColor colorWithAlphaComponent:0.03].CGColor;
    [rootView addSubview:statusBar];

    statusDot = [[NSView alloc] initWithFrame:NSZeroRect];
    statusDot.translatesAutoresizingMaskIntoConstraints = NO;
    statusDot.wantsLayer = YES;
    statusDot.layer.cornerRadius = 4;
    [statusBar addSubview:statusDot];

    statusSpinner = [[NSProgressIndicator alloc] initWithFrame:NSZeroRect];
    statusSpinner.translatesAutoresizingMaskIntoConstraints = NO;
    statusSpinner.style = NSProgressIndicatorStyleSpinning;
    statusSpinner.controlSize = NSControlSizeSmall;
    statusSpinner.hidden = YES;
    [statusBar addSubview:statusSpinner];

    statusLabel = [NSTextField labelWithString:@"Ready"];
    statusLabel.translatesAutoresizingMaskIntoConstraints = NO;
    statusLabel.font = [NSFont systemFontOfSize:12];
    statusLabel.textColor = NSColor.secondaryLabelColor;
    statusLabel.lineBreakMode = NSLineBreakByTruncatingTail;
    [statusLabel setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow forOrientation:NSLayoutConstraintOrientationHorizontal];
    [statusBar addSubview:statusLabel];

    statusActionButton = [NSButton buttonWithTitle:@"Stop" target:self action:@selector(statusActionClicked:)];
    statusActionButton.translatesAutoresizingMaskIntoConstraints = NO;
    statusActionButton.bezelStyle = NSBezelStyleRounded;
    statusActionButton.controlSize = NSControlSizeSmall;
    statusActionButton.hidden = YES;
    [statusBar addSubview:statusActionButton];

    [NSLayoutConstraint activateConstraints:@[
        [appTitle.topAnchor constraintEqualToAnchor:rootView.topAnchor constant:34],
        [appTitle.leadingAnchor constraintEqualToAnchor:rootView.leadingAnchor constant:20],

        [inputRow.topAnchor constraintEqualToAnchor:appTitle.bottomAnchor constant:14],
        [inputRow.leadingAnchor constraintEqualToAnchor:rootView.leadingAnchor constant:20],
        [inputRow.trailingAnchor constraintEqualToAnchor:rootView.trailingAnchor constant:-20],
        [inputRow.heightAnchor constraintEqualToConstant:30],

        [sourceInput.leadingAnchor constraintEqualToAnchor:inputRow.leadingAnchor],
        [sourceInput.centerYAnchor constraintEqualToAnchor:inputRow.centerYAnchor],
        [sourceInput.trailingAnchor constraintEqualToAnchor:browseBtn.leadingAnchor constant:-8],

        [browseBtn.centerYAnchor constraintEqualToAnchor:inputRow.centerYAnchor],
        [browseBtn.trailingAnchor constraintEqualToAnchor:openButton.leadingAnchor constant:-6],

        [openButton.centerYAnchor constraintEqualToAnchor:inputRow.centerYAnchor],
        [openButton.trailingAnchor constraintEqualToAnchor:inputRow.trailingAnchor],
        [openButton.widthAnchor constraintGreaterThanOrEqualToConstant:68],

        [recentLabel.topAnchor constraintEqualToAnchor:inputRow.bottomAnchor constant:16],
        [recentLabel.leadingAnchor constraintEqualToAnchor:rootView.leadingAnchor constant:22],

        [clearButton.centerYAnchor constraintEqualToAnchor:recentLabel.centerYAnchor],
        [clearButton.trailingAnchor constraintEqualToAnchor:rootView.trailingAnchor constant:-22],

        [scroll.topAnchor constraintEqualToAnchor:recentLabel.bottomAnchor constant:8],
        [scroll.leadingAnchor constraintEqualToAnchor:rootView.leadingAnchor constant:20],
        [scroll.trailingAnchor constraintEqualToAnchor:rootView.trailingAnchor constant:-20],
        [scroll.bottomAnchor constraintEqualToAnchor:statusBar.topAnchor constant:-12],

        [emptyStateView.centerXAnchor constraintEqualToAnchor:scroll.centerXAnchor],
        [emptyStateView.centerYAnchor constraintEqualToAnchor:scroll.centerYAnchor],
        [emptyIcon.topAnchor constraintEqualToAnchor:emptyStateView.topAnchor],
        [emptyIcon.centerXAnchor constraintEqualToAnchor:emptyStateView.centerXAnchor],
        [emptyTitle.topAnchor constraintEqualToAnchor:emptyIcon.bottomAnchor constant:8],
        [emptyTitle.centerXAnchor constraintEqualToAnchor:emptyStateView.centerXAnchor],
        [emptySub.topAnchor constraintEqualToAnchor:emptyTitle.bottomAnchor constant:3],
        [emptySub.centerXAnchor constraintEqualToAnchor:emptyStateView.centerXAnchor],
        [emptySub.bottomAnchor constraintEqualToAnchor:emptyStateView.bottomAnchor],
        [emptySub.leadingAnchor constraintGreaterThanOrEqualToAnchor:emptyStateView.leadingAnchor],
        [emptySub.trailingAnchor constraintLessThanOrEqualToAnchor:emptyStateView.trailingAnchor],

        [statusBar.leadingAnchor constraintEqualToAnchor:rootView.leadingAnchor constant:20],
        [statusBar.trailingAnchor constraintEqualToAnchor:rootView.trailingAnchor constant:-20],
        [statusBar.bottomAnchor constraintEqualToAnchor:rootView.bottomAnchor constant:-16],
        [statusBar.heightAnchor constraintEqualToConstant:36],

        [statusDot.leadingAnchor constraintEqualToAnchor:statusBar.leadingAnchor constant:12],
        [statusDot.centerYAnchor constraintEqualToAnchor:statusBar.centerYAnchor],
        [statusDot.widthAnchor constraintEqualToConstant:8],
        [statusDot.heightAnchor constraintEqualToConstant:8],

        [statusSpinner.centerXAnchor constraintEqualToAnchor:statusDot.centerXAnchor],
        [statusSpinner.centerYAnchor constraintEqualToAnchor:statusDot.centerYAnchor],

        [statusLabel.leadingAnchor constraintEqualToAnchor:statusDot.trailingAnchor constant:10],
        [statusLabel.centerYAnchor constraintEqualToAnchor:statusBar.centerYAnchor],
        [statusLabel.trailingAnchor constraintLessThanOrEqualToAnchor:statusActionButton.leadingAnchor constant:-8],

        [statusActionButton.trailingAnchor constraintEqualToAnchor:statusBar.trailingAnchor constant:-10],
        [statusActionButton.centerYAnchor constraintEqualToAnchor:statusBar.centerYAnchor],
    ]];

    [rootView installOverlayOnTop];
    [self setState:LauncherStateIdle message:@"Ready"];
    [self refreshHistory];
    [window center];
    [window makeKeyAndOrderFront:nil];
}

#pragma mark - Lifecycle & Polling

- (void)applicationDidFinishLaunching:(NSNotification *)notification {
    (void)notification;
    NSArray *items;
    if (![[NSBundle mainBundle] loadNibNamed:@"MainMenu" owner:self topLevelObjects:&items]) {
        [NSApp terminate:nil];
        return;
    }
    menuObjects = [items copy];
    for (id obj in items) {
        if ([obj isKindOfClass:[NSMenu class]]) { NSApp.mainMenu = obj; break; }
    }
    NSString *exe = NSBundle.mainBundle.executablePath;
    NSString *path = [NSString stringWithFormat:@"%@:%s", exe.stringByDeletingLastPathComponent, getenv("PATH") ?: ""];
    setenv("PATH", path.fileSystemRepresentation, 1);

    player = std::make_unique<Transport>();
    if (!player->start(exe.fileSystemRepresentation)) {
        [NSApp terminate:nil];
        return;
    }
    ready = YES;

    NSDistributedNotificationCenter *center = [NSDistributedNotificationCenter defaultCenter];
    [center addObserver:self selector:@selector(workerOpen:) name:kAugmaOpenNotification object:nil];
    [center addObserver:self selector:@selector(workerQuit:) name:kAugmaQuitNotification object:nil];
    [center addObserver:self selector:@selector(workerAudio:) name:kAugmaAudioNotification object:nil];

    history = [[[NSUserDefaults standardUserDefaults] arrayForKey:@"recentSources"] mutableCopy];
    if (!history) history = [[NSMutableArray alloc] init];

    [self createWindow];
    [NSTimer scheduledTimerWithTimeInterval:0.12 target:self selector:@selector(tick:) userInfo:nil repeats:YES];
    if (pending) [self play:pending format:@"auto"];
}

- (BOOL)applicationShouldHandleReopen:(NSApplication *)app hasVisibleWindows:(BOOL)visible {
    (void)app;
    if (ready && !visible) {
        [window makeKeyAndOrderFront:nil];
        [NSApp activateIgnoringOtherApps:YES];
    }
    return YES;
}

- (void)postOsdText:(NSString *)text {
    [[NSDistributedNotificationCenter defaultCenter] postNotificationName:kAugmaOsdNotification
                                                                   object:nil
                                                                 userInfo:@{@"text": text}
                                                       deliverImmediately:YES];
}

- (void)tick:(id)sender {
    (void)sender;
    for (;;) {
        std::string event = player->poll();
        if (event.empty()) break;

        if (event.rfind("READY ", 0) == 0) {
            [self setState:LauncherStateOpening message:@"Opening stream…"];
        } else if (event.rfind("FIRST_FRAME ", 0) == 0 || event.rfind("VIDEO_RESUMED ", 0) == 0) {
            playing = YES;
            [self setState:LauncherStatePlaying message:@"Playing"];
            [window orderOut:nil];
        } else if (event.rfind("VIDEO_STALLED ", 0) == 0) {
            [self setState:LauncherStateStalled message:@"Playback interrupted — waiting for stream…"];
        } else if (event.rfind("DESKTOP_CLOSED ", 0) == 0 || event.rfind("CLOSED ", 0) == 0) {
            playing = NO;
            if (currentState != LauncherStateError) {
                [self setState:LauncherStateIdle message:@"Ready"];
            }
            [window makeKeyAndOrderFront:nil];
            [NSApp activateIgnoringOtherApps:YES];
        } else if (event.rfind("AUDIO ", 0) == 0) {
            std::istringstream in(event.substr(6));
            int idx = 0, cnt = 0;
            if (in >> idx >> cnt && cnt > 0) {
                NSString *osd = [NSString stringWithFormat:@"Audio %d / %d", idx, cnt];
                [self postOsdText:osd];
            }
        } else if (event.rfind("MONO ", 0) == 0) {
            int mode = atoi(event.c_str() + 5);
            NSString *label = mode == 1 ? @"Audio: Main" : mode == 2 ? @"Audio: Secondary" : @"Audio: Dual Stereo";
            [self postOsdText:label];
        } else if (event.rfind("ERROR ", 0) == 0 || event.rfind("STREAM_ERROR ", 0) == 0) {
            playing = NO;
            [self setState:LauncherStateError message:humanErrorSummary(event)];
            [window makeKeyAndOrderFront:nil];
            [NSApp activateIgnoringOtherApps:YES];
        }
    }
}

- (void)applicationWillTerminate:(NSNotification *)n {
    (void)n;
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
        if (argc == 2 && argv[1][0] != '-') {
            [delegate play:[NSString stringWithUTF8String:argv[1]] format:@"auto"];
        }
        [NSApp run];
        NSApp.delegate = nil;
    }
    return 0;
}
