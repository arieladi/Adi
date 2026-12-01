// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <filesystem>
#include <system_error>

namespace adi::ui {

// What Save As (and the first save of an unnamed song) does with the file the chooser resolved
// to, before anything is written. The window maps the chooser's file to the song's own folder
// first (`songProjectFile`); this decides what happens there. Pure apart from reading the file
// system, so the decision is tested without a window.
enum class SaveAsTarget {
    needsName,       // no file: "Choose a name for the project."
    newFile,         // nothing there yet: save into it
    keepInPlace,     // the first save chose the unnamed song's own file: it keeps that file and its name
    alreadyOpenHere, // a named song chose its own file: refused, Save As needs another place
    replaceExisting, // another song is there: ask before replacing it
};

// `destination` is the resolved file (empty when the chooser gave no usable name), `open` the
// file the document is open in, `firstSave` whether the document has never been saved by name.
// The unnamed song lives at <Projects>/Untitled/Untitled.adi; the first save's chooser suggests
// <Projects>/Untitled.adi, which resolves to that same file. Live keeps the name the user
// confirms, so ADI does too: the song stays where it is and stops being unnamed (N6).
inline SaveAsTarget saveAsTarget(const std::filesystem::path &destination, const std::filesystem::path &open,
                                 bool firstSave) noexcept {
    if (destination.empty())
        return SaveAsTarget::needsName;
    std::error_code error;
    const bool exists = std::filesystem::exists(destination, error);
    if (error || !exists || std::filesystem::is_directory(destination, error))
        return SaveAsTarget::newFile; // the save itself reports what it cannot write
    error.clear();
    if (!open.empty() && std::filesystem::equivalent(destination, open, error) && !error)
        return firstSave ? SaveAsTarget::keepInPlace : SaveAsTarget::alreadyOpenHere;
    return SaveAsTarget::replaceExisting;
}

} // namespace adi::ui
