#import <AppKit/AppKit.h>

static NSData *symbol_png(NSString *name, NSColor *color) API_AVAILABLE(macos(11.0));

static NSData *symbol_png(NSString *name, NSColor *color) {
    NSImageSymbolConfiguration *config =
        [NSImageSymbolConfiguration configurationWithPointSize:48
                                                         weight:NSFontWeightSemibold
                                                          scale:NSImageSymbolScaleMedium];
    NSImage *symbol = [[NSImage imageWithSystemSymbolName:name accessibilityDescription:nil]
        imageWithSymbolConfiguration:config];
    if (symbol == nil) return nil;

    const NSInteger pixels = 64;
    const NSRect canvas = NSMakeRect(0, 0, pixels, pixels);
    NSBitmapImageRep *bitmap = [[NSBitmapImageRep alloc]
        initWithBitmapDataPlanes:NULL
                      pixelsWide:pixels
                      pixelsHigh:pixels
                   bitsPerSample:8
                 samplesPerPixel:4
                        hasAlpha:YES
                        isPlanar:NO
                  colorSpaceName:NSDeviceRGBColorSpace
                     bitmapFormat:0
                      bytesPerRow:0
                     bitsPerPixel:0];
    if (bitmap == nil) return nil;
    NSGraphicsContext *context = [NSGraphicsContext graphicsContextWithBitmapImageRep:bitmap];
    if (context == nil) return nil;

    NSSize size = symbol.size;
    CGFloat scale = (pixels - 6) / MAX(size.width, size.height);
    size.width *= scale;
    size.height *= scale;
    NSRect target = NSMakeRect((pixels - size.width) / 2, (pixels - size.height) / 2,
                               size.width, size.height);
    [NSGraphicsContext saveGraphicsState];
    [NSGraphicsContext setCurrentContext:context];
    NSRectFillUsingOperation(canvas, NSCompositingOperationClear);
    [symbol drawInRect:target fromRect:NSZeroRect operation:NSCompositingOperationSourceOver
             fraction:1 respectFlipped:NO hints:nil];
    [color setFill];
    NSRectFillUsingOperation(canvas, NSCompositingOperationSourceIn);
    [NSGraphicsContext restoreGraphicsState];

    return [bitmap representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
}

void renewos_system_symbols(void *context, void (*emit)(void *, size_t, const char *)) {
    /* Check the actual selector instead of requiring Clang's availability
     * runtime in the Rust-linked executable. */
    if (![NSImage respondsToSelector:@selector(imageWithSystemSymbolName:accessibilityDescription:)]) return;

    @autoreleasepool {
        NSArray<NSString *> *names = @[
            @"info.circle.fill", @"checkmark.circle.fill", @"exclamationmark.triangle.fill"
        ];
        NSArray<NSColor *> *colors = @[
            [NSColor colorWithSRGBRed:0.24 green:0.54 blue:0.77 alpha:1],
            [NSColor colorWithSRGBRed:0.32 green:0.53 blue:0.26 alpha:1],
            [NSColor colorWithSRGBRed:0.68 green:0.43 blue:0.13 alpha:1]
        ];
        for (NSUInteger index = 0; index < names.count; index++) {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunguarded-availability-new"
            NSData *png = symbol_png(names[index], colors[index]);
#pragma clang diagnostic pop
            if (png == nil) continue;
            NSString *url = [@"data:image/png;base64,"
                stringByAppendingString:[png base64EncodedStringWithOptions:0]];
            emit(context, index, url.UTF8String);
        }
    }
}
