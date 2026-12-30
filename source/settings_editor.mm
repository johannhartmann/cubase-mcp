// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 Johann-Peter Hartmann
// Project-instance editor only. VST3 owns the window and calls the view on the UI thread.
#include "public.sdk/source/common/pluginview.h"
#include "mcp_server.h"
#include "tool_access.h"
#include "tools.h"
#include "editor_workflows.h"
#import <AppKit/AppKit.h>
#include <sys/file.h>
#include <unistd.h>

namespace {
std::string editorLanguage ()
{
    // Do not read or write project preferences. The app selection is shared at view creation.
    NSString* code = NSLocale.preferredLanguages.firstObject;
    if (NSBundle.mainBundle.bundleIdentifier.length) {
        id selection = CFBridgingRelease (CFPreferencesCopyAppValue (CFSTR("interfaceLanguage"),
            CFSTR("io.github.johannhartmann.cubase-mcp.companion")));
        if ([selection isKindOfClass:NSString.class] && [selection length]) code = selection;
    }
    return CubaseMcp::Editor::language (code.UTF8String ?: "en");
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
    button.cell.wraps = YES; button.cell.lineBreakMode = NSLineBreakByWordWrapping;
    [button setContentCompressionResistancePriority:249 forOrientation:NSLayoutConstraintOrientationHorizontal];
    [button.heightAnchor constraintGreaterThanOrEqualToConstant:30].active = YES;
    return button;
}
} // namespace

@interface CubaseMCPDocument : NSView
@end
@implementation CubaseMCPDocument
- (BOOL)isFlipped { return YES; }
@end

@interface CubaseMCPSettingsPanel : NSView
- (void)stop;
@end

@implementation CubaseMCPSettingsPanel {
    NSStackView *stack, *formStack;
    NSScrollView *mainScroll, *formScroll;
    NSMutableDictionary<NSString*, NSControl*>* fields;
    std::shared_ptr<CubaseMcp::Editor::Workflows> workflows;
    std::shared_ptr<CubaseMcp::Editor::WorkflowResult> result;
    CubaseMcp::Editor::Form form;

    NSTextField *status, *client, *notice, *problem;
    NSSwitch* pause;
    NSImageView* indicator;
    NSPopUpButton* mode;
    NSTimer* timer;
    NSArray<NSString*>* modes;
    std::string language;
    NSString* (^tr)(NSString*, NSString*);
}

- (instancetype)initWithFrame:(NSRect)frame
{
    if (!(self = [super initWithFrame:frame])) return nil;
    language = editorLanguage ();
    const auto code = language;
    tr = ^NSString* (NSString* en, NSString* de) {
        return @(CubaseMcp::Editor::translate (code, en.UTF8String, de.UTF8String).c_str ());
    };
    modes = @[@"observe", @"assist", @"full", @"paused"];
    NSImage* logo = [[NSBundle bundleForClass:self.class] imageForResource:@"icon"];
    NSTextField* title = label (@"MCP for Cubase");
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
    [pauseLabel setContentCompressionResistancePriority:249 forOrientation:NSLayoutConstraintOrientationHorizontal];
    [pause setContentHuggingPriority:1000 forOrientation:NSLayoutConstraintOrientationHorizontal];
    [pause setContentCompressionResistancePriority:1000 forOrientation:NSLayoutConstraintOrientationHorizontal];
    NSStackView* pauseRow = [NSStackView stackViewWithViews:@[pauseLabel, pause]];
    pauseRow.detachesHiddenViews = NO;
    [pause.trailingAnchor constraintEqualToAnchor:pauseRow.trailingAnchor].active = YES;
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
    NSButton* settings = navigation (tr (@"Assistants", @"Assistenten"), @"gearshape", @"assistants", self);
    NSButton* help = navigation (tr (@"Troubleshooting", @"Fehlersuche"), @"stethoscope", @"troubleshooting", self);
    header.toolTip = [@"MCP for Cubase " stringByAppendingString:@CUBASE_MCP_VERSION_STR];
    NSBox *middle = divider (), *bottom = divider ();
    stack = [NSStackView stackViewWithViews:@[header, client, middle, pauseRow,
        accessLabel, mode, notice, bottom, label (tr (@"Project", @"Projekt")),
        navigation (tr (@"Latest changes", @"Letzte Änderungen"), @"arrow.uturn.backward", @"page:changes", self),
        navigation (tr (@"References", @"Referenzen"), @"doc", @"page:references", self),
        navigation (tr (@"Blind comparison", @"Blindvergleich"), @"headphones", @"page:auditions", self),
        divider (), label (tr (@"Settings", @"Einstellungen")),
        navigation (tr (@"Permissions", @"Berechtigungen"), @"lock", @"page:permissions", self),
        navigation (tr (@"Language", @"Sprache"), @"globe", @"page:language", self), settings, help, problem]];
    stack.orientation = NSUserInterfaceLayoutOrientationVertical;
    stack.alignment = NSLayoutAttributeLeading;
    stack.spacing = 4;
    stack.translatesAutoresizingMaskIntoConstraints = NO;
    mainScroll = [self wrap:stack];
    for (NSView* item in @[client, middle, pauseRow, notice])
        [stack setCustomSpacing:13 afterView:item];
    [stack setCustomSpacing:8 afterView:header];
    [stack setCustomSpacing:8 afterView:bottom];
    [stack setCustomSpacing:8 afterView:help];
    // The VST host owns the frame through onSize. A flexible autoresizing mask lets
    // Auto Layout enlarge the panel to translated controls' intrinsic widths.
    self.autoresizingMask = NSViewNotSizable;
    [self setFrameSize:frame.size];
    [self refresh];
    __weak CubaseMCPSettingsPanel* weakSelf = self;
    timer = [NSTimer scheduledTimerWithTimeInterval:2 repeats:YES block:^(NSTimer*) { [weakSelf poll]; }];
    return self;
}

- (NSScrollView*)wrap:(NSStackView*)content
{
    NSScrollView* scroll = [[NSScrollView alloc] init]; scroll.hasVerticalScroller = YES;
    scroll.scrollerStyle = NSScrollerStyleOverlay; scroll.autohidesScrollers = YES;
    scroll.translatesAutoresizingMaskIntoConstraints = NO; [self addSubview:scroll];
    CubaseMCPDocument* doc = [[CubaseMCPDocument alloc] init]; doc.translatesAutoresizingMaskIntoConstraints = NO;
    scroll.documentView = doc; [doc addSubview:content]; content.translatesAutoresizingMaskIntoConstraints = NO;
    for (NSView* item in content.arrangedSubviews) [item.widthAnchor constraintEqualToAnchor:content.widthAnchor].active = YES;
    [NSLayoutConstraint activateConstraints:@[
        [scroll.leadingAnchor constraintEqualToAnchor:self.leadingAnchor], [scroll.trailingAnchor constraintEqualToAnchor:self.trailingAnchor],
        [scroll.topAnchor constraintEqualToAnchor:self.topAnchor], [scroll.bottomAnchor constraintEqualToAnchor:self.bottomAnchor],
        [doc.leadingAnchor constraintEqualToAnchor:scroll.contentView.leadingAnchor],
        [doc.topAnchor constraintEqualToAnchor:scroll.contentView.topAnchor],
        [doc.widthAnchor constraintEqualToAnchor:self.widthAnchor],
        [content.leadingAnchor constraintEqualToAnchor:doc.leadingAnchor constant:13], [content.trailingAnchor constraintEqualToAnchor:doc.trailingAnchor constant:-13],
        [content.topAnchor constraintEqualToAnchor:doc.topAnchor constant:14], [content.bottomAnchor constraintEqualToAnchor:doc.bottomAnchor constant:-14]]];
    return scroll;
}
- (void)launch:(NSString*)action values:(const CubaseMcp::Editor::json&)values
{
    using namespace CubaseMcp::Editor;
    if (!workflows) workflows = makeWorkflows (language);
    if (!result) result = std::make_shared<WorkflowResult> ();
    submit (result, workflows, action.UTF8String, values);
    for (NSView* view in (formScroll ? formStack : stack).arrangedSubviews) if ([view isKindOfClass:NSControl.class]) ((NSControl*)view).enabled = NO;
    [timer invalidate]; __weak CubaseMCPSettingsPanel* weakSelf = self;
    timer = [NSTimer scheduledTimerWithTimeInterval:.08 repeats:YES block:^(NSTimer*) { [weakSelf poll]; }];
}
- (void)poll
{
    if (result) {
        bool ready;
        { std::lock_guard<std::mutex> lock (result->mutex); if (result->busy) return; ready = result->ready; if (ready) { form = std::move (result->form); result->ready = false; } }
        if (ready) {
            for (NSView* view in (formScroll ? formStack : stack).arrangedSubviews) if ([view isKindOfClass:NSControl.class]) ((NSControl*)view).enabled = YES;
            if (!form.copy.empty ()) { [NSPasteboard.generalPasteboard clearContents]; [NSPasteboard.generalPasteboard setString:@(form.copy.c_str ()) forType:NSPasteboardTypeString]; }
            if (!form.keep) [self showForm];
            [timer invalidate]; __weak CubaseMCPSettingsPanel* weakSelf = self;
            timer = [NSTimer scheduledTimerWithTimeInterval:2 repeats:YES block:^(NSTimer*) { [weakSelf poll]; }];
        }
    }
    if (!formScroll) [self refresh];
}
- (void)showForm
{
    [formScroll removeFromSuperview]; fields = [NSMutableDictionary dictionary];
    formStack = [[NSStackView alloc] init]; formStack.orientation = NSUserInterfaceLayoutOrientationVertical;
    formStack.alignment = NSLayoutAttributeLeading; formStack.spacing = 8;
    NSImage* logo = [[NSBundle bundleForClass:self.class] imageForResource:@"icon"];
    NSTextField* brand = label (@"MCP for Cubase"); brand.font = [NSFont boldSystemFontOfSize:14];
    NSStackView* identity = [NSStackView stackViewWithViews:@[brand]];
    if (logo) { NSImageView* icon = [NSImageView imageViewWithImage:logo]; icon.imageScaling = NSImageScaleProportionallyUpOrDown; [icon.widthAnchor constraintEqualToConstant:34].active = YES; [icon.heightAnchor constraintEqualToConstant:34].active = YES; [identity insertArrangedSubview:icon atIndex:0]; }
    [formStack addArrangedSubview:identity]; [formStack setCustomSpacing:16 afterView:identity];
    NSTextField* heading = label (@(form.title.c_str ())); heading.maximumNumberOfLines = 0;
    heading.font = [NSFont boldSystemFontOfSize:15];
    NSButton* back = [NSButton buttonWithTitle:tr (@"Back", @"Zurück") target:self action:@selector(back:)]; back.bordered = NO; back.alignment = NSTextAlignmentLeft; [formStack addArrangedSubview:back];
    [formStack addArrangedSubview:heading]; [formStack setCustomSpacing:16 afterView:heading];
    for (auto& f : form.fields) {
        NSString* title = @(f.label.c_str ()); NSControl* item;
        if (f.kind == "input" || f.kind == "select") { auto caption = label (title); caption.maximumNumberOfLines = 0; [formStack addArrangedSubview:caption]; }
        if (f.kind == "select") {
            auto select = [[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
            for (auto& option : f.options) [select addItemWithTitle:@(option.c_str ())];
            [select selectItemAtIndex:f.value.get<int> ()]; item = select;
        } else if (f.kind == "input") item = [NSTextField textFieldWithString:@(f.value.get<std::string> ().c_str ())];
        else if (f.kind == "check") { auto check = [NSButton checkboxWithTitle:title target:self action:@selector(formAction:)]; check.state = f.value.get<bool> () ? NSControlStateValueOn : NSControlStateValueOff; item = check; }
        else if (f.kind == "button") item = [NSButton buttonWithTitle:title target:self action:@selector(formAction:)];
        else { auto text = label (title); text.maximumNumberOfLines = 0; item = text; }
        item.identifier = @(f.id.c_str ()); item.enabled = f.enabled;
        if (f.kind == "select" || f.kind == "check") { item.target = self; item.action = @selector(formAction:); }
        if (f.kind == "input" || f.kind == "select" || f.kind == "check") fields[item.identifier] = item;
        [formStack addArrangedSubview:item];
    }
    mainScroll.hidden = YES; formScroll = [self wrap:formStack];
}
- (void)back:(id)sender
{
    [formScroll removeFromSuperview]; formScroll = nil; formStack = nil; fields = nil;
    workflows.reset (); result.reset (); mainScroll.hidden = NO; [self refresh];
}
- (void)formAction:(NSControl*)sender
{
    using namespace CubaseMcp::Editor;
    json values = json::object ();
    for (NSString* key in fields) {
        NSControl* input = fields[key];
        if ([input isKindOfClass:NSPopUpButton.class]) values[key.UTF8String] = int (((NSPopUpButton*)input).indexOfSelectedItem);
        else if ([input isKindOfClass:NSButton.class]) values[key.UTF8String] = ((NSButton*)input).state == NSControlStateValueOn;
        else values[key.UTF8String] = input.stringValue.UTF8String;
    }
    NSString* action = sender.identifier;
    if ([action isEqual:@"take"] || [action isEqual:@"match"]) action = @"playback";
    else if (![sender isKindOfClass:NSButton.class] || [fields.allValues containsObject:sender]) return;
    auto confirm = [&] (NSString* text) { NSAlert* alert = [[NSAlert alloc] init]; alert.messageText = text; [alert addButtonWithTitle:tr (@"Cancel", @"Abbrechen")]; [alert addButtonWithTitle:tr (@"Confirm", @"Bestätigen")]; return [alert runModal] == NSAlertSecondButtonReturn; };
    if ([action isEqual:@"pick-reference"]) {
        NSOpenPanel* picker = [NSOpenPanel openPanel]; picker.allowedFileTypes = @[@"wav", @"wave", @"aif", @"aiff"]; picker.allowsMultipleSelection = NO;
        if ([picker runModal] != NSModalResponseOK || !confirm ([tr (@"Allow excerpts for ", @"Ausschnitte erlauben für ") stringByAppendingString:picker.URL.lastPathComponent])) return;
        action = @"reference"; values = {{"path", picker.URL.path.UTF8String}, {"label", picker.URL.lastPathComponent.UTF8String}};
    }
    if ([action isEqual:@"choose"] && !confirm ([tr (@"Choose take ", @"Take wählen  ") stringByAppendingFormat:@"%c?", 'A' + values.value ("take", 0)])) return;
    [self launch:action values:values];
}
- (void)setFrameSize:(NSSize)size
{
    [super setFrameSize:size];
    for (NSView* item in stack.arrangedSubviews) {
        if ([item isKindOfClass:NSTextField.class])
            ((NSTextField*)item).preferredMaxLayoutWidth = MAX (100, size.width - 28);
        if ([item isKindOfClass:NSButton.class]) {
            NSButton* button = (NSButton*)item;
            NSSize fit = [button.cell cellSizeForBounds:NSMakeRect (0, 0, MAX (1, size.width - 26), 10000)];
            for (NSLayoutConstraint* constraint in button.constraints)
                if (constraint.firstAttribute == NSLayoutAttributeHeight && constraint.secondItem == nil)
                    constraint.constant = MAX (30, ceil (fit.height) + 8);
        }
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
    if (result) { std::lock_guard<std::mutex> lock (result->mutex); result->closed = true; }
    result.reset (); workflows.reset ();
}

- (void)refresh
{
    using namespace CubaseMcp;
    try {
        auto file = readPolicy ();
        NSData* data = file ? [NSJSONSerialization dataWithJSONObject:file options:0 error:nil] : nil;
        auto policy = data ? nlohmann::json::parse (static_cast<const char*> (data.bytes),
            static_cast<const char*> (data.bytes) + data.length) : nlohmann::json ();
        auto state = Editor::state (policy, Tools::accessJson (), Tools::clientActivity (),
                                    mcpServerListening (), getenv ("CUBASE_MCP_ACCESS"), language);
        status.stringValue = @(state.status.c_str ());
        indicator.contentTintColor = mcpServerListening () && !state.paused && state.mode != 3
            ? NSColor.systemGreenColor : NSColor.systemOrangeColor;
        client.stringValue = @(state.client.c_str ());
        client.toolTip = client.stringValue;
        pause.enabled = state.valid;
        pause.state = state.paused ? NSControlStateValueOn : NSControlStateValueOff;
        mode.enabled = state.modeEnabled;
        if (mode.indexOfSelectedItem != state.mode) [mode selectItemAtIndex:state.mode];
        notice.stringValue = @(state.notice.c_str ());
        notice.textColor = state.warning ? [NSColor colorWithName:nil dynamicProvider:^NSColor*(NSAppearance* appearance) {
            return [[appearance bestMatchFromAppearancesWithNames:@[NSAppearanceNameAqua, NSAppearanceNameDarkAqua]]
                    isEqual:NSAppearanceNameDarkAqua] ? [NSColor colorWithSRGBRed:1 green:.79 blue:.45 alpha:1]
                    : [NSColor colorWithSRGBRed:.53 green:.29 blue:.04 alpha:1];
        }] : NSColor.secondaryLabelColor;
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
    if ([button.identifier hasPrefix:@"page:"]) { [self launch:button.identifier values:CubaseMcp::Editor::json::object ()]; return; }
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
    SettingsEditor () { setRect (ViewRect (0, 0, 288, 640)); }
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
