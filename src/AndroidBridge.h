#pragma once

// Android uniquement : pont vers android/src/io/github/killex8569/orpheus/OrpheusAndroid.java.

#include <QProcessEnvironment>
#include <QString>
#include <QStringList>
#include <functional>

class QObject;

namespace AndroidBridge {

// Python, yt-dlp, ffmpeg et QuickJS embarqués par la bibliothèque youtubedl-android.
// Android n'exécute que les binaires du dossier des bibliothèques natives de l'APK :
// yt-dlp tourne donc avec « libpython.so », dans l'environnement que prépare la bibliothèque.
struct YtDlpLaunch {
    QString python;          // <nativeLibraryDir>/libpython.so
    QString script;          // yt-dlp (copié par la bibliothèque)
    QString quickjs;         // moteur JavaScript demandé par YouTube
    QStringList extraArgs;   // --ffmpeg-location, --cache-dir
    QProcessEnvironment env;
};
YtDlpLaunch ytdlpLaunch();

// Décompresse Python et ffmpeg au premier lancement (quelques secondes), hors du thread
// principal ; `done` est appelé dans le thread principal si `receiver` existe encore.
void initYtDlp(QObject *receiver, std::function<void(QString error)> done);
void updateYtDlp(QObject *receiver, std::function<void(QString message, bool ok)> done);

// Réception des diffusions UDP du Jam (filtrées par le Wi-Fi sans ce verrou).
void setMulticastLock(bool on);
// Notification de lecture et commandes (écran verrouillé, casque) ; titre vide = arrêt.
// Pochette : URL (file:// ou https://) ; position et durée en secondes ; repeat : Player::Repeat.
void updateMedia(const QString &title, const QString &artist, const QString &cover, bool playing, double position,
                 double duration, bool shuffle, int repeat);
void requestNotificationPermission();
// Mémoire partagée du téléphone (/storage/emulated/0), qui contient Music.
QString sharedStorage();
// Android 9 et 10 : true si la permission d'écrire dans le stockage partagé manquait (elle est demandée).
bool requestStoragePermission();
// Page de connexion de Spotify ; le cookie de session arrive par Backend::spotifyConnectCookie().
void showSpotifyLogin();
// Bouton Retour pendant la lecture : l'application passe en arrière-plan au lieu de quitter.
void moveTaskToBack();

}  // namespace AndroidBridge
