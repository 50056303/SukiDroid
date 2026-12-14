// SPDX-License-Identifier: GPL-2.0-or-later OR LGPL-3.0-or-later

// GiOS's (iPadOS 17.6.1) bundle: the phone's objects linked once more with this file
// (scripts/build-gpu.sh).
//
// What the bundle takes from iOS 26's Metal that iOS 17's does not export: the error domains of
// Metal's log states (iOS 18) and of its tensors (iOS 26), neither of which that system asks
// for. The bundle names them only in the errors of calls it does not support, so its own
// strings stand in; the linker takes these definitions before the framework's.
#import <Foundation/Foundation.h>

NSErrorDomain const MTLLogStateErrorDomain = @"MTLLogStateErrorDomain";
NSErrorDomain const MTLTensorDomain = @"MTLTensorDomain";

// iOS 17's window server asks the device whether it has raster order groups
// (-supportsRasterOrderGroups) and, where it has, builds its in-place copy with one
// (inplace_copy_lph) as it starts, whatever CA_DISABLE_INPLACE_SHADERS says. The translator
// refuses that pipeline where Vulkan has no fragment shader interlock, as Adreno's has not,
// and backboardd aborted on it at every start. The device says it has none, as the public
// property does: the window server then copies without.
@interface RgfxMetalDevice : NSObject
@end

@implementation RgfxMetalDevice (RgfxIOS17)
- (BOOL)supportsRasterOrderGroups {
  return NO;
}
- (BOOL)areRasterOrderGroupsSupported {
  return NO;
}
@end
