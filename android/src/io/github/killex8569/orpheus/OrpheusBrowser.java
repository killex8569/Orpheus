package io.github.killex8569.orpheus;

import android.media.MediaDescription;
import android.media.browse.MediaBrowser;
import android.media.session.MediaSession;
import android.os.Bundle;
import android.service.media.MediaBrowserService;

import java.util.Collections;
import java.util.List;

// Reprise de la lecture (Android 11+) : sans ce service, le système retire les commandes
// multimédias (volet, écran verrouillé) après une dizaine de minutes en pause. Avec lui, il garde
// le lecteur dans les réglages rapides, et son bouton Lecture passe par la session d'OrpheusService.
public class OrpheusBrowser extends MediaBrowserService {
    @Override
    public void onCreate() {
        super.onCreate();
        if (OrpheusService.instance != null)
            setSessionToken(OrpheusService.instance.session.getSessionToken());
    }

    @Override
    public BrowserRoot onGetRoot(String clientPackage, int clientUid, Bundle rootHints) {
        // Rien à reprendre si Orpheus ne lit plus rien, ou si la session a changé depuis onCreate().
        OrpheusService service = OrpheusService.instance;
        MediaSession.Token token = getSessionToken();
        if (service == null || token == null || !token.equals(service.session.getSessionToken()))
            return null;
        return new BrowserRoot("orpheus", null);
    }

    @Override
    public void onLoadChildren(String parentId, Result<List<MediaBrowser.MediaItem>> result) {
        // Le morceau en cours : ce que le lecteur de reprise affiche.
        MediaDescription current = new MediaDescription.Builder()
            .setMediaId("current")
            .setTitle(OrpheusService.title)
            .setSubtitle(OrpheusService.artist)
            .setIconBitmap(OrpheusService.cover)
            .build();
        result.sendResult(Collections.singletonList(new MediaBrowser.MediaItem(current, MediaBrowser.MediaItem.FLAG_PLAYABLE)));
    }
}
