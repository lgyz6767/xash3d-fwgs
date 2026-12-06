/*
Alert.m - Interface for displaying alert messages
Copyright (C) 2026 Xash3D FWGS contributors

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.
*/

#import "Alert.h"
#import "AppDelegate.h"

NS_ASSUME_NONNULL_BEGIN

NSMutableArray<NSString *> *alertQueue;
BOOL showingAlert = NO;

@implementation Alert

+(void)displayErrorAlertWithMessage:(NSString *)message {
	if (!alertQueue)
		alertQueue = [[NSMutableArray alloc] initWithCapacity:2];

	// NOTE: UIAlertController is not usable on jailbroken devices where a tweak
	// swizzles UIView background colours — presenting one segfaults inside
	// -[UIView _setBackgroundColor:]. Use a plain banner instead.
	UIWindow *host = UIApplication.sharedApplication.keyWindow;

	if (!host)
		return;

	UILabel *banner = [[UILabel alloc] init];
	banner.text = [NSString stringWithFormat:@"  %@  ", message];
	banner.numberOfLines = 0;
	banner.textAlignment = NSTextAlignmentCenter;
	banner.font = [UIFont systemFontOfSize:14 weight:UIFontWeightMedium];
	banner.textColor = UIColor.whiteColor;
	banner.lineBreakMode = NSLineBreakByWordWrapping;
	banner.translatesAutoresizingMaskIntoConstraints = NO;
	banner.userInteractionEnabled = YES;
	banner.tag = 98761;

	UILabel *old = (UILabel *)[host viewWithTag:98761];
	[old removeFromSuperview];

	[host addSubview:banner];

	[NSLayoutConstraint activateConstraints:@[
		[banner.centerXAnchor constraintEqualToAnchor:host.centerXAnchor],
		[banner.topAnchor constraintEqualToAnchor:host.safeAreaLayoutGuide.topAnchor constant:12.0],
		[banner.widthAnchor constraintLessThanOrEqualToAnchor:host.widthAnchor constant:-32.0],
	]];

	// rounded translucent plate drawn with a layer, never through backgroundColor
	banner.layer.cornerRadius = 10.0;
	banner.layer.masksToBounds = YES;
	banner.layer.backgroundColor = [UIColor colorWithWhite:0.0 alpha:0.78].CGColor;
	banner.layer.borderWidth = 1.0;
	banner.layer.borderColor = [UIColor colorWithWhite:1.0 alpha:0.18].CGColor;

	dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(5.0 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
		[UIView animateWithDuration:0.25 animations:^{
			banner.alpha = 0.0;
		} completion:^(BOOL finished) {
			[banner removeFromSuperview];
		}];
	});
}

+ (void)displayNextAlert {
	NSString *message;
	
	if (alertQueue.count <= 0)
		return;
	
	message = [alertQueue objectAtIndex:0];
	[alertQueue removeObjectAtIndex:0];
	[self displayErrorAlertWithMessage:message];
}

@end

NS_ASSUME_NONNULL_END
