// Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
#include "core/Model.h"
#include "core/EqualDivision.h"
#include "core/TuningRatio.h"
#include <algorithm>
#include <limits>
#include <sstream>
#include <iomanip>
#include <locale>
namespace cw {
namespace {
std::string_view trimmed(std::string_view s) {
    constexpr auto space=" \t\n\r";
    const auto first=s.find_first_not_of(space);
    return first==s.npos ? std::string_view{} : s.substr(first,s.find_last_not_of(space)-first+1);
}
void checkPeriod(double cents) {
    if (!std::isfinite(cents) || cents<=0.)
        throw std::invalid_argument("Period must exceed 1/1 or 0 cents.");
    // Engineering lower bound shared with the Scala grid, not a musical constraint.
    if (cents<1.) throw std::invalid_argument("The pitch grid requires a period of at least 1 cent.");
    if (!std::isfinite(std::exp2(cents/1200.)))
        throw std::invalid_argument("Period exceeds the numeric range.");
}
}
ScalePeriod parseScalePeriod(std::string_view input) {
    input=trimmed(input);
    double cents=0.;
    std::string token;
    if (const auto slash=input.find('/'); slash!=input.npos) {
        token=std::string(trimmed(input.substr(0,slash)))+"/"+std::string(trimmed(input.substr(slash+1)));
        const auto ratio=parseTuningRatio(token);
        if (!ratio) throw std::invalid_argument("Enter a ratio of two positive 64-bit integers.");
        if (ratio->numerator<=ratio->denominator)
            throw std::invalid_argument("Period must exceed 1/1 or 0 cents.");
        cents=1200.*std::log2(ratio->value());
        checkPeriod(cents);
    } else {
        for (std::string_view suffix:{"cents","cent","c","¢"}) {
            if (!input.ends_with(suffix)) continue;
            input=trimmed(input.substr(0,input.size()-suffix.size()));
            break;
        }
        if (input.starts_with('+')) input.remove_prefix(1);
        if (input.empty()) throw std::invalid_argument("Enter a ratio or a finite cent value.");
        const auto [end,error]=std::from_chars(input.data(),input.data()+input.size(),cents);
        if (error!=std::errc{} || end!=input.data()+input.size() || !std::isfinite(cents))
            throw std::invalid_argument("Enter a ratio or a finite cent value.");
        checkPeriod(cents);
        // A bare integer in Scala denotes a ratio, never cents.
        char decimal[64];
        const auto result=std::to_chars(decimal,decimal+sizeof(decimal),cents,std::chars_format::fixed);
        if (result.ec!=std::errc{}) throw std::invalid_argument("Period exceeds the numeric range.");
        token.assign(decimal,result.ptr);
        if (token.find('.')==token.npos) token+=".0";
    }
    return {std::move(token),cents};
}
static double intervalCents(const std::string &token) {
    auto parse = [](const std::string &s) {
        std::size_t used = 0;
        double v = std::stod(s, &used);
        if (used != s.size() || !std::isfinite(v))
            throw std::runtime_error("Invalid scale interval");
        return v;
    };
    auto slash = token.find('/');
    if (slash != std::string::npos) {
        // Use the same conversion as the period editor, including for equal
        // fractions written with different numerators and denominators.
        if (const auto ratio=parseTuningRatio(token)) return 1200.*std::log2(ratio->value());
        if (token.find('/', slash + 1) != std::string::npos)
            throw std::runtime_error("Invalid scale ratio");
        auto n = parse(token.substr(0, slash)), d = parse(token.substr(slash + 1));
        if (n <= 0 || d <= 0 || std::floor(n) != n || std::floor(d) != d)
            throw std::runtime_error("Scale ratios require positive integers");
        return 1200 * (std::log2(n) - std::log2(d));
    }
    auto value = parse(token);
    if (token.find('.') != std::string::npos)
        return value;
    if (value <= 0 || std::floor(value) != value)
        throw std::runtime_error("Invalid integer scale ratio");
    return 1200 * std::log2(value);
}
ScalePeriod scalePeriod(const TuningScale &scale) {
    if (!scale.periodic()) throw std::invalid_argument("Non-repeating pitches have no period.");
    if (scale.mode=="edo")
        return scale.equalPeriod.empty()?ScalePeriod{"2/1",1200.}:parseScalePeriod(scale.equalPeriod);
    if (scale.intervals.empty()) throw std::invalid_argument("Missing scale period.");
    const auto &token=scale.intervals.back();
    const auto cents=intervalCents(token);
    checkPeriod(cents);
    // Scala spells integer ratios as a bare integer. Keep the editor's bare
    // numbers unambiguously in cents, including when a marker copies a scale.
    return {token.find_first_of("./")==token.npos ? token+"/1" : token,cents};
}
TuningScale withScalePeriod(const TuningScale &source, std::string_view input) {
    if (!source.periodic()) throw std::invalid_argument("Non-repeating pitches have no period.");
    const auto period=parseScalePeriod(input);
    auto scale=source;
    if (scale.mode=="edo") {
        scale.equalPeriod=period.cents==1200. ? std::string{} : period.token;
        return scale;
    }
    auto degrees=scaleCents(scale);
    degrees.back()=period.cents;
    // Older Scala imports can contain unfolded fifth chains. Never wrap or
    // reorder their degrees when applying an explicit replacement period.
    for (std::size_t i=1;i<degrees.size();++i)
        if (degrees[i]<=degrees[i-1])
            throw std::invalid_argument("Degrees must increase strictly from 0 and stay below the period.");
    scale.intervals.back()=period.token;
    scale.originalRatioIntervals.clear();
    scale.selectedPrimeLimit=0;
    if (scale.keyboardMapping) (void)mappedKeyFrequencies(scale);
    return scale;
}
std::string equalDivisionName(const TuningScale &scale,int divisions) {
    const auto count=std::to_string(divisions);
    if (scale.equalPeriod.empty()) return count+" EDO";
    if (std::abs(scalePeriod(scale).cents-1200.*std::log2(3.))<1e-7) return count+" EDT";
    return count+" ED "+scale.equalPeriod+(scale.equalPeriod.find('/')==std::string::npos?" ¢":"");
}
namespace {
double roundingAllowance(std::string_view token) {
    // Ratios (including bare integers) are exact. For decimal cents, accept
    // half the last printed unit, capped at two-place rounding. Keep the
    // existing tolerance for tables with a one-unit error in the fourth place.
    const auto dot=token.find('.');
    if(dot==token.npos || token.find_first_of("/eE")!=token.npos)return 0.;
    const auto digits=token.size()-dot-1;
    if(digits==4)return .0001;
    double error=.005;
    for(std::size_t i=2;i<digits && i<10;++i)error*=.1;
    return error;
}
}
DivisionKind divisionKind(const TuningScale &scale,std::span<const double> positions) {
    if(scale.keyboardMapping || !scale.periodic() || positions.size()<2)return DivisionKind::Unequal;
    const auto n=positions.size()-1;
    const bool native=scale.mode=="edo";
    if(!native && scale.intervals.size()!=n)return DivisionKind::Unequal;
    const double tritave=1200.*std::log2(3.);
    const double period=positions.back();
    // A stretched octave is a different period even when it is very close.
    const bool octave=native?scale.equalPeriod.empty():std::abs(period-1200.)<1e-7;
    const bool triple=std::abs(period-tritave)<=1e-9+(native?0.:roundingAllowance(scale.intervals.back()));
    const double target=octave?1200.:triple?tritave:period;
    if(!native)for(std::size_t i=1;i<n;++i) {
        if(std::abs(positions[i]-target*i/n)>roundingAllowance(scale.intervals[i-1])+1e-9)
            return DivisionKind::Unequal;
    }
    return octave?DivisionKind::Octave:triple?DivisionKind::Tritave:DivisionKind::Other;
}
static DivisionKind recognizedScalaDivision(const TuningScale &scale) {
    const auto n=scale.intervals.size();
    if(scale.mode!="scala" || scale.keyboardMapping || !scale.periodic() || n<5 || n>72)return DivisionKind::Unequal;
    return divisionKind(scale,scaleCents(scale));
}
std::string tuningDisplayName(const TuningScale &scale,int edo) {
    if(scale.mode=="edo")return equalDivisionName(scale,edo);
    const auto n=scale.intervals.size();
    switch(recognizedScalaDivision(scale)) {
    case DivisionKind::Octave:return std::to_string(n)+" EDO";
    case DivisionKind::Tritave:return std::to_string(n)+" EDT";
    default:return scale.name;
    }
}
PatternPitchGrid importedScaleGrid(TuningScale scale,int fallbackEdo) {
    if(recognizedScalaDivision(scale)==DivisionKind::Octave)fallbackEdo=int(scale.intervals.size());
    return {std::move(scale),fallbackEdo};
}
std::vector<double> scaleCents(const TuningScale &scale,int divisions) {
    if (scale.mode!="edo") return scaleCents(scale);
    if (divisions<1 || divisions>maxTuningDegrees) throw std::invalid_argument("Invalid EDO divisions");
    const double period=scalePeriod(scale).cents;
    std::vector<double> degrees(divisions+1);
    for (int i=1;i<divisions;++i) degrees[i]=period*i/divisions;
    degrees.back()=period;
    return degrees;
}
std::vector<double> scaleCents(const TuningScale &scale) {
    if (scale.mode != "just" && scale.mode != "scala")
        throw std::runtime_error("Unknown ratio scale mode");
    if (scale.intervals.empty() || scale.intervals.size() > maxTuningDegrees)
        throw std::runtime_error("Scale must contain 1 to 8192 intervals");
    std::vector<double> values{0};
    for (auto &token : scale.intervals) {
        auto c = intervalCents(token);
        if (!std::isfinite(c) || std::abs(c)>=1200.*std::numeric_limits<double>::max_exponent)
            throw std::runtime_error("Scale interval out of range");
        values.push_back(c);
    }
    if (scale.periodic()) checkPeriod(values.back());
    else {
        if (scale.keyboardMapping || scale.pitchIds.size()!=values.size())
            throw std::invalid_argument("Invalid non-repeating pitch identities.");
        auto ids=scale.pitchIds;
        std::ranges::sort(ids);
        if (std::adjacent_find(ids.begin(),ids.end())!=ids.end())
            throw std::invalid_argument("Duplicate pitch identity.");
        for (std::size_t i=1;i<values.size();++i)
            if (!(values[i]>values[i-1])) throw std::invalid_argument("Pitches must increase strictly.");
    }
    return values;
}
TuningScale parseScala(const std::string &text) {
    if (text.size() > 1024 * 1024)
        throw std::runtime_error("Scala file exceeds 1 MiB");
    auto content = text;
    if (content.starts_with("\xef\xbb\xbf"))
        content.erase(0, 3);
    std::istringstream stream(content);
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(stream, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        auto first = line.find_first_not_of(" \t");
        if (first != std::string::npos && line[first] == '!')
            continue;
        lines.push_back(line);
    }
    if (lines.size() < 2)
        throw std::runtime_error("Scala header missing");
    if (lines[0].starts_with("\xef\xbb\xbf"))
        lines[0].erase(0, 3);
    std::istringstream countLine(lines[1]);
    int count = 0;
    if (!(countLine >> count) || count < 1 || count > maxTuningDegrees)
        throw std::runtime_error("Scala note count must be 1 to 8192");
    TuningScale scale{"scala", lines[0], {}, -900};
    for (std::size_t i = 2; i < lines.size() && scale.intervals.size() < std::size_t(count); ++i) {
        std::istringstream entry(lines[i]);
        std::string token;
        if (entry >> token)
            scale.intervals.push_back(token);
    }
    if (scale.intervals.size() != std::size_t(count))
        throw std::runtime_error("Scala interval count mismatch");
    scaleCents(scale);
    return scale;
}
PatternPitchGrid Marker::rollGrid() const {
    auto result=scaleGrid.value();
    auto &scale=result.scale;
    if(disabledDegrees.empty() || !scale.periodic() || scale.keyboardMapping)return result;
    const auto cents=scaleCents(scale,result.edo);
    std::vector<std::string> kept;
    for(int i=1;i<int(cents.size());++i) {
        if(i+1<int(cents.size()) && std::ranges::binary_search(disabledDegrees,i))continue;
        if(scale.mode!="edo")kept.push_back(scale.intervals[i-1]);
        else if(i+1==int(cents.size()))kept.push_back(scale.equalPeriod.empty()?"2/1":scale.equalPeriod);
        else {
            std::ostringstream token;token.imbue(std::locale::classic());
            token<<std::fixed<<std::setprecision(17)<<cents[i];
            kept.push_back(token.str());
        }
    }
    scale.mode="scala";scale.intervals=std::move(kept);scale.equalPeriod.clear();
    scale.originalRatioIntervals.clear();scale.selectedPrimeLimit=0;
    return result;
}
std::string serializeScala(const Document &d) {
    return serializeScala(d.tuning, d.edo);
}
std::string serializeScala(const TuningScale &source, int edo) {
    if (!source.periodic()) throw std::invalid_argument("Scala export requires a repeating scale.");
    auto scale=source;
    if(scale.mode=="edo") {
        if(edo<1 || edo>maxTuningDegrees) throw std::invalid_argument("Invalid EDO divisions");
        const auto degrees=scaleCents(source,edo);
        scale.mode="scala";scale.intervals.clear();
        scale.name=source.equalPeriod.empty()?std::to_string(edo)+"-EDO":equalDivisionName(source,edo);
        for(int i=1;i<=edo;++i) {
            if (i==edo && !source.equalPeriod.empty()) {
                scale.intervals.push_back(source.equalPeriod);
                break;
            }
            std::ostringstream token;token.imbue(std::locale::classic());
            token<<std::fixed<<std::setprecision(17)<<degrees[i];
            scale.intervals.push_back(token.str());
        }
    }
    scaleCents(scale);
    if(scale.name.find('\0')!=std::string::npos) throw std::invalid_argument("Invalid scale name");
    for(auto &c:scale.name) if(c=='\r'||c=='\n') c=' ';
    auto first=scale.name.find_first_not_of(" \t");
    if(first==std::string::npos) scale.name="Centweave scale";
    else if(scale.name[first]=='!') scale.name="Centweave: "+scale.name;
    std::ostringstream text;text.imbue(std::locale::classic());
    text<<"! Exported by Centweave; intervals only (no root frequency or keyboard mapping).\n";
    text<<scale.name<<"\n"<<scale.intervals.size()<<"\n!\n";
    for(auto &token:scale.intervals) text<<token<<"\n";
    auto result=text.str();if(result.size()>1024*1024) throw std::runtime_error("Scala file exceeds 1 MiB");
    return result;
}
static std::int64_t floorDivide(std::int64_t value, std::int64_t divisor) {
    auto q = value / divisor, r = value % divisor;
    return q - (r < 0 ? 1 : 0);
}
std::optional<std::int64_t> keyboardDegree(const KeyboardMapping &m, int key) {
    const auto offset = std::int64_t(key) - m.middleKey;
    if (!m.size)
        return offset;
    const auto repeat = floorDivide(offset, m.size);
    const auto slot = std::size_t(offset - repeat * m.size);
    if (!m.degrees[slot])
        return std::nullopt;
    return std::int64_t(*m.degrees[slot]) + repeat * m.formalOctave;
}
void validateKeyboardMapping(const KeyboardMapping &m) {
    if (m.size < 0 || m.size > 4096 || m.firstKey < 0 || m.lastKey > 127 ||
        m.firstKey > m.lastKey || m.middleKey < 0 || m.middleKey > 127 || m.referenceKey < 0 ||
        m.referenceKey > 127 || !std::isfinite(m.referenceHz) || m.referenceHz < 1 ||
        m.referenceHz > 1000000 || std::abs(std::int64_t(m.formalOctave)) > 1000000 ||
        m.degrees.size() != std::size_t(m.size))
        throw std::runtime_error("Invalid Scala keyboard mapping");
    for (auto degree : m.degrees)
        if (degree && std::abs(std::int64_t(*degree)) > 1000000)
            throw std::runtime_error("Keyboard mapping degree out of range");
    if (!keyboardDegree(m, m.referenceKey))
        throw std::runtime_error("Keyboard mapping reference key is unmapped");
}
KeyboardMapping parseKeyboardMapping(const std::string &text) {
    if (text.size() > 1024 * 1024)
        throw std::runtime_error("Scala file exceeds 1 MiB");
    auto content = text;
    if (content.starts_with("\xef\xbb\xbf"))
        content.erase(0, 3);
    std::istringstream stream(content);
    std::vector<std::string> tokens;
    std::string line;
    while (std::getline(stream, line)) {
        auto comment = line.find('!');
        if (comment != std::string::npos)
            line.resize(comment);
        std::istringstream entry(line);
        std::string token;
        if (entry >> token)
            tokens.push_back(token);
    }
    if (tokens.size() < 7)
        throw std::runtime_error("Keyboard mapping header missing");
    auto integer = [](const std::string &token) {
        std::size_t used = 0;
        auto value = std::stoll(token, &used);
        if (used != token.size() || value < -1000000 || value > 1000000)
            throw std::runtime_error("Invalid keyboard mapping integer");
        return int(value);
    };
    KeyboardMapping m;
    m.size = integer(tokens[0]);
    m.firstKey = integer(tokens[1]);
    m.lastKey = integer(tokens[2]);
    m.middleKey = integer(tokens[3]);
    m.referenceKey = integer(tokens[4]);
    std::size_t used = 0;
    m.referenceHz = std::stod(tokens[5], &used);
    if (used != tokens[5].size())
        throw std::runtime_error("Invalid keyboard mapping frequency");
    m.formalOctave = integer(tokens[6]);
    if (m.size < 0 || m.size > 4096 || tokens.size() > std::size_t(m.size) + 7)
        throw std::runtime_error("Keyboard mapping size mismatch");
    m.degrees.resize(std::size_t(m.size)); // Omitted trailing entries are unmapped.
    for (std::size_t i = 7; i < tokens.size(); ++i)
        if (tokens[i] != "x" && tokens[i] != "X")
            m.degrees[i - 7] = integer(tokens[i]);
    validateKeyboardMapping(m);
    return m;
}
static double degreeCents(const std::vector<double> &values, std::int64_t degree) {
    auto size = std::int64_t(values.size() - 1);
    auto repeat = floorDivide(degree, size);
    return repeat * values.back() + values[std::size_t(degree - repeat * size)];
}
static std::optional<double> resolveMappedKey(const KeyboardMapping &m,
                                              const std::vector<double> &values, int key) {
    if (key < m.firstKey || key > m.lastKey)
        return std::nullopt;
    auto degree = keyboardDegree(m, key);
    if (!degree)
        return std::nullopt;
    auto reference = *keyboardDegree(m, m.referenceKey);
    const double cents = degreeCents(values, *degree) - degreeCents(values, reference);
    const auto hz = m.referenceHz * std::exp2(cents / 1200);
    if (!std::isfinite(hz) || hz <= 0)
        throw std::runtime_error("Keyboard mapping frequency out of range");
    return hz;
}
std::optional<double> mappedKeyHz(const TuningScale &scale, int key) {
    if (!scale.keyboardMapping)
        return std::nullopt;
    validateKeyboardMapping(*scale.keyboardMapping);
    return resolveMappedKey(*scale.keyboardMapping, scaleCents(scale), key);
}
std::vector<std::pair<int, double>> mappedKeyFrequencies(const TuningScale &scale) {
    std::vector<std::pair<int, double>> result;
    if (!scale.keyboardMapping)
        return result;
    const auto &m = *scale.keyboardMapping;
    validateKeyboardMapping(m);
    const auto values = scaleCents(scale);
    for (int key = m.firstKey; key <= m.lastKey; ++key)
        if (auto hz = resolveMappedKey(m, values, key))
            result.emplace_back(key, *hz);
    return result;
}
void importKeyboardMapping(Document &d, const std::string &text) {
    if (!d.tuning.periodic()) throw std::invalid_argument("Non-repeating pitches have no period.");
    if (d.tuning.mode == "edo" && d.tuning.equalPeriod.empty())
        throw std::runtime_error("Load a ratio scale before importing .kbm");
    auto scale = d.tuning;
    if (scale.mode=="edo") {
        // KBM addresses an explicit list of degrees. Materialize the same SCL
        // as export so its formal octave never replaces the pitch period.
        scale=parseScala(serializeScala(d));
        scale.rootCents=d.tuning.rootCents;
        scale.equalRows=d.tuning.equalRows;
    }
    scale.keyboardMapping = parseKeyboardMapping(text);
    if (mappedKeyFrequencies(scale).empty())
        throw std::runtime_error("Keyboard mapping has no playable keys");
    d.tuning = std::move(scale);
}
TuningScale justScale() {
    return {
        "just",
        "5-limit chromatic",
        {"16/15", "9/8", "6/5", "5/4", "4/3", "45/32", "3/2", "8/5", "5/3", "9/5", "15/8", "2/1"},
        -900};
}
static std::vector<double> normalizedDegrees(const TuningScale &scale, double &period) {
    auto values = scaleCents(scale);
    period = values.back();
    values.pop_back();
    for (auto &c : values)
        c -= std::floor(c / period) * period;
    std::sort(values.begin(), values.end());
    values.erase(std::unique(values.begin(),values.end()),values.end());
    return values;
}
double minimumTuningStepCents(const TuningScale &scale,int edo) {
    if (scale.mode=="edo") {
        if (edo<1 || edo>maxTuningDegrees) throw std::invalid_argument("EDO must be 1..8192");
        return scalePeriod(scale).cents/edo;
    }
    double minimum=std::numeric_limits<double>::infinity();
    const auto include=[&](double difference) {
        if (difference>1e-7)minimum=std::min(minimum,difference);
    };
    if (!scale.periodic()) {
        const auto degrees=scaleCents(scale);
        for (std::size_t i=1;i<degrees.size();++i) include(degrees[i]-degrees[i-1]);
    } else if (scale.keyboardMapping) {
        std::vector<double> cents;
        for (const auto &[key,hz]:mappedKeyFrequencies(scale))cents.push_back(hzToCents(hz,440.));
        std::ranges::sort(cents);
        for (std::size_t i=1;i<cents.size();++i)include(cents[i]-cents[i-1]);
    } else {
        double period=0.;
        const auto degrees=normalizedDegrees(scale,period);
        include(degrees.front()+period-degrees.back());
        for (std::size_t i=1;i<degrees.size();++i)include(degrees[i]-degrees[i-1]);
    }
    return std::isfinite(minimum)?minimum:100.;
}
TuningSnapGrid::TuningSnapGrid(const Document &d, const PatternPitchGrid *overrideGrid) {
    const auto &scale = overrideGrid ? overrideGrid->scale : d.tuning;
    const int edo = overrideGrid ? overrideGrid->edo : d.edo;
    if (!scale.periodic()) {
        for (double c:scaleCents(scale)) {
            const auto hz=d.referenceHz*std::exp2((scale.rootCents+c)/1200.);
            if (!std::isfinite(hz) || !(hz>0.) || (!degrees_.empty() && hz<=degrees_.back()))
                throw std::invalid_argument("Scale interval out of range");
            degrees_.push_back(hz);
        }
        return;
    }
    if (scale.keyboardMapping && scale.mode != "edo") {
        for (const auto &[key, hz] : mappedKeyFrequencies(scale)) degrees_.push_back(hz);
        if (degrees_.empty()) throw std::runtime_error("Keyboard mapping has no playable keys");
        std::sort(degrees_.begin(), degrees_.end());
        degrees_.erase(std::unique(degrees_.begin(),degrees_.end()),degrees_.end());
        return;
    }
    rootLog2_ = std::log2(d.referenceHz) + scale.rootCents / 1200.;
    if (scale.mode == "edo") {
        period_ = minimumTuningStepCents(scale,edo);
    } else {
        degrees_ = normalizedDegrees(scale, period_);
    }
}

double TuningSnapGrid::nearest(double hz) const {
    if (!std::isfinite(hz) || hz <= 0) throw std::invalid_argument("Invalid frequency");
    constexpr double tieTolerance = 1e-8;
    const double pitch = std::log2(hz);
    if (period_ == 0) {
        const auto upper = std::lower_bound(degrees_.begin(), degrees_.end(), hz);
        if (upper == degrees_.begin()) return *upper;
        if (upper == degrees_.end()) return degrees_.back();
        const double lower = *std::prev(upper);
        return 1200. * (2. * pitch - std::log2(lower) - std::log2(*upper)) <= tieTolerance
            ? lower : *upper;
    }

    const double cents = (pitch - rootLog2_) * 1200.;
    const double base = std::floor(cents / period_) * period_;
    const double position = cents - base;
    double lower = 0, upper = period_;
    if (!degrees_.empty()) {
        const auto next = std::upper_bound(degrees_.begin(), degrees_.end(), position);
        lower = next == degrees_.begin() ? degrees_.back() - period_ : *std::prev(next);
        upper = next == degrees_.end() ? degrees_.front() + period_ : *next;
    }
    const double nearest = position - lower <= upper - position + tieTolerance ? lower : upper;
    return std::exp2(rootLog2_ + (base + nearest) / 1200.);
}

int TuningSnapGrid::rowIndex(double hz) const {
    const double center=nearest(hz);
    if(period_==0.)return int(std::lower_bound(degrees_.begin(),degrees_.end(),center)-degrees_.begin());
    const double cents=(std::log2(center)-rootLog2_)*1200.;
    if(degrees_.empty())return int(std::llround(cents/period_));
    // equalRowLog2 already interpolates through the period seam and non-uniform rows.
    return int(std::llround((equalRowLog2(std::log2(center))-rootLog2_)*1200./period_*degrees_.size()));
}
double TuningSnapGrid::rowFrequency(int index) const {
    if(period_==0.)return degrees_.at(std::size_t(index));
    double cents=index*period_;
    if(!degrees_.empty()) {
        const auto repeat=floorDivide(index,int(degrees_.size()));
        cents=repeat*period_+degrees_[std::size_t(index-repeat*int(degrees_.size()))];
    }
    return std::exp2(rootLog2_+cents/1200.);
}
double tuningSnap(double hz, const Document &d, const PatternPitchGrid *overrideGrid) {
    return TuningSnapGrid(d, overrideGrid).nearest(hz);
}

std::pair<double,double> TuningSnapGrid::rowBounds(double hz) const {
    const double centerHz=nearest(hz);
    const double center=std::log2(centerHz);
    double below,above;
    if (period_==0.) {
        const auto upper=std::lower_bound(degrees_.begin(),degrees_.end(),centerHz);
        if (degrees_.size()==1) return {std::exp2(center-1./24.),std::exp2(center+1./24.)};
        below=upper==degrees_.begin()?2.*center-std::log2(*std::next(upper)):std::log2(*std::prev(upper));
        above=std::next(upper)==degrees_.end()?2.*center-below:std::log2(*std::next(upper));
    } else if (degrees_.empty()) {
        below=center-period_/1200.;
        above=center+period_/1200.;
    } else {
        // Find the center by scale degree in logarithmic space. Match across the
        // period seam too, where exp2/log2 round trips can land on either side.
        const double cents=(center-rootLog2_)*1200.;
        double base=std::floor(cents/period_)*period_;
        const auto next=std::lower_bound(degrees_.begin(),degrees_.end(),cents-base);
        const auto high=next==degrees_.end()?degrees_.begin():next;
        const auto low=next==degrees_.begin()?std::prev(degrees_.end()):std::prev(next);
        const double highBase=base+(next==degrees_.end()?period_:0.);
        const double lowBase=base-(next==degrees_.begin()?period_:0.);
        auto current=high;
        base=highBase;
        if (std::abs(lowBase+*low-cents)<std::abs(highBase+*high-cents)) {
            current=low;
            base=lowBase;
        }
        const auto prev=current==degrees_.begin()?std::prev(degrees_.end()):std::prev(current);
        const auto after=std::next(current)==degrees_.end()?degrees_.begin():std::next(current);
        below=rootLog2_+(base+*prev-(current==degrees_.begin()?period_:0.))/1200.;
        above=rootLog2_+(base+*after+(after==degrees_.begin()?period_:0.))/1200.;
    }
    return {std::exp2((below+center)*.5),std::exp2((center+above)*.5)};
}

double TuningSnapGrid::equalRowLog2(double logHz) const {
    if (degrees_.size()<2) return logHz;
    if (period_==0.) {
        const double first=std::log2(degrees_.front());
        const double step=(std::log2(degrees_.back())-first)/(degrees_.size()-1);
        const auto upper=std::upper_bound(degrees_.begin(),degrees_.end(),std::exp2(logHz));
        const auto i=std::clamp<std::ptrdiff_t>(upper-degrees_.begin()-1,0,degrees_.size()-2);
        const double left=std::log2(degrees_[i]), right=std::log2(degrees_[i+1]);
        return first+(i+(logHz-left)/(right-left))*step;
    }
    const double cents=(logHz-rootLog2_)*1200.;
    const double repeat=std::floor(cents/period_);
    const double position=cents-repeat*period_;
    const auto upper=std::upper_bound(degrees_.begin(),degrees_.end(),position);
    const auto i=std::max<std::ptrdiff_t>(0,upper-degrees_.begin()-1);
    const double next=upper==degrees_.end()?period_:*upper;
    const double fraction=(position-degrees_[i])/(next-degrees_[i]);
    return rootLog2_+(repeat+(i+fraction)/degrees_.size())*period_/1200.;
}

double TuningSnapGrid::pitchLog2AtEqualRow(double logPosition) const {
    if (degrees_.size()<2) return logPosition;
    if (period_==0.) {
        const double first=std::log2(degrees_.front());
        const double step=(std::log2(degrees_.back())-first)/(degrees_.size()-1);
        const double position=(logPosition-first)/step;
        const auto i=std::size_t(std::clamp(std::floor(position),0.,double(degrees_.size()-2)));
        return std::lerp(std::log2(degrees_[i]),std::log2(degrees_[i+1]),position-i);
    }
    const double total=(logPosition-rootLog2_)*1200./period_;
    const double repeat=std::floor(total);
    const double position=(total-repeat)*degrees_.size();
    const auto i=std::min(std::size_t(position),degrees_.size()-1);
    const double next=i+1==degrees_.size()?period_:degrees_[i+1];
    return rootLog2_+(repeat*period_+std::lerp(degrees_[i],next,position-i))/1200.;
}
std::vector<double> tuningGrid(const Document &d, double low, double high,
                               const PatternPitchGrid *overrideGrid) {
    const auto &scale = overrideGrid ? overrideGrid->scale : d.tuning;
    const int edo = overrideGrid ? overrideGrid->edo : d.edo;
    std::vector<double> grid;
    auto lo = hzToCents(low, d.referenceHz), hi = hzToCents(high, d.referenceHz);
    if (scale.mode == "edo") {
        const double root = scale.rootCents;
        const double step=minimumTuningStepCents(scale,edo);
        const auto first=std::int64_t(std::floor((lo-root)/step));
        const auto last=std::int64_t(std::ceil((hi-root)/step));
        // The display list is bounded even for thousands of steps per cent.
        // Anchor thinning to the tonic, so panning doesn't move grid lines.
        const auto stride=scale.equalPeriod.empty()?1:std::max<std::int64_t>(1,(last-first+19999)/20000);
        for (auto k=floorDivide(first,stride)*stride;k<=last;k+=stride) {
            const auto hz=d.referenceHz*std::exp2((root+double(k)*step)/1200.);
            if (hz>0. && std::isfinite(hz)) grid.push_back(hz);
        }
    } else if (!scale.periodic()) {
        for (double c:scaleCents(scale)) {
            const auto hz=d.referenceHz*std::exp2((scale.rootCents+c)/1200.);
            if (hz>=low && hz<=high) grid.push_back(hz);
        }
    } else if (scale.keyboardMapping) {
        for (auto [key, hz] : mappedKeyFrequencies(scale))
            if (hz >= low && hz <= high)
                grid.push_back(hz);
        std::sort(grid.begin(), grid.end());
        grid.erase(std::unique(grid.begin(), grid.end()), grid.end());
    } else {
        double period = 0;
        auto degrees = normalizedDegrees(scale, period);
        auto first = int(std::floor((lo - scale.rootCents) / period)) - 1;
        auto last = int(std::ceil((hi - scale.rootCents) / period)) + 1;
        for (int repeat = first; repeat <= last && grid.size() < 20000; ++repeat)
            for (auto c : degrees) {
                auto pitch = scale.rootCents + repeat * period + c;
                if (pitch >= lo && pitch <= hi)
                    grid.push_back(d.referenceHz * std::exp2(pitch / 1200));
            }
    }
    return grid;
}
static MeterPosition meterAtImpl(std::span<const Marker> markers, double beat, bool arrangementOnly) {
    MeterPosition p;
    std::vector<const Marker *> changes;
    for (const auto &m : markers)
        if (m.type == "meter" && (!arrangementOnly || m.arrangementGlobal()) && m.at.value() <= beat)
            changes.push_back(&m);
    std::stable_sort(changes.begin(), changes.end(),
                     [](auto a, auto b) { return a->at.value() < b->at.value(); });
    double origin = 0;
    for (auto m : changes) {
        double length = p.numerator * 4. / p.denominator;
        if(m->at.value() >= origin)p.bar += int(std::ceil((m->at.value() - origin) / length - 1e-9));
        origin = m->at.value();
        p.numerator = m->numerator;
        p.denominator = m->denominator;
    }
    double length = p.numerator * 4. / p.denominator;
    int offset = int(std::floor((beat - origin) / length + 1e-9));
    p.bar += offset;
    p.barStart = origin + offset * length;
    return p;
}
MeterPosition meterAt(const Document &d, double beat) {
    return meterAtImpl(d.markers, beat, true);
}
MeterPosition meterAt(std::span<const Marker> markers, double beat) {
    return meterAtImpl(markers, beat, false);
}
TuningScale modeScale(const std::string &name, int root) {
    std::vector<int> steps;
    if (name == "Major")
        steps = {2, 4, 5, 7, 9, 11, 12};
    else if (name == "Minor")
        steps = {2, 3, 5, 7, 8, 10, 12};
    else if (name == "Dorian")
        steps = {2, 3, 5, 7, 9, 10, 12};
    else if (name == "Phrygian")
        steps = {1, 3, 5, 7, 8, 10, 12};
    else if (name == "Lydian")
        steps = {2, 4, 6, 7, 9, 11, 12};
    else if (name == "Mixolydian")
        steps = {2, 4, 5, 7, 9, 10, 12};
    else if (name == "Locrian")
        steps = {1, 3, 5, 6, 8, 10, 12};
    else
        throw std::runtime_error("Unknown mode");
    TuningScale scale{"scala", name, {}, (root - 9) * 100.};
    for (auto step : steps)
        scale.intervals.push_back(std::to_string(step * 100) + ".0");
    return scale;
}
} // namespace cw
