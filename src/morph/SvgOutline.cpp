#include "SvgOutline.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cctype>
#include <limits>
#include <numbers>
#include <optional>
#include <sstream>
#include <unordered_map>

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

constexpr size_t NPOS = std::numeric_limits<size_t>::max();

using TAttributes = std::unordered_map<std::string, std::string>;

std::string trim(const std::string& value) {
    size_t first = 0, last = value.size();
    while (first < last && std::isspace(static_cast<unsigned char>(value[first])))
        ++first;
    while (last > first && std::isspace(static_cast<unsigned char>(value[last - 1])))
        --last;
    return value.substr(first, last - first);
}

std::string lower(std::string value) {
    for (auto& c : value)
        if (c >= 'A' && c <= 'Z')
            c += 'a' - 'A';
    return value;
}

std::optional<double> parseNumber(const std::string& value) {
    const std::string text = trim(value);
    if (text.empty())
        return std::nullopt;
    char* end = nullptr;
    double v  = std::strtod(text.c_str(), &end);
    if (end == text.c_str() || end != text.c_str() + text.size() || !std::isfinite(v))
        return std::nullopt;
    return v;
}

int hexDigit(char c) {
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

std::optional<double> parseColorComponent(const std::string& component, bool alpha) {
    const std::string text = lower(trim(component));
    const bool        percent = !text.empty() && text.back() == '%';
    const auto        number = parseNumber(percent ? text.substr(0, text.size() - 1) : text);
    if (!number)
        return std::nullopt;
    const double divisor = alpha ? (percent ? 100.0 : 1.0) : (percent ? 100.0 : 255.0);
    return std::clamp(*number / divisor, 0.0, 1.0);
}

std::optional<SMorphPaint> parseSolidColor(std::string value) {
    value = lower(trim(value));
    if (value == "black")
        return SMorphPaint{0, 0, 0, 1};
    if (value == "white")
        return SMorphPaint{1, 1, 1, 1};
    if (value == "transparent")
        return SMorphPaint{0, 0, 0, 0};

    if (!value.empty() && value.front() == '#') {
        const size_t digits = value.size() - 1;
        if (digits != 3 && digits != 4 && digits != 6 && digits != 8)
            return std::nullopt;
        for (size_t i = 1; i < value.size(); ++i)
            if (hexDigit(value[i]) < 0)
                return std::nullopt;

        auto channel = [&](size_t i) {
            if (digits <= 4)
                return hexDigit(value[i + 1]) / 15.0;
            return (hexDigit(value[i + 1]) * 16 + hexDigit(value[i + 2])) / 255.0;
        };
        const size_t step = digits <= 4 ? 1 : 2;
        double       a    = digits == 4 || digits == 8 ? channel(step * 3) : 1.0;
        return SMorphPaint{channel(0), channel(step), channel(step * 2), a};
    }

    const size_t open = value.find('(');
    if (open == std::string::npos || value.back() != ')')
        return std::nullopt;
    const std::string function = trim(value.substr(0, open));
    if (function != "rgb" && function != "rgba")
        return std::nullopt;

    std::string               componentsText = value.substr(open + 1, value.size() - open - 2);
    std::vector<std::string> components;
    for (auto& c : componentsText)
        if (c == ',' || c == '/')
            c = ' ';
    std::istringstream ss(componentsText);
    for (std::string component; ss >> component;)
        components.push_back(component);
    if (components.size() != 3 && components.size() != 4)
        return std::nullopt;

    const auto r = parseColorComponent(components[0], false);
    const auto g = parseColorComponent(components[1], false);
    const auto b = parseColorComponent(components[2], false);
    const auto a = components.size() == 4 ? parseColorComponent(components[3], true) : std::optional<double>(1.0);
    if (!r || !g || !b || !a)
        return std::nullopt;
    return SMorphPaint{*r, *g, *b, *a};
}

struct SSvgPaint {
    SMorphPaint color;
    bool        none      = false;
    bool        supported = true;
};

SSvgPaint nonePaint() {
    return {{1, 1, 1, 0}, true, true};
}

SSvgPaint parsePaint(const std::string& value, const std::optional<SMorphPaint>& currentColor) {
    const std::string text = lower(trim(value));
    if (text == "none")
        return nonePaint();
    if (text == "currentcolor")
        return currentColor ? SSvgPaint{*currentColor, false, true} : SSvgPaint{{0, 0, 0, 1}, false, false};
    if (auto color = parseSolidColor(text))
        return SSvgPaint{*color, false, true};
    return SSvgPaint{{0, 0, 0, 1}, false, false};
}

std::optional<double> parseOpacity(const std::string& value) {
    const std::string text = lower(trim(value));
    const bool        percent = !text.empty() && text.back() == '%';
    const auto        number = parseNumber(percent ? text.substr(0, text.size() - 1) : text);
    if (!number)
        return std::nullopt;
    return std::clamp(*number / (percent ? 100.0 : 1.0), 0.0, 1.0);
}

std::optional<double> parseStrokeWidth(const std::string& value, double viewBoxWidth) {
    std::string text = lower(trim(value));
    double     scale = 1.0;
    if (!text.empty() && text.back() == '%') {
        scale = viewBoxWidth / 100.0;
        text.pop_back();
    } else if (text.size() >= 2 && text.substr(text.size() - 2) == "px") {
        text.resize(text.size() - 2);
    }
    const auto number = parseNumber(text);
    if (!number || *number < 0)
        return std::nullopt;
    return *number * scale;
}

struct SSvgNode {
    std::string name;
    TAttributes attributes;
    TAttributes inlineStyle;
    size_t      parent = NPOS;
};

TAttributes parseInlineStyle(const std::string& style) {
    TAttributes out;
    size_t      start = 0;
    while (start <= style.size()) {
        const size_t     end         = style.find(';', start);
        const std::string declaration = style.substr(start, end == std::string::npos ? std::string::npos : end - start);
        const size_t     colon       = declaration.find(':');
        if (colon != std::string::npos) {
            std::string       name  = lower(trim(declaration.substr(0, colon)));
            std::string       value = trim(declaration.substr(colon + 1));
            const std::string lowered = lower(value);
            if (lowered.size() >= 9 && lowered.compare(lowered.size() - 9, 9, "!important") == 0)
                value = trim(value.substr(0, value.size() - 9));
            if (!name.empty())
                out[name] = value;
        }
        if (end == std::string::npos)
            break;
        start = end + 1;
    }
    return out;
}

TAttributes parseAttributes(const std::string& text) {
    TAttributes out;
    size_t      pos = 0;
    while (pos < text.size()) {
        while (pos < text.size() && (std::isspace(static_cast<unsigned char>(text[pos])) || text[pos] == '/'))
            ++pos;
        const size_t start = pos;
        while (pos < text.size() && !std::isspace(static_cast<unsigned char>(text[pos])) && text[pos] != '=' && text[pos] != '/')
            ++pos;
        if (pos == start)
            break;
        const std::string name = lower(text.substr(start, pos - start));
        while (pos < text.size() && std::isspace(static_cast<unsigned char>(text[pos])))
            ++pos;
        std::string value;
        if (pos < text.size() && text[pos] == '=') {
            ++pos;
            while (pos < text.size() && std::isspace(static_cast<unsigned char>(text[pos])))
                ++pos;
            if (pos < text.size() && (text[pos] == '"' || text[pos] == '\'')) {
                const char   quote = text[pos++];
                const size_t end   = text.find(quote, pos);
                if (end == std::string::npos)
                    break;
                value = text.substr(pos, end - pos);
                pos   = end + 1;
            } else {
                const size_t valueStart = pos;
                while (pos < text.size() && !std::isspace(static_cast<unsigned char>(text[pos])))
                    ++pos;
                value = text.substr(valueStart, pos - valueStart);
            }
        }
        out[name] = value;
    }
    return out;
}

size_t tagEnd(const std::string& svg, size_t start) {
    char quote = 0;
    for (size_t i = start; i < svg.size(); ++i) {
        if (quote) {
            if (svg[i] == quote)
                quote = 0;
        } else if (svg[i] == '"' || svg[i] == '\'') {
            quote = svg[i];
        } else if (svg[i] == '>') {
            return i;
        }
    }
    return std::string::npos;
}

std::vector<SSvgNode> parseSvg(const std::string& svg) {
    std::vector<SSvgNode> nodes;
    std::vector<size_t>   stack;
    size_t                pos = 0;
    while ((pos = svg.find('<', pos)) != std::string::npos) {
        if (svg.compare(pos, 4, "<!--") == 0) {
            const size_t end = svg.find("-->", pos + 4);
            if (end == std::string::npos)
                break;
            pos = end + 3;
            continue;
        }
        if (svg.compare(pos, 9, "<![CDATA[") == 0) {
            const size_t end = svg.find("]]>", pos + 9);
            if (end == std::string::npos)
                break;
            pos = end + 3;
            continue;
        }
        if (pos + 1 >= svg.size())
            break;
        if (svg[pos + 1] == '?' || svg[pos + 1] == '!') {
            const size_t end = svg.find('>', pos + 2);
            if (end == std::string::npos)
                break;
            pos = end + 1;
            continue;
        }

        const size_t end = tagEnd(svg, pos + 1);
        if (end == std::string::npos)
            break;
        if (svg[pos + 1] == '/') {
            const std::string name = lower(trim(svg.substr(pos + 2, end - pos - 2)));
            for (size_t i = stack.size(); i > 0; --i) {
                if (nodes[stack[i - 1]].name == name) {
                    stack.resize(i - 1);
                    break;
                }
            }
            pos = end + 1;
            continue;
        }

        std::string body = svg.substr(pos + 1, end - pos - 1);
        while (!body.empty() && std::isspace(static_cast<unsigned char>(body.back())))
            body.pop_back();
        const bool selfClosing = !body.empty() && body.back() == '/';
        if (selfClosing)
            body.pop_back();
        size_t nameEnd = 0;
        while (nameEnd < body.size() && !std::isspace(static_cast<unsigned char>(body[nameEnd])) && body[nameEnd] != '/')
            ++nameEnd;
        const std::string name = lower(body.substr(0, nameEnd));
        if (!name.empty()) {
            SSvgNode node;
            node.name       = name;
            node.parent     = stack.empty() ? NPOS : stack.back();
            node.attributes = parseAttributes(body.substr(nameEnd));
            if (auto style = node.attributes.find("style"); style != node.attributes.end())
                node.inlineStyle = parseInlineStyle(style->second);
            nodes.push_back(std::move(node));
            if (!selfClosing)
                stack.push_back(nodes.size() - 1);
        }
        pos = end + 1;
    }
    return nodes;
}

struct SSvgStyle {
    SSvgPaint   fill{SMorphPaint{0, 0, 0, 1}, false, true};
    SSvgPaint   stroke = nonePaint();
    double      strokeWidth   = 1.0;
    double      opacity       = 1.0;
    double      fillOpacity   = 1.0;
    double      strokeOpacity = 1.0;
    SMorphPaint currentColor{0, 0, 0, 1};
    bool        display        = true;
    bool        visibility     = true;
    bool        filtered       = false;
    bool        definitions    = false;
    bool        widthSupported = true;
};

bool excludedContainer(const std::string& name) {
    return name == "defs" || name == "clippath" || name == "mask" || name == "pattern" || name == "marker" || name == "symbol" || name == "metadata" || name == "title" ||
           name == "desc";
}

const std::string* declaration(const SSvgNode& node, const std::string& name) {
    if (auto style = node.inlineStyle.find(name); style != node.inlineStyle.end())
        return &style->second;
    if (auto attribute = node.attributes.find(name); attribute != node.attributes.end())
        return &attribute->second;
    return nullptr;
}

void applyStyle(const SSvgNode& node, SSvgStyle& style, double viewBoxWidth) {
    style.definitions = style.definitions || excludedContainer(node.name);
    if (auto hidden = node.attributes.find("hidden"); hidden != node.attributes.end() && lower(trim(hidden->second)) != "false")
        style.display = false;

    if (auto value = declaration(node, "display"); value && lower(trim(*value)) == "none")
        style.display = false;
    if (auto value = declaration(node, "visibility"); value) {
        const std::string text = lower(trim(*value));
        if (text == "hidden" || text == "collapse")
            style.visibility = false;
        else if (text == "visible")
            style.visibility = true;
    }
    if (auto value = declaration(node, "filter"); value) {
        const std::string text = lower(trim(*value));
        if (!text.empty() && text != "none")
            style.filtered = true;
    }
    if (auto value = declaration(node, "opacity"); value) {
        const std::string text = lower(trim(*value));
        if (text != "inherit" && text != "initial" && text != "unset") {
            if (auto opacity = parseOpacity(text))
                style.opacity *= *opacity;
        }
    }
    if (auto value = declaration(node, "fill-opacity"); value) {
        const std::string text = lower(trim(*value));
        if (text == "initial")
            style.fillOpacity = 1.0;
        else if (text != "inherit" && text != "unset") {
            if (auto opacity = parseOpacity(text))
                style.fillOpacity = *opacity;
        }
    }
    if (auto value = declaration(node, "stroke-opacity"); value) {
        const std::string text = lower(trim(*value));
        if (text == "initial")
            style.strokeOpacity = 1.0;
        else if (text != "inherit" && text != "unset") {
            if (auto opacity = parseOpacity(text))
                style.strokeOpacity = *opacity;
        }
    }
    if (auto value = declaration(node, "color"); value) {
        const std::string text = lower(trim(*value));
        if (text == "initial")
            style.currentColor = {0, 0, 0, 1};
        else if (text != "inherit" && text != "unset") {
            if (auto color = parseSolidColor(text))
                style.currentColor = *color;
        }
    }
    if (auto value = declaration(node, "fill"); value) {
        const std::string text = lower(trim(*value));
        if (text == "initial")
            style.fill = SSvgPaint{SMorphPaint{0, 0, 0, 1}, false, true};
        else if (text != "inherit" && text != "unset")
            style.fill = parsePaint(text, style.currentColor);
    }
    if (auto value = declaration(node, "stroke"); value) {
        const std::string text = lower(trim(*value));
        if (text == "initial")
            style.stroke = nonePaint();
        else if (text != "inherit" && text != "unset")
            style.stroke = parsePaint(text, style.currentColor);
    }
    if (auto value = declaration(node, "stroke-width"); value) {
        const std::string text = lower(trim(*value));
        if (text == "initial") {
            style.strokeWidth    = 1.0;
            style.widthSupported = true;
        } else if (text != "inherit" && text != "unset") {
            if (auto width = parseStrokeWidth(text, viewBoxWidth))
                style.strokeWidth = *width;
            else
                style.widthSupported = false;
        }
    }
}

std::vector<SSvgStyle> computeStyles(const std::vector<SSvgNode>& nodes, double viewBoxWidth) {
    std::vector<SSvgStyle> styles(nodes.size());
    for (size_t i = 0; i < nodes.size(); ++i) {
        if (nodes[i].parent != NPOS)
            styles[i] = styles[nodes[i].parent];
        applyStyle(nodes[i], styles[i], viewBoxWidth);
    }
    return styles;
}

SMorphStyle resolvedStyle(const SSvgStyle& style, double viewBoxWidth) {
    SMorphStyle out;
    out.fill        = style.fill.color;
    out.fill.a     *= style.fillOpacity;
    out.stroke      = style.stroke.color;
    out.stroke.a   *= style.strokeOpacity;
    out.strokeWidth = style.strokeWidth / viewBoxWidth;
    out.opacity     = style.opacity;
    return out;
}

bool isDescendant(const std::vector<SSvgNode>& nodes, size_t node, size_t ancestor) {
    for (size_t i = node; i != NPOS; i = nodes[i].parent) {
        if (i == ancestor)
            return true;
    }
    return false;
}

struct SCandidate {
    size_t             node = NPOS;
    std::vector<SPoint> silhouette;
    double             area = 0;
    SMorphStyle        style;
    bool               filled     = false;
    bool               stroked    = false;
    bool               fillNone   = false;
    bool               supported  = false;
};

bool sameSilhouette(const std::vector<SPoint>& a, const std::vector<SPoint>& b) {
    if (a.size() != b.size())
        return false;
    std::vector<size_t> aOrder(a.size()), bOrder(b.size());
    for (size_t i = 0; i < a.size(); ++i) {
        aOrder[i] = i;
        bOrder[i] = i;
    }
    auto compare = [](const std::vector<SPoint>& points, size_t lhs, size_t rhs) {
        if (points[lhs].x != points[rhs].x)
            return points[lhs].x < points[rhs].x;
        return points[lhs].y < points[rhs].y;
    };
    std::sort(aOrder.begin(), aOrder.end(), [&](size_t lhs, size_t rhs) { return compare(a, lhs, rhs); });
    std::sort(bOrder.begin(), bOrder.end(), [&](size_t lhs, size_t rhs) { return compare(b, lhs, rhs); });
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::hypot(a[aOrder[i]].x - b[bOrder[i]].x, a[aOrder[i]].y - b[bOrder[i]].y) > 1e-6)
            return false;
    }
    return true;
}

bool largerCandidate(const SCandidate& candidate, const SCandidate& best) {
    if (candidate.area > best.area + 1e-12)
        return true;
    return std::abs(candidate.area - best.area) <= 1e-12 && candidate.filled && !best.filled;
}

void copyOutlineInto(const SMorphOutline& from, SMorphOutline& out) {
    if (&from == &out)
        return;
    out.points.resize(from.points.size());
    std::copy(from.points.begin(), from.points.end(), out.points.begin());
    out.hotspot = from.hotspot;
    out.style   = from.style;
    out.valid   = from.valid;
}

SMorphPaint interpolatePaint(const SMorphPaint& from, const SMorphPaint& to, double t) {
    const double alpha = from.a + (to.a - from.a) * t;
    if (alpha <= 0)
        return {0, 0, 0, 0};
    return {(from.r * from.a * (1 - t) + to.r * to.a * t) / alpha, (from.g * from.a * (1 - t) + to.g * to.a * t) / alpha,
            (from.b * from.a * (1 - t) + to.b * to.a * t) / alpha, alpha};
}

SMorphStyle interpolateStyle(const SMorphStyle& from, const SMorphStyle& to, double t) {
    return {interpolatePaint(from.fill, to.fill, t), interpolatePaint(from.stroke, to.stroke, t), from.strokeWidth + (to.strokeWidth - from.strokeWidth) * t,
            from.opacity + (to.opacity - from.opacity) * t};
}

} // namespace

SMorphOutline SvgOutline::extract(const std::string& svg, int samples) {
    SMorphOutline result;
    if (samples < 3)
        return result;

    const auto nodes = parseSvg(svg);
    const auto root  = std::find_if(nodes.begin(), nodes.end(), [](const auto& node) { return node.name == "svg"; });
    if (root == nodes.end())
        return result;
    const size_t rootIndex = root - nodes.begin();

    double vbX = 0, vbY = 0, vbW = 0, vbH = 0;
    if (auto viewBox = root->attributes.find("viewbox"); viewBox != root->attributes.end()) {
        std::string text = viewBox->second;
        for (auto& c : text)
            if (c == ',')
                c = ' ';
        std::istringstream ss(text);
        ss >> vbX >> vbY >> vbW >> vbH;
    }
    if (!std::isfinite(vbW) || !std::isfinite(vbH) || vbW <= 0 || vbH <= 0) {
        vbX = vbY = 0;
        if (auto width = root->attributes.find("width"); width != root->attributes.end())
            vbW = std::strtod(width->second.c_str(), nullptr);
        if (auto height = root->attributes.find("height"); height != root->attributes.end())
            vbH = std::strtod(height->second.c_str(), nullptr);
    }
    if (!std::isfinite(vbX) || !std::isfinite(vbY) || !std::isfinite(vbW) || !std::isfinite(vbH) || vbW <= 0 || vbH <= 0)
        return result;

    const auto styles = computeStyles(nodes, vbW);
    std::vector<SCandidate> candidates;
    for (size_t i = 0; i < nodes.size(); ++i) {
        if (nodes[i].name != "path" || !isDescendant(nodes, i, rootIndex))
            continue;
        const auto& style = styles[i];
        if (style.definitions || style.filtered || !style.display || !style.visibility || style.opacity <= 0)
            continue;
        const auto d = nodes[i].attributes.find("d");
        if (d == nodes[i].attributes.end() || d->second.empty())
            continue;

        const bool fillActive = style.fillOpacity > 0 && (style.fill.supported ? !style.fill.none && style.fill.color.a > 0 : true);
        const bool strokeActive = style.widthSupported && style.strokeWidth > 0 && style.strokeOpacity > 0 &&
                                  (style.stroke.supported ? !style.stroke.none && style.stroke.color.a > 0 : true);
        if (!fillActive && !strokeActive)
            continue;

        const auto subpaths = CPathParser(d->second).parse();
        if (subpaths.empty())
            continue;
        std::vector<SPoint> silhouette;
        double              maxArea = -1;
        for (const auto& sub : subpaths) {
            const double a = std::abs(area(sub));
            if (a > maxArea) {
                maxArea    = a;
                silhouette = sub;
            }
        }
        if (silhouette.size() < 3 || !std::isfinite(maxArea) || maxArea <= 1e-12)
            continue;
        bool finite = true;
        for (auto& p : silhouette) {
            p.x = (p.x - vbX) / vbW;
            p.y = (p.y - vbY) / vbH;
            if (!std::isfinite(p.x) || !std::isfinite(p.y)) {
                finite = false;
                break;
            }
        }
        if (!finite)
            continue;

        SCandidate candidate;
        candidate.node       = i;
        candidate.silhouette = std::move(silhouette);
        candidate.area       = maxArea / vbW / vbH;
        candidate.style      = resolvedStyle(style, vbW);
        candidate.filled     = style.fill.supported && !style.fill.none && style.fill.color.a > 0 && style.fillOpacity > 0;
        candidate.stroked    = style.stroke.supported && !style.stroke.none && style.stroke.color.a > 0 && style.strokeOpacity > 0 && style.widthSupported && style.strokeWidth > 0;
        candidate.fillNone   = style.fill.supported && style.fill.none;
        candidate.supported  = (!fillActive || style.fill.supported) && (!strokeActive || (style.stroke.supported && style.widthSupported));
        if (!std::isfinite(candidate.area))
            continue;
        candidates.push_back(std::move(candidate));
    }
    if (candidates.empty())
        return result;

    double             largestArea = 0;
    const SCandidate* selected    = nullptr;
    for (const auto& candidate : candidates) {
        largestArea = std::max(largestArea, candidate.area);
        if (!selected || largerCandidate(candidate, *selected))
            selected = &candidate;
    }
    // Filled-and-stroked silhouettes are usually the crisp foreground artwork;
    // a small accent with both paints must not displace the main body, though.
    const SCandidate* both = nullptr;
    for (const auto& candidate : candidates) {
        if (candidate.filled && candidate.stroked && candidate.area + 1e-12 >= largestArea * 0.5 && (!both || largerCandidate(candidate, *both)))
            both = &candidate;
    }
    if (both)
        selected = both;
    if (!selected->supported)
        return result;

    auto normalized = resampleClosed(selected->silhouette, samples);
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

    result.style = selected->style;
    // Adwaita grab/grabbing use coincident paths for the black body and white
    // outline. Keep the body geometry/fill and borrow the matching solid stroke.
    if (selected->filled && !selected->stroked) {
        for (const auto& candidate : candidates) {
            if (candidate.node != selected->node && candidate.fillNone && candidate.stroked && candidate.supported && candidate.style.opacity <= selected->style.opacity + 1e-12 &&
                sameSilhouette(candidate.silhouette, selected->silhouette)) {
                result.style.stroke      = candidate.style.stroke;
                result.style.stroke.a   *= candidate.style.opacity / selected->style.opacity;
                result.style.strokeWidth = candidate.style.strokeWidth;
                break;
            }
        }
    }

    result.points.reserve(samples);
    for (auto& p : normalized)
        result.points.emplace_back(p.x, p.y);
    result.valid = true;
    return result;
}

void SvgOutline::interpolateInto(const SMorphOutline& from, const SMorphOutline& to, double t, SMorphOutline& out) {
    if (!from.valid || !to.valid || from.points.size() != to.points.size()) {
        copyOutlineInto(to.valid ? to : from, out);
        return;
    }

    out.points.resize(to.points.size()); // no reallocation once it has the right size
    for (size_t i = 0; i < to.points.size(); ++i) {
        out.points[i].x = from.points[i].x + (to.points[i].x - from.points[i].x) * t;
        out.points[i].y = from.points[i].y + (to.points[i].y - from.points[i].y) * t;
    }
    out.hotspot = {from.hotspot.x + (to.hotspot.x - from.hotspot.x) * t, from.hotspot.y + (to.hotspot.y - from.hotspot.y) * t};
    out.style   = interpolateStyle(from.style, to.style, t);
    out.valid   = true;
}

void SvgOutline::interpolateInto(const SMorphOutline& from, const SMorphOutline& to, const std::vector<double>& vertexProgress, double hotspotProgress, SMorphOutline& out) {
    if (!from.valid || !to.valid || from.points.size() != to.points.size() || vertexProgress.size() != to.points.size()) {
        interpolateInto(from, to, hotspotProgress, out);
        return;
    }

    out.points.resize(to.points.size());
    for (size_t i = 0; i < to.points.size(); ++i) {
        const double t = vertexProgress[i];
        out.points[i].x = from.points[i].x + (to.points[i].x - from.points[i].x) * t;
        out.points[i].y = from.points[i].y + (to.points[i].y - from.points[i].y) * t;
    }
    out.hotspot = {from.hotspot.x + (to.hotspot.x - from.hotspot.x) * hotspotProgress, from.hotspot.y + (to.hotspot.y - from.hotspot.y) * hotspotProgress};
    out.style   = interpolateStyle(from.style, to.style, hotspotProgress);
    out.valid   = true;
}

SMorphOutline SvgOutline::interpolate(const SMorphOutline& from, const SMorphOutline& to, double t) {
    SMorphOutline out;
    interpolateInto(from, to, t, out);
    return out;
}

std::vector<double> SvgOutline::staggerPhases(const SMorphOutline& target) {
    const size_t        n = target.points.size();
    std::vector<double> phases(n, 0.0);
    if (n < 3)
        return phases;

    std::vector<double> lengths(n);
    double              perimeter = 0;
    for (size_t i = 0; i < n; ++i) {
        lengths[i] = std::hypot(target.points[i].x - target.points[(i + 1) % n].x, target.points[i].y - target.points[(i + 1) % n].y);
        perimeter += lengths[i];
    }
    if (!std::isfinite(perimeter) || perimeter <= 1e-12)
        return phases;

    size_t nearest = 0;
    double nearestDistance = std::hypot(target.points[0].x - target.hotspot.x, target.points[0].y - target.hotspot.y);
    for (size_t i = 1; i < n; ++i) {
        const double distance = std::hypot(target.points[i].x - target.hotspot.x, target.points[i].y - target.hotspot.y);
        const bool   coordinateTie =
            distance == nearestDistance &&
            (target.points[i].x < target.points[nearest].x || (target.points[i].x == target.points[nearest].x && target.points[i].y < target.points[nearest].y));
        if (distance < nearestDistance || coordinateTie) {
            nearest         = i;
            nearestDistance = distance;
        }
    }

    double forward = 0;
    for (size_t offset = 0; offset < n; ++offset) {
        const size_t i = (nearest + offset) % n;
        if (offset > 0)
            forward += lengths[(i + n - 1) % n];
        phases[i] = std::clamp(std::min(forward, perimeter - forward) / (perimeter / 2.0), 0.0, 1.0);
    }
    return phases;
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
