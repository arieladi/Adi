// SPDX-License-Identifier: AGPL-3.0-or-later
#include "app_midi_ports.hpp"
#include <algorithm>
#include <utility>
namespace adi::ui {
namespace ump = juce::universal_midi_packets;
namespace {
// Inputs first, then outputs, each by name ignoring case, as Live's table lists them.
void sortPorts(std::vector<MidiPortHost::Port> &ports) {
    std::stable_sort(ports.begin(), ports.end(), [](const MidiPortHost::Port &a, const MidiPortHost::Port &b) {
        if (a.input != b.input)
            return a.input;
        return juce::String(a.name).compareIgnoreCase(juce::String(b.name)) < 0;
    });
}
} // namespace
// One open input: its connection, its ring, and the consumer JUCE calls on the port's own thread.
struct MidiPortHost::Input final : ump::Consumer {
    Input(MidiPortHost &h, std::uint32_t s, std::string i) : host(h), slot(s), id(std::move(i)) {}
    void consume(ump::Iterator b, ump::Iterator e, double time) override {
        for (auto it = b; it != e; ++it) {
            const auto view = *it;
            MidiPortEvent event;
            if (view.size() == 0 || !midiFromUmpWord(view[0], event))
                continue;
            event.timeMs = time * 1000.0; // JUCE's UMP backends pass seconds
            event.port = slot;
            if (!ring.push(event))
                host.dropped_.fetch_add(1, std::memory_order_relaxed);
            host.activity_.fetch_add(1, std::memory_order_relaxed);
        }
    }
    MidiPortHost &host;
    std::uint32_t slot;
    std::uint64_t serial = 0; // this opening, for the feed (never 0)
    std::string id;
    ump::Input connection;
    MidiEventRing<1024> ring;
};
MidiPortHost::MidiPortHost(std::function<settings::Value()> ports, Writer write, NewInputTrack newInputTrack)
    : read_(std::move(ports)), write_(std::move(write)), newInputTrack_(std::move(newInputTrack)),
      session_(ump::Endpoints::getInstance()->makeSession("ADI")) {
    // The ports are listed and opened through one session, the application's.
    ump::Endpoints::getInstance()->addListener(*this);
    refresh();
}
MidiPortHost::MidiPortHost(std::function<settings::Value()> ports, std::vector<Port> fixed, Writer write,
                           NewInputTrack newInputTrack, FixedTrackOutput fixedTrackOutput)
    : read_(std::move(ports)), write_(std::move(write)), newInputTrack_(std::move(newInputTrack)),
      fixed_(true), fixedPorts_(std::move(fixed)), fixedTrackOutput_(std::move(fixedTrackOutput)) {
    refresh();
}
MidiPortHost::~MidiPortHost() {
    if (!fixed_)
        ump::Endpoints::getInstance()->removeListener(*this);
    for (auto &input : inputs_)
        if (input && input->connection.isAlive())
            input->connection.removeConsumer(*input);
    if (feed_)
        feed_->publish({}); // the audio thread lets go of every ring before they go
    inputs_.clear();
}
std::string MidiPortHost::backend() const {
    const auto backend = ump::Endpoints::getInstance()->getBackend();
    if (!backend)
        return {};
    switch (*backend) {
    case ump::Backend::alsa: return "ALSA";
    case ump::Backend::android: return "Android";
    case ump::Backend::coremidi: return "Core MIDI";
    case ump::Backend::winmm: return "Win32";
    case ump::Backend::winrt: return "WinRT";
    case ump::Backend::wms: return "Windows MIDI Services";
    }
    return {};
}
void MidiPortHost::publish() {
    // The open inputs, each with the switches its record holds now (N60).
    std::vector<MidiInputFeed::Source> sources;
    for (const auto &input : inputs_) {
        if (!input)
            continue;
        const auto port = std::find_if(ports_.begin(), ports_.end(), [&](const Port &p) { return p.input && p.id == input->id; });
        if (port == ports_.end())
            continue;
        sources.push_back({&input->ring, input->slot, port->switches.track, port->switches.remote, port->switches.mpe,
                           input->serial});
    }
    if (feed_)
        feed_->publish(sources);
}
void MidiPortHost::setFeed(MidiInputFeed *feed) {
    if (feed_ && feed_ != feed)
        feed_->publish({});
    feed_ = feed;
    publish();
}
void MidiPortHost::publishTrackOutputs() {
    trackOutputs_.clear();
    for (const auto &port : ports_)
        if (port.output && port.open)
            trackOutputs_.emplace_back(port.id, port.name);
}
std::uint64_t MidiPortHost::nextOpening() noexcept {
    if (++serials_ == 0)
        ++serials_;
    return serials_;
}
std::uint64_t MidiPortHost::trackOutputOpening(std::string_view id) const noexcept {
    const auto port = std::find_if(ports_.begin(), ports_.end(), [&](const auto &entry) {
        return entry.id == id && entry.output && entry.open;
    });
    if (port == ports_.end())
        return 0;
    if (!fixed_) {
        const auto connection = std::find_if(outputs_.begin(), outputs_.end(), [&](const auto &entry) {
            return entry.first == id;
        });
        if (connection == outputs_.end() || !connection->second.isAlive())
            return 0;
    }
    return port->opening;
}
bool MidiPortHost::sendTrackOutput(std::string_view id, std::uint8_t status, std::uint8_t data1, std::uint8_t data2,
                                   std::uint64_t expectedOpening) {
    if (expectedOpening != 0 && trackOutputOpening(id) != expectedOpening)
        return false;
    if (status < 0x80 || status >= 0xf0 || data1 > 0x7f || data2 > 0x7f)
        return false;
    const auto kind = status & 0xf0;
    if (kind == 0xc0 || kind == 0xd0)
        data2 = 0;
    if (fixed_) {
        const auto output = std::find_if(trackOutputs_.begin(), trackOutputs_.end(),
                                         [id](const auto &port) { return port.first == id; });
        return output != trackOutputs_.end() && fixedTrackOutput_(id, status, data1, data2);
    }
    const auto output = std::find_if(outputs_.begin(), outputs_.end(),
                                     [id](const auto &port) { return port.first == id; });
    if (output == outputs_.end() || !output->second.isAlive())
        return false;
    // A single MIDI 1.0 channel voice UMP on group zero.
    const std::uint32_t word = 0x20000000u | (static_cast<std::uint32_t>(status) << 16u) |
                               (static_cast<std::uint32_t>(data1) << 8u) | static_cast<std::uint32_t>(data2);
    return output->second.send(ump::Iterator{&word, 1}, ump::Iterator{&word + 1, 0});
}
void MidiPortHost::endpointsChanged() { refresh(); }
// The record, brought up to date with the ports listed now (N61) when a writer takes it.
settings::Value MidiPortHost::reconciled(const std::vector<Port> &listed) {
    auto record = read_ ? read_() : settings::Value::object();
    std::vector<MidiPortListing> names;
    names.reserve(listed.size());
    for (const auto &p : listed)
        names.push_back({p.id, p.name});
    std::optional<bool> initialTrack;
    if (write_ && newInputTrack_)
        initialTrack = newInputTrack_();
    if (auto healed = reconcileMidiPorts(record, names, initialTrack); healed && write_ && write_(*healed))
        record = std::move(*healed);
    return record;
}
void MidiPortHost::refresh() {
    if (fixed_) {
        auto listed = fixedPorts_;
        const auto record = reconciled(listed);
        for (auto &p : listed) {
            p.switches = midiPortSwitches(record, p.id);
            if (p.output) {
                p.open = p.switches.track && static_cast<bool>(fixedTrackOutput_);
                p.opening = p.open ? trackOutputOpening(p.id) : 0;
                if (p.open && p.opening == 0)
                    p.opening = nextOpening();
            }
        }
        sortPorts(listed);
        const bool changed = listed != ports_;
        if (onTrackOutputClosing)
            for (const auto &port : ports_)
                if (port.output && port.open &&
                    std::none_of(listed.begin(), listed.end(), [&](const Port &next) {
                        return next.output && next.open && next.id == port.id;
                    }))
                    onTrackOutputClosing(port.id);
        ports_ = std::move(listed);
        publishTrackOutputs();
        if (changed && onChange)
            onChange();
        return;
    }
    auto *endpoints = ump::Endpoints::getInstance();
    std::vector<Port> listed;
    std::vector<ump::EndpointId> sources, destinations;
    for (const auto &id : endpoints->getEndpoints()) {
        const auto info = endpoints->getEndpoint(id);
        if (!info)
            continue;
        const auto name = info->getName().toStdString();
        // A port is listed once per direction, keyed as the Settings key it: its source identifier
        // for an input, its destination identifier for an output.
        if (id.src.isNotEmpty()) {
            Port p;
            // Keyed by direction: on ALSA, Android and WinRT a two-way port's source and destination share
            // one identifier, and Live's table switches each direction on its own.
            p.id = "in:" + id.src.toStdString();
            p.name = name;
            p.input = true;
            listed.push_back(std::move(p));
            sources.push_back(id);
        }
        if (id.dst.isNotEmpty()) {
            Port p;
            p.id = "out:" + id.dst.toStdString();
            p.name = name;
            p.output = true;
            listed.push_back(std::move(p));
            destinations.push_back(id);
        }
    }
    const auto record = reconciled(listed);
    for (auto &p : listed)
        p.switches = midiPortSwitches(record, p.id);
    sortPorts(listed);
    bool inputsChanged = false;
    // Close every input that is gone or switched off; open those switched on that are not open. A
    // closed input's ring stays until the feed has been told, so the audio thread never reads it freed.
    std::vector<std::unique_ptr<Input>> retired;
    for (auto &input : inputs_) {
        if (!input)
            continue;
        const auto it = std::find_if(listed.begin(), listed.end(), [&](const Port &p) { return p.input && p.id == input->id; });
        const bool wanted = it != listed.end() && (it->switches.track || it->switches.remote);
        if (!wanted || !input->connection.isAlive()) {
            if (input->connection.isAlive())
                input->connection.removeConsumer(*input);
            retired.push_back(std::move(input));
            inputsChanged = true;
        }
    }
    for (auto &p : listed) {
        if (!p.input)
            continue;
        const auto open = std::find_if(inputs_.begin(), inputs_.end(), [&](const auto &i) { return i && i->id == p.id; });
        if (open != inputs_.end()) {
            p.open = true;
            continue;
        }
        if (!p.switches.track && !p.switches.remote)
            continue;
        const auto source = std::find_if(sources.begin(), sources.end(), [&](const ump::EndpointId &id) {
            return "in:" + id.src.toStdString() == p.id;
        });
        auto connection = session_->connectInput(*source, ump::PacketProtocol::MIDI_1_0);
        if (!connection.isAlive())
            continue;
        // A free slot keeps the open ones' indexes.
        auto slot = std::find(inputs_.begin(), inputs_.end(), nullptr);
        if (slot == inputs_.end()) {
            inputs_.push_back(nullptr);
            slot = inputs_.end() - 1;
        }
        auto input = std::make_unique<Input>(*this, static_cast<std::uint32_t>(slot - inputs_.begin()), p.id);
        input->serial = nextOpening();
        input->connection = std::move(connection);
        input->connection.addConsumer(*input);
        *slot = std::move(input);
        p.open = true;
        inputsChanged = true;
    }
    bool outputsChanged = false;
    for (auto it = outputs_.begin(); it != outputs_.end();) {
        const auto wanted = std::find_if(listed.begin(), listed.end(), [&](const Port &port) {
            return port.output && port.switches.track && port.id == it->first;
        });
        if (wanted != listed.end() && it->second.isAlive()) {
            wanted->open = true;
            wanted->opening = trackOutputOpening(wanted->id);
            ++it;
            continue;
        }
        if (onTrackOutputClosing)
            onTrackOutputClosing(it->first);
        it = outputs_.erase(it);
        outputsChanged = true;
    }
    for (auto &p : listed) {
        if (!p.output || !p.switches.track || p.open)
            continue;
        const auto destination = std::find_if(destinations.begin(), destinations.end(), [&](const ump::EndpointId &id) {
            return "out:" + id.dst.toStdString() == p.id;
        });
        if (destination == destinations.end())
            continue;
        auto connection = session_->connectOutput(*destination);
        if (!connection.isAlive())
            continue;
        outputs_.emplace_back(p.id, std::move(connection));
        p.open = true;
        p.opening = nextOpening();
        outputsChanged = true;
    }
    const auto isOutput = [](const Port &port) { return !port.input; };
    inputsChanged = inputsChanged ||
                    !std::equal(listed.begin(), std::find_if(listed.begin(), listed.end(), isOutput),
                                ports_.begin(), std::find_if(ports_.begin(), ports_.end(), isOutput));
    const bool changed = inputsChanged || outputsChanged || listed != ports_;
    ports_ = std::move(listed);
    publishTrackOutputs();
    publish();
    retired.clear();
    if (inputsChanged && onInputsChanged)
        onInputsChanged();
    if (changed && onChange)
        onChange();
}
MidiPortsTable::MidiPortsTable(MidiPortHost &host, settings::AppSettings &settings) : host_(host), settings_(settings) {
    rebuild();
}
MidiPortsTable::~MidiPortsTable() = default;
void MidiPortsTable::set(const std::string &id, const char *field, bool on) {
    std::string why;
    const auto &ports = host_.ports();
    const auto port = std::find_if(ports.begin(), ports.end(), [&](const MidiPortHost::Port &p) { return p.id == id; });
    const auto record =
        withMidiPortSwitch(settings_.get("midi.ports"), id, field, on, port != ports.end() ? port->name : std::string());
    if (!settings_.set("midi.ports", record, {settings::Actor::User, {}, juce::Time::currentTimeMillis() * 1000}, why)) {
        error_ = why;
        rebuild(); // refused: the switches show what is kept
        return;
    }
    // In force from here, as every Settings change is; a file that could not be written says so.
    error_.clear();
    if (std::string unsaved; !settings_.save(unsaved))
        error_ = "Not saved: " + unsaved;
    host_.refresh();
    repaint();
}
void MidiPortsTable::rebuild() {
    rows_.clear();
    removeAllChildren();
    for (const auto &port : host_.ports()) {
        auto row = std::make_unique<Row>();
        row->id = port.id;
        row->input = port.input;
        row->name = std::make_unique<juce::Label>(juce::String(), juce::String(port.input ? "Input: " : "Output: ") +
                                                                     juce::String::fromUTF8(port.name.c_str()));
        row->name->setTooltip(juce::String::fromUTF8(port.id.c_str()));
        addAndMakeVisible(*row->name);
        const bool on[] = {port.switches.track, port.switches.sync, port.switches.remote, port.switches.mpe};
        for (std::size_t i = 0; i < kFields.size(); ++i) {
            auto toggle = std::make_unique<juce::ToggleButton>();
            toggle->setToggleState(on[i], juce::dontSendNotification);
            toggle->setTitle(juce::String(port.name) + " " + kFields[i]);
            toggle->onClick = [this, id = port.id, field = kFields[i], raw = toggle.get()] {
                // Deferred: `set` rebuilds the rows, this button among them.
                const bool state = raw->getToggleState();
                juce::Component::SafePointer<MidiPortsTable> self(this);
                post([self, id, field, state] {
                    if (self != nullptr)
                        self->set(id, field, state);
                });
            };
            addAndMakeVisible(*toggle);
            row->switches[i] = std::move(toggle);
        }
        rows_.push_back(std::move(row));
    }
    setSize(std::max(getWidth(), 320), kHeader + kRow * std::max<int>(1, static_cast<int>(rows_.size())) + 12);
    resized();
    repaint();
}
void MidiPortsTable::resized() {
    const int switchesLeft = std::max(160, getWidth() - kSwitch * static_cast<int>(kFields.size()) - 8);
    int y = kHeader;
    for (auto &row : rows_) {
        row->name->setBounds(8, y, switchesLeft - 12, kRow);
        for (std::size_t i = 0; i < kFields.size(); ++i)
            row->switches[i]->setBounds(switchesLeft + kSwitch * static_cast<int>(i) + kSwitch / 2 - 11, y, 22, kRow);
        y += kRow;
    }
}
void MidiPortsTable::paint(juce::Graphics &g) {
    g.setColour(findColour(juce::Label::textColourId));
    g.setFont(juce::FontOptions(12.f, juce::Font::bold));
    const int switchesLeft = std::max(160, getWidth() - kSwitch * static_cast<int>(kFields.size()) - 8);
    const auto backend = host_.backend();
    g.drawText(backend.empty() ? juce::String("MIDI Ports") : juce::String("MIDI Ports (") + backend + ")", 8, 0,
               switchesLeft - 12, kHeader, juce::Justification::centredLeft);
    static constexpr std::array<const char *, 4> kTitles{"Track", "Sync", "Remote", "MPE"};
    for (std::size_t i = 0; i < kTitles.size(); ++i)
        g.drawText(kTitles[i], switchesLeft + kSwitch * static_cast<int>(i), 0, kSwitch, kHeader,
                   juce::Justification::centred);
    if (rows_.empty())
        g.drawText("No MIDI port is connected. A port connected now appears here.", 8, kHeader,
                   getWidth() - 16, kRow, juce::Justification::centredLeft);
    if (!error_.empty())
        g.drawText(juce::String::fromUTF8(error_.c_str()), 8, getHeight() - 10, getWidth() - 16, 10,
                   juce::Justification::centredLeft, true);
}
} // namespace adi::ui
