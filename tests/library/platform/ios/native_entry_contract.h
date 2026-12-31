// Declaration-only test doubles for the Windows/Linux LLVM smoke test. No Apple SDK headers.
// Model only the names the entry consumes. No object here implements UIKit behavior.

#pragma once
typedef signed char BOOL;
#define YES ((BOOL)1)
#define NO ((BOOL)0)
#define nil ((id)0)
typedef double CGFloat;
typedef struct {
    CGFloat width, height;
} CGSize;
typedef struct {
    CGFloat x, y;
} CGPoint;
typedef struct {
    CGPoint origin;
    CGSize size;
} CGRect;
extern const CGRect CGRectZero;
typedef unsigned long NSUInteger;
@class NSString, NSObject, NSArray, UIWindow, UITraitCollection, UIColor, UIView, CALayer, UILayoutGuide,
    NSLayoutAnchor, NSLayoutConstraint, NSRunLoop, UIWindowScene, UIViewController;
@protocol NSObject
- (BOOL)isKindOfClass:(Class)cls;
@end
__attribute__((objc_root_class))
@interface NSObject<NSObject>
+ (Class)class;
+ (instancetype)alloc;
- (instancetype)init;
- (void)performSelectorOnMainThread:(SEL)s withObject:(id)object waitUntilDone:(BOOL)wait;
@end
@interface NSString : NSObject
@property(readonly) const char* fileSystemRepresentation;
- (BOOL)isEqualToString:(NSString*)str;
@end
@interface NSError : NSObject
@end
extern "C" void NSLog(NSString* format, ...) __attribute__((format(__NSString__, 1, 2)));
@interface NSDictionary : NSObject
- (id)objectForKeyedSubscript:(id)key;
@end
@interface NSNotification : NSObject
@property(readonly) NSString* name;
@property(readonly) NSDictionary* userInfo;
@end
@interface NSNotificationCenter : NSObject
+ (instancetype)defaultCenter;
- (void)addObserver:(id)o selector:(SEL)sel name:(NSString*)name object:(id)obj;
- (void)removeObserver:(id)o;
@end
@interface NSArray : NSObject
+ (instancetype)arrayWithObjects:(const id[])items count:(NSUInteger)n;
@end
@interface NSSet<T> : NSObject
@property(readonly) T anyObject;
- (BOOL)containsObject:(T)val;
@end
@interface NSNumber : NSObject
@property(readonly) NSUInteger unsignedIntegerValue;
@end
@interface NSBundle : NSObject
+ (instancetype)mainBundle;
@property(readonly) NSString* resourcePath;
@end
@interface NSRunLoop : NSObject
+ (instancetype)mainRunLoop;
@end
@interface NSThread : NSObject
+ (BOOL)isMainThread;
@end
@interface UIResponder : NSObject
@end
enum { UISceneActivationStateForegroundActive = 0 };
@interface UIScene : NSObject
@property(readonly) int activationState;
@end
@interface UIWindowScene : UIScene
@end
@interface UITraitCollection : NSObject
@property(readonly) CGFloat displayScale;
@end
@interface UIColor : NSObject
+ (instancetype)blackColor;
@end
@interface UIEvent : NSObject
@end
@interface UITouch : NSObject
- (CGPoint)locationInView:(UIView*)view;
@end
enum { UIGestureRecognizerStateBegan = 1 };
@interface UIGestureRecognizer : NSObject
- (instancetype)initWithTarget:(id)target action:(SEL)action;
@property(readonly) long state;
@end
@interface UILongPressGestureRecognizer : UIGestureRecognizer
@property NSUInteger numberOfTouchesRequired;
@property double minimumPressDuration;
@end
@interface NSLayoutAnchor : NSObject
- (NSLayoutConstraint*)constraintEqualToAnchor:(NSLayoutAnchor*)anchor;
@end
@interface NSLayoutConstraint : NSObject
+ (void)activateConstraints:(NSArray*)ary;
@end
@protocol LayoutAnchors
@property(readonly) NSLayoutAnchor *leadingAnchor, *trailingAnchor, *topAnchor, *bottomAnchor;
@end
@interface UILayoutGuide : NSObject <LayoutAnchors>
@end
@interface UIView : UIResponder <LayoutAnchors>
- (instancetype)initWithFrame:(CGRect)frame;
- (void)layoutSubviews;
- (void)addSubview:(UIView*)view;
- (void)addGestureRecognizer:(UIGestureRecognizer*)gesture;
@property(readonly) UIWindow* window;
@property(readonly) CGRect bounds;
@property(readonly) CALayer* layer;
@property(readonly) UITraitCollection* traitCollection;
@property(readonly) UILayoutGuide* safeAreaLayoutGuide;
@property(strong) UIColor* backgroundColor;
@property BOOL translatesAutoresizingMaskIntoConstraints;
@property BOOL multipleTouchEnabled;
@end
@interface UIWindow : UIView
@property(readonly, getter=isKeyWindow) BOOL keyWindow;
@property(strong) UIViewController* rootViewController;
- (instancetype)initWithWindowScene:(UIWindowScene*)scene;
- (void)makeKeyAndVisible;
@end
@interface UIViewController : UIResponder
@property(strong) UIView* view;
@end
@protocol UIWindowSceneDelegate <NSObject>
@optional
@property(nonatomic, strong) UIWindow* window;
@end
@protocol UIApplicationDelegate <NSObject>
@end
@class UISceneSession, UISceneConnectionOptions;
@interface CALayer : NSObject
+ (instancetype)layer;
- (void)addSublayer:(CALayer*)layer;
- (void)removeFromSuperlayer;
@property CGRect frame;
@property CGFloat contentsScale;
@end
@interface CAMetalLayer : CALayer
@end
@interface CATransaction : NSObject
+ (void)begin;
+ (void)setDisableActions:(BOOL)disable;
+ (void)commit;
@end
@interface CADisplayLink : NSObject
+ (instancetype)displayLinkWithTarget:(id)t selector:(SEL)sel;
- (void)addToRunLoop:(NSRunLoop*)loop forMode:(NSString*)mode;
- (void)invalidate;
@property(getter=isPaused) BOOL paused;
@end
extern NSString* const UIWindowDidBecomeKeyNotification;
extern NSString* const UIWindowDidResignKeyNotification;
extern NSString* const AVAudioSessionInterruptionNotification;
extern NSString* const AVAudioSessionInterruptionTypeKey;
extern NSString* const AVAudioSessionInterruptionReasonKey;
extern NSString* const AVAudioSessionCategoryAmbient;
@interface AVAudioSession : NSObject
+ (instancetype)sharedInstance;
- (BOOL)setCategory:(NSString*)category error:(NSError**)error;
- (BOOL)setActive:(BOOL)active error:(NSError**)error;
@end
extern NSString* const UIApplicationWillTerminateNotification;
extern NSString* const NSRunLoopCommonModes;
enum { AVAudioSessionInterruptionTypeBegan = 1 };
enum { AVAudioSessionInterruptionReasonAppWasSuspended __attribute__((deprecated)) = 1 };
extern "C" int UIApplicationMain(int, char**, NSString*, NSString*);
extern "C" NSString* NSStringFromClass(Class);
