// SPDX-License-Identifier: AGPL-3.0-or-later
#include "app_midi_ports.hpp"
#include "adi/engine/midi_input_route.hpp"
#include <algorithm>
#include <array>
#include <bitset>
#include <chrono>
#include <map>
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
// Connections are opened and destroyed on the message thread. Only this
// worker and the message thread can access them, never the audio callback.
struct MidiPortHost::Output {
    struct Channel {
        std::bitset<128> notes;
        std::bitset<3> pedals;
    };
    std::string id;
    std::string name;
    std::uint64_t key;
    OutputConnection connection;
    std::map<std::pair<std::int64_t, std::uint32_t>, Channel> channels;
    // One failed release per endpoint, wire channel and controller or note.
    // Kept even when the connection is retired. The original bytes survive retry.
    std::map<std::uint32_t, std::uint32_t> releaseDebt;

    struct ZoneBinding {
        MidiOutputFeed::ZoneConfiguration zone;
        bool configured = false;
    };
    std::map<std::int64_t, ZoneBinding> zones{};
    std::bitset<2> zoneReleaseDebt{}; // one transaction per MPE manager on this exact endpoint
    static constexpr std::array<std::uint32_t, 3> pedals{64, 66, 69};

    void oweRelease(std::uint32_t word) {
        const bool controller = ((word >> 20) & 0x0fu) == 11;
        const auto address = (word >> 8) & 0x0f7fu; // channel and note or controller number
        releaseDebt.try_emplace(address | (controller ? 0u : 0x1000u), word);
    }

    bool hasReleaseDebt() const noexcept { return !releaseDebt.empty() || zoneReleaseDebt.any(); }

    bool needsRetry() const {
        return hasReleaseDebt() || std::ranges::any_of(zones, [](const auto& entry) { return !entry.second.configured; });
    }

    bool sendZoneRpn(bool upper, std::uint8_t memberCount) {
        const auto manager = 0x20b00000u | (upper ? 15u << 16 : 0u);
        const std::array words{0x6500u, 0x6406u, 0x0600u | memberCount, 0x657fu, 0x647fu};
        return connection.send && std::ranges::all_of(words, [&](auto word) { return connection.send(manager | word); });
    }

    bool setupZone(ZoneBinding& binding) {
        if (binding.configured || hasReleaseDebt())
            return false;
        const auto zone = binding.zone;
        if (!sendZoneRpn(zone.upper, zone.memberCount)) {
            // A partial setup may have written Data Entry or selected the RPN.
            // Complete an off and null before trying setup again.
            zoneReleaseDebt.set(zone.upper);
            return false;
        }
        binding.configured = true;
        return true;
    }

    bool configureZone(std::int64_t track, MidiOutputFeed::ZoneConfiguration zone) {
        if (const auto found = zones.find(track); found != zones.end() && found->second.zone != zone)
            release(track);
        return setupZone(zones.try_emplace(track, ZoneBinding{zone}).first->second);
    }

    void retryZoneSetups() {
        for (auto& entry : zones)
            setupZone(entry.second);
    }

    void retryReleases() {
        while (!releaseDebt.empty()) {
            const auto next = releaseDebt.begin();
            if (!connection.send || !connection.send(next->second))
                return;
            releaseDebt.erase(next);
        }
        for (const bool upper : {false, true}) {
            if (!zoneReleaseDebt.test(upper))
                continue;
            // Retry from RPN selection after a partial failure. The individual
            // controller addresses cannot represent this ordered transaction.
            if (!sendZoneRpn(upper, 0))
                return;
            zoneReleaseDebt.reset(upper);
        }
    }

    bool sharedPedal(std::int64_t track, std::uint32_t wireChannel, std::size_t pedalIndex) const {
        return std::any_of(channels.begin(), channels.end(), [&](const auto& entry) {
            return entry.first.first != track && entry.first.second == wireChannel &&
                   entry.second.pedals.test(pedalIndex);
        });
    }

    bool sharedNote(std::int64_t track, std::uint32_t wireChannel, std::uint32_t noteNumber) const {
        return std::any_of(channels.begin(), channels.end(), [&](const auto& entry) {
            return entry.first.first != track && entry.first.second == wireChannel &&
                   entry.second.notes.test(noteNumber);
        });
    }

    bool send(std::int64_t track, std::uint32_t word) {
        if (word == engine::kMidiHardwareRelease) {
            release(track);
            return false;
        }
        const auto zone = zones.find(track);
        const bool sent = !hasReleaseDebt() && (zone == zones.end() || zone->second.configured) && connection.send(word);
        const auto status = (word >> 20) & 0x0fu;
        const auto channel = (word >> 16) & 0x0fu;
        const auto data = (word >> 8) & 0x7fu;
        const auto value = word & 0x7fu;
        if (status == 9 && value != 0) {
            if (sent)
                channels[{track, channel}].notes.set(data);
        } else if (status == 8 || (status == 9 && value == 0)) {
            if (const auto found = channels.find({track, channel}); found != channels.end()) {
                if (!sent && found->second.notes.test(data) && !sharedNote(track, channel, data))
                    oweRelease(word);
                found->second.notes.reset(data);
            }
        } else if (status == 11) {
            if (const auto pedal = std::find(pedals.begin(), pedals.end(), data); pedal != pedals.end()) {
                const auto index = static_cast<std::size_t>(pedal - pedals.begin());
                if (value >= 64) {
                    if (sent)
                        channels[{track, channel}].pedals.set(index);
                } else if (const auto found = channels.find({track, channel}); found != channels.end()) {
                    if (!sent && found->second.pedals.test(index) && !sharedPedal(track, channel, index))
                        oweRelease(word);
                    found->second.pedals.reset(index);
                }
            }
        }
        return sent;
    }

    void release(std::optional<std::int64_t> track = {}) {
        for (auto it = channels.begin(); it != channels.end();) {
            if (track && it->first.first != *track) {
                ++it;
                continue;
            }
            const auto wireChannel = it->first.second;
            const auto channel = wireChannel << 16;
            for (std::size_t i = 0; i < pedals.size(); ++i)
                if (it->second.pedals.test(i) && !(track && sharedPedal(*track, wireChannel, i)))
                    oweRelease(0x20b00000u | channel | (pedals[i] << 8));
            for (std::uint32_t note = 0; note < 128; ++note)
                if (it->second.notes.test(note) && !(track && sharedNote(*track, wireChannel, note)))
                    oweRelease(0x20800000u | channel | (note << 8));
            it = channels.erase(it);
        }
        std::array<std::optional<MidiOutputFeed::ZoneConfiguration>, 2> releasedZones{};
        std::erase_if(zones, [&](const auto& entry) {
            if (track && entry.first != *track)
                return false;
            if (entry.second.configured)
                releasedZones[entry.second.zone.upper ? std::size_t{1} : std::size_t{0}] = entry.second.zone;
            return true;
        });
        bool reconfigure = false;
        for (std::size_t index = 0; index < releasedZones.size(); ++index) {
            if (!releasedZones[index])
                continue;
            const bool upper = index == 1;
            bool survivor = false;
            bool compatible = true;
            for (const auto& entry : zones) {
                if (entry.second.zone.upper != upper)
                    continue;
                survivor = true;
                compatible = compatible && entry.second.configured && entry.second.zone == *releasedZones[index];
            }
            if (!survivor || !compatible) {
                zoneReleaseDebt.set(index);
                if (survivor) {
                    reconfigure = true;
                    for (auto& entry : zones)
                        if (entry.second.zone.upper == upper)
                            entry.second.configured = false;
                }
            }
        }
        retryReleases();
        if (reconfigure)
            retryZoneSetups();
    }
};
MidiPortHost::MidiPortHost(std::function<settings::Value()> ports, Writer write, NewInputTrack newInputTrack, Opening opening)
    : opening_(std::move(opening)), read_(std::move(ports)), write_(std::move(write)), newInputTrack_(std::move(newInputTrack)),
      session_(ump::Endpoints::getInstance()->makeSession("ADI")) {
    // The ports are listed and opened through one session, the application's.
    ump::Endpoints::getInstance()->addListener(*this);
    refresh();
    opening_ = {};
}
MidiPortHost::MidiPortHost(std::function<settings::Value()> ports, std::vector<Port> fixed, Writer write,
                           NewInputTrack newInputTrack, OpenOutput openOutput, Opening opening)
    : opening_(std::move(opening)), read_(std::move(ports)), write_(std::move(write)), newInputTrack_(std::move(newInputTrack)),
      fixed_(true), fixedPorts_(std::move(fixed)), fixedOutput_(std::move(openOutput)) {
    refresh();
    opening_ = {};
}
MidiPortHost::~MidiPortHost() {
    setOutputFeed(nullptr);
    for (auto& output : outputs_) output->release();
    outputs_.clear();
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
                           input->serial, engine::midiInputKey(port->id)});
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
void MidiPortHost::setOutputFeed(MidiOutputFeed* feed) {
    if (feed == outputFeed_) return;
    if (outputWorker_.joinable()) {
        outputWorker_.request_stop();
        outputWorker_.join();
    }
    outputFeed_ = feed;
    if (feed) {
        feed->reset();
        outputWorker_ = std::jthread([this](std::stop_token stop) { runOutput(stop); });
    }
}

bool MidiPortHost::refreshOutputs(std::vector<Port>& listed, const OpenOutput& open) {
    std::lock_guard guard(outputMutex_);
    bool changed = false;
    const auto onePortWithKey = [&](std::uint64_t key) {
        return std::count_if(listed.begin(), listed.end(), [key](const Port& port) {
            return port.output && engine::midiPortKey(port.id) == key;
        }) == 1;
    };
    std::erase_if(outputs_, [&](const auto& output) {
        if (!output->connection.send)
            return !output->hasReleaseDebt();
        const auto found = std::find_if(listed.begin(), listed.end(),
            [&](const Port& port) { return port.output && port.id == output->id && port.name == output->name; });
        if (found != listed.end() && found->switches.track && onePortWithKey(output->key) &&
            (!output->connection.alive || output->connection.alive())) return false;
        output->release();
        output->connection = {};
        changed = true;
        return !output->hasReleaseDebt();
    });
    for (auto& port : listed) {
        if (!port.output || !port.switches.track || !open) continue;
        const auto key = engine::midiPortKey(port.id);
        if (!onePortWithKey(key)) continue;
        const auto existing = std::find_if(outputs_.begin(), outputs_.end(),
            [&](const auto& output) { return output->id == port.id && output->name == port.name; });
        if (existing != outputs_.end() && (*existing)->connection.send) {
            port.open = true;
            continue;
        }
        if (opening_) opening_(port.name);
        auto connection = open(port);
        if (!connection.send || (connection.alive && !connection.alive())) continue;
        if (existing == outputs_.end()) {
            outputs_.push_back(std::make_unique<Output>(Output{port.id, port.name, key, std::move(connection), {}, {}}));
        } else {
            (*existing)->connection = std::move(connection);
            (*existing)->retryReleases();
        }
        port.open = true;
        changed = true;
    }
    if (changed && outputFeed_) outputFeed_->reset();
    return changed;
}

void MidiPortHost::runOutput(std::stop_token stop) {
    using namespace std::chrono_literals;
    std::vector<MidiOutputFeed::Packet> pending;
    pending.reserve(4096);
    auto revision = outputFeed_->revision();
    bool retry = true; // a previous worker may have left releases on still-open outputs
    while (!stop.stop_requested()) {
        for (MidiOutputFeed::Packet packet; outputFeed_->pop(packet);) {
            if (pending.size() == 4096) {
                outputFeed_->reset();
                break;
            }
            pending.push_back(packet);
        }
        const auto current = outputFeed_->revision();
        const bool reset = current != revision;
        revision = current;
        std::erase_if(pending, [revision](const auto& packet) { return packet.epoch != revision; });
        if (!pending.empty())
            std::stable_sort(pending.begin(), pending.end(), [](const auto& a, const auto& b) {
                return a.dueMs < b.dueMs;
            });
        const auto due = pending.empty() ? pending.end() :
            std::upper_bound(pending.begin(), pending.end(), juce::Time::getMillisecondCounterHiRes(),
                [](double time, const auto& packet) { return time < packet.dueMs; });
        if (reset || retry || due != pending.begin()) {
            std::lock_guard guard(outputMutex_);
            for (auto& output : outputs_) {
                if (!output->connection.send) continue;
                if (reset) output->release();
                else if (retry) {
                    output->retryReleases();
                    if (revision == outputFeed_->revision())
                        output->retryZoneSetups();
                }
            }
            for (auto packet = pending.begin(); packet != due; ++packet) {
                if (revision != outputFeed_->revision()) break;
                const auto port = std::find_if(outputs_.begin(), outputs_.end(), [key = packet->port](const auto& output) {
                    return output->connection.send && output->key == key;
                });
                if (port == outputs_.end())
                    continue;
                const bool sent = packet->zone ? (*port)->configureZone(packet->track, *packet->zone)
                                               : (*port)->send(packet->track, packet->word);
                if (sent)
                    outputActivity_.fetch_add(1, std::memory_order_relaxed);
            }
            retry = std::any_of(outputs_.begin(), outputs_.end(), [](const auto& output) {
                return output->connection.send && output->needsRetry();
            });
        }
        pending.erase(pending.begin(), due);
        std::this_thread::sleep_for(1ms);
    }
    std::lock_guard guard(outputMutex_);
    for (auto& output : outputs_) output->release();
}
void MidiPortHost::setFixedPorts(std::vector<Port> fixed) {
    if (!fixed_) return;
    fixedPorts_ = std::move(fixed);
    refresh();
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
        for (auto &p : listed)
            p.switches = midiPortSwitches(record, p.id, p.name);
        sortPorts(listed);
        const bool outputsChanged = refreshOutputs(listed, fixedOutput_);
        const bool changed = outputsChanged || listed.size() != ports_.size() ||
                             !std::equal(listed.begin(), listed.end(), ports_.begin(), [](const Port &a, const Port &b) {
                                 return a.id == b.id && a.name == b.name && a.switches == b.switches;
                             });
        ports_ = std::move(listed);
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
        p.switches = midiPortSwitches(record, p.id, p.name);
    sortPorts(listed);
    bool changed = listed.size() != ports_.size();
    bool changedInputConnections = false;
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
            changed = changedInputConnections = true;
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
        if (opening_) opening_(p.name);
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
        input->serial = ++serials_;
        input->connection = std::move(connection);
        input->connection.addConsumer(*input);
        *slot = std::move(input);
        p.open = true;
        changed = changedInputConnections = true;
    }
    const bool outputsChanged = refreshOutputs(listed, [this, &destinations](const Port& port) {
        const auto endpoint = std::find_if(destinations.begin(), destinations.end(), [&](const auto& id) {
            return "out:" + id.dst.toStdString() == port.id;
        });
        if (endpoint == destinations.end()) return OutputConnection{};
        auto output = std::make_shared<ump::Output>(session_->connectOutput(*endpoint));
        return OutputConnection{
            [output](std::uint32_t word) {
                const ump::Iterator begin(&word, 1);
                auto end = begin;
                ++end;
                return output->send(begin, end);
            },
            [output] { return output->isAlive(); }};
    });
    changed = changed || outputsChanged;
    if (!changed)
        for (std::size_t i = 0; i < listed.size(); ++i)
            if (listed[i].id != ports_[i].id || listed[i].name != ports_[i].name || listed[i].open != ports_[i].open ||
                listed[i].switches != ports_[i].switches) {
                changed = true;
                break;
            }
    const auto inputChanged = [&](const std::vector<Port>& a, const std::vector<Port>& b) {
        return std::any_of(a.begin(), a.end(), [&](const Port& port) {
            if (!port.input) return false;
            const auto previous = std::find_if(b.begin(), b.end(),
                [&](const Port& item) { return item.input && item.id == port.id; });
            return previous == b.end() || previous->open != port.open || previous->switches != port.switches;
        });
    };
    const bool changedInputs = inputChanged(listed, ports_) || inputChanged(ports_, listed);
    ports_ = std::move(listed);
    publish();
    retired.clear();
    if ((changedInputConnections || changedInputs) && onInputsChanged)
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
            // SC-405: a switch nothing reads is not a switch: dimmed, unclickable, and its tooltip says why.
            if (const auto inert = midiPortSwitchInert(port.input, kFields[i]); !inert.empty()) {
                toggle->setEnabled(false);
                toggle->setTooltip(juce::String::fromUTF8(inert.c_str()));
            }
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
