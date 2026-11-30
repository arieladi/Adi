// SPDX-License-Identifier: AGPL-3.0-or-later
#include "app_audio_page.hpp"

#if JUCE_MAC
#import <AVFoundation/AVCaptureDevice.h>
#import <AVFoundation/AVMediaFormat.h>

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
} // namespace adi::ui
#endif
