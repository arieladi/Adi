// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ui_clients.hpp"
#include "ui_settings.hpp"
#include <algorithm>
#include <array>
#include <iterator>

namespace adi::ui {
namespace {
using control::ConsentData;

juce::String dataName(ConsentData item) {
    switch (item) {
    case ConsentData::ProjectMetadata: return "Project metadata";
    case ConsentData::TrackNames: return "Track names";
    case ConsentData::Routing: return "Routing";
    case ConsentData::Devices: return "Devices";
    case ConsentData::Parameters: return "Parameters";
    case ConsentData::Markers: return "Markers";
    case ConsentData::Clips: return "Clips";
    case ConsentData::Automation: return "Automation";
    case ConsentData::Notes: return "Notes";
    case ConsentData::Remarks: return "Remarks";
    case ConsentData::Tunings: return "Tunings";
    case ConsentData::Diagnostics: return "Diagnostics";
    case ConsentData::Prompt: return "Prompt";
    case ConsentData::Audio: return "Audio";
    case ConsentData::PluginState: return "Plug-in state";
    case ConsentData::ProjectGraph: return "Project graph";
    case ConsentData::Telemetry: return "Telemetry";
    case ConsentData::ChangesetPreview: return "Changeset preview";
    case ConsentData::BrowserCatalogue: return "Browser catalogue";
    }
    return "Data";
}

bool sameQuestion(const control::ConsentRequest &first, const control::ConsentRequest &second) {
    return first.projectUuid == second.projectUuid &&
           first.destination.connection == second.destination.connection &&
           first.capability == second.capability &&
           first.disclosureFingerprint == second.disclosureFingerprint &&
           std::ranges::equal(first.data, second.data, [](const auto &a, const auto &b) {
               return a.kind == b.kind;
           });
}

juce::String clientName(control::LoopbackListener::SessionId id, control::LoopbackRoute route) {
    return juce::String(route == control::LoopbackRoute::Mcp ? "MCP #" : "RPC #") +
           juce::String(static_cast<juce::uint64>(id));
}
} // namespace

ClientsPage::ClientsPage(std::function<control::AppControl *()> provider) : host_(std::move(provider)) {
    setTitle("Clients");
    setComponentID("settings.clients");
    setSize(1, 350);
    connection_.setTitle("Listener");
    token_.setTitle("Session token");
    feedback_.setTitle("Client action status");
    clients_.setTitle("Connected clients");
    grant_.setTitle("Client grant");
    requestSummary_.setTitle("Pending consent");
    term_.setTitle("Consent duration");
    term_.addItemList({"This time", "One hour", "One day", "Until revoked"}, 1);
    term_.setSelectedId(1, juce::dontSendNotification);
    disclosure_.setTitle("Requested data");
    refusals_.setTitle("Recent refusals");
    for (auto *field : {&disclosure_, &refusals_}) {
        field->setMultiLine(true);
        field->setReadOnly(true);
        field->setScrollbarsShown(true);
    }
    const std::array<juce::Component *, 16> controls{
        &connection_, &token_, &show_, &copy_, &rotate_, &clients_, &grant_, &revoke_, &disconnect_,
        &requestSummary_, &disclosure_, &term_, &allow_, &deny_, &refusals_, &feedback_};
    for (auto *component : controls)
        addAndMakeVisible(*component);
    show_.onClick = [this] {
        revealed_ = !revealed_;
        refresh();
    };
    copy_.onClick = [this] {
        if (auto *host = host_())
            if (auto session = host->session()) {
                juce::SystemClipboard::copyTextToClipboard(juce::String(session->token));
                say("Pairing token copied.");
            }
    };
    rotate_.onClick = [this] {
        if (auto *host = host_()) {
            revealed_ = false;
            std::string error;
            if (host->rotateToken(error))
                say("Token rotated. Clients must reconnect.");
            else
                say(juce::String(error));
            refresh();
        }
    };
    clients_.onChange = [this] { selectClient(); };
    grant_.onChange = [this] {
        auto *host = host_();
        const auto id = selectedClient();
        const int choice = grant_.getSelectedId();
        if (host && id && choice > 0)
            say(host->setGrant(*id, static_cast<control::Tier>(choice - 1)) ? "Grant updated." : "Grant unavailable.");
        refresh();
    };
    revoke_.onClick = [this] {
        if (auto *host = host_(); host)
            if (auto id = selectedClient())
                say(host->revoke(*id) ? "Client access revoked." : "Client disconnected.");
        refresh();
    };
    disconnect_.onClick = [this] {
        if (auto *host = host_(); host)
            if (auto id = selectedClient())
                say(host->disconnect(*id) ? "Disconnecting client." : "Client disconnected.");
        refresh();
    };
    allow_.onClick = [this] { answer(true); };
    deny_.onClick = [this] { answer(false); };
    refresh();
    startTimerHz(5);
}

void ClientsPage::say(const juce::String &message) {
    feedback_.setText(message, juce::dontSendNotification);
}

std::optional<control::LoopbackListener::SessionId> ClientsPage::selectedClient() const {
    const auto row = clients_.getSelectedItemIndex();
    if (row < 0 || static_cast<std::size_t>(row) >= connected_.size())
        return std::nullopt;
    return connected_[static_cast<std::size_t>(row)].id;
}

void ClientsPage::selectClient() {
    grant_.clear(juce::dontSendNotification);
    if (auto *host = host_(); host && selectedClient()) {
        const auto allowed = static_cast<int>(host->maximumClientGrant());
        for (int tier = 0; tier <= allowed; ++tier)
            grant_.addItem(juce::String(std::string(control::toString(static_cast<control::Tier>(tier)))), tier + 1);
        const auto current = connected_[static_cast<std::size_t>(clients_.getSelectedItemIndex())].grant;
        if (current)
            grant_.setSelectedId(static_cast<int>(*current) + 1, juce::dontSendNotification);
        grant_.setTextWhenNothingSelected("Revoked");
        grant_.setEnabled(true);
        revoke_.setEnabled(current.has_value());
        disconnect_.setEnabled(true);
    } else {
        grant_.setEnabled(false);
        revoke_.setEnabled(false);
        disconnect_.setEnabled(false);
    }
}

void ClientsPage::timerCallback() {
    if (isShowing())
        refresh();
    else
        revealed_ = false;
}

void ClientsPage::refresh() {
    auto *host = host_();
    const auto session = host ? host->session() : std::nullopt;
    const auto wasOn = listenerOn_;
    listenerOn_ = session.has_value();
    if (!listenerOn_)
        revealed_ = false;
    connection_.setText(session ? "Listening on 127.0.0.1:" + juce::String(session->port)
                                : juce::String("Control listener is off"), juce::dontSendNotification);
    token_.setText(session ? (revealed_ ? juce::String(session->token) : juce::String("••••••••••••"))
                           : juce::String{}, juce::dontSendNotification);
    show_.setButtonText(revealed_ ? "Hide" : "Show");
    for (auto *action : {&show_, &copy_, &rotate_})
        action->setEnabled(listenerOn_);

    auto current = host ? host->clients() : std::vector<control::AppControlClient>{};
    if (current != connected_ || wasOn != listenerOn_) {
        const auto selected = selectedClient();
        connected_ = std::move(current);
        clients_.clear(juce::dontSendNotification);
        for (std::size_t index = 0; index < connected_.size(); ++index) {
            const auto &client = connected_[index];
            const auto label = clientName(client.id, client.route) + " — " +
                (client.grant ? juce::String(std::string(control::toString(*client.grant))) : "revoked");
            const auto item = static_cast<int>(index) + 1;
            clients_.addItem(label, item);
            if (selected == client.id)
                clients_.setSelectedId(item, juce::dontSendNotification);
        }
        if (!selectedClient() && !connected_.empty())
            clients_.setSelectedItemIndex(0, juce::dontSendNotification);
        selectClient();
    } else if (connected_.empty()) {
        selectClient();
    }
    clients_.setTextWhenNothingSelected("No connected clients");
    clients_.setEnabled(!connected_.empty());

    if (host) {
        std::erase_if(questions_, [host](const auto &request) { return !host->consentClient(request); });
        for (auto &request : host->takeConsentQuestions(true))
            if (questions_.size() < 64 && host->consentClient(request) &&
                std::ranges::none_of(questions_, [&request](const auto &existing) { return sameQuestion(request, existing); }))
                questions_.push_back(std::move(request));
    } else {
        questions_.clear();
    }
    juce::String data;
    juce::String summary = "No pending requests for project data";
    if (!questions_.empty() && host) {
        const auto &request = questions_.front();
        const auto id = host->consentClient(request);
        if (id) {
            const auto found = std::ranges::find(connected_, *id, &control::AppControlClient::id);
            summary = found == connected_.end() ? "External client requests access"
                                                : clientName(found->id, found->route) + " requests access";
            if (questions_.size() > 1)
                summary += " (" + juce::String(static_cast<int>(questions_.size())) + " pending)";
            for (const auto &item : request.data)
                data += dataName(item.kind) + " (" + juce::String(static_cast<juce::uint64>(item.bytes)) + " bytes)\n";
        }
    }
    requestSummary_.setText(summary, juce::dontSendNotification);
    if (disclosure_.getText() != data)
        disclosure_.setText(data, false);
    allow_.setEnabled(!questions_.empty());
    deny_.setEnabled(!questions_.empty());
    term_.setEnabled(!questions_.empty());

    juce::String events;
    if (host) {
        const auto recent = host->recentRefusals();
        const auto limit = std::min<std::size_t>(recent.size(), 8);
        for (std::size_t index = 0; index < limit; ++index) {
            const auto &event = recent[recent.size() - index - 1];
            events += juce::String(event.method.empty() ? event.label : event.method) + "  " +
                      juce::String(event.detail) + " (" + juce::String(event.code) + ")\n";
        }
    }
    if (events.isEmpty())
        events = "No recent refusals";
    if (refusals_.getText() != events)
        refusals_.setText(events, false);
}

void ClientsPage::answer(bool allow) {
    if (questions_.empty())
        return;
    auto request = std::move(questions_.front());
    questions_.erase(questions_.begin());
    if (allow) {
        constexpr std::array terms{control::ConsentTerm::ThisTime, control::ConsentTerm::OneHour,
                                   control::ConsentTerm::OneDay, control::ConsentTerm::UntilRevoked};
        auto *host = host_();
        const auto index = static_cast<std::size_t>(std::clamp(term_.getSelectedId(), 1, 4) - 1);
        say(host && host->answerConsent(request, terms[index]) ? "Consent recorded. The client can retry."
                                                              : "Request is no longer available.");
    } else {
        say("Consent refused.");
    }
    refresh();
}

void ClientsPage::resized() {
    auto area = getLocalBounds().reduced(SettingRow::kLabelX, 2);
    const auto next = [&area](int height = SettingRow::kHeight) { return area.removeFromTop(height).reduced(0, 1); };
    connection_.setBounds(next());
    token_.setBounds(next());
    auto toolbar = next(25);
    show_.setBounds(toolbar.removeFromLeft(54));
    toolbar.removeFromLeft(6);
    copy_.setBounds(toolbar.removeFromLeft(125));
    toolbar.removeFromLeft(6);
    rotate_.setBounds(toolbar.removeFromLeft(88));
    area.removeFromTop(8);
    clients_.setBounds(next(24));
    auto grants = next(24);
    grant_.setBounds(grants.removeFromLeft(110));
    grants.removeFromLeft(6);
    revoke_.setBounds(grants.removeFromLeft(68));
    grants.removeFromLeft(6);
    disconnect_.setBounds(grants.removeFromLeft(90));
    area.removeFromTop(6);
    requestSummary_.setBounds(next());
    disclosure_.setBounds(next(64));
    auto consent = next(24);
    term_.setBounds(consent.removeFromLeft(110));
    consent.removeFromLeft(6);
    allow_.setBounds(consent.removeFromLeft(68));
    consent.removeFromLeft(6);
    deny_.setBounds(consent.removeFromLeft(68));
    refusals_.setBounds(next(62));
    feedback_.setBounds(next());
}
} // namespace adi::ui
