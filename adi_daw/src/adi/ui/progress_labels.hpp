// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "adi/ui/project_document.hpp"
#include <cstddef>
#include <string>

namespace adi::ui {

// SC-472: project open and save progress stage labels. Kept pure printable ASCII
// (three dots rather than raw UTF-8 ellipsis bytes into juce::String(const char*))
// so every platform and font renders them cleanly without mojibake.
inline std::string openReadingProjectLabel() { return "Reading the project..."; }

inline std::string openLoadingDevicesLabel(std::size_t complete, std::size_t total) {
    return "Loading devices " + std::to_string(complete) + " of " + std::to_string(total) + "...";
}

inline std::string openBuildingGraphLabel() { return "Building the playback graph..."; }

inline std::string saveCancellingLabel() { return "Cancelling..."; }

inline std::string saveStageLabel(ProjectDocument::SaveProgress::Phase phase) {
    switch (phase) {
    case ProjectDocument::SaveProgress::Phase::waitingForRecording:
        return "Finishing the recording...";
    case ProjectDocument::SaveProgress::Phase::copying:
        return "Copying the project...";
    case ProjectDocument::SaveProgress::Phase::relocating:
        return "Updating media paths...";
    case ProjectDocument::SaveProgress::Phase::finishing:
        return "Finishing the save...";
    case ProjectDocument::SaveProgress::Phase::succeeded:
    case ProjectDocument::SaveProgress::Phase::cancelled:
    case ProjectDocument::SaveProgress::Phase::failed:
        break;
    }
    return {};
}

} // namespace adi::ui
