#include "black_hole_params.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "journal_watch.h"   // journalKnownSavedGamesFolder
#include "../common/config.h"
#include "../common/elite_journal_folder.h"
#include "../common/hotkey.h"
#include "../common/log.h"

namespace edvr {
namespace {

// ---------------------------------------------------------------- physics

// One star of a system, in the journal's units (metres, seconds, suns).
struct Body {
    int id = -1;
    char parentKind = 0;     // 'N' barycentre, 'S' star, 0 none or other
    int parentId = -1;
    std::string name, type, lum;
    double mass = 0, radius = 0, rotation = 0, sma = 0, arrival = 0;
    double temp = 0;         // surface temperature, K (the journal's; 0 when not given)
};

bool isHole(const Body& b) { return b.type == "H" || b.type == "SupermassiveBlackHole"; }

// How strongly a star of this type blows a wind, an O dwarf being 1: the
// hot, massive and evolved stars blow hard, the cool dwarfs and the remnants
// hardly or not at all. Giants and supergiants (by type or by luminosity
// class I to III) three times their dwarf's.
double windOf(const Body& s) {
    const std::string& t = s.type;
    if (t.empty() || isHole(s) || t == "N" || t[0] == 'D') return 0.0;   // remnants: no wind
    double w = 0.05;
    if (t[0] == 'W') w = 1.2;                    // Wolf-Rayet
    else if (t[0] == 'O') w = 1.0;
    else if (t[0] == 'B') w = 0.6;
    else if (t[0] == 'A' || t == "AeBe") w = 0.2;
    else if (t[0] == 'F') w = 0.1;
    const bool giant = t.find("Giant") != std::string::npos;
    const std::string& l = s.lum;
    const bool bright = !l.empty() && l[0] == 'I' && l.rfind("IV", 0) != 0;   // I, Ia, Iab, Ib, II, III
    return giant || bright ? 3.0 * w : w;
}

// A star's surface temperature, K: the journal's, else a typical one for its
// spectral type (the presets give none).
double surfaceOf(const Body& s) {
    if (s.temp > 0) return s.temp;
    const std::string& t = s.type;
    if (t.empty()) return 0.0;
    if (t[0] == 'W') return 50000.0;   // Wolf-Rayet
    switch (t[0]) {
    case 'O': return 35000.0;
    case 'B': return 18000.0;
    case 'A': return t == "AeBe" ? 10000.0 : 8500.0;
    case 'F': return 6800.0;
    case 'G': return 5600.0;
    case 'K': return 4500.0;
    case 'M': return t.find("Super") != std::string::npos ? 3500.0 : 3200.0;
    case 'L': return 2000.0;
    case 'T': return 1200.0;
    case 'Y': return 1000.0;
    case 'C': return 3000.0;           // carbon stars
    case 'S': return 3200.0;           // S and MS
    case 'D': return 15000.0;          // white dwarfs
    default: return 5000.0;            // T Tauri and the rest
    }
}

// The disk's axis, one of its own for each hole and the same at every visit:
// a direction spread evenly over the sphere, drawn from the hole's name.
void axisOf(const std::string& name, float out[3]) {
    uint64_t h = 1469598103934665603ull;   // FNV-1a
    for (unsigned char c : name) { h ^= c; h *= 1099511628211ull; }
    const double u1 = double(h >> 40) / double(1ull << 24), u2 = double((h >> 16) & 0xFFFFFFull) / double(1ull << 24);
    const double z = 2.0 * u1 - 1.0, s = std::sqrt(std::max(0.0, 1.0 - z * z)), ph = 6.283185307 * u2;
    out[0] = float(s * std::cos(ph)); out[1] = float(z); out[2] = float(s * std::sin(ph));
}

// Eggleton (1983): the Roche lobe's radius over the separation, q = the
// star's mass over the hole's.
double rocheFraction(double q) {
    const double q3 = std::cbrt(q), q23 = q3 * q3;
    return 0.49 * q23 / (0.6 * q23 + std::log(1.0 + q3));
}

// Kerr: the innermost stable circular orbit, prograde, in units of M.
double iscoM(double a) {
    const double z1 = 1.0 + std::cbrt(1.0 - a * a) * (std::cbrt(1.0 + a) + std::cbrt(1.0 - a));
    const double z2 = std::sqrt(3.0 * a * a + z1 * z1);
    return 3.0 + z2 - std::sqrt((3.0 - z1) * (3.0 + z1 + 2.0 * z2));
}

// The spin a* of a hole whose horizon turns once in `period` seconds:
// Omega_H = a / (2 M r+), r+ = M (1 + sqrt(1 - a^2)), solved for a with
// y = Omega_H M (GM/c^3 = 4.925e-6 s a sun): a = 4y / (1 + 4y^2).
double spinOf(double massSun, double period) {
    if (period <= 0 || massSun <= 0) return 0.0;
    const double y = 6.283185307 / period * massSun * 4.925491e-6;
    if (y >= 0.5) return 0.998;
    return std::min(0.998, 4.0 * y / (1.0 + 4.0 * y * y));
}

struct Derived {
    BlackHoleLook look;
    std::string text;
    Body hole;               // the hole it was derived for (the journal's: the real-data table looks it up by name)
};

constexpr double kLs = 299792458.0;
constexpr double kSun = 6.957e8;   // solar radius, metres

// The look of hole `h` among `stars`; `spinGiven` >= 0 overrides the rotation period.
// `levelFromEdd`: the disk's brightness and size follow `eddGiven` rather than
// the feeding (a transient caught in an outburst of a chosen strength).
Derived derive(const Body& h, const std::vector<Body>& stars, double spinGiven, double eddGiven, const char* source,
               bool levelFromEdd = false) {
    const double a = spinGiven >= 0 ? spinGiven : spinOf(h.mass, h.rotation);
    const double rin = std::max(1.6, iscoM(a) / 2.0);   // rs = 2M; the tracer's orbits need r > 1.5
    // The feeding: the strongest of the stars it shares an orbit with.
    double best = 0, bestSep = 0, bestFill = 0;
    const Body* feeder = nullptr;
    bool overflow = false;
    for (const Body& s : stars) {
        if (s.id == h.id || isHole(s) || s.mass <= 0) continue;
        double sep = 0;
        if (h.parentKind == 'N' && s.parentKind == 'N' && s.parentId == h.parentId) sep = s.sma + h.sma;
        else if (h.parentKind == 'S' && h.parentId == s.id) sep = h.sma;
        else if (s.parentKind == 'S' && s.parentId == h.id) sep = s.sma;
        if (sep <= 0) continue;
        double m = windOf(s) * std::pow(100.0 * kLs / sep, 2.0);   // ~1 for an O dwarf 100 light-seconds away
        const double fill = s.radius / (rocheFraction(s.mass / h.mass) * sep);
        const bool over = fill >= 0.9 && windOf(s) > 0;
        if (over) m = std::max(m, 30.0 * fill);   // the stream through L1 outfeeds any wind
        if (m > best) { best = m; bestSep = sep; bestFill = fill; feeder = &s; overflow = over; }
    }
    double level = best > 0 ? std::clamp(1.0 + 0.25 * std::log10(best), 0.0, 1.75) : 0.0;
    const bool super = h.type == "SupermassiveBlackHole" || h.mass > 1e5;
    if (super) level = std::max(level, 0.3);   // the crowded centre's winds feed it whatever the catalogue lists
    if (levelFromEdd && eddGiven > 0 && !super) level = std::clamp(1.0 + 0.25 * std::log10(eddGiven / 0.1), 0.0, 1.75);
    Derived d;
    d.hole = h;
    BlackHoleLook& k = d.look;
    k.valid = true;
    k.gain = level > 0.05 ? float(0.8 * level) : 0.04f;
    k.rin = float(rin);
    k.rout = float(overflow && !levelFromEdd ? 18.0 : std::clamp(8.0 + 6.0 * level, 8.0, 18.0));
    k.rout = std::max(k.rout, k.rin * 2.5f);
    k.hue = float(std::clamp(std::pow(10.0 / std::max(h.mass, 0.1), 0.125) * std::pow(std::max(level, 0.05), 0.25), 0.45, 1.6));
    k.halo = float(0.05 * std::clamp(0.3 + 0.7 * level, 0.3, 1.5));
    // The inner edge's temperature, from the thin disk's peak (Shakura and
    // Sunyaev): ~4.4e7 K (M / sun)^-1/4 (accretion / Eddington)^1/4. A fed
    // stellar hole is millions of kelvin, so a pale blue-white; a quiet giant
    // one (Sagittarius A* takes a hundred-millionth of its Eddington rate)
    // thousands, so white to yellow, its outer disk orange.
    double edd = eddGiven;
    if (edd < 0) {
        edd = super ? 1e-6 * std::pow(10.0, 4.0 * (level - 0.3)) : 0.1 * std::pow(10.0, 4.0 * (level - 1.0));
        edd = std::clamp(edd, 1e-9, super ? 1e-3 : 1.0);
    }
    k.tIn = float(4.4e7 * std::pow(std::max(h.mass, 0.1), -0.25) * std::pow(edd, 0.25));
    // The outer disk, lit by the feeding star and made of its gas, takes that
    // star's colour (the inner disk, millions of kelvin, stays blue-white).
    k.donorT = feeder ? float(surfaceOf(*feeder)) : 0.0f;
    // The gas's pace. Its orbits are the same for every hole measured in its
    // radius, so a turn takes a time in proportion to the mass: milliseconds
    // for a stellar hole (a blur), half an hour at Sagittarius A*. Compressed
    // to the fourth root, so the order holds and both stay watchable: the
    // inner edge of a 10-sun hole turns once in 4 s, the game's Sagittarius A*
    // in a minute, M87* in ten.
    const double turn = std::min(4.0 * std::pow(std::max(h.mass, 0.1) / 10.0, 0.25), 600.0);
    k.clock = float(4.0 / turn);
    axisOf(h.name, k.axis);
    k.holeRadius = float(h.radius > 0 ? h.radius : 2953.25 * h.mass);   // the journal's, else the Schwarzschild radius
    // The jets: the spin's energy drawn out by the disk's magnetic field
    // (Blandford-Znajek), so the spin squared, plus a floor for the disk's own
    // wind-driven outflow; and only while fed. A stellar hole launches them
    // from a few hundredths of Eddington up; a giant one in its quiet, hot
    // flow (M87*), but not starved as Sagittarius A* is.
    const double feed = super ? std::clamp(1.0 + 0.5 * std::log10(edd / 1e-6), 0.0, 1.0)
                              : std::clamp(1.0 + 0.2 * std::log10(edd / 0.01), 0.0, 1.2);
    k.jet = float((0.25 + 0.75 * a * a) * feed);
    // The corona: hot, thin gas over the disk. A giant hole's quiet flow is
    // nearly all of it; a fed stellar one shows a glow over its disk.
    k.corona = float(super ? 0.5 : (level > 0.05 ? 0.15 + 0.25 * level : 0.03));
    char buf[860];
    std::snprintf(buf, sizeof(buf),
        "%s: %s, %.4g suns, spin a* %.3f (innermost orbit %.2f rs); feeding %s%s%s%s, separation %.0f light-seconds, "
        "Roche lobe filled %.0f%%%s, its surface %.0f K; accretion %.2g of Eddington, inner edge %.0f K; disk gain %.2f, %.2f to %.1f rs, halo %.3f, "
        "jets %.2f, corona %.2f; inner edge turns in %.1f s, axis (%.2f, %.2f, %.2f)",
        source, h.name.c_str(), h.mass, a, rin,
        feeder ? feeder->name.c_str() : "nothing (no star shares its orbit)",
        feeder ? " (" : "", feeder ? feeder->type.c_str() : "", feeder ? ")" : "",
        bestSep / kLs, bestFill * 100.0, overflow ? ", overflowing" : (feeder ? ", wind-fed" : ""), double(k.donorT),
        edd, double(k.tIn), k.gain, k.rin, k.rout, k.halo, k.jet, k.corona, 4.0 / double(k.clock),
        double(k.axis[0]), double(k.axis[1]), double(k.axis[2]));
    d.text = buf;
    return d;
}

// ---------------------------------------------------------------- presets

Body star(int id, const char* name, const char* type, const char* lum, double mass, double radiusSun,
          char parentKind, int parentId, double smaAu) {
    Body b;
    b.id = id; b.name = name; b.type = type; b.lum = lum; b.mass = mass; b.radius = radiusSun * kSun;
    b.parentKind = parentKind; b.parentId = parentId; b.sma = smaAu * 1.495978707e11;
    return b;
}

struct Preset {
    const char* title;
    double spin;              // < 0: from the hole's rotation period
    double edd;               // accretion over the Eddington rate; < 0: from the feeding
    std::vector<Body> stars;  // the hole first
};

// Real holes, from the literature (masses, spins and orbits rounded), and the
// game's own, as EDSM publishes their Scan values.
const std::vector<Preset>& presets() {
    static const std::vector<Preset> p = [] {
        std::vector<Preset> v;
        auto hole = [](const char* name, const char* type, double mass, double rotation, char pk, int pid, double smaAu) {
            Body b = star(0, name, type, "VII", mass, 0, pk, pid, smaAu);
            b.rotation = rotation;
            return b;
        };
        v.push_back({"preset Cygnus X-1 (real): an O supergiant's wind, nearly filling its lobe", 0.95, 0.02,
                     {hole("Cygnus X-1", "H", 21.2, 0, 'N', 9, 0.13), star(1, "HDE 226868", "O", "Iab", 40.6, 20.0, 'N', 9, 0.07)}});
        v.push_back({"preset GRS 1915+105 (real): a K giant overflowing its lobe", 0.98, 0.7,
                     {hole("GRS 1915+105", "H", 12.4, 0, 'N', 9, 0.02), star(1, "V1487 Aql", "K_OrangeGiant", "III", 0.5, 16.5, 'N', 9, 0.46)}});
        v.push_back({"preset V404 Cygni (real): a K subgiant overflowing its lobe", 0.5, 0.1,
                     {hole("V404 Cygni", "H", 9.0, 0, 'N', 9, 0.011), star(1, "V404 Cyg", "K", "IV", 0.7, 6.0, 'N', 9, 0.134)}});
        v.push_back({"preset Sagittarius A* (real): the galaxy's centre, fed thinly by the cluster's winds", 0.9, 1e-8,
                     {hole("Sagittarius A*", "SupermassiveBlackHole", 4.3e6, 0, 0, -1, 0)}});
        v.push_back({"preset M87* (real, another galaxy): the first imaged shadow", 0.9, 1e-5,
                     {hole("M87*", "SupermassiveBlackHole", 6.5e9, 0, 0, -1, 0)}});
        v.push_back({"preset Sagittarius A* (the game's, EDSM)", -1, -1,
                     {hole("Sagittarius A*", "SupermassiveBlackHole", 516608, 0.003494990 * 86400, 'N', 0, 0.00348),
                      star(2, "Source 2", "B", "V", 15, 5.4059, 'N', 0, 119.997)}});
        v.push_back({"preset V404 Cygni (the game's, EDSM)", -1, -1,
                     {hole("GS 2023+338", "H", 153.13, 9.544676e-7 * 86400, 'N', 0, 0.0594),
                      star(1, "V404 Cygni", "K_OrangeGiant", "IV", 0.7617, 0.888, 'N', 0, 11.9406)}});
        v.push_back({"preset V4641 Sagittarii (the game's, EDSM)", -1, -1,
                     {hole("SAX J1819.3-2525", "H", 7.0, 1.306678e-6 * 86400, 'N', 0, 0.5107),
                      star(1, "V4641 Sagittarii", "B_BlueWhiteSuperGiant", "II", 7.3047, 11.734, 'N', 0, 0.4894)}});
        v.push_back({"preset an isolated hole, nothing to feed it", 0.0, 1e-9,
                     {hole("isolated hole", "H", 10.0, 0, 0, -1, 0)}});
        return v;
    }();
    return p;
}

// ---------------------------------------------------------------- real data

// The game's real holes, as the literature measures them. The game names
// them (the journal's BodyName, then its system), and its values are mostly
// a 7- or 8-sun placeholder and a companion placed anywhere (V404 Cygni: 153
// suns, its K star 12 au out where the real one is at 0.13 and overflowing).
// Masses, donors, mass ratios and periods from BlackCAT (Corral-Santana et
// al. 2016, table 5); spins from McClintock et al. (2014, table 1), the
// unmeasured ones kept from the game's rotation period; Cygnus X-1 from
// Miller-Jones et al. (2021), GRS 1915+105 from Reid et al. (2014), Swift
// J1753.5-0127 from the 2025 dynamical mass (8.8 suns).
//
// The transients sleep for decades between outbursts and are nearly dark
// then: they are shown in a moderate outburst (3% of Eddington), not their
// peak. Cygnus X-1 and GRS 1915+105 shine all the time and keep their own
// rates, Sagittarius A* its starved one.
struct Real {
    const char* game;          // the hole's BodyName in the game
    const char* title;
    double spin;               // < 0: unmeasured, the game's rotation period
    double edd;
    bool transient;            // the disk follows edd (an outburst), not the feeding
    std::vector<Body> stars;   // the hole first
};

constexpr double kOutburst = 0.03;

// A hole of `m1` suns and its Roche-lobe-filling donor of `m2`, `hours` apart
// in orbit (Kepler gives the separation).
std::vector<Body> lmxb(const char* hole, double m1, const char* donor, const char* type, const char* lum, double m2, double hours) {
    const double p = hours * 3600.0;
    const double sep = std::cbrt(1.32712440018e20 * (m1 + m2) * p * p / (4.0 * 9.8696044011));
    Body h = star(0, hole, "H", "VII", m1, 0, 'N', 9, 0);
    Body d = star(1, donor, type, lum, m2, 0, 'N', 9, sep / 1.495978707e11);
    d.radius = rocheFraction(m2 / m1) * sep;
    return {h, d};
}

const std::vector<Real>& reals() {
    static const std::vector<Real> r = [] {
        std::vector<Real> v;
        Body sgr = star(0, "Sagittarius A*", "SupermassiveBlackHole", "VII", 4.3e6, 0, 0, -1, 0);
        v.push_back({"Sagittarius A*", "real data: Sagittarius A*, the galaxy's centre, fed thinly", 0.9, 1e-8, false, {sgr}});
        v.push_back({"Cygni X-1", "real data: Cygnus X-1, an O supergiant's wind", 0.95, 0.02, false,
                     {star(0, "Cygni X-1", "H", "VII", 21.2, 0, 'N', 9, 0), star(1, "HDE 226868", "O", "Iab", 40.6, 20.0, 'N', 9, 0.244)}});   // 5.6 days
        v.push_back({"GRS 1915+105", "real data: GRS 1915+105, a K giant overflowing, in outburst since 1992", 0.98, 0.7, false,
                     lmxb("GRS 1915+105", 12.4, "V1487 Aql", "K_OrangeGiant", "III", 0.52, 812.0)});
        v.push_back({"GS 2023+338", "real data: V404 Cygni, in a moderate outburst", -1, kOutburst, true,
                     lmxb("GS 2023+338", 9.0, "V404 Cyg", "K_OrangeGiant", "III", 0.54, 155.311)});
        v.push_back({"SAX J1819.3-2525", "real data: V4641 Sagittarii, in a moderate outburst", -1, kOutburst, true,
                     lmxb("SAX J1819.3-2525", 6.4, "V4641 Sgr", "B", "III", 4.26, 67.615)});
        v.push_back({"N Mon 1975", "real data: A0620-00 (V616 Monocerotis), in a moderate outburst", 0.12, kOutburst, true,
                     lmxb("N Mon 1975", 6.6, "V616 Mon", "K", "V", 0.49, 7.752)});
        v.push_back({"GRO J1655-40", "real data: GRO J1655-40 (V1033 Scorpii), in a moderate outburst", 0.70, kOutburst, true,
                     lmxb("GRO J1655-40", 6.0, "V1033 Sco", "F", "IV", 2.52, 62.92)});
        v.push_back({"GRS 1124-684", "real data: GRS 1124-683 (GU Muscae), in a moderate outburst", -1, kOutburst, true,
                     lmxb("GRS 1124-684", 5.7, "GU Mus", "K", "V", 0.74, 10.383)});
        v.push_back({"XTE J1550-564", "real data: XTE J1550-564 (V381 Normae), in a moderate outburst", 0.34, kOutburst, true,
                     lmxb("XTE J1550-564", 9.1, "V381 Nor", "K", "IV", 0.27, 37.009)});
        v.push_back({"GRS 1009-45", "real data: GRS 1009-45 (MM Velorum; at least 4.4 suns), in a moderate outburst", -1, kOutburst, true,
                     lmxb("GRS 1009-45", 4.4, "MM Vel", "K", "V", 0.62, 6.845)});
        v.push_back({"GS 2000+25", "real data: GS 2000+25 (QZ Vulpeculae), in a moderate outburst", -1, kOutburst, true,
                     lmxb("GS 2000+25", 7.2, "QZ Vul", "K", "V", 0.29, 8.258)});
        v.push_back({"Swift J1753.5-0127", "real data: Swift J1753.5-0127, in a moderate outburst", -1, kOutburst, true,
                     lmxb("Swift J1753.5-0127", 8.8, "Swift J1753.5-0127 donor", "M", "V", 0.20, 3.23)});
        return v;
    }();
    return r;
}

// The journal's look, or the literature's when the hole is a real one (and
// experimental.black_hole_real_data allows it).
Derived withReal(const Derived& journal, bool enabled) {
    if (!enabled || !journal.look.valid) return journal;
    for (const Real& e : reals()) {
        if (_stricmp(e.game, journal.hole.name.c_str()) != 0) continue;
        std::vector<Body> stars = e.stars;
        stars[0].rotation = journal.hole.rotation;   // an unmeasured spin stays the game's
        std::string title = std::string(e.title) + (e.spin < 0 ? " (spin unmeasured: the game's)" : "") + "; the game had";
        char game[96];
        std::snprintf(game, sizeof(game), " %.4g suns", journal.hole.mass);
        title += game;
        Derived d = derive(stars[0], stars, e.spin, e.edd, title.c_str(), e.transient);
        d.look.holeRadius = journal.look.holeRadius;   // the hole on screen is still the game's
        return d;
    }
    return journal;
}

// ---------------------------------------------------------------- journal

// The value after "key": in one journal line, as text (quotes removed) or a number.
bool field(const std::string& line, const char* key, std::string* text, double* num) {
    std::string k = std::string("\"") + key + "\":";
    size_t at = line.find(k);
    if (at == std::string::npos) return false;
    at += k.size();
    while (at < line.size() && line[at] == ' ') ++at;
    if (at >= line.size()) return false;
    if (line[at] == '"') {
        const size_t end = line.find('"', at + 1);
        if (end == std::string::npos) return false;
        if (text) *text = line.substr(at + 1, end - at - 1);
        return true;
    }
    char* stop = nullptr;
    const double v = std::strtod(line.c_str() + at, &stop);
    if (stop == line.c_str() + at) return false;
    if (num) *num = v;
    if (text) *text = line.substr(at, size_t(stop - (line.c_str() + at)));
    return true;
}

bool parseScan(const std::string& line, uint64_t* system, Body* b) {
    std::string type, s;
    double v = 0;
    if (!field(line, "StarType", &type, nullptr)) return false;
    if (!field(line, "SystemAddress", &s, nullptr)) return false;
    *system = std::strtoull(s.c_str(), nullptr, 10);
    b->type = type;
    field(line, "BodyName", &b->name, nullptr);
    field(line, "Luminosity", &b->lum, nullptr);
    if (field(line, "BodyID", nullptr, &v)) b->id = int(v);
    field(line, "StellarMass", nullptr, &b->mass);
    field(line, "Radius", nullptr, &b->radius);
    field(line, "RotationPeriod", nullptr, &b->rotation);
    field(line, "SemiMajorAxis", nullptr, &b->sma);
    field(line, "DistanceFromArrivalLS", nullptr, &b->arrival);
    field(line, "SurfaceTemperature", nullptr, &b->temp);
    // Written "Parents":[ {"Null":1}, {"Null":0} ], with a space after the bracket.
    size_t p = line.find("\"Parents\":[");
    if (p != std::string::npos) {
        p += 11;
        while (p < line.size() && line[p] == ' ') ++p;
        if (p + 1 >= line.size() || line[p] != '{' || line[p + 1] != '"') p = std::string::npos;
    }
    if (p != std::string::npos) {
        const size_t k = p + 2;
        const size_t q = line.find('"', k);
        if (q != std::string::npos && q + 2 < line.size()) {
            const std::string kind = line.substr(k, q - k);
            b->parentKind = kind == "Null" ? 'N' : kind == "Star" ? 'S' : 0;
            b->parentId = std::atoi(line.c_str() + q + 2);
        }
    }
    return b->id >= 0;
}

bool isArrival(const std::string& line, uint64_t* system) {
    if (line.find("\"event\":\"FSDJump\"") == std::string::npos && line.find("\"event\":\"Location\"") == std::string::npos &&
        line.find("\"event\":\"CarrierJump\"") == std::string::npos)
        return false;
    std::string s;
    if (!field(line, "SystemAddress", &s, nullptr)) return false;
    *system = std::strtoull(s.c_str(), nullptr, 10);
    return true;
}

bool readAll(const std::wstring& path, uint64_t from, std::string& out, uint64_t* size) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    bool ok = GetFileSizeEx(h, &sz) != 0;
    if (ok) {
        *size = uint64_t(sz.QuadPart);
        if (*size < from) from = 0;   // a new file under the old name
        const uint64_t n = std::min<uint64_t>(*size - from, 64ull << 20);
        LARGE_INTEGER pos;
        pos.QuadPart = LONGLONG(from);
        out.resize(size_t(n));
        DWORD got = 0;
        ok = SetFilePointerEx(h, pos, nullptr, FILE_BEGIN) && (n == 0 || (ReadFile(h, out.data(), DWORD(n), &got, nullptr) && got == n));
        // Keep whole lines only: the rest is read next time.
        const size_t last = out.rfind('\n');
        out.resize(last == std::string::npos ? 0 : last + 1);
        *size = from + out.size();
    }
    CloseHandle(h);
    return ok;
}

template <class F> void eachLine(const std::string& text, F f) {
    size_t at = 0;
    while (at < text.size()) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        f(text.substr(at, end - at));
        at = end + 1;
    }
}

struct Published {
    Derived look;
    bool have = false;
    uint32_t revision = 0;
};

struct Worker {
    std::mutex lock;
    Published out;
    std::atomic<bool> stop{false};
    std::atomic<int> supercruise{-1};   // Status.json's flag: 1 in supercruise, 0 not, -1 unknown
};
Worker* g_worker = nullptr;   // never freed: a worker still finishing after shutdown has nothing to fault on

void run(Worker* w, std::wstring dir) {
    std::map<uint64_t, std::map<int, Body>> systems;   // stars only
    uint64_t current = 0;
    std::wstring liveFile;
    uint64_t liveSize = 0;
    std::string lastText;
    auto feed = [&](const std::string& text) {
        eachLine(text, [&](const std::string& line) {
            uint64_t sys = 0;
            if (isArrival(line, &sys)) { current = sys; return; }
            if (line.find("\"event\":\"Scan\"") == std::string::npos) return;
            Body b;
            if (parseScan(line, &sys, &b)) systems[sys][b.id] = b;
        });
    };
    // The history, oldest first: the newest 400 journals.
    {
        std::vector<std::pair<uint64_t, std::wstring>> files;
        WIN32_FIND_DATAW fd{};
        HANDLE f = FindFirstFileW((dir + L"\\Journal.*.log").c_str(), &fd);
        if (f != INVALID_HANDLE_VALUE) {
            do {
                const uint64_t t = (uint64_t(fd.ftLastWriteTime.dwHighDateTime) << 32) | fd.ftLastWriteTime.dwLowDateTime;
                files.push_back({t, dir + L"\\" + fd.cFileName});
            } while (FindNextFileW(f, &fd));
            FindClose(f);
        }
        std::sort(files.begin(), files.end());
        if (files.size() > 400) files.erase(files.begin(), files.end() - 400);
        for (auto& file : files) {
            if (w->stop.load()) return;
            std::string text;
            uint64_t size = 0;
            if (readAll(file.second, 0, text, &size)) feed(text);
            liveFile = file.second;
            liveSize = size;
        }
    }
    while (!w->stop.load()) {
        // Follow the newest journal.
        WIN32_FIND_DATAW fd{};
        HANDLE f = FindFirstFileW((dir + L"\\Journal.*.log").c_str(), &fd);
        if (f != INVALID_HANDLE_VALUE) {
            uint64_t bestT = 0;
            std::wstring best;
            do {
                const uint64_t t = (uint64_t(fd.ftLastWriteTime.dwHighDateTime) << 32) | fd.ftLastWriteTime.dwLowDateTime;
                if (t >= bestT) { bestT = t; best = dir + L"\\" + fd.cFileName; }
            } while (FindNextFileW(f, &fd));
            FindClose(f);
            if (!best.empty() && best != liveFile) { liveFile = best; liveSize = 0; }
        }
        std::string text;
        uint64_t size = liveSize;
        if (!liveFile.empty() && readAll(liveFile, liveSize, text, &size)) { feed(text); liveSize = size; }
        // Which hole: the one Status.json names when the commander is near it, else the nearest to arrival.
        std::string status, nearBody;
        uint64_t ssize = 0;
        double flags = -1;
        if (readAll(dir + L"\\Status.json", 0, status, &ssize)) {
            field(status, "BodyName", &nearBody, nullptr);
            if (!field(status, "Flags", nullptr, &flags)) flags = -1;
        }
        // Flags bit 4 (0x10): supercruise.
        w->supercruise.store(flags < 0 ? -1 : ((uint64_t(flags) & 0x10) ? 1 : 0));
        Derived d;
        bool have = false;
        auto it = systems.find(current);
        if (it != systems.end()) {
            std::vector<Body> stars;
            const Body* hole = nullptr;
            for (auto& kv : it->second) stars.push_back(kv.second);
            for (const Body& b : stars) {
                if (!isHole(b)) continue;
                if (!nearBody.empty() && b.name == nearBody) { hole = &b; break; }
                if (!hole || b.arrival < hole->arrival) hole = &b;
            }
            if (hole) { d = derive(*hole, stars, -1, -1, "journal"); have = true; }
        }
        if (!have) d.text = "journal: no scanned black hole in this system";
        if (d.text != lastText) {
            lastText = d.text;
            std::lock_guard<std::mutex> g(w->lock);
            w->out.look = d;
            w->out.have = have;
            ++w->out.revision;
        }
        for (int i = 0; i < 20 && !w->stop.load(); ++i) Sleep(100);
    }
}

// ---------------------------------------------------------------- render thread

struct Tick {
    bool started = false, failed = false;
    Hotkey key;
    std::string keyText;
    uint32_t keyGen = ~0u;
    int preset = -1;            // -1 the journal
    uint32_t taken = 0;         // the worker revision last taken
    Derived journal;            // its newest, the real data put in where known
    Derived journalRaw;         // as the worker gave it
    bool journalHave = false;
    int real = -1;              // experimental.black_hole_real_data as last read (-1 not yet)
    BlackHoleLook look;
    uint32_t revision = 0;
    float fog = 1.0f;           // eased toward 0.2 in supercruise, 1 out of it
    ULONGLONG fogAt = 0;
    int supercruise = -2;       // last logged
} tick;

void apply(const Derived* d, const char* why) {
    BlackHoleLook next = d && d->look.valid ? d->look : BlackHoleLook{};
    next.revision = ++tick.revision;
    tick.look = next;
    Log::get().note("black hole look (%s): %s.", why, d ? d->text.c_str() : "built-in values");
}

}  // namespace

const BlackHoleLook& blackHoleLookTick() {
    Config& cfg = Config::get();
    if (cfg.generation() != tick.keyGen) {
        tick.keyGen = cfg.generation();
        const std::string text = cfg.getString("experimental.black_hole_preset_key", "");
        if (text != tick.keyText) {
            tick.keyText = text;
            tick.key.setBinding(text.c_str());
            Log::get().note("black hole: preset key %s%s (experimental.black_hole_preset_key): each press steps to the next "
                            "known hole, then back to the journal's.", text.empty() ? "(none)" : text.c_str(), tick.key.bound() ? "" : " binds nothing");
        }
        const int real = cfg.getBool("experimental.black_hole_real_data", true) ? 1 : 0;
        if (real != tick.real) {
            const bool first = tick.real < 0;
            tick.real = real;
            Log::get().note("black hole: real data %s (experimental.black_hole_real_data): the game's real holes take %s values.",
                            real ? "on" : "off", real ? "the literature's" : "the game's");
            if (!first && tick.journalHave) {
                tick.journal = withReal(tick.journalRaw, real != 0);
                if (tick.preset < 0) apply(&tick.journal, "journal");
            }
        }
    }
    if (!tick.started) {
        tick.started = true;
        wchar_t profile[MAX_PATH] = {};
        const DWORD n = GetEnvironmentVariableW(L"USERPROFILE", profile, MAX_PATH);
        const std::wstring user = (n == 0 || n >= MAX_PATH) ? std::wstring() : std::wstring(profile, n);
        std::wstring dir;
        const std::string set = cfg.getString("d3d11.journal_dir", "");
        if (!set.empty()) dir.assign(set.begin(), set.end());
        else dir = eliteJournalFolder(std::wstring(), journalKnownSavedGamesFolder(), user);
        if (dir.empty()) {
            tick.failed = true;
            Log::get().note("black hole: no journal folder, so the disk keeps its built-in look (presets still work).");
        } else {
            if (g_worker) g_worker->stop.store(true);   // an earlier one, if any, leaves on its own
            g_worker = new Worker();
            std::thread(run, g_worker, dir).detach();
        }
    }
    if (g_worker && !tick.failed) {
        std::unique_lock<std::mutex> g(g_worker->lock, std::try_to_lock);
        if (g.owns_lock() && g_worker->out.revision != tick.taken) {
            tick.taken = g_worker->out.revision;
            tick.journalRaw = g_worker->out.look;
            tick.journal = withReal(tick.journalRaw, tick.real != 0);
            tick.journalHave = g_worker->out.have;
            g.unlock();
            if (tick.preset < 0) apply(tick.journalHave ? &tick.journal : nullptr, tick.journalHave ? "journal" : tick.journal.text.c_str());
        }
    }
    if (tick.key.pressed()) {
        const int count = int(presets().size());
        tick.preset = tick.preset + 1 >= count ? -1 : tick.preset + 1;
        if (tick.preset < 0) {
            apply(tick.journalHave ? &tick.journal : nullptr, "back to the journal");
        } else {
            const Preset& p = presets()[size_t(tick.preset)];
            Derived d = derive(p.stars[0], p.stars, p.spin, p.edd, p.title);
            d.look.holeRadius = tick.journalHave ? tick.journal.look.holeRadius : 0.0f;   // the hole on screen is still the game's
            apply(&d, "key");
        }
    }
    // The corona thickens once out of supercruise, over a second and a half.
    const int sc = g_worker ? g_worker->supercruise.load() : -1;
    if (sc != tick.supercruise) {
        tick.supercruise = sc;
        Log::get().note("black hole: %s, so the hot gas around the disk is %s.",
                        sc == 1 ? "supercruise" : (sc == 0 ? "normal flight" : "flight state unknown (no Status.json)"),
                        sc == 1 ? "thinned to a fifth" : "drawn whole");
    }
    const ULONGLONG now = GetTickCount64();
    const float dt = tick.fogAt ? std::min(float(now - tick.fogAt) / 1000.0f, 1.0f) : 1.0f;
    tick.fogAt = now;
    const float target = sc == 1 ? 0.2f : 1.0f;
    tick.fog += (target - tick.fog) * std::min(dt / 1.5f, 1.0f);
    tick.look.fog = tick.fog;
    // How much of the outer disk takes the feeding star's colour (0 none, 1 all of it).
    tick.look.donorTint = std::clamp(cfg.getFloat("experimental.black_hole_donor_tint", 0.6f), 0.0f, 1.0f);
    return tick.look;
}

void blackHoleLookShutdown() {
    if (g_worker) g_worker->stop.store(true);
    tick = Tick{};
}

}  // namespace edvr
