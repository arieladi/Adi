// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ui_script.hpp"
#include "adi/media/media_ops.hpp"
#include <nlohmann/json.hpp>
#include <cstdio>
#include <stdexcept>

namespace adi::ui {
namespace {
using Json = nlohmann::json;
auto pathOf(const juce::File &file) { return media::pathFromUtf8(file.getFullPathName().toStdString()); }

juce::File outputFile(const juce::File &directory, const std::string &name) {
    const auto path = media::pathFromUtf8(name);
    if (path.empty() || path.has_root_path() || path.has_parent_path() || path == "." || path == "..")
        throw std::runtime_error("Artifact names must be simple filenames");
    auto file = directory.getChildFile(juce::String(name));
    if (file.isSymbolicLink())
        throw std::runtime_error("Artifact cannot be a symbolic link");
    return file;
}

Json check(const Json &expected, const Json &reply) {
    const auto &observed = reply.at(Json::json_pointer(expected.value("at", std::string{})));
    bool pass = false;
    if (expected.contains("equals")) {
        pass = observed == expected.at("equals");
    } else if (expected.contains("atLeast")) {
        pass = observed.is_number() && observed.get<double>() >= expected.at("atLeast").get<double>();
    } else if (expected.contains("lessThan")) {
        pass = observed.is_number() && observed.get<double>() < expected.at("lessThan").get<double>();
    } else if (expected.contains("contains")) {
        const auto &item = expected.at("contains");
        if (observed.is_string() && item.is_string())
            pass = observed.get_ref<const std::string &>().find(item.get_ref<const std::string &>()) != std::string::npos;
        else if (observed.is_array())
            pass = std::find(observed.begin(), observed.end(), item) != observed.end();
    } else {
        throw std::runtime_error("Expected equals, atLeast, lessThan or contains");
    }
    if (pass)
        return nullptr;
    return {{"check", expected}, {"observed", observed}};
}
} // namespace

UiScript::UiScript(UiControl &control, juce::File script, juce::File output, AppRequest app, Finish finish)
    : control_(control), output_(std::move(output)), app_(std::move(app)), finish_(std::move(finish)),
      script_(pathOf(script)), transcript_(pathOf(outputFile(output_, "transcript.jsonl"))) {
    if (!script_ || !transcript_)
        throw std::runtime_error("Cannot open the UI script or its transcript");
}

UiScript::~UiScript() = default;

void UiScript::record(Json event) {
    event["line"] = lineNumber_;
    transcript_ << event.dump() << '\n';
    transcript_.flush();
    if (!transcript_)
        throw std::runtime_error("Cannot write the UI script transcript");
}

Json UiScript::expand(const Json &value) const {
    if (value.is_object() && value.size() == 1 && value.contains("$file"))
        return outputFile(output_, value.at("$file").get<std::string>()).getFullPathName().toStdString();
    if (value.is_object() && value.size() == 1 && value.contains("$ref")) {
        const auto ref = value.at("$ref").get<std::string>();
        const auto hash = ref.find('#');
        const auto &reply = replies_.at(ref.substr(0, hash));
        return hash == std::string::npos ? reply : reply.at(Json::json_pointer(ref.substr(hash + 1)));
    }
    Json expanded = value;
    if (expanded.is_object() || expanded.is_array())
        for (auto &item : expanded)
            item = expand(item);
    return expanded;
}

void UiScript::advance() {
    const auto weak = weak_from_this();
    if (!juce::MessageManager::callAsync([weak] {
            if (auto script = weak.lock())
                script->next();
        }))
        finish_(1);
}

void UiScript::next() {
    try {
        std::string text;
        while (std::getline(script_, text)) {
            ++lineNumber_;
            if (lineNumber_ > 10000 || text.size() > 262144)
                throw std::runtime_error("UI script length cap exceeded");
            if (text.find_first_not_of(" \r\t") == std::string::npos)
                continue;
            const auto line = Json::parse(text);
            if (!line.is_object())
                throw std::runtime_error("Expected a JSON object on each script line");
            if (line.contains("note")) {
                record({{"note", line.at("note")}});
                continue;
            }
            const auto attempts = line.value("attempts", 1);
            if (attempts < 1 || attempts > 120 || (attempts > 1 && !line.contains("expect")))
                throw std::runtime_error("Only expectations can be retried, at most 120 times");
            perform(expand(line), attempts);
            return;
        }
        if (!script_.eof() || lineNumber_ == 0)
            throw std::runtime_error("Script is empty or unreadable");
        const int status = failed_ ? 1 : 0;
        record({{"exit", status}});
        finish_(status);
    } catch (const std::exception &error) {
        std::fprintf(stderr, "UI script line %u: %s\n", lineNumber_, error.what());
        if (transcript_)
            transcript_ << Json{{"line", lineNumber_}, {"error", error.what()}}.dump() << '\n';
        finish_(1);
    }
}

void UiScript::perform(Json line, int attempts) {
    std::string method;
    Json params = Json::object();
    if (line.contains("request")) {
        method = line.at("request").get<std::string>();
        params = line.value("params", Json::object());
    } else if (line.contains("shot")) {
        method = "ui.screenshot";
        params = line.value("params", Json::object());
    } else if (line.contains("frames")) {
        method = "ui.frames";
        params["count"] = line.at("frames");
    } else if (line.contains("expect")) {
        completed(line, replies_.at(line.value("from", std::string{})), {}, attempts);
        return;
    } else {
        throw std::runtime_error("Expected request, shot, frames, expect or note");
    }
    auto appMethod = method.starts_with("app.") ? method : std::string{};
    const auto weak = weak_from_this();
    if (!control_.request(appMethod.empty() ? method : "ui.frames", appMethod.empty() ? params : Json::object(),
        [weak, line, appMethod, params, attempts](Json reply, const juce::Image &image) {
            if (auto script = weak.lock()) {
                try {
                    if (!appMethod.empty() && !reply.contains("error"))
                        reply = script->app_(appMethod, params);
                    script->completed(line, std::move(reply), image, attempts);
                } catch (const std::exception &error) {
                    std::fprintf(stderr, "UI script line %u: %s\n", script->lineNumber_, error.what());
                    if (script->transcript_)
                        script->transcript_ << Json{{"line", script->lineNumber_}, {"error", error.what()}}.dump() << '\n';
                    script->finish_(1);
                }
            }
        }))
        throw std::runtime_error("The UI request was not queued");
}

void UiScript::completed(const Json &line, Json reply, const juce::Image &image, int attempts) {
    Json failures = Json::array();
    if (reply.contains("error")) {
        failures.push_back(reply);
    } else if (line.contains("expect")) {
        for (const auto &expected : line.at("expect")) {
            try {
                auto failure = check(expected, reply);
                if (!failure.is_null())
                    failures.push_back(std::move(failure));
            } catch (const Json::out_of_range &) {
                failures.push_back({{"check", expected}, {"error", "Value is absent"}});
            }
        }
        if (!failures.empty() && attempts > 1 && line.contains("request")) {
            const auto weak = weak_from_this();
            juce::Timer::callAfterDelay(10, [weak, line, attempts] {
                if (auto script = weak.lock())
                    script->perform(line, attempts - 1);
            });
            return;
        }
    }
    if (line.contains("shot") && failures.empty()) {
        const auto file = outputFile(output_, line.at("shot").get<std::string>());
        if (file.exists())
            throw std::runtime_error("Screenshot already exists");
        auto stream = file.createOutputStream();
        if (!stream || !juce::PNGImageFormat{}.writeImageToStream(image, *stream) || stream->getStatus().failed())
            throw std::runtime_error("Cannot write screenshot");
        reply["shot"] = file.getFileName().toStdString();
    }
    if (line.contains("save"))
        replies_[line.at("save").get<std::string>()] = reply;
    replies_[{}] = reply;
    const auto label = line.value("label", line.value("request", std::string("UI script")));
    record({{"label", label}, {"pass", failures.empty()}, {"reply", std::move(reply)}, {"failures", failures}});
    if (!failures.empty()) {
        std::fprintf(stderr, "FAIL %s: %s\n", label.c_str(), failures.dump().c_str());
        failed_ = true;
    }
    advance();
}
} // namespace adi::ui
