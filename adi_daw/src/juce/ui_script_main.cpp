// SPDX-License-Identifier: AGPL-3.0-or-later
#include <juce_core/juce_core.h>
#include <cstdio>
#include <cstdlib>
#include <algorithm>

namespace {
int finishedStatus(const juce::File &output, int childStatus) {
    if (childStatus != 0)
        return childStatus;
    // JUCE's POSIX child status can be zero when a signal killed the process.
    // Success requires the terminal transcript record written by the runner.
    juce::FileInputStream transcript(output.getChildFile("transcript.jsonl"));
    if (transcript.openedOk()) {
        const auto length = transcript.getTotalLength();
        if (transcript.setPosition(std::max<juce::int64>(0, length - 512))) {
            auto lines = juce::StringArray::fromLines(transcript.readEntireStreamAsString());
            lines.removeEmptyStrings();
            if (!lines.isEmpty()) {
                const auto terminal = juce::JSON::parse(lines[lines.size() - 1]);
                if (auto *record = terminal.getDynamicObject()) {
                    const auto &exitValue = record->getProperty("exit");
                    if (exitValue.isInt() && static_cast<int>(exitValue) == 0)
                        return 0;
                }
            }
        }
    }
    std::fprintf(stderr, "ADI exited before the UI script completed.\n");
    return 1;
}

int run(const juce::StringArray &args) {
    juce::File project, script, output;
    bool create = false;
    const auto cwd = juce::File::getCurrentWorkingDirectory();
    for (int index = 0; index < args.size(); ++index) {
        const auto arg = args[index];
        if (arg == "--new" && !create) {
            create = true;
        } else if (arg == "--project" && project == juce::File{} && index + 1 < args.size()) {
            project = cwd.getChildFile(args[++index]);
        } else if (arg == "--out" && output == juce::File{} && index + 1 < args.size()) {
            output = cwd.getChildFile(args[++index]);
        } else if (!arg.startsWithChar('-') && script == juce::File{}) {
            script = cwd.getChildFile(arg);
        } else {
            script = juce::File{};
            break;
        }
    }
    if (!script.existsAsFile() || create == (project != juce::File{}) || (!create && !project.existsAsFile())) {
        std::fprintf(stderr, "Usage: adi_ui_script (--new | --project FILE) SCRIPT.jsonl [--out DIR]\n");
        return 2;
    }
    if (output == juce::File{})
        output = cwd.getNonexistentChildFile(script.getFileNameWithoutExtension() + "-output", "", false);
    if (output.isSymbolicLink() || output.createDirectory().failed() ||
        output.getNumberOfChildFiles(juce::File::findFilesAndDirectories) != 0) {
        std::fprintf(stderr, "The UI script needs an empty output directory.\n");
        return 2;
    }
    const auto home = output.getChildFile("home");
    if (home.createDirectory().failed())
        return 2;
#if JUCE_WINDOWS
    if (_wputenv_s(L"ADI_HOME", home.getFullPathName().toWideCharPointer()) != 0)
        return 2;
#else
    if (setenv("ADI_HOME", home.getFullPathName().toRawUTF8(), 1) != 0)
        return 2;
#if JUCE_LINUX || JUCE_BSD
    if (unsetenv("DISPLAY") != 0)
        return 2;
#endif
#endif
    std::printf("UI script output in %s\n", output.getFullPathName().toRawUTF8());
    std::fflush(stdout);
    juce::StringArray command{ADI_UI_SCRIPT_APP, "--control-test", "--no-audio", "--ui-script",
                             script.getFullPathName(), "--script-output", output.getFullPathName()};
    if (!create)
        command.add(project.getFullPathName());
    juce::ChildProcess child;
    if (!child.start(command, 0)) {
        std::fprintf(stderr, "Cannot start the ADI script instance.\n");
        return 2;
    }
    if (!child.waitForProcessToFinish(180000)) {
        child.kill();
        std::fprintf(stderr, "ADI script instance timed out.\n");
        return 1;
    }
    return finishedStatus(output, static_cast<int>(child.getExitCode()));
}
} // namespace

#if JUCE_WINDOWS
int wmain(int argc, wchar_t **argv) {
#else
int main(int argc, char **argv) {
#endif
    juce::StringArray args;
    for (int index = 1; index < argc; ++index)
        args.add(juce::String(argv[index]));
    return run(args);
}
