#include "xmp.h"
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QDir>
#include <QMutex>
#include <QSaveFile>

static QMutex g_policyLock;
static SidecarPolicy g_policy;

void setSidecarPolicy(const SidecarPolicy &p) { QMutexLocker l(&g_policyLock); g_policy = p; }
SidecarPolicy sidecarPolicy() { QMutexLocker l(&g_policyLock); return g_policy; }
QString sidecarModeName(SidecarMode m) {
    switch (m) {
    case SidecarMode::Beside: return QStringLiteral("beside");
    case SidecarMode::Mirror: return QStringLiteral("mirror");
    case SidecarMode::Off: return QStringLiteral("off");
    default: return QStringLiteral("subfolder");
    }
}
SidecarMode sidecarModeFromName(const QString &s) {
    return s == "beside" ? SidecarMode::Beside : s == "mirror" ? SidecarMode::Mirror : s == "off" ? SidecarMode::Off : SidecarMode::Subfolder;
}

static QStringList mirrored(const QString &root, const QStringList &paths) {
    QStringList out;
    for (const QString &p : paths) out << QDir::cleanPath(root + '/' + p);
    return out;
}

QStringList sidecarWritePaths(const QString &photoPath) {
    const SidecarPolicy p = sidecarPolicy();
    switch (p.mode) {
    case SidecarMode::Off: return {};
    case SidecarMode::Mirror: return p.mirrorRoot.isEmpty() ? QStringList() : mirrored(p.mirrorRoot, sidecarPaths(photoPath));
    case SidecarMode::Beside: return sidecarPaths(photoPath);
    default: return {subfolderSidecarPath(photoPath)};
    }
}

QString subfolderSidecarPath(const QString &photoPath) {
    const QFileInfo fi(photoPath);
    return fi.absolutePath() + '/' + QLatin1String(kSidecarDir) + '/' + fi.fileName() + ".xmp";
}

QStringList sidecarReadPaths(const QString &photoPath) {
    const SidecarPolicy p = sidecarPolicy();
    QStringList out;
    if (p.mode == SidecarMode::Mirror && !p.mirrorRoot.isEmpty()) out = mirrored(p.mirrorRoot, sidecarPaths(photoPath));
    out << subfolderSidecarPath(photoPath);
    return out + sidecarPaths(photoPath);
}

static const char *kLabels[] = {"", "Red", "Yellow", "Green", "Blue", "Purple"};

QString labelName(int label) {
    return (label > 0 && label <= Purple) ? QString::fromLatin1(kLabels[label]) : QString();
}

QStringList sidecarPaths(const QString &photoPath) {
    const QFileInfo fi(photoPath);
    return {fi.absolutePath() + '/' + fi.completeBaseName() + ".xmp", fi.absoluteFilePath() + ".xmp"};
}

// Matches prop="v" (attribute form) or <prop>v</prop> (element form).
static QString findProp(const QString &xml, const QString &prop) {
    const QString p = QRegularExpression::escape(prop);
    QRegularExpression attr(p + "\\s*=\\s*\"([^\"]*)\"");
    if (auto m = attr.match(xml); m.hasMatch()) return m.captured(1);
    QRegularExpression elem("<" + p + ">([^<]*)</" + p + ">");
    if (auto m = elem.match(xml); m.hasMatch()) return m.captured(1);
    return {};
}

static QString escapeXml(const QString &s) { return s.toHtmlEscaped(); }
static QString unescapeXml(QString s) {
    s.replace("&lt;", "<").replace("&gt;", ">").replace("&quot;", "\"").replace("&#39;", "'").replace("&apos;", "'");
    return s.replace("&amp;", "&");
}

XmpMeta parseXmp(const QString &xml) {
    XmpMeta m;
    m.found = true;
    const int r = findProp(xml, "xmp:Rating").toInt();
    if (r < 0) m.flag = Flag::Reject;
    else m.rating = qBound(0, r, 5);
    const QString label = findProp(xml, "xmp:Label");
    for (int i = 1; i <= Purple; ++i)
        if (label.compare(QLatin1String(kLabels[i]), Qt::CaseInsensitive) == 0) m.label = i;
    m.develop = unescapeXml(findProp(xml, "kodawari:Develop"));
    QRegularExpression subj("<dc:subject>\\s*<rdf:Bag>(.*?)</rdf:Bag>\\s*</dc:subject>", QRegularExpression::DotMatchesEverythingOption);
    if (auto sm = subj.match(xml); sm.hasMatch()) {
        QRegularExpression li("<rdf:li>([^<]*)</rdf:li>");
        for (auto it = li.globalMatch(sm.captured(1)); it.hasNext();) m.keywords << unescapeXml(it.next().captured(1));
    }
    const QString pick = findProp(xml, "kodawari:Pick");
    if (pick == "1" && m.flag != Flag::Reject) m.flag = Flag::Pick;
    return m;
}

XmpMeta readXmp(const QString &photoPath) {
    for (const QString &s : sidecarReadPaths(photoPath)) {
        QFile f(s);
        if (f.open(QIODevice::ReadOnly)) return parseXmp(QString::fromUtf8(f.readAll()));
    }
    return {};
}

static void setProp(QString &xml, const QString &prop, const QString &value) {
    const QString p = QRegularExpression::escape(prop);
    QRegularExpression attr(p + "\\s*=\\s*\"[^\"]*\"");
    if (xml.contains(attr)) { xml.replace(attr, prop + "=\"" + value + "\""); return; }
    QRegularExpression elem("<" + p + ">[^<]*</" + p + ">");
    if (xml.contains(elem)) { xml.replace(elem, "<" + prop + ">" + value + "</" + prop + ">"); return; }
    const qsizetype at = xml.indexOf("<rdf:Description");
    if (at >= 0) xml.insert(at + 16, "\n    " + prop + "=\"" + value + "\"");
}

static void ensureNs(QString &xml, const QString &prefix, const QString &uri) {
    if (xml.contains("xmlns:" + prefix + "=")) return;
    const qsizetype at = xml.indexOf("<rdf:Description");
    if (at >= 0) xml.insert(at + 16, "\n    xmlns:" + prefix + "=\"" + uri + "\"");
}

QString applyXmp(QString xml, const XmpMeta &m) {
    if (!xml.contains("<rdf:Description")) {
        xml = QStringLiteral(
            "<?xpacket begin=\"\uFEFF\" id=\"W5M0MpCehiHzreSzNTczkc9d\"?>\n"
            "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\" x:xmptk=\"Kodawari " KODAWARI_VERSION "\">\n"
            " <rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">\n"
            "  <rdf:Description rdf:about=\"\">\n"
            "  </rdf:Description>\n"
            " </rdf:RDF>\n"
            "</x:xmpmeta>\n"
            "<?xpacket end=\"w\"?>\n");
    }
    ensureNs(xml, "xmp", "http://ns.adobe.com/xap/1.0/");
    ensureNs(xml, "kodawari", "https://github.com/noblebrown-69/kodawari/ns/1.0/");
    const int rating = m.flag == Flag::Reject ? -1 : m.rating;
    setProp(xml, "xmp:Rating", QString::number(rating));
    setProp(xml, "xmp:Label", labelName(m.label));
    setProp(xml, "kodawari:Pick", QString::number(static_cast<int>(m.flag)));
    setProp(xml, "kodawari:Develop", escapeXml(m.develop));
    // Keywords as dc:subject (a bag); Lightroom and darktable both read it.
    QRegularExpression subj("\\s*<dc:subject>.*?</dc:subject>", QRegularExpression::DotMatchesEverythingOption);
    xml.remove(subj);
    if (!m.keywords.isEmpty()) {
        ensureNs(xml, "dc", "http://purl.org/dc/elements/1.1/");
        QString bag = "\n   <dc:subject>\n    <rdf:Bag>\n";
        for (const QString &k : m.keywords) bag += "     <rdf:li>" + escapeXml(k) + "</rdf:li>\n";
        bag += "    </rdf:Bag>\n   </dc:subject>";
        // A self-closing Description needs opening up first.
        QRegularExpression selfClosing("(<rdf:Description[^>]*?)\\s*/>");
        if (!xml.contains("</rdf:Description>")) xml.replace(selfClosing, "\\1>\n  </rdf:Description>");
        const qsizetype end = xml.indexOf("</rdf:Description>");
        if (end >= 0) xml.insert(end, bag + "\n  ");
    }
    return xml;
}

// Existing sidecar text to update: the target itself, else the first readable
// sidecar (so Lightroom develop settings / darktable history carry over when a
// subfolder or mirror sidecar is first created).
static QString seedXml(const QString &target, const QString &photoPath) {
    QStringList tries{target};
    tries << sidecarReadPaths(photoPath);
    for (const QString &s : tries)
        if (QFile f(s); f.open(QIODevice::ReadOnly)) return QString::fromUtf8(f.readAll());
    return {};
}

static bool writeTo(const QStringList &targets, const QString &photoPath, const XmpMeta &m) {
    bool ok = true;
    for (const QString &s : targets) {
        if (s.compare(photoPath, Qt::CaseInsensitive) == 0 || !s.endsWith(".xmp")) { ok = false; continue; }   // never an original
        QDir().mkpath(QFileInfo(s).absolutePath());
        const QString xml = seedXml(s, photoPath);
        QSaveFile out(s);
        if (!out.open(QIODevice::WriteOnly)) { ok = false; continue; }
        out.write(applyXmp(xml, m).toUtf8());
        ok = out.commit() && ok;
    }
    return ok;
}

bool writeXmp(const QString &photoPath, const XmpMeta &m) { return writeTo(sidecarWritePaths(photoPath), photoPath, m); }

bool writeSidecarsBeside(const QString &photoPath, const XmpMeta &m) {
    return writeTo(sidecarPaths(photoPath), photoPath, m);
}
