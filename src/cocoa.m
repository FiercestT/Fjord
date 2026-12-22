/* AppKit owns the NSView and drives IME and live-resize callbacks. Only
   this translation unit needs Objective-C. Public objects remain C types. */
#import <AppKit/AppKit.h>
#import <CoreFoundation/CoreFoundation.h>
#include "internal.h"

@interface FjordApplicationDelegate : NSObject <NSApplicationDelegate> {
@public
    CFFileDescriptorRef wake;
}
@property(nonatomic, assign) fj_app *app;
@end

@implementation FjordApplicationDelegate
- (void)dealloc
{
    if (wake) {
        CFFileDescriptorInvalidate(wake);
        CFRelease(wake);
    }
}
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)sender
{
    (void)sender;
    for (fj_window *w = self.app->windows; w; w = w->next) fj_notify(w, FJ_CLOSE);
    return NSTerminateCancel;
}
@end

@interface FjordWindow : NSWindow
@end
@implementation FjordWindow
- (BOOL)canBecomeKeyWindow { return YES; }
- (BOOL)canBecomeMainWindow { return YES; }
@end

@interface FjordView : NSView <NSWindowDelegate, NSTextInputClient>
@property(nonatomic, assign) fj_window *owner;
@property(nonatomic, strong) NSTrackingArea *tracking;
@property(nonatomic, copy) NSString *marked;
@property(nonatomic) NSRange selection;
@property(nonatomic) fj_hit edge;
@property(nonatomic) NSRect startFrame;
@property(nonatomic) NSPoint startPoint;
@end

static NSWindow *window(fj_window *w) { return (__bridge NSWindow *)w->platform; }
static FjordView *view(fj_window *w) { return (FjordView *)window(w).contentView; }

static void resized(fj_window *w)
{
    NSView *v = view(w);
    NSRect points = v.bounds;
    NSRect pixels = [v convertRectToBacking:points];
    fj_resize(w, (fj_size){(int)points.size.width, (int)points.size.height,
        (int)pixels.size.width, (int)pixels.size.height, (float)window(w).backingScaleFactor});
    fj_state_changed(w, window(w).miniaturized ? FJ_MINIMIZED : window(w).zoomed ? FJ_MAXIMIZED : FJ_NORMAL);
    if (v.inLiveResize) fj_live_resize(w);
}

static fj_scan key_scan(unsigned code)
{
    /* Apple virtual key number -> USB HID keyboard usage. */
    static const uint8_t keys[128] = {
        4,22,7,9,11,10,29,27,6,25,100,5,20,26,8,21,
        28,23,30,31,32,33,35,34,46,38,36,45,37,39,48,18,
        24,47,12,19,40,15,13,52,14,51,49,54,56,17,16,55,
        43,44,53,42,88,41,231,227,225,57,226,224,229,230,228,0,
        108,99,0,85,0,87,0,83,0,0,0,84,88,0,86,109,
        110,103,98,89,90,91,92,93,94,95,111,96,97,0,0,0,
        62,63,64,60,65,66,0,68,0,104,107,105,0,67,0,69,
        0,106,73,74,75,76,61,77,59,78,58,80,79,81,82,0
    };
    return code < FJ_COUNT(keys) ? (fj_scan)keys[code] : FJ_SCAN_UNKNOWN;
}

static fj_mod modifiers(fj_window *w, NSEventModifierFlags flags)
{
    const NSEventModifierFlags bits[] = {NSEventModifierFlagControl, NSEventModifierFlagShift,
                                         NSEventModifierFlagOption, NSEventModifierFlagCommand};
    fj_mod mods = flags & NSEventModifierFlagCapsLock ? FJ_CAPS : 0;
    for (unsigned i = 0; i < 4; ++i) {
        if (!(flags & bits[i])) continue;
        fj_mod prior = w->mods & (0x11u << i);
        mods |= prior ? prior : (fj_mod)(1u << i);
    }
    return mods;
}

static uint32_t character(NSString *text)
{
    const char *s = text.UTF8String;
    if (!s) return 0;
    uint32_t cp = fj_utf8_next(&s, NULL);
    return cp < 32 || cp == 127 || (cp >= 0xf700 && cp <= 0xf8ff) ? 0 : cp;
}

static void keyboard(fj_window *w, NSEvent *e, bool down)
{
    fj_scan scan = key_scan(e.keyCode);
    fj_mod mods = modifiers(w, e.modifierFlags);
    NSEventModifierFlags mask = NSEventModifierFlagShift | NSEventModifierFlagOption | NSEventModifierFlagCapsLock;
    fj_key base = character([e charactersByApplyingModifiers:0]);
    fj_key symbol = character([e charactersByApplyingModifiers:e.modifierFlags & mask]);
    if (scan >= FJ_SCAN_KP_DIVIDE && scan <= FJ_SCAN_KP_PERIOD) base = FJ_SPECIAL(scan);
    fj_keyboard(w, (fj_key_event){scan, base, symbol, mods, down, down && e.isARepeat});
}

static NSCursor *pointer_cursor(fj_cursor cursor)
{
    switch (cursor) {
    case FJ_IBEAM: return NSCursor.IBeamCursor;
    case FJ_HAND: return NSCursor.pointingHandCursor;
    case FJ_CROSSHAIR: return NSCursor.crosshairCursor;
    case FJ_RESIZE_EW: return NSCursor.resizeLeftRightCursor;
    case FJ_RESIZE_NS: return NSCursor.resizeUpDownCursor;
    case FJ_RESIZE_NWSE: case FJ_RESIZE_NESW: return NSCursor.crosshairCursor;
    default: return NSCursor.arrowCursor;
    }
}

static void cursor(fj_window *w)
{
    [pointer_cursor(fj_pointer_cursor(w)) set];
}

static CGImageRef image(const fj_surface *s)
{
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGDataProviderRef provider = CGDataProviderCreateWithData(NULL, s->pixels, (size_t)s->pitch*s->h, NULL);
    CGBitmapInfo flags = kCGBitmapByteOrder32Host | (CGBitmapInfo)kCGImageAlphaNoneSkipFirst;
    CGImageRef img = CGImageCreate(s->w, s->h, 8, 32, s->pitch, space, flags, provider, NULL, false,
                                   kCGRenderingIntentDefault);
    CGDataProviderRelease(provider);
    CGColorSpaceRelease(space);
    return img;
}

@implementation FjordView
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)isFlipped { return YES; }
- (BOOL)isOpaque { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent *)event { (void)event; return YES; }
- (BOOL)windowShouldClose:(NSWindow *)sender
{
    (void)sender;
    if (_owner) fj_notify(_owner, FJ_CLOSE);
    return NO;
}
- (void)windowDidResize:(NSNotification *)n { (void)n; if (_owner) resized(_owner); }
- (void)windowDidChangeBackingProperties:(NSNotification *)n { (void)n; if (_owner) resized(_owner); }
- (void)windowDidDeminiaturize:(NSNotification *)n { (void)n; if (_owner) resized(_owner); }
- (void)windowDidMiniaturize:(NSNotification *)n { (void)n; if (_owner) fj_state_changed(_owner, FJ_MINIMIZED); }
- (void)windowDidBecomeKey:(NSNotification *)n { (void)n; if (_owner) fj_focus(_owner, true); }
- (void)windowDidResignKey:(NSNotification *)n
{
    (void)n;
    _edge = FJ_CLIENT;
    if (_owner) fj_focus(_owner, false);
}

- (void)drawRect:(NSRect)dirty
{
    (void)dirty;
    if (!_owner) return;
    if (!_owner->front) { fj_notify(_owner, FJ_EXPOSE); return; }
    CGImageRef img = image(&_owner->front->surface);
    if (!img) return;
    CGContextRef ctx = NSGraphicsContext.currentContext.CGContext;
    CGContextSaveGState(ctx);
    CGContextTranslateCTM(ctx, 0, self.bounds.size.height);
    CGContextScaleCTM(ctx, 1, -1);
    CGContextSetInterpolationQuality(ctx, kCGInterpolationNone);
    CGContextSetBlendMode(ctx, kCGBlendModeCopy);
    CGContextDrawImage(ctx, self.bounds, img);
    CGContextRestoreGState(ctx);
    CGImageRelease(img);
}

- (void)updateTrackingAreas
{
    [super updateTrackingAreas];
    if (_tracking) [self removeTrackingArea:_tracking];
    _tracking = [[NSTrackingArea alloc] initWithRect:NSZeroRect options:
        NSTrackingMouseEnteredAndExited | NSTrackingMouseMoved | NSTrackingActiveAlways |
        NSTrackingInVisibleRect | NSTrackingCursorUpdate owner:self userInfo:nil];
    [self addTrackingArea:_tracking];
}
- (void)cursorUpdate:(NSEvent *)e { (void)e; if (_owner) cursor(_owner); }
- (void)mouseExited:(NSEvent *)e { (void)e; if (_owner) fj_notify(_owner, FJ_MOUSE_LEAVE); }
- (void)mouseEntered:(NSEvent *)e { [self mouseMoved:e]; }

- (void)mouse:(NSEvent *)event type:(fj_event_type)type button:(unsigned)b
{
    fj_window *w = _owner;
    if (!w) return;
    NSPoint pt = [self convertPointToBacking:[self convertPoint:event.locationInWindow fromView:nil]];
    w->mods = modifiers(w, event.modifierFlags);
    if (type == FJ_MOUSE_DOWN && b == 1) {
        fj_hit hit = fj_hit_at(w, (int)pt.x, (int)pt.y);
        if (hit == FJ_DRAG) { [self.window performWindowDragWithEvent:event]; return; }
        if (hit > FJ_DRAG) {
            _edge = hit;
            _startFrame = self.window.frame;
            _startPoint = NSEvent.mouseLocation;
            return;
        }
    }
    if (_edge) {
        if (type == FJ_MOUSE_UP) _edge = FJ_CLIENT;
        else if (type == FJ_MOUSE_MOVE) {
            NSRect r = _startFrame;
            NSPoint p = NSEvent.mouseLocation;
            CGFloat dx = p.x - _startPoint.x, dy = p.y - _startPoint.y;
            bool left = _edge == FJ_LEFT || _edge == FJ_TOP_LEFT || _edge == FJ_BOTTOM_LEFT;
            bool bottom = _edge == FJ_BOTTOM || _edge == FJ_BOTTOM_LEFT || _edge == FJ_BOTTOM_RIGHT;
            if (_edge != FJ_TOP && _edge != FJ_BOTTOM)
                r.size.width = MAX(self.window.minSize.width, r.size.width + (left ? -dx : dx));
            if (_edge != FJ_LEFT && _edge != FJ_RIGHT)
                r.size.height = MAX(self.window.minSize.height, r.size.height + (bottom ? -dy : dy));
            if (left) r.origin.x = NSMaxX(_startFrame) - r.size.width;
            if (bottom) r.origin.y = NSMaxY(_startFrame) - r.size.height;
            [self.window setFrame:r display:YES];
        }
        return;
    }
    float dx = 0, dy = 0;
    if (type == FJ_WHEEL) {
        float scale = event.hasPreciseScrollingDeltas ? 0.1f : 1.f;
        dx = -(float)event.scrollingDeltaX * scale;
        dy = (float)event.scrollingDeltaY * scale;
    }
    fj_mouse(w, type, (int)pt.x, (int)pt.y, b, dx, dy);
    if (type == FJ_MOUSE_MOVE) cursor(w);
}
- (void)mouseMoved:(NSEvent *)e { [self mouse:e type:FJ_MOUSE_MOVE button:0]; }
- (void)mouseDragged:(NSEvent *)e { [self mouseMoved:e]; }
- (void)rightMouseDragged:(NSEvent *)e { [self mouseMoved:e]; }
- (void)otherMouseDragged:(NSEvent *)e { [self mouseMoved:e]; }
- (void)mouseDown:(NSEvent *)e { [self mouse:e type:FJ_MOUSE_DOWN button:1]; }
- (void)mouseUp:(NSEvent *)e { [self mouse:e type:FJ_MOUSE_UP button:1]; }
- (void)rightMouseDown:(NSEvent *)e { [self mouse:e type:FJ_MOUSE_DOWN button:3]; }
- (void)rightMouseUp:(NSEvent *)e { [self mouse:e type:FJ_MOUSE_UP button:3]; }
- (void)otherMouseDown:(NSEvent *)e { [self mouse:e type:FJ_MOUSE_DOWN button:e.buttonNumber == 2 ? 2 : (unsigned)e.buttonNumber+1]; }
- (void)otherMouseUp:(NSEvent *)e { [self mouse:e type:FJ_MOUSE_UP button:e.buttonNumber == 2 ? 2 : (unsigned)e.buttonNumber+1]; }
- (void)scrollWheel:(NSEvent *)e { [self mouse:e type:FJ_WHEEL button:0]; }

- (void)flagsChanged:(NSEvent *)e
{
    if (!_owner) return;
    fj_scan scan = key_scan(e.keyCode);
    fj_mod mods = modifiers(_owner, e.modifierFlags);
    if (scan >= FJ_SCAN_LCTRL && scan <= FJ_SCAN_RSUPER) {
        fj_mod bit = (fj_mod)(1u << (scan - FJ_SCAN_LCTRL));
        fj_mod group = (fj_mod)(0x11u << ((scan - FJ_SCAN_LCTRL) % 4));
        bool down = (mods & group) && !(_owner->mods & bit);
        mods = (mods & ~group) | ((_owner->mods & group) & ~bit) | (down ? bit : 0);
        fj_keyboard(_owner, (fj_key_event){scan, 0, 0, mods, down, false});
    } else _owner->mods = mods;
}
- (void)keyDown:(NSEvent *)e
{
    if (!_owner) return;
    keyboard(_owner, e, true);
    if (!(_owner->mods & (FJ_SUPER | FJ_CTRL))) [self interpretKeyEvents:@[e]];
}
- (void)keyUp:(NSEvent *)e { if (_owner) keyboard(_owner, e, false); }
- (BOOL)performKeyEquivalent:(NSEvent *)e
{
    if (_owner && self.window.isKeyWindow && (e.modifierFlags & NSEventModifierFlagCommand)) {
        [self keyDown:e];
        return YES;
    }
    return [super performKeyEquivalent:e];
}

- (void)insertText:(id)text replacementRange:(NSRange)range
{
    (void)range;
    NSString *s = [text isKindOfClass:NSAttributedString.class] ? [text string] : text;
    _marked = nil;
    if (_owner) fj_text(_owner, FJ_TEXT, s.UTF8String);
}
- (void)setMarkedText:(id)text selectedRange:(NSRange)selection replacementRange:(NSRange)range
{
    (void)range;
    self.marked = [text isKindOfClass:NSAttributedString.class] ? [text string] : text;
    _selection = selection;
    if (_owner) fj_text(_owner, FJ_EDIT, _marked.UTF8String);
}
- (void)unmarkText { _marked = nil; if (_owner) fj_text(_owner, FJ_EDIT, ""); }
- (BOOL)hasMarkedText { return _marked.length != 0; }
- (NSRange)markedRange { return NSMakeRange(_marked.length ? 0 : NSNotFound, _marked.length); }
- (NSRange)selectedRange { return _marked ? _selection : NSMakeRange(0, 0); }
- (NSArray *)validAttributesForMarkedText { return @[]; }
- (void)doCommandBySelector:(SEL)selector { (void)selector; }
- (NSAttributedString *)attributedSubstringForProposedRange:(NSRange)r actualRange:(NSRangePointer)actual
{
    (void)r;
    if (actual) *actual = NSMakeRange(NSNotFound, 0);
    return nil;
}
- (NSUInteger)characterIndexForPoint:(NSPoint)p { (void)p; return NSNotFound; }
- (NSRect)firstRectForCharacterRange:(NSRange)r actualRange:(NSRangePointer)actual
{
    if (actual) *actual = r;
    if (!_owner) return NSZeroRect;
    fj_rect c = _owner->caret;
    NSRect rect = [self convertRectFromBacking:NSMakeRect(c.x, c.y, c.w, c.h)];
    return [self.window convertRectToScreen:[self convertRect:rect toView:nil]];
}
@end

static void wake_ready(CFFileDescriptorRef fd, CFOptionFlags flags, void *data)
{
    (void)flags;
    fj_app *a = data;
    if (!fj_signal_wait(a, 0)) a->failed = true;
    CFFileDescriptorEnableCallBacks(fd, kCFFileDescriptorReadCallBack);
    [NSApp postEvent:[NSEvent otherEventWithType:NSEventTypeApplicationDefined
        location:NSZeroPoint modifierFlags:0 timestamp:0 windowNumber:0 context:nil
        subtype:0 data1:0 data2:0] atStart:YES];
}

static bool open_app(fj_app *a)
{
    @autoreleasepool {
        if (!NSThread.isMainThread) return fj_fail("AppKit requires the main thread");
        [NSApplication sharedApplication];
        FjordApplicationDelegate *delegate = [FjordApplicationDelegate new];
        a->platform = (__bridge_retained void *)delegate;
        delegate.app = a;
        if (!NSApp.delegate) {
            NSApp.delegate = delegate;
            [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
            [NSApp finishLaunching];
        }
        CFFileDescriptorContext context = {0, a, NULL, NULL, NULL};
        delegate->wake = CFFileDescriptorCreate(NULL, a->reader, false, wake_ready, &context);
        if (!delegate->wake) return fj_fail("Cannot watch the wake pipe");
        CFRunLoopSourceRef source = CFFileDescriptorCreateRunLoopSource(NULL, delegate->wake, 0);
        if (!source) return fj_fail("Cannot add wake source");
        CFRunLoopAddSource(CFRunLoopGetMain(), source, kCFRunLoopCommonModes);
        CFRelease(source);
        CFFileDescriptorEnableCallBacks(delegate->wake, kCFFileDescriptorReadCallBack);
        return true;
    }
}

static void close_app(fj_app *a)
{
    @autoreleasepool {
        FjordApplicationDelegate *d = (__bridge_transfer FjordApplicationDelegate *)a->platform;
        if (!d) return;
        if (d->wake) CFFileDescriptorInvalidate(d->wake);
        if (NSApp.delegate == d) NSApp.delegate = nil;
    }
}

static bool pump(fj_app *a, int ms)
{
    @autoreleasepool {
        NSDate *until = ms < 0 ? NSDate.distantFuture : ms == 0 ? NSDate.distantPast :
                        [NSDate dateWithTimeIntervalSinceNow:ms / 1000.0];
        for (int i = 0; i < 64 && !a->count; ++i) {
            NSEvent *e = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:until
                                              inMode:NSDefaultRunLoopMode dequeue:YES];
            if (!e) break;
            if (e.type == NSEventTypeKeyUp && (e.modifierFlags & NSEventModifierFlagCommand))
                [e.window sendEvent:e];
            else [NSApp sendEvent:e];
            until = NSDate.distantPast;
        }
        [NSApp updateWindows];
        return true;
    }
}

static bool create_window(fj_window *w, const char *title)
{
    @autoreleasepool {
        NSWindowStyleMask style = (w->desc.flags & FJ_BORDERLESS) ? NSWindowStyleMaskBorderless :
            NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable;
        if (!(w->desc.flags & FJ_FIXED_SIZE)) style |= NSWindowStyleMaskResizable;
        NSRect rect = NSMakeRect(0, 0, w->size.width, w->size.height);
        FjordWindow *ns = [[FjordWindow alloc] initWithContentRect:rect styleMask:style
                                                           backing:NSBackingStoreBuffered defer:NO];
        if (!ns) return fj_fail("Cannot create NSWindow");
        w->platform = (__bridge_retained void *)ns;
        w->native.window = (uintptr_t)w->platform;
        ns.releasedWhenClosed = NO;
        ns.acceptsMouseMovedEvents = YES;
        ns.title = [NSString stringWithUTF8String:title];
        ns.contentMinSize = NSMakeSize(MAX(1, w->desc.min_width), MAX(1, w->desc.min_height));
        FjordView *v = [[FjordView alloc] initWithFrame:rect];
        v.owner = w;
        ns.contentView = v;
        ns.delegate = v;
        [ns makeFirstResponder:v];
        [ns center];
        resized(w);
        return true;
    }
}

static void destroy_window(fj_window *w)
{
    @autoreleasepool {
        view(w).owner = NULL;
        NSWindow *ns = (__bridge_transfer NSWindow *)w->platform;
        ns.delegate = nil;
        [ns close];
    }
}

static bool title(fj_window *w, const char *s)
{
    @autoreleasepool { window(w).title = [NSString stringWithUTF8String:s]; }
    return true;
}

static bool size_window(fj_window *w, int width, int height)
{
    @autoreleasepool { [window(w) setContentSize:NSMakeSize(width, height)]; }
    return true;
}

static void state(fj_window *w, fj_state state)
{
    @autoreleasepool {
        NSWindow *ns = window(w);
        if (state == FJ_MINIMIZED) [ns miniaturize:nil];
        else {
            if (ns.miniaturized) [ns deminiaturize:nil];
            if ((state == FJ_MAXIMIZED) != !!ns.zoomed) [ns zoom:nil];
        }
    }
}

static void show(fj_window *w, bool visible)
{
    @autoreleasepool {
        if (visible) {
            [window(w) makeKeyAndOrderFront:nil];
            if (@available(macOS 14, *)) [NSApp activate];
            else [NSApp activateIgnoringOtherApps:YES];
        } else [window(w) orderOut:nil];
    }
}

static bool submit(fj_window *w, fj_slot *slot, const fj_damage *damage)
{
    (void)slot;
    @autoreleasepool {
        FjordView *v = view(w);
        for (unsigned i = 0; i < damage->count; ++i) {
            fj_rect r = damage->rect[i];
            [v setNeedsDisplayInRect:[v convertRectFromBacking:NSMakeRect(r.x, r.y, r.w, r.h)]];
        }
        [v displayIfNeeded];
    }
    return true;
}

static bool icon(fj_window *w, const fj_surface *s)
{
    (void)w;
    @autoreleasepool {
        /* NSImage retains its representation, so the application can discard
           the caller's pixels immediately after setting the icon. */
        NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL
            pixelsWide:s->w pixelsHigh:s->h bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES
            isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace
            bitmapFormat:NSBitmapFormatAlphaFirst | NSBitmapFormatThirtyTwoBitLittleEndian |
                         NSBitmapFormatAlphaNonpremultiplied bytesPerRow:s->w*4 bitsPerPixel:32];
        if (!rep) return fj_fail("Cannot allocate application icon");
        for (int y = 0; y < s->h; ++y)
            memcpy(rep.bitmapData + (size_t)y*rep.bytesPerRow,
                   s->pixels + (size_t)y*(s->pitch/4), (size_t)s->w*4);
        NSImage *appIcon = [[NSImage alloc] initWithSize:NSMakeSize(s->w,s->h)];
        [appIcon addRepresentation:rep];
        NSApp.applicationIconImage = appIcon;
        return true;
    }
}

static bool copy(fj_app *a, const char *text)
{
    (void)a;
    @autoreleasepool {
        NSPasteboard *pb = NSPasteboard.generalPasteboard;
        [pb clearContents];
        return [pb setString:[NSString stringWithUTF8String:text] forType:NSPasteboardTypeString] ||
               fj_fail("Cannot set clipboard text");
    }
}

static bool paste(fj_app *a)
{
    @autoreleasepool {
        NSPasteboard *pb = NSPasteboard.generalPasteboard;
        NSString *s = [pb stringForType:NSPasteboardTypeString];
        bool hasImage = !s && [pb availableTypeFromArray:@[NSPasteboardTypePNG, NSPasteboardTypeTIFF]];
        const char *text = s && [s lengthOfBytesUsingEncoding:NSUTF8StringEncoding] <= FJ_CLIP_LIMIT ?
                           s.UTF8String : NULL;
        fj_clipboard_done(a, text ? fj_strdup(text) : NULL, hasImage);
        return true;
    }
}

const fj_ops fj_cocoa_ops = {
    .driver = FJ_COCOA, .open = open_app, .close = close_app, .pump = pump,
    .create = create_window, .destroy = destroy_window, .title = title, .size = size_window,
    .state = state, .show = show, .cursor = cursor, .submit = submit,
    .icon = icon, .copy = copy, .paste = paste
};
