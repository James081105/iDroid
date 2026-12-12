// A regular UIKit app for the iDroid app installer and browser smoke test.
#import <UIKit/UIKit.h>

@interface SmokeScene : UIResponder <UIWindowSceneDelegate>
@property(nonatomic, strong) UIWindow *window;
@property(nonatomic, strong) UILabel *status;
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
  field.placeholder = @"Type a short test phrase";
  field.borderStyle = UITextBorderStyleRoundedRect;
  field.autocorrectionType = UITextAutocorrectionTypeNo;
  field.accessibilityIdentifier = @"smoke-text-field";
  [field addTarget:self action:@selector(textChanged:) forControlEvents:UIControlEventEditingChanged];
  self.status = [UILabel new];
  self.status.text = @"No text entered yet";
  self.status.numberOfLines = 0;
  UIButton *local = [self button:@"Open local checkpoint" action:@selector(openLocal:)];
  UIButton *public = [self button:@"Open example.org" action:@selector(openPublic:)];
  UIStackView *stack = [[UIStackView alloc] initWithArrangedSubviews:@[title, field, self.status, local, public]];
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
    return UIApplicationMain(argc, argv, nil, NSStringFromClass(SmokeDelegate.class));
  }
}
