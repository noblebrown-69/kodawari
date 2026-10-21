#include "xmp.h"
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSaveFile>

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

XmpMeta parseXmp(const QString &xml) {
    XmpMeta m;
    m.found = true;
    const int r = findProp(xml, "xmp:Rating").toInt();
    if (r < 0) m.flag = Flag::Reject;
    else m.rating = qBound(0, r, 5);
    const QString label = findProp(xml, "xmp:Label");
    for (int i = 1; i <= Purple; ++i)
        if (label.compare(QLatin1String(kLabels[i]), Qt::CaseInsensitive) == 0) m.label = i;
    const QString pick = findProp(xml, "kodawari:Pick");
    if (pick == "1" && m.flag != Flag::Reject) m.flag = Flag::Pick;
    return m;
}

XmpMeta readXmp(const QString &photoPath) {
    for (const QString &s : sidecarPaths(photoPath)) {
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
    return xml;
}

bool writeXmp(const QString &photoPath, const XmpMeta &m) {
    bool ok = true;
    for (const QString &s : sidecarPaths(photoPath)) {
        QString xml;
        if (QFile f(s); f.open(QIODevice::ReadOnly)) xml = QString::fromUtf8(f.readAll());
        QSaveFile out(s);
        if (!out.open(QIODevice::WriteOnly)) { ok = false; continue; }
        out.write(applyXmp(xml, m).toUtf8());
        ok = out.commit() && ok;
    }
    return ok;
}
