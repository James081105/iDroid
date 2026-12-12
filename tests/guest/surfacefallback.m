// SPDX-License-Identifier: GPL-3.0-or-later
// Confirm the emulator rejects unsupported compressed IOSurfaces without
// rejecting the equivalent uncompressed formats used for fallback.
#import <Foundation/Foundation.h>
#import <IOSurface/IOSurfaceRef.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>

static IOSurfaceRef make_surface(uint32_t format, uint32_t bytes_per_element) {
  NSDictionary *description = @{
    (id)kIOSurfaceWidth: @32, (id)kIOSurfaceHeight: @32,
    (id)kIOSurfacePixelFormat: @(format),
    (id)kIOSurfaceBytesPerElement: @(bytes_per_element),
    (id)kIOSurfaceBytesPerRow: @(32 * bytes_per_element)
  };
  return IOSurfaceCreate((__bridge CFDictionaryRef)description);
}

int main(void) {
  @autoreleasepool {
    const uint32_t bgra = 0x42475241, half_rgba = 0x52476841;
    const uint32_t crgba = 0x26526841, cbgra_xr = 0x26773372, cbiplanar = 0x26623338;
    const struct { uint32_t code, bytes; bool should_create; } cases[] = {
      {bgra, 4, true}, {half_rgba, 8, true},
      {crgba, 8, false}, {cbgra_xr, 4, false}, {cbiplanar, 4, false},
    };
    bool good = true;
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
      IOSurfaceRef s = make_surface(cases[i].code, cases[i].bytes);
      printf("surface %08" PRIx32 " accepted=%d expected=%d\n", cases[i].code, s != NULL, cases[i].should_create);
      if ((s != NULL) != cases[i].should_create) good = false;
      if (s) CFRelease(s);
    }
    if (good) puts("done");
    return good ? 0 : 1;
  }
}
