// SPDX-License-Identifier: Apache-2.0
// Load the built VST3 with the public SDK. No Cubase process, host interfaces or live user files.
#import <AppKit/AppKit.h>
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/gui/iplugview.h"
#include <cassert>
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
        assert (argc == 3);
        [NSApplication sharedApplication];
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
                    NSStackView* stack = (NSStackView*)panel.subviews.firstObject;
                    assert ([stack isKindOfClass:NSStackView.class]);
                    [host layoutSubtreeIfNeeded];
                    assert (NSContainsRect (panel.bounds, stack.frame));
                    snapshot (host, [@(argv[2]) stringByAppendingPathComponent:n ? @"editor-dark.png" : @"editor.png"]);
                    int links = 0, toggles = 0;
                    for (NSView* control in stack.arrangedSubviews) {
                        if ([control isKindOfClass:NSButton.class] && ![control isKindOfClass:NSPopUpButton.class]) {
                            NSButton* button = (NSButton*)control;
                            assert (button.intrinsicContentSize.width <= button.frame.size.width + 1);
                            if ([NSStringFromSelector (button.action) isEqual:@"open:"]) {
                                assert (button.tag == links);
                                ++links;
                            }
                        }
                        if ([control isKindOfClass:NSPopUpButton.class] || ![control isKindOfClass:NSButton.class] || ![NSStringFromSelector ([(NSButton*)control action]) isEqual:@"change:"]) continue;
                        NSButton* toggle = (NSButton*)control;
                        ++toggles;
                        toggle.state = toggle.state == NSControlStateValueOn ? NSControlStateValueOff : NSControlStateValueOn;
                        assert ([toggle sendAction:toggle.action to:toggle.target]);
                        NSData* bytes = [NSData dataWithContentsOfFile:policy];
                        NSDictionary* file = [NSJSONSerialization JSONObjectWithData:bytes options:0 error:nil];
                        assert ([file[@"custom"] intValue] == 42 && [file[@"paused"] boolValue] == !n);
                        assert ([[NSFileManager.defaultManager attributesOfItemAtPath:policy error:nil] filePosixPermissions] == 0600);
                    }
                    assert (links == 2 && toggles == 1);
                    size.right = 416;
                    assert (view->onSize (&size) == kResultTrue && panel.frame.size.width == 416);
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
