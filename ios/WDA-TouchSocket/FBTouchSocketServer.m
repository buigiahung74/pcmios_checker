#import "FBTouchSocketServer.h"

#import <UIKit/UIKit.h>
#import <XCTest/XCTest.h>
#import <arpa/inet.h>
#import <netinet/in.h>
#import <netinet/tcp.h>
#import <sys/socket.h>
#import <unistd.h>

#import "XCPointerEventPath.h"
#import "XCSynthesizedEventRecord.h"
#import "XCUIDevice.h"
#import "XCUIScreen.h"

#pragma pack(push, 1)
typedef struct {
    uint32_t magic;    // 0x544D4350 ('PCMT')
    uint8_t fingerId;  // 0..9
    uint8_t action;    // 0=Down, 1=Move, 2=Up, 3=ReleaseAll
    uint16_t reserved; // bits0..1: VideoOrientation
    float xNorm;
    float yNorm;
} PCMTouchPacket;

typedef struct {
    uint32_t magic;    // 0x4B434150 ('PACK')
    uint8_t orient;    // VideoOrientation (0=Port, 1=LandR, 2=Down, 3=LandL)
    uint8_t success;   // 1 if synthesizeEvent succeeded
    uint16_t reserved;
    float ptX;         // executed X in current viewport points
    float ptY;         // executed Y in current viewport points
    float screenW;     // active viewport width in points
    float screenH;     // active viewport height in points
} PCMTouchAck;
#pragma pack(pop)

static const uint32_t kPcmTouchMagic = 0x544D4350u;
static const uint32_t kPcmTouchAckMagic = 0x4B434150u;
static const NSUInteger kMaxFingers = 10;
static const NSUInteger kMaxWaypoints = 24;
static const NSUInteger kMaxQueuedTaps = 4;

typedef struct {
    CGPoint startNorm;
    CGPoint endNorm;
    double tapDurationSec;
} QueuedTapItem;

typedef struct {
    BOOL active;
    BOOL hasStart;
    BOOL held;
    BOOL movedBeyondTap;
    BOOL longPressFired;
    BOOL consumedInitialHold;
    BOOL hasLookDelta;
    uint32_t downGen;
    CFAbsoluteTime downTimestamp;
    double pendingHoldDuration;
    CGPoint originNorm;
    CGPoint startNorm;
    CGPoint curNorm;
    CGPoint lookDeltaNorm;
    CGPoint waypoints[kMaxWaypoints];
    uint8_t waypointCount;
    QueuedTapItem queuedTaps[kMaxQueuedTaps];
    uint8_t queuedTapCount;
} FingerState;

static void AppendWaypointWithSimplification(FingerState *fs, CGPoint pt) {
    if (fs->waypointCount == 0) {
        fs->waypoints[0] = pt;
        fs->waypointCount = 1;
        return;
    }
    CGPoint last = fs->waypoints[fs->waypointCount - 1];
    if (fabs(pt.x - last.x) < 0.0004 && fabs(pt.y - last.y) < 0.0004) {
        return;
    }
    if (fs->waypointCount < kMaxWaypoints) {
        fs->waypoints[fs->waypointCount++] = pt;
        return;
    }

    NSUInteger dropIdx = 1;
    double minDev = 1e9;
    for (NSUInteger i = 1; i + 1 < kMaxWaypoints; ++i) {
        CGPoint a = fs->waypoints[i - 1];
        CGPoint b = fs->waypoints[i];
        CGPoint c = fs->waypoints[i + 1];
        double abx = c.x - a.x;
        double aby = c.y - a.y;
        double segLen = hypot(abx, aby);
        double dev = segLen > 1e-6
            ? fabs((b.x - a.x) * aby - (b.y - a.y) * abx) / segLen
            : hypot(b.x - a.x, b.y - a.y);
        if (dev < minDev) {
            minDev = dev;
            dropIdx = i;
        }
    }
    for (NSUInteger i = dropIdx; i + 1 < kMaxWaypoints; ++i) {
        fs->waypoints[i] = fs->waypoints[i + 1];
    }
    fs->waypoints[kMaxWaypoints - 1] = pt;
}

static CGSize ResolvePhysicalPortraitPoints(void) {
    XCUIScreen *mainScreen = XCUIScreen.mainScreen;
    CGRect bounds = mainScreen.bounds;
    CGFloat scale = mainScreen.scale;
    if (scale <= 0.0) scale = 1.0;

    CGSize xcPts = CGSizeZero;
    if (bounds.size.width > 0.0 && bounds.size.height > 0.0) {
        CGFloat minSide = MIN(bounds.size.width, bounds.size.height);
        CGFloat maxSide = MAX(bounds.size.width, bounds.size.height);
        if (scale > 1.0 && minSide > 500.0) {
            minSide /= scale;
            maxSide /= scale;
        }
        xcPts = CGSizeMake(minSide, maxSide);
    }

    CGSize nativePts = CGSizeZero;
    CGRect nativeBounds = UIScreen.mainScreen.nativeBounds;
    CGFloat nativeScale = UIScreen.mainScreen.nativeScale;
    if (nativeScale <= 0.0) nativeScale = scale;
    if (nativeBounds.size.width > 0.0 && nativeBounds.size.height > 0.0 && nativeScale > 0.0) {
        CGFloat nMin = MIN(nativeBounds.size.width, nativeBounds.size.height) / nativeScale;
        CGFloat nMax = MAX(nativeBounds.size.width, nativeBounds.size.height) / nativeScale;
        nativePts = CGSizeMake(nMin, nMax);
    }

    if (xcPts.width >= 350.0 && xcPts.height >= 600.0) return xcPts;
    if (nativePts.width >= 350.0 && nativePts.height >= 600.0) return nativePts;
    if (xcPts.width > 0.0 && xcPts.height > 0.0) return xcPts;
    return CGSizeMake(375.0, 812.0);
}

static CGSize ViewportSizeForOrient(uint8_t orientCode, CGSize portraitSizePt) {
    if (orientCode == 1 || orientCode == 3) {
        return CGSizeMake(portraitSizePt.height, portraitSizePt.width);
    }
    return portraitSizePt;
}

// Map normalized display coordinates (matching PC shader rotation) back into physical Portrait points.
// XCTest XCPointerEventPath always takes points in the physical Portrait screen frame (375x812 on iPhone XS).
static CGPoint DisplayNormToPortraitPoint(CGPoint dispNorm, uint8_t orientCode, CGSize portraitSizePt) {
    CGFloat ux = fmin(0.998, fmax(0.002, dispNorm.x));
    CGFloat uy = fmin(0.998, fmax(0.002, dispNorm.y));
    CGFloat pxNorm = ux;
    CGFloat pyNorm = uy;

    switch (orientCode) {
        case 1: // LandscapeRight (PC rotated 90 deg CCW -> shader UV: (1 - uy, ux))
            pxNorm = 1.0 - uy;
            pyNorm = ux;
            break;
        case 2: // PortraitUpsideDown (PC rotated 180 deg -> shader UV: (1 - ux, 1 - uy))
            pxNorm = 1.0 - ux;
            pyNorm = 1.0 - uy;
            break;
        case 3: // LandscapeLeft (PC rotated 90 deg CW -> shader UV: (uy, 1 - ux))
            pxNorm = uy;
            pyNorm = 1.0 - ux;
            break;
        default: // Portrait
            pxNorm = ux;
            pyNorm = uy;
            break;
    }

    return CGPointMake(pxNorm * portraitSizePt.width, pyNorm * portraitSizePt.height);
}

static double DisplayDistancePt(CGPoint aNorm, CGPoint bNorm, uint8_t orientCode, CGSize portraitSizePt) {
    CGSize vs = ViewportSizeForOrient(orientCode, portraitSizePt);
    return hypot((bNorm.x - aNorm.x) * vs.width, (bNorm.y - aNorm.y) * vs.height);
}

@interface FBTouchSocketServer ()
- (void)acceptLoop;
- (void)handleClient:(int)cfd;
- (void)enqueuePacket:(PCMTouchPacket)pkt;
- (void)dispatchPendingGestureIfIdle;
- (void)resetAllState;
@end

@implementation FBTouchSocketServer {
    int _listenFd;
    int _activeClientFd;
    dispatch_queue_t _netQueue;
    dispatch_queue_t _stateQueue;
    BOOL _running;

    FingerState _fingers[kMaxFingers];
    BOOL _synthInFlight;
    BOOL _pendingTrigger;
    uint8_t _orientCode;
    CGSize _portraitSizePt;
    unsigned long long _displayId;
    BOOL _loggedFirstSuccess;
}

+ (instancetype)sharedServer {
    static FBTouchSocketServer *instance = nil;
    static dispatch_once_t onceToken;
    dispatch_once(&onceToken, ^{
        instance = [[self alloc] init];
    });
    return instance;
}

- (instancetype)init {
    self = [super init];
    if (self) {
        _listenFd = -1;
        _activeClientFd = -1;
        _netQueue = dispatch_queue_create("com.pcm.wda.touch.net", DISPATCH_QUEUE_SERIAL);
        _stateQueue = dispatch_queue_create("com.pcm.wda.touch.state", DISPATCH_QUEUE_SERIAL);
        _portraitSizePt = CGSizeMake(375.0, 812.0);
    }
    return self;
}

- (BOOL)startOnPort:(uint16_t)port {
    if (_running) return YES;

    void (^captureMainScreenInfo)(void) = ^{
        XCUIScreen *mainScreen = XCUIScreen.mainScreen;
        CGRect bounds = mainScreen.bounds;
        CGFloat scale = mainScreen.scale;
        self->_portraitSizePt = ResolvePhysicalPortraitPoints();
        if ([mainScreen respondsToSelector:@selector(displayID)]) {
            self->_displayId = (unsigned long long)mainScreen.displayID;
        }
        NSLog(@"[PCM-Touch] xcBounds=(%.0fx%.0f @%.1fx) -> portraitPts=(%.1fx%.1f) displayId=%llu",
              bounds.size.width, bounds.size.height, scale,
              self->_portraitSizePt.width, self->_portraitSizePt.height, self->_displayId);
    };
    if ([NSThread isMainThread]) {
        captureMainScreenInfo();
    } else {
        dispatch_sync(dispatch_get_main_queue(), captureMainScreenInfo);
    }

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return NO;

    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, (socklen_t)sizeof(yes));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_len = (uint8_t)sizeof(addr);
    addr.sin_family = AF_INET;
    addr.sin_port = OSSwapHostToBigInt16(port);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);

    if (bind(fd, (struct sockaddr *)&addr, (socklen_t)sizeof(addr)) != 0 || listen(fd, 4) != 0) {
        close(fd);
        return NO;
    }

    _listenFd = fd;
    _running = YES;

    __weak typeof(self) weakSelf = self;
    dispatch_async(_netQueue, ^{
        __strong typeof(weakSelf) strongSelf = weakSelf;
        if (strongSelf != nil) {
            [strongSelf acceptLoop];
        }
    });
    return YES;
}

- (void)stop {
    _running = NO;
    if (_listenFd >= 0) {
        close(_listenFd);
        _listenFd = -1;
    }
}

- (void)acceptLoop {
    while (_running && _listenFd >= 0) {
        struct sockaddr_in clientAddr;
        socklen_t addrLen = (socklen_t)sizeof(clientAddr);
        int cfd = accept(_listenFd, (struct sockaddr *)&clientAddr, &addrLen);
        if (cfd < 0) break;

        int noDelay = 1;
        setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &noDelay, (socklen_t)sizeof(noDelay));
        NSLog(@"[PCM-Touch] PC client connected on 8101");

        _activeClientFd = cfd;
        [self handleClient:cfd];
        _activeClientFd = -1;
        close(cfd);
        [self resetAllState];
    }
}

- (void)handleClient:(int)cfd {
    uint8_t buf[sizeof(PCMTouchPacket) * 64];
    size_t buffered = 0;

    while (_running) {
        ssize_t n = recv(cfd, buf + buffered, sizeof(buf) - buffered, 0);
        if (n <= 0) break;
        buffered += (size_t)n;

        size_t offset = 0;
        while (buffered - offset >= sizeof(PCMTouchPacket)) {
            PCMTouchPacket pkt;
            memcpy(&pkt, buf + offset, sizeof(PCMTouchPacket));
            if (pkt.magic != kPcmTouchMagic) {
                offset += 1;
                continue;
            }
            offset += sizeof(PCMTouchPacket);
            [self enqueuePacket:pkt];
        }

        if (offset > 0 && offset < buffered) {
            memmove(buf, buf + offset, buffered - offset);
        }
        buffered -= offset;
    }
}

- (void)resetAllState {
    dispatch_async(_stateQueue, ^{
        for (NSUInteger i = 0; i < kMaxFingers; ++i) {
            uint32_t nextGen = self->_fingers[i].downGen + 1;
            memset(&self->_fingers[i], 0, sizeof(FingerState));
            self->_fingers[i].downGen = nextGen;
        }
        self->_pendingTrigger = NO;
    });
}

- (void)enqueuePacket:(PCMTouchPacket)pkt {
    const CGFloat xn = (CGFloat)fminf(0.998f, fmaxf(0.002f, pkt.xNorm));
    const CGFloat yn = (CGFloat)fminf(0.998f, fmaxf(0.002f, pkt.yNorm));
    const uint8_t orientCode = (uint8_t)(pkt.reserved & 0x3u);

    __weak typeof(self) weakSelf = self;
    dispatch_async(_stateQueue, ^{
        self->_orientCode = orientCode;

        if (pkt.action == 3) { // ReleaseAll
            for (NSUInteger i = 0; i < kMaxFingers; ++i) {
                uint32_t nextGen = self->_fingers[i].downGen + 1;
                memset(&self->_fingers[i], 0, sizeof(FingerState));
                self->_fingers[i].downGen = nextGen;
            }
            self->_pendingTrigger = NO;
            return;
        }
        if (pkt.fingerId >= kMaxFingers) return;

        FingerState *fs = &self->_fingers[pkt.fingerId];
        CGPoint pt = CGPointMake(xn, yn);
        CFAbsoluteTime now = CFAbsoluteTimeGetCurrent();

        if (pkt.fingerId == 9) {
            // Direct mouse passthrough: crisp UI/game clicks (< 6.5pt tremor still clicks via queuedTaps),
            // responsive stationary hold (240ms), and smooth multi-waypoint continuous drags/drawing.
            if (pkt.action == 0) { // Down
                fs->downGen += 1;
                fs->held = YES;
                fs->hasStart = YES;
                fs->movedBeyondTap = NO;
                fs->longPressFired = NO;
                fs->consumedInitialHold = NO;
                fs->downTimestamp = now;
                fs->pendingHoldDuration = 0.0;
                fs->originNorm = pt;
                fs->startNorm = pt;
                fs->curNorm = pt;
                fs->waypointCount = 0;
                AppendWaypointWithSimplification(fs, pt);
                fs->active = NO;

                uint32_t gen = fs->downGen;
                dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(240 * NSEC_PER_MSEC)),
                               self->_stateQueue, ^{
                    __strong typeof(weakSelf) s = weakSelf;
                    if (s == nil) return;
                    FingerState *df = &s->_fingers[9];
                    if (df->downGen == gen && df->held && !df->movedBeyondTap && !df->longPressFired) {
                        df->longPressFired = YES;
                        df->pendingHoldDuration = 0.24;
                        df->active = YES;
                        s->_pendingTrigger = YES;
                        [s dispatchPendingGestureIfIdle];
                    }
                });
            } else if (pkt.action == 1) { // Move
                if (!fs->hasStart) {
                    fs->hasStart = YES;
                    fs->held = YES;
                    fs->movedBeyondTap = YES;
                    fs->originNorm = pt;
                    fs->startNorm = pt;
                    fs->curNorm = pt;
                    fs->downTimestamp = now;
                    fs->waypointCount = 0;
                    AppendWaypointWithSimplification(fs, pt);
                } else {
                    AppendWaypointWithSimplification(fs, pt);
                    fs->curNorm = pt;
                    fs->held = YES;
                }
                double spanPt = DisplayDistancePt(fs->originNorm, pt, self->_orientCode, self->_portraitSizePt);
                if (!fs->movedBeyondTap && spanPt >= 6.5) {
                    fs->movedBeyondTap = YES;
                }
                if (fs->movedBeyondTap) {
                    fs->active = YES;
                    self->_pendingTrigger = YES;
                }
            } else if (pkt.action == 2) { // Up
                fs->downGen += 1;
                fs->held = NO;
                if (!fs->hasStart) {
                    fs->originNorm = pt;
                    fs->startNorm = pt;
                    fs->downTimestamp = now;
                }
                double spanPt = DisplayDistancePt(fs->originNorm, pt, self->_orientCode, self->_portraitSizePt);
                if (fs->movedBeyondTap || spanPt >= 6.5) {
                    fs->curNorm = pt;
                    AppendWaypointWithSimplification(fs, pt);
                    if (!fs->longPressFired) {
                        fs->active = YES;
                        self->_pendingTrigger = YES;
                    } else {
                        fs->active = NO;
                        fs->hasStart = NO;
                        fs->waypointCount = 0;
                    }
                } else if (!fs->longPressFired) {
                    // Clean click/tap: enqueue single-point tap at original Down position so minor mouse tremor never cancels clicks.
                    double heldSec = fmin(0.24, fmax(0.032, now - fs->downTimestamp));
                    if (fs->queuedTapCount < kMaxQueuedTaps) {
                        QueuedTapItem *item = &fs->queuedTaps[fs->queuedTapCount++];
                        item->startNorm = fs->originNorm;
                        item->endNorm = fs->originNorm;
                        item->tapDurationSec = heldSec;
                    } else {
                        QueuedTapItem *item = &fs->queuedTaps[kMaxQueuedTaps - 1];
                        item->startNorm = fs->originNorm;
                        item->endNorm = fs->originNorm;
                        item->tapDurationSec = heldSec;
                    }
                    fs->hasStart = NO;
                    fs->movedBeyondTap = NO;
                    fs->waypointCount = 0;
                    fs->active = YES;
                    self->_pendingTrigger = YES;
                } else {
                    fs->active = NO;
                    fs->hasStart = NO;
                    fs->movedBeyondTap = NO;
                    fs->waypointCount = 0;
                }
            }
            [self dispatchPendingGestureIfIdle];
            return;
        }

        if (pkt.fingerId >= 3) {
            // Discrete tap / swipe / zoom controls: queue start->end in circular array so fast Down+Up never drops.
            if (pkt.action == 0) { // Down
                fs->held = YES;
                fs->hasStart = YES;
                fs->originNorm = pt;
                fs->startNorm = pt;
                fs->curNorm = pt;
                if (fs->queuedTapCount < kMaxQueuedTaps) {
                    fs->queuedTaps[fs->queuedTapCount].startNorm = pt;
                    fs->queuedTaps[fs->queuedTapCount].endNorm = pt;
                    fs->queuedTaps[fs->queuedTapCount].tapDurationSec = 0.022;
                    fs->queuedTapCount += 1;
                } else {
                    fs->queuedTaps[kMaxQueuedTaps - 1].startNorm = pt;
                    fs->queuedTaps[kMaxQueuedTaps - 1].endNorm = pt;
                    fs->queuedTaps[kMaxQueuedTaps - 1].tapDurationSec = 0.022;
                }
                fs->active = YES;
                self->_pendingTrigger = YES;
            } else if (pkt.action == 1) { // Move (e.g. swipe endpoint update before Up)
                if (fs->queuedTapCount > 0) {
                    fs->queuedTaps[fs->queuedTapCount - 1].endNorm = pt;
                }
                fs->curNorm = pt;
            } else if (pkt.action == 2) { // Up
                fs->held = NO;
                if (fs->queuedTapCount > 0) {
                    double endDelta = DisplayDistancePt(
                        fs->queuedTaps[fs->queuedTapCount - 1].startNorm,
                        pt, self->_orientCode, self->_portraitSizePt);
                    if (endDelta >= 4.0) {
                        fs->queuedTaps[fs->queuedTapCount - 1].endNorm = pt;
                    }
                    fs->active = YES;
                    self->_pendingTrigger = YES;
                } else {
                    fs->active = NO;
                    fs->hasStart = NO;
                }
            }
            [self dispatchPendingGestureIfIdle];
            return;
        }

        // Fingers 0 (WASD), 1 (Mouse Look), 2 (Fire + Keo Tam)
        if (pkt.fingerId == 1) {
            if (pkt.action == 0) { // Down (anchor start; preserve any pending look delta)
                fs->held = YES;
                fs->hasStart = YES;
                fs->originNorm = pt;
                fs->startNorm = pt;
                fs->curNorm = pt;
            } else if (pkt.action == 1) { // Move
                if (!fs->hasStart) {
                    fs->originNorm = pt;
                    fs->startNorm = pt;
                    fs->curNorm = pt;
                    fs->hasStart = YES;
                }
                fs->lookDeltaNorm.x += (pt.x - fs->curNorm.x);
                fs->lookDeltaNorm.y += (pt.y - fs->curNorm.y);
                fs->hasLookDelta = YES;
                fs->curNorm = pt;
                fs->held = YES;
            } else if (pkt.action == 2) { // Up: accumulate total Look delta and trigger smooth swipe
                fs->held = NO;
                if (!fs->hasStart) {
                    fs->originNorm = pt;
                    fs->startNorm = pt;
                    fs->hasStart = YES;
                }
                fs->lookDeltaNorm.x += (pt.x - fs->curNorm.x);
                fs->lookDeltaNorm.y += (pt.y - fs->curNorm.y);
                fs->hasLookDelta = YES;
                fs->curNorm = CGPointMake(
                    fmin(0.996, fmax(0.004, fs->startNorm.x + fs->lookDeltaNorm.x)),
                    fmin(0.996, fmax(0.004, fs->startNorm.y + fs->lookDeltaNorm.y)));
                fs->active = YES;
                self->_pendingTrigger = YES;
            }
            [self dispatchPendingGestureIfIdle];
            return;
        }

        if (pkt.action == 0) { // Down (Finger 0 WASD / Finger 2 Fire)
            fs->held = YES;
            fs->hasStart = YES;
            fs->originNorm = pt;
            fs->startNorm = pt;
            fs->curNorm = pt;
            fs->waypointCount = 0;
            AppendWaypointWithSimplification(fs, pt);
            fs->active = YES;
            self->_pendingTrigger = YES;
        } else if (pkt.action == 1) { // Move
            if (!fs->hasStart) {
                fs->originNorm = pt;
                fs->startNorm = pt;
                fs->hasStart = YES;
                fs->waypointCount = 0;
            }
            AppendWaypointWithSimplification(fs, pt);
            fs->held = YES;
            fs->curNorm = pt;
            fs->active = YES;
            self->_pendingTrigger = YES;
        } else if (pkt.action == 2) { // Up
            fs->held = NO;
            fs->active = NO;
            fs->hasStart = NO;
            fs->waypointCount = 0;
        }

        [self dispatchPendingGestureIfIdle];
    });
}

- (void)dispatchPendingGestureIfIdle {
    if (_synthInFlight || !_pendingTrigger) return;
    _pendingTrigger = NO;

    const uint8_t orientCode = _orientCode;
    const CGSize portraitSize = _portraitSizePt;
    const CGSize viewSize = ViewportSizeForOrient(orientCode, portraitSize);

    typedef struct {
        CGPoint points[kMaxWaypoints];
        uint8_t pointCount;
        uint8_t fingerId;
        BOOL isTap;
        double holdBeforeDragSec;
        double dragDurationSec;
        double edgeHoldSec;
        double tapDurationSec;
    } QueuedStroke;

    QueuedStroke strokes[kMaxFingers];
    NSUInteger strokeCount = 0;
    BOOL moreWorkAfter = NO;
    BOOL hasAckPoint = NO;
    BOOL wasdDispatched = NO;
    CGPoint lastViewNorm = CGPointMake(0.5, 0.5);
    CFAbsoluteTime now = CFAbsoluteTimeGetCurrent();

    for (NSUInteger i = 0; i < kMaxFingers; ++i) {
        FingerState *fs = &_fingers[i];
        if (!fs->active && fs->queuedTapCount == 0) continue;

        QueuedStroke *st = &strokes[strokeCount];
        memset(st, 0, sizeof(QueuedStroke));
        st->fingerId = (uint8_t)i;

        // 1) Queued single-tap / swipe / zoom slots (3..8) OR pending click-taps queued on finger 9
        if ((i >= 3 && i <= 8) || (i == 9 && fs->queuedTapCount > 0)) {
            if (fs->queuedTapCount == 0) {
                fs->active = NO;
                continue;
            }
            QueuedTapItem item = fs->queuedTaps[0];
            for (uint8_t q = 1; q < fs->queuedTapCount; ++q) {
                fs->queuedTaps[q - 1] = fs->queuedTaps[q];
            }
            fs->queuedTapCount -= 1;

            CGPoint p0 = DisplayNormToPortraitPoint(item.startNorm, orientCode, portraitSize);
            CGPoint p1 = DisplayNormToPortraitPoint(item.endNorm, orientCode, portraitSize);
            double dist = hypot(p1.x - p0.x, p1.y - p0.y);
            if (dist >= 4.0) {
                st->points[0] = p0;
                st->points[1] = p1;
                st->pointCount = 2;
                st->isTap = NO;
                st->dragDurationSec = 0.018;
                lastViewNorm = item.endNorm;
            } else {
                st->points[0] = p0;
                st->pointCount = 1;
                st->isTap = YES;
                st->tapDurationSec = item.tapDurationSec > 0.0 ? item.tapDurationSec : 0.024;
                lastViewNorm = item.startNorm;
            }
            hasAckPoint = YES;
            strokeCount += 1;
            if (fs->queuedTapCount > 0 || (i == 9 && fs->held && fs->movedBeyondTap)) {
                moreWorkAfter = YES;
            } else {
                fs->active = NO;
                if (i != 9 || !fs->held) {
                    fs->hasStart = NO;
                    fs->waypointCount = 0;
                }
            }
            continue;
        }

        // 2) Finger 1 (F1 Mouse Look / Free Look): fast 4-point swipe with deadzone pre-jump, NEVER tap/click.
        if (i == 1) {
            CGPoint pStart = DisplayNormToPortraitPoint(fs->startNorm, orientCode, portraitSize);
            CGPoint pEnd = DisplayNormToPortraitPoint(fs->curNorm, orientCode, portraitSize);
            double dx = pEnd.x - pStart.x;
            double dy = pEnd.y - pStart.y;
            double dist = hypot(dx, dy);
            fs->lookDeltaNorm = CGPointZero;
            fs->hasLookDelta = NO;
            fs->active = NO;
            fs->hasStart = NO;
            fs->waypointCount = 0;

            if (dist < 4.5) {
                // Sub-pan movement would register as an unintended tap/click on iOS: skip cleanly.
                continue;
            }

            // Skip Unity/UIKit initial pan slop (~3.2 pt) on first move so slow & medium camera turns feel 1:1.
            double slopBoost = 3.2;
            double boostScale = (dist + slopBoost) / dist;
            CGPoint pAdjEnd = CGPointMake(
                fmin(portraitSize.width - 4.0, fmax(4.0, pStart.x + dx * boostScale)),
                fmin(portraitSize.height - 4.0, fmax(4.0, pStart.y + dy * boostScale)));
            double ax = pAdjEnd.x - pStart.x;
            double ay = pAdjEnd.y - pStart.y;

            st->points[0] = pStart;
            st->points[1] = CGPointMake(pStart.x + ax * 0.45, pStart.y + ay * 0.45);
            st->points[2] = CGPointMake(pStart.x + ax * 0.82, pStart.y + ay * 0.82);
            st->points[3] = pAdjEnd;
            st->pointCount = 4;
            st->isTap = NO;
            st->dragDurationSec = 0.010;
            st->edgeHoldSec = 0.0;
            lastViewNorm = fs->curNorm;
            hasAckPoint = YES;
            strokeCount += 1;
            continue;
        }

        // 3) Finger 0 (WASD): rapid 4ms pull from originNorm -> curNorm with sustained target hold.
        if (i == 0) {
            CGPoint pOrigin = DisplayNormToPortraitPoint(fs->originNorm, orientCode, portraitSize);
            CGPoint pCur = DisplayNormToPortraitPoint(fs->curNorm, orientCode, portraitSize);
            double dx = pCur.x - pOrigin.x;
            double dy = pCur.y - pOrigin.y;
            double dist = hypot(dx, dy);
            if (dist >= 2.0) {
                st->points[0] = pOrigin;
                st->points[1] = CGPointMake(pOrigin.x + dx * 0.72, pOrigin.y + dy * 0.72);
                st->points[2] = pCur;
                st->pointCount = 3;
                st->isTap = NO;
                st->dragDurationSec = 0.005;
                st->edgeHoldSec = 0.044;
            } else {
                st->points[0] = pCur;
                st->pointCount = 1;
                st->isTap = YES;
                st->tapDurationSec = 0.036;
            }
            fs->active = NO;
            fs->waypointCount = 0;
            if (!fs->held) {
                fs->hasStart = NO;
            }
            wasdDispatched = YES;
            if (!hasAckPoint) {
                lastViewNorm = fs->curNorm;
                hasAckPoint = YES;
            }
            strokeCount += 1;
            continue;
        }

        // 4) Finger 2 (Fire) and Finger 9 (Direct Mouse drag / long press)
        uint8_t wpCount = fs->waypointCount;
        if (wpCount == 0) {
            st->points[0] = DisplayNormToPortraitPoint(fs->startNorm, orientCode, portraitSize);
            st->points[1] = DisplayNormToPortraitPoint(fs->curNorm, orientCode, portraitSize);
            double dist = hypot(st->points[1].x - st->points[0].x, st->points[1].y - st->points[0].y);
            st->pointCount = (dist >= 2.0) ? 2 : 1;
        } else {
            st->points[0] = DisplayNormToPortraitPoint(fs->startNorm, orientCode, portraitSize);
            uint8_t outIdx = 1;
            for (uint8_t k = 0; k < wpCount && outIdx < kMaxWaypoints; ++k) {
                CGPoint p = DisplayNormToPortraitPoint(fs->waypoints[k], orientCode, portraitSize);
                CGPoint prev = st->points[outIdx - 1];
                if (hypot(p.x - prev.x, p.y - prev.y) >= 1.2) {
                    st->points[outIdx++] = p;
                }
            }
            CGPoint endPt = DisplayNormToPortraitPoint(fs->curNorm, orientCode, portraitSize);
            CGPoint tail = st->points[outIdx - 1];
            if (hypot(endPt.x - tail.x, endPt.y - tail.y) >= 1.0 && outIdx < kMaxWaypoints) {
                st->points[outIdx++] = endPt;
            }
            st->pointCount = outIdx;
        }
        st->isTap = (st->pointCount <= 1);
        lastViewNorm = fs->curNorm;
        hasAckPoint = YES;

        if (i == 9) {
            if (st->isTap) {
                st->tapDurationSec = (fs->pendingHoldDuration > 0.0) ? fs->pendingHoldDuration : 0.032;
            } else if (!fs->consumedInitialHold && !fs->longPressFired) {
                double heldBeforeDrag = now - fs->downTimestamp;
                if (heldBeforeDrag >= 0.08) {
                    st->holdBeforeDragSec = fmin(0.24, heldBeforeDrag);
                }
            }
            fs->consumedInitialHold = YES;
            fs->pendingHoldDuration = 0.0;
            fs->startNorm = fs->curNorm;
            fs->waypointCount = 0;
            fs->active = NO;
            if (fs->held) {
                AppendWaypointWithSimplification(fs, fs->curNorm);
            } else {
                fs->hasStart = NO;
                fs->movedBeyondTap = NO;
            }
        } else {
            // Finger 2 (Fire + Keo Tam): fast non-blocking drag/hold, always clear active after dispatch.
            st->dragDurationSec = 0.014;
            st->edgeHoldSec = 0.006;
            st->tapDurationSec = 0.024;
            fs->startNorm = fs->curNorm;
            fs->waypointCount = 0;
            fs->active = NO;
            if (fs->held) {
                AppendWaypointWithSimplification(fs, fs->curNorm);
            } else {
                fs->hasStart = NO;
            }
        }

        strokeCount += 1;
    }

    // Co-schedule active WASD alongside camera turn or fire so walking never pauses during multi-touch actions.
    if (strokeCount > 0 && !wasdDispatched && strokeCount < kMaxFingers) {
        FingerState *wf = &_fingers[0];
        if (wf->held && wf->hasStart) {
            QueuedStroke *wst = &strokes[strokeCount++];
            memset(wst, 0, sizeof(QueuedStroke));
            wst->fingerId = 0;
            CGPoint pOrigin = DisplayNormToPortraitPoint(wf->originNorm, orientCode, portraitSize);
            CGPoint pCur = DisplayNormToPortraitPoint(wf->curNorm, orientCode, portraitSize);
            double dx = pCur.x - pOrigin.x;
            double dy = pCur.y - pOrigin.y;
            double dist = hypot(dx, dy);
            if (dist >= 2.0) {
                wst->points[0] = pOrigin;
                wst->points[1] = CGPointMake(pOrigin.x + dx * 0.72, pOrigin.y + dy * 0.72);
                wst->points[2] = pCur;
                wst->pointCount = 3;
                wst->isTap = NO;
                wst->dragDurationSec = 0.004;
                wst->edgeHoldSec = 0.010;
            } else {
                wst->points[0] = pCur;
                wst->pointCount = 1;
                wst->isTap = YES;
                wst->tapDurationSec = 0.014;
            }
        }
    }

    // If Mouse Look or Tap also arrived alongside solo WASD, keep WASD slice short so partner isn't delayed.
    if (wasdDispatched && strokeCount > 1) {
        for (NSUInteger s = 0; s < strokeCount; ++s) {
            if (strokes[s].fingerId == 0 && !strokes[s].isTap) {
                strokes[s].edgeHoldSec = 0.012;
            }
        }
    }

    if (moreWorkAfter) {
        _pendingTrigger = YES;
    }
    if (strokeCount == 0) return;

    _synthInFlight = YES;
    NSData *strokeData = [NSData dataWithBytes:strokes length:(sizeof(QueuedStroke) * strokeCount)];
    const CGPoint ackViewPt = CGPointMake(lastViewNorm.x * viewSize.width, lastViewNorm.y * viewSize.height);
    __weak typeof(self) weakSelf = self;

    dispatch_async(dispatch_get_main_queue(), ^{
        __strong typeof(weakSelf) strongSelf = weakSelf;
        if (strongSelf == nil) return;

        // Always use UIInterfaceOrientationPortrait since points are pre-transformed to physical Portrait frame.
        XCSynthesizedEventRecord *record =
            [[XCSynthesizedEventRecord alloc] initWithName:@"PCMGesture"
                                      interfaceOrientation:UIInterfaceOrientationPortrait];

        const QueuedStroke *items = (const QueuedStroke *)strokeData.bytes;
        NSUInteger count = strokeData.length / sizeof(QueuedStroke);
        for (NSUInteger idx = 0; idx < count; ++idx) {
            const QueuedStroke *st = &items[idx];
            XCPointerEventPath *path = [[XCPointerEventPath alloc] initForTouchAtPoint:st->points[0] offset:0.0];
            if (st->pointCount >= 2 && !st->isTap) {
                double t0 = st->holdBeforeDragSec;
                if (t0 >= 0.02) {
                    [path moveToPoint:st->points[0] atOffset:t0];
                }
                const double dragDur = st->dragDurationSec > 0.0
                    ? st->dragDurationSec
                    : fmin(0.032, fmax(0.014, 0.004 * (double)(st->pointCount - 1) + 0.010));
                for (uint8_t p = 1; p < st->pointCount; ++p) {
                    const double t = t0 + dragDur * ((double)p / (double)(st->pointCount - 1));
                    [path moveToPoint:st->points[p] atOffset:t];
                }
                if (st->edgeHoldSec > 0.002) {
                    CGPoint holdPt = st->points[st->pointCount - 1];
                    if (st->fingerId == 0 && st->edgeHoldSec >= 0.020) {
                        CGPoint pulsePt = CGPointMake(
                            fmin(portraitSize.width - 4.0, fmax(4.0, holdPt.x + 0.6)),
                            holdPt.y);
                        [path moveToPoint:pulsePt atOffset:(t0 + dragDur + st->edgeHoldSec * 0.5)];
                    }
                    [path moveToPoint:holdPt atOffset:(t0 + dragDur + st->edgeHoldSec)];
                }
                double liftGap = (st->fingerId == 1) ? 0.002 : 0.003;
                [path liftUpAtOffset:(t0 + dragDur + st->edgeHoldSec + liftGap)];
            } else {
                const double dur = st->tapDurationSec > 0.0 ? st->tapDurationSec : 0.022;
                [path liftUpAtOffset:dur];
            }
            [record addPointerEventPath:path];
        }

        [[XCUIDevice.sharedDevice eventSynthesizer] synthesizeEvent:record completion:^(BOOL success, NSError *error) {
            if (!success || error != nil) {
                NSLog(@"[PCM-Touch] synthesizeEvent error: %@", error.localizedDescription);
            } else if (!strongSelf->_loggedFirstSuccess) {
                strongSelf->_loggedFirstSuccess = YES;
                NSLog(@"[PCM-Touch] first synthesizeEvent succeeded (ori=%u view=%.0fx%.0f phys=%.0fx%.0f)",
                      (unsigned)orientCode, viewSize.width, viewSize.height,
                      portraitSize.width, portraitSize.height);
            }
            int ackFd = strongSelf->_activeClientFd;
            if (hasAckPoint && ackFd >= 0) {
                PCMTouchAck ack;
                ack.magic = kPcmTouchAckMagic;
                ack.orient = orientCode;
                ack.success = (success && error == nil) ? 1 : 0;
                ack.reserved = 0;
                ack.ptX = (float)ackViewPt.x;
                ack.ptY = (float)ackViewPt.y;
                ack.screenW = (float)viewSize.width;
                ack.screenH = (float)viewSize.height;
                send(ackFd, &ack, sizeof(ack), 0);
            }
            dispatch_async(strongSelf->_stateQueue, ^{
                strongSelf->_synthInFlight = NO;
                // Zero-gap D-pad self-pump: while WASD is held down, re-arm immediately on completion.
                if (strongSelf->_fingers[0].held && strongSelf->_fingers[0].hasStart && !strongSelf->_pendingTrigger) {
                    strongSelf->_fingers[0].active = YES;
                    strongSelf->_pendingTrigger = YES;
                }
                if (strongSelf->_pendingTrigger) {
                    [strongSelf dispatchPendingGestureIfIdle];
                }
            });
        }];
    });
}

@end
