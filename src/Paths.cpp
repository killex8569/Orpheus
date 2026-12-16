#include "Paths.h"

#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>
#include <QUrl>

Paths Paths::resolve()
{
    Paths p;
    const QByteArray custom = qgetenv("ORPHEUS_HOME");
    if (!custom.isEmpty()) {
        p.data = QString::fromLocal8Bit(custom);
    } else {
#ifdef Q_OS_ANDROID
        // GenericDataLocation y désigne le stockage partagé, interdit en écriture (Android 11+).
        p.data = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/orpheus";
#else
        p.data = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/orpheus";
#endif
    }
    p.library = p.data + "/library";
    p.covers = p.data + "/covers";
    p.bin = p.data + "/bin";
    p.db = p.data + "/orpheus.db";
    for (const QString &dir : {p.data, p.library, p.covers, p.bin})
        QDir().mkpath(dir);
    return p;
}

QString Paths::coverFile(const QString &ytId) const
{
    return covers + "/" + ytId + ".jpg";
}

QString androidFolderPath(const QString &uri, const QString &internalStorage)
{
    const QUrl url(uri);
    const QString doc = url.path(QUrl::FullyDecoded).section(QStringLiteral("/tree/"), 1);
    const QString volume = doc.section(':', 0, 0);
    if (url.host() != QLatin1String("com.android.externalstorage.documents") || volume.isEmpty())
        return {};
    return (volume == QLatin1String("primary") ? internalStorage : "/storage/" + volume) + "/" + doc.section(':', 1);
}

QString findExecutable(const QString &name)
{
    QString found = QStandardPaths::findExecutable(name);
    if (!found.isEmpty())
        return found;
    const QString home = QDir::homePath();
    return QStandardPaths::findExecutable(
        name, {home + "/.local/bin", home + "/.deno/bin", "/usr/local/bin", "/usr/bin"});
}
