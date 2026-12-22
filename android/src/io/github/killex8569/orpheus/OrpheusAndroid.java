package io.github.killex8569.orpheus;

import android.Manifest;
import android.app.Activity;
import android.app.Dialog;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.net.wifi.WifiManager;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.view.WindowManager;
import android.webkit.CookieManager;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.FrameLayout;
import android.widget.Toast;

import java.io.File;
import java.io.FileInputStream;
import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.net.URLConnection;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

import com.yausername.ffmpeg.FFmpeg;
import com.yausername.youtubedl_android.YoutubeDL;

// Fonctions Android appelées depuis le C++ (src/AndroidBridge.cpp, src/AndroidMedia.cpp).
public class OrpheusAndroid {
    private static final Handler main = new Handler(Looper.getMainLooper());
    private static WifiManager.MulticastLock multicastLock;

    // Commande de lecture venue du système (notification, écran verrouillé, casque) :
    // play | pause | toggle | next | prev | shuffle | repeat | seek:<secondes>.
    // Enregistrée par setupAndroidMedia().
    public static native void nativeCommand(String command);

    static void command(String command) {
        try {
            nativeCommand(command);
        } catch (UnsatisfiedLinkError e) {
            // Orpheus n'est pas (encore) chargé dans ce processus : rien à commander.
        }
    }

    // Cookie « sp_dc » obtenu par showSpotifyLogin(). Enregistrée par setupAndroidMedia().
    public static native void nativeSpotifyCookie(String value);

    private static Context appContext(Context ctx) {
        Context app = ctx.getApplicationContext();
        return app != null ? app : ctx;
    }

    // ---------- yt-dlp (youtubedl-android) : appels bloquants, hors du thread principal ----------

    // "" si tout est prêt, sinon le message d'erreur.
    public static String initYtDlp(Context ctx) {
        try {
            Context app = appContext(ctx);
            YoutubeDL.getInstance().init(app);
            FFmpeg.getInstance().init(app);
            return "";
        } catch (Throwable e) {
            return String.valueOf(e);
        }
    }

    private static final String RELEASES = "https://github.com/yt-dlp/yt-dlp/releases";

    // « ok:message » ou « error:message ». Comme sur ordinateur : la dernière version est lue
    // dans la redirection de releases/latest, pas par l'API GitHub (limitée à 60 appels par
    // heure, ce que updateYoutubeDL() de youtubedl-android ne supporte pas), et yt-dlp n'est
    // téléchargé que s'il a changé. Le fichier remplacé est celui qu'utilise la bibliothèque.
    public static String updateYtDlp(Context ctx) {
        try {
            File dir = new File(appContext(ctx).getNoBackupFilesDir(), "youtubedl-android/yt-dlp");
            File target = new File(dir, "yt-dlp");
            File tagFile = new File(dir, "orpheus-version");
            HttpURLConnection c = (HttpURLConnection) new URL(RELEASES + "/latest").openConnection();
            c.setInstanceFollowRedirects(false);
            c.setConnectTimeout(20000);
            c.setReadTimeout(20000);
            int code = c.getResponseCode();
            String location = c.getHeaderField("Location");
            c.disconnect();
            if (location == null || !location.contains("/tag/"))
                return "error:dernière version de yt-dlp introuvable (HTTP " + code + ")";
            String tag = location.substring(location.lastIndexOf('/') + 1);
            if (target.exists() && tagFile.exists()
                && tag.equals(new String(Files.readAllBytes(tagFile.toPath()), StandardCharsets.UTF_8).trim()))
                return "ok:yt-dlp est déjà à jour";
            File part = new File(dir, "yt-dlp.part");
            try (InputStream in = new URL(RELEASES + "/download/" + tag + "/yt-dlp").openStream()) {
                Files.copy(in, part.toPath(), StandardCopyOption.REPLACE_EXISTING);
            }
            // Archive Python exécutable : commence par « #! » ; sinon (page d'erreur…), on garde l'ancienne.
            byte[] head = new byte[2];
            try (InputStream in = new FileInputStream(part)) {
                if (in.read(head) != 2 || head[0] != '#' || head[1] != '!' || part.length() < 1000000) {
                    part.delete();
                    return "error:téléchargement de yt-dlp incomplet";
                }
            }
            if (!part.renameTo(target)) {
                part.delete();
                return "error:impossible de remplacer yt-dlp";
            }
            Files.write(tagFile.toPath(), tag.getBytes(StandardCharsets.UTF_8));
            return "ok:yt-dlp " + tag + " installé";
        } catch (Throwable e) {
            return "error:mise à jour de yt-dlp impossible : " + e;
        }
    }

    public static String nativeLibDir(Context ctx) {
        return appContext(ctx).getApplicationInfo().nativeLibraryDir;
    }

    public static String noBackupDir(Context ctx) {
        return appContext(ctx).getNoBackupFilesDir().getAbsolutePath();
    }

    public static String cacheDir(Context ctx) {
        return appContext(ctx).getCacheDir().getAbsolutePath();
    }

    // ---------- Jam ----------

    public static synchronized void setMulticastLock(Context ctx, boolean on) {
        if (multicastLock == null) {
            WifiManager wifi = (WifiManager) appContext(ctx).getSystemService(Context.WIFI_SERVICE);
            if (wifi == null)
                return;
            multicastLock = wifi.createMulticastLock("orpheus-jam");
            multicastLock.setReferenceCounted(false);
        }
        if (on)
            multicastLock.acquire();
        else if (multicastLock.isHeld())
            multicastLock.release();
    }

    // ---------- Lecture en arrière-plan ----------

    // Titre vide : plus rien à lire, le service et sa notification s'arrêtent. Pochette :
    // URL file:// ou https://. Position et durée en ms ; repeat : Player::Repeat.
    public static void updateMedia(final Context ctx, final String title, final String artist, final String cover,
                                   final boolean playing, final long position, final long duration,
                                   final boolean shuffle, final int repeat) {
        final Context app = appContext(ctx);
        main.post(() -> {
            OrpheusService.title = title;
            OrpheusService.artist = artist;
            OrpheusService.playing = playing;
            OrpheusService.position = position;
            OrpheusService.positionTime = SystemClock.elapsedRealtime();
            OrpheusService.duration = duration;
            OrpheusService.shuffle = shuffle;
            OrpheusService.repeat = repeat;
            if (!cover.equals(OrpheusService.coverUrl)) {
                OrpheusService.coverUrl = cover;
                OrpheusService.cover = null;
                if (!cover.isEmpty())
                    loadCover(cover);
            }
            OrpheusService service = OrpheusService.instance;
            if (title.isEmpty()) {
                if (service != null)
                    service.finish();
            } else if (service != null) {
                service.refresh();
            } else if (playing) {
                try {
                    app.startForegroundService(new Intent(app, OrpheusService.class));
                } catch (Exception e) {
                    // Démarrage refusé en arrière-plan (Android 12+) : réessayé au prochain changement.
                }
            }
        });
    }

    // Réseau ou disque : hors du thread principal, une pochette à la fois.
    private static final ExecutorService coverLoader = Executors.newSingleThreadExecutor();

    private static void loadCover(final String url) {
        coverLoader.execute(() -> {
            Bitmap bitmap = null;
            try {
                URLConnection c = new URL(url).openConnection();
                c.setConnectTimeout(10000);
                c.setReadTimeout(10000);
                try (InputStream in = c.getInputStream()) {
                    bitmap = BitmapFactory.decodeStream(in);
                }
                // Pochette en 1280×720 : trop lourde pour passer au système (limite d'environ 1 Mo).
                int side = bitmap == null ? 0 : Math.max(bitmap.getWidth(), bitmap.getHeight());
                if (side > 512)
                    bitmap = Bitmap.createScaledBitmap(bitmap, bitmap.getWidth() * 512 / side, bitmap.getHeight() * 512 / side, true);
            } catch (Throwable e) {
                // Pas de pochette (hors ligne…) : la notification s'en passe.
            }
            final Bitmap loaded = bitmap;
            main.post(() -> {
                if (!url.equals(OrpheusService.coverUrl))
                    return;  // morceau suivant déjà là
                OrpheusService.cover = loaded;
                if (OrpheusService.instance != null)
                    OrpheusService.instance.refresh();
            });
        });
    }

    public static void requestNotificationPermission(final Context ctx) {
        if (Build.VERSION.SDK_INT < 33 || !(ctx instanceof Activity))
            return;
        final Activity activity = (Activity) ctx;
        if (activity.checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) == PackageManager.PERMISSION_GRANTED)
            return;
        main.post(() -> activity.requestPermissions(new String[] {Manifest.permission.POST_NOTIFICATIONS}, 1));
    }

    // Android 9 et 10 : écrire dans le stockage partagé demande une permission (ensuite, chaque
    // application peut écrire ses fichiers dans Music). true si elle manquait : elle est demandée.
    public static boolean requestStoragePermission(Context ctx) {
        if (Build.VERSION.SDK_INT >= 30 || !(ctx instanceof Activity))
            return false;
        final Activity activity = (Activity) ctx;
        if (activity.checkSelfPermission(Manifest.permission.WRITE_EXTERNAL_STORAGE) == PackageManager.PERMISSION_GRANTED)
            return false;
        main.post(() -> activity.requestPermissions(new String[] {Manifest.permission.WRITE_EXTERNAL_STORAGE}, 2));
        return true;
    }

    // ---------- Connexion Spotify ----------

    // Page de connexion de Spotify dans l'application (Android interdit de lire les cookies du
    // navigateur). Elle se ferme dès que Spotify a ouvert la session (cookie « sp_dc »).
    public static void showSpotifyLogin(Context ctx) {
        if (!(ctx instanceof Activity))
            return;
        final Activity activity = (Activity) ctx;
        main.post(() -> {
            final WebView web;
            try {
                web = new WebView(activity);
            } catch (RuntimeException e) {  // composant WebView désactivé ou en cours de mise à jour
                Toast.makeText(activity, "Android System WebView est indisponible", Toast.LENGTH_LONG).show();
                return;
            }
            final Dialog dialog = new Dialog(activity, android.R.style.Theme_DeviceDefault_NoActionBar);
            web.getSettings().setJavaScriptEnabled(true);
            web.getSettings().setDomStorageEnabled(true);
            web.setWebViewClient(new WebViewClient() {
                @Override
                public void onPageStarted(WebView view, String url, Bitmap favicon) {
                    checkSession();
                }

                @Override
                public void onPageFinished(WebView view, String url) {
                    checkSession();
                }

                private void checkSession() {
                    String cookies = CookieManager.getInstance().getCookie("https://open.spotify.com");
                    if (cookies == null || !dialog.isShowing())
                        return;
                    for (String cookie : cookies.split("; *")) {
                        if (!cookie.startsWith("sp_dc="))
                            continue;
                        // Orpheus garde la session : la page l'oublie, pour pouvoir changer de compte.
                        CookieManager.getInstance().removeAllCookies(null);
                        dialog.dismiss();
                        nativeSpotifyCookie(cookie);
                        return;
                    }
                }
            });
            // Marges : barres du système (plein écran imposé par Android 15) et clavier.
            FrameLayout root = new FrameLayout(activity);
            root.setFitsSystemWindows(true);
            root.addView(web);
            dialog.setContentView(root);
            dialog.getWindow().setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_ADJUST_RESIZE);
            dialog.setOnDismissListener(d -> web.destroy());
            dialog.show();
            web.loadUrl("https://accounts.spotify.com/login");
        });
    }

    public static void moveTaskToBack(Context ctx) {
        if (ctx instanceof Activity) {
            final Activity activity = (Activity) ctx;
            main.post(() -> activity.moveTaskToBack(true));
        }
    }
}
