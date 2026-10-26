#include "analysis.h"
#include <QtGlobal>
#include <cmath>
#include <vector>

int hammingDistance(quint64 a, quint64 b) { return __builtin_popcountll(a ^ b); }

static std::vector<float> grey(const QImage &img, int &w, int &h) {
    const QImage g = img.convertToFormat(QImage::Format_Grayscale8);
    w = g.width();
    h = g.height();
    std::vector<float> out(size_t(w) * size_t(h));
    for (int y = 0; y < h; ++y) {
        const uchar *row = g.constScanLine(y);
        for (int x = 0; x < w; ++x) out[size_t(y) * size_t(w) + size_t(x)] = row[x];
    }
    return out;
}

Analysis analyze(const QImage &src) {
    Analysis a;
    if (src.isNull()) return a;
    // dHash: 9x8 grey, one bit per horizontal neighbour comparison.
    {
        int w = 0, h = 0;
        const std::vector<float> g = grey(src.scaled(9, 8, Qt::IgnoreAspectRatio, Qt::SmoothTransformation), w, h);
        for (int y = 0; y < 8; ++y)
            for (int x = 0; x < 8; ++x)
                if (g[size_t(y * 9 + x)] < g[size_t(y * 9 + x + 1)]) a.dhash |= quint64(1) << (y * 8 + x);
    }
    // Sharpness: variance of a 4-neighbour Laplacian per tile; the subject is
    // the sharpest tile, so a soft background does not count against a frame.
    const QImage s = qMax(src.width(), src.height()) > 512 ? src.scaled(512, 512, Qt::KeepAspectRatio, Qt::SmoothTransformation) : src;
    int w = 0, h = 0;
    const std::vector<float> g = grey(s, w, h);
    if (w < 16 || h < 16) return a;
    constexpr int kTiles = 5;
    double best = 0;
    for (int ty = 0; ty < kTiles; ++ty)
        for (int tx = 0; tx < kTiles; ++tx) {
            const int x0 = qMax(1, tx * w / kTiles), x1 = qMin(w - 1, (tx + 1) * w / kTiles);
            const int y0 = qMax(1, ty * h / kTiles), y1 = qMin(h - 1, (ty + 1) * h / kTiles);
            double sum = 0, sum2 = 0;
            long n = 0;
            for (int y = y0; y < y1; ++y)
                for (int x = x0; x < x1; ++x) {
                    const size_t i = size_t(y) * size_t(w) + size_t(x);
                    const double l = 4.0 * g[i] - g[i - 1] - g[i + 1] - g[i - size_t(w)] - g[i + size_t(w)];
                    sum += l; sum2 += l * l; ++n;
                }
            if (n < 16) continue;
            const double var = sum2 / double(n) - (sum / double(n)) * (sum / double(n));
            if (var > best) {
                best = var;
                a.focusX = float((x0 + x1) / 2.0 / w);
                a.focusY = float((y0 + y1) / 2.0 / h);
            }
        }
    // log scale: var 10 (very soft) -> ~25, 1000 (crisp) -> ~75.
    a.sharp = float(qBound(0.0, 25.0 * std::log10(1.0 + best), 100.0));
    return a;
}
