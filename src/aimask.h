#pragma once
// AI masks: Select subject / person / skin / background with small local
// ONNX segmentation models (U^2-Net family, Apache-2.0) run by ONNX Runtime
// (MIT) on the CPU. Models are fetched on first use into the cache folder.
#include <QImage>
#include <QString>
#include <functional>
#include <vector>
#include "develop.h"

namespace aimask {
bool available();                       // built with ONNX Runtime
QString modelDir();                     // <cache>/kodawari/models
QString sharedModelDir();               // models/ next to the AppImage or binary
QString findModel(const QString &file); // shared models/ first, then user cache
bool modelPresent(int kind);
int modelSizeMB(int kind);              // download size of the model a kind needs
void downloadModel(int kind);           // starts the one-time download (no-op if present or running)
bool downloading(int kind);
// Called on the GUI thread while a model downloads: bytes received / total (total may be 0 early on).
void setProgressCallback(std::function<void(qint64 received, qint64 total)> fn);
// Installs the provider into develop (maskMap type 4). Call once at start-up.
void install();
// Called on the GUI thread when a model finishes downloading (ok) or fails.
void setModelReadyCallback(std::function<void(bool ok, const QString &message)> fn);
// Runs a model directly (empty when unavailable or the model is missing). w*h, 0..1.
// Kind 5 is click to select (MobileSAM): (px, py) is the 0..1 click point.
std::vector<float> segment(int kind, const QImage &ref, int w, int h, double px = .5, double py = .5);
// Eye check for culling (suggestion only): YuNet face detector (MIT) + open/closed eye classifier
// (Apache-2.0), both fetched on first use. Returns -1 models not ready (download started),
// 0 no face large enough to judge, 1 eyes open, 2 blink (some face has both eyes closed).
int checkEyes(const QImage &img);
bool eyeModelsPresent();
// Faces with landmarks (YuNet), empty when the model is missing. Pixel coords in img.
std::vector<FaceInfo> detectFaces(const QImage &img);
// 0.8.2 LaMa removal for large background areas (Carve/LaMa-ONNX, Apache-2.0).
// Guardrail: unless overrideSubject, the mask is clipped by the inverse subject mask.
std::vector<float> clipRemovalMask(const std::vector<float> &mask, const std::vector<float> &subject, bool overrideSubject);
bool lamaPresent();
// 0.8.4: MODNet portrait matting (Apache-2.0) + trimap-band guided refinement, and Depth Anything V2 Small (Apache-2.0).
bool mattingPresent();
bool depthPresent();
std::vector<float> portraitAlpha(const QImage &ref, int w, int h);
std::vector<float> depthMap(const QImage &ref, int w, int h);
// Actual inference counts for portrait matting and depth (cache hits do not increment them).
struct LensInferenceCounts { int matting = 0, depth = 0; };
LensInferenceCounts lensInferenceCounts();
QImage lamaRemove(const QImage &src, std::vector<float> mask, bool overrideSubject, QString *error = nullptr);
}
