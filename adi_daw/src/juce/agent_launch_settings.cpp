// SPDX-License-Identifier: AGPL-3.0-or-later

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#endif

#include "juce/agent_launch_settings.hpp"

#include "adi/control/consent_scope.hpp"
#include "adi/media/media_ops.hpp"
#include "adi/settings/store.hpp"

#include <algorithm>
#include <charconv>
#include <stdexcept>
#include <utility>

namespace adi::control {
namespace {

bool digit(char c) { return c >= '0' && c <= '9'; }

bool hex(char c) {
    return digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

bool controlByte(unsigned char c) { return c < 0x20 || c == 0x7f; }

bool settingText(std::string_view text) {
    return text.size() <= 256 && text.find_first_not_of(' ') != std::string_view::npos &&
           std::none_of(text.begin(), text.end(), controlByte);
}

std::filesystem::path absoluteFile(const std::string& value) {
    if (std::any_of(value.begin(), value.end(), controlByte)) return {};
    try {
        auto path = media::pathFromUtf8(value);
        const auto name = path.filename();
        if (path.is_absolute() && !name.empty() && name != "." && name != "..") return path;
    } catch (const std::filesystem::filesystem_error&) {
        // Invalid encoding for a native path.
    } catch (const std::range_error&) {
        // Invalid UTF-8.
    }
    return {};
}

bool validPort(std::string_view port) {
    if (port.empty()) return false;
    unsigned value = 0;
    const auto finish = port.data() + port.size();
    const auto parsed = std::from_chars(port.data(), finish, value);
    return parsed.ec == std::errc{} && parsed.ptr == finish && value > 0 && value <= 65535;
}

bool validHost(std::string_view host) {
    if (host.empty() || host.size() > 253) return false;
    // Match the URL client's interpretation of numeric hostnames while requiring
    // canonical dotted IPv4. Reject short, leading-zero and hexadecimal aliases.
    const auto lastDot = host.rfind('.');
    const auto terminal = host.substr(lastDot == std::string_view::npos ? 0 : lastDot + 1);
    if (terminal.empty()) return false;
    if (std::all_of(terminal.begin(), terminal.end(), digit) ||
        ((terminal.starts_with("0x") || terminal.starts_with("0X")) &&
         std::all_of(terminal.begin() + 2, terminal.end(), hex))) {
        for (int index = 0; index < 4; ++index) {
            const auto dot = host.find('.');
            if ((dot == std::string_view::npos) != (index == 3)) return false;
            const auto octet = host.substr(0, dot);
            if (octet.empty() || (octet.size() > 1 && octet.front() == '0')) return false;
            unsigned value = 0;
            const auto end = octet.data() + octet.size();
            const auto parsed = std::from_chars(octet.data(), end, value);
            if (parsed.ec != std::errc{} || parsed.ptr != end || value > 255) return false;
            if (dot != std::string_view::npos) host.remove_prefix(dot + 1);
        }
        return true;
    }
    for (;;) {
        const auto dot = host.find('.');
        const auto label = host.substr(0, dot);
        if (label.empty() || label.size() > 63 || label.front() == '-' || label.back() == '-' ||
            !std::all_of(label.begin(), label.end(), [](char c) {
                return digit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-';
            }))
            return false;
        if (dot == std::string_view::npos) return true;
        host.remove_prefix(dot + 1);
    }
}

bool validEndpoint(std::string_view endpoint) {
    if (endpoint.size() > 2048 || endpoint.find_first_of("\\?#") != std::string_view::npos ||
        std::any_of(endpoint.begin(), endpoint.end(), [](unsigned char c) { return c == ' ' || controlByte(c); }))
        return false;
    const auto schemeEnd = endpoint.find("://");
    if (schemeEnd == std::string_view::npos) return false;
    auto scheme = std::string(endpoint.substr(0, schemeEnd));
    for (char& c : scheme)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    if (scheme != "http" && scheme != "https") return false;

    endpoint.remove_prefix(schemeEnd + 3);
    const auto authority = endpoint.substr(0, endpoint.find('/'));
    if (authority.empty() || authority.find_first_of("@%") != std::string_view::npos) return false;
    if (authority.starts_with('[')) {
        const auto end = authority.find(']');
        if (end == std::string_view::npos) return false;
        const auto suffix = authority.substr(end + 1);
        if (!suffix.empty() && (!suffix.starts_with(':') || !validPort(suffix.substr(1)))) return false;
        in6_addr address{};
        const std::string literal(authority.substr(1, end - 1));
#if defined(_WIN32)
        return InetPtonA(AF_INET6, literal.c_str(), &address) == 1;
#else
        return inet_pton(AF_INET6, literal.c_str(), &address) == 1;
#endif
    }
    const auto colon = authority.find(':');
    return validHost(authority.substr(0, colon)) &&
           (colon == std::string_view::npos || validPort(authority.substr(colon + 1)));
}

}  // namespace

std::optional<AgentLaunch> resolveAgentLaunch(const settings::AppSettings& values, std::string& reason) {
    using namespace settings;
    const auto refuse = [&](const char* message) -> std::optional<AgentLaunch> {
        reason = message;
        return std::nullopt;
    };
    if (values.app() != appdata::App::Daw || values.get(kNativeAgentEnabledKey) != true)
        return refuse("The native agent is off in AI Settings.");

    const auto node = values.get(kAgentNodeExecutableKey).get<std::string>();
    const auto helper = values.get(kAgentHelperEntryKey).get<std::string>();
    auto executable = absoluteFile(node);
    if (executable.empty()) return refuse("Enter the absolute path to the Node executable in AI Settings.");
    if (absoluteFile(helper).empty()) return refuse("Enter the absolute path to the agent helper in AI Settings.");

    AgentProvider provider;
    provider.model = values.get(kAgentModelKey).get<std::string>();
    if (!settingText(provider.model)) return refuse("Select a model in AI Settings.");
    provider.endpoint = values.get(kAgentEndpointKey).get<std::string>();
    if (!validEndpoint(provider.endpoint)) return refuse("Enter an HTTP or HTTPS model endpoint in AI Settings.");

    const auto configuredLocation = values.stored().find(kAgentProviderLocationKey);
    const auto location = configuredLocation == values.stored().end() ? values.get(kAgentProviderLocationKey)
                                                                      : *configuredLocation;
    if (location != "local" && location != "remote") return refuse("Select Local or Remote in AI Settings.");
    const bool local = location == "local";
    const bool loopback = isLoopbackDestination(provider.endpoint);
    if (local && !loopback) return refuse("The local model endpoint must use a loopback address.");
    if (!local && loopback) return refuse("Select Local for a loopback model endpoint.");
    provider.kind = local ? AgentProviderKind::Local : AgentProviderKind::Lan;
    provider.credentialAccount = values.get(kAgentCredentialAccountKey).get<std::string>();
    if (!provider.credentialAccount.empty() && !settingText(provider.credentialAccount))
        return refuse("Enter a valid OS keychain account in AI Settings.");

    reason.clear();
    return AgentLaunch{{std::move(executable), {helper}}, std::move(provider)};
}

}  // namespace adi::control
