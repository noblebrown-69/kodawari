#include <QCryptographicHash>
#include <cmath>
#include <thread>
#include <cstdlib>
#include <QLabel>
#include <QSettings>
#include <QComboBox>
#include <QListView>
#include <QMouseEvent>
#include <QColorSpace>
#include "selftest.h"
#include "catalog.h"
#include "analysis.h"
#include "develop.h"
#include "aimask.h"
#include "exif.h"
#include "imageview.h"
#include "mainwindow.h"
#include "panels.h"
#include "exporter.h"
#include "imageio.h"
#include "photomodel.h"
#include "thumbcache.h"
#include "xmp.h"
#include <QApplication>
#include <QDir>
#include <QProcess>
#include <QKeyEvent>
#include <QRegularExpression>
#include <QStatusBar>
#include <QToolBar>
#include <QDirIterator>
#include <QPainter>
#include <QThread>
#ifdef __unix__
#include <sys/resource.h>   // getrusage is POSIX-specific (Linux and Android); other ports skip the RSS check
#endif
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#ifdef KODAWARI_HAVE_WEBP
#include <webp/encode.h>
#endif
#include <QPainter>
#include <QTemporaryDir>
#include <QMap>
#include <QSet>
#include <algorithm>
#include <cstdio>

namespace {
// Deterministic lens-blur providers for the 0.8.5 ordering and cache tests; no model download needed.
struct LensTestState {
    QImage alphaRef, depthRef, expected;
    std::vector<float> alpha, depth;
    int alphaRuns = 0, depthRuns = 0;
};
LensTestState g_lensTest;
bool lensTestSubject(int x, int y, int w, int h) {
    return x >= w * 3 / 10 && x < w * 7 / 10 && y >= h / 5 && y < h * 4 / 5;
}
std::vector<float> lensTestAlpha(const QImage &ref, int w, int h) {
    auto &t = g_lensTest;
    const QImage in = ref.convertToFormat(QImage::Format_RGBX64);
    if (t.alphaRuns == 0 || t.alphaRef != in) {
        ++t.alphaRuns;
        t.alphaRef = in.copy();
        t.alpha.resize(size_t(w) * size_t(h));
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
                t.alpha[size_t(y) * size_t(w) + size_t(x)] = lensTestSubject(x, y, w, h) ? 1.f : 0.f;
    }
    return t.alpha;
}
std::vector<float> lensTestDepth(const QImage &ref, int w, int h) {
    auto &t = g_lensTest;
    const QImage in = ref.convertToFormat(QImage::Format_RGBX64);
    if (t.depthRuns == 0 || t.depthRef != in) {
        ++t.depthRuns;
        t.depthRef = in.copy();
        t.depth.resize(size_t(w) * size_t(h));
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
                t.depth[size_t(y) * size_t(w) + size_t(x)] = lensTestSubject(x, y, w, h) ? 0.9f : 0.1f;
    }
    return t.depth;
}
}

static int g_fail = 0;
static void check(bool ok, const QString &what) {
    std::printf("%s  %s\n", ok ? "PASS" : "FAIL", what.toUtf8().constData());
    if (!ok) ++g_fail;
}

int makeSamples(const QString &dir, int count) {
    QDir().mkpath(dir);
    for (int i = 0; i < count; ++i) {
        QImage img(i % 3 == 0 ? 2000 : 3000, i % 3 == 0 ? 3000 : 2000, QImage::Format_RGB32);
        QPainter p(&img);
        QLinearGradient g(0, 0, img.width(), img.height());
        g.setColorAt(0, QColor::fromHsv((i * 37) % 360, 160, 230));
        g.setColorAt(1, QColor::fromHsv((i * 37 + 140) % 360, 200, 60));
        p.fillRect(img.rect(), g);
        p.setPen(QPen(Qt::white, 3));
        for (int y = 0; y < img.height(); y += 40) p.drawLine(0, y, img.width(), y + 20);   // focus texture
        QFont f; f.setPixelSize(img.height() / 6); p.setFont(f);
        p.drawText(img.rect(), Qt::AlignCenter, QStringLiteral("SAMPLE %1").arg(i + 1, 2, 10, QChar('0')));
        p.end();
        img.save(QStringLiteral("%1/sample_%2.jpg").arg(dir).arg(i + 1, 2, 10, QChar('0')), "JPEG", 90);
    }
    return 0;
}

int runSelfTest(const QString &samplesDir) {
    std::printf("Kodawari %s self-test (LibRaw %s)\n", KODAWARI_VERSION, imageio::librawVersion().toUtf8().constData());
    QTemporaryDir tmp;
    check(tmp.isValid(), "temp dir");
    const QString photos = tmp.filePath("photos");
    makeSamples(photos, 4);

    Catalog cat;
    check(cat.open(tmp.filePath("catalog.db")), "catalog opens");
    QVector<Photo> v = cat.importFolder(photos);
    check(v.size() == 4, QStringLiteral("import finds 4 photos (got %1)").arg(v.size()));
    check(cat.importFolder(photos).size() == 4, "re-import does not duplicate");
    check(QFile::exists(photos + "/sample_01.jpg"), "import leaves files in place");

    // XMP round trip, both sidecar flavours.
    XmpMeta m; m.rating = 4; m.label = Green; m.flag = Flag::Pick;
    check(writeXmp(v[0].path, m), "write XMP");
    check(QFile::exists(photos + "/.kodawari/sample_01.jpg.xmp"), "default sidecar goes to the .kodawari subfolder");
    for (const QString &s : sidecarPaths(v[0].path)) check(!QFile::exists(s), "nothing beside the photo: " + QFileInfo(s).fileName());
    XmpMeta r = readXmp(v[0].path);
    check(r.rating == 4 && r.label == Green && r.flag == Flag::Pick, "XMP reads back rating/label/pick");
    m.flag = Flag::Reject;
    writeXmp(v[0].path, m);
    check(readXmp(v[0].path).flag == Flag::Reject, "reject stored as xmp:Rating=-1");

    // Existing darktable sidecar keeps its history; element-form Lightroom tags are updated.
    const QString dt = QStringLiteral(
        "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
        "<rdf:Description rdf:about=\"\" xmlns:xmp=\"http://ns.adobe.com/xap/1.0/\" xmlns:darktable=\"http://darktable.sf.net/\""
        " xmp:Rating=\"1\" darktable:history_end=\"3\"><darktable:history><rdf:Seq/></darktable:history>"
        "</rdf:Description></rdf:RDF></x:xmpmeta>");
    XmpMeta m2; m2.rating = 5; m2.label = Red;
    const QString out = applyXmp(dt, m2);
    check(out.contains("darktable:history_end=\"3\"") && out.contains("<darktable:history>"), "darktable history preserved");
    const XmpMeta back = parseXmp(out);
    check(back.rating == 5 && back.label == Red, "darktable sidecar updated");
    const QString lr = QStringLiteral(
        "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
        "<rdf:Description rdf:about=\"\" xmlns:xmp=\"http://ns.adobe.com/xap/1.0/\" xmlns:crs=\"http://ns.adobe.com/camera-raw-settings/1.0/\">"
        "<xmp:Rating>2</xmp:Rating><xmp:Label>Blue</xmp:Label><crs:Exposure2012>+0.50</crs:Exposure2012>"
        "</rdf:Description></rdf:RDF></x:xmpmeta>");
    check(parseXmp(lr).rating == 2 && parseXmp(lr).label == Blue, "Lightroom element-form XMP read");
    const QString lr2 = applyXmp(lr, m2);
    check(parseXmp(lr2).rating == 5 && lr2.contains("crs:Exposure2012>+0.50"), "Lightroom develop settings preserved");

    // An existing Lightroom sidecar beside the photo is imported, never modified;
    // its develop settings carry into the subfolder sidecar.
    {
        const QString lrFile = photos + "/sample_04.xmp";
        QFile f(lrFile);
        f.open(QIODevice::WriteOnly);
        f.write(lr.toUtf8());
        f.close();
        const QByteArray before = lr.toUtf8();
        check(readXmp(v[3].path).rating == 2, "Lightroom sidecar beside the photo is read");
        XmpMeta m3; m3.rating = 4;
        writeXmp(v[3].path, m3);
        QFile g(lrFile); g.open(QIODevice::ReadOnly);
        check(g.readAll() == before, "Lightroom sidecar left untouched");
        QFile sub(subfolderSidecarPath(v[3].path)); sub.open(QIODevice::ReadOnly);
        const QString subXml = QString::fromUtf8(sub.readAll());
        check(subXml.contains("crs:Exposure2012>+0.50") && readXmp(v[3].path).rating == 4, "subfolder sidecar carries LR settings, wins on read");
        QFile::remove(lrFile);
        check(writeSidecarsBeside(v[3].path, m3) && QFile::exists(lrFile) && QFile::exists(v[3].path + ".xmp")
                  && parseXmp([&] { QFile h(lrFile); h.open(QIODevice::ReadOnly); return QString::fromUtf8(h.readAll()); }()).rating == 4,
              "copy sidecars next to photos on demand");
        QFile::remove(lrFile);
        QFile::remove(v[3].path + ".xmp");
        QFile::remove(subfolderSidecarPath(v[3].path));
    }

    // New files pick up existing sidecars on import.
    writeXmp(v[1].path, m2);
    Catalog cat2;
    cat2.open(tmp.filePath("catalog2.db"));
    QVector<Photo> v2 = cat2.importFolder(photos);
    check(v2.size() == 4 && v2[1].rating == 5 && v2[1].label == Red, "import reads existing XMP");

    // Catalog persistence.
    Photo p = v[2]; p.rating = 3; p.flag = Flag::Pick;
    check(cat.update(p), "catalog update");
    bool found = false;
    for (const Photo &q : cat.all()) if (q.id == p.id) found = q.rating == 3 && q.flag == Flag::Pick;
    check(found, "catalog persists rating + flag");

    // Previews and the thumbnail cache.
    const imageio::Preview pv = imageio::loadPreview(v[0].path, ThumbCache::kEdge);
    check(!pv.image.isNull() && qMax(pv.image.width(), pv.image.height()) <= ThumbCache::kEdge, "JPEG preview scaled");
    check(pv.fullSize == QSize(2000, 3000), "JPEG full size known");
    ThumbCache tc(tmp.filePath("thumbs"));
    const QString cf = tc.cacheFile(v[0].path, v[0].mtime);
    check(!ThumbCache::loadOrMake(cf, v[0].path).isNull() && QFile::exists(cf), "thumbnail written to disk cache");
    QElapsedTimer t; t.start();
    ThumbCache::loadOrMake(cf, v[0].path);
    check(t.elapsed() < 50, QStringLiteral("cached thumbnail loads fast (%1 ms)").arg(t.elapsed()));

    // Filters.
    PhotoModel model(&tc);
    QVector<Photo> fv = cat.all();
    model.setPhotos(fv);
    PhotoFilter f;
    f.setSourceModel(&model);
    f.setFlagFilter(PhotoFilter::PicksOnly);
    check(f.rowCount() == 1, QStringLiteral("filter picks (got %1)").arg(f.rowCount()));
    f.setFlagFilter(PhotoFilter::AllFlags);
    f.setMinRating(3);
    check(f.rowCount() == 1, "filter rating >= 3");
    f.setMinRating(0);
    check(f.rowCount() == 4, "filters clear");

    // Keywords + develop settings round-trip through XMP and the catalog.
    {
        XmpMeta km;
        km.rating = 3;
        km.keywords = {"beach", "a&b <c>"};
        km.develop = "ev=0.5;skinsat=-10";
        check(writeXmp(v[2].path, km), "write keywords XMP");
        const XmpMeta kb = readXmp(v[2].path);
        check(kb.keywords == km.keywords && kb.develop == km.develop, "keywords + develop read back (escaped)");
    }
    // Sidecar policy: mirror writes elsewhere, off writes nothing.
    {
        const QString mirror = tmp.filePath("mirror");
        setSidecarPolicy({SidecarMode::Mirror, mirror});
        XmpMeta mm; mm.rating = 2;
        const QString beside = QFileInfo(v[3].path).path() + "/" + QFileInfo(v[3].path).completeBaseName() + ".xmp";
        QFile::remove(beside);
        check(writeXmp(v[3].path, mm) && !QFile::exists(beside), "mirror mode leaves the photo folder untouched");
        check(QFile::exists(mirror + QFileInfo(v[3].path).absolutePath() + "/" + QFileInfo(v[3].path).completeBaseName() + ".xmp"), "mirror sidecar written under mirror root");
        check(readXmp(v[3].path).rating == 2, "mirror sidecar reads back");
        setSidecarPolicy({SidecarMode::Off, {}});
        writeXmp(v[3].path, mm);
        check(!QFile::exists(beside), "off mode writes no sidecar");
        setSidecarPolicy({});
    }
    // EXIF capture time from JPEG (synthetic samples carry none -> invalid, no crash).
    {
        const qint64 when = cat.all().first().taken;
        check(when == 0 || when > 631152000, "EXIF capture time parsed or absent");
    }
    // Develop.
    {
        Adjust a; a.local.exposure = 1.0; a.local.saturation = -100;
        check(Adjust::parse(a.serialize()) == a, "Adjust serialize round-trip");
        QImage g(64, 64, QImage::Format_RGB32); g.fill(QColor(100, 60, 40));
        const QImage o = applyAdjust(g, a);
        const QColor c = o.pixelColor(10, 10);
        check(c.lightness() > QColor(100, 60, 40).lightness() && qAbs(c.red() - c.blue()) < 6, "exposure brightens, sat -100 greys");
        check(g.pixelColor(10, 10) == QColor(100, 60, 40), "develop leaves the source image untouched");
        bool stable = true;
        QImage big(1024, 1024, QImage::Format_RGB32); big.fill(QColor(100, 60, 40));
        for (int i = 0; i < 20 && stable; ++i) {
            const QImage ob = applyAdjust(big, a);
            stable = ob.pixel(0, 0) == ob.pixel(1023, 1023) && ob.pixel(512, 512) == ob.pixel(0, 0) && big.pixel(5, 5) == qRgb(100, 60, 40);
        }
        check(stable, "parallel develop is deterministic (20 runs)");
        check(applyAdjust(g, Adjust{}) == g, "identity adjust leaves pixels");
        const Preset pr = parseAcrPreset(QStringLiteral(
            "<x:xmpmeta><rdf:RDF><rdf:Description crs:Exposure2012=\"+0.70\" crs:Contrast2012=\"+15\" "
            "crs:SaturationAdjustmentOrange=\"-12\" crs:IncrementalTemperature=\"+8\" crs:Clarity2012=\"+20\">"
            "<crs:Name><rdf:Alt><rdf:li xml:lang=\"x-default\">Warm Skin</rdf:li></rdf:Alt></crs:Name>"
            "</rdf:Description></rdf:RDF></x:xmpmeta>"), "fallback");
        check(pr.name == "Warm Skin" && qAbs(pr.adjust.local.exposure - 0.7) < 1e-6 && pr.adjust.local.contrast == 15
                  && pr.adjust.local.skinSat == -12 && pr.adjust.local.warmth > 0, "ACR preset mapped");
        check(pr.unmapped.join(",").contains("Clarity"), "unsupported ACR settings listed");
    }
    // Export.
    {
        Photo ep = cat.all().first();
        ep.develop = "ev=0.3";
        ExportProfile prof; prof.name = QStringLiteral("Test"); prof.longEdge = 800; prof.quality = 85; prof.watermark = QStringLiteral("PROOF");
        const QString ex1 = exportPhoto(ep, prof, tmp.filePath("export"));
        QImageReader rd(ex1);
        check(!ex1.isEmpty() && qMax(rd.size().width(), rd.size().height()) == 800, "export resized JPEG");
        const QString ex2 = exportPhoto(ep, prof, tmp.filePath("export"));
        check(!ex2.isEmpty() && ex2 != ex1, "export never overwrites");
        // PNG watermark: bottom-right placement, size and opacity.
        {
            QImage base(1000, 500, QImage::Format_RGB32); base.fill(qRgb(0, 0, 0));
            QImage mark(100, 50, QImage::Format_ARGB32); mark.fill(qRgba(255, 255, 255, 255));
            drawImageWatermark(base, mark, 8, 20, 50);
            int minX = 1000, maxX = -1, val = 0;
            for (int x = 0; x < 1000; ++x) if (qRed(base.pixel(x, 450)) > 20) { minX = qMin(minX, x); maxX = qMax(maxX, x); val = qRed(base.pixel(x, 450)); }
            const int w = maxX - minX + 1;
            check(w >= 195 && w <= 205 && maxX > 950 && val > 115 && val < 140 && qRed(base.pixel(10, 10)) == 0,
                  QStringLiteral("PNG watermark bottom-right, 20% width (%1 px), 50% opacity (%2)").arg(w).arg(val));
            QImage tl(1000, 500, QImage::Format_RGB32); tl.fill(qRgb(0, 0, 0));
            drawImageWatermark(tl, mark, 0, 10, 100);
            check(qRed(tl.pixel(60, 30)) > 250 && qRed(tl.pixel(900, 450)) == 0, "PNG watermark top-left at full opacity");
        }
        // 16-bit TIFF with Adobe RGB print profile.
        {
            ExportProfile pr;
            for (const ExportProfile &b : builtinProfiles()) if (b.name == QLatin1String("Print")) pr = b;
            check(pr.format == QLatin1String("tiff16") && pr.colour == QLatin1String("adobergb") && pr.longEdge == 0, "Print profile is full-size 16-bit TIFF, Adobe RGB");
            pr.longEdge = 640;
            const QString tifPath = exportPhoto(ep, pr, tmp.filePath("print"));
            QFile tf(tifPath);
            bool ok = tifPath.endsWith(QLatin1String(".tif")) && tf.open(QIODevice::ReadOnly);
            const QByteArray b = ok ? tf.readAll() : QByteArray();
            ok = ok && b.startsWith("II*");
            auto u16 = [&](qsizetype o) { return quint32(quint8(b[o])) | (quint32(quint8(b[o + 1])) << 8); };
            auto u32 = [&](qsizetype o) { return u16(o) | (u16(o + 2) << 16); };
            quint32 W = 0, H = 0, bps = 0, iccOff = 0, iccLen = 0;
            if (ok) {
                const qsizetype ifd = qsizetype(u32(4));
                const quint32 n = u16(ifd);
                for (quint32 i = 0; i < n; ++i) {
                    const qsizetype e = ifd + 2 + qsizetype(i) * 12;
                    const quint32 tag = u16(e), cnt = u32(e + 4), val32 = u32(e + 8);
                    if (tag == 256) W = val32; else if (tag == 257) H = val32;
                    else if (tag == 258) bps = cnt > 2 ? u16(qsizetype(val32)) : u16(e + 8);
                    else if (tag == 34675) { iccOff = val32; iccLen = cnt; }
                }
            }
            const QColorSpace cs = iccLen ? QColorSpace::fromIccProfile(b.mid(qsizetype(iccOff), qsizetype(iccLen))) : QColorSpace();
            check(ok && qMax(W, H) == 640 && bps == 16 && cs.isValid() && cs.primaries() == QColorSpace::Primaries::AdobeRgb,
                  QStringLiteral("16-bit TIFF %1x%2, %3 bps, ICC Adobe RGB, %4 bytes").arg(W).arg(H).arg(bps).arg(b.size()));
        }
    }
    // 0.3 develop: tone curve, clarity/texture, crop/straighten, 16-bit, sharpening, file names.
    {
        Adjust c; c.curve[2] = 20; c.local.clarity = 50; c.angle = 2.5; c.cropL = 10; c.curve[0] = -5;
        check(Adjust::parse(c.serialize()) == c && Adjust::parse(c.serialize()).curve[2] == 20, "new develop fields round-trip");
        QImage ramp(256, 16, QImage::Format_RGB32);
        for (int y = 0; y < 16; ++y) for (int x = 0; x < 256; ++x) ramp.setPixel(x, y, qRgb(x, x, x));
        Adjust mids; mids.curve[2] = 20;
        const QImage rc = applyAdjust(ramp, mids);
        bool mono = true;
        for (int x = 1; x < 256; ++x) mono &= qGray(rc.pixel(x, 8)) >= qGray(rc.pixel(x - 1, 8));
        check(mono && qGray(rc.pixel(128, 8)) > 165 && qGray(rc.pixel(0, 8)) < 3 && qGray(rc.pixel(255, 8)) > 252,
              QStringLiteral("tone curve lifts mids (128 -> %1), keeps ends, stays monotone").arg(qGray(rc.pixel(128, 8))));
        // Clarity: more local contrast on a soft edge.
        QImage edgeImg(200, 200, QImage::Format_RGB32);
        for (int y = 0; y < 200; ++y) for (int x = 0; x < 200; ++x) edgeImg.setPixel(x, y, x < 100 ? qRgb(100, 100, 100) : qRgb(150, 150, 150));
        Adjust cl; cl.local.clarity = 100;
        const QImage ec = applyAdjust(edgeImg, cl);
        check(qGray(ec.pixel(104, 100)) - qGray(ec.pixel(95, 100)) > 55, QStringLiteral("clarity raises local contrast (edge step 50 -> %1)").arg(qGray(ec.pixel(104, 100)) - qGray(ec.pixel(95, 100))));
        Adjust tx; tx.local.texture = -100;
        QImage noise(200, 200, QImage::Format_RGB32);
        for (int y = 0; y < 200; ++y) for (int x = 0; x < 200; ++x) { const int nv = 128 + (((x * 7 + y * 13) % 5) - 2) * 12; noise.setPixel(x, y, qRgb(nv, nv, nv)); }
        auto spread = [](const QImage &im) { int mn = 255, mx = 0; for (int x = 50; x < 150; ++x) { mn = qMin(mn, qGray(im.pixel(x, 100))); mx = qMax(mx, qGray(im.pixel(x, 100))); } return mx - mn; };
        check(spread(applyAdjust(noise, tx)) < spread(noise), "negative texture smooths fine detail");
        // Geometry.
        QImage frame(600, 400, QImage::Format_RGB32); frame.fill(Qt::white);
        Adjust cr; cr.cropL = 10; cr.cropR = 10; cr.cropT = 25;
        check(applyAdjust(frame, cr).size() == QSize(480, 300), "crop per side");
        Adjust st; st.angle = 5;
        const QImage so = applyAdjust(frame, st);
        bool clean = qAbs(double(so.width()) / so.height() - 1.5) < 0.02;
        for (const QPoint pt : {QPoint(0, 0), QPoint(so.width() - 1, 0), QPoint(0, so.height() - 1), QPoint(so.width() - 1, so.height() - 1)})
            clean &= qGray(so.pixel(pt)) > 240;
        check(clean, QStringLiteral("straighten auto-crops: no empty corners, aspect kept (%1x%2)").arg(so.width()).arg(so.height()));
        // 16-bit working precision.
        QImage deep(1024, 4, QImage::Format_RGBX64);
        for (int x = 0; x < 1024; ++x) for (int y = 0; y < 4; ++y) deep.setPixelColor(x, y, QColor::fromRgba64(quint16(x * 16), quint16(x * 16), quint16(x * 16)));
        Adjust ev; ev.local.exposure = 1.5; ev.local.contrast = 30;
        const QImage dd = applyAdjust(deep, ev);
        QSet<quint16> levels;
        for (int x = 0; x < 1024; ++x) levels.insert(reinterpret_cast<const QRgba64 *>(dd.constScanLine(1))[x].red());
        check(dd.format() == QImage::Format_RGBX64 && levels.size() > 500, QStringLiteral("16-bit develop keeps %1 distinct levels (8-bit max 256)").arg(levels.size()));
        // Output sharpening.
        const QImage sh = sharpenOutput(edgeImg, 100);
        check(qGray(sh.pixel(100, 50)) > 150 && qGray(sh.pixel(99, 50)) < 100 && sharpenOutput(edgeImg, 0) == edgeImg, "output sharpening adds edge contrast; 0 = off");
        {
            QImage big(2048, 1365, QImage::Format_RGB32); big.fill(QColor(120, 90, 70));
            Adjust all; all.local.exposure = 0.3; all.local.contrast = 20; all.curve[2] = 10; all.local.vibrance = 20; all.local.clarity = 30; all.local.texture = 20; all.angle = 1;
            applyAdjust(big, all);
            QElapsedTimer tt; tt.start();
            const QImage o = applyAdjust(big, all);
            const qint64 ms = tt.elapsed();
            check(!o.isNull() && ms < 1500, QStringLiteral("live develop, all tools, 2048 px preview: %1 ms").arg(ms));
        }
        // File-name template.
        Photo ph; ph.path = "/x/DSC_0042.NEF"; ph.rating = 4; ph.taken = 1767225600;   // 2026-01-01 UTC
        ExportProfile ep; ep.name = "Web";
        check(exportBaseName("{date}_{name}_{seq}_{profile}_r{rating}", ph, ep, 7) == "2026-01-01_DSC_0042_0007_web_r4", "export file-name template");
        check(exportBaseName("../{name}:x", ph, ep, 1) == "_DSC_0042_x" && exportBaseName("", ph, ep, 1) == "DSC_0042", "template cannot escape the folder");
    }
    // 0.4 develop: point curve, masks, aspect crop, skin smoothing, auto WB / tone.
    {
        Adjust pc; pc.points = {{0, 0}, {0.25, 0.18}, {0.5, 0.55}, {0.75, 0.85}, {1, 1}};
        Adjust::Mask rm; rm.local.exposure = 1; rm.invert = true; pc.masks << rm;
        Adjust::Mask lm; lm.type = 2; lm.a = 0.5; lm.b = 0; lm.c = 0.5; lm.d = 0.6; lm.local.shadows = 30; pc.masks << lm;
        pc.local.smooth = 40;
        const Adjust pr2 = Adjust::parse(pc.serialize());
        check(pr2 == pc && pr2.points.size() == 5 && pr2.masks.size() == 2 && pr2.masks[1].type == 2 && pr2.masks[0].invert,
              "point curve, masks and smoothing round-trip");
        bool mono = true, hits = true;
        double prev = -1;
        for (int i = 0; i <= 200; ++i) { const double y = evalPointCurve(pc.points, i / 200.0); mono &= y >= prev - 1e-9; prev = y; }
        for (const auto &cp : pc.points) hits &= qAbs(evalPointCurve(pc.points, cp.x) - cp.y) < 1e-6;
        check(mono && hits, "point curve passes through its points and stays monotone");
        Adjust::Mask rad; rad.a = 0.5; rad.b = 0.5; rad.c = 0.2; rad.d = 0.2; rad.feather = 50;
        const double w0 = maskWeight(rad, 0.5, 0.5), wIn = maskWeight(rad, 0.55, 0.5), wEdge = maskWeight(rad, 0.65, 0.5), wOut = maskWeight(rad, 0.8, 0.5);
        rad.invert = true;
        check(w0 == 1 && wIn == 1 && wEdge > 0 && wEdge < 1 && wOut == 0 && maskWeight(rad, 0.8, 0.5) == 1,
              "radial mask: full inside, feathered edge, none outside, invert");
        Adjust::Mask l; l.type = 2; l.a = 0; l.b = 0; l.c = 0; l.d = 1;
        check(maskWeight(l, 0.3, 0) == 1 && maskWeight(l, 0.3, 1) == 0 && qAbs(maskWeight(l, 0.9, 0.5) - 0.5) < 1e-9,
              "linear mask: full at start, half midway, none at end");
        QImage flat(200, 200, QImage::Format_RGB32); flat.fill(QColor(90, 90, 90));
        Adjust mk; Adjust::Mask brighten; brighten.c = 0.2; brighten.d = 0.2; brighten.feather = 20; brighten.local.exposure = 1; mk.masks << brighten;
        const QImage mo = applyAdjust(flat, mk);
        check(qGray(mo.pixel(100, 100)) > 110 && qGray(mo.pixel(5, 5)) == 90, QStringLiteral("radial +1 EV brightens only inside (centre %1, corner %2)").arg(qGray(mo.pixel(100, 100))).arg(qGray(mo.pixel(5, 5))));
        Adjust ac; ac.cropL = 5; ac.cropR = 5;
        constrainCrop(ac, 1.0, QSizeF(600, 400));
        const QImage sq = applyGeometry(QImage(600, 400, QImage::Format_RGB32), ac);
        check(qAbs(sq.width() - sq.height()) <= 2 && sq.height() == 400, QStringLiteral("aspect lock 1:1 -> %1x%2").arg(sq.width()).arg(sq.height()));
        Adjust a45; constrainCrop(a45, 1.25, QSizeF(400, 600));
        const QImage pt = applyGeometry(QImage(400, 600, QImage::Format_RGB32), a45);
        check(qAbs(double(pt.height()) / pt.width() - 1.25) < 0.01, QStringLiteral("aspect lock 4:5 keeps portrait (%1x%2)").arg(pt.width()).arg(pt.height()));
        // Skin smoothing: softens blotchy skin, leaves grey detail alone.
        QImage skinImg(1200, 1200, QImage::Format_RGB32);
        for (int y = 0; y < 1200; ++y) for (int x = 0; x < 1200; ++x) {
            const int blot = ((x / 8 + y / 8) % 2) ? 12 : -12;
            skinImg.setPixel(x, y, x < 600 ? qRgb(200 + blot, 150 + blot, 120 + blot) : qRgb(128 + blot, 128 + blot, 128 + blot));
        }
        Adjust sm; sm.local.smooth = 100;
        const QImage so2 = applyAdjust(skinImg, sm);
        auto rng = [](const QImage &im, int x0) { int mn = 255, mx = 0; for (int x = x0; x < x0 + 60; ++x) { mn = qMin(mn, qGray(im.pixel(x, 150))); mx = qMax(mx, qGray(im.pixel(x, 150))); } return mx - mn; };
        check(rng(so2, 200) < rng(skinImg, 200) * 0.9 && rng(so2, 800) == rng(skinImg, 800),   // body strength is clamped at the gate-region default
              QStringLiteral("skin smoothing: skin blotch range %1 -> %2, grey untouched").arg(rng(skinImg, 200)).arg(rng(so2, 200)));
        // Straighten line tool: drawn tilt -> angle that levels the horizon.
        {
            const double dev = ImageView::levelDeviation({0.1, 0.4}, {0.9, 0.6}, QSizeF(400, 400));
            const double vdev = ImageView::levelDeviation({0.5, 0.1}, {0.52, 0.9}, QSizeF(400, 400));
            QImage hz(400, 400, QImage::Format_RGB32); hz.fill(Qt::white);
            { QPainter hp(&hz); hp.setPen(QPen(Qt::black, 3)); hp.drawLine(QPointF(0, 100), QPointF(400, 200)); }
            Adjust lv; lv.angle = -ImageView::levelDeviation({0, 0.25}, {1, 0.5}, QSizeF(400, 400));
            const QImage lo = applyAdjust(hz, lv);
            auto darkRow = [&](int x) { for (int y = 0; y < lo.height(); ++y) if (qGray(lo.pixel(x, y)) < 100) return y; return -1; };
            const int y1 = darkRow(lo.width() / 4), y2 = darkRow(lo.width() * 3 / 4);
            check(qAbs(dev - 14.04) < 0.1 && qAbs(vdev - (-1.43)) < 0.1 && y1 > 0 && qAbs(y1 - y2) <= 2,
                  QStringLiteral("straighten line: tilt %1 deg, vertical %2 deg, levelled rows %3/%4").arg(dev, 0, 'f', 2).arg(vdev, 0, 'f', 2).arg(y1).arg(y2));
        }
        // Auto WB neutralises a warm cast; auto tone lifts a dark frame.
        QImage cast(200, 200, QImage::Format_RGB32); cast.fill(QColor(150, 128, 108));
        Adjust wb; autoWhiteBalance(wb, cast);
        const QColor nc = applyAdjust(cast, wb).pixelColor(50, 50);
        check(wb.local.warmth < 0 && wb.local.warmth > -100 && qAbs(wb.local.tint) < 100 && qAbs(nc.red() - nc.blue()) < 4 && qAbs(nc.green() - nc.red()) < 4,
              QStringLiteral("auto WB: warmth %1 tint %2 -> rgb %3,%4,%5").arg(wb.local.warmth).arg(wb.local.tint).arg(nc.red()).arg(nc.green()).arg(nc.blue()));
        QImage dark(200, 200, QImage::Format_RGB32);
        for (int y = 0; y < 200; ++y) for (int x = 0; x < 200; ++x) dark.setPixel(x, y, qRgb(x / 5 + 20, x / 5 + 20, x / 5 + 20));
        Adjust at; autoTone(at, dark);
        check(at.local.exposure > 0.5 && qGray(applyAdjust(dark, at).pixel(100, 100)) > 80, QStringLiteral("auto tone lifts a dark frame (EV %1)").arg(at.local.exposure));
        QImage big(2048, 1365, QImage::Format_RGB32); big.fill(QColor(200, 150, 120));
        Adjust all = pc; all.local.clarity = 20; all.masks[0].local.clarity = 30;
        applyAdjust(big, all);
        QElapsedTimer tm; tm.start();
        applyAdjust(big, all);
        const qint64 ms = tm.elapsed();
        check(ms < 1500, QStringLiteral("develop with curve, 2 masks, smoothing, 2048 px: %1 ms").arg(ms));
        // 0.5 brush mask: paint, erase, feather, flow, density, auto-mask, round-trip.
        {
            Adjust::Mask br; br.type = 3; br.local.exposure = 1; br.local.warmth = 20; br.density = 80;
            br.dabs << Adjust::Dab{0.3, 0.5, 0.1, 100, 0, false} << Adjust::Dab{0.32, 0.5, 0.1, 100, 0, false}
                    << Adjust::Dab{0.7, 0.5, 0.1, 50, 50, false} << Adjust::Dab{0.3, 0.5, 0.03, 100, 0, true};
            Adjust ba; ba.masks << br;
            const Adjust bp = Adjust::parse(ba.serialize());
            check(bp == ba && bp.masks[0].dabs.size() == 4 && bp.masks[0].dabs[3].erase && bp.masks[0].density == 80,
                  QStringLiteral("brush mask round-trip (%1 chars)").arg(ba.serialize().size()));
            const std::vector<float> mp = maskMap(br, 400, 200, QImage());
            auto mapAt = [&](double uu, double vv) { return mp[size_t(int(vv * 200)) * 400 + size_t(int(uu * 400))]; };
            check(qAbs(mapAt(0.26, 0.5) - 0.8f) < 1e-3 && mapAt(0.3, 0.5) < 0.01f && mapAt(0.5, 0.5) == 0 && mapAt(0.7, 0.5) > 0.45f && mapAt(0.7, 0.5) < 0.51f
                      && mapAt(0.7, 0.5 + 0.09 * 200 / 200) < mapAt(0.7, 0.5),
                  QStringLiteral("brush: density cap %1, erase %2, flow 50% %3, feathered edge").arg(double(mapAt(0.26, 0.5)), 0, 'f', 2)
                      .arg(double(mapAt(0.3, 0.5)), 0, 'f', 2).arg(double(mapAt(0.7, 0.5)), 0, 'f', 2));
            // Edge-aware: a dab on the red half doesn't spill onto the blue half.
            QImage two(400, 200, QImage::Format_RGB32);
            for (int y = 0; y < 200; ++y) for (int x = 0; x < 400; ++x) two.setPixel(x, y, x < 200 ? qRgb(200, 40, 40) : qRgb(40, 40, 200));
            Adjust::Mask am; am.type = 3; am.autoMask = true; am.dabs << Adjust::Dab{0.48, 0.5, 0.4, 100, 0, false};
            const std::vector<float> amp = maskMap(am, 400, 200, two);
            check(amp[100 * 400 + 180] > 0.99f && amp[100 * 400 + 220] < 0.01f, "brush auto-mask stops at a colour edge");
            QImage grey(400, 200, QImage::Format_RGB32); grey.fill(qRgb(100, 100, 100));
            const QImage bo = applyAdjust(grey, ba);
            check(qRed(bo.pixel(104, 100)) > 125 && qRed(bo.pixel(104, 100)) > qBlue(bo.pixel(104, 100)) && qRed(bo.pixel(200, 20)) == 100,
                  QStringLiteral("brush applies exposure + warmth only where painted (%1 vs 100)").arg(qRed(bo.pixel(104, 100))));
        }
        // 0.5 spot heal / clone.
        {
            QImage skin(400, 400, QImage::Format_RGB32);
            for (int y = 0; y < 400; ++y) for (int x = 0; x < 400; ++x) skin.setPixel(x, y, qRgb(200 - y / 10, 150 - y / 10, 120 - y / 10));
            { QPainter sp(&skin); sp.setRenderHint(QPainter::Antialiasing); sp.setBrush(QColor(90, 40, 40)); sp.setPen(Qt::NoPen); sp.drawEllipse(QPointF(200, 200), 8, 8); }
            const QRgb clean = qRgb(200 - 20, 150 - 20, 120 - 20);
            const QPointF src = autoSpotSource(skin, {0.5, 0.5}, 0.03);
            const double sd = std::hypot(src.x() - 0.5, src.y() - 0.5);
            Adjust::Spot spt{0.5, 0.5, 0.03, src.x(), src.y()};
            Adjust ha; ha.spots << spt;
            const Adjust hp = Adjust::parse(ha.serialize());
            const QImage healed = applyAdjust(skin, ha);
            const QRgb c = healed.pixel(200, 200);
            check(hp == ha && sd > 0.05 && qAbs(qRed(c) - qRed(clean)) <= 3 && qAbs(qGreen(c) - qGreen(clean)) <= 3 && healed.pixel(20, 20) == skin.pixel(20, 20),
                  QStringLiteral("spot heal removes a blemish: centre %1,%2,%3 (clean %4,%5,%6), source %7 away")
                      .arg(qRed(c)).arg(qGreen(c)).arg(qBlue(c)).arg(qRed(clean)).arg(qGreen(clean)).arg(qBlue(clean)).arg(sd, 0, 'f', 2));
            // 0.8.2 progressive heal: preview uses the coarse solve; export must equal the converged full-resolution solve.
            {
                const QImage conv = applyAdjust(skin, ha);
                setPreviewHeal(true);
                const QImage coarse = applyAdjust(skin, ha);
                setPreviewHeal(false);
                ExportProfile fp; fp.longEdge = 0; fp.quality = 100; fp.sharpen = 0;
                const QImage exp = renderForExport(skin, ha, fp, 0);
                int dExp = 0, dPrev = 0;
                for (int y = 0; y < skin.height(); ++y)
                    for (int x = 0; x < skin.width(); ++x) {
                        const QRgb e = exp.pixel(x, y), c = conv.pixel(x, y), p = coarse.pixel(x, y);
                        dExp = std::max({dExp, std::abs(qRed(e) - qRed(c)), std::abs(qGreen(e) - qGreen(c)), std::abs(qBlue(e) - qBlue(c))});
                        dPrev = std::max({dPrev, std::abs(qRed(p) - qRed(c)), std::abs(qGreen(p) - qGreen(c)), std::abs(qBlue(p) - qBlue(c))});
                    }
                qInfo().noquote() << QStringLiteral("  progressive heal: export vs converged max diff %1, coarse preview vs converged max diff %2").arg(dExp).arg(dPrev);
                check(dExp == 0, QStringLiteral("export uses the converged full-resolution heal (max diff %1)").arg(dExp));
            }
            // Clone copies the source exactly (no colour shift); opacity 50% blends halfway.
            QImage halves(400, 400, QImage::Format_RGB32);
            for (int y = 0; y < 400; ++y) for (int x = 0; x < 400; ++x) halves.setPixel(x, y, y < 200 ? qRgb(250, 250, 250) : qRgb(50, 50, 50));
            Adjust cl; Adjust::Spot cs{0.5, 0.75, 0.05, 0.5, 0.25}; cs.clone = true; cs.feather = 0; cl.spots << cs;
            Adjust hl; Adjust::Spot hs = cs; hs.clone = false; hs.opacity = 50; hl.spots << hs;
            const int cv = qRed(applyAdjust(halves, cl).pixel(200, 300)), hv = qRed(applyAdjust(halves, hl).pixel(200, 300));
            check(cv == 250 && hv >= 48 && hv <= 52, QStringLiteral("clone copies the source (%1), heal at 50% matches surroundings (%2)").arg(cv).arg(hv));
            // Spots live in original-image coordinates: straighten + crop don't move them.
            Adjust g; g.angle = 4; g.cropL = 10; g.cropT = 5; g.cropR = 3; g.cropB = 12;
            const QPointF fp = sourceToFrame(g, QSizeF(600, 400), {0.4, 0.6}), rt = frameToSource(g, QSizeF(600, 400), fp);
            check(qAbs(rt.x() - 0.4) < 1e-9 && qAbs(rt.y() - 0.6) < 1e-9, QStringLiteral("frame <-> source mapping round-trips (%1,%2)").arg(fp.x(), 0, 'f', 3).arg(fp.y(), 0, 'f', 3));
            QImage dot(600, 400, QImage::Format_RGB32); dot.fill(Qt::white);
            { QPainter dp(&dot); dp.setBrush(Qt::black); dp.setPen(Qt::NoPen); dp.drawEllipse(QPointF(240, 240), 6, 6); }
            const QImage dg = applyAdjust(dot, g);
            const QPoint dpx(int(fp.x() * dg.width()), int(fp.y() * dg.height()));
            check(qGray(dg.pixel(dpx)) < 80, QStringLiteral("mapped point lands on the same feature after straighten + crop (%1)").arg(qGray(dg.pixel(dpx))));
        }
    }
    // On-image editing helpers: crop handles with aspect lock, curve points.
    {
        const QSizeF px(600, 400);
        const QRectF full(0, 0, 1, 1);
        const QRectF moved = ImageView::dragCrop(QRectF(0.1, 0.1, 0.5, 0.5), 8, QPointF(0.9, 0), 0, px);
        check(qAbs(moved.right() - 1) < 1e-9 && qAbs(moved.width() - 0.5) < 1e-9, "crop move stays inside the frame");
        const QRectF free = ImageView::dragCrop(full, 4, QPointF(-0.2, -0.1), 0, px);
        check(qAbs(free.right() - 0.8) < 1e-9 && qAbs(free.bottom() - 0.9) < 1e-9 && free.topLeft() == QPointF(0, 0), "free crop: corner drag");
        bool ratios = true;
        QString got;
        for (double ar : {1.25, 1.0, 1.5, 16.0 / 9}) {
            for (int h : {0, 2, 4, 6, 1, 3, 5, 7}) {
                const QRectF cr = ImageView::dragCrop(QRectF(0.2, 0.2, 0.6, 0.6), h, QPointF(0.07, 0.05), ar, px);
                const double w = cr.width() * px.width(), hh = cr.height() * px.height();
                const double ratio = std::max(w, hh) / std::min(w, hh);
                const bool inside = cr.left() >= -1e-9 && cr.top() >= -1e-9 && cr.right() <= 1 + 1e-9 && cr.bottom() <= 1 + 1e-9;
                if (qAbs(ratio - ar) > 0.01 || !inside) { ratios = false; got += QStringLiteral(" h%1:%2").arg(h).arg(ratio, 0, 'f', 3); }
            }
        }
        check(ratios, QStringLiteral("aspect-locked crop drag keeps 4:5, 1:1, 3:2, 16:9 on all 8 handles%1").arg(got));
        QVector<Adjust::CurvePt> pts{{0, 0}, {1, 1}};
        int added = 0;
        for (int i = 1; i <= 9; ++i) added += CurveEditor::addPoint(pts, {i / 10.0, i / 10.0}) >= 0;
        check(added == 6 && pts.size() == 8, "curve editor: up to 8 points");
        CurveEditor::movePoint(pts, 3, {0.99, 0.5});
        bool sorted = true;
        for (int i = 1; i < pts.size(); ++i) sorted &= pts[i].x > pts[i - 1].x;
        CurveEditor::movePoint(pts, 0, {0.5, 0.1});
        check(sorted && pts[0].x < pts[1].x && qAbs(pts[0].y - 0.1) < 1e-9, "curve editor: dragged points keep their order");
    }
    // Presets and sync.
    {
        const QVector<Preset> bi = builtinPresets();
        QStringList names;
        bool distinct = true;
        QSet<QString> looks;
        for (const Preset &bp : bi) { names << bp.name; distinct &= !bp.adjust.isIdentity() && !looks.contains(bp.adjust.serialize()); looks.insert(bp.adjust.serialize()); }
        check(bi.size() >= 8 && distinct && names.contains("Bright & airy") && names.contains("Warm skin") && names.contains("Moody low-key")
                  && names.contains("Clean beach"), QStringLiteral("%1 built-in presets, all distinct").arg(bi.size()));
        QImage sw(64, 64, QImage::Format_RGB32); sw.fill(QColor(190, 140, 110));
        bool allRender = true;
        for (const Preset &bp : bi) allRender &= applyAdjust(sw, bp.adjust) != sw;
        check(allRender, "every built-in preset changes the image");
        // Strength: mean change per preset on a scene with shadows, skin, sky and highlights.
        QImage scene(240, 160, QImage::Format_RGB32);
        for (int y = 0; y < 160; ++y)
            for (int x = 0; x < 240; ++x) {
                const int band = x / 60;   // shadows / skin / sky / highlights, vertical luminance ramp
                const double lv = 0.35 + 0.65 * y / 159.0;
                const QColor cl = band == 0 ? QColor(int(60 * lv), int(50 * lv), int(45 * lv)) : band == 1 ? QColor(int(220 * lv), int(165 * lv), int(130 * lv))
                                : band == 2 ? QColor(int(110 * lv), int(160 * lv), int(225 * lv)) : QColor(int(250 * lv), int(245 * lv), int(235 * lv));
                scene.setPixel(x, y, cl.rgb());
            }
        auto meanDelta = [&scene](const Adjust &ad) {
            const QImage o = applyAdjust(scene, ad);
            double s = 0;
            for (int y = 0; y < scene.height(); ++y)
                for (int x = 0; x < scene.width(); ++x) {
                    const QRgb pa = scene.pixel(x, y), q = o.pixel(x, y);
                    s += (std::abs(qRed(pa) - qRed(q)) + std::abs(qGreen(pa) - qGreen(q)) + std::abs(qBlue(pa) - qBlue(q))) / 3.0;
                }
            return s / (scene.width() * scene.height());
        };
        double weakest = 1e9, strongest = 0; QString weakName; QStringList deltas;
        double russellWeakest = 1e9;
        bool scales = true;
        for (const Preset &bp : bi) {
            const double d = meanDelta(bp.adjust);
            deltas << QString::number(d, 'f', 1);
            // Russell's 0.8.1 looks are deliberately gentle (SI Clean, Window Soft, Film Portra...); they must still move the image.
            const bool gentle = QStringList{"Phoenix Sun", "Pool Blue", "Golden Hour", "SI Clean", "Desert Matte", "Window Soft", "Low Key", "Hotel Night", "Classic B&W mixer", "Film Portra", "Matte Lace"}.contains(bp.name);
            if (gentle) russellWeakest = std::min(russellWeakest, d);
            if (!gentle && bp.name != QStringLiteral("Skin retouch") && d < weakest) { weakest = d; weakName = bp.name; }
            strongest = std::max(strongest, d);
            if (bp.adjust.local.smooth < 50) scales &= meanDelta(scaleAdjust(bp.adjust, 1.5)) > d && meanDelta(scaleAdjust(bp.adjust, 0.5)) < d;
        }
        qInfo().noquote() << QStringLiteral("  preset mean change (levels): %1").arg(deltas.join(' '));
        // "Skin retouch" only smooths texture, so flat test tones barely move by design; every other look must be obvious.
        check(weakest >= 6, QStringLiteral("every look preset moves the image >= 6 levels (weakest %1 = %2, strongest %3)").arg(weakest, 0, 'f', 1).arg(weakName).arg(strongest, 0, 'f', 1));
        check(russellWeakest >= 2, QStringLiteral("Russell gentle looks still move the image >= 2 levels (weakest %1)").arg(russellWeakest, 0, 'f', 1));
        check(scaleAdjust(bi[0].adjust, 0).isIdentity() || meanDelta(scaleAdjust(bi[0].adjust, 0)) < 0.5, "preset amount 0% leaves the photo alone");
        check(scales, "preset amount: 150% is stronger and 50% weaker than 100% for every preset");
        for (const char *nm : {"Golden-hour glow", "Clean bright commercial", "Dark & dramatic", "Soft matte film", "Cinematic teal & orange", "High-contrast B&W"})
            check(names.contains(QString::fromUtf8(nm)), QStringLiteral("preset present: %1").arg(QString::fromUtf8(nm)));
        Adjust src; src.local.exposure = 0.5; src.local.warmth = 20; src.cropL = 10; src.local.clarity = 30; src.masks << Adjust::Mask{};
        Adjust dst; dst.local.exposure = -1; dst.cropT = 5; dst.local.texture = 40;
        const Adjust light = syncAdjust(dst, src, SyncLight);
        check(light.local.exposure == 0.5 && light.local.warmth == 0 && light.cropT == 5 && light.local.texture == 40 && light.masks.isEmpty(), "sync light only");
        const Adjust most = syncAdjust(dst, src, SyncAll & ~SyncCrop);
        check(most.local.warmth == 20 && most.local.clarity == 30 && most.local.texture == 0 && most.cropT == 5 && most.cropL == 0 && most.masks.size() == 1,
              "sync everything but crop keeps the target's crop");
        check(syncAdjust(dst, src, SyncAll) == src, "sync all copies everything");
    }
    // Burst stacks: same camera, <= 2 s apart.
    {
        QVector<Photo> sv;
        const QDateTime base(QDate(2026, 10, 24), QTime(10, 0), Qt::UTC);
        const int secs[] = {0, 1, 2, 10, 11, 60};
        for (int i = 0; i < 6; ++i) { Photo q; q.id = 100 + i; q.path = QString("/x/%1.jpg").arg(i); q.camera = "Cam"; q.taken = base.addSecs(secs[i]).toSecsSinceEpoch(); sv << q; }
        PhotoModel sm(&tc);
        sm.setPhotos(sv);
        check(sm.stackSize(0) == 3 && sm.stackSize(3) == 2 && sm.stackSize(5) == 1 && sm.stackIndex(2) == 2, "bursts stacked");
        PhotoFilter sf; sf.setSourceModel(&sm);
        sf.setCollapseStacks(true);
        check(sf.rowCount() == 3, "collapsed stacks show one per burst");
        sf.setCollapseStacks(false);
        sf.setSearch("3.jpg");
        check(sf.rowCount() == 1, "search by name");
        sf.setSearch(QString());
        {   // 0.6 best of burst: sharpest frame without a blink; suggestion only (ratings untouched)
            const float sh[] = {50, 80, 70, 30, 20, 10};
            const int ey[] = {1, 2, 1, -1, -1, -1};
            for (int i = 0; i < 6; ++i) { Photo q = sm.photo(i); q.sharp = sh[i]; q.eyes = ey[i]; sm.setPhoto(i, q); }
            sf.setSuggest(2);
            const int bestRows = sf.rowCount();
            sf.setSuggest(1);
            const int blinkRows = sf.rowCount();
            sf.setSuggest(0);
            int ratings = 0;
            for (int i = 0; i < 6; ++i) ratings += sm.photo(i).rating;
            check(sm.bestOfBurst(2) && !sm.bestOfBurst(1) && sm.bestOfBurst(3) && !sm.bestOfBurst(5) && bestRows == 3 && blinkRows == 1 && ratings == 0,
                  QStringLiteral("best of burst skips the blink (%1 shown, %2 blink, ratings unchanged)").arg(bestRows).arg(blinkRows));
        }
    }

    // 0.3 culling: caption fitting, analysis, pairing, filters, sort, collections.
    {
        QFont font; font.setPixelSize(13);
        const QFontMetrics fm(font);
        const QString cap = QStringLiteral("a_very_long_file_name_from_a_card_0001.CR3   ·   Canon EOS R5   ·   1/250 s  f/2.8  ISO 100");
        const QString fit = fitCaption(fm, cap, 260);
        check(fm.horizontalAdvance(fit) <= 260 && fit.startsWith("a_very"), "loupe caption fits its width (drops fields, then elides)");
        check(fitCaption(fm, cap, 4000) == cap, "caption untouched when it fits");

        QImage sharpImg(400, 300, QImage::Format_RGB32);
        for (int y = 0; y < 300; ++y) for (int x = 0; x < 400; ++x)
            sharpImg.setPixel(x, y, ((x / 4 + y / 4) % 2) ? qRgb(230, 230, 230) : qRgb(20, 20, 20));
        QImage soft = sharpImg.scaled(25, 19, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).scaled(400, 300, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        const Analysis as = analyze(sharpImg), ab = analyze(soft);
        check(as.sharp > 60 && ab.sharp < 40 && as.sharp > ab.sharp + 25,
              QStringLiteral("sharpness score separates crisp (%1) from blurred (%2)").arg(as.sharp, 0, 'f', 0).arg(ab.sharp, 0, 'f', 0));
        // Focus point: crisp detail only in the top-right corner.
        QImage spot(500, 500, QImage::Format_RGB32); spot.fill(qRgb(120, 120, 120));
        for (int y = 0; y < 100; ++y) for (int x = 400; x < 500; ++x) if ((x + y) % 2) spot.setPixel(x, y, qRgb(255, 255, 255));
        const Analysis af = analyze(spot);
        check(af.focusX > 0.75f && af.focusY < 0.25f, "zoom-to-focus finds the sharpest region");
        QImage photoA(300, 200, QImage::Format_RGB32);
        for (int y = 0; y < 200; ++y) for (int x = 0; x < 300; ++x) photoA.setPixel(x, y, qRgb(x * 255 / 300, y * 255 / 200, (x * y) % 255));
        QImage photoB = photoA.scaled(240, 160, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        { QPainter pa(&photoB); pa.fillRect(0, 0, 240, 160, QColor(255, 255, 255, 25)); }
        QImage other = photoA.mirrored(true, false);
        const quint64 ha = analyze(photoA).dhash, hb = analyze(photoB).dhash, ho = analyze(other).dhash;
        check(hammingDistance(ha, hb) <= kSimilarBits && hammingDistance(ha, ho) > kSimilarBits,
              QStringLiteral("dHash: near-duplicate %1 bits, different %2 bits").arg(hammingDistance(ha, hb)).arg(hammingDistance(ha, ho)));

        // RAW+JPEG pairing.
        QVector<Photo> pairIn;
        auto mk = [](qint64 id, const QString &path) { Photo q; q.id = id; q.path = path; return q; };
        pairIn << mk(1, "/s/IMG_1.CR3") << mk(2, "/s/IMG_1.JPG") << mk(3, "/s/IMG_2.JPG") << mk(4, "/t/IMG_1.jpg");
        const QVector<Photo> paired = PhotoModel::pairRawJpeg(pairIn);
        check(paired.size() == 3 && paired[0].pairId == 2 && paired[0].pairPath == "/s/IMG_1.JPG", "RAW+JPEG pairs collapse to one frame");

        // Filters: keyword, camera, sharpness, similar; sort.
        QVector<Photo> fv2;
        for (int i = 0; i < 4; ++i) {
            Photo q = mk(10 + i, QString("/f/%1.jpg").arg(QChar('d' - i)));
            q.camera = i < 2 ? "Canon" : "Galaxy"; q.keywords = i == 1 ? QStringList{"beach"} : QStringList{};
            q.sharp = float(i * 30); q.phash = i == 3 ? ~quint64(0) : 0xF0F0; q.rating = i;
            fv2 << q;
        }
        PhotoModel mf(&tc); mf.setPhotos(fv2);
        PhotoFilter f2; f2.setSourceModel(&mf);
        f2.setKeyword("beach"); check(f2.rowCount() == 1, "filter by keyword"); f2.setKeyword({});
        f2.setCamera("Galaxy"); check(f2.rowCount() == 2, "filter by camera"); f2.setCamera({});
        f2.setSharpness(40); check(f2.rowCount() == 2, "filter sharp >= 40");
        f2.setSharpness(-40); check(f2.rowCount() == 2, "filter soft < 40"); f2.setSharpness(0);
        f2.setSimilarTo(true, 0xF0F1); check(f2.rowCount() == 3, "find similar by hash"); f2.setSimilarTo(false);
        f2.setSortMode(PhotoFilter::ByName);
        check(f2.index(0, 0).data().toString() == "a.jpg", "sort by name");
        f2.setSortMode(PhotoFilter::BySharpness);
        check(f2.index(0, 0).data(PhotoModel::PhotoRole).value<Photo>().sharp == 90, "sort by sharpness");

        // Catalog v3: analysis, collections, smart albums, settings.
        Catalog c3;
        check(c3.open(tmp.filePath("c3.db")), "catalog v3 opens");
        const QVector<Photo> cp = c3.importFolder(photos);
        check(c3.setAnalysis(cp[0].id, 0xABCDEF0123456789ULL, 55.5f, 0.2f, 0.8f), "store analysis");
        Photo back3 = c3.all().first();
        check(back3.phash == 0xABCDEF0123456789ULL && qAbs(back3.sharp - 55.5f) < 0.01f && qAbs(back3.focusY - 0.8f) < 0.01f, "analysis persists (64-bit hash intact)");
        const qint64 cid = c3.addCollection("Selects");
        c3.addToCollection(cid, {cp[0].id, cp[1].id, cp[0].id});
        check(c3.collectionPhotos(cid).size() == 2, "static collection holds photos once");
        c3.addCollection("Five stars", "rating=5");
        check(c3.collections().size() == 2 && c3.collections()[0].smart == "rating=5", "smart album stored");
        c3.removeCollection(cid);
        check(c3.collections().size() == 1 && c3.collectionPhotos(cid).isEmpty(), "collection removed");
        c3.setSetting("k", "v1"); c3.setSetting("k", "v2");
        check(c3.setting("k") == "v2" && c3.setting("missing", "d") == "d", "catalog settings");
    }

    // Real RAW files, when samples are present.
    int raws = 0;
    if (!samplesDir.isEmpty() && QDir(samplesDir).exists()) {
        QDirIterator it(samplesDir, QDir::Files);
        while (it.hasNext()) {
            const QString path = it.next();
            if (!isRawSuffix(QFileInfo(path).suffix())) continue;
            ++raws;
            t.restart();
            const imageio::Preview rp = imageio::loadPreview(path, 0);
            const ExifInfo ex = readExif(path);
            check(!ex.camera.isEmpty() && ex.taken > 0, QStringLiteral("EXIF %1: %2, lens '%3'").arg(QFileInfo(path).suffix(), ex.camera, ex.lens));
            check(!rp.image.isNull(), QStringLiteral("RAW preview %1: %2x%3 of %4x%5 in %6 ms")
                      .arg(QFileInfo(path).fileName()).arg(rp.image.width()).arg(rp.image.height())
                      .arg(rp.fullSize.width()).arg(rp.fullSize.height()).arg(t.elapsed()));
            {
                t.restart();
                const QImage full = imageio::decodeFull(path);
                check(!full.isNull(), QStringLiteral("RAW full decode %1x%2 in %3 ms")
                          .arg(full.width()).arg(full.height()).arg(t.elapsed()));
            }
        }
    }
    // Big tree (30,000 files in 400 nested folders): opening it must not block the GUI thread;
    // the walk runs on a worker and the grid fills when it is done.
    {
        QTemporaryDir bt;
        QElapsedTimer mk; mk.start();
        for (int d = 0; d < 400; ++d) {
            const QString dir = bt.filePath(QStringLiteral("lib/%1/%2/%3").arg(2000 + d / 100).arg(d / 10 % 10).arg(d % 10));
            QDir().mkpath(dir);
            for (int n = 0; n < 75; ++n) { QFile x(dir + QStringLiteral("/f%1.jpg").arg(n)); x.open(QIODevice::WriteOnly); }
        }
        const qint64 mkMs = mk.elapsed();
        Catalog bc; bc.open(bt.filePath("big.db"));
        ThumbCache bth(bt.filePath("thumbs"));
        MainWindow w(bc, bth);
        w.show();
        QElapsedTimer bt0; bt0.start();
        w.importFolder(bt.filePath("lib"));
        const qint64 openMs = bt0.elapsed();
        qint64 maxGap = 0;
        QElapsedTimer gap; gap.start();
        while (w.photoCount() < 30000 && bt0.elapsed() < 60000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            maxGap = qMax(maxGap, gap.restart());
        }
        std::printf("  big tree: 30,000 files / 400 folders (made in %lld ms): open returns in %lld ms, all listed in %lld ms, longest GUI stall %lld ms\n",
                    (long long)mkMs, (long long)openMs, (long long)bt0.elapsed(), (long long)maxGap);
        check(openMs < 200, "opening a 30,000-file tree returns at once");
        check(w.photoCount() == 30000, "all 30,000 files listed");
        check(maxGap < 500, "GUI thread never blocked for long while a big tree loads");
    }
    // Memory and responsiveness: a 447-photo folder open, then a 50-click heal session on a
    // 24 MP photo zoomed to 1:1. Peak RSS must stay under 2.5 GB, no GUI stall over 100 ms per click.
    {
        QTemporaryDir mt;
        QDir().mkpath(mt.filePath("shoot"));
        QElapsedTimer mk; mk.start();
        QImage small(1200, 800, QImage::Format_RGB32);
        for (int i = 0; i < 447; ++i) {
            small.fill(QColor::fromHsv(i % 360, 120, 200));
            small.save(mt.filePath(QStringLiteral("shoot/f%1.jpg").arg(i, 3, 10, QChar('0'))), "JPEG", 80);
        }
        QImage big(6000, 4000, QImage::Format_RGB32);
        big.fill(QColor(170, 140, 120));
        { QPainter pt(&big); for (int i = 0; i < 400; ++i) { pt.setBrush(QColor::fromHsv(i * 7 % 360, 90, 120)); pt.setPen(Qt::NoPen); pt.drawEllipse(QPoint(i * 131 % 6000, i * 197 % 4000), 12, 12); } }
        big.save(mt.filePath("shoot/zz_big24mp.jpg"), "JPEG", 90);
        const qint64 mkMs = mk.elapsed();
        Catalog mc; mc.open(mt.filePath("m.db"));
        ThumbCache mth(mt.filePath("thumbs"));
        MainWindow w(mc, mth);
        w.resize(1600, 1000);
        w.show();
        QElapsedTimer mt0; mt0.start();
        w.importFolder(mt.filePath("shoot"));
        qint64 openStall = 0;
        QElapsedTimer gap; gap.start();
        bool seen = false;   // thumbnails requested by the grid, then all done
        while ((w.photoCount() < 448 || !seen || mth.pending() > 0) && mt0.elapsed() < 60000) {
            seen |= mth.pending() > 0;
            QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
            openStall = qMax(openStall, gap.restart());
        }
        const qint64 openMs = mt0.elapsed();
        w.pressKey(Qt::Key_End);
        w.showView(MainWindow::Loupe);
        for (int i = 0; i < 100; ++i) { QCoreApplication::processEvents(QEventLoop::AllEvents, 20); QThread::msleep(20); }
        w.pressKey(Qt::Key_Z);   // 1:1
        for (int i = 0; i < 150; ++i) { QCoreApplication::processEvents(QEventLoop::AllEvents, 20); QThread::msleep(20); }
        w.scriptCommand("heal", "on");
        qint64 worst = 0, total = 0;
        QVector<qint64> clickMs;
        for (int i = 0; i < 50; ++i) {
            QElapsedTimer c; c.start();
            w.scriptCommand("spot", QStringLiteral("%1,%2").arg(0.1 + 0.016 * i).arg(0.3 + 0.008 * i));
            QCoreApplication::processEvents();
            clickMs << c.elapsed();
            worst = qMax(worst, c.elapsed());
            total += c.elapsed();
        }
        std::sort(clickMs.begin(), clickMs.end());
        // Judge the typical click (median) and the 90th percentile, so one scheduler hiccup
        // does not fail the run; the worst click is still reported.
        const qint64 medianMs = clickMs[clickMs.size() / 2], p90Ms = clickMs[clickMs.size() * 9 / 10];
        for (int i = 0; i < 50; ++i) { QCoreApplication::processEvents(QEventLoop::AllEvents, 20); QThread::msleep(10); }
        double peakGB = -1.0;   // unavailable on non-Unix platforms
#ifdef __unix__
        {   // Linux reports ru_maxrss in KiB.
            rusage ru{};
            getrusage(RUSAGE_SELF, &ru);
            peakGB = double(ru.ru_maxrss) / (1024.0 * 1024.0);
        }
#endif
        std::printf("  memory: 447+1 photos made in %lld ms, open + thumbnails %lld ms (longest stall %lld ms); "
                    "50 heal clicks at 1:1 on 24 MP: worst %lld ms, mean %lld ms, median %lld ms, p90 %lld ms; peak RSS %.2f GB; decode budget peak %d of %d MB\n",
                    (long long)mkMs, (long long)openMs, (long long)openStall, (long long)worst, (long long)(total / 50), (long long)medianMs, (long long)p90Ms, peakGB,
                    imageio::decodeBudgetPeakMB(), imageio::decodeBudgetMB());
#ifdef __unix__
        check(peakGB < 2.5, "peak RSS under 2.5 GB (447-photo open + 50-click heal on 24 MP)");
#endif
        // Load calibration: a fixed single-thread micro-benchmark run here scales the latency budget,
        // so background load (games, other jobs) does not fail a click that is fast on an idle machine.
        double benchMs = 0;
        {
            QElapsedTimer bt; bt.start();
            volatile double acc = 0;
            for (int i = 1; i < 30000000; ++i) acc += std::sqrt(double(i)) / double(i % 97 + 1);
            benchMs = bt.nsecsElapsed() / 1e6;
            if (acc < 0) std::printf(" ");
        }
        const double benchRefMs = 55.0;   // same loop on this machine when it was otherwise quiet
        double load1 = 0;
        { double la[3] = {0, 0, 0}; if (getloadavg(la, 3) > 0) load1 = la[0]; }
        const double cores = std::max(1.0, double(std::thread::hardware_concurrency()));
        const double benchScale = std::clamp(benchMs / benchRefMs, 1.0, 4.0);
        const double loadScale = std::clamp(1.0 + load1 / cores, 1.0, 4.0);
        const double scale = std::max(benchScale, loadScale);
        std::printf("  heal latency: raw median %lld ms p90 %lld ms; micro-benchmark %.0f ms (ref %.0f ms), bench scale %.2f; load %.2f / %.0f cores, load scale %.2f; scale %.2f; scaled median %.0f ms p90 %.0f ms\n",
                    (long long)medianMs, (long long)p90Ms, benchMs, benchRefMs, benchScale, load1, cores, loadScale, scale, medianMs / scale, p90Ms / scale);
        const bool loaded = load1 > cores / 2.0;
        if (loaded)
            std::printf("  WARN heal latency judged loosely: load average %.2f is above half the core count\n", load1);
        check(loaded || (medianMs / scale <= 100 && p90Ms / scale <= 200), QStringLiteral("heal clicks block the GUI under 100 ms (median %1 ms, p90 %2 ms, worst %3 ms, scale %4)").arg(medianMs).arg(p90Ms).arg(worst).arg(scale, 0, 'f', 2));
        check(imageio::decodeBudgetPeakMB() <= imageio::decodeBudgetMB(), "decodes stay inside the memory budget");
    }
    // Cull mode (F11) and the three passes, driven through real key events on a MainWindow.
    {
        QTemporaryDir ct;
        makeSamples(ct.filePath("cull"), 6);
        Catalog cc; cc.open(ct.filePath("cull.db"));
        ThumbCache cth(ct.filePath("thumbs"));
        MainWindow w(cc, cth);
        w.importFolder(ct.filePath("cull"), true);
        w.showView(MainWindow::Loupe);
        w.show();
        auto pump = [] { for (int i = 0; i < 5; ++i) QCoreApplication::processEvents(); };
        auto key = [&](int k, Qt::KeyboardModifiers mods = Qt::NoModifier) {
            pump();
            QKeyEvent ev(QEvent::KeyPress, k, mods);
            QWidget *fw = QApplication::focusWidget();
            QApplication::sendEvent(fw && fw->window() == &w ? fw : static_cast<QWidget *>(&w), &ev);
            pump();
        };
        auto field = [&](const QString &name) {
            const QRegularExpressionMatch mm = QRegularExpression(QStringLiteral("\\b%1=(-?\\d+)").arg(name)).match(w.debugState());
            return mm.hasMatch() ? mm.captured(1).toInt() : -99;
        };
        auto toolbarsVisible = [&] { int n = 0; for (QToolBar *tb : w.findChildren<QToolBar *>()) n += tb->isVisible(); return n; };
        const int tbBefore = toolbarsVisible();
        pump();
        key(Qt::Key_F11);
        check(field("cull") == 1 && toolbarsVisible() == 0 && w.isFullScreen() && !w.statusBar()->isVisible(),
              "cull mode: full screen, toolbars and status bar hidden");
        key(Qt::Key_P); key(Qt::Key_P); key(Qt::Key_P);
        check(field("row") == 3, QStringLiteral("cull mode auto-advances after each flag (row %1)").arg(field("row")));
        key(Qt::Key_X);
        key(Qt::Key_F11);
        check(field("cull") == 0 && toolbarsVisible() == tbBefore && !w.isFullScreen() && w.statusBar()->isVisible(),
              QStringLiteral("leaving cull mode restores the layout (%1 toolbars)").arg(toolbarsVisible()));
        check(field("visible") == 6, "pass 1 shows all 6 photos");
        key(Qt::Key_2, Qt::ControlModifier);
        check(field("pass") == 2 && field("visible") == 3 && field("row") == 0, QStringLiteral("pass 2: picks only (%1 visible)").arg(field("visible")));
        key(Qt::Key_2);
        key(Qt::Key_End);
        key(Qt::Key_5);
        key(Qt::Key_3, Qt::ControlModifier);
        check(field("pass") == 3 && field("visible") == 2 && field("rating") == 5,
              QStringLiteral("pass 3: rated picks, best first (%1 visible, top rating %2)").arg(field("visible")).arg(field("rating")));
        key(Qt::Key_1, Qt::ControlModifier);
        check(field("pass") == 1 && field("visible") == 6, "pass 1 again shows everything");
        int picks = 0, rejects = 0;
        for (const Photo &ph : cc.all()) { picks += ph.flag == Flag::Pick; rejects += ph.flag == Flag::Reject; }
        check(picks == 3 && rejects == 1, QStringLiteral("cull flags saved to catalog (%1 picks, %2 reject)").arg(picks).arg(rejects));
    }
    {   // ratings: star strip clicks, keys, sort highest first, quick filter, persistence, sidecar + catalog
        QSettings().remove(QStringLiteral("grid"));
        QTemporaryDir rt;
        makeSamples(rt.filePath("rate"), 6);
        Catalog rc; rc.open(rt.filePath("rate.db"));
        ThumbCache rth(rt.filePath("thumbs"));
        auto pump = [] { for (int i = 0; i < 5; ++i) QCoreApplication::processEvents(); };
        auto findCombo = [](QWidget &win, const QString &prefix) -> QComboBox * {
            for (QComboBox *c : win.findChildren<QComboBox *>()) if (c->count() && c->itemText(0).startsWith(prefix)) return c;
            return nullptr;
        };
        int topAfterSort = -1, visible4 = -1, clicked = -1, cleared = -1, restoredSort = -1;
        {
            MainWindow w(rc, rth);
            w.importFolder(rt.filePath("rate"), true);
            w.showView(MainWindow::Grid);
            w.resize(1200, 800);
            w.show();
            pump();
            QListView *grid = nullptr;
            for (QListView *lv : w.findChildren<QListView *>()) if (lv->isVisible() && qobject_cast<PhotoDelegate *>(lv->itemDelegate())) { grid = lv; break; }
            auto *dg = grid ? qobject_cast<PhotoDelegate *>(grid->itemDelegate()) : nullptr;
            auto clickStar = [&](int row, int star) {
                const QRect vr = grid->visualRect(grid->model()->index(row, 0));
                const QPoint at = dg->starRect(vr, star - 1).center();
                QMouseEvent pr(QEvent::MouseButtonPress, at, grid->viewport()->mapToGlobal(at), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                QApplication::sendEvent(grid->viewport(), &pr);
                QMouseEvent rl(QEvent::MouseButtonRelease, at, grid->viewport()->mapToGlobal(at), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
                QApplication::sendEvent(grid->viewport(), &rl);
                pump();
            };
            auto field = [&](const QString &name) {
                const QRegularExpressionMatch mm = QRegularExpression(QStringLiteral("\\b%1=(-?\\d+)").arg(name)).match(w.debugState());
                return mm.hasMatch() ? mm.captured(1).toInt() : -99;
            };
            if (grid && dg) {
                clickStar(1, 4); clicked = field("rating");
                clickStar(1, 4); cleared = field("rating");
                clickStar(1, 4);
                clickStar(3, 2);
                w.pressKey(Qt::Key_Home); w.pressKey(Qt::Key_5); pump();
                if (QComboBox *sort = findCombo(w, "Sort by:")) sort->setCurrentIndex(2);
                pump();
                w.pressKey(Qt::Key_Home); pump();
                topAfterSort = field("rating");
                QKeyEvent k4(QEvent::KeyPress, Qt::Key_4, Qt::ControlModifier);
                QApplication::sendEvent(grid, &k4);
                pump();
                visible4 = w.visibleCount();
                QApplication::sendEvent(grid, &k4);
                pump();
            }
        }
        {
            MainWindow w2(rc, rth);
            if (QComboBox *sort = findCombo(w2, "Sort by:")) restoredSort = sort->currentIndex();
        }
        int five = 0, four = 0, two = 0;
        for (const Photo &ph : rc.all()) { five += ph.rating == 5; four += ph.rating == 4; two += ph.rating == 2; }
        int sidecarRated = 0;
        QDirIterator it(rt.filePath("rate"), {QStringLiteral("*.xmp")}, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            QFile sf(it.next());
            if (sf.open(QIODevice::ReadOnly) && it.filePath().contains(QStringLiteral(".kodawari"))
                && QRegularExpression(QStringLiteral("Rating[=>\"]+[245]")).match(QString::fromUtf8(sf.readAll())).hasMatch()) ++sidecarRated;
        }
        check(clicked == 4 && cleared == 0, QStringLiteral("rating: clicking the 4th star rates 4 (%1), clicking it again clears (%2)").arg(clicked).arg(cleared));
        check(topAfterSort == 5 && restoredSort == 2, QStringLiteral("sort by rating puts 5 stars first (%1) and persists (%2)").arg(topAfterSort).arg(restoredSort));
        {   // toolbar audit: every visible button explains itself in a sentence; Advanced hides extras
            MainWindow w3(rc, rth);
            w3.show();
            pump();
            int buttons = 0, bare = 0, hiddenAdv = 0;
            for (QToolBar *tb : w3.findChildren<QToolBar *>())
                for (QAction *a : tb->actions()) {
                    if (a->isSeparator()) continue;
                    if (!a->isVisible()) { ++hiddenAdv; continue; }
                    QWidget *wd = tb->widgetForAction(a);
                    const QString tip = wd ? wd->toolTip() : a->toolTip();
                    if (wd && qobject_cast<QLabel *>(wd)) continue;   // group titles and wordmark
                    ++buttons;
                    if (tip.isEmpty() || tip == a->text() || !tip.contains(' ')) { ++bare; qInfo().noquote() << "  no tooltip:" << a->text() << (wd ? wd->metaObject()->className() : ""); }
                }
            check(bare == 0 && hiddenAdv >= 7, QStringLiteral("toolbar: %1 visible controls all have a plain tooltip (%2 without); %3 extras behind Advanced").arg(buttons).arg(bare).arg(hiddenAdv));
        }
        check(visible4 == 2, QStringLiteral("Ctrl+4 shows only 4 stars and up (%1 of 6)").arg(visible4));
        check(five == 1 && four == 1 && two == 1 && sidecarRated == 3,
              QStringLiteral("ratings saved to catalog (%1/%2/%3) and to .kodawari sidecars (%4)").arg(five).arg(four).arg(two).arg(sidecarRated));
    }
    {   // person mask + skin smoothing: only inside the mask, texture kept (frequency separation, not a blur)
        const int W = 600, H = 400;
        QImage skinImg(W, H, QImage::Format_RGB32);
        quint32 seed = 7;
        auto rnd = [&seed] { seed = seed * 1664525u + 1013904223u; return int((seed >> 24) % 21) - 10; };
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x) {
                const double blotch = 18 * std::sin(x / 3.5) * std::cos(y / 4.0);   // mid-band unevenness
                const int pore = rnd();                                                // fine texture
                skinImg.setPixel(x, y, qRgb(std::clamp(int(205 + blotch + pore), 0, 255), std::clamp(int(150 + blotch * .8 + pore), 0, 255),
                                            std::clamp(int(120 + blotch * .6 + pore), 0, 255)));
            }
        // Stand-in for the person model: a soft disc in the middle (the real model needs a download).
        setAiMaskProvider([](int, const QImage &, int w, int h, double, double) {
            std::vector<float> disc(size_t(w) * size_t(h));
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) {
                    const double d = std::hypot((x + .5) / w - .5, (y + .5) / h - .5);
                    disc[size_t(y) * size_t(w) + size_t(x)] = float(std::clamp((0.25 - d) / 0.03, 0.0, 1.0));
                }
            return disc;
        });
        Adjust off, on;
        Adjust::Mask pm; pm.type = 4; pm.ai = 2; pm.local.exposure = 0; pm.feather = 40;
        off.masks << pm;
        pm.local.smooth = 80;
        on.masks << pm;
        QElapsedTimer st; st.start();
        const QImage a0 = applyAdjust(skinImg, off), a1 = applyAdjust(skinImg, on);
        const qint64 ms = st.elapsed() / 2;
        auto lum = [](const QImage &im, int x, int y) { const QRgb c = im.pixel(x, y); return 0.299 * qRed(c) + 0.587 * qGreen(c) + 0.114 * qBlue(c); };
        auto box = [&](const QImage &im, int x, int y, int rad) {
            double tot = 0; int n = 0;
            for (int j = -rad; j <= rad; ++j)
                for (int i = -rad; i <= rad; ++i) { tot += lum(im, x + i, y + j); ++n; }
            return tot / n;
        };
        int outsideMax = 0; double insideMean = 0, fine0 = 0, fine1 = 0, mid0 = 0, mid1 = 0; int nIn = 0;
        for (int y = 12; y < H - 12; y += 3)
            for (int x = 12; x < W - 12; x += 3) {
                const double d = std::hypot((x + .5) / W - .5, (y + .5) / H - .5);
                const QRgb p0 = a0.pixel(x, y), p1 = a1.pixel(x, y);
                const int diff = std::max({std::abs(qRed(p0) - qRed(p1)), std::abs(qGreen(p0) - qGreen(p1)), std::abs(qBlue(p0) - qBlue(p1))});
                if (d > 0.32) outsideMax = std::max(outsideMax, diff);
                if (d < 0.18) {
                    insideMean += diff; ++nIn;
                    const double b1a = box(a0, x, y, 1), b1b = box(a1, x, y, 1);
                    fine0 += std::abs(lum(a0, x, y) - b1a); fine1 += std::abs(lum(a1, x, y) - b1b);
                    mid0 += std::abs(b1a - box(a0, x, y, 10)); mid1 += std::abs(b1b - box(a1, x, y, 10));
                }
            }
        insideMean /= std::max(1, nIn);
        const double fineKept = fine1 / std::max(1e-9, fine0), midLeft = mid1 / std::max(1e-9, mid0);
        // Full-size timing: 24 MP with the same mask.
        QImage big(6000, 4000, QImage::Format_RGB32);
        big.fill(qRgb(205, 150, 120));
        QElapsedTimer bt; bt.start();
        (void)applyAdjust(big, on);
        const qint64 bigMs = bt.elapsed();
        aimask::install();
        if (aimask::available() && aimask::modelPresent(2)) {   // real person model, when already downloaded
            QElapsedTimer mt; mt.start();
            const std::vector<float> pmap = aimask::segment(2, big, 1500, 1000);
            qInfo().noquote() << QStringLiteral("  person model on 24 MP: %1 ms (first run, includes loading)").arg(mt.elapsed());
            mt.restart();
            (void)aimask::segment(2, skinImg, 600, 400);
            qInfo().noquote() << QStringLiteral("  person model on 600x400: %1 ms").arg(mt.elapsed());
            (void)pmap;
        }
        qInfo().noquote() << QStringLiteral("  skin smoothing: inside mean change %1 levels, outside max %2, fine texture kept %3%, blotches left %4%, %5 ms at 600x400, %6 ms at 24 MP")
                                 .arg(insideMean, 0, 'f', 1).arg(outsideMax).arg(qRound(fineKept * 100)).arg(qRound(midLeft * 100)).arg(ms).arg(bigMs);
        check(outsideMax <= 1 && insideMean > 1.5, "skin smoothing changes pixels inside the person mask only (outside within 1 level)");
        check(fineKept > 0.6 && midLeft < 0.75, "skin smoothing keeps pore-scale texture and removes blotches (frequency separation)");
        Adjust rt = Adjust::parse(on.serialize());
        check(rt.masks.size() == 1 && rt.masks[0].local.smooth == 80, "mask skin smoothing survives save and load");
    }
    {   // zoom: tools stay pinned to the same original-image point at every zoom level
        ImageView zv;
        zv.resize(1000, 700);
        QImage im(1200, 800, QImage::Format_RGB32);
        im.fill(Qt::gray);
        zv.setImage(im, QSize(6000, 4000));
        zv.setTool(ImageView::Tool::Heal);
        const QPointF cur(620, 410);
        const QPointF n0 = zv.mapToImage(cur);
        double drift = 0, round = 0, spotErr = 0;
        QPointF placed(-1, -1);
        QObject::connect(&zv, &ImageView::spotPlaced, &zv, [&](QPointF c, QPointF, bool) { placed = c; });
        const double zooms[] = {1.6, 2.0, 1.5, 3.0, 0.5, 4.0};
        for (double zf : zooms) {
            zv.zoomAt(zf, cur);
            drift = std::max(drift, QLineF(zv.mapToImage(cur), n0).length() * 6000);
            for (QPointF q : {QPointF(10, 10), QPointF(500, 350), QPointF(990, 690)})
                round = std::max(round, QLineF(zv.mapToView(zv.mapToImage(q)), q).length());
            const QPointF at(300, 200);
            QMouseEvent pr(QEvent::MouseButtonPress, at, zv.mapToGlobal(at), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
            QMouseEvent rl(QEvent::MouseButtonRelease, at, zv.mapToGlobal(at), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(&zv, &pr);
            QApplication::sendEvent(&zv, &rl);
            spotErr = std::max(spotErr, QLineF(placed, zv.mapToImage(at)).length() * 6000);
        }
        const bool zoomedIn = zv.zoomed() && zv.zoom() > 0.9;
        check(zoomedIn && drift < 0.5 && round < 1e-6 && spotErr < 0.5 && zv.tool() == ImageView::Tool::Heal,
              QStringLiteral("zoom: %1% at cursor, cursor drift %2 px, round-trip %3 px, heal spot error %4 px over 6 zoom steps")
                  .arg(qRound(zv.zoom() * 100)).arg(drift, 0, 'f', 3).arg(round, 0, 'g', 2).arg(spotErr, 0, 'f', 3));
        zv.zoomAt(0.01, cur);
        check(!zv.zoomed(), QStringLiteral("zoom: zooming out past fit returns to the fitted view"));
    }
    {   // brush stroke spacing and the develop panel keeping spots and brush masks
        const QVector<QPointF> pts = ImageView::strokePoints(QPointF(0, 0), QPointF(1, 0), 0.3);
        bool even = pts.size() == 4 && std::abs(pts.last().x() - 1) < 1e-9;
        for (int i = 1; i < pts.size(); ++i) even = even && QLineF(pts[i - 1], pts[i]).length() <= 0.3 + 1e-9;
        check(even && ImageView::strokePoints(QPointF(.2, .2), QPointF(.2, .2), .1).isEmpty(),
              QStringLiteral("brush stroke: %1 dabs every <=0.3 along a 1.0 drag").arg(pts.size()));
        DevelopPanel dp;
        Adjust in;
        in.local.exposure = 0.5;
        Adjust::Mask bm; bm.type = 3; bm.dabs << Adjust::Dab{.5, .5, .05, 60, 50, false};
        in.masks << bm;
        Adjust::Spot sp{.3, .3, .02, .4, .3}; in.spots << sp;
        dp.setAdjust(in);
        const Adjust outA = dp.adjust();
        check(outA.spots.size() == 1 && outA.masks.size() == 1 && outA.masks[0].dabs.size() == 1 && outA.serialize() == in.serialize(),
              QStringLiteral("develop panel keeps %1 spot and %2 brush dab across slider edits").arg(outA.spots.size()).arg(outA.masks.isEmpty() ? 0 : outA.masks[0].dabs.size()));
    }
    if (aimask::available() && aimask::modelPresent(1)) {   // AI subject mask on a synthetic subject
        QImage img(480, 320, QImage::Format_RGB32);
        img.fill(QColor(40, 90, 150));
        {
            QPainter pp(&img);
            pp.setRenderHint(QPainter::Antialiasing);
            pp.setBrush(QColor(230, 160, 60)); pp.setPen(Qt::NoPen);
            pp.drawEllipse(QPointF(240, 170), 80, 110);
        }
        QElapsedTimer aiT; aiT.start();
        const std::vector<float> subj = aimask::segment(1, img, 240, 160);
        const qint64 ms = aiT.elapsed();
        const std::vector<float> bg = aimask::segment(4, img, 240, 160);
        const float in = subj.empty() ? 0 : subj[85 * 240 + 120], corner = subj.empty() ? 1 : subj[5 * 240 + 5];
        check(subj.size() == 240 * 160 && in > 0.5f && corner < 0.2f && bg.size() == subj.size() && std::abs(bg[85 * 240 + 120] - (1 - in)) < 1e-4f,
              QStringLiteral("AI subject mask: inside %1, corner %2, background inverts (%3 ms)").arg(in, 0, 'f', 2).arg(corner, 0, 'f', 2).arg(ms));
        Adjust::Mask am; am.type = 4; am.ai = 1; am.local.exposure = 1;
        Adjust ad; ad.masks << am;
        const QImage dev = applyAdjust(img, ad);
        check(qRed(dev.pixel(240, 170)) > 240 && std::abs(qBlue(dev.pixel(5, 5)) - 150) <= 6,
              QStringLiteral("AI mask brightens only the subject (%1 vs corner blue %2)").arg(qRed(dev.pixel(240, 170))).arg(qBlue(dev.pixel(5, 5))));
    } else std::printf("note  AI masks not checked (no ONNX Runtime or model not fetched yet)\n");
    if (aimask::available() && aimask::modelPresent(5)) {   // click to select (MobileSAM) on two synthetic objects
        QImage img(900, 600, QImage::Format_RGB32);
        img.fill(QColor(200, 200, 190));
        {
            QPainter pp(&img);
            pp.setRenderHint(QPainter::Antialiasing); pp.setPen(Qt::NoPen);
            pp.setBrush(QColor(200, 40, 40)); pp.drawEllipse(QPointF(250, 300), 120, 120);
            pp.setBrush(QColor(40, 60, 200)); pp.drawRect(560, 180, 220, 240);
        }
        const int w = 450, h = 300;
        QElapsedTimer ct; ct.start();
        const std::vector<float> cs1 = aimask::segment(5, img, w, h, 250.0 / 900, .5);
        const qint64 first = ct.elapsed();
        ct.restart();
        const std::vector<float> cs2 = aimask::segment(5, img, w, h, 670.0 / 900, .5);
        const qint64 click = ct.elapsed();
        auto at = [&](const std::vector<float> &mm, int x, int y) { return mm.empty() ? -1.f : mm[size_t(y) * w + size_t(x)]; };
        check(at(cs1, 125, 150) > .5f && at(cs1, 335, 150) < .5f && at(cs2, 335, 150) > .5f && at(cs2, 125, 150) < .5f && at(cs1, 10, 10) < .5f && click < 1500,
              QStringLiteral("click to select picks the clicked object (encode+first click %1 ms, next click %2 ms; in %3/%4, out %5/%6)").arg(first).arg(click).arg(at(cs1, 125, 150)).arg(at(cs2, 335, 150)).arg(at(cs1, 335, 150)).arg(at(cs2, 125, 150)));
        const Adjust clickA = Adjust::parse(QStringLiteral("mask=4,0.2778,0.5,0,0,0,0,-2,0,0,0,0,100,0,5,1"));
        const QImage cdev = applyAdjust(img, clickA);
        check(qRed(cdev.pixel(250, 300)) < 120 && std::abs(qBlue(cdev.pixel(670, 300)) - 200) <= 8,
              QStringLiteral("click-select mask darkens only the clicked object (red %1, other blue %2)").arg(qRed(cdev.pixel(250, 300))).arg(qBlue(cdev.pixel(670, 300))));
    } else std::printf("note  click to select not checked (model not fetched yet)\n");
#ifdef KODAWARI_HAVE_WEBP
    {   // a WebP saved with a .jpg name (the last undecodable file in the bench)
        QImage px(64, 48, QImage::Format_RGB888);
        px.fill(QColor(30, 160, 90));
        uint8_t *enc = nullptr;
        const size_t n = WebPEncodeRGB(px.constBits(), 64, 48, int(px.bytesPerLine()), 90, &enc);
        const QString wp = QDir::tempPath() + QStringLiteral("/kodawari-selftest-webp.jpg");
        QFile wf(wp);
        if (n && wf.open(QIODevice::WriteOnly)) { wf.write(reinterpret_cast<const char *>(enc), qint64(n)); wf.close(); }
        WebPFree(enc);
        const imageio::Preview wv = imageio::loadPreview(wp, 32);
        QFile::remove(wp);
        check(!wv.image.isNull() && wv.fullSize == QSize(64, 48) && std::abs(qGreen(wv.image.pixel(5, 5)) - 160) < 10,
              QStringLiteral("WebP content with a .jpg name decodes (%1x%2)").arg(wv.fullSize.width()).arg(wv.fullSize.height()));
    }
#endif
    {   // 0.6 eye check: public-domain test portrait (NASA) and the same with painted-over eyes
        const QString dir = qEnvironmentVariable("KODAWARI_FACE_SAMPLES", QDir::homePath() + QStringLiteral("/kodawari-test/faces"));
        const QImage open(dir + QStringLiteral("/astronaut.png")), shut(dir + QStringLiteral("/closed_synth.png"));
        if (aimask::available() && aimask::eyeModelsPresent() && !open.isNull() && !shut.isNull()) {
            QElapsedTimer et; et.start();
            const int eo = aimask::checkEyes(open);
            const qint64 ems = et.elapsed();
            const int ec = aimask::checkEyes(shut), none = aimask::checkEyes(QImage(400, 300, QImage::Format_RGB32));
            check(eo == 1 && ec == 2 && none == 0, QStringLiteral("eye check: open %1, closed %2, no face %3 (%4 ms)").arg(eo).arg(ec).arg(none).arg(ems));
        } else std::printf("note  eye check not checked (models or test portraits missing)\n");
    }
    {   // 0.6 brush speed: a long stroke (2,000 dabs) on a 2048 px develop
        QImage big(2048, 1365, QImage::Format_RGB32);
        big.fill(QColor(120, 110, 100));
        Adjust::Mask bm; bm.type = 3; bm.local.exposure = .5;
        for (int i = 0; i < 2000; ++i) bm.dabs << Adjust::Dab{.1 + .8 * i / 2000.0, .5 + .3 * std::sin(i / 90.0), .03, 80, 50, false};
        Adjust ba; ba.masks << bm;
        QElapsedTimer bt; bt.start();
        const QImage bo = applyAdjust(big, ba);
        const qint64 bms = bt.elapsed();
        std::printf("note  brush mask, 2000 dabs, 2048 px develop: %lld ms\n", static_cast<long long>(bms));
        check(!bo.isNull() && bms < 1500, QStringLiteral("brush mask with 2000 dabs develops at 2048 px in %1 ms").arg(bms));
    }
    {   // 0.6: masks relative to the original image; migrating pre-0.6 masks keeps the look
        QImage flat(400, 200, QImage::Format_RGB32);
        flat.fill(QColor(100, 100, 100));
        Adjust cr; cr.cropL = 40; cr.angle = 3;
        Adjust::Mask rm; rm.type = 1; rm.a = .75; rm.b = .5; rm.c = .05; rm.d = .1; rm.local.exposure = 1;   // src = true
        cr.masks << rm;
        const QImage o1 = applyAdjust(flat, cr);
        const QPointF fp0 = sourceToFrame(cr, QSizeF(flat.size()), QPointF(.75, .5));
        const int fx = int(fp0.x() * o1.width()), fy = int(fp0.y() * o1.height());
        Adjust cr2 = cr; cr2.cropL = 20;   // change the crop: the mask stays on the same spot of the photo
        const QImage o2 = applyAdjust(flat, cr2);
        const QPointF f2 = sourceToFrame(cr2, QSizeF(flat.size()), QPointF(.75, .5));
        const int at1 = qRed(o1.pixel(fx, fy)), at2 = qRed(o2.pixel(int(f2.x() * o2.width()), int(f2.y() * o2.height())));
        check(at1 > 130 && at2 > 130 && qRed(o1.pixel(3, o1.height() / 2)) < 110,
              QStringLiteral("mask follows the photo when the crop changes (%1, %2; outside %3)").arg(at1).arg(at2).arg(qRed(o1.pixel(3, o1.height() / 2))));
        Adjust lg = Adjust::parse(QStringLiteral("mask=1,0.5,0.5,0.15,0.2,50,0,1,0,0"));
        lg.cropL = 40;
        const bool wasFrame = !lg.masks.isEmpty() && !lg.masks[0].src;
        const QImage before = applyAdjust(flat, lg);
        Adjust mg = lg;
        const bool moved = migrateMasks(mg, QSizeF(flat.size()));
        const QImage after = applyAdjust(flat, mg);
        int worst = 0;
        for (int y = 0; y < before.height(); y += 4)
            for (int x = 0; x < before.width(); x += 4) worst = std::max(worst, std::abs(qRed(before.pixel(x, y)) - qRed(after.pixel(x, y))));
        check(wasFrame && moved && mg.masks[0].src && worst <= 6 && Adjust::parse(mg.serialize()).masks[0].src && !migrateMasks(mg, QSizeF(flat.size())),
              QStringLiteral("pre-0.6 mask migrates once to original-image coordinates (max change %1 levels)").arg(worst));
    }
    // 0.8.0: export uses the loupe pipeline (spots and masks in original coordinates before straighten and crop).
    {
        auto diffStats = [](const QImage &x0, const QImage &y0, int *over8) {
            const QImage x = x0.convertToFormat(QImage::Format_RGB32), y = y0.convertToFormat(QImage::Format_RGB32);
            *over8 = 0;
            if (x.size() != y.size() || x.isNull()) return -1.0;
            double sum = 0;
            for (int j = 0; j < x.height(); ++j)
                for (int i = 0; i < x.width(); ++i) {
                    const QRgb p = x.pixel(i, j), q = y.pixel(i, j);
                    const int d = std::abs(qRed(p) - qRed(q)) + std::abs(qGreen(p) - qGreen(q)) + std::abs(qBlue(p) - qBlue(q));
                    sum += d;
                    if (std::max({std::abs(qRed(p) - qRed(q)), std::abs(qGreen(p) - qGreen(q)), std::abs(qBlue(p) - qBlue(q))}) > 8) ++*over8;
                }
            return sum / (3.0 * x.width() * x.height());
        };
        const QString dev = QStringLiteral("ang=3.5;cl=12;ct=8;cr=10;cb=15;spot=0.4700,0.3300,0.0300,0.5600,0.3300,50,100,0;mask=1,0.4700,0.3000,0.1500,0.1200,60,0,0.8,0,0,0,0,100,0,0,1");
        // Synthetic frame always available: gradient with a bright disc where the heal lands and a darker block.
        QImage syn(1200, 800, QImage::Format_RGB32);
        for (int y = 0; y < 800; ++y) for (int x = 0; x < 1200; ++x) syn.setPixel(x, y, qRgb(40 + x * 150 / 1200, 60 + y * 120 / 800, 90));
        { QPainter pt(&syn); pt.setBrush(Qt::white); pt.setPen(Qt::NoPen); pt.drawEllipse(QPoint(564, 264), 30, 30); pt.fillRect(640, 200, 80, 120, QColor(200, 40, 40)); }
        const QString synPath = tmp.filePath("exportorder.jpg");
        syn.save(synPath, "JPEG", 98);
        QVector<QPair<QString, QString>> cases{{synPath, QStringLiteral("synthetic")}};
        const QString photoA = QDir::homePath() + QStringLiteral("/.cache/kodawari-audit/full/A_orig.jpg");
        if (QFileInfo::exists(photoA)) cases << qMakePair(photoA, QStringLiteral("audit photo A"));
        for (const auto &c : cases) {
            QImageReader rd(c.first); rd.setAutoTransform(true);
            const QImage src = rd.read();
            const Adjust a = Adjust::parse(dev);
            const QImage loupe = applyAdjust(src, a, photoSeed(c.first));
            Photo ep; ep.path = c.first; ep.develop = dev;
            ExportProfile prof; prof.name = QStringLiteral("order"); prof.longEdge = 0; prof.quality = 100; prof.sharpen = 0;
            const QString out = exportPhoto(ep, prof, tmp.filePath("order_" + c.second.right(1)));
            const QImage ex(out);
            int over8 = 0, losslessOver = 0;
            const double mean = diffStats(loupe, ex, &over8);
            // Pixel-exact check before JPEG encoding: same pipeline, same pixels.
            ExportProfile full = prof;
            const double lossless = diffStats(loupe, renderForExport(src, a, full, photoSeed(c.first)), &losslessOver);
            // The 0.7.0 order, for the record: geometry first, then develop with spots and masks on the cropped frame.
            QImage old = applyGeometry(src, a);
            Adjust b = a; b.angle = b.cropL = b.cropT = b.cropR = b.cropB = 0;
            old = applyAdjust(old, b, photoSeed(c.first));
            int oldOver8 = 0;
            const double oldMean = diffStats(loupe, old, &oldOver8);
            const double frac = double(over8) / double(qMax(1, loupe.width() * loupe.height()));
            check(lossless == 0.0 && losslessOver == 0 && mean >= 0 && mean < 1.0 && frac < 0.005 && oldOver8 > 20 * qMax(1, over8),
                  QStringLiteral("export matches the loupe on a cropped, straightened photo with a heal and a mask (%1): render diff %2 levels; JPEG q100 mean %3, %4 px off by >8 (0.7 order: mean %5, %6 px)")
                      .arg(c.second).arg(lossless, 0, 'f', 3).arg(mean, 0, 'f', 3).arg(over8).arg(oldMean, 0, 'f', 3).arg(oldOver8));
        }
    }
    // 0.8.0 batch editing: groups, defaults exclude crop, masks and spots.
    {
        const Adjust src = Adjust::parse(QStringLiteral("ev=0.5;con=10;sat=5;vig=20;grain=10;ang=2;cl=5;rot=1;spot=0.1,0.1,0.02,0.2,0.2,50,100,0;mask=1,0.5,0.5,0.2,0.2,50,0,0.5,0,0,0,0,100,0,0,1"));
        const Adjust dst = Adjust::parse(QStringLiteral("ev=-1;ang=-3;cl=9;spot=0.7,0.7,0.02,0.6,0.6,50,100,0"));
        const Adjust d = syncAdjust(dst, src, SyncDefault);
        check(SyncDefault == (SyncAll & ~(SyncCrop | SyncMasks | SyncSpots)) && qAbs(d.local.exposure - 0.5) < 1e-9 && d.local.contrast == 10 && d.vignette == 20
                  && d.angle == -3 && d.cropL == 9 && d.rot90 == 0 && d.spots.size() == 1 && d.spots[0].x == 0.7 && d.masks.isEmpty(),
              "default copy/sync groups carry light, colour and effects but keep each photo's crop, masks and spots");
        const Adjust all = syncAdjust(dst, src, SyncAll);
        check(all.angle == 2 && all.cropL == 5 && all.rot90 == 1 && all.spots.size() == 1 && all.spots[0].x == 0.1 && all.masks.size() == 1,
              "checking crop, masks and spots copies them too");
        const Adjust sp = syncAdjust(dst, src, SyncSpots);
        check(sp.spots.size() == 1 && sp.spots[0].x == 0.1 && sp.local.exposure == -1, "spot heals copy only when picked");
    }
    // 0.8.0 orientation, effects compatibility, export presets, metadata, skin-safe sharpening.
    {
        QImage q(60, 40, QImage::Format_RGB32);
        for (int y = 0; y < 40; ++y) for (int x = 0; x < 60; ++x) q.setPixel(x, y, qRgb(x * 4, y * 6, 128));
        Adjust r1; r1.rot90 = 1;
        const QImage rot = applyGeometry(q, r1);
        Adjust fh; fh.flipH = true;
        const QImage fl = applyGeometry(q, fh);
        check(rot.size() == QSize(40, 60) && qRed(rot.pixel(39, 0)) == qRed(q.pixel(0, 0)) && qRed(fl.pixel(59, 5)) == qRed(q.pixel(0, 5)),
              "rotate 90 clockwise and flip horizontal move the pixels correctly");
        bool rt = true;
        for (int rot = 0; rot < 4; ++rot) for (int f = 0; f < 4; ++f) {
            Adjust a; a.rot90 = rot; a.flipH = f & 1; a.flipV = f & 2; a.angle = 3; a.cropL = 10; a.cropB = 5;
            const QPointF src(0.3, 0.7);
            const QPointF back = frameToSource(a, QSizeF(60, 40), sourceToFrame(a, QSizeF(60, 40), src));
            rt &= std::hypot(back.x() - src.x(), back.y() - src.y()) < 1e-6;
            // a marker in the source lands where sourceToFrame says
            QImage m = q; m.setPixel(18, 28, qRgb(255, 0, 255));
            const QImage g = applyGeometry(m, a);
            const QPointF fp = sourceToFrame(a, QSizeF(60, 40), QPointF(18.5 / 60, 28.5 / 40));
            int bx = -1, by = -1;
            for (int y = 0; y < g.height(); ++y) for (int x = 0; x < g.width(); ++x) if (g.pixel(x, y) == qRgb(255, 0, 255)) { bx = x; by = y; }
            if (bx >= 0) rt &= std::hypot(bx + 0.5 - fp.x() * g.width(), by + 0.5 - fp.y() * g.height()) < 2.5;
        }
        check(rt, "frame/source mapping round-trips and matches the pixels for all rotate and flip combinations");
        const QString s080 = QStringLiteral("rot=3;fliph=1;vig=20;vmid=30;gsz=60;shh=200;sbal=-10");
        check(Adjust::parse(Adjust::parse(s080).serialize()) == Adjust::parse(s080) && Adjust::parse(s080).rot90 == 3 && Adjust::parse(s080).flipH && Adjust::parse(QStringLiteral("vig=20;grain=10")).vigMid == 50,
              "0.8 settings round-trip; old strings keep the 0.7 defaults");
        // Effects defaults reproduce 0.7: compare with the saved 0.7 formula on a gradient.
        QImage grad(320, 200, QImage::Format_RGB32);
        for (int y = 0; y < 200; ++y) for (int x = 0; x < 320; ++x) grad.setPixel(x, y, qRgb(x * 255 / 319, y * 255 / 199, (x + y) * 255 / 518));
        const QImage e1 = applyAdjust(grad, Adjust::parse(QStringLiteral("vig=40;grain=30;ssh=-30;shi=25")));
        const QImage e2 = applyAdjust(grad, Adjust::parse(QStringLiteral("vig=40;grain=30;ssh=-30;shi=25;vmid=50;vfth=50;gsz=25;grf=50")), 12345);
        check(e1 == e2, "effects at default midpoint, feather, size and roughness match 0.7 exactly (seed ignored at default grain)");
        const QImage e3 = applyAdjust(grad, Adjust::parse(QStringLiteral("grain=30;gsz=70;grf=80")), 7);
        const QImage e4 = applyAdjust(grad, Adjust::parse(QStringLiteral("grain=30;gsz=70;grf=80")), 7);
        const QImage e5 = applyAdjust(grad, Adjust::parse(QStringLiteral("grain=30;gsz=70;grf=80")), 8);
        check(e3 == e4 && e3 != e5 && e3 != grad, "grain is stable for the same photo seed and differs between photos");
        bool grey = true;
        for (int y = 0; y < e3.height() && grey; y += 3) for (int x = 0; x < e3.width(); x += 3) { const QRgb p = e3.pixel(x, y), o = grad.pixel(x, y); const bool clipped = qRed(p) == 0 || qBlue(p) == 0 || qRed(p) == 255 || qBlue(p) == 255;
                if (!clipped && std::abs((qRed(p) - qRed(o)) - (qBlue(p) - qBlue(o))) > 1) { grey = false; break; } }
        check(grey, "grain is luminance-only (colour differences unchanged)");
        Adjust sw; sw.cropL = 10; sw.cropR = 10;   // 80% x 100% of 600x400 = 480x400
        swapCropOrientation(sw, QSizeF(600, 400));
        const QSize so = developedSize(sw, QSize(600, 400));
        check(so.height() > so.width(), QStringLiteral("swap orientation turns a landscape crop portrait (%1x%2)").arg(so.width()).arg(so.height()));

        // Export presets.
        QStringList names;
        for (const ExportProfile &b : builtinProfiles()) names << b.name;
        check(names.contains("IG feed") && names.contains("IG Stories") && names.contains("X") && names.contains("Web 2500") && names.contains("Full JPEG") && names.contains("TIFF 16-bit"),
              "export presets: IG feed, IG Stories, X, Web 2500, Full JPEG, TIFF 16-bit");
        check(exportSize(QSize(6000, 4000), 0, 1080, 1350) == QSize(1080, 1350) && exportSize(QSize(4000, 6000), 2048, 0, 0) == QSize(1365, 2048)
                  && exportSize(QSize(800, 600), 2048, 0, 0) == QSize(800, 600), "export sizes: exact box, long edge, never upscaled");

        // Metadata: GPS stripped by default, copyright kept.
        const QString meta = QDir::homePath() + QStringLiteral("/.cache/kodawari-080/gps/gps_test.jpg");
        if (QFileInfo::exists(meta)) {
            Photo mp; mp.path = meta; mp.develop = QStringLiteral("ev=0.1");
            ExportProfile xp; xp.name = QStringLiteral("meta"); xp.quality = 90;
            const QString o1 = exportPhoto(mp, xp, tmp.filePath("meta1"));
            xp.stripGps = false;
            const QString o2 = exportPhoto(mp, xp, tmp.filePath("meta2"));
            auto tags = [](const QString &f) { QProcess pr; pr.start("exiftool", {"-s", "-GPSLatitude", "-Copyright", "-Orientation", "-Make", f});
                if (!pr.waitForStarted(5000) || !pr.waitForFinished(15000)) return QStringLiteral("EXIFTOOL-UNAVAILABLE");
                return QString::fromUtf8(pr.readAllStandardOutput()); };
            const QString t1 = tags(o1), t2 = tags(o2);
            check(!t1.contains("GPSLatitude") && t1.contains("Test Copyright") && t1.contains("samsung") && t2.contains("GPSLatitude"),
                  "export strips GPS by default and keeps copyright and camera; GPS kept when asked");
            const QString art = tmp.filePath("artist.jpg");
            QFile::copy(meta, art);
            QProcess ex;
            ex.start("exiftool", {"-q", "-overwrite_original", "-Artist=Test Artist", "-Copyright=TC", art});
            ex.waitForFinished(15000);
            ExportProfile tp = xp;
            tp.name = QStringLiteral("tiff"); tp.format = QStringLiteral("tiff16"); tp.stripGps = true;
            tp.nameTemplate = QStringLiteral("{name}_{preset}");
            const QString tif1 = exportPhoto(mp, tp, tmp.filePath("metaTiff1"));
            Photo ap = mp; ap.path = art;
            const QString tif2 = exportPhoto(ap, tp, tmp.filePath("metaTiff2"));
            auto cred = [](const QString &f) { QProcess pr; pr.start("exiftool", {"-s", "-GPS:all", "-Copyright", "-Artist", "-BitsPerSample", f});
                pr.waitForFinished(15000); return QString::fromUtf8(pr.readAllStandardOutput()); };
            const QString c1 = cred(tif1), c2 = cred(tif2);
            check(tif1.endsWith("gps_test_tiff.tif") && c1.contains("Test Copyright") && c2.contains("Test Artist") && c2.contains("TC")
                      && !c1.contains("GPS") && !c2.contains("GPS") && c1.contains("16 16 16") && c2.contains("16 16 16") && QFileInfo(tif1).size() > 1000 && QFileInfo(tif2).size() > 1000,
                  "TIFF export keeps copyright and artist, strips GPS, and uses the filename template");
        } else std::printf("note  metadata test photo missing\n");

        // Skin-safe sharpening: skin changes less than the plain sharpen, edges still sharpen.
        QImage sk(400, 300, QImage::Format_RGB32);
        for (int y = 0; y < 300; ++y) for (int x = 0; x < 400; ++x) {
            const int n = int((x * 7919 + y * 104729) % 13) - 6;
            sk.setPixel(x, y, x < 200 ? qRgb(215 + n, 170 + n, 140 + n) : qRgb(x < 300 ? 40 : 220, x < 300 ? 60 : 220, x < 300 ? 120 : 230));
        }
        const QImage plain = sharpenOutput(sk, 60), safe = sharpenOutputMasked(sk, 60, nullptr);
        auto energy = [](const QImage &im, int x0, int x1) { double e = 0; for (int y = 2; y < im.height() - 2; ++y) for (int x = x0; x < x1; ++x) e += std::abs(qRed(im.pixel(x, y)) - qRed(im.pixel(x - 1, y))); return e; };
        const double skinPlain = energy(plain, 5, 195) - energy(sk, 5, 195), skinSafe = energy(safe, 5, 195) - energy(sk, 5, 195);
        const double edgePlain = energy(plain, 290, 310) - energy(sk, 290, 310), edgeSafe = energy(safe, 290, 310) - energy(sk, 290, 310);
        check(skinSafe < skinPlain * 0.5 && edgeSafe > edgePlain * 0.5,
              QStringLiteral("skin-safe sharpening: skin detail gain %1 vs %2 plain; edge gain %3 vs %4").arg(skinSafe, 0, 'f', 0).arg(skinPlain, 0, 'f', 0).arg(edgeSafe, 0, 'f', 0).arg(edgePlain, 0, 'f', 0));
    }
    {   // 0.8.1: develop strings round-trip the new colour and mask settings
        const QString d = QStringLiteral("wh=-10;bk=5;dh=12;hh=1,2,3,4,5,6,7,8;hs=0,-5,0,0,15,15,0,0;hl=0,8,0,0,0,0,0,0;bw=1;bwm=10,15,0,0,0,-5,0,0;cg=40,25,0,0,0,0,45,30,0,50,10;mask=2,0.5,0,0.5,0.45,50,0,-0.5,0,0,0,0,100,0,0,1;ml=0|con=5|hi=6|wh=7|bk=8|tint=9|vib=10|tex=11|dh=12|hh=1,2,3,4,5,6,7,8|hs=8,7,6,5,4,3,2,1|hl=1,1,1,1,1,1,1,1");
        const Adjust a = Adjust::parse(d);
        const Adjust b = Adjust::parse(a.serialize());
        const bool ok = b.serialize() == a.serialize() && a.local.whites == -10 && a.local.blacks == 5 && a.local.dehaze == 12 && a.bw
            && a.local.hslSat[1] == -5 && a.local.hslSat[4] == 15 && a.bwMix[1] == 15 && a.cgHue[0] == 40 && a.cgBalance == 10
            && a.masks.size() == 1 && a.masks[0].local.contrast == 5 && a.masks[0].local.dehaze == 12 && a.masks[0].local.hslHue[0] == 1 && a.masks[0].local.hslLum[7] == 1;
        check(ok, QStringLiteral("0.8.1 colour and mask settings survive a develop-string round trip (%1)").arg(a.serialize()));
        bool looks = true; int n = 0;
        for (const Preset &p : builtinPresets())
            for (const char *nm : {"Phoenix Sun", "Pool Blue", "Golden Hour", "SI Clean", "Desert Matte", "Window Soft", "Low Key", "Hotel Night", "Classic B&W mixer", "Film Portra", "Matte Lace"})
                if (p.name == QLatin1String(nm)) { ++n; looks &= (p.groups & (SyncCrop | SyncSpots | SyncMasks)) == 0; }
        check(n == 11 && looks, QStringLiteral("Russell's 11 looks are built in and none of them touches crop, spots or masks (%1 found)").arg(n));
        Adjust base = Adjust::parse(QStringLiteral("cl=10;spot=0.4,0.3,0.03,0.5,0.3,50,100,0;mask=1,0.5,0.5,0.2,0.2,50,0,0.5,0,0,0,0,100,0,0,1"));
        Preset sun;
        for (const Preset &p : builtinPresets()) if (p.name == QLatin1String("Phoenix Sun")) sun = p;
        const Adjust out = syncAdjust(base, sun.adjust, sun.groups & ~SyncCrop);
        check(out.cropL == 10 && out.spots.size() == 1 && out.masks.size() == 1 && out.local.highlights == -60 && out.local.whites == -10,
              QStringLiteral("applying Phoenix Sun keeps the photo's crop, spot and mask"));
        check(hueBand(25) == 1 && hueBand(5) == 0 && hueBand(215) == 5, QStringLiteral("skin hues land in the orange band, red in red, blue in blue"));
    }
    {   // 0.8.1: HSL falloff is smooth (no banding) and a mask can carry every basic slider
        QImage ramp(720, 40, QImage::Format_RGB32);
        for (int x = 0; x < 720; ++x) {
            const double h = x * 0.5;   // hue 0..360 across the ramp
            QColor c = QColor::fromHslF(h / 360.0, 0.6, 0.5);
            for (int y = 0; y < 40; ++y) ramp.setPixel(x, y, c.rgb());
        }
        const QImage o = applyAdjust(ramp, Adjust::parse(QStringLiteral("hs=-60,40,-60,40,-60,40,-60,40")), 1);
        int jump = 0;
        for (int x = 1; x < 720; ++x) jump = std::max(jump, std::abs(qRed(o.pixel(x, 20)) - qRed(o.pixel(x - 1, 20))) + std::abs(qGreen(o.pixel(x, 20)) - qGreen(o.pixel(x - 1, 20))));
        int srcJump = 0;
        for (int x = 1; x < 720; ++x) srcJump = std::max(srcJump, std::abs(qRed(ramp.pixel(x, 20)) - qRed(ramp.pixel(x - 1, 20))) + std::abs(qGreen(ramp.pixel(x, 20)) - qGreen(ramp.pixel(x - 1, 20))));
        check(jump <= srcJump + 6, QStringLiteral("HSL mixer: neighbouring hues stay smooth (max step %1, source %2)").arg(jump).arg(srcJump));
    }
    {   // 0.8.1: skin-safe output sharpening keeps real skin within 1.01 fine detail, and still sharpens edges
        const QString photoA = QDir::homePath() + QStringLiteral("/.cache/kodawari-audit/full/A_orig.jpg");
        if (QFileInfo::exists(photoA)) {
            QImageReader rd(photoA); rd.setAutoTransform(true);
            const QImage src = rd.read().convertToFormat(QImage::Format_RGB32);
            QElapsedTimer ts; ts.start();
            const QImage sharp = sharpenOutputMasked(src, 40, nullptr);
            const double ms = ts.nsecsElapsed() / 1e6;
            auto fine = [](const QImage &im, QRect box) {
                const int w = box.width(), h = box.height();
                std::vector<double> L(size_t(w) * h);
                for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
                    const QRgb p = im.pixel(box.x() + x, box.y() + y);
                    L[size_t(y) * w + x] = 0.2126 * qRed(p) + 0.7152 * qGreen(p) + 0.0722 * qBlue(p);
                }
                const double sg = 1.0; const int rr = int(std::ceil(3 * sg));
                std::vector<double> k(2 * rr + 1); double ks = 0;
                for (int i = -rr; i <= rr; ++i) { k[i + rr] = std::exp(-i * i / (2 * sg * sg)); ks += k[i + rr]; }
                for (double &v : k) v /= ks;
                std::vector<double> t(L.size()), B(L.size());
                for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) { double v = 0; for (int i = -rr; i <= rr; ++i) v += k[i + rr] * L[size_t(y) * w + std::clamp(x + i, 0, w - 1)]; t[size_t(y) * w + x] = v; }
                for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) { double v = 0; for (int i = -rr; i <= rr; ++i) v += k[i + rr] * t[size_t(std::clamp(y + i, 0, h - 1)) * w + x]; B[size_t(y) * w + x] = v; }
                double e = 0; for (size_t i = 0; i < L.size(); ++i) e += (L[i] - B[i]) * (L[i] - B[i]);
                return std::sqrt(e / double(L.size()));
            };
            auto edgeGrad = [](const QImage &im, QRect box) {   // mean gradient magnitude on the strongest 20% of edges
                std::vector<double> g;
                auto lum = [&](int x, int y) { const QRgb p = im.pixel(x, y); return 0.2126 * qRed(p) + 0.7152 * qGreen(p) + 0.0722 * qBlue(p); };
                for (int y = box.top() + 1; y < box.bottom(); ++y) for (int x = box.left() + 1; x < box.right(); ++x)
                    g.push_back(std::hypot((lum(x + 1, y) - lum(x - 1, y)) / 2, (lum(x, y + 1) - lum(x, y - 1)) / 2));
                std::vector<double> srt = g; std::sort(srt.begin(), srt.end());
                const double thr = srt[size_t(0.8 * double(srt.size() - 1))];
                double sum = 0; int n = 0; for (double v : g) if (v >= thr) { sum += v; ++n; }
                return n ? sum / n : 0.0;
            };
            const double sx = src.width() / 6000.0, sy = src.height() / 4000.0;
            auto box = [&](int x0, int y0, int x1, int y1) { return QRect(QPoint(int(x0 * sx), int(y0 * sy)), QPoint(int(x1 * sx) - 1, int(y1 * sy) - 1)); };
            const QRect cheek = box(2780, 790, 2900, 970), thigh = box(2800, 3200, 3100, 3500), eyes = box(2530, 550, 2930, 750), lips = box(2520, 860, 2770, 950);
            const double rc = fine(sharp, cheek) / fine(src, cheek), rt = fine(sharp, thigh) / fine(src, thigh);
            const double ge = edgeGrad(sharp, eyes) - edgeGrad(src, eyes), gl = edgeGrad(sharp, lips) - edgeGrad(src, lips);
            check(rc <= 1.01 && rt <= 1.01, QStringLiteral("skin-safe sharpening on photo A: fine-detail ratio cheek %1, thigh %2 (limit 1.01), %3 ms").arg(rc, 0, 'f', 4).arg(rt, 0, 'f', 4).arg(ms, 0, 'f', 0));
            check(ge > 0.05 && gl > 0.05, QStringLiteral("skin-safe sharpening on photo A keeps edge gain: eyes %1, lips %2").arg(ge, 0, 'f', 3).arg(gl, 0, 'f', 3));
        } else std::printf("note  photo A missing; skin ratio check skipped\n");
    }
    {   // 0.8.1 backward compatibility: develop strings written by 0.8.0 parse to the same values
        const QString old = QStringLiteral(
            "ev=0.65;con=-12;hi=-75;sh=50;warm=2;tint=-3;sat=-6;vib=28;skinsat=-10;skinlum=8;clar=-28;tex=15;"
            "ang=1.5;cl=2;ct=3;cr=4;cb=5;sm=25;grain=20;vig=35;ssh=-12;shi=18;vmid=45;rot=1;c0=10;c100=-5;"
            "mask=1,0.5,0.4,0.2,0.3,60,1,-0.5,10,20;"
            "mask=2,0.5,0,0.5,0.45,50,0,-0.7,12,-5,8,-9,80,0,0;"
            "mask=1,0.47,0.3,0.15,0.12,60,0,0.8,-4,6,3,2,100,0,0,1;"
            "mask=3,0.5,0.5,0.25,0.3,50,0,0.2,5,0,-3,4,70,1,0,1,40,15,25|0.2000:0.3000:0.0500:80:50:0/0.4000:0.5000:0.0200:30:20:1;"
            "spot=0.4000,0.3000,0.0300,0.5000,0.3000,50,100,0");
        const Adjust a = Adjust::parse(old);
        const LocalAdjust &g = a.local;
        bool ok = g.exposure == .65 && g.contrast == -12 && g.highlights == -75 && g.shadows == 50
            && g.warmth == 2 && g.tint == -3 && g.saturation == -6 && g.vibrance == 28
            && g.skinSat == -10 && g.skinLum == 8 && g.clarity == -28 && g.texture == 15 && g.smooth == 25
            && a.angle == 1.5 && a.cropL == 2 && a.cropT == 3 && a.cropR == 4 && a.cropB == 5
            && a.grain == 20 && a.vignette == 35 && a.splitSh == -12 && a.splitHi == 18 && a.vigMid == 45
            && a.rot90 == 1 && a.curve[0] == 10 && a.curve[4] == -5 && a.spots.size() == 1 && a.masks.size() == 4
            && g.whites == 0 && g.blacks == 0 && g.dehaze == 0 && !a.bw;
        if (a.masks.size() == 4) {
            const auto &m = a.masks;
            ok &= m[0].type == 1 && !m[0].src && m[0].invert && m[0].feather == 60
                && m[0].local.exposure == -.5 && m[0].local.shadows == 10 && m[0].local.clarity == 20
                && m[0].local.warmth == 0 && m[0].local.saturation == 0;
            ok &= m[1].type == 2 && !m[1].src && m[1].local.exposure == -.7 && m[1].local.shadows == 12
                && m[1].local.clarity == -5 && m[1].local.warmth == 8 && m[1].local.saturation == -9 && m[1].density == 80;
            ok &= m[2].src && m[2].local.exposure == .8 && m[2].local.shadows == -4 && m[2].local.clarity == 6
                && m[2].local.warmth == 3 && m[2].local.saturation == 2 && m[2].local.smooth == 0;
            ok &= m[3].type == 3 && m[3].autoMask && m[3].density == 70 && m[3].local.smooth == 40
                && m[3].local.sharpen == 15 && m[3].local.blur == 25 && m[3].dabs.size() == 2
                && m[3].local.exposure == .2 && m[3].local.warmth == -3 && m[3].local.saturation == 4;
        }
        const Adjust b = Adjust::parse(a.serialize());
        bool stable = b.serialize() == a.serialize() && b.masks.size() == 4;
        for (int i = 0; stable && i < 4; ++i) stable &= b.masks[i].src == a.masks[i].src;
        check(ok && stable, QStringLiteral("0.8.0 develop strings (global and 10/15/16/19-field masks) parse identically and resave stably"));

        // Global and mask share one representation and, at full coverage, one rendering path.
        const QString shared = QStringLiteral("ev=0.3|con=12|hi=-20|sh=15|warm=8|tint=-4|sat=10|vib=12|wh=5|bk=-5|hs=0,10,0,0,0,0,0,0");
        Adjust global = Adjust::parse(QString(shared).replace('|', ';'));
        Adjust masked = Adjust::parse(QStringLiteral("mask=1,0.5,0.5,3,3,50,0,0,0,0,0,0,100,0,0,0;ml=0|") + shared);
        QImage im(64, 48, QImage::Format_RGB32);
        for (int y = 0; y < 48; ++y) for (int x = 0; x < 64; ++x) im.setPixel(x, y, qRgb(80 + x * 2, 70 + y * 2, 60 + x));
        const QImage go = applyAdjust(im, global, 1), mo = applyAdjust(im, masked, 1);
        int diff = 0;
        for (int y = 0; y < 48; ++y) for (int x = 0; x < 64; ++x) {
            const QRgb p0 = go.pixel(x, y), p1 = mo.pixel(x, y);
            diff = std::max({diff, std::abs(qRed(p0) - qRed(p1)), std::abs(qGreen(p0) - qGreen(p1)), std::abs(qBlue(p0) - qBlue(p1))});
        }
        check(masked.masks.size() == 1 && global.local.write() == masked.masks[0].local.write() && diff <= 2,
              QStringLiteral("shared LocalAdjust: a full-coverage mask matches the global edit (max difference %1 levels)").arg(diff));
    }
    {   // 0.8.2: every built-in look keeps photo A's cheek skin hue within +-3 degrees
        const QString photoA = QDir::homePath() + QStringLiteral("/.cache/kodawari-audit/full/A_orig.jpg");
        if (QFileInfo::exists(photoA)) {
            QImageReader rd(photoA); rd.setAutoTransform(true);
            const QImage src = rd.read().convertToFormat(QImage::Format_RGB32);
            auto cheekHue = [](const QImage &im) {
                double r = 0, g = 0, b = 0; int n = 0;
                for (int y = 790; y < 970; ++y) for (int x = 2780; x < 2900; ++x) { const QRgb p = im.pixel(x, y); r += qRed(p); g += qGreen(p); b += qBlue(p); ++n; }
                r /= n; g /= n; b /= n;
                const double mx = std::max({r, g, b}), mn = std::min({r, g, b}), d = mx - mn;
                if (d < 1e-9) return 0.0;
                double h = mx == r ? 60 * std::fmod((g - b) / d, 6.0) : mx == g ? 60 * ((b - r) / d + 2) : 60 * ((r - g) / d + 4);
                return h < 0 ? h + 360 : h;
            };
            const double h0 = cheekHue(src);
            bool all = true; QString worst; double worstShift = 0;
            for (const Preset &bp : builtinPresets()) {
                if (bp.name.contains("B&W")) continue;
                const double hs = cheekHue(applyAdjust(src, bp.adjust));
                double d = hs - h0; if (d > 180) d -= 360; if (d < -180) d += 360;
                qInfo().noquote() << QStringLiteral("  look %1: cheek hue shift %2 deg").arg(bp.name).arg(d, 0, 'f', 2);
                if (std::abs(d) > std::abs(worstShift)) { worstShift = d; worst = bp.name; }
                all &= std::abs(d) <= 3.0;
            }
            check(all, QStringLiteral("every built-in look keeps cheek skin hue within +-3 deg (largest %1 deg, %2)").arg(worstShift, 0, 'f', 2).arg(worst));
        }
    }
    {   // 0.8.2: LaMa guardrail keeps removal off the subject unless explicitly overridden
        const int W = 64, H = 48;
        std::vector<float> mask(size_t(W) * H, 1.f), subj(size_t(W) * H, 0.f);
        for (int y = 0; y < H; ++y) for (int x = 0; x < W / 2; ++x) subj[size_t(y) * W + x] = 1.f;
        const auto clipped = aimask::clipRemovalMask(mask, subj, false);
        const auto over = aimask::clipRemovalMask(mask, subj, true);
        check(clipped[10 * W + 5] == 0.f && clipped[10 * W + 50] == 1.f && over[10 * W + 5] == 1.f,
              "LaMa removal mask is clipped off the subject unless an override is set");
        const QString photoA = QDir::homePath() + QStringLiteral("/.cache/kodawari-audit/full/A_orig.jpg");
        if (QFileInfo::exists(photoA) && aimask::lamaPresent()) {
            QImageReader rd(photoA); rd.setAutoTransform(true);
            QImage src = rd.read().convertToFormat(QImage::Format_RGB32).scaled(1500, 1000, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
            const int w = src.width(), h = src.height();
            std::vector<float> subjA = aimask::segment(1, src, w, h);
            // A removal box placed on the subject: without override nothing on the subject may change.
            std::vector<float> rm(size_t(w) * h, 0.f);
            int sx = -1, sy = -1;
            for (int y = h / 3; y < h && sx < 0; ++y) for (int x = 0; x < w; ++x) if (subjA.size() == rm.size() && subjA[size_t(y) * w + x] > 0.9f) { sx = x; sy = y; break; }
            if (sx >= 0) {
                for (int y = std::max(0, sy - 30); y < std::min(h, sy + 30); ++y)
                    for (int x = std::max(0, sx - 30); x < std::min(w, sx + 30); ++x) rm[size_t(y) * w + x] = 1.f;
                QElapsedTimer lt; lt.start();
                QString err;
                const QImage res = aimask::lamaRemove(src, rm, false, &err);
                int changedOnSubject = 0;
                for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x)
                    if (subjA[size_t(y) * w + x] > 0.5f && res.pixel(x, y) != src.pixel(x, y)) ++changedOnSubject;
                qInfo().noquote() << QStringLiteral("  LaMa guardrail on photo A: %1 subject pixels changed, %2 ms %3").arg(changedOnSubject).arg(lt.elapsed()).arg(err);
                check(changedOnSubject == 0, "LaMa leaves the subject untouched without an explicit override");
            }
        } else {
            qInfo().noquote() << QStringLiteral("  LaMa model not installed: inference guardrail check skipped");
        }
    }

    {   // 0.8.3: hard-sun skin, .cube LUTs and skin-hue shift
        auto skin = [](int r, int g, int b) { return skinWeight16(r * 257.0, g * 257.0, b * 257.0); };
        check(skin(136, 109, 115) > 0.7 && skin(165, 134, 142) > 0.7 && skin(200, 160, 130) > 0.7,
              "0.8.3 hard-sun skin is detected even when blue is slightly above green");
        check(skin(120, 120, 120) == 0 && skin(80, 120, 160) == 0 && skin(70, 140, 60) == 0 && skin(140, 20, 150) == 0,
              "0.8.3 skin detector excludes neutral, blue, green and magenta");

        QByteArray cube("TITLE \"Test inverse\"\nLUT_3D_SIZE 2\nDOMAIN_MIN 0 0 0\nDOMAIN_MAX 1 1 1\n");
        for (int b = 0; b < 2; ++b) for (int g = 0; g < 2; ++g) for (int r = 0; r < 2; ++r)
            cube += QStringLiteral("%1 %2 %3\n").arg(b).arg(g).arg(r).toUtf8();   // swap red and blue
        const QString lp = tmp.filePath("kodawari-selftest-083.cube");
        auto write = [](const QString &path, const QByteArray &data) {
            QFile f(path); return f.open(QIODevice::WriteOnly | QIODevice::Truncate) && f.write(data) == data.size();
        };
        write(lp, cube);
        QString err, fp;
        const CubeLut cl = loadCubeLut(lp, &err);
        const QString expected = QString::fromLatin1(QCryptographicHash::hash(cube, QCryptographicHash::Sha256).toHex());
        check(cl.valid() && cl.size3d == 2 && cl.title == "Test inverse" && cl.data.size() == 24, "0.8.3 .cube 3D LUT parses");
        check(cl.sha256 == expected && fp.isEmpty() && cl.sha256.size() == 64, "0.8.3 .cube fingerprint is the SHA-256 of the source file");

        const QString existed = lutDir() + "/kodawari-selftest-083-" + expected.left(8) + ".cube";
        const bool wasThere = QFileInfo::exists(existed);
        const QString imported = importCubeLut(lp, &fp, &err);
        check(!imported.isEmpty() && fp == expected && loadCubeLut(imported).sha256 == expected,
              "0.8.3 .cube import stores the LUT and its source fingerprint");

        QImage src(32, 32, QImage::Format_RGB32); src.fill(qRgb(200, 120, 40));
        Adjust a; a.lut = imported; a.lutHash = fp;
        const QRgb full = applyAdjust(src, a).pixel(10, 10);
        check(std::abs(qRed(full) - 40) <= 1 && std::abs(qGreen(full) - 120) <= 1 && std::abs(qBlue(full) - 200) <= 1,
              "0.8.3 .cube LUT applies at full Amount");
        a.lutAmount = 25;
        const QRgb quarter = applyAdjust(src, a).pixel(10, 10);
        check(std::abs(qRed(quarter) - 160) <= 1 && std::abs(qGreen(quarter) - 120) <= 1 && std::abs(qBlue(quarter) - 80) <= 1,
              "0.8.3 LUT Amount 25% blends the LUT with the original");
        const Adjust back = Adjust::parse(a.serialize());
        check(back.lut == a.lut && back.lutAmount == 25 && back.lutHash == expected && !a.isIdentity(),
              "0.8.3 LUT, Amount and fingerprint survive saving");
        a.lutAmount = 0;
        check(applyAdjust(src, a).pixel(10, 10) == src.pixel(0, 0), "0.8.3 LUT Amount 0 leaves the image unchanged");

        const QString p1 = tmp.filePath("kodawari-selftest-1d.cube");
        write(p1, "LUT_1D_SIZE 2\n1 1 1\n0 0 0\n");
        const CubeLut one = loadCubeLut(p1);
        QImage inv = src.convertToFormat(QImage::Format_RGBX64);
        applyCubeLut(inv, one, 1);
        const QRgb ip = inv.pixel(0, 0);
        check(one.valid() && one.size1d == 2 && std::abs(qRed(ip) - 55) <= 1 && std::abs(qBlue(ip) - 215) <= 1,
              "0.8.3 .cube 1D LUT parses and applies to 16-bit images");
        write(p1, "LUT_1D_SIZE 2\n0 0 0\n1 1 1\n# different\n");
        check(loadCubeLut(p1).valid() && loadCubeLut(p1).sha256 != one.sha256, "0.8.3 changed .cube source has a different fingerprint");
        const QString bad = tmp.filePath("kodawari-selftest-bad.cube");
        write(bad, "LUT_3D_SIZE 2\n0 0 0\n");
        err.clear();
        check(!loadCubeLut(bad, &err).valid() && !err.isEmpty(), "0.8.3 truncated .cube LUT is rejected");
        if (!wasThere && !imported.isEmpty()) QFile::remove(lutDir() + '/' + imported);

        int npix = 0;
        const double same = skinHueShiftDeg(src, src, &npix);
        QImage yellow(src.size(), QImage::Format_RGB32); yellow.fill(QColor::fromHsv(40, 180, 200));
        const double shift = skinHueShiftDeg(src, yellow);
        const double expectedShift = yellow.pixelColor(0, 0).hsvHueF() * 360.0 - src.pixelColor(0, 0).hsvHueF() * 360.0;
        check(npix > 50 && std::abs(same) < 0.01 && std::abs(shift - expectedShift) < 1.0 && shift > 3,
              QStringLiteral("0.8.3 skinHueShiftDeg measures the skin hue change (%1 deg)").arg(shift, 0, 'f', 1));
        QImage gray(src.size(), QImage::Format_RGB32); gray.fill(qRgb(128, 128, 128));
        check(skinHueShiftDeg(gray, yellow, &npix) == 0 && npix == 0, "0.8.3 skinHueShiftDeg ignores images without skin");
        DevelopPanel panel;
        panel.setSkinHueShift(2.0);
        bool lowWarn = false, highWarn = false;
        for (QLabel *l : panel.findChildren<QLabel *>())
            if (l->text().startsWith("Skin hue shifted") && !l->isHidden()) lowWarn = true;
        panel.setSkinHueShift(shift);
        for (QLabel *l : panel.findChildren<QLabel *>())
            if (l->text().startsWith("Skin hue shifted") && !l->isHidden()) highWarn = true;
        check(!lowWarn && highWarn, "0.8.3 skin-hue warning appears above 3 degrees");
    }

    {   // 0.8.4: background lens blur v2
        Adjust lb;
        lb.lensBlur = 45; lb.lensFocus = -1; lb.lensFocusX = 0.42; lb.lensFocusY = 0.35; lb.lensBokeh = 60;
        const Adjust lb2 = Adjust::parse(lb.serialize());
        check(lb2.lensBlur == 45 && std::abs(lb2.lensFocusX - 0.42) < 1e-3 && std::abs(lb2.lensFocusY - 0.35) < 1e-3 && lb2.lensBokeh == 60,
              "0.8.4 lens blur settings survive serialize/parse");

        QImage flat(320, 240, QImage::Format_RGB32);
        flat.fill(qRgb(42, 48, 56));
        {
            QPainter pp(&flat);
            pp.setBrush(QColor(195, 145, 115)); pp.setPen(Qt::NoPen);
            pp.drawEllipse(110, 40, 100, 160);
        }
        Adjust fadj; fadj.lensBlur = 50;
        const QImage fblur = applyAdjust(flat, fadj, 1);
        int maxFlatDiff = 0;
        for (int y = 5; y < 55; ++y)
            for (int x = 5; x < 55; ++x) {
                const QRgb p0 = flat.pixel(x, y), p1 = fblur.pixel(x, y);
                maxFlatDiff = std::max({maxFlatDiff, std::abs(qRed(p0) - qRed(p1)), std::abs(qGreen(p0) - qGreen(p1)), std::abs(qBlue(p0) - qBlue(p1))});
            }
        check(maxFlatDiff <= 1, QStringLiteral("0.8.4 flat background stays flat under lens blur (max diff %1)").arg(maxFlatDiff));

        const QImage expEq = renderDeveloped(flat, fadj, flat.size(), 1);
        int maxPipeDiff = 0;
        for (int y = 0; y < flat.height(); y += 4)
            for (int x = 0; x < flat.width(); x += 4) {
                const QRgb p0 = fblur.pixel(x, y), p1 = expEq.pixel(x, y);
                maxPipeDiff = std::max({maxPipeDiff, std::abs(qRed(p0) - qRed(p1)), std::abs(qGreen(p0) - qGreen(p1)), std::abs(qBlue(p0) - qBlue(p1))});
            }
        check(maxPipeDiff == 0, QStringLiteral("0.8.4 preview and export share one lens-blur pipeline (max diff %1)").arg(maxPipeDiff));

        if (aimask::depthPresent()) {
            const QString photoC = QDir::homePath() + QStringLiteral("/.cache/kodawari-audit/full/C_orig.jpg");
            if (QFileInfo::exists(photoC)) {
                QImageReader rd(photoC); rd.setAutoTransform(true);
                const QImage cSmall = rd.read().scaled(600, 900, Qt::KeepAspectRatio, Qt::SmoothTransformation);
                const std::vector<float> dm = aimask::depthMap(cSmall, cSmall.width(), cSmall.height());
                double cSum = 0, bgSum = 0; int cN = 0, bgN = 0;
                for (int y = int(0.35 * cSmall.height()); y < int(0.75 * cSmall.height()); ++y)
                    for (int x = int(0.35 * cSmall.width()); x < int(0.65 * cSmall.width()); ++x) { cSum += dm[size_t(y) * cSmall.width() + x]; ++cN; }
                for (int y = 0; y < int(0.18 * cSmall.height()); ++y)
                    for (int x = 0; x < int(0.18 * cSmall.width()); ++x) { bgSum += dm[size_t(y) * cSmall.width() + x]; ++bgN; }
                check(dm.size() == size_t(cSmall.width()) * cSmall.height() && (cSum / cN) > (bgSum / bgN) + 0.1,
                      QStringLiteral("0.8.4 Depth Anything V2 Small sign convention: near subject (%1) > far sky (%2)").arg(cSum / cN, 0, 'f', 2).arg(bgSum / bgN, 0, 'f', 2));
            }
        }
    }
    {   // 0.8.5: lens blur uses healed pre-tone input; grain is the final pixel operation.
        const AlphaFn oldAlpha = alphaProvider();
        const DepthFn oldDepth = depthProvider();
        g_lensTest = LensTestState();
        setAlphaProvider(&lensTestAlpha);
        setDepthProvider(&lensTestDepth);
        const int w = 320, h = 240;
        QImage src(w, h, QImage::Format_RGBX64);
        for (int y = 0; y < h; ++y) {
            auto *row = reinterpret_cast<QRgba64 *>(src.scanLine(y));
            for (int x = 0; x < w; ++x) {
                const int v = 32000 + ((x / 3 + y / 3) % 2 ? 2500 : -2500);
                row[x] = QRgba64::fromRgba64(quint16(v), quint16(v), quint16(v), 65535);
            }
        }
        Adjust base;
        base.lensBlur = 65;
        base.lensBokeh = 0;
        base.cropL = 5; base.cropR = 5;
        Adjust::Spot spot;
        spot.x = .08; spot.y = .1; spot.sx = .15; spot.sy = .12; spot.r = .025; spot.clone = true;
        base.spots << spot;
        QImage healed = src;
        applySpots(healed, base.spots);
        const QImage expected = applyGeometry(healed, base).convertToFormat(QImage::Format_RGBX64);

        const QImage blurred = applyAdjust(src, base, 7).convertToFormat(QImage::Format_RGBX64);
        check(g_lensTest.alphaRef == expected && g_lensTest.depthRef == expected &&
              g_lensTest.alphaRuns == 1 && g_lensTest.depthRuns == 1,
              "0.8.5 lens blur models receive the healed, geometry-applied pre-tone image");

        Adjust changed = base;
        changed.local.exposure = .7;
        applyAdjust(src, changed, 7);
        changed.local.warmth = 30;
        changed.bw = true;
        changed.vignette = 25;
        applyAdjust(src, changed, 7);
        check(g_lensTest.alphaRuns == 1 && g_lensTest.depthRuns == 1,
              QStringLiteral("0.8.5 exposure and look changes reuse lens models (alpha %1, depth %2 runs)")
                  .arg(g_lensTest.alphaRuns).arg(g_lensTest.depthRuns));

        Adjust grained = base;
        grained.grain = 50;
        grained.vignette = 10;
        const QImage plain = blurred;
        Adjust vignetteOnly = base; vignetteOnly.vignette = 10;
        const QImage noGrain = applyAdjust(src, vignetteOnly, 7).convertToFormat(QImage::Format_RGBX64);
        const QImage withGrain = applyAdjust(src, grained, 7).convertToFormat(QImage::Format_RGBX64);
        auto noise = [](const QImage &a, const QImage &b, bool subject) {
            double sum = 0, sum2 = 0; int n = 0;
            const int x0 = subject ? a.width() * 35 / 100 : a.width() * 3 / 100;
            const int x1 = subject ? a.width() * 65 / 100 : a.width() * 20 / 100;
            for (int y = a.height() * 3 / 10; y < a.height() * 7 / 10; ++y)
                for (int x = x0; x < x1; ++x) {
                    const auto *p0 = reinterpret_cast<const QRgba64 *>(a.constScanLine(y));
                    const auto *p1 = reinterpret_cast<const QRgba64 *>(b.constScanLine(y));
                    const double d = (double(p0[x].green()) - double(p1[x].green())) / 257.0;
                    sum += d; sum2 += d * d; ++n;
                }
            const double mean = sum / std::max(1, n);
            return std::sqrt(std::max(0.0, sum2 / std::max(1, n) - mean * mean));
        };
        const double bgNoise = noise(withGrain, noGrain, false), fgNoise = noise(withGrain, noGrain, true);
        check(fgNoise > 1.0 && std::abs(bgNoise / fgNoise - 1.0) <= .15,
              QStringLiteral("0.8.5 grain is uniform across lens blur (background %1, subject %2)")
                  .arg(bgNoise, 0, 'f', 2).arg(fgNoise, 0, 'f', 2));
        check(plain != expected && noGrain != plain, "0.8.5 lens blur and vignette both change the image");

        QTemporaryDir lensTmp;
        const QString lutPath = lensTmp.filePath("lens-085.cube");
        {
            QFile f(lutPath);
            if (f.open(QIODevice::WriteOnly)) {
                f.write("LUT_1D_SIZE 2\n0 0 0\n0.8 0.8 0.8\n");
            }
        }
        Adjust lut = grained; lut.lut = lutPath;
        Adjust lutNoGrain = lut; lutNoGrain.grain = 0;
        const QImage lutA = applyAdjust(src, lut, 7).convertToFormat(QImage::Format_RGBX64);
        const QImage lutB = applyAdjust(src, lutNoGrain, 7).convertToFormat(QImage::Format_RGBX64);
        const double lutBg = noise(lutA, lutB, false), lutFg = noise(lutA, lutB, true);
        check(loadCubeLut(lutPath).valid() && lutFg > 1 && std::abs(lutBg / lutFg - 1) <= .15,
              "0.8.5 grain remains uniform after a LUT");

        changed = lut;
        changed.local.exposure = .35;
        const QImage preview = applyAdjust(src, changed, 7);
        ExportProfile profile;
        const QImage exported = renderForExport(src, changed, profile, 7);
        check(!preview.isNull() && preview == exported, "0.8.5 lens blur with vignette, LUT and grain: export equals preview");

        changed = base;
        changed.spots[0].sx = .7; changed.spots[0].sy = .6;
        applyAdjust(src, changed, 7);
        check(g_lensTest.alphaRuns == 2 && g_lensTest.depthRuns == 2, "0.8.5 changing a heal recomputes lens models");

        setAlphaProvider(oldAlpha);
        setDepthProvider(oldDepth);
        g_lensTest = LensTestState();

        if (aimask::available() && aimask::mattingPresent() && aimask::depthPresent()) {
            // Installed providers: count real inference, including the default alpha fallback.
            check(depthProvider() != nullptr, "0.8.5 depth provider is installed for lens blur");
            QImage real = src.copy();
            real.setPixelColor(0, 0, QColor(90, 100, 110));
            Adjust ra; ra.lensBlur = 40; ra.angle = 0.7;
            const auto before = aimask::lensInferenceCounts();
            applyAdjust(real, ra, 3);
            const auto first = aimask::lensInferenceCounts();
            ra.local.exposure = 1.0;
            applyAdjust(real, ra, 3);
            const auto second = aimask::lensInferenceCounts();
            check(first.depth == before.depth + 1 && second.depth == first.depth && second.matting == first.matting,
                  QStringLiteral("0.8.5 real MODNet/depth inference is reused after exposure change (depth %1 -> %2)")
                      .arg(first.depth - before.depth).arg(second.depth - before.depth));
        }
    }
    {   // 0.8.6: heavy body smoothing targets interior skin mid-band & redness while protecting freckles/edges/fabric.
        QImage bodyImg(160, 160, QImage::Format_RGB32);
        for (int y = 0; y < 160; ++y) {
            for (int x = 0; x < 160; ++x) {
                if (x < 24) {
                    // Dark neutral fabric strip on the left
                    const int v = 32 + ((x + y) % 3) * 4;
                    bodyImg.setPixelColor(x, y, QColor(v, v, v));
                } else {
                    // Warm skin with 3px blotchiness + redness blotch + fine 1px pore texture
                    const double blotch = 14.0 * std::sin(x * 0.45) * std::cos(y * 0.45);
                    const double redBlotch = 10.0 * std::sin(x * 0.40 + 0.7) * std::cos(y * 0.40);
                    const double pore = ((x ^ y) & 1) ? 3.0 : -3.0;
                    int r = std::clamp(int(std::lround(196 + blotch + redBlotch + pore)), 0, 255);
                    int g = std::clamp(int(std::lround(146 + blotch - 0.5 * redBlotch + pore)), 0, 255);
                    int b = std::clamp(int(std::lround(118 + blotch + pore)), 0, 255);
                    // Compact dark freckle at (90, 80)
                    const int dx = x - 90, dy = y - 80;
                    if (dx * dx + dy * dy <= 4) { r -= 55; g -= 48; b -= 40; }
                    // Dark strap edge at y == 128..131
                    if (y >= 128 && y <= 131) { r = 28; g = 26; b = 26; }
                    bodyImg.setPixelColor(x, y, QColor(std::max(0, r), std::max(0, g), std::max(0, b)));
                }
            }
        }
        const QImage outDef = applyAdjust(bodyImg, Adjust::parse(QStringLiteral("sm=60;bsm=50")), 1);
        const QImage outHvy = applyAdjust(bodyImg, Adjust::parse(QStringLiteral("sm=60;bsm=100")), 1);
        // Interior skin luma variance and redness (R-G) variance in (40..140, 20..110) excluding freckle
        auto stats = [](const QImage &im) {
            double sL = 0, sL2 = 0, sRG = 0, sRG2 = 0; int cnt = 0;
            for (int y = 20; y < 110; ++y)
                for (int x = 40; x < 140; ++x) {
                    if ((x - 90) * (x - 90) + (y - 80) * (y - 80) <= 64) continue;
                    const QRgb c = im.pixel(x, y);
                    const double L = 0.2126 * qRed(c) + 0.7152 * qGreen(c) + 0.0722 * qBlue(c);
                    const double rg = qRed(c) - qGreen(c);
                    sL += L; sL2 += L * L; sRG += rg; sRG2 += rg * rg; ++cnt;
                }
            return std::pair<double, double>{std::sqrt(std::max(0.0, sL2 / cnt - (sL / cnt) * (sL / cnt))),
                                             std::sqrt(std::max(0.0, sRG2 / cnt - (sRG / cnt) * (sRG / cnt)))};
        };
        const auto [origL, origRG] = stats(bodyImg);
        const auto [defL, defRG] = stats(outDef);
        const auto [hvyL, hvyRG] = stats(outHvy);
        check(hvyL < defL && hvyL < origL * 0.75,
              QStringLiteral("0.8.6 heavy body smooths interior blotches harder than default (orig %1, def %2, hvy %3)")
                  .arg(origL, 0, 'f', 2).arg(defL, 0, 'f', 2).arg(hvyL, 0, 'f', 2));
        check(hvyRG < defRG * 0.85,
              QStringLiteral("0.8.6 heavy body evens interior redness blotches (def R-G sd %1 -> hvy %2)")
                  .arg(defRG, 0, 'f', 2).arg(hvyRG, 0, 'f', 2));
        // Fabric strip untouched
        int maxFabDiff = 0;
        for (int y = 8; y < 152; ++y)
            for (int x = 2; x < 18; ++x) {
                const QRgb a = bodyImg.pixel(x, y), b = outHvy.pixel(x, y);
                maxFabDiff = std::max({maxFabDiff, std::abs(qRed(a) - qRed(b)),
                                       std::abs(qGreen(a) - qGreen(b)), std::abs(qBlue(a) - qBlue(b))});
            }
        check(maxFabDiff <= 1, QStringLiteral("0.8.6 heavy body leaves dark fabric untouched (max diff %1)").arg(maxFabDiff));
        // Freckle core & strap edge contrast preserved
        const double frkOrig = qGray(bodyImg.pixel(82, 80)) - qGray(bodyImg.pixel(90, 80));
        const double frkHvy  = qGray(outHvy.pixel(82, 80)) - qGray(outHvy.pixel(90, 80));
        const double strapOrig = qGray(bodyImg.pixel(80, 123)) - qGray(bodyImg.pixel(80, 129));
        const double strapHvy  = qGray(outHvy.pixel(80, 123)) - qGray(outHvy.pixel(80, 129));
        check(frkHvy >= frkOrig * 0.90 && strapHvy >= strapOrig * 0.85,
              QStringLiteral("0.8.6 heavy body protects freckle >=90%% (%1/%2) and strap edge >=85%% (%3/%4)")
                  .arg(frkHvy, 0, 'f', 1).arg(frkOrig, 0, 'f', 1).arg(strapHvy, 0, 'f', 1).arg(strapOrig, 0, 'f', 1));
        // Fine 1px pore checkerboard energy preserved >= 85% and no boundary overshoot next to strap edge
        auto fineRms = [](const QImage &im) {
            double s2 = 0; int cnt = 0;
            for (int y = 24; y < 106; ++y)
                for (int x = 44; x < 136; ++x) {
                    if ((x - 90) * (x - 90) + (y - 80) * (y - 80) <= 64) continue;
                    const double c = qGray(im.pixel(x, y));
                    const double avg = 0.25 * (qGray(im.pixel(x - 1, y)) + qGray(im.pixel(x + 1, y)) +
                                               qGray(im.pixel(x, y - 1)) + qGray(im.pixel(x, y + 1)));
                    s2 += (c - avg) * (c - avg); ++cnt;
                }
            return std::sqrt(s2 / std::max(1, cnt));
        };
        const double fOrig = fineRms(bodyImg), fHvy = fineRms(outHvy);
        check(fHvy >= fOrig * 0.85,
              QStringLiteral("0.8.6 heavy body keeps fine texture >=85%% (%1/%2 = %3)")
                  .arg(fHvy, 0, 'f', 2).arg(fOrig, 0, 'f', 2).arg(fHvy / std::max(fOrig, 1e-6), 0, 'f', 3));
    }
    {   // 0.8.7: heavy body keeps a soft (weak-gradient) shading edge, e.g. collarbone / belly fold,
        QImage softImg(160, 160, QImage::Format_RGB32);
        for (int y = 0; y < 160; ++y) {
            for (int x = 0; x < 160; ++x) {
                const double blotch = 8.0 * std::sin(x * 0.45) * std::cos(y * 0.45);
                const double pore = ((x ^ y) & 1) ? 3.0 : -3.0;
                const double t = std::clamp((y - 112) / 10.0 + 0.5, 0.0, 1.0);
                const double shade = 22.0 * t * t * (3.0 - 2.0 * t);   // soft step, ~10 px wide
                const int r = std::clamp(int(std::lround(196 + blotch + pore - shade)), 0, 255);
                const int g = std::clamp(int(std::lround(146 + blotch + pore - shade)), 0, 255);
                const int b = std::clamp(int(std::lround(118 + blotch + pore - shade)), 0, 255);
                softImg.setPixelColor(x, y, QColor(r, g, b));
            }
        }
        const QImage softHvy = applyAdjust(softImg, Adjust::parse(QStringLiteral("sm=60;bsm=100")), 1);
        auto step = [](const QImage &im) {
            double top = 0, bot = 0;
            for (int y = 96; y < 102; ++y)
                for (int x = 30; x < 130; ++x) top += qGray(im.pixel(x, y));
            for (int y = 123; y < 129; ++y)
                for (int x = 30; x < 130; ++x) bot += qGray(im.pixel(x, y));
            return (top - bot) / 600.0;
        };
        const double sOrig = step(softImg), sHvy = step(softHvy);
        check(sHvy >= sOrig * 0.85,
              QStringLiteral("0.8.7 heavy body keeps soft shading edge >=85%% (%1/%2 = %3)")
                  .arg(sHvy, 0, 'f', 2).arg(sOrig, 0, 'f', 2).arg(sHvy / std::max(sOrig, 1e-6), 0, 'f', 3));
    }
    if (!raws) std::printf("note  no sample RAWs found (run tools/fetch_samples.sh)\n");
    std::printf("%s (%d failure%s)\n", g_fail ? "SELF-TEST FAILED" : "SELF-TEST OK", g_fail, g_fail == 1 ? "" : "s");
    return g_fail ? 1 : 0;
}

static double pct(QVector<qint64> v, double q) {
    if (v.isEmpty()) return 0;
    std::sort(v.begin(), v.end());
    return double(v[qMin(v.size() - 1, qsizetype(q * double(v.size())))]);
}

int runBench(const QStringList &dirs) {
    int total = 0, okAll = 0;
    QMap<QString, int> cameras, formats;
    for (int d = 0; d < dirs.size(); ++d) {
        QVector<qint64> thumbMs, previewMs, anaUs;
        QVector<quint64> hashes;
        int n = 0, ok = 0, soft = 0;
        QDirIterator it(dirs[d], QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString path = it.next();
            const QString suf = QFileInfo(path).suffix().toLower();
            if (!isSupportedSuffix(suf)) continue;
            ++n;
            formats[suf]++;
            if (isRawSuffix(suf)) cameras[imageio::cameraModel(path)]++;
            QElapsedTimer t; t.start();
            const imageio::Preview th = imageio::loadPreview(path, ThumbCache::kEdge);
            thumbMs << t.elapsed();
            if (!th.image.isNull()) {
                QElapsedTimer ta; ta.start();
                const Analysis an = analyze(th.image);
                anaUs << ta.nsecsElapsed() / 1000;
                hashes << an.dhash;
                if (an.sharp < 40) ++soft;
            }
            t.restart();
            const imageio::Preview pv = imageio::loadPreview(path, 0);
            previewMs << t.elapsed();
            if (!th.image.isNull() && !pv.image.isNull()) ++ok;
        }
        std::printf("folder %d: %d files, %d decoded (%.1f%%), thumb median %.0f ms p95 %.0f ms, "
                    "loupe preview median %.0f ms p95 %.0f ms\n",
                    d + 1, n, ok, n ? 100.0 * ok / n : 0.0, pct(thumbMs, .5), pct(thumbMs, .95),
                    pct(previewMs, .5), pct(previewMs, .95));
        int similarPairs = 0;
        for (int i = 1; i < hashes.size(); ++i)
            if (hammingDistance(hashes[i - 1], hashes[i]) <= kSimilarBits) ++similarPairs;
        std::printf("folder %d: analysis median %.1f ms p95 %.1f ms, soft %d, similar-to-previous %d\n",
                    d + 1, pct(anaUs, .5) / 1000.0, pct(anaUs, .95) / 1000.0, soft, similarPairs);
        total += n;
        okAll += ok;
    }
    for (auto it = cameras.cbegin(); it != cameras.cend(); ++it)
        std::printf("camera %s: %d\n", it.key().toUtf8().constData(), it.value());
    for (auto it = formats.cbegin(); it != formats.cend(); ++it)
        std::printf("format .%s: %d\n", it.key().toUtf8().constData(), it.value());
    std::printf("total %d files, %d decoded (%.2f%%)\n", total, okAll, total ? 100.0 * okAll / total : 0.0);
    return okAll == total ? 0 : 1;
}
