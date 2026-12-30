// The treemap: every item gets an area in proportion to its size, and shading that shows which belong together
// (cushion treemaps: van Wijk and van de Wetering, 1999; squarified: Bruls, Huizing and van Wijk, 2000).
#pragma once
#include "core/tree.h"
#include <QHash>
#include <QImage>
#include <QRect>
#include <functional>
#include <vector>

namespace treemap {
enum class Layout : int { Squarified = 0, Strips, SliceDice, Hilbert, Moore, Count };

struct Style {
    Layout layout = Layout::Squarified;
    int brightness = 84; // %
    int height = 40;     // of the cushions, %
    int falloff = 78;    // height kept from one folder level to the next, %
    int ambient = 24;    // light in the shadows, %
    int lightX = -45, lightY = -60; // where the light stands, -100..100
    bool grid = false;
    QRgb gridColor = 0xff101418;
    bool frames = false; // folders drawn with a border and their name
    QRgb frameColor = 0xff3a4653;
    int frameFrom = 60;  // smallest side of a framed folder, in pixels
    bool operator==(const Style &) const = default;
};
struct Preset {
    const char *name;
    int brightness, height, falloff, ambient, lightX, lightY;
};
const std::vector<Preset> &presets();

struct Surface {
    float x2 = 0, x1 = 0, y2 = 0, y1 = 0; // z = x2·x² + x1·x + y2·y² + y1·y
};
struct Tile {
    QRect rect;
    Node *node;
    Surface surface;
    QRgb color;
};
struct Frame {
    QRect rect; // of the whole folder
    Node *node;
    int depth;
};
struct Map {
    QSize size;
    std::vector<Tile> tiles;
    std::vector<Frame> frames;
    std::vector<uint32_t> at;      // per pixel: tile number + 1, or 0
    QHash<const Node *, QRect> folders; // where each folder landed
    Node *root = nullptr;

    Node *nodeAt(QPoint p) const;
    QRect rectOf(const Node *n) const; // also of items too small to be drawn: the folder they are in
};

Map build(Tree &tree, Node *root, QSize size, Basis basis, const Style &style, int titleHeight, const std::function<QRgb(const Node *)> &color);
QImage render(const Map &map, const Style &style, QRgb background);
// Splits a rectangle among weights (largest first for Squarified and Strips); shares end on whole pixels and leave no gaps.
std::vector<QRect> split(QRect r, const std::vector<int64_t> &weights, int64_t total, Layout layout, int depth, int turn);
} // namespace treemap
