// SPDX-License-Identifier: AGPL-3.0-or-later
#include "app_audio_page.hpp"

#if JUCE_MAC
#import <AVFoundation/AVCaptureDevice.h>
#import <AVFoundation/AVMediaFormat.h>
#import <AppKit/AppKit.h>

namespace adi::ui {
AudioInputPermission audioInputPermission() {
    if (@available(macOS 10.14, *)) {
        switch ([AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio]) {
        case AVAuthorizationStatusAuthorized:
            return AudioInputPermission::granted;
        case AVAuthorizationStatusNotDetermined:
            return AudioInputPermission::notDetermined;
        default:
            return AudioInputPermission::denied;
        }
    }
    return AudioInputPermission::granted;
}

void requestAudioInputPermission(std::function<void(bool)> complete) {
    if (@available(macOS 10.14, *)) {
        [AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio
                               completionHandler:^(BOOL granted) {
            juce::MessageManager::callAsync([complete, allowed = granted != NO] { complete(allowed); });
        }];
        return;
    }
    complete(true);
}

bool openMicrophoneSettings() {
    // Privacy & Security > Microphone, in System Settings (macOS 13+) and System Preferences alike.
    NSURL *pane = [NSURL URLWithString:@"x-apple.systempreferences:com.apple.preference.security?Privacy_Microphone"];
    return pane != nil && [[NSWorkspace sharedWorkspace] openURL:pane];
}
} // namespace adi::ui
#endif
