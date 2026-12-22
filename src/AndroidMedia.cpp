// Android : notification de lecture et commandes du système (écran verrouillé, casque,
// Bluetooth), l'équivalent de MPRIS sous Linux. Voir OrpheusService.java.

#include <QCoreApplication>
#include <QJniEnvironment>
#include <QJniObject>
#include <QPointer>
#include <QVariant>

#include "AndroidBridge.h"
#include "Backend.h"

namespace {

QPointer<Backend> g_backend;

// Appelé par Java depuis le thread principal d'Android : relayé au thread de Qt.
void JNICALL nativeCommand(JNIEnv *, jclass, jstring command)
{
    const QString c = QJniObject(command).toString();
    QMetaObject::invokeMethod(
        qApp, [c] {
            Backend *b = g_backend;
            if (!b)
                return;
            if (c == QLatin1String("toggle") || (c == QLatin1String("play") && b->paused())
                || (c == QLatin1String("pause") && !b->paused()))
                b->togglePlay();
            else if (c == QLatin1String("next"))
                b->next();
            else if (c == QLatin1String("prev"))
                b->prev();
            else if (c == QLatin1String("shuffle"))
                b->toggleShuffle();
            else if (c == QLatin1String("repeat"))
                b->cycleRepeat();
            else if (c.startsWith(QLatin1String("seek:")))
                b->seek(c.mid(5).toDouble());
        },
        Qt::QueuedConnection);
}

void JNICALL nativeSpotifyCookie(JNIEnv *, jclass, jstring cookie)
{
    const QString c = QJniObject(cookie).toString();
    QMetaObject::invokeMethod(
        qApp, [c] {
            if (g_backend)
                g_backend->spotifyConnectCookie(c, QStringLiteral("Orpheus"));
        },
        Qt::QueuedConnection);
}

}  // namespace

void setupAndroidMedia(Backend *backend)
{
    g_backend = backend;
    const JNINativeMethod methods[] = {
        {"nativeCommand", "(Ljava/lang/String;)V", reinterpret_cast<void *>(nativeCommand)},
        {"nativeSpotifyCookie", "(Ljava/lang/String;)V", reinterpret_cast<void *>(nativeSpotifyCookie)},
    };
    QJniEnvironment().registerNativeMethods("io/github/killex8569/orpheus/OrpheusAndroid", methods, 2);
    AndroidBridge::requestNotificationPermission();

    // Notification mise à jour seulement quand ce qu'elle affiche change. La position avance
    // toute seule côté Android : renvoyée aux pauses, fins de chargement et sauts (force).
    auto update = [backend](bool force) {
        static QVariantList last;
        const QString title = backend->hasTrack() ? backend->title() : QString();
        const bool playing = !backend->paused() || backend->loading();
        const QVariantList now{title, backend->artist(), backend->cover(), playing, backend->loading(),
                               backend->duration(), backend->shuffle(), backend->repeat()};
        if (now == last && !force)
            return;
        last = now;
        AndroidBridge::updateMedia(title, backend->artist(), backend->cover(), playing, backend->position(),
                                   backend->duration(), backend->shuffle(), backend->repeat());
    };
    QObject::connect(backend, &Backend::trackChanged, backend, [update] { update(false); });
    QObject::connect(backend, &Backend::playerChanged, backend, [update] { update(false); });
    QObject::connect(backend, &Backend::seeked, backend, [update] { update(true); });
}
