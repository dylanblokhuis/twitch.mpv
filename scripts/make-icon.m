// Regenerate the Windows icon from the same vector mark as the macOS app.
// clang -fobjc-arc -fblocks -framework Cocoa -framework QuartzCore -Isrc \
//   scripts/make-icon.m src/TWUI.m -o build/make-icon && build/make-icon
#import "TWUI.h"

static NSData *png(int size, BOOL tile)
{
    NSBitmapImageRep *bitmap = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL
        pixelsWide:size pixelsHigh:size bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES
        isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace bytesPerRow:size*4 bitsPerPixel:32];
    [NSGraphicsContext saveGraphicsState];
    NSGraphicsContext.currentContext = [NSGraphicsContext graphicsContextWithBitmapImageRep:bitmap];
    [TWMark(size,tile) drawInRect:NSMakeRect(0,0,size,size)];
    [NSGraphicsContext restoreGraphicsState];
    return [bitmap representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
}

int main(int argc, const char **argv)
{
    @autoreleasepool {
        NSFileManager *fm = NSFileManager.defaultManager;
        NSString *dir = @"build/twitch.iconset";
        [fm createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:nil];
        for (int i = 16; i <= 512; i *= 2) {
            if (i == 64) continue;
            for (int scale = 1; scale <= 2; scale++) {
                NSString *path = [NSString stringWithFormat:@"%@/icon_%dx%d%@.png", dir, i, i, scale == 2 ? @"@2x" : @""];
                if (![png(i*scale,YES) writeToFile:path atomically:YES]) return 1;
            }
        }
        if (argc == 2 && !strcmp(argv[1],"--mac-only")) return 0;
        const unsigned short sizes[] = {16,20,24,32,40,48,64,96,128,256};
        uint16_t count = sizeof(sizes)/sizeof(sizes[0]);
        uint16_t header[] = {0,1,count};
        uint32_t offset = sizeof(header) + count*16;
        NSMutableData *ico = [NSMutableData dataWithBytes:header length:sizeof(header)];
        NSMutableData *images = [NSMutableData data];
        for (int i = 0; i < count; ++i) {
            int side = sizes[i];
            NSData *image = png(side,NO);
            uint8_t bytes[] = {side & 255,side & 255,0,0,1,0,32,0};
            uint32_t position[] = {(uint32_t)image.length,offset};
            [ico appendBytes:bytes length:sizeof(bytes)];
            [ico appendBytes:position length:sizeof(position)];
            [images appendData:image];
            offset += (uint32_t)image.length;
        }
        [ico appendData:images];
        if (![ico writeToFile:@"assets/twitch.ico" atomically:YES]) return 1;
    }
    return 0;
}
