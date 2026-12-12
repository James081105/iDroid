// A regular UIKit app for the iDroid app installer and browser smoke test.
#import <UIKit/UIKit.h>

static NSNotificationName const SmokePressObserved = @"SmokePressObserved";
static NSUInteger smokePresses;

@interface SmokeApplication : UIApplication
@end

@implementation SmokeApplication
- (void)sendEvent:(UIEvent *)event {
  if (event.type == UIEventTypePresses) {
    ++smokePresses;
    [NSNotificationCenter.defaultCenter postNotificationName:SmokePressObserved object:nil];
  }
  [super sendEvent:event];
}
@end

@interface SmokeScene : UIResponder <UIWindowSceneDelegate>
@property(nonatomic, strong) UIWindow *window;
@property(nonatomic, strong) UILabel *status;
@property(nonatomic, strong) UILabel *pressStatus;
@property(nonatomic, strong) UITextField *field;
- (void)openURLString:(NSString *)url;
@end

@implementation SmokeScene
- (UIButton *)button:(NSString *)title action:(SEL)action {
  UIButton *button = [UIButton buttonWithType:UIButtonTypeSystem];
  [button setTitle:title forState:UIControlStateNormal];
  [button addTarget:self action:action forControlEvents:UIControlEventTouchUpInside];
  return button;
}

- (void)scene:(UIScene *)scene willConnectToSession:(UISceneSession *)session
                     options:(UISceneConnectionOptions *)options {
  (void)session;
  (void)options;
  if (![scene isKindOfClass:UIWindowScene.class]) return;
  self.window = [[UIWindow alloc] initWithWindowScene:(UIWindowScene *)scene];
  UIViewController *controller = [UIViewController new];
  controller.view.backgroundColor = UIColor.systemBackgroundColor;
  UILabel *title = [UILabel new];
  title.text = @"iDroid Web Smoke";
  title.font = [UIFont preferredFontForTextStyle:UIFontTextStyleTitle1];
  UITextField *field = [UITextField new];
  field.placeholder = @"Type test text or a full web URL";
  field.borderStyle = UITextBorderStyleRoundedRect;
  field.autocorrectionType = UITextAutocorrectionTypeNo;
  field.autocapitalizationType = UITextAutocapitalizationTypeNone;
  field.spellCheckingType = UITextSpellCheckingTypeNo;
  field.accessibilityIdentifier = @"smoke-text-field";
  [field addTarget:self action:@selector(textChanged:) forControlEvents:UIControlEventEditingChanged];
  self.field = field;
  self.status = [UILabel new];
  self.status.text = @"No text entered yet";
  self.status.numberOfLines = 0;
  self.pressStatus = [UILabel new];
  [self pressesObserved:nil];
  [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(pressesObserved:)
                                             name:SmokePressObserved object:nil];
  UIButton *local = [self button:@"Open local checkpoint" action:@selector(openLocal:)];
  UIButton *public = [self button:@"Open example.org" action:@selector(openPublic:)];
  UIButton *insert = [self button:@"Insert test text in this field" action:@selector(insertText:)];
  UIButton *copy = [self button:@"Copy test URL to the pasteboard" action:@selector(copyURL:)];
  UIButton *copyEntered = [self button:@"Copy entered URL" action:@selector(copyEnteredURL:)];
  UIButton *openEntered = [self button:@"Open entered URL in Safari" action:@selector(openEnteredURL:)];
  UIStackView *stack = [[UIStackView alloc] initWithArrangedSubviews:
      @[title, field, self.status, self.pressStatus, insert, copy, copyEntered, openEntered, local, public]];
  stack.axis = UILayoutConstraintAxisVertical;
  stack.spacing = 18;
  stack.translatesAutoresizingMaskIntoConstraints = NO;
  [controller.view addSubview:stack];
  UILayoutGuide *safe = controller.view.safeAreaLayoutGuide;
  [NSLayoutConstraint activateConstraints:@[
    [stack.topAnchor constraintEqualToAnchor:safe.topAnchor constant:35],
    [stack.leadingAnchor constraintEqualToAnchor:safe.leadingAnchor constant:24],
    [stack.trailingAnchor constraintEqualToAnchor:safe.trailingAnchor constant:-24],
  ]];
  self.window.rootViewController = controller;
  [self.window makeKeyAndVisible];
}

- (void)pressesObserved:(NSNotification *)notice {
  (void)notice;
  self.pressStatus.text = [NSString stringWithFormat:@"UIKit press events: %lu", (unsigned long)smokePresses];
}

- (void)insertText:(UIButton *)sender {
  (void)sender;
  [self.field becomeFirstResponder];
  [self.field insertText:@"probe"];
  [self textChanged:self.field];
}

- (void)copyURL:(UIButton *)sender {
  (void)sender;
  UIPasteboard.generalPasteboard.string = @"https://example.org/";
  self.status.text = @"Test URL copied";
}

- (NSURL *)enteredWebURL {
  NSString *value = [self.field.text stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
  NSURLComponents *parts = [NSURLComponents componentsWithString:value ?: @""];
  NSString *scheme = parts.scheme.lowercaseString;
  NSURL *url = parts.URL;
  if ((![scheme isEqualToString:@"http"] && ![scheme isEqualToString:@"https"]) ||
      !parts.host.length || parts.user || parts.password || !url) {
    self.status.text = @"Enter a full HTTP or HTTPS URL without credentials";
    return nil;
  }
  return url;
}

- (void)copyEnteredURL:(UIButton *)sender {
  (void)sender;
  NSURL *url = [self enteredWebURL];
  if (!url) return;
  UIPasteboard.generalPasteboard.string = url.absoluteString;
  [self.field resignFirstResponder];
  self.status.text = @"Entered URL copied";
}

- (void)openEnteredURL:(UIButton *)sender {
  (void)sender;
  NSURL *url = [self enteredWebURL];
  if (!url) return;
  [self.field resignFirstResponder];
  [self openURLString:url.absoluteString];
}

- (void)textChanged:(UITextField *)field {
  self.status.text = [NSString stringWithFormat:@"Characters entered: %lu", (unsigned long)field.text.length];
}

- (void)openURLString:(NSString *)url {
  self.status.text = @"Requesting Safari...";
  [UIApplication.sharedApplication openURL:[NSURL URLWithString:url] options:@{}
                         completionHandler:^(BOOL accepted) {
    self.status.text = accepted ? @"URL handoff accepted" : @"URL handoff rejected";
  }];
}

- (void)openLocal:(UIButton *)sender {
  (void)sender;
  [self openURLString:@"http://127.0.0.1:17865/"];
}

- (void)openPublic:(UIButton *)sender {
  (void)sender;
  [self openURLString:@"https://example.org/"];
}
@end

@interface SmokeDelegate : UIResponder <UIApplicationDelegate>
@end

@implementation SmokeDelegate
- (UISceneConfiguration *)application:(UIApplication *)app
    configurationForConnectingSceneSession:(UISceneSession *)session
                                    options:(UISceneConnectionOptions *)options {
  (void)app;
  (void)options;
  UISceneConfiguration *config = [[UISceneConfiguration alloc] initWithName:@"Default"
                                                               sessionRole:session.role];
  config.delegateClass = SmokeScene.class;
  return config;
}
@end

int main(int argc, char **argv) {
  @autoreleasepool {
    return UIApplicationMain(argc, argv, NSStringFromClass(SmokeApplication.class),
                             NSStringFromClass(SmokeDelegate.class));
  }
}
