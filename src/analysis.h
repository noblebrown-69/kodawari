#pragma once
#include <QImage>

// Cheap, model-free image checks run on the 512 px thumbnail.
struct Analysis {
    quint64 dhash = 0;   // 64-bit difference hash for near-duplicate search
    float sharp = 0;     // 0..100, Laplacian variance of the sharpest tile (log scaled)
    float focusX = .5f, focusY = .5f;   // centre of that tile, normalised
};
Analysis analyze(const QImage &img);
int hammingDistance(quint64 a, quint64 b);
// Near duplicates: <= this many differing dHash bits.
inline constexpr int kSimilarBits = 12;
