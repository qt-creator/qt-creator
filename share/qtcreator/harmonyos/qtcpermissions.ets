// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

// Qt reads the pasteboard only with ohos.permission.READ_PASTEBOARD, a user_grant permission
// that Qt checks but never requests. Without it, text copied in another application pastes
// as nothing. Depending on its clipboard policy the system grants it directly or asks the
// user once; later requests return the stored decision.
//
// In the dynamic sandbox of development tools, the Documents and Download folders open only
// with the user_grant permissions READ_WRITE_DOCUMENTS_DIRECTORY and
// READ_WRITE_DOWNLOAD_DIRECTORY, which nothing else requests. All three go into one request,
// so the system shows its dialogs one after the other.

import abilityAccessCtrl, { Permissions } from '@ohos.abilityAccessCtrl';
import { BusinessError } from '@ohos.base';
import common from '@ohos.app.ability.common';
import hilog from '@ohos.hilog';
import promptAction from '@ohos.promptAction';
import window from '@ohos.window';
import { LOG_DOMAIN, LOG_TAG } from '../common/QtAppConstants';

interface PermissionRequest {
  permission: Permissions;
  notice: string;
  noticeOnlyAfterDialog: boolean;
}

const REQUESTS: Array<PermissionRequest> = [
  {
    permission: 'ohos.permission.READ_PASTEBOARD',
    notice: 'Pasting text copied in other applications is off. To turn it on, allow Qt Creator '
            + 'to read the clipboard in Settings > Privacy & security.',
    noticeOnlyAfterDialog: true
  },
  {
    permission: 'ohos.permission.READ_WRITE_DOCUMENTS_DIRECTORY',
    notice: 'Qt Creator cannot open the Documents folder. Allow access in Settings > Privacy & '
            + 'security.',
    noticeOnlyAfterDialog: false
  },
  {
    permission: 'ohos.permission.READ_WRITE_DOWNLOAD_DIRECTORY',
    notice: 'Qt Creator cannot open the Download folder. Allow access in Settings > Privacy & '
            + 'security.',
    noticeOnlyAfterDialog: false
  }
];

export default class UserGrantedPermissions {
  private static requested: boolean = false;

  // The dialog and the notice need the window, so wait until it is active.
  static requestWhenActive(context: common.UIAbilityContext,
                           windowStage: window.WindowStage): void {
    const onEvent = (event: window.WindowStageEventType) => {
      if (event === window.WindowStageEventType.ACTIVE) {
        windowStage.off('windowStageEvent', onEvent);
        UserGrantedPermissions.requestOnce(context, windowStage);
      }
    };
    windowStage.on('windowStageEvent', onEvent);
  }

  private static requestOnce(context: common.UIAbilityContext,
                             windowStage: window.WindowStage): void {
    if (UserGrantedPermissions.requested) {
      return;
    }
    UserGrantedPermissions.requested = true;
    const permissions: Array<Permissions> = REQUESTS.map((request) => request.permission);
    abilityAccessCtrl.createAtManager().requestPermissionsFromUser(context, permissions)
      .then((result) => {
        const notices: Array<string> = [];
        REQUESTS.forEach((request, index) => {
          const granted = result.authResults[index]
                          === abilityAccessCtrl.GrantStatus.PERMISSION_GRANTED;
          const dialogShown = result.dialogShownResults !== undefined
                              && result.dialogShownResults[index];
          hilog.info(LOG_DOMAIN, LOG_TAG,
                     '%{public}s granted: %{public}s, dialog shown: %{public}s',
                     request.permission, String(granted), String(dialogShown));
          const wanted = dialogShown || !request.noticeOnlyAfterDialog;
          if (!granted && wanted) {
            notices.push(request.notice);
          }
        });
        if (notices.length > 0) {
          UserGrantedPermissions.showNotice(windowStage, notices.join(' '));
        }
      })
      .catch((error: BusinessError) => {
        hilog.error(LOG_DOMAIN, LOG_TAG, 'Cannot request permissions: %{public}d %{public}s',
                    error.code, error.message);
      });
  }

  private static showNotice(windowStage: window.WindowStage, message: string): void {
    const options: promptAction.ShowToastOptions = {
      message: message,
      duration: 10000
    };
    try {
      windowStage.getMainWindowSync().getUIContext().getPromptAction().showToast(options);
    } catch (error) {
      const failure = error as BusinessError;
      hilog.warn(LOG_DOMAIN, LOG_TAG,
                 'No UI context for the notice (%{public}d), using the global one', failure.code);
      promptAction.showToast(options);
    }
  }
}
