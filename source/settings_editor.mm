// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Project-instance editor only. VST3 owns the window and calls the view on the UI thread.
#include "public.sdk/source/common/pluginview.h"
#include "compat.h"
#include "mcp_server.h"
#include "project_api.h"
#include "tool_access.h"
#include "tools.h"
#import <AppKit/AppKit.h>
#include <sys/file.h>
#include <unistd.h>

namespace {
NSString* tr (NSString* en, NSString* de)
{
    return [NSLocale.preferredLanguages.firstObject hasPrefix:@"de"] ? de : en;
}

NSURL* policyFile ()
{
    const char* home = getenv ("HOME");
    NSString* base = home ? [NSString stringWithUTF8String:home] : NSHomeDirectory ();
    return [NSURL fileURLWithPath:[base stringByAppendingPathComponent:
        @"Library/Application Support/cubase-mcp/access.json"]];
}

NSMutableDictionary* readPolicy ()
{
    NSError* error = nil;
    NSData* bytes = [NSData dataWithContentsOfURL:policyFile () options:0 error:&error];
    if (!bytes) return [error.domain isEqual:NSCocoaErrorDomain] && error.code == NSFileReadNoSuchFileError
        ? [NSMutableDictionary dictionary] : nil;
    id object = [NSJSONSerialization JSONObjectWithData:bytes options:NSJSONReadingMutableContainers error:nil];
    return [object isKindOfClass:NSDictionary.class] ? object : nil;
}

// The companion takes the same lock. Always edit the latest file and preserve keys and grants.
bool changePolicy (NSString* key, id value)
{
    NSURL* file = policyFile ();
    if (![NSFileManager.defaultManager createDirectoryAtURL:file.URLByDeletingLastPathComponent
          withIntermediateDirectories:YES attributes:nil error:nil]) return false;
    int fd = open ([[file.path stringByAppendingString:@".lock"] fileSystemRepresentation],
                   O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return false;
    struct Close { int fd; ~Close () { close (fd); } } guard {fd};
    if (flock (fd, LOCK_EX | LOCK_NB)) return false;
    auto policy = readPolicy ();
    if (!policy || CubaseMcp::Tools::accessJson ().contains ("error")) return false;
    policy[key] = value;
    NSData* data = [NSJSONSerialization dataWithJSONObject:policy options:NSJSONWritingPrettyPrinted error:nil];
    if (!data) return false;
    // access.json can contain client credentials. Create the replacement privately.
    std::string tmp = std::string (file.fileSystemRepresentation) + ".XXXXXX";
    int out = mkstemp (tmp.data ());
    if (out < 0) return false;
    auto bytes = static_cast<const char*> (data.bytes);
    size_t left = data.length;
    while (left) {
        ssize_t count = write (out, bytes, left);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) break;
        bytes += count;
        left -= count;
    }
    if (!close (out) && !left && !rename (tmp.c_str (), file.fileSystemRepresentation)) return true;
    unlink (tmp.c_str ());
    return false;
}

NSTextField* label (NSString* text)
{
    NSTextField* field = [NSTextField wrappingLabelWithString:text];
    field.maximumNumberOfLines = 2;
    field.lineBreakMode = NSLineBreakByWordWrapping;
    field.preferredMaxLayoutWidth = 160;
    return field;
}

NSBox* divider ()
{
    NSBox* line = [[NSBox alloc] init];
    line.boxType = NSBoxSeparator;
    return line;
}

NSButton* navigation (NSString* text, NSString* symbol, NSString* destination, id target)
{
    NSButton* button = [NSButton buttonWithTitle:text target:target action:@selector(open:)];
    button.identifier = destination;
    button.bordered = NO;
    button.alignment = NSTextAlignmentLeft;
    button.image = [NSImage imageWithSystemSymbolName:symbol accessibilityDescription:nil];
    button.imagePosition = NSImageLeading;
    button.font = [NSFont systemFontOfSize:13 weight:NSFontWeightMedium];
    [button.heightAnchor constraintEqualToConstant:26].active = YES;
    return button;
}
} // namespace

@interface CubaseMCPSettingsPanel : NSView
- (void)stop;
@end

@implementation CubaseMCPSettingsPanel {
    NSStackView* stack;
    NSTextField *status, *project, *client, *notice, *problem;
    NSSwitch* pause;
    NSImageView* indicator;
    NSPopUpButton* mode;
    NSTimer* timer;
    NSArray<NSString*>* modes;
}

- (instancetype)initWithFrame:(NSRect)frame
{
    if (!(self = [super initWithFrame:frame])) return nil;
    modes = @[@"observe", @"assist", @"full", @"paused"];
    NSImage* logo = [[NSBundle bundleForClass:self.class] imageForResource:@"icon"];
    NSTextField* title = label (@"Cubase MCP");
    title.font = [NSFont systemFontOfSize:14 weight:NSFontWeightSemibold];
    status = label (@"");
    status.font = [NSFont systemFontOfSize:11 weight:NSFontWeightMedium];
    indicator = [NSImageView imageViewWithImage:[NSImage imageWithSystemSymbolName:@"circle.fill" accessibilityDescription:nil]];
    indicator.imageScaling = NSImageScaleProportionallyUpOrDown;
    [indicator.widthAnchor constraintEqualToConstant:8].active = YES;
    [indicator.heightAnchor constraintEqualToConstant:8].active = YES;
    NSStackView* state = [NSStackView stackViewWithViews:@[indicator, status]];
    state.spacing = 5;
    NSStackView* identity = [NSStackView stackViewWithViews:@[title, state]];
    identity.orientation = NSUserInterfaceLayoutOrientationVertical;
    identity.alignment = NSLayoutAttributeLeading;
    identity.spacing = 2;
    NSStackView* header = [NSStackView stackViewWithViews:@[identity]];
    header.spacing = 9;
    if (logo) {
        NSImageView* icon = [NSImageView imageViewWithImage:logo];
        icon.imageScaling = NSImageScaleProportionallyUpOrDown;
        [icon.widthAnchor constraintEqualToConstant:33].active = YES;
        [icon.heightAnchor constraintEqualToConstant:33].active = YES;
        [header insertArrangedSubview:icon atIndex:0];
    }
    project = label (@"");
    project.font = [NSFont systemFontOfSize:15 weight:NSFontWeightSemibold];
    project.maximumNumberOfLines = 1;
    project.lineBreakMode = NSLineBreakByTruncatingMiddle;
    client = label (@"");
    client.font = [NSFont systemFontOfSize:12];
    client.textColor = NSColor.secondaryLabelColor;
    client.maximumNumberOfLines = 1;
    client.lineBreakMode = NSLineBreakByTruncatingTail;
    NSString* pauseTitle = tr (@"Pause AI", @"KI pausieren");
    pause = [[NSSwitch alloc] init];
    pause.controlSize = NSControlSizeSmall;
    pause.target = self;
    pause.action = @selector(change:);
    pause.accessibilityLabel = pauseTitle;
    pause.toolTip = tr (@"Pause all assistants across projects", @"Alle Assistenten in allen Projekten pausieren");
    NSTextField* pauseLabel = label (pauseTitle);
    pauseLabel.font = [NSFont systemFontOfSize:13 weight:NSFontWeightMedium];
    [pauseLabel setContentHuggingPriority:249 forOrientation:NSLayoutConstraintOrientationHorizontal];
    NSStackView* pauseRow = [NSStackView stackViewWithViews:@[pauseLabel, pause]];
    [pauseRow setHuggingPriority:249 forOrientation:NSLayoutConstraintOrientationHorizontal];
    mode = [[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
    [mode addItemsWithTitles:@[tr (@"Read only", @"Nur lesen"), tr (@"Edit together", @"Mitarbeiten"),
                              tr (@"Full access", @"Vollzugriff"), tr (@"Blocked", @"Gesperrt")]];
    mode.target = self;
    mode.action = @selector(change:);
    NSString* policy = tr (@"Default access", @"Standardzugriff");
    mode.accessibilityLabel = policy;
    NSTextField* accessLabel = label (policy);
    accessLabel.font = [NSFont systemFontOfSize:12 weight:NSFontWeightMedium];
    notice = label (@"");
    notice.maximumNumberOfLines = 3;
    notice.font = [NSFont systemFontOfSize:12];
    problem = label (@"");
    problem.hidden = YES;
    problem.font = [NSFont systemFontOfSize:12];
    problem.textColor = NSColor.systemRedColor;
    NSButton* settings = navigation (tr (@"Settings", @"Einstellungen"), @"gearshape", @"assistants", self);
    NSButton* help = navigation (tr (@"Troubleshooting", @"Fehlersuche"), @"stethoscope", @"troubleshooting", self);
    NSTextField* version = label ([@"v" stringByAppendingString:@CUBASE_MCP_VERSION_STR]);
    version.font = [NSFont systemFontOfSize:11];
    version.textColor = NSColor.secondaryLabelColor;
    NSBox *top = divider (), *middle = divider (), *bottom = divider ();
    stack = [NSStackView stackViewWithViews:@[header, top, project, client, middle, pauseRow,
        accessLabel, mode, notice, bottom, settings, help, problem, version]];
    stack.orientation = NSUserInterfaceLayoutOrientationVertical;
    stack.alignment = NSLayoutAttributeLeading;
    stack.spacing = 4;
    stack.translatesAutoresizingMaskIntoConstraints = NO;
    [self addSubview:stack];
    for (NSView* item in stack.arrangedSubviews) {
        if (item == header) continue;
        [item.widthAnchor constraintEqualToAnchor:stack.widthAnchor].active = YES;
    }
    [NSLayoutConstraint activateConstraints:@[
        [stack.leadingAnchor constraintEqualToAnchor:self.leadingAnchor constant:13],
        [stack.trailingAnchor constraintEqualToAnchor:self.trailingAnchor constant:-13],
        [stack.topAnchor constraintEqualToAnchor:self.topAnchor constant:14]]];
    for (NSView* item in @[header, top, client, middle, pauseRow, notice])
        [stack setCustomSpacing:13 afterView:item];
    [stack setCustomSpacing:8 afterView:bottom];
    [stack setCustomSpacing:8 afterView:help];
    self.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    [self refresh];
    __weak CubaseMCPSettingsPanel* weakSelf = self;
    timer = [NSTimer scheduledTimerWithTimeInterval:2 repeats:YES block:^(NSTimer*) { [weakSelf refresh]; }];
    return self;
}

- (void)setFrameSize:(NSSize)size
{
    [super setFrameSize:size];
    for (NSView* item in stack.arrangedSubviews) {
        if ([item isKindOfClass:NSTextField.class])
            ((NSTextField*)item).preferredMaxLayoutWidth = MAX (100, size.width - 28);
    }
}

- (void)drawRect:(NSRect)dirty
{
    [NSColor.windowBackgroundColor setFill];
    NSRectFill (dirty);
}

- (void)stop
{
    [timer invalidate];
    timer = nil;
}

- (void)refresh
{
    using namespace CubaseMcp;
    try {
        const bool online = mcpServerListening ();
        status.stringValue = online ? tr (@"Ready", @"Bereit") : @"Offline";
        indicator.contentTintColor = online ? NSColor.systemGreenColor : NSColor.systemOrangeColor;
        notice.textColor = NSColor.secondaryLabelColor;
        if (Compat::build ().inCubase && mcpServerListening ()) {
            auto info = ProjectApi::projectBrief ();
            project.stringValue = info.contains ("name") && info["name"].is_string ()
                ? @(info["name"].get_ref<const std::string&> ().c_str ())
                : tr (@"No project available", @"Kein Projekt verfügbar");
        } else project.stringValue = tr (@"No project available", @"Kein Projekt verfügbar");
        project.toolTip = project.stringValue;
        auto names = Tools::clientActivity ();
        client.toolTip = nil;
        client.stringValue = tr (@"No recent activity", @"Keine aktuelle Aktivität");
        for (auto& item : names) {
            NSString* name = @(item.value ("name", "").c_str ());
            if ([name.lowercaseString hasPrefix:@"cubase mcp companion"]) continue;
            NSString* key = name.lowercaseString;
            NSString* display = [key hasPrefix:@"codex"] ? @"Codex" :
                ([key hasPrefix:@"claude"] ? @"Claude" : [name componentsSeparatedByString:@" #"].firstObject);
            client.toolTip = display;
            client.stringValue = [tr (@"Last active: ", @"Zuletzt aktiv: ") stringByAppendingString:display];
            break;
        }
        auto file = readPolicy ();
        auto permissions = Tools::accessJson ();
        bool valid = file && !permissions.contains ("error");
        pause.enabled = valid;
        mode.enabled = valid && !getenv ("CUBASE_MCP_ACCESS");
        if (!valid) {
            notice.stringValue = tr (@"Check permissions in the companion.", @"Prüfe die Rechte in der Begleit-App.");
            [mode selectItemAtIndex:-1];
            return;
        }
        pause.state = [file[@"paused"] boolValue] ? NSControlStateValueOn : NSControlStateValueOff;
        NSString* current = file[@"default"] ?: @"full";
        if (!mode.enabled) current = @(getenv ("CUBASE_MCP_ACCESS"));
        NSUInteger index = [modes indexOfObject:current];
        if (mode.indexOfSelectedItem != (NSInteger)index) [mode selectItemAtIndex:index == NSNotFound ? -1 : (NSInteger)index];
        if (pause.state == NSControlStateValueOn) {
            if (online) {
                status.stringValue = tr (@"Paused", @"Pausiert");
                indicator.contentTintColor = NSColor.systemOrangeColor;
            }
            notice.stringValue = tr (@"Paused for all projects. Diagnostics stay available.",
                                     @"Alle Projekte pausiert. Diagnose bleibt verfügbar.");
        } else if (index == 2 || (index == 1 && permissions.contains ("allow"))) {
            notice.textColor = [NSColor colorWithName:nil dynamicProvider:^NSColor*(NSAppearance* appearance) {
                return [[appearance bestMatchFromAppearancesWithNames:@[NSAppearanceNameAqua, NSAppearanceNameDarkAqua]]
                        isEqual:NSAppearanceNameDarkAqua] ? [NSColor colorWithSRGBRed:1 green:.79 blue:.45 alpha:1]
                        : [NSColor colorWithSRGBRed:.53 green:.29 blue:.04 alpha:1];
            }];
            notice.stringValue = tr (@"Some actions cannot be undone.", @"Einige Aktionen sind endgültig.");
        } else if (index == 0) {
            notice.stringValue = tr (@"Read and listen without editing.", @"Lesen und anhören, ohne Änderungen.");
        } else if (index == 1) {
            notice.stringValue = tr (@"Edit notes, mix and arrangement.", @"Noten, Mix und Arrangement bearbeiten.");
        } else notice.stringValue = tr (@"Check individual permissions.", @"Einzelrechte prüfen.");
    } catch (...) {
        mode.enabled = pause.enabled = NO;
        notice.stringValue = tr (@"Settings unavailable", @"Einstellungen nicht verfügbar");
    }
}

- (void)change:(id)sender
{
    BOOL saved = NO;
    try {
        if (sender == pause) saved = changePolicy (@"paused", @(pause.state == NSControlStateValueOn));
        else if (mode.enabled && mode.indexOfSelectedItem >= 0)
            saved = changePolicy (@"default", modes[mode.indexOfSelectedItem]);
    } catch (...) {}
    problem.hidden = saved;
    problem.stringValue = saved ? @"" : tr (@"Could not save. Try again.", @"Speichern fehlgeschlagen. Bitte erneut versuchen.");
    [self refresh];
}

- (void)open:(NSButton*)button
{
    NSURL* app = [NSWorkspace.sharedWorkspace URLForApplicationWithBundleIdentifier:@"io.github.johannhartmann.cubase-mcp.companion"];
    if (!app) {
        problem.stringValue = tr (@"Install the optional companion app.", @"Installiere die optionale Begleit-App.");
        problem.hidden = NO;
        return;
    }
    NSURL* url = [NSURL URLWithString:[@"cubase-mcp-settings://" stringByAppendingString:button.identifier]];
    [NSWorkspace.sharedWorkspace openURLs:@[url] withApplicationAtURL:app
        configuration:NSWorkspaceOpenConfiguration.configuration completionHandler:nil];
}
@end

namespace CubaseMcp {
using namespace Steinberg;

class SettingsEditor final : public CPluginView
{
    CubaseMCPSettingsPanel* panel = nil;
public:
    SettingsEditor () { setRect (ViewRect (0, 0, 288, 400)); }
    ~SettingsEditor () override { removed (); }

    tresult PLUGIN_API isPlatformTypeSupported (FIDString type) override
    {
        return type && !std::strcmp (type, kPlatformTypeNSView) ? kResultTrue : kResultFalse;
    }
    tresult PLUGIN_API attached (void* parent, FIDString type) override
    {
        if (!parent || panel || !NSThread.isMainThread || isPlatformTypeSupported (type) != kResultTrue)
            return kInvalidArgument;
        NSView* host = (__bridge NSView*)parent;
        panel = [[CubaseMCPSettingsPanel alloc] initWithFrame:NSMakeRect (0, 0, rect.getWidth (), rect.getHeight ())];
        [host addSubview:panel];
        return CPluginView::attached (parent, type);
    }
    tresult PLUGIN_API removed () override
    {
        [panel stop];
        [panel removeFromSuperview];
        panel = nil;
        return CPluginView::removed ();
    }
    tresult PLUGIN_API canResize () override { return kResultTrue; }
    tresult PLUGIN_API checkSizeConstraint (ViewRect* size) override
    {
        if (!size) return kInvalidArgument;
        size->right = size->left + std::max<int32> (188, size->getWidth ());
        size->bottom = size->top + std::max<int32> (400, size->getHeight ());
        return kResultTrue;
    }
    tresult PLUGIN_API onSize (ViewRect* size) override
    {
        if (!size) return kInvalidArgument;
        [panel setFrameSize:NSMakeSize (size->getWidth (), size->getHeight ())];
        return CPluginView::onSize (size);
    }
};

IPlugView* makeSettingsEditor () { return new SettingsEditor (); }
} // namespace CubaseMcp
