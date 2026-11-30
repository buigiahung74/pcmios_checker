#pragma once
#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

// High-frequency binary touch socket server (port 8101) for WebDriverAgent.
// Receives 16-byte PCMT packets over usbmuxd and injects multi-touch events via XCTest.
@interface FBTouchSocketServer : NSObject

+ (instancetype)sharedServer;
- (BOOL)startOnPort:(uint16_t)port;
- (void)stop;

@end

NS_ASSUME_NONNULL_END
