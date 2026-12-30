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
} // namespace

@interface CubaseMCPSettingsPanel : NSView
- (void)stop;
@end

@implementation CubaseMCPSettingsPanel {
    NSStackView* stack;
    NSTextField *status, *project, *client, *notice, *problem;
    NSButton* pause;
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
    title.font = [NSFont boldSystemFontOfSize:15];
    NSStackView* header = [NSStackView stackViewWithViews:@[title]];
    if (logo) {
        NSImageView* icon = [NSImageView imageViewWithImage:logo];
        icon.imageScaling = NSImageScaleProportionallyUpOrDown;
        [icon.widthAnchor constraintEqualToConstant:24].active = YES;
        [icon.heightAnchor constraintEqualToConstant:24].active = YES;
        [header insertArrangedSubview:icon atIndex:0];
    }
    status = label (@"");
    project = label (@"");
    project.font = [NSFont boldSystemFontOfSize:13];
    client = label (@"");
    pause = [NSButton checkboxWithTitle:tr (@"Pause AI", @"KI pausieren")
                                target:self action:@selector(change:)];
    pause.toolTip = tr (@"Pause all assistants across projects", @"Alle Assistenten in allen Projekten pausieren");
    mode = [[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
    [mode addItemsWithTitles:@[tr (@"Read only", @"Nur lesen"), tr (@"Edit together", @"Mitarbeiten"),
                              tr (@"Full access", @"Vollzugriff"), tr (@"Blocked", @"Gesperrt")]];
    mode.target = self;
    mode.action = @selector(change:);
    NSString* policy = tr (@"Default access", @"Standardzugriff");
    mode.accessibilityLabel = policy;
    notice = label (@"");
    notice.maximumNumberOfLines = 4;
    notice.font = [NSFont systemFontOfSize:12];
    problem = label (@"");
    problem.hidden = YES;
    NSButton* settings = [NSButton buttonWithTitle:tr (@"Settings…", @"Einstellungen …")
                                        target:self action:@selector(open:)];
    NSButton* help = [NSButton buttonWithTitle:tr (@"Troubleshooting…", @"Fehlersuche …")
                                        target:self action:@selector(open:)];
    settings.tag = 0;
    help.tag = 1;
    stack = [NSStackView stackViewWithViews:@[header, status, project, client, pause, label (policy), mode,
                                            notice, settings, help, problem, label (@CUBASE_MCP_VERSION_STR)]];
    stack.orientation = NSUserInterfaceLayoutOrientationVertical;
    stack.alignment = NSLayoutAttributeLeading;
    stack.spacing = 9;
    stack.translatesAutoresizingMaskIntoConstraints = NO;
    [self addSubview:stack];
    for (NSView* item in stack.arrangedSubviews)
        [item.widthAnchor constraintLessThanOrEqualToAnchor:stack.widthAnchor].active = YES;
    [NSLayoutConstraint activateConstraints:@[
        [stack.leadingAnchor constraintEqualToAnchor:self.leadingAnchor constant:14],
        [stack.trailingAnchor constraintEqualToAnchor:self.trailingAnchor constant:-14],
        [stack.topAnchor constraintEqualToAnchor:self.topAnchor constant:14]]];
    [stack setCustomSpacing:16 afterView:header];
    [stack setCustomSpacing:16 afterView:client];
    [stack setCustomSpacing:16 afterView:pause];
    [stack setCustomSpacing:16 afterView:notice];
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
        status.stringValue = mcpServerListening () ? tr (@"Server ready", @"Server bereit")
            : tr (@"Server unavailable", @"Server nicht erreichbar");
        if (Compat::build ().inCubase && mcpServerListening ()) {
            auto info = ProjectApi::projectBrief ();
            project.stringValue = info.contains ("name") && info["name"].is_string ()
                ? @(info["name"].get_ref<const std::string&> ().c_str ())
                : tr (@"No project available", @"Kein Projekt verfügbar");
        } else project.stringValue = tr (@"No project available", @"Kein Projekt verfügbar");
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
        if (pause.state == NSControlStateValueOn)
            notice.stringValue = tr (@"Paused. Diagnostics remain available.", @"Pausiert. Diagnose bleibt verfügbar.");
        else if (index == 2 || (index == 1 && permissions.contains ("allow")))
            notice.stringValue = tr (@"Some actions cannot be undone.",
                                     @"Einige Aktionen sind endgültig.");
        else notice.stringValue = tr (@"Individual permissions may differ.", @"Einzelrechte können abweichen.");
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
    NSURL* url = [NSURL URLWithString:button.tag == 1 ? @"cubase-mcp-settings://troubleshooting" : @"cubase-mcp-settings://assistants"];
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
    SettingsEditor () { setRect (ViewRect (0, 0, 300, 410)); }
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
        size->bottom = size->top + std::max<int32> (410, size->getHeight ());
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
