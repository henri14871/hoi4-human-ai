// Human AI settings window for macOS: the counterpart of app/HumanAI.cs.
// The mod (libsteam_api.dylib in the game folder) opens it when Hearts of Iron IV starts
// ("--pid <game pid>"). It edits human_ai.ini next to it, which the mod re-reads within a second,
// and closes when the game exits.
#import <Cocoa/Cocoa.h>

#include <signal.h>
#include <sys/stat.h>

#include <string>
#include <vector>

#include "ini.h"

struct Row {
    const char* key;  // must match kCategoryKeys in native/mac/src/hai_mac.cpp
    NSString* name;
    NSString* detail;
};
static const Row kGovernment[] = {
    {"foreign", @"Diplomacy", @"Guarantees, factions, wars, lend-lease"},
    {"political", @"Politics", @"National focus, laws, advisors, scientists"},
    {"interior", @"Economy", @"Trade, garrisons, equipment and ship designs"},
};
static const Row kForces[] = {
    {"land", @"Land forces", @"Fronts, armies, army groups, invasions"},
    {"air", @"Air force", @"Air bases and air missions"},
    {"navy", @"Navy", @"Naval objectives and fleets"},
    {"volunteers", @"Volunteers", @"Volunteer forces sent abroad"},
};
static const Row kIntelligence[] = {
    {"cryptology", @"Cryptology", @"Code breaking"},
};

static NSColor* RGB(int r, int g, int b) { return [NSColor colorWithSRGBRed:r / 255.0 green:g / 255.0 blue:b / 255.0 alpha:1]; }
#define CBg RGB(23, 25, 22)
#define CPanel RGB(34, 36, 30)
#define CText RGB(235, 230, 214)
#define CMuted RGB(148, 145, 132)
#define CBrass RGB(199, 168, 97)
#define CBad RGB(214, 110, 96)
#define CGood RGB(150, 190, 110)

static NSString* const kNoPack = @"None (vanilla AI)";

// One-click combinations. keys: the areas the AI runs; everything else goes back to you.
struct Preset {
    NSString* title;
    const char* keys;
};
static const Preset kPresets[] = {
    {@"Armed forces: land, air, navy", "land air navy"},
    {@"Armed forces and volunteers", "land air navy volunteers"},
    {@"Air and navy only", "air navy"},
    {@"Home front: politics, economy", "political interior"},
    {@"Everything except diplomacy", "political interior land air navy volunteers cryptology"},
    {@"Everything except land forces", "foreign political interior air navy volunteers cryptology"},
};
static const char* const kAllKeys[] = {"foreign", "political", "interior", "land", "air", "navy", "volunteers", "cryptology"};
static const CGFloat kWidth = 380, kMargin = 16, kInner = kWidth - 2 * kMargin;

static long long WriteTime(const std::string& path) {
    struct stat st;
    if (stat(path.c_str(), &st) != 0) return 0;
    return (long long)st.st_mtimespec.tv_sec * 1000000000LL + st.st_mtimespec.tv_nsec;
}

// Top-left origin, so the layout code can count down the window like the Windows one does.
@interface FlippedView : NSView
@end
@implementation FlippedView
- (BOOL)isFlipped { return YES; }
@end

@interface AppDelegate : NSObject <NSApplicationDelegate, NSWindowDelegate>
@end

@implementation AppDelegate {
    pid_t _game;
    std::string _dir, _ini, _status, _packs;
    NSPanel* _window;
    NSView* _content;
    NSTextField* _statusLabel;
    NSTextField* _noteLabel;
    NSTextField* _packLabel;
    NSButton* _awayButton;
    NSPopUpButton* _presetBox;
    NSButton* _enabledBox;
    NSButton* _topBox;
    NSButton* _panelBox;
    NSButton* _launchBox;
    NSPopUpButton* _packBox;
    NSPopUpButton* _dataBox;
    NSMutableDictionary<NSString*, NSSegmentedControl*>* _toggles;
    long long _iniTime;
    CGFloat _y;
}

- (instancetype)initWithGame:(pid_t)game dir:(std::string)dir {
    if ((self = [super init])) {
        _game = game;
        _dir = dir;
        _ini = dir + "/human_ai.ini";
        _status = dir + "/human_ai_status.ini";
        _packs = dir + "/human_ai_packs";
        _toggles = [NSMutableDictionary dictionary];
    }
    return self;
}

- (NSTextField*)label:(NSString*)text size:(CGFloat)size bold:(BOOL)bold color:(NSColor*)color height:(CGFloat)h {
    NSTextField* l = [NSTextField wrappingLabelWithString:text];
    l.font = bold ? [NSFont boldSystemFontOfSize:size] : [NSFont systemFontOfSize:size];
    l.textColor = color;
    l.selectable = NO;
    l.frame = NSMakeRect(kMargin, _y, kInner, h);
    [_content addSubview:l];
    _y += h;
    return l;
}

- (NSButton*)check:(NSString*)title action:(SEL)action {
    NSButton* b = [NSButton checkboxWithTitle:title target:self action:action];
    b.frame = NSMakeRect(kMargin, _y, kInner, 20);
    [_content addSubview:b];
    _y += 28;
    return b;
}

- (void)group:(NSString*)name rows:(const Row*)rows count:(int)count {
    [self label:name.uppercaseString size:10.5 bold:YES color:CBrass height:18];
    for (int i = 0; i < count; ++i) {
        NSBox* row = [[NSBox alloc] initWithFrame:NSMakeRect(kMargin, _y, kInner, 44)];
        row.boxType = NSBoxCustom;
        row.borderWidth = 0;
        row.cornerRadius = 6;
        row.fillColor = CPanel;
        row.contentViewMargins = NSZeroSize;
        FlippedView* in = [[FlippedView alloc] initWithFrame:NSMakeRect(0, 0, kInner, 44)];
        row.contentView = in;

        NSTextField* title = [NSTextField labelWithString:rows[i].name];
        title.font = [NSFont boldSystemFontOfSize:13];
        title.textColor = CText;
        title.frame = NSMakeRect(10, 5, 220, 17);
        NSTextField* detail = [NSTextField labelWithString:rows[i].detail];
        detail.font = [NSFont systemFontOfSize:10.5];
        detail.textColor = CMuted;
        detail.frame = NSMakeRect(10, 23, 230, 15);

        NSSegmentedControl* seg = [NSSegmentedControl segmentedControlWithLabels:@[ @"You", @"AI" ]
                                                                    trackingMode:NSSegmentSwitchTrackingSelectOne
                                                                          target:self
                                                                          action:@selector(toggled:)];
        seg.frame = NSMakeRect(kInner - 100, 10, 90, 24);
        NSString* key = @(rows[i].key);
        seg.identifier = key;
        _toggles[key] = seg;

        [in addSubview:title];
        [in addSubview:detail];
        [in addSubview:seg];
        [_content addSubview:row];
        _y += 48;
    }
    _y += 6;
}

- (void)build {
    _content = [[FlippedView alloc] initWithFrame:NSMakeRect(0, 0, kWidth, 800)];
    _y = 14;
    [self label:@"Human AI" size:19 bold:YES color:CBrass height:28];
    _statusLabel = [self label:@"" size:12 bold:NO color:CMuted height:20];
    _noteLabel = [self label:@"" size:10.5 bold:NO color:CMuted height:30];
    _y += 2;
    _enabledBox = [self check:@"Enabled" action:@selector(enabledChanged:)];
    _y += 2;

    [self group:@"Government" rows:kGovernment count:3];
    [self group:@"Armed forces" rows:kForces count:4];
    [self group:@"Intelligence" rows:kIntelligence count:1];

    NSButton* allAI = [NSButton buttonWithTitle:@"All to AI" target:self action:@selector(allToAI:)];
    allAI.frame = NSMakeRect(kMargin - 4, _y, kInner / 2 + 2, 30);
    NSButton* allMe = [NSButton buttonWithTitle:@"All to me" target:self action:@selector(allToMe:)];
    allMe.frame = NSMakeRect(kMargin + kInner / 2 + 2, _y, kInner / 2 + 2, 30);
    [_content addSubview:allAI];
    [_content addSubview:allMe];
    _y += 32;

    // Presets: a pull-down whose first item is its title.
    _presetBox = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(kMargin - 2, _y + 2, kInner / 2 + 2, 26) pullsDown:YES];
    [_presetBox addItemWithTitle:@"Presets"];
    for (const Preset& p : kPresets) [_presetBox addItemWithTitle:p.title];
    _presetBox.target = self;
    _presetBox.action = @selector(presetChosen:);
    // Away: hand everything to the AI for a while, then get your own split back with one click.
    _awayButton = [NSButton buttonWithTitle:@"Away: AI runs it all" target:self action:@selector(awayToggled:)];
    _awayButton.frame = NSMakeRect(kMargin + kInner / 2 + 2, _y, kInner / 2 + 2, 30);
    [_content addSubview:_presetBox];
    [_content addSubview:_awayButton];
    _y += 44;

    [self label:@"AI PACK (OPTIONAL)" size:10.5 bold:YES color:CBrass height:20];
    _packBox = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(kMargin - 2, _y, kInner - 92, 26) pullsDown:NO];
    _packBox.target = self;
    _packBox.action = @selector(packChanged:);
    NSButton* open = [NSButton buttonWithTitle:@"Folder" target:self action:@selector(openPacks:)];
    open.frame = NSMakeRect(kMargin + kInner - 90, _y - 2, 94, 30);
    [_content addSubview:_packBox];
    [_content addSubview:open];
    _y += 32;
    _packLabel = [self label:@"" size:11 bold:NO color:CMuted height:58];
    _dataBox = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(kMargin - 2, _y, kInner + 4, 26) pullsDown:NO];
    // pack_data: 0 off, 1 everything (single-player only), 2 multiplayer-safe strategies for your AI.
    [_dataBox addItemsWithTitles:@[
        @"Strategies, templates, designs: off", @"All of them (single-player only)",
        @"Strategies for your AI only (multiplayer-safe)"
    ]];
    _dataBox.target = self;
    _dataBox.action = @selector(dataChanged:);
    [_content addSubview:_dataBox];
    _y += 30;
    [self label:@"Takes effect when you restart the game." size:11 bold:NO color:CMuted height:22];
    _y += 4;

    _topBox = [self check:@"Keep on top of the game" action:@selector(topChanged:)];
    _panelBox = [self check:@"Human AI panel inside the game (restart)" action:@selector(panelChanged:)];
    [self label:@"Like a mod, it changes the game's checksum. Turn it off for multiplayer with players who "
                @"don't have Human AI."
           size:10.5 bold:NO color:CMuted height:30];
    _launchBox = [self check:@"Open this window when the game starts" action:@selector(launchChanged:)];
    NSButton* log = [NSButton buttonWithTitle:@"Open log" target:self action:@selector(openLog:)];
    log.frame = NSMakeRect(kMargin - 4, _y, kInner / 2 + 2, 30);
    NSButton* folder = [NSButton buttonWithTitle:@"Game folder" target:self action:@selector(openGameFolder:)];
    folder.frame = NSMakeRect(kMargin + kInner / 2 + 2, _y, kInner / 2 + 2, 30);
    [_content addSubview:log];
    [_content addSubview:folder];
    _y += 38;
    [self label:@"Closes by itself when the game exits. Each save's in-game panel choices take over when it "
                @"loads."
           size:11 bold:NO color:CMuted height:32];
    _y += 12;

    [_content setFrameSize:NSMakeSize(kWidth, _y)];
    _window = [[NSPanel alloc] initWithContentRect:NSMakeRect(0, 0, kWidth, _y)
                                         styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                                   NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskNonactivatingPanel
                                           backing:NSBackingStoreBuffered
                                             defer:NO];
    _window.title = @"Human AI";
    _window.backgroundColor = CBg;
    _window.hidesOnDeactivate = NO;
    _window.becomesKeyOnlyIfNeeded = YES;
    _window.releasedWhenClosed = NO;
    _window.delegate = self;
    _window.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces | NSWindowCollectionBehaviorFullScreenAuxiliary;
    if (@available(macOS 10.14, *)) _window.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
    _window.contentView = _content;
    [_window setFrameAutosaveName:@"HumanAISettings"];
    if (![_window setFrameUsingName:@"HumanAISettings"]) {
        NSRect s = NSScreen.mainScreen.visibleFrame;
        [_window setFrameTopLeftPoint:NSMakePoint(NSMaxX(s) - kWidth - 24, NSMaxY(s) - 24)];
    }
}

- (void)setKey:(const char*)key value:(const std::string&)value {
    ini::Set(_ini, "human_ai", key, value);
    _iniTime = WriteTime(_ini);
}

- (void)toggled:(NSSegmentedControl*)seg {
    [self endAway];  // a choice made by hand replaces whatever "away" would have restored
    [self setKey:seg.identifier.UTF8String value:seg.selectedSegment == 1 ? "1" : "0"];
}
- (void)enabledChanged:(NSButton*)b { [self setKey:"enabled" value:b.state == NSControlStateValueOn ? "1" : "0"]; }
- (void)dataChanged:(NSPopUpButton*)p { [self setKey:"pack_data" value:std::to_string((int)p.indexOfSelectedItem)]; }
- (void)allToAI:(id)sender { [self setAll:true]; }
- (void)allToMe:(id)sender { [self setAll:false]; }

- (void)setAll:(bool)ai {
    [self endAway];
    for (NSString* key in _toggles) ini::Set(_ini, "human_ai", key.UTF8String, ai ? "1" : "0");
    [self loadFromIni];
}

- (void)presetChosen:(NSPopUpButton*)p {
    NSInteger i = p.indexOfSelectedItem - 1;  // item 0 is the title
    if (i < 0 || i >= (NSInteger)(sizeof(kPresets) / sizeof(kPresets[0]))) return;
    [self endAway];
    const std::string keys = std::string(" ") + kPresets[i].keys + " ";
    for (const char* key : kAllKeys)
        ini::Set(_ini, "human_ai", key, keys.find(std::string(" ") + key + " ") != std::string::npos ? "1" : "0");
    [self loadFromIni];
}

// Away mode keeps your own split in [app] away_<area> while the AI runs everything.
- (bool)away { return ini::GetInt(_ini, "app", "away", 0) != 0; }
- (void)endAway {
    if ([self away]) ini::Set(_ini, "app", "away", "0");
}

- (void)awayToggled:(id)sender {
    if ([self away]) {
        for (const char* key : kAllKeys) {
            const std::string saved = std::string("away_") + key;
            ini::Set(_ini, "human_ai", key, ini::GetInt(_ini, "app", saved.c_str(), 0) ? "1" : "0");
        }
        ini::Set(_ini, "app", "away", "0");
    } else {
        for (const char* key : kAllKeys) {
            const std::string saved = std::string("away_") + key;
            ini::Set(_ini, "app", saved.c_str(), ini::GetInt(_ini, "human_ai", key, 0) ? "1" : "0");
            ini::Set(_ini, "human_ai", key, "1");
        }
        ini::Set(_ini, "app", "away", "1");
    }
    [self loadFromIni];
}

- (void)openLog:(id)sender {
    [NSWorkspace.sharedWorkspace openURL:[NSURL fileURLWithPath:@((_dir + "/human_ai.log").c_str())]];
}
- (void)openGameFolder:(id)sender {
    [NSWorkspace.sharedWorkspace openURL:[NSURL fileURLWithPath:@(_dir.c_str()) isDirectory:YES]];
}

- (void)packChanged:(NSPopUpButton*)p {
    NSString* pick = p.titleOfSelectedItem;
    [self setKey:"ai_pack" value:[pick isEqualToString:kNoPack] ? "" : pick.UTF8String];
}

- (void)openPacks:(id)sender {
    NSString* path = @(_packs.c_str());
    [NSFileManager.defaultManager createDirectoryAtPath:path withIntermediateDirectories:YES attributes:nil error:nil];
    [NSWorkspace.sharedWorkspace openURL:[NSURL fileURLWithPath:path isDirectory:YES]];
    [self fillPacks];
}

- (void)topChanged:(NSButton*)b {
    ini::Set(_ini, "app", "keep_on_top", b.state == NSControlStateValueOn ? "1" : "0");
    _iniTime = WriteTime(_ini);
    [self applyLevel];
}

- (void)panelChanged:(NSButton*)b { [self setKey:"ingame_panel" value:b.state == NSControlStateValueOn ? "1" : "0"]; }
- (void)launchChanged:(NSButton*)b { [self setKey:"launch_app" value:b.state == NSControlStateValueOn ? "1" : "0"]; }

- (void)applyLevel { _window.level = _topBox.state == NSControlStateValueOn ? NSFloatingWindowLevel : NSNormalWindowLevel; }

static bool IsDir(NSString* path) {
    BOOL dir = NO;
    return [NSFileManager.defaultManager fileExistsAtPath:path isDirectory:&dir] && dir;
}

// Which AI database folders the pack brings (loaded by the mod at game start).
- (NSString*)packAIFolders:(NSString*)pack {
    NSString* common = [[@(_packs.c_str()) stringByAppendingPathComponent:pack] stringByAppendingPathComponent:@"common"];
    NSMutableArray* parts = [NSMutableArray array];
    if (IsDir([common stringByAppendingPathComponent:@"ai_strategy"]) ||
        IsDir([common stringByAppendingPathComponent:@"ai_strategy_plans"]))
        [parts addObject:@"strategies"];
    if (IsDir([common stringByAppendingPathComponent:@"ai_templates"])) [parts addObject:@"division templates"];
    if (IsDir([common stringByAppendingPathComponent:@"ai_equipment"])) [parts addObject:@"equipment designs"];
    if (IsDir([common stringByAppendingPathComponent:@"ai_areas"])) [parts addObject:@"areas"];
    return [parts componentsJoinedByString:@", "];
}

- (void)fillPacks {
    NSString* current = @(ini::GetString(_ini, "human_ai", "ai_pack", "").c_str());
    [_packBox removeAllItems];
    [_packBox addItemWithTitle:kNoPack];
    NSString* root = @(_packs.c_str());
    NSArray* names = [[NSFileManager.defaultManager contentsOfDirectoryAtPath:root error:nil]
        sortedArrayUsingSelector:@selector(caseInsensitiveCompare:)];
    for (NSString* name in names)
        if (![name hasPrefix:@"."] && IsDir([root stringByAppendingPathComponent:name])) [_packBox addItemWithTitle:name];
    if (current.length && ![_packBox itemWithTitle:current]) [_packBox addItemWithTitle:current];
    [_packBox selectItemWithTitle:current.length ? current : kNoPack];
}

- (void)loadFromIni {
    [self fillPacks];
    _enabledBox.state = ini::GetInt(_ini, "human_ai", "enabled", 1) ? NSControlStateValueOn : NSControlStateValueOff;
    for (NSString* key in _toggles) _toggles[key].selectedSegment = ini::GetInt(_ini, "human_ai", key.UTF8String, 0) ? 1 : 0;
    _topBox.state = ini::GetInt(_ini, "app", "keep_on_top", 1) ? NSControlStateValueOn : NSControlStateValueOff;
    _panelBox.state = ini::GetInt(_ini, "human_ai", "ingame_panel", 1) ? NSControlStateValueOn : NSControlStateValueOff;
    _launchBox.state = ini::GetInt(_ini, "human_ai", "launch_app", 0) ? NSControlStateValueOn : NSControlStateValueOff;
    int mode = ini::GetInt(_ini, "human_ai", "pack_data", 1);
    [_dataBox selectItemAtIndex:mode < 0 || mode > 2 ? 1 : mode];
    _awayButton.title = [self away] ? @"I'm back: restore mine" : @"Away: AI runs it all";
    [self applyLevel];
    _iniTime = WriteTime(_ini);
}

- (void)tick:(NSTimer*)timer {
    if (kill(_game, 0) != 0 && errno == ESRCH) {
        [NSApp terminate:nil];
        return;
    }
    // Edited by hand, or from the in-game panel, while open: pick it up.
    if (WriteTime(_ini) != _iniTime) [self loadFromIni];

    NSString* pick = @(ini::GetString(_ini, "human_ai", "ai_pack", "").c_str());
    NSString* applied = @(ini::GetString(_status, "pack", "name", "").c_str());
    const bool ours = ini::GetInt(_status, "status", "pid", 0) == _game;
    NSString* text;
    if (!pick.length) {
        text = @"Vanilla AI. Drop an AI mod's folder into human_ai_packs to use it.";
    } else {
        NSString* ai = [self packAIFolders:pick];
        NSString* extra = ai.length ? [NSString stringWithFormat:@" Its %@ load when the game starts (restart to change).", ai] : @"";
        text = [applied isEqualToString:pick]
                   ? [NSString stringWithFormat:@"%@: %d AI settings applied, %d gameplay settings ignored.%@", pick,
                                                ini::GetInt(_status, "pack", "applied", 0),
                                                ini::GetInt(_status, "pack", "ignored", 0), extra]
                   : [NSString stringWithFormat:@"%@: settings apply when a game is loaded.%@", pick, extra];
    }
    NSColor* color = CMuted;
    if (ours && ini::GetInt(_status, "pack", "mp_warning", 0)) {
        text = @"Multiplayer with all of the pack's strategies loaded: this will desync. Choose \"Strategies for your AI "
               @"only\" below and restart the game before playing online.";
        color = CBad;
    }
    _packLabel.stringValue = text;
    _packLabel.textColor = color;

    const std::string state = ini::GetString(_status, "status", "state", "");
    if (!ours) {
        _statusLabel.stringValue = @"Waiting for the game to load Human AI...";
        _statusLabel.textColor = CMuted;
    } else if (state == "active") {
        const bool engine = ini::GetInt(_status, "status", "engine_flag", 0) != 0;
        const std::string role = ini::GetString(_status, "status", "role", "");
        int handed = 0;
        for (const char* key : kAllKeys) handed += ini::GetInt(_ini, "human_ai", key, 0) != 0;
        if (!ini::GetInt(_ini, "human_ai", "enabled", 1)) _statusLabel.stringValue = @"Switched off: the game is vanilla.";
        else if (role == "none") _statusLabel.stringValue = @"Ready. Load a game to start.";
        else if (!handed) _statusLabel.stringValue = @"Active: you control everything.";
        else if (engine || role == "host" || role == "client")
            _statusLabel.stringValue = [NSString stringWithFormat:@"Active: the AI is running %d of 8 areas%s.", handed,
                                                                  role == "host" ? " (hosting)" : role == "client" ? " (multiplayer)" : ""];
        else _statusLabel.stringValue = @"Active: the AI takes over in a moment...";
        _statusLabel.textColor = CGood;
    } else if (state == "unsupported") {
        _statusLabel.stringValue = @"This game version isn't supported yet. The game is vanilla.";
        _statusLabel.textColor = CBad;
    } else if (state == "stood_down") {
        _statusLabel.stringValue = @"Stood down after an internal check. See human_ai.log.";
        _statusLabel.textColor = CBad;
    }

    // Parts this game version doesn't support (the rest still works).
    NSMutableArray<NSString*>* notes = [NSMutableArray array];
    if (ours && state == "active") {
        if (!ini::GetInt(_status, "status", "air_navy_split", 1)) [notes addObject:@"Air and navy follow land forces on this game version."];
        if (!ini::GetInt(_status, "status", "multiplayer", 1)) [notes addObject:@"Multiplayer: no AI help on this game version."];
        if (!ini::GetInt(_status, "status", "packs", 1)) [notes addObject:@"AI packs can't be applied on this game version."];
    }
    if ([self away]) [notes insertObject:@"Away mode: the AI runs everything until you come back." atIndex:0];
    _noteLabel.stringValue = [notes componentsJoinedByString:@" "];
}

- (void)applicationDidFinishLaunching:(NSNotification*)note {
    [self build];
    [self loadFromIni];
    [self tick:nil];
    [_window orderFrontRegardless];
    // --snapshot <file.png>: draw the window's contents to a picture and quit (to check the layout
    // without the game, and on machines where nothing can be seen).
    NSArray<NSString*>* args = NSProcessInfo.processInfo.arguments;
    NSUInteger snap = [args indexOfObject:@"--snapshot"];
    if (snap != NSNotFound && snap + 1 < args.count) {
        NSView* frame = _content.superview ?: _content;  // includes the window background
        [frame displayIfNeeded];
        NSBitmapImageRep* rep = [frame bitmapImageRepForCachingDisplayInRect:frame.bounds];
        [frame cacheDisplayInRect:frame.bounds toBitmapImageRep:rep];
        [[rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:args[snap + 1] atomically:YES];
        [NSApp terminate:nil];
        return;
    }
    [NSTimer scheduledTimerWithTimeInterval:0.5 target:self selector:@selector(tick:) userInfo:nil repeats:YES];
}

// Opened again (the game restarted, or a double-click): show the one window.
- (BOOL)applicationShouldHandleReopen:(NSApplication*)app hasVisibleWindows:(BOOL)visible {
    [_window orderFrontRegardless];
    return NO;
}

- (void)windowWillClose:(NSNotification*)note { [NSApp terminate:nil]; }
@end

// The running game, when we weren't told its pid (the window was opened by hand).
static pid_t FindGame() {
    for (NSRunningApplication* app in NSWorkspace.sharedWorkspace.runningApplications)
        if ([app.executableURL.lastPathComponent isEqualToString:@"hoi4"]) return app.processIdentifier;
    return 0;
}

int main(int argc, char** argv) {
    @autoreleasepool {
        pid_t game = 0;
        // HumanAI.app sits in the game folder, next to human_ai.ini.
        std::string dir = NSBundle.mainBundle.bundlePath.stringByDeletingLastPathComponent.UTF8String;
        for (int i = 1; i + 1 < argc; ++i) {
            if (!strcmp(argv[i], "--pid")) game = (pid_t)atoi(argv[i + 1]);
            if (!strcmp(argv[i], "--dir")) dir = argv[i + 1];
        }
        NSApplication* app = NSApplication.sharedApplication;
        app.activationPolicy = NSApplicationActivationPolicyAccessory;
        if (game <= 0 || (kill(game, 0) != 0 && errno == ESRCH)) game = FindGame();
        if (game <= 0) {
            NSAlert* alert = [[NSAlert alloc] init];
            alert.messageText = @"Hearts of Iron IV isn't running.";
            alert.informativeText = @"Human AI opens this window by itself when you start the game.";
            [app activateIgnoringOtherApps:YES];
            [alert runModal];
            return 0;
        }
        AppDelegate* delegate = [[AppDelegate alloc] initWithGame:game dir:dir];
        app.delegate = delegate;
        [app run];
    }
    return 0;
}
