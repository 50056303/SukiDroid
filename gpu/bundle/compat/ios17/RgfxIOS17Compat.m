// SPDX-License-Identifier: GPL-2.0-or-later OR LGPL-3.0-or-later

// What the bundle takes from iOS 26's Metal that iOS 17's does not export (GiOS, iPadOS 17.6.1):
// the error domains of Metal's log states (iOS 18) and of its tensors (iOS 26), neither of
// which that system asks for. The bundle names them only in the errors of calls it does not
// support, so its own strings stand in; the iOS 17 bundle is linked with this file, and the
// linker takes these definitions before the framework's (scripts/build-gpu.sh).
#import <Foundation/Foundation.h>

NSErrorDomain const MTLLogStateErrorDomain = @"MTLLogStateErrorDomain";
NSErrorDomain const MTLTensorDomain = @"MTLTensorDomain";
