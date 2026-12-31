// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adi/edit_time.hpp"
#include <SQLiteCpp/SQLiteCpp.h>
#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <utility>

namespace adi::edit {
namespace {
bool variableTempo(const engine::TempoMap &tempo) {
    return std::any_of(tempo.events.begin(), tempo.events.end(), [&](const auto &event) {
        return event.bpm != tempo.events.front().bpm || event.rampSpan.has_value();
    });
}
} // namespace
std::int64_t addTime(std::int64_t a,std::int64_t b) {
    if((b>0 && a>std::numeric_limits<std::int64_t>::max()-b) ||
       (b<0 && a<std::numeric_limits<std::int64_t>::min()-b))throw std::runtime_error("edit time overflows signed 64-bit");
    return a+b;
}
std::int64_t nanosFromSeconds(double seconds) {
    const long double value=static_cast<long double>(seconds)*1e9L;
    if(!std::isfinite(value) || value<0 || value>static_cast<long double>(std::numeric_limits<std::int64_t>::max())-4096)
        throw std::runtime_error("edit time is outside nanosecond range");
    return static_cast<std::int64_t>(std::llround(value));
}
TimeMap::TimeMap(SQLite::Database& db, Prelude) {
    SQLite::Statement st(db,"SELECT pos_ticks,bpm,curve,tension FROM tempo_map ORDER BY pos_ticks,id");
    while(st.executeStep()) {
        const auto position=st.getColumn(0).getInt64();const auto bpm=st.getColumn(1).getDouble();
        if(position<0 || !std::isfinite(bpm) || bpm<=0)throw std::runtime_error("edit needs a valid tempo map");
        fastest_=std::max(fastest_,bpm);tempo_.events.push_back({position,bpm,st.getColumn(2).getInt(),st.getColumn(3).getDouble()});
    }
    if (tempo_.events.empty()) tempo_.events.push_back({0,120,0});
    if (tempo_.events.front().posTicks != 0)
        tempo_.events.insert(tempo_.events.begin(), {0,tempo_.events.front().bpm,0});
    variableTempo_ = variableTempo(tempo_);
}
TimeMap::TimeMap(engine::TempoMap tempo) : tempo_(std::move(tempo)) {
    std::int64_t previous = -1;
    for (const auto& event : tempo_.events) {
        if (event.posTicks <= previous || !std::isfinite(event.bpm) || event.bpm <= 0)
            throw std::runtime_error("edit needs an ordered valid tempo map");
        previous = event.posTicks;
        fastest_ = std::max(fastest_, event.bpm);
    }
    const double leadBpm = tempo_.events.empty() ? 120.0 : tempo_.events.front().bpm;
    if (tempo_.events.empty() || tempo_.events.front().posTicks != 0)
        tempo_.events.insert(tempo_.events.begin(), {0, leadBpm, 0});
    variableTempo_ = variableTempo(tempo_);
}
double TimeMap::seconds(std::int64_t ticks)const {
    if(ticks<0)throw std::runtime_error("edit ticks must be nonnegative");
    const auto result=tempo_.ticksToSeconds(ticks);
    if(!std::isfinite(result) || result<0)throw std::runtime_error("edit tempo conversion is outside range");
    return result;
}
double TimeMap::durationSeconds(std::int64_t origin,std::int64_t ticks)const {
    if(origin<0 || ticks<0)throw std::runtime_error("edit duration must be nonnegative");
    return seconds(addTime(origin,ticks))-seconds(origin);
}
std::int64_t TimeMap::nanos(std::int64_t ticks)const {return nanosFromSeconds(seconds(ticks));}
std::int64_t TimeMap::ticks(std::int64_t nanos)const {
    if(nanos<0)throw std::runtime_error("edit nanoseconds must be nonnegative");
    const long double bound=static_cast<long double>(nanos)/1e9L*fastest_*textproj::kPPQ/60;
    if(!std::isfinite(bound) || bound>static_cast<long double>(std::numeric_limits<std::int64_t>::max())-4096)
        throw std::runtime_error("edit time is outside tick range");
    return tempo_.storedNanosecondsToTicks(nanos);
}
std::int64_t TimeMap::duration(std::int64_t origin,std::int64_t ticks)const {
    if(origin<0 || ticks<0)throw std::runtime_error("edit duration must be nonnegative");
    return nanosFromSeconds(durationSeconds(origin,ticks));
}
std::optional<double> TimeMap::automationBeat(int timeBase, std::int64_t sample, double rate) const noexcept {
    if (timeBase != 0 || !variableTempo_)
        return std::nullopt;
    return static_cast<double>(tempo_.positionAtSeconds(static_cast<long double>(sample) / rate));
}

double TimeMap::automationPhase(int timeBase, std::int64_t first, std::int64_t last,
                                std::int64_t sample, double rate) const noexcept {
    if (const auto start = automationBeat(timeBase, first, rate)) {
        const auto finish = *automationBeat(timeBase, last, rate);
        if (finish > *start)
            return (*automationBeat(timeBase, sample, rate) - *start) / (finish - *start);
    }
    return static_cast<double>(sample - first) / static_cast<double>(last - first);
}

double TimeMap::bpmAt(std::int64_t ticks)const {
    if(ticks<0)throw std::runtime_error("edit ticks must be nonnegative");
    return tempo_.bpmAt(ticks);
}
double TimeMap::bpmBefore(std::int64_t ticks)const {
    if(ticks<0)throw std::runtime_error("edit ticks must be nonnegative");
    if(ticks==0)return tempo_.events.front().bpm;
    const engine::TempoEvent* left=&tempo_.events.front();
    for(std::size_t i=0;i<tempo_.events.size();++i) {
        const auto& right=tempo_.events[i];
        if(right.posTicks<ticks) {
            left=&right;
            continue;
        }
        if(right.posTicks>ticks)
            return tempo_.bpmAt(ticks);
        const bool ramp=(left->curve==1 || left->curve==2) && right.posTicks>left->posTicks &&
                        left->bpm!=right.bpm;
        return ramp?right.bpm:left->bpm;
    }
    return left->bpm;
}
} // namespace adi::edit
