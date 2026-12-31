// SPDX-License-Identifier: Apache-2.0
// Load the built VST3 with the public SDK. No Cubase process, host interfaces or live user files.
#import <AppKit/AppKit.h>
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/gui/iplugview.h"
#include <cassert>
#include <initializer_list>
#include <dlfcn.h>

using namespace Steinberg;
using namespace Steinberg::Vst;

static void snapshot (NSView* view, NSString* path)
{
    [view layoutSubtreeIfNeeded];
    auto image = [view bitmapImageRepForCachingDisplayInRect:view.bounds];
    assert (image);
    [view cacheDisplayInRect:view.bounds toBitmapImageRep:image];
    assert ([[image representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:path atomically:YES]);
}

int main (int argc, char** argv)
{
    @autoreleasepool {
        assert (argc == 5);
        NSString* language = [@(argv[4]) stringByTrimmingCharactersInSet:[NSCharacterSet characterSetWithCharactersInString:@"()"]];
        NSString* suffix = [language isEqual:@"de"] ? @"" : [@"-" stringByAppendingString:language];
        [NSApplication sharedApplication];
        assert ([NSLocale.preferredLanguages.firstObject hasPrefix:language]);
        NSDictionary* expected = @{@"de": @"KI pausieren", @"en": @"Pause AI", @"fr": @"Pause IA", @"es": @"Pausar IA",
            @"it": @"Pausa IA", @"pt": @"Pausar IA", @"ru": @"Пауза ИИ", @"ja": @"AI を一時停止", @"zh": @"暂停 AI"};
        NSString* home = @(getenv ("HOME"));
        assert ([home isEqual:@(argv[0]).stringByDeletingLastPathComponent]);
        NSString* policy = [home stringByAppendingPathComponent:@"Library/Application Support/cubase-mcp/access.json"];
        assert ([NSFileManager.defaultManager createDirectoryAtPath:policy.stringByDeletingLastPathComponent
            withIntermediateDirectories:YES attributes:nil error:nil]);
        assert ([@"{\"default\":\"assist\",\"custom\":42}" writeToFile:policy atomically:YES encoding:NSUTF8StringEncoding error:nil]);
        void* lib = dlopen (argv[1], RTLD_NOW | RTLD_LOCAL);
        if (!lib) { fprintf (stderr, "%s\n", dlerror ()); return 1; }
        auto factoryFn = reinterpret_cast<decltype (&GetPluginFactory)> (dlsym (lib, "GetPluginFactory"));
        assert (factoryFn);
        auto factory = factoryFn ();
        assert (factory && factory->countClasses () == 2);
        for (int i = 0; i < 2; ++i) {
            PClassInfo info {};
            assert (factory->getClassInfo (i, &info) == kResultOk);
            IEditController* ctrl = nullptr;
            assert (factory->createInstance (info.cid, IEditController_iid, (void**)&ctrl) == kResultOk && ctrl);
            assert (!ctrl->createView (nullptr) && !ctrl->createView ("unknown"));
            IPlugView* view = ctrl->createView (ViewType::kEditor);
            if (!i) {
                assert (view && view->isPlatformTypeSupported (kPlatformTypeNSView) == kResultTrue);
                assert (view->isPlatformTypeSupported ("wrong") != kResultTrue);
                auto second = ctrl->createView (ViewType::kEditor);
                assert (second && second != view);
                second->release ();
                ViewRect size (0, 0, 26, 50);
                assert (view->checkSizeConstraint (&size) == kResultTrue && size.getWidth () == 188);
                assert (view->onSize (&size) == kResultTrue);
                NSWindow* window = [[NSWindow alloc] initWithContentRect:NSMakeRect (0, 0, 188, 410)
                    styleMask:NSWindowStyleMaskBorderless backing:NSBackingStoreBuffered defer:NO];
                NSView* host = window.contentView;
                assert (view->attached (nullptr, kPlatformTypeNSView) != kResultOk);
                for (int n = 0; n < 2; ++n) {
                    host.appearance = [NSAppearance appearanceNamed:n ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua];
                    assert (view->attached ((__bridge void*)host, kPlatformTypeNSView) == kResultOk);
                    assert (view->attached ((__bridge void*)host, kPlatformTypeNSView) != kResultOk);
                    assert (host.subviews.count == 1);
                    auto panel = host.subviews.firstObject;
                    NSScrollView* scroll = (NSScrollView*)panel.subviews.firstObject;
                    assert ([scroll isKindOfClass:NSScrollView.class]);
                    NSStackView* stack = (NSStackView*)scroll.documentView.subviews.firstObject;
                    assert ([stack isKindOfClass:NSStackView.class]);
                    [host layoutSubtreeIfNeeded];
                    assert (NSContainsRect (panel.bounds, scroll.frame));
                    NSSwitch* toggle = nil;
                    NSPopUpButton* access = nil;
                    NSMutableArray* routes = [NSMutableArray array];
                    for (NSView* row in stack.arrangedSubviews) {
                        if ([row isKindOfClass:NSStackView.class])
                            for (NSView* item in ((NSStackView*)row).arrangedSubviews)
                                if ([item isKindOfClass:NSSwitch.class]) toggle = (NSSwitch*)item;
                        if ([row isKindOfClass:NSPopUpButton.class]) access = (NSPopUpButton*)row;
                        else if ([row isKindOfClass:NSButton.class]) {
                            NSButton* button = (NSButton*)row;
                            assert (button.target == panel && button.action == @selector(open:));
                            assert (button.cell.wraps);
                            NSSize fit = [button.cell cellSizeForBounds:NSMakeRect (0, 0, button.bounds.size.width, 10000)];
                            assert (fit.height <= button.bounds.size.height + 1);
                            [routes addObject:button.identifier];
                        }
                    }
                    assert (toggle && access && routes.count == 6 && ![routes containsObject:@"page:language"]);
                    assert ([routes[0] isEqual:@"page:changes"] && [routes[4] isEqual:@"assistants"] && [routes[5] isEqual:@"troubleshooting"]);
                    assert ([toggle.accessibilityLabel isEqual:expected[language]]);
                    assert (access.accessibilityLabel.length && ([language isEqual:@"en"] == [access.accessibilityLabel isEqual:@"Default access"]));
                    assert (toggle.state == n && access.indexOfSelectedItem == 1);
                    for (int width : {188, 197, 288, 416}) {
                        size.right = width;
                        [window setContentSize:NSMakeSize (width, 410)];
                        assert (view->onSize (&size) == kResultTrue && panel.frame.size.width == width);
                        [host layoutSubtreeIfNeeded];
                        assert (panel.frame.size.width == width);
                        assert (NSContainsRect (panel.bounds, scroll.frame));
                        assert (access.bounds.size.width >= width - 32);
                        NSRect toggleBounds = [toggle convertRect:toggle.bounds toView:panel];
                        if (NSMaxX (toggleBounds) > width) fprintf (stderr, "toggle outside editor: language=%s width=%d bounds=%s document=%s\n", language.UTF8String, width, NSStringFromRect (toggleBounds).UTF8String, NSStringFromRect (scroll.documentView.frame).UTF8String);
                        assert (NSMaxX (toggleBounds) <= width);
                        for (NSView* row in stack.arrangedSubviews) {
                            if (row.hidden) continue;
                            NSRect r = [row convertRect:row.bounds toView:panel];
                            assert (NSMinX (r) >= 0 && NSMaxX (r) <= width);
                            if ([row isKindOfClass:NSButton.class]) {
                                NSButton* button = (NSButton*)row;
                                NSSize fit = [button.cell cellSizeForBounds:NSMakeRect (0, 0, button.bounds.size.width, 10000)];
                                assert (fit.height <= button.bounds.size.height + 1);
                            }
                        }
                        NSString* name = [NSString stringWithFormat:@"editor%@%@%@.png", suffix,
                            n ? @"-dark" : @"", width == 188 ? @"" : [NSString stringWithFormat:@"-%d",width]];
                        snapshot (host, [@(argv[2]) stringByAppendingPathComponent:name]);
                    }
                    [access selectItemAtIndex:0];
                    assert ([access sendAction:access.action to:access.target]);
                    auto read = ^NSDictionary* {
                        return [NSJSONSerialization JSONObjectWithData:[NSData dataWithContentsOfFile:policy] options:0 error:nil];
                    };
                    assert ([read ()[@"default"] isEqual:@"observe"]);
                    // A concurrent edit from the companion must survive the next user action.
                    NSMutableDictionary* external = [read () mutableCopy];
                    external[@"default"] = @"assist";
                    external[@"allow"] = @[@"record"];
                    assert ([[NSJSONSerialization dataWithJSONObject:external options:0 error:nil]
                        writeToFile:policy atomically:YES]);
                    NSDate* deadline = [NSDate dateWithTimeIntervalSinceNow:5];
                    while (access.indexOfSelectedItem != 1 && deadline.timeIntervalSinceNow > 0)
                        [NSRunLoop.currentRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:.05]];
                    assert (access.indexOfSelectedItem == 1);
                    toggle.state = n ? NSControlStateValueOff : NSControlStateValueOn;
                    assert ([toggle sendAction:toggle.action to:toggle.target]);
                    NSDictionary* file = read ();
                    assert ([file[@"custom"] intValue] == 42 && [file[@"paused"] boolValue] == !n);
                    assert ([file[@"allow"] isEqual:@[@"record"]] && [file[@"default"] isEqual:@"assist"]);
                    assert ([[NSFileManager.defaultManager attributesOfItemAtPath:policy error:nil] filePosixPermissions] == 0600);
                    if (n) {
                        assert ([@"{" writeToFile:policy atomically:YES encoding:NSUTF8StringEncoding error:nil]);
                        [access selectItemAtIndex:2];
                        assert ([access sendAction:access.action to:access.target]);
                        assert (!toggle.enabled && !access.enabled);
                        assert ([[NSString stringWithContentsOfFile:policy encoding:NSUTF8StringEncoding error:nil] isEqual:@"{"]);
                    }
                    assert (view->removed () == kResultTrue && !host.subviews.count);
                    size.right = 188;
                    view->onSize (&size);
                }
                view->release ();
            } else assert (!view);
            ctrl->release ();
        }
        factory->release ();
        puts ("ok   project editor, insert isolation, platform, resize, light/dark, independent views and reattachment");
    }
}
