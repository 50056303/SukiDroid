// SPDX-License-Identifier: GPL-3.0-or-later

// The Metal device of this process: its class and what it says of itself.
//   metaldev        exit 0 where there is a device, 1 where MTLCreateSystemDefaultDevice is nil
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <stdio.h>

int main(void) {
  @autoreleasepool {
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    if (!device) {
      printf("metaldev: no Metal device\n");
      return 1;
    }
    printf("metaldev: class %s, superclass %s\n", NSStringFromClass([device class]).UTF8String,
           NSStringFromClass([[device class] superclass]).UTF8String);
    printf("metaldev: name \"%s\", registry id %#llx\n", device.name.UTF8String, device.registryID);
    printf("metaldev: unified memory %d, max buffer length %lu, max threads per group %lu x %lu x %lu\n",
           device.hasUnifiedMemory, (unsigned long)device.maxBufferLength,
           (unsigned long)device.maxThreadsPerThreadgroup.width,
           (unsigned long)device.maxThreadsPerThreadgroup.height,
           (unsigned long)device.maxThreadsPerThreadgroup.depth);
    // The private question iOS 17's window server asks (-supportsRasterOrderGroups).
    SEL ask = NSSelectorFromString(@"supportsRasterOrderGroups");
    NSObject* object = (NSObject*)device;
    BOOL rog = [object respondsToSelector:ask] && ((BOOL (*)(id, SEL))[object methodForSelector:ask])(object, ask);
    printf("metaldev: raster order groups %d (supportsRasterOrderGroups %d)\n",
           device.rasterOrderGroupsSupported, rog);
    printf("metaldev: families apple7 %d, apple8 %d, common3 %d, metal3 %d\n",
           [device supportsFamily:MTLGPUFamilyApple7], [device supportsFamily:MTLGPUFamilyApple8],
           [device supportsFamily:MTLGPUFamilyCommon3], [device supportsFamily:MTLGPUFamilyMetal3]);
  }
  printf("metaldev: done\n");
  return 0;
}
