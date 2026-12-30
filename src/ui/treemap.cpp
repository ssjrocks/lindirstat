#include "treemap.h"
#include <QCoreApplication>
#include <algorithm>
#include <cmath>
#include <numeric>
#include <thread>

namespace treemap {
const std::vector<Preset> &presets() {
    static const std::vector<Preset> p{
        {QT_TRANSLATE_NOOP("Treemap", "Pillows"), 84, 40, 78, 24, -45, -60},
        {QT_TRANSLATE_NOOP("Treemap", "Deep relief"), 78, 75, 88, 10, -70, -70},
        {QT_TRANSLATE_NOOP("Treemap", "Soft"), 88, 22, 65, 45, -30, -40},
        {QT_TRANSLATE_NOOP("Treemap", "Evening light"), 72, 55, 85, 14, 85, -20},
        {QT_TRANSLATE_NOOP("Treemap", "Flat"), 78, 0, 50, 100, 0, 0},
    };
    return p;
}

Node *Map::nodeAt(QPoint p) const {
    if (!QRect(QPoint(), size).contains(p))
        return nullptr;
    const uint32_t i = at[size_t(p.y()) * size_t(size.width()) + size_t(p.x())];
    if (i)
        return tiles[i - 1].node;
    Node *best = nullptr; // on a frame or its title: the innermost folder there
    int depth = -1;
    for (const Frame &f : frames)
        if (f.depth > depth && f.rect.contains(p))
            best = f.node, depth = f.depth;
    return best ? best : root;
}

QRect Map::rectOf(const Node *n) const {
    for (; n; n = n->parent) {
        const auto it = folders.constFind(n);
        if (it != folders.constEnd())
            return *it;
        if (n == root)
            break;
    }
    return {};
}

namespace {
// Cuts a length into shares that end on whole pixels: rounding the running sum keeps errors from adding up.
template <class F> void along(int from, int length, const std::vector<int64_t> &w, size_t first, size_t last, int64_t sum, F put) {
    double run = 0;
    int start = from;
    for (size_t i = first; i < last; ++i) {
        run += double(w[i]);
        const int end = i + 1 == last ? from + length : from + int(std::lround(double(length) * run / double(sum)));
        put(i, start, end - start);
        start = end;
    }
}

void squarified(QRect r, const std::vector<int64_t> &w, int64_t total, std::vector<QRect> &out) {
    size_t i = 0;
    double left = double(total);
    while (i < w.size()) {
        if (r.width() <= 0 || r.height() <= 0) {
            for (; i < w.size(); ++i)
                out[i] = QRect(r.topLeft(), QSize(0, 0));
            return;
        }
        // Fill a row along the shorter side as long as its worst shape gets better.
        const bool upright = r.width() >= r.height();
        const double side = upright ? r.height() : r.width(), perByte = double(r.width()) * r.height() / left;
        size_t end = i;
        double sum = 0, worst = 1e300;
        const double largest = double(w[i]) * perByte;
        while (end < w.size()) {
            const double area = double(w[end]) * perByte, s = sum + area;
            const double shape = std::max(side * side * largest / (s * s), s * s / (side * side * std::max(area, 1e-9)));
            if (shape > worst)
                break;
            worst = shape;
            sum = s;
            ++end;
        }
        const int64_t rowSum = std::accumulate(w.begin() + ptrdiff_t(i), w.begin() + ptrdiff_t(end), int64_t(0));
        const int full = upright ? r.width() : r.height();
        const int thick = end == w.size() ? full : std::min(full, int(std::lround(sum / side)));
        if (upright) {
            along(r.y(), r.height(), w, i, end, rowSum, [&](size_t k, int a, int n) { out[k] = QRect(r.x(), a, thick, n); });
            r.setLeft(r.left() + thick);
        } else {
            along(r.x(), r.width(), w, i, end, rowSum, [&](size_t k, int a, int n) { out[k] = QRect(a, r.y(), n, thick); });
            r.setTop(r.top() + thick);
        }
        left -= double(rowSum);
        i = end;
    }
}

// Rows of about equal height, always filled from the same side: items keep their order.
void strips(QRect r, const std::vector<int64_t> &w, int64_t total, std::vector<QRect> &out) {
    const bool rows = r.width() >= r.height();
    const double length = rows ? r.width() : r.height(), across = rows ? r.height() : r.width();
    const auto shape = [&](size_t from, size_t to, double sum) { // mean width : height of the tiles in a row
        const double thick = across * sum / double(total);
        double t = 0;
        for (size_t k = from; k < to; ++k) {
            const double part = length * double(w[k]) / sum;
            t += std::max(part / thick, thick / std::max(part, 1e-9));
        }
        return t / double(to - from);
    };
    std::vector<std::pair<size_t, int64_t>> ends;
    for (size_t i = 0; i < w.size();) {
        size_t end = i + 1;
        int64_t sum = w[i];
        double now = shape(i, end, double(sum));
        while (end < w.size() && end - i < 400) {
            const double next = shape(i, end + 1, double(sum + w[end]));
            if (next > now)
                break;
            now = next;
            sum += w[end++];
        }
        ends.emplace_back(end, sum);
        i = end;
    }
    double run = 0;
    size_t i = 0;
    int start = rows ? r.y() : r.x();
    for (size_t k = 0; k < ends.size(); ++k) {
        run += double(ends[k].second);
        const int stop = (rows ? r.y() : r.x()) + (k + 1 == ends.size() ? int(across) : int(std::lround(across * run / double(total))));
        along(rows ? r.x() : r.y(), int(length), w, i, ends[k].first, ends[k].second,
              [&](size_t t, int a, int n) { out[t] = rows ? QRect(a, start, n, stop - start) : QRect(start, a, stop - start, n); });
        start = stop;
        i = ends[k].first;
    }
}

size_t halfWay(const std::vector<int64_t> &sums, size_t a, size_t b) { // where the weight of [a, b) is cut most evenly
    const int64_t middle = sums[a] + (sums[b] - sums[a]) / 2;
    size_t m = size_t(std::upper_bound(sums.begin() + ptrdiff_t(a), sums.begin() + ptrdiff_t(b), middle) - sums.begin());
    if (m > a + 1 && middle - sums[m - 1] < sums[std::min(m, b)] - middle)
        --m;
    return std::clamp(m, a + 1, b - (b - a > 1 ? 1 : 0));
}
// Follows a space-filling curve: neighbours in the order stay neighbours on the screen. A piece of the order is
// halved twice, which gives four quarters visited in the curve's order; each goes on in its own direction.
// `corner` is where the curve enters (0 top left, clockwise), `clockwise` which way round it goes.
void curve(QRect r, const std::vector<int64_t> &w, const std::vector<int64_t> &sums, size_t first, size_t last, int corner, bool clockwise, std::vector<QRect> &out) {
    if (first >= last)
        return;
    if (last - first == 1 || r.width() <= 0 || r.height() <= 0) {
        for (size_t i = first; i < last; ++i)
            out[i] = i == first ? r : QRect(r.topLeft(), QSize(0, 0));
        return;
    }
    const auto cut = [&](QRect q, size_t a, size_t m, size_t b, bool sideways, bool firstLow) {
        const double share = double(sums[m] - sums[a]) / double(std::max<int64_t>(1, sums[b] - sums[a]));
        const int full = sideways ? q.width() : q.height();
        const int n = int(std::lround(full * share));
        QRect x = q, y = q;
        if (sideways) {
            x.setWidth(n), y.setLeft(q.left() + n);
            if (!firstLow)
                y.setRect(q.x(), q.y(), full - n, q.height()), x.setRect(q.x() + full - n, q.y(), n, q.height());
        } else {
            x.setHeight(n), y.setTop(q.top() + n);
            if (!firstLow)
                y.setRect(q.x(), q.y(), q.width(), full - n), x.setRect(q.x(), q.y() + full - n, q.width(), n);
        }
        return std::pair{x, y};
    };
    // The four quarters in order: corner, the next one round, the one after, the last.
    const auto place = [&](int k) { return clockwise ? (corner + k) & 3 : (corner - k) & 3; };
    const auto isRight = [](int c) { return c == 1 || c == 2; };
    const auto isLow = [](int c) { return c == 2 || c == 3; };
    const size_t m = halfWay(sums, first, last);
    const int c0 = place(0), c1 = place(1), c2 = place(2), c3 = place(3);
    const bool sideways = isRight(c0) != isRight(c2) && isRight(c0) == isRight(c1);
    const auto [a, b] = cut(r, first, m, last, sideways, sideways ? !isRight(c0) : !isLow(c0));
    const auto pair = [&](QRect q, size_t from, size_t to, int x, int y, bool head) {
        const size_t mid = to - from > 1 ? halfWay(sums, from, to) : to;
        const bool side = isRight(x) != isRight(y);
        const auto [p, s] = to - from > 1 ? cut(q, from, mid, to, side, side ? !isRight(x) : !isLow(x)) : std::pair{q, QRect()};
        // Hilbert's rule: the first and last quarter turn the other way round, the middle two go on as they are.
        curve(p, w, sums, from, mid, corner, head ? !clockwise : clockwise, out);
        if (mid < to)
            curve(s, w, sums, mid, to, head ? corner : (corner + 2) & 3, head ? clockwise : !clockwise, out);
    };
    pair(a, first, m, c0, c1, true);
    pair(b, m, last, c2, c3, false);
}
} // namespace

std::vector<QRect> split(QRect r, const std::vector<int64_t> &w, int64_t total, Layout layout, int depth, int turn) {
    std::vector<QRect> out(w.size());
    if (w.empty() || total <= 0)
        return out;
    switch (layout) {
    case Layout::Strips: strips(r, w, total, out); break;
    case Layout::SliceDice:
        if (depth & 1)
            along(r.y(), r.height(), w, 0, w.size(), total, [&](size_t i, int a, int n) { out[i] = QRect(r.x(), a, r.width(), n); });
        else
            along(r.x(), r.width(), w, 0, w.size(), total, [&](size_t i, int a, int n) { out[i] = QRect(a, r.y(), n, r.height()); });
        break;
    case Layout::Hilbert:
    case Layout::Moore: {
        std::vector<int64_t> sums(w.size() + 1);
        std::partial_sum(w.begin(), w.end(), sums.begin() + 1);
        if (layout == Layout::Moore && !depth && w.size() > 1) {
            // Moore's closed curve: four of Hilbert's, up through the left half and down through the right one.
            const auto part = [](int full, int64_t some, int64_t all) { return all > 0 ? int(std::lround(full * double(some) / double(all))) : 0; };
            const size_t half = halfWay(sums, 0, w.size());
            const int n = part(r.width(), sums[half], total);
            const auto column = [&](QRect q, size_t from, size_t to, bool up) {
                const int corner = up ? 2 : 0;
                if (to - from < 2)
                    return curve(q, w, sums, from, to, corner, true, out);
                const size_t m = halfWay(sums, from, to);
                const int h = part(q.height(), sums[m] - sums[from], sums[to] - sums[from]);
                curve(QRect(q.x(), up ? q.y() + q.height() - h : q.y(), q.width(), h), w, sums, from, m, corner, true, out);
                curve(QRect(q.x(), up ? q.y() : q.y() + h, q.width(), q.height() - h), w, sums, m, to, corner, true, out);
            };
            column(QRect(r.x(), r.y(), n, r.height()), 0, half, true);
            column(QRect(r.x() + n, r.y(), r.width() - n, r.height()), half, w.size(), false);
        } else {
            curve(r, w, sums, 0, w.size(), turn & 3, !(turn & 4), out);
        }
        break;
    }
    default: squarified(r, w, total, out);
    }
    return out;
}

static void ridge(Surface &s, const QRect &r, float h, bool across, bool down) {
    // A parabola over the width and one over the height, zero at the edges and h·side high in the middle.
    const float x1 = float(r.left()), x2 = float(r.left() + r.width()), y1 = float(r.top()), y2 = float(r.top() + r.height());
    if (across && x2 > x1) {
        const float k = 4 * h / (x2 - x1);
        s.x1 += k * (x1 + x2);
        s.x2 -= k;
    }
    if (down && y2 > y1) {
        const float k = 4 * h / (y2 - y1);
        s.y1 += k * (y1 + y2);
        s.y2 -= k;
    }
}

Map build(Tree &tree, Node *root, QSize size, Basis basis, const Style &style, int title, const std::function<QRgb(const Node *)> &color) {
    Map m;
    m.size = size;
    m.root = root;
    if (size.isEmpty() || !root)
        return m;
    m.at.assign(size_t(size.width()) * size_t(size.height()), 0);
    struct Todo {
        Node *node;
        QRect rect;
        Surface surface;
        float height;
        int depth, turn;
        QSize ridged; // the sides of the last ridges, of any size at first
    };
    const float top = float(style.height) / 100, keep = float(style.falloff) / 100;
    std::vector<Todo> todo{{root, QRect(QPoint(), size), {}, top, 0, 0, QSize(1 << 24, 1 << 24)}};
    std::vector<int64_t> weights;
    while (!todo.empty()) {
        Todo t = todo.back();
        todo.pop_back();
        QRect r = t.rect;
        if (r.width() <= 0 || r.height() <= 0)
            continue;
        const bool folder = t.node->dir != nullptr;
        if (folder)
            m.folders.insert(t.node, r);
        if (t.depth && t.node->kind != Kind::Group) {
            // A folder that fills the one around it adds no shape: a second ridge on the same span would only make it
            // steeper and darker, and chains of such folders are common.
            const bool wide = r.width() * 32 < t.ridged.width() * 31, high = r.height() * 32 < t.ridged.height() * 31;
            ridge(t.surface, r, t.height, wide, high);
            if (wide)
                t.ridged.setWidth(r.width());
            if (high)
                t.ridged.setHeight(r.height());
            if (wide || high)
                t.height *= keep;
        }
        const std::vector<Node *> *kids = folder ? &tree.largestFirst(t.node, basis) : nullptr;
        if (!folder || kids->empty()) {
            if (style.grid && r.width() > 2 && r.height() > 2)
                r.adjust(0, 0, -1, -1);
            m.tiles.push_back({r, t.node, t.surface, color(t.node)});
            if (!folder)
                m.folders.insert(t.node, t.rect);
            continue;
        }
        if (style.frames && t.node->kind != Kind::Group && std::min(r.width(), r.height()) >= style.frameFrom) {
            m.frames.push_back({r, t.node, t.depth});
            r.adjust(3, title, -3, -3);
            // Inside a frame the cushions start afresh: the frame shows the folder already.
            t.surface = {}, t.height = top, t.ridged = QSize(1 << 24, 1 << 24);
        }
        weights.clear();
        int64_t total = 0;
        for (const Node *c : *kids) {
            weights.push_back(Tree::weight(c, basis));
            total += weights.back();
        }
        const auto rects = split(r, weights, total, style.layout, t.depth, t.turn);
        for (size_t i = 0; i < rects.size(); ++i)
            if (rects[i].width() > 0 && rects[i].height() > 0)
                todo.push_back({(*kids)[i], rects[i], t.surface, t.height, t.depth + 1, t.turn, t.ridged});
    }
    for (size_t i = 0; i < m.tiles.size(); ++i) {
        const QRect &r = m.tiles[i].rect;
        for (int y = r.top(); y <= r.bottom(); ++y)
            std::fill_n(m.at.begin() + ptrdiff_t(y) * size.width() + r.left(), r.width(), uint32_t(i + 1));
    }
    return m;
}

QImage render(const Map &map, const Style &style, QRgb background) {
    QImage image(map.size, QImage::Format_RGB32);
    if (image.isNull())
        return image;
    image.fill(style.grid ? style.gridColor : background);
    const float ambient = float(style.ambient) / 100, bright = float(style.brightness) / 100;
    float lx = float(style.lightX) / 50, ly = float(style.lightY) / 50, lz = 1.4f;
    const float n = std::sqrt(lx * lx + ly * ly + lz * lz);
    lx /= n, ly /= n, lz /= n;
    uchar *bits = image.bits();
    const qsizetype stride = image.bytesPerLine();
    const bool flat = !style.height;

    const auto shade = [&](int fromY, int toY) {
        for (const Tile &t : map.tiles) {
            const int y1 = std::max(fromY, t.rect.top()), y2 = std::min(toY - 1, t.rect.bottom());
            if (y1 > y2)
                continue;
            // Every colour starts at the same lightness, so brightness shows only the shape.
            const float r0 = float(qRed(t.color)), g0 = float(qGreen(t.color)), b0 = float(qBlue(t.color));
            const float even = 3 * 165 / std::max(1.0f, r0 + g0 + b0), mix = 0.45f, f = (1 - mix + mix * even) * bright * 1.18f;
            const float r = r0 * f, g = g0 * f, b = b0 * f;
            for (int y = y1; y <= y2; ++y) {
                auto *line = reinterpret_cast<QRgb *>(bits + stride * y) + t.rect.left();
                const float ny = -(2 * t.surface.y2 * (float(y) + 0.5f) + t.surface.y1);
                for (int x = t.rect.left(); x <= t.rect.right(); ++x) {
                    float light = 1;
                    if (!flat) {
                        const float nx = -(2 * t.surface.x2 * (float(x) + 0.5f) + t.surface.x1);
                        // The light reaches a little way round the slopes, so big items don't end in plain black.
                        const float c = ((nx * lx + ny * ly + lz) / std::sqrt(nx * nx + ny * ny + 1) + 0.35f) / 1.35f;
                        light = ambient + (1 - ambient) * std::max(0.0f, c) * 1.22f;
                    }
                    const float R = r * light, G = g * light, B = b * light;
                    // What is too bright for one channel goes to the others, so highlights turn pale instead of garish.
                    const float over = (std::max(0.0f, R - 255) + std::max(0.0f, G - 255) + std::max(0.0f, B - 255)) * 0.5f;
                    *line++ = qRgb(int(std::min(255.0f, R + over)), int(std::min(255.0f, G + over)), int(std::min(255.0f, B + over)));
                }
            }
        }
    };
    const int parts = std::clamp(int(std::thread::hardware_concurrency()), 1, 8);
    std::vector<std::thread> threads;
    const int h = map.size.height();
    for (int i = 1; i < parts; ++i)
        threads.emplace_back(shade, h * i / parts, h * (i + 1) / parts);
    shade(0, h / parts);
    for (std::thread &t : threads)
        t.join();
    return image;
}
} // namespace treemap
