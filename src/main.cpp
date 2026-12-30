// こだわり Kodawari — cull, rate and label RAW shoots, Lightroom-style.
#include "aimask.h"
#include "catalog.h"
#include "exporter.h"
#include "xmp.h"
#include "mainwindow.h"
#include "selftest.h"
#include "theme.h"
#include "thumbcache.h"
#include <QApplication>
#include <QCommandLineParser>
#include <QDir>
#include <QKeyEvent>
#include <QKeySequence>
#include <QSettings>
#include <QTemporaryDir>
#include <QStandardPaths>
#include <QThreadPool>
#include <QTimer>
#include <cstdio>

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("kodawari"));
    QApplication::setOrganizationName(QStringLiteral("kodawari"));
    {
        // 0.2 stored settings under "Unknown Organization"; carry them over once.
        QSettings now;
        if (now.allKeys().isEmpty()) {
            QSettings old(QStringLiteral("Unknown Organization"), QStringLiteral("kodawari"));
            for (const QString &k : old.allKeys()) now.setValue(k, old.value(k));
        }
    }
    QApplication::setApplicationDisplayName(QStringLiteral("こだわり Kodawari"));
    QApplication::setApplicationVersion(QStringLiteral(KODAWARI_VERSION));
    qRegisterMetaType<Photo>();
    aimask::install();

    QCommandLineParser cli;
    cli.setApplicationDescription(QStringLiteral("Kodawari: cull, rate and label RAW shoots."));
    cli.addHelpOption();
    cli.addVersionOption();
    QCommandLineOption selfTest("self-test", "Run headless checks and exit.");
    QCommandLineOption samples("samples", "Sample RAW folder for --self-test.", "dir",
                               QDir::homePath() + QStringLiteral("/kodawari-samples"));
    QCommandLineOption makeSamplesOpt("make-samples", "Write synthetic JPEGs into <dir> and exit.", "dir");
    QCommandLineOption catalogOpt("catalog", "Catalog file.", "file");
    QCommandLineOption screenshot("screenshot", "Render the window to <png> and exit.", "png");
    QCommandLineOption view("view", "Start in grid, loupe or compare.", "name", "grid");
    QCommandLineOption icon("render-icon", "Write the app icon to <png> and exit.", "png");
    QCommandLineOption bench("bench", "Read-only timing over the given folders; prints numbers only.");
    QCommandLineOption sidecars("sidecars", "XMP sidecars: subfolder (default, <folder>/.kodawari/), beside, off, or mirror:<dir>.", "mode");
    QCommandLineOption exportOpt("export", "Export picks of <folder> with profile Web, Client, Instagram or Proof, then exit.", "profile");
    QCommandLineOption scriptOpt("script", "Drive the UI: space-separated keys (e.g. E Right Ctrl+Z), wait:MS, shot:PNG, dump, quit.", "steps");
    QCommandLineOption besideOpt("sidecars-beside", "Copy sidecars of <folder> next to the photos (Lightroom), then exit.");
    QCommandLineOption outOpt("out", "Folder for --export.", "dir");
    cli.addOptions({bench, selfTest, samples, makeSamplesOpt, catalogOpt, screenshot, view, icon, sidecars, exportOpt, outOpt, besideOpt, scriptOpt});
    cli.addPositionalArgument("folder", "Folder to import (files are never moved).");
    cli.process(app);

    if (cli.isSet(bench)) return runBench(cli.positionalArguments());
    if (cli.isSet(selfTest)) {   // never touch the user's real settings
        static QTemporaryDir settingsDir;
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDir.path());
        return runSelfTest(cli.value(samples));
    }
    if (cli.isSet(makeSamplesOpt)) return makeSamples(cli.value(makeSamplesOpt), 12);
    if (cli.isSet(icon)) return theme::renderIcon(512).save(cli.value(icon)) ? 0 : 1;

    {   // Sidecar policy: saved preference, overridable per run.
        QSettings st;
        SidecarPolicy pol{sidecarModeFromName(st.value("sidecars/mode", "subfolder").toString()),
                          st.value("sidecars/mirror").toString()};
        if (cli.isSet(sidecars)) {
            const QString m = cli.value(sidecars);
            pol.mode = sidecarModeFromName(m.section(':', 0, 0));
            if (pol.mode == SidecarMode::Mirror) pol.mirrorRoot = m.section(':', 1);
        }
        if (pol.mode == SidecarMode::Mirror && pol.mirrorRoot.isEmpty())
            pol.mirrorRoot = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/sidecars";
        setSidecarPolicy(pol);
    }
    theme::apply(app);
    const QString data = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    const QString cache = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    Catalog catalog;
    const QString catFile = cli.isSet(catalogOpt) ? cli.value(catalogOpt) : data + "/catalog.db";
    if (!catalog.open(catFile)) {
        std::fprintf(stderr, "kodawari: cannot open catalog %s: %s\n", catFile.toUtf8().constData(),
                     catalog.error().toUtf8().constData());
        return 1;
    }
    if (cli.isSet(besideOpt)) {
        if (cli.positionalArguments().isEmpty()) return 2;
        int ok = 0, n = 0;
        for (const Photo &p : catalog.importFolder(cli.positionalArguments().constFirst())) {
            XmpMeta x; x.rating = p.rating; x.label = p.label; x.flag = p.flag; x.keywords = p.keywords; x.develop = p.develop;
            ++n; ok += writeSidecarsBeside(p.path, x);
        }
        std::printf("wrote sidecars next to %d of %d photos\n", ok, n);
        return ok == n ? 0 : 1;
    }
    if (cli.isSet(exportOpt)) {
        if (cli.positionalArguments().isEmpty() || !cli.isSet(outOpt)) { std::fprintf(stderr, "kodawari: --export needs a folder and --out\n"); return 2; }
        ExportProfile prof;
        bool found = false;
        for (const ExportProfile &p : exportProfiles())
            if (p.name.compare(cli.value(exportOpt), Qt::CaseInsensitive) == 0) { prof = p; found = true; }
        if (!found) { std::fprintf(stderr, "kodawari: unknown profile\n"); return 2; }
        int n = 0, ok = 0;
        for (const Photo &p : catalog.importFolder(cli.positionalArguments().constFirst()))
            if (p.flag == Flag::Pick) { ++n; ok += !exportPhoto(p, prof, cli.value(outOpt), nullptr, n).isEmpty(); }
        std::printf("exported %d of %d picks\n", ok, n);
        return ok == n ? 0 : 1;
    }
    ThumbCache thumbs(cache + "/thumbs");
    MainWindow w(catalog, thumbs);
    if (!cli.positionalArguments().isEmpty()) w.importFolder(cli.positionalArguments().constFirst());
    const QString v = cli.value(view);
    w.showView(v == "loupe" ? MainWindow::Loupe : v == "compare" ? MainWindow::Compare : v == "survey" ? MainWindow::Survey : MainWindow::Grid);
    w.show();

    if (cli.isSet(scriptOpt)) {
        auto *steps = new QStringList(cli.value(scriptOpt).split(' ', Qt::SkipEmptyParts));
        auto *timer = new QTimer(&app);
        QObject::connect(timer, &QTimer::timeout, &app, [&w, steps, timer] {
            if (steps->isEmpty()) { QApplication::quit(); return; }
            const QString t = steps->takeFirst();
            if (t.startsWith("wait:")) { timer->setInterval(t.mid(5).toInt()); return; }
            timer->setInterval(150);
            if (t.startsWith("shot:")) { w.grab().save(t.mid(5)); return; }
            if (t == "dump") { std::printf("%s\n", w.debugState().toUtf8().constData()); std::fflush(stdout); return; }
            if (t == "quit") { QApplication::quit(); return; }
            if (t.contains(':') && t.section(':', 0, 0).size() > 2) {
                if (!w.scriptCommand(t.section(':', 0, 0), t.section(':', 1).replace("%20", " ")))
                    std::printf("bad step %s\n", t.toUtf8().constData());
                return;
            }
            const QKeySequence ks(t == "Space" ? QStringLiteral("Space") : t);
            if (ks.isEmpty()) { std::printf("bad step %s\n", t.toUtf8().constData()); return; }
            const QKeyCombination kc = ks[0];
            QKeyEvent press(QEvent::KeyPress, kc.key(), kc.keyboardModifiers());
            QWidget *target = QApplication::focusWidget() ? QApplication::focusWidget() : &w;
            QApplication::sendEvent(target, &press);
        });
        timer->start(1500);
    }
    if (cli.isSet(screenshot)) {
        const QString out = cli.value(screenshot);
        auto *timer = new QTimer(&app);
        int ticks = 0;
        QObject::connect(timer, &QTimer::timeout, &app, [&w, &thumbs, out, &ticks] {
            if (++ticks < 40 && (thumbs.pending() > 0 || ticks < 15)) return;   // let previews land
            w.grab().save(out);
            QApplication::quit();
        });
        timer->start(250);
    }
    const int rc = QApplication::exec();
    QThreadPool::globalInstance()->waitForDone();
    thumbs.waitForDone();
    return rc;
}
