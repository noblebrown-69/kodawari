#pragma once
// AI masks: Select subject / person / skin / background with small local
// ONNX segmentation models (U^2-Net family, Apache-2.0) run by ONNX Runtime
// (MIT) on the CPU. Models are fetched on first use into the cache folder.
#include <QImage>
#include <QString>
#include <functional>
#include <vector>

namespace aimask {
bool available();                       // built with ONNX Runtime
QString modelDir();                     // <cache>/kodawari/models
bool modelPresent(int kind);
// Installs the provider into develop (maskMap type 4). Call once at start-up.
void install();
// Called on the GUI thread when a model finishes downloading (ok) or fails.
void setModelReadyCallback(std::function<void(bool ok, const QString &message)> fn);
// Runs a model directly (empty when unavailable or the model is missing). w*h, 0..1.
// Kind 5 is click to select (MobileSAM): (px, py) is the 0..1 click point.
std::vector<float> segment(int kind, const QImage &ref, int w, int h, double px = .5, double py = .5);
}
