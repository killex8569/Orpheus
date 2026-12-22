package io.github.killex8569.orpheus;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.graphics.Bitmap;
import android.graphics.drawable.Icon;
import android.media.MediaMetadata;
import android.media.session.MediaSession;
import android.media.session.PlaybackState;
import android.os.Build;
import android.os.Bundle;
import android.os.IBinder;
import android.os.PowerManager;

// Service au premier plan pendant la lecture : Android ne coupe pas Orpheus en arrière-plan,
// et la notification (comme l'écran verrouillé et les boutons du casque) pilote la lecture.
// État et commandes passent par OrpheusAndroid, toujours sur le thread principal d'Android.
public class OrpheusService extends Service {
    static OrpheusService instance;
    static String title = "";
    static String artist = "";
    static boolean playing;
    static String coverUrl = "";
    static Bitmap cover;          // chargée par OrpheusAndroid, null en attendant
    static long position;         // ms, relevée à positionTime (SystemClock.elapsedRealtime)
    static long positionTime;
    static long duration;         // ms, 0 = inconnue
    static boolean shuffle;
    static int repeat;            // Player::Repeat : 0 non, 1 la file, 2 le morceau

    private static final String CHANNEL = "playback";
    private static final int NOTIFICATION_ID = 1;
    private static final String[] REPEAT_LABELS = {"Répéter : non", "Répéter : la file", "Répéter : le morceau"};
    private static final int[] REPEAT_ICONS = {R.drawable.media_repeat_off, R.drawable.media_repeat_all, R.drawable.media_repeat_one};

    MediaSession session;
    private PowerManager.WakeLock wakeLock;

    @Override
    public void onCreate() {
        super.onCreate();
        instance = this;
        getSystemService(NotificationManager.class).createNotificationChannel(
            new NotificationChannel(CHANNEL, "Lecture", NotificationManager.IMPORTANCE_LOW));
        session = new MediaSession(this, "Orpheus");
        session.setCallback(new MediaSession.Callback() {
            @Override public void onPlay() { OrpheusAndroid.command("play"); }
            @Override public void onPause() { OrpheusAndroid.command("pause"); }
            @Override public void onStop() { OrpheusAndroid.command("pause"); }
            @Override public void onSkipToNext() { OrpheusAndroid.command("next"); }
            @Override public void onSkipToPrevious() { OrpheusAndroid.command("prev"); }
            @Override public void onSeekTo(long ms) { OrpheusAndroid.command("seek:" + ms / 1000.0); }
            // Boutons aléatoire et répétition des commandes multimédias d'Android 13+.
            @Override public void onCustomAction(String action, Bundle extras) { OrpheusAndroid.command(action); }
        });
        session.setActive(true);
        // Téléchargements et lecture continuent écran éteint.
        wakeLock = getSystemService(PowerManager.class).newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "orpheus:playback");
        wakeLock.setReferenceCounted(false);
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        // Boutons de la notification : l'action de l'intention est la commande.
        if (intent != null && intent.getAction() != null)
            OrpheusAndroid.command(intent.getAction());
        refresh();
        return START_NOT_STICKY;
    }

    void refresh() {
        // Pochette : fond des commandes multimédias (Android 11+) et de l'écran verrouillé.
        MediaMetadata.Builder metadata = new MediaMetadata.Builder()
            .putString(MediaMetadata.METADATA_KEY_TITLE, title)
            .putString(MediaMetadata.METADATA_KEY_ARTIST, artist)
            .putBitmap(MediaMetadata.METADATA_KEY_ALBUM_ART, cover);
        if (duration > 0)  // avec ACTION_SEEK_TO : barre de progression déplaçable
            metadata.putLong(MediaMetadata.METADATA_KEY_DURATION, duration);
        session.setMetadata(metadata.build());

        String shuffleLabel = shuffle ? "Aléatoire : oui" : "Aléatoire : non";
        int shuffleIcon = shuffle ? R.drawable.media_shuffle_on : R.drawable.media_shuffle_off;
        int repeatIcon = REPEAT_ICONS[repeat];
        // Android 13+ construit ses boutons depuis cet état (les actions de la notification ne
        // servent qu'avant) : lecture, précédent, suivant, puis les deux actions personnalisées.
        session.setPlaybackState(new PlaybackState.Builder()
            .setActions(PlaybackState.ACTION_PLAY | PlaybackState.ACTION_PAUSE | PlaybackState.ACTION_PLAY_PAUSE
                        | PlaybackState.ACTION_SKIP_TO_NEXT | PlaybackState.ACTION_SKIP_TO_PREVIOUS
                        | PlaybackState.ACTION_SEEK_TO)
            .setState(playing ? PlaybackState.STATE_PLAYING : PlaybackState.STATE_PAUSED, position, 1f, positionTime)
            .addCustomAction("shuffle", shuffleLabel, shuffleIcon)
            .addCustomAction("repeat", REPEAT_LABELS[repeat], repeatIcon)
            .build());

        Intent open = getPackageManager().getLaunchIntentForPackage(getPackageName());
        Notification notification = new Notification.Builder(this, CHANNEL)
            .setSmallIcon(playing ? android.R.drawable.ic_media_play : android.R.drawable.ic_media_pause)
            .setLargeIcon(cover)
            .setContentTitle(title)
            .setContentText(artist)
            .setContentIntent(open == null ? null
                : PendingIntent.getActivity(this, 0, open, PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT))
            .setCategory(Notification.CATEGORY_TRANSPORT)
            .setVisibility(Notification.VISIBILITY_PUBLIC)
            .setOngoing(playing)
            .addAction(action(shuffleIcon, shuffleLabel, "shuffle", 4))
            .addAction(action(android.R.drawable.ic_media_previous, "Précédent", "prev", 1))
            .addAction(playing ? action(android.R.drawable.ic_media_pause, "Pause", "pause", 2)
                               : action(android.R.drawable.ic_media_play, "Lecture", "play", 2))
            .addAction(action(android.R.drawable.ic_media_next, "Suivant", "next", 3))
            .addAction(action(repeatIcon, REPEAT_LABELS[repeat], "repeat", 5))
            .setStyle(new Notification.MediaStyle()
                .setMediaSession(session.getSessionToken())
                .setShowActionsInCompactView(1, 2, 3))
            .build();
        if (Build.VERSION.SDK_INT >= 29)
            startForeground(NOTIFICATION_ID, notification, ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK);
        else
            startForeground(NOTIFICATION_ID, notification);
        if (playing)
            wakeLock.acquire();
        else if (wakeLock.isHeld())
            wakeLock.release();
    }

    private Notification.Action action(int icon, String label, String command, int requestCode) {
        Intent intent = new Intent(this, OrpheusService.class).setAction(command);
        PendingIntent pending = PendingIntent.getService(this, requestCode, intent,
            PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT);
        return new Notification.Action.Builder(Icon.createWithResource(this, icon), label, pending).build();
    }

    void finish() {
        stopForeground(STOP_FOREGROUND_REMOVE);
        stopSelf();
    }

    @Override
    public void onDestroy() {
        instance = null;
        if (wakeLock.isHeld())
            wakeLock.release();
        session.release();
        super.onDestroy();
    }

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }
}
