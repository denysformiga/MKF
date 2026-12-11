/*
 * MKF -- mouse, keyboard and files sharing utility, based on Deskflow
 * SPDX-FileCopyrightText: (C) 2026 MKF
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "SendToPhone.h"

#import <AppKit/AppKit.h>

//! Receives the Finder service declared under NSServices in Info.plist.
@interface MKFSendToPhoneProvider : NSObject
- (void)sendToPhone:(NSPasteboard *)pasteboard userData:(NSString *)userData error:(NSString **)error;
@end

@implementation MKFSendToPhoneProvider

- (void)sendToPhone:(NSPasteboard *)pasteboard userData:(NSString *)userData error:(NSString **)error
{
  NSArray<NSURL *> *urls = [pasteboard readObjectsForClasses:@[ [NSURL class] ]
                                                     options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}];
  QStringList files;
  for (NSURL *url in urls)
    files.append(QString::fromNSString(url.path));
  if (!requestSendToPhone(files) && error != nullptr)
    *error = @"Não foi possível enviar para o celular.";
}

@end

void registerSendToPhoneService()
{
  static MKFSendToPhoneProvider *provider = [[MKFSendToPhoneProvider alloc] init];
  [NSApp setServicesProvider:provider];
  NSUpdateDynamicServices();
}
