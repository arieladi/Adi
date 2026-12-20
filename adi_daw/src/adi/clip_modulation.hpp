// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include "adi/blob.hpp"
#include "adi/ops.hpp"
#include <array>
#include <map>

namespace adi::clip_mod {
enum Lane : std::size_t { Gain, Transpose, Offset };
inline constexpr std::array names{"gain","transpose","sample_offset"};
inline constexpr std::array domains{"ratio","semitones","sixteenths"};
inline constexpr std::array low{0.,-48.,-8.}, high{1.,48.,8.}, neutral{1.,0.,0.};

struct Envelope {
    std::int64_t id=0;
    bool linked=true, loop=false;
    std::int64_t start=0, end=1, loopStart=0, length=1;
    std::vector<AutomationPoint> points;
    double at(double tick) const noexcept;
    double time(double local,double elapsed) const noexcept;
};
using Lanes=std::array<Envelope,3>;
std::map<std::int64_t,Lanes> read(const SQLite::Database&,std::optional<std::int64_t> clip={});
Payload edit(std::int64_t clip,Lane,const Envelope&);
const OpDescriptor& operation();
}
