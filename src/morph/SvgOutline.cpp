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

            switch (cmd) {
                case 'M':
                case 'm': {
                    auto p = readPoint();
                    if (!p)
                        return m_paths;
                    if (cmd == 'm')
                        *p = *p + m_current;
                    m_current  = *p;
                    m_start    = *p;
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
                        return m_paths;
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
                        return m_paths;
                    m_current.x = (cmd == 'h') ? m_current.x + *v : *v;
                    m_path.push_back(m_current);
                    break;
                }
                case 'V':
                case 'v': {
                    auto v = readNumber();
                    if (!v)
                        return m_paths;
                    m_current.y = (cmd == 'v') ? m_current.y + *v : *v;
                    m_path.push_back(m_current);
                    break;
                }
                case 'C':
                case 'c': {
                    auto c1 = readPoint(), c2 = readPoint(), p = readPoint();
                    if (!c1 || !c2 || !p)
                        return m_paths;
                    if (cmd == 'c') {
                        *c1 = *c1 + m_current;
                        *c2 = *c2 + m_current;
                        *p  = *p + m_current;
                    }
                    flattenCubic(m_current, *c1, *c2, *p);
                    m_current = *p;
                    break;
                }
                case 'S':
                case 's': {
                    auto c2 = readPoint(), p = readPoint();
                    if (!c2 || !p)
                        return m_paths;
                    SPoint c1 = m_current * 2 - m_prevCtrl;
                    if (cmd == 's') {
                        *c2 = *c2 + m_current;
                        *p  = *p + m_current;
                    }
                    flattenCubic(m_current, c1, *c2, *p);
                    m_prevCtrl = *c2;
                    m_current  = *p;
                    break;
                }
                case 'Q':
                case 'q': {
                    auto c = readPoint(), p = readPoint();
                    if (!c || !p)
                        return m_paths;
                    if (cmd == 'q') {
                        *c = *c + m_current;
                        *p = *p + m_current;
                    }
                    flattenQuad(m_current, *c, *p);
                    m_current  = *p;
                    m_prevCtrl = *c;
                    break;
                }
                case 'T':
                case 't': {
                    auto p = readPoint();
                    if (!p)
                        return m_paths;
                    SPoint c = m_current * 2 - m_prevCtrl;
                    if (cmd == 't')
                        *p = *p + m_current;
                    flattenQuad(m_current, c, *p);
                    m_prevCtrl = c;
                    m_current  = *p;
                    break;
                }
                case 'A':
                case 'a': {
                    // Adwaita's cursor SVGs do not use arcs. Consume the seven
                    // parameters and approximate with a line to the endpoint.
                    for (int i = 0; i < 7; ++i)
                        if (!readNumber())
                            return m_paths;
                    auto end = SPoint{m_numbers[m_numbers.size() - 2], m_numbers[m_numbers.size() - 1]};
                    if (cmd == 'a')
                        end = end + m_current;
                    m_current = end;
                    m_path.push_back(end);
                    break;
                }
                case 'Z':
                case 'z': {
                    if (m_path.size() > 2)
                        m_paths.push_back(m_path);
                    m_path.clear();
                    m_current = m_start;
                    cmd       = 0;
                    break;
                }
                default:
                    // Unknown command: skip the character to avoid looping.
                    break;
            }
        }

        if (m_path.size() > 2)
            m_paths.push_back(m_path);
        return m_paths;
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
        m_numbers.push_back(v);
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

    const std::string&            m_d;
    size_t                        m_pos = 0;
    std::vector<double>           m_numbers;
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

std::vector<SPoint> resampleClosed(const std::vector<SPoint>& pts, int n) {
    std::vector<SPoint> out;
    if (pts.size() < 2 || n < 3)
        return out;

    // cumulative arc length
    std::vector<double> cumulative{0};
    for (size_t i = 0; i < pts.size(); ++i)
        cumulative.push_back(cumulative.back() + std::hypot(pts[(i + 1) % pts.size()].x - pts[i].x, pts[(i + 1) % pts.size()].y - pts[i].y));

    double total = cumulative.back();
    if (total <= 0)
        return out;

    size_t seg = 0;
    for (int i = 0; i < n; ++i) {
        double target = total * i / n;
        while (seg + 1 < cumulative.size() && cumulative[seg + 1] < target)
            seg++;
        double len = cumulative[seg + 1] - cumulative[seg];
        double t   = len > 0 ? (target - cumulative[seg]) / len : 0;
        const auto& a = pts[seg];
        const auto& b = pts[(seg + 1) % pts.size()];
        out.push_back({a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t});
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

    // Consistent orientation and starting point keep the interpolation from
    // twisting between unrelated shapes.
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

SMorphOutline SvgOutline::interpolate(const SMorphOutline& from, const SMorphOutline& to, double t) {
    SMorphOutline out;
    if (!from.valid || !to.valid || from.points.size() != to.points.size())
        return to.valid ? to : from;

    out.points.reserve(to.points.size());
    for (size_t i = 0; i < to.points.size(); ++i)
        out.points.emplace_back(from.points[i].x + (to.points[i].x - from.points[i].x) * t,
                                from.points[i].y + (to.points[i].y - from.points[i].y) * t);
    out.hotspot = {from.hotspot.x + (to.hotspot.x - from.hotspot.x) * t, from.hotspot.y + (to.hotspot.y - from.hotspot.y) * t};
    out.valid   = true;
    return out;
}
