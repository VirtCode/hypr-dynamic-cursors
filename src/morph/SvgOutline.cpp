#include "SvgOutline.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <numbers>
#include <optional>
#include <sstream>

using namespace Hyprutils::Math;

namespace {

struct SPoint {
    double x = 0, y = 0;

    SPoint operator+(const SPoint& o) const {
        return {x + o.x, y + o.y};
    }
    SPoint operator-(const SPoint& o) const {
        return {x - o.x, y - o.y};
    }
    SPoint operator*(double s) const {
        return {x * s, y * s};
    }
};

class CPathParser {
  public:
    explicit CPathParser(const std::string& d) : m_d(d) {}

    std::vector<std::vector<SPoint>> parse() {
        char cmd = 0;
        while (true) {
            skipWs();
            if (m_pos >= m_d.size())
                break;

            if (isCommand(m_d[m_pos]))
                cmd = m_d[m_pos++];

            // what kind of curve the *previous* command was, for S/T reflection
            const Prev prev = m_prev;
            m_prev          = Prev::OTHER;

            switch (cmd) {
                case 'M':
                case 'm': {
                    auto p = readPoint();
                    if (!p)
                        return finish();
                    if (cmd == 'm')
                        *p = *p + m_current;
                    if (m_path.size() > 2)
                        m_paths.push_back(m_path);
                    m_current = *p;
                    m_start   = *p;
                    m_path.clear();
                    m_path.push_back(*p);
                    // subsequent pairs after M are implicit L
                    cmd = (cmd == 'm') ? 'l' : 'L';
                    break;
                }
                case 'L':
                case 'l': {
                    auto p = readPoint();
                    if (!p)
                        return finish();
                    if (cmd == 'l')
                        *p = *p + m_current;
                    m_current = *p;
                    m_path.push_back(*p);
                    break;
                }
                case 'H':
                case 'h': {
                    auto v = readNumber();
                    if (!v)
                        return finish();
                    m_current.x = (cmd == 'h') ? m_current.x + *v : *v;
                    m_path.push_back(m_current);
                    break;
                }
                case 'V':
                case 'v': {
                    auto v = readNumber();
                    if (!v)
                        return finish();
                    m_current.y = (cmd == 'v') ? m_current.y + *v : *v;
                    m_path.push_back(m_current);
                    break;
                }
                case 'C':
                case 'c': {
                    auto c1 = readPoint(), c2 = readPoint(), p = readPoint();
                    if (!c1 || !c2 || !p)
                        return finish();
                    if (cmd == 'c') {
                        *c1 = *c1 + m_current;
                        *c2 = *c2 + m_current;
                        *p  = *p + m_current;
                    }
                    flattenCubic(m_current, *c1, *c2, *p);
                    m_current  = *p;
                    m_prevCtrl = *c2;
                    m_prev     = Prev::CUBIC;
                    break;
                }
                case 'S':
                case 's': {
                    auto c2 = readPoint(), p = readPoint();
                    if (!c2 || !p)
                        return finish();
                    // first control point is the reflection of the previous one,
                    // but only if the previous command was a cubic; else it is the current point
                    SPoint c1 = prev == Prev::CUBIC ? m_current * 2 - m_prevCtrl : m_current;
                    if (cmd == 's') {
                        *c2 = *c2 + m_current;
                        *p  = *p + m_current;
                    }
                    flattenCubic(m_current, c1, *c2, *p);
                    m_prevCtrl = *c2;
                    m_current  = *p;
                    m_prev     = Prev::CUBIC;
                    break;
                }
                case 'Q':
                case 'q': {
                    auto c = readPoint(), p = readPoint();
                    if (!c || !p)
                        return finish();
                    if (cmd == 'q') {
                        *c = *c + m_current;
                        *p = *p + m_current;
                    }
                    flattenQuad(m_current, *c, *p);
                    m_current  = *p;
                    m_prevCtrl = *c;
                    m_prev     = Prev::QUAD;
                    break;
                }
                case 'T':
                case 't': {
                    auto p = readPoint();
                    if (!p)
                        return finish();
                    SPoint c = prev == Prev::QUAD ? m_current * 2 - m_prevCtrl : m_current;
                    if (cmd == 't')
                        *p = *p + m_current;
                    flattenQuad(m_current, c, *p);
                    m_prevCtrl = c;
                    m_current  = *p;
                    m_prev     = Prev::QUAD;
                    break;
                }
                case 'A':
                case 'a': {
                    auto rx = readNumber(), ry = readNumber(), rot = readNumber();
                    auto large = readFlag(), sweep = readFlag();
                    auto p = readPoint();
                    if (!rx || !ry || !rot || !large || !sweep || !p)
                        return finish();
                    if (cmd == 'a')
                        *p = *p + m_current;
                    flattenArc(m_current, *rx, *ry, *rot, *large, *sweep, *p);
                    m_current = *p;
                    break;
                }
                case 'Z':
                case 'z': {
                    if (m_path.size() > 2)
                        m_paths.push_back(m_path);
                    // a drawing command directly after Z starts a new subpath at the start point
                    m_path.clear();
                    m_path.push_back(m_start);
                    m_current = m_start;
                    cmd       = 0;
                    break;
                }
                default:
                    // Unknown command: skip the character to avoid looping.
                    break;
            }
        }

        return finish();
    }

  private:
    static bool isCommand(char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
    }

    void skipWs() {
        while (m_pos < m_d.size() && (m_d[m_pos] == ' ' || m_d[m_pos] == '\t' || m_d[m_pos] == '\n' || m_d[m_pos] == '\r' || m_d[m_pos] == ','))
            m_pos++;
    }

    std::optional<double> readNumber() {
        skipWs();
        if (m_pos >= m_d.size() || isCommand(m_d[m_pos]))
            return std::nullopt;
        char* end = nullptr;
        double v  = std::strtod(m_d.c_str() + m_pos, &end);
        if (end == m_d.c_str() + m_pos)
            return std::nullopt;
        m_pos = end - m_d.c_str();
        return v;
    }

    std::optional<SPoint> readPoint() {
        auto x = readNumber();
        if (!x)
            return std::nullopt;
        auto y = readNumber();
        if (!y)
            return std::nullopt;
        return SPoint{*x, *y};
    }

    // arc flags may be written without separators ("a1 1 0 011 1")
    std::optional<bool> readFlag() {
        skipWs();
        if (m_pos >= m_d.size() || (m_d[m_pos] != '0' && m_d[m_pos] != '1'))
            return std::nullopt;
        return m_d[m_pos++] == '1';
    }

    std::vector<std::vector<SPoint>> finish() {
        if (m_path.size() > 2)
            m_paths.push_back(m_path);
        m_path.clear();
        return m_paths;
    }

    // SVG 1.1 implementation notes, appendix F.6: endpoint to center parameterization
    void flattenArc(const SPoint& p0, double rx, double ry, double rotDeg, bool large, bool sweep, const SPoint& p1) {
        rx = std::abs(rx);
        ry = std::abs(ry);
        if (rx == 0 || ry == 0 || (p0.x == p1.x && p0.y == p1.y)) {
            m_path.push_back(p1);
            return;
        }

        const double phi = rotDeg * std::numbers::pi / 180.0, cp = std::cos(phi), sp = std::sin(phi);
        const double dx = (p0.x - p1.x) / 2, dy = (p0.y - p1.y) / 2;
        const double x1 = cp * dx + sp * dy, y1 = -sp * dx + cp * dy;

        const double lambda = (x1 * x1) / (rx * rx) + (y1 * y1) / (ry * ry);
        if (lambda > 1) {
            rx *= std::sqrt(lambda);
            ry *= std::sqrt(lambda);
        }

        const double num   = rx * rx * ry * ry - rx * rx * y1 * y1 - ry * ry * x1 * x1;
        const double den   = rx * rx * y1 * y1 + ry * ry * x1 * x1;
        double       coeff = den == 0 ? 0 : std::sqrt(std::max(0.0, num / den));
        if (large == sweep)
            coeff = -coeff;

        const double cxp = coeff * (rx * y1 / ry), cyp = coeff * -(ry * x1 / rx);
        const double cx = cp * cxp - sp * cyp + (p0.x + p1.x) / 2, cy = sp * cxp + cp * cyp + (p0.y + p1.y) / 2;

        auto angle = [](double ux, double uy, double vx, double vy) {
            double a = std::atan2(ux * vy - uy * vx, ux * vx + uy * vy);
            return a;
        };

        const double theta = angle(1, 0, (x1 - cxp) / rx, (y1 - cyp) / ry);
        double       delta = angle((x1 - cxp) / rx, (y1 - cyp) / ry, (-x1 - cxp) / rx, (-y1 - cyp) / ry);
        if (!sweep && delta > 0)
            delta -= 2 * std::numbers::pi;
        else if (sweep && delta < 0)
            delta += 2 * std::numbers::pi;

        const int steps = std::max(4, (int)std::ceil(std::abs(delta) / (std::numbers::pi / 2) * 16));
        for (int i = 1; i <= steps; ++i) {
            const double t = theta + delta * i / steps;
            const double ex = rx * std::cos(t), ey = ry * std::sin(t);
            m_path.push_back({cp * ex - sp * ey + cx, sp * ex + cp * ey + cy});
        }
        m_path.back() = p1; // no drift on the endpoint
    }

    void flattenCubic(const SPoint& p0, const SPoint& p1, const SPoint& p2, const SPoint& p3) {
        const int steps = 16;
        for (int i = 1; i <= steps; ++i) {
            double t  = (double)i / steps;
            double u  = 1 - t;
            m_path.push_back({u * u * u * p0.x + 3 * u * u * t * p1.x + 3 * u * t * t * p2.x + t * t * t * p3.x,
                              u * u * u * p0.y + 3 * u * u * t * p1.y + 3 * u * t * t * p2.y + t * t * t * p3.y});
        }
    }

    void flattenQuad(const SPoint& p0, const SPoint& p1, const SPoint& p2) {
        const int steps = 12;
        for (int i = 1; i <= steps; ++i) {
            double t = (double)i / steps;
            double u = 1 - t;
            m_path.push_back({u * u * p0.x + 2 * u * t * p1.x + t * t * p2.x, u * u * p0.y + 2 * u * t * p1.y + t * t * p2.y});
        }
    }

    enum class Prev { OTHER, CUBIC, QUAD };
    Prev                          m_prev = Prev::OTHER;

    const std::string&            m_d;
    size_t                        m_pos = 0;
    std::vector<SPoint>           m_path;
    std::vector<std::vector<SPoint>> m_paths;
    SPoint                        m_current{0, 0};
    SPoint                        m_start{0, 0};
    SPoint                        m_prevCtrl{0, 0};
};

double area(const std::vector<SPoint>& pts) {
    double a = 0;
    for (size_t i = 0; i < pts.size(); ++i) {
        const auto& p = pts[i];
        const auto& q = pts[(i + 1) % pts.size()];
        a += p.x * q.y - q.x * p.y;
    }
    return a / 2;
}

std::vector<SPoint> resampleClosed(const std::vector<SPoint>& input, int n) {
    std::vector<SPoint> out;
    if (input.size() < 3 || n < 3)
        return out;

    // drop consecutive duplicates (including across the closing edge)
    std::vector<SPoint> pts;
    pts.reserve(input.size());
    for (const auto& p : input)
        if (pts.empty() || std::hypot(p.x - pts.back().x, p.y - pts.back().y) > 1e-9)
            pts.push_back(p);
    while (pts.size() > 1 && std::hypot(pts.front().x - pts.back().x, pts.front().y - pts.back().y) <= 1e-9)
        pts.pop_back();
    if (pts.size() < 3)
        return out;

    const size_t        m = pts.size();
    std::vector<double> cumulative(m + 1, 0.0);
    for (size_t i = 0; i < m; ++i)
        cumulative[i + 1] = cumulative[i] + std::hypot(pts[(i + 1) % m].x - pts[i].x, pts[(i + 1) % m].y - pts[i].y);

    const double total = cumulative[m];
    if (total <= 0)
        return out;

    // position along the outline (arc length) -> point
    auto at = [&](double s) -> SPoint {
        s = std::fmod(std::fmod(s, total) + total, total);
        size_t seg = std::upper_bound(cumulative.begin(), cumulative.end(), s) - cumulative.begin();
        seg        = seg == 0 ? 0 : std::min(seg - 1, m - 1);
        const double len = cumulative[seg + 1] - cumulative[seg];
        const double t   = len > 0 ? (s - cumulative[seg]) / len : 0;
        const auto&  a   = pts[seg];
        const auto&  b   = pts[(seg + 1) % m];
        return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t};
    };

    // sharp corners (arrow tip, i-beam serifs, ...) must survive resampling, so
    // they are always samples and uniform sampling only happens between them
    constexpr double CORNER_COS = 0.766; // cos(40°): turns sharper than this are corners
    std::vector<double> corners; // arc-length positions
    for (size_t i = 0; i < m; ++i) {
        const auto&  a  = pts[(i + m - 1) % m];
        const auto&  b  = pts[i];
        const auto&  c  = pts[(i + 1) % m];
        const double ux = b.x - a.x, uy = b.y - a.y, vx = c.x - b.x, vy = c.y - b.y;
        const double lu = std::hypot(ux, uy), lv = std::hypot(vx, vy);
        if (lu <= 0 || lv <= 0)
            continue;
        if ((ux * vx + uy * vy) / (lu * lv) < CORNER_COS)
            corners.push_back(cumulative[i]);
    }

    if (corners.empty() || (int)corners.size() * 2 > n) {
        for (int i = 0; i < n; ++i)
            out.push_back(at(total * i / n));
        return out;
    }

    // distribute the remaining samples over the spans between corners by length
    const size_t       c = corners.size();
    std::vector<double> span(c);
    for (size_t k = 0; k < c; ++k)
        span[k] = (k + 1 < c ? corners[k + 1] : corners[0] + total) - corners[k];

    const int           spare = n - (int)c;
    std::vector<int>    extra(c, 0);
    std::vector<double> remainder(c, 0.0);
    int                 given = 0;
    for (size_t k = 0; k < c; ++k) {
        const double ideal = spare * span[k] / total;
        extra[k]           = (int)std::floor(ideal);
        remainder[k]       = ideal - extra[k];
        given += extra[k];
    }
    // largest remainder method so the counts sum to exactly `spare`
    for (; given < spare; ++given) {
        size_t best = std::max_element(remainder.begin(), remainder.end()) - remainder.begin();
        extra[best]++;
        remainder[best] = -1;
    }

    for (size_t k = 0; k < c; ++k) {
        out.push_back(at(corners[k]));
        for (int j = 1; j <= extra[k]; ++j)
            out.push_back(at(corners[k] + span[k] * j / (extra[k] + 1)));
    }

    return out;
}

std::string attribute(const std::string& tag, const std::string& name) {
    auto pos = tag.find(name + "=\"");
    if (pos == std::string::npos)
        pos = tag.find(name + "='");
    if (pos == std::string::npos)
        return "";
    size_t start = tag.find('"', pos);
    if (start == std::string::npos)
        start = tag.find('\'', pos);
    if (start == std::string::npos || start + 1 >= tag.size())
        return "";
    char   quote = tag[start];
    size_t end   = tag.find(quote, start + 1);
    if (end == std::string::npos)
        return "";
    return tag.substr(start + 1, end - start - 1);
}

std::vector<std::string> findTags(const std::string& svg, const std::string& tag) {
    std::vector<std::string> out;
    size_t                   pos = 0;
    while (true) {
        pos = svg.find("<" + tag, pos);
        if (pos == std::string::npos)
            break;
        auto end = svg.find('>', pos);
        if (end == std::string::npos)
            break;
        out.push_back(svg.substr(pos, end - pos + 1));
        pos = end + 1;
    }
    return out;
}

} // namespace

SMorphOutline SvgOutline::extract(const std::string& svg, int samples) {
    SMorphOutline result;

    double vbX = 0, vbY = 0, vbW = 0, vbH = 0;
    auto   svgs = findTags(svg, "svg");
    if (svgs.empty())
        return result;

    auto viewBox = attribute(svgs[0], "viewBox");
    if (!viewBox.empty()) {
        std::istringstream ss(viewBox);
        ss >> vbX >> vbY >> vbW >> vbH;
    }
    if (vbW <= 0 || vbH <= 0) {
        vbW = std::strtod(attribute(svgs[0], "width").c_str(), nullptr);
        vbH = std::strtod(attribute(svgs[0], "height").c_str(), nullptr);
    }
    if (vbW <= 0 || vbH <= 0)
        return result;

    auto paths = findTags(svg, "path");
    std::string bestD;
    double      bestArea = 0;
    for (auto& tag : paths) {
        auto d = attribute(tag, "d");
        if (d.empty())
            continue;
        // The last path with an explicit stroke is the visible silhouette in
        // Adwaita-style themes; filtered shadow copies have no stroke.
        auto parsed = CPathParser(d).parse();
        double a    = 0;
        for (auto& sub : parsed)
            a = std::max(a, std::abs(area(sub)));
        bool isMain = tag.find("stroke=\"white\"") != std::string::npos || tag.find("stroke='white'") != std::string::npos;
        if ((isMain && bestArea < 1e9) || a > bestArea) {
            bestD    = d;
            bestArea = a;
            if (isMain)
                break;
        }
    }
    if (bestD.empty())
        return result;

    auto subpaths = CPathParser(bestD).parse();
    std::vector<SPoint> silhouette;
    double              maxArea = -1;
    for (auto& sub : subpaths) {
        double a = std::abs(area(sub));
        if (a > maxArea) {
            maxArea    = a;
            silhouette = sub;
        }
    }
    if (silhouette.size() < 3)
        return result;

    for (auto& p : silhouette) {
        p.x = (p.x - vbX) / vbW;
        p.y = (p.y - vbY) / vbH;
    }

    auto normalized = resampleClosed(silhouette, samples);
    if (normalized.size() != static_cast<size_t>(samples))
        return result;

    // Consistent orientation and a deterministic starting point. The actual
    // pairing between two outlines is refined per pair by SvgOutline::align().
    if (area(normalized) < 0)
        std::reverse(normalized.begin(), normalized.end());

    SPoint centroid{0, 0};
    for (auto& p : normalized)
        centroid = centroid + p;
    centroid = centroid * (1.0 / normalized.size());

    size_t start = 0;
    double bestAngle = std::numeric_limits<double>::infinity();
    for (size_t i = 0; i < normalized.size(); ++i) {
        double ang = std::atan2(normalized[i].y - centroid.y, normalized[i].x - centroid.x);
        if (ang < bestAngle) {
            bestAngle = ang;
            start     = i;
        }
    }
    std::rotate(normalized.begin(), normalized.begin() + start, normalized.end());

    result.points.reserve(samples);
    for (auto& p : normalized)
        result.points.emplace_back(p.x, p.y);
    result.valid = true;
    return result;
}

void SvgOutline::interpolateInto(const SMorphOutline& from, const SMorphOutline& to, double t, SMorphOutline& out) {
    if (!from.valid || !to.valid || from.points.size() != to.points.size()) {
        out = to.valid ? to : from;
        return;
    }

    out.points.resize(to.points.size()); // no reallocation once it has the right size
    for (size_t i = 0; i < to.points.size(); ++i) {
        out.points[i].x = from.points[i].x + (to.points[i].x - from.points[i].x) * t;
        out.points[i].y = from.points[i].y + (to.points[i].y - from.points[i].y) * t;
    }
    out.hotspot = {from.hotspot.x + (to.hotspot.x - from.hotspot.x) * t, from.hotspot.y + (to.hotspot.y - from.hotspot.y) * t};
    out.valid   = true;
}

SMorphOutline SvgOutline::interpolate(const SMorphOutline& from, const SMorphOutline& to, double t) {
    SMorphOutline out;
    interpolateInto(from, to, t, out);
    return out;
}

void SvgOutline::align(const SMorphOutline& ref, SMorphOutline& moving) {
    const size_t n = ref.points.size();
    if (!ref.valid || !moving.valid || moving.points.size() != n || n < 3)
        return;

    // Both outlines share orientation (enforced in extract()), so only the
    // cyclic starting vertex is free. Pick the shift where the two outlines
    // are closest overall; this is what stops unrelated shapes from twisting.
    size_t bestShift = 0;
    double bestCost  = std::numeric_limits<double>::infinity();
    for (size_t shift = 0; shift < n; ++shift) {
        double cost = 0;
        for (size_t i = 0; i < n; ++i) {
            const double dx = ref.points[i].x - moving.points[(shift + i) % n].x;
            const double dy = ref.points[i].y - moving.points[(shift + i) % n].y;
            cost += dx * dx + dy * dy;
            if (cost >= bestCost)
                break;
        }
        if (cost < bestCost) {
            bestCost  = cost;
            bestShift = shift;
        }
    }

    std::rotate(moving.points.begin(), moving.points.begin() + bestShift, moving.points.end());
}
