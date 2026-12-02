// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

// Qt reads the pasteboard only with ohos.permission.READ_PASTEBOARD, a user_grant permission
// that Qt checks but never requests. Without it, text copied in another application pastes
// as nothing. Depending on its clipboard policy the system grants it directly or asks the
// user once; later requests return the stored decision.

import abilityAccessCtrl, { Permissions } from '@ohos.abilityAccessCtrl';
import { BusinessError } from '@ohos.base';
import common from '@ohos.app.ability.common';
import hilog from '@ohos.hilog';
import promptAction from '@ohos.promptAction';
import window from '@ohos.window';
import { LOG_DOMAIN, LOG_TAG } from '../common/QtAppConstants';

const READ_PASTEBOARD: Permissions = 'ohos.permission.READ_PASTEBOARD';

export default class PasteboardPermission {
  private static requested: boolean = false;

  // The dialog and the notice need the window, so wait until it is active.
  static requestWhenActive(context: common.UIAbilityContext,
                           windowStage: window.WindowStage): void {
    const onEvent = (event: window.WindowStageEventType) => {
      if (event === window.WindowStageEventType.ACTIVE) {
        windowStage.off('windowStageEvent', onEvent);
        PasteboardPermission.requestOnce(context, windowStage);
      }
    };
    windowStage.on('windowStageEvent', onEvent);
  }

  private static requestOnce(context: common.UIAbilityContext,
                             windowStage: window.WindowStage): void {
    if (PasteboardPermission.requested) {
      return;
    }
    PasteboardPermission.requested = true;
    abilityAccessCtrl.createAtManager().requestPermissionsFromUser(context, [READ_PASTEBOARD])
      .then((result) => {
        const granted = result.authResults[0] === abilityAccessCtrl.GrantStatus.PERMISSION_GRANTED;
        const dialogShown = result.dialogShownResults !== undefined && result.dialogShownResults[0];
        hilog.info(LOG_DOMAIN, LOG_TAG,
                   'READ_PASTEBOARD granted: %{public}s, dialog shown: %{public}s',
                   String(granted), String(dialogShown));
        if (!granted && dialogShown) {
          PasteboardPermission.showNotice(windowStage);
        }
      })
      .catch((error: BusinessError) => {
        hilog.error(LOG_DOMAIN, LOG_TAG, 'Cannot request READ_PASTEBOARD: %{public}d %{public}s',
                    error.code, error.message);
      });
  }

  private static showNotice(windowStage: window.WindowStage): void {
    const options: promptAction.ShowToastOptions = {
      message: 'Pasting text copied in other applications is off. To turn it on, allow '
        + 'Qt Creator to read the clipboard in Settings > Privacy & security.',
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
