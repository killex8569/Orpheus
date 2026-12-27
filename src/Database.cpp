#include "Database.h"

#include <QDateTime>
#include <QDir>
#include <QSet>
#include <QDebug>
#include <QLocale>
#include <algorithm>
#include <QSqlError>
#include <QSqlQuery>

#include "Matcher.h"

static const char *kConn = "orpheus";
static const char *kCacheName = "Cache local";

static const char *kTrackCols =
    "id, yt_id, title, artist, album, duration, thumbnail, file_path, codec, bitrate, "
    "file_size, state, error, spotify_id, play_count, last_played, added_at";

qint64 nowSecs()
{
    return QDateTime::currentSecsSinceEpoch();
}

QVariantMap Playlist::toMap() const
{
    return {{"id", id},
            {"name", name},
            {"kind", kind},
            {"sourceRef", sourceRef},
            {"trackCount", trackCount},
            {"readyCount", readyCount},
            {"totalDuration", totalDuration},
            {"durationText", formatTime(totalDuration)},
            {"diskSize", diskSize},
            {"diskSizeText", QLocale().formattedDataSize(diskSize)},
            {"folder", folder}};
}

QVariantMap ImportJob::toMap() const
{
    return {{"id", id},         {"source", source}, {"name", name},     {"playlistId", playlistId},
            {"total", total},   {"done", done},     {"failed", failed}, {"status", status},
            {"message", message}};
}

namespace {

QSqlQuery exec(const QSqlDatabase &db, const QString &sql, const QVariantList &binds = {})
{
    QSqlQuery q(db);
    q.prepare(sql);
    for (const QVariant &b : binds)
        q.addBindValue(b);
    if (!q.exec())
        qWarning() << "SQL:" << q.lastError().text() << sql.left(120);
    return q;
}

// Les chaînes vides sont stockées en NULL (compatibilité avec le schéma existant).
QVariant nullable(const QString &s)
{
    return s.isEmpty() ? QVariant(QMetaType(QMetaType::QString)) : QVariant(s);
}

QVariant nullable(double d)
{
    return d > 0 ? QVariant(d) : QVariant(QMetaType(QMetaType::Double));
}

Track trackFromQuery(const QSqlQuery &q)
{
    Track t;
    t.id = q.value(0).toLongLong();
    t.ytId = q.value(1).toString();
    t.title = q.value(2).toString();
    t.artist = q.value(3).toString();
    t.album = q.value(4).toString();
    t.duration = q.value(5).toDouble();
    t.thumbnail = q.value(6).toString();
    t.filePath = q.value(7).toString();
    t.codec = q.value(8).toString();
    t.bitrate = q.value(9).toDouble();
    t.fileSize = q.value(10).toLongLong();
    t.state = q.value(11).toString();
    t.error = q.value(12).toString();
    t.spotifyId = q.value(13).toString();
    t.playCount = q.value(14).toLongLong();
    t.lastPlayed = q.value(15).toLongLong();
    t.addedAt = q.value(16).toLongLong();
    return t;
}

const char *kSchema[] = {
    "PRAGMA journal_mode = WAL",
    "PRAGMA foreign_keys = ON",
    "CREATE TABLE IF NOT EXISTS tracks ("
    " id INTEGER PRIMARY KEY, yt_id TEXT NOT NULL UNIQUE, title TEXT NOT NULL, artist TEXT NOT NULL DEFAULT '',"
    " album TEXT, duration REAL, thumbnail TEXT, file_path TEXT, codec TEXT, bitrate REAL, file_size INTEGER,"
    " state TEXT NOT NULL DEFAULT 'remote', error TEXT, spotify_id TEXT, match_key TEXT,"
    " play_count INTEGER NOT NULL DEFAULT 0, last_played INTEGER, added_at INTEGER NOT NULL)",
    "CREATE INDEX IF NOT EXISTS tracks_spotify ON tracks(spotify_id)",
    "CREATE INDEX IF NOT EXISTS tracks_match_key ON tracks(match_key)",
    "CREATE INDEX IF NOT EXISTS tracks_state ON tracks(state)",
    "CREATE TABLE IF NOT EXISTS playlists ("
    " id INTEGER PRIMARY KEY, name TEXT NOT NULL, kind TEXT NOT NULL, source_ref TEXT, created_at INTEGER NOT NULL)",
    "CREATE TABLE IF NOT EXISTS playlist_tracks ("
    " playlist_id INTEGER NOT NULL REFERENCES playlists(id) ON DELETE CASCADE,"
    " track_id INTEGER NOT NULL REFERENCES tracks(id) ON DELETE CASCADE,"
    " position INTEGER NOT NULL, added_at INTEGER NOT NULL, PRIMARY KEY (playlist_id, track_id))",
    "CREATE INDEX IF NOT EXISTS playlist_tracks_track ON playlist_tracks(track_id)",
    "CREATE TABLE IF NOT EXISTS match_cache (key TEXT PRIMARY KEY, yt_id TEXT NOT NULL, created_at INTEGER NOT NULL)",
    "CREATE TABLE IF NOT EXISTS settings (key TEXT PRIMARY KEY, value TEXT NOT NULL)",
    "CREATE TABLE IF NOT EXISTS import_jobs ("
    " id INTEGER PRIMARY KEY, source TEXT NOT NULL, name TEXT NOT NULL, playlist_id INTEGER,"
    " total INTEGER NOT NULL DEFAULT 0, done INTEGER NOT NULL DEFAULT 0, failed INTEGER NOT NULL DEFAULT 0,"
    " status TEXT NOT NULL, message TEXT, created_at INTEGER NOT NULL)",
    "CREATE TABLE IF NOT EXISTS lyrics ("
    " track_id INTEGER PRIMARY KEY REFERENCES tracks(id) ON DELETE CASCADE, status TEXT NOT NULL,"
    " synced TEXT, plain TEXT, instrumental INTEGER NOT NULL DEFAULT 0, fetched_at INTEGER NOT NULL)",
    "CREATE TABLE IF NOT EXISTS plays ("
    " id INTEGER PRIMARY KEY, track_id INTEGER NOT NULL REFERENCES tracks(id) ON DELETE CASCADE,"
    " played_at INTEGER NOT NULL, listened REAL NOT NULL)",
    "CREATE INDEX IF NOT EXISTS plays_time ON plays(played_at)",
    "CREATE TABLE IF NOT EXISTS track_styles ("
    " track_id INTEGER NOT NULL REFERENCES tracks(id) ON DELETE CASCADE,"
    " style TEXT NOT NULL,"
    " source TEXT NOT NULL DEFAULT 'auto',"
    " PRIMARY KEY (track_id, style))",
    "CREATE INDEX IF NOT EXISTS track_styles_style ON track_styles(style)",
    "CREATE TABLE IF NOT EXISTS style_fetches ("
    " track_id INTEGER PRIMARY KEY REFERENCES tracks(id) ON DELETE CASCADE,"
    " status TEXT NOT NULL,"
    " raw_genres TEXT,"
    " fetched_at INTEGER NOT NULL)",
};

}  // namespace

QSqlDatabase Database::db() const
{
    return QSqlDatabase::database(kConn);
}

bool Database::open(const QString &path, QString *error)
{
    QSqlDatabase d = QSqlDatabase::contains(kConn) ? QSqlDatabase::database(kConn)
                                                   : QSqlDatabase::addDatabase("QSQLITE", kConn);
    d.setDatabaseName(path);
    d.setConnectOptions("QSQLITE_BUSY_TIMEOUT=5000");
    if (!d.open()) {
        if (error)
            *error = d.lastError().text();
        return false;
    }
    for (const char *sql : kSchema)
        exec(d, sql);
    // Un téléchargement interrompu par un arrêt brutal sera relancé ; les échecs aussi
    // (souvent des refus temporaires de YouTube).
    exec(d, "UPDATE tracks SET state = 'queued', error = NULL WHERE state IN ('downloading', 'failed')");
    exec(d, "UPDATE import_jobs SET status = 'interrupted', message = 'Interrompu (application fermée)' "
            "WHERE status IN ('running', 'pending')");
    m_settings.clear();
    for (QSqlQuery st = exec(d, "SELECT key, value FROM settings"); st.next();)
        m_settings.insert(st.value(0).toString(), st.value(1).toString());
    // Clés « artiste|titre » calculées par une ancienne règle : refaites une fois. Les
    // correspondances mémorisées (simple cache) repartent de zéro : leur titre n'est pas connu.
    if (setting("match_key_version").toInt() != Matcher::kKeyVersion) {
        d.transaction();
        const QList<Track> all = queryTracks(QStringLiteral("SELECT %1 FROM tracks").arg(kTrackCols));
        for (const Track &t : all)
            exec(d, "UPDATE tracks SET match_key = ? WHERE id = ?", {nullable(Matcher::matchKey(t.artist, t.title)), t.id});
        exec(d, "DELETE FROM match_cache");
        setSetting("match_key_version", QString::number(Matcher::kKeyVersion));
        d.commit();
    }
    // Ordre des playlists choisi par l'utilisateur (ajouté en 1.0.2) ; les playlists
    // existantes gardent leur ordre d'origine (« Cache local », puis ordre alphabétique).
    // Dossier choisi pour les fichiers d'une playlist (1.2.0 ; vide = bibliothèque d'Orpheus).
    QSet<QString> columns;
    for (QSqlQuery c = exec(d, "PRAGMA table_info(playlists)"); c.next();)
        columns.insert(c.value(1).toString());
    if (!columns.contains(QStringLiteral("sort_order")))
        exec(d, "ALTER TABLE playlists ADD COLUMN sort_order INTEGER");
    if (!columns.contains(QStringLiteral("folder")))
        exec(d, "ALTER TABLE playlists ADD COLUMN folder TEXT");
    {
        QList<qint64> unordered;
        for (QSqlQuery u = exec(d, "SELECT id FROM playlists WHERE sort_order IS NULL ORDER BY kind != 'cache', name COLLATE NOCASE"); u.next();)
            unordered << u.value(0).toLongLong();
        QSqlQuery mx = exec(d, "SELECT COALESCE(MAX(sort_order), 0) FROM playlists");
        int next = mx.next() ? mx.value(0).toInt() : 0;
        for (qint64 id : std::as_const(unordered))
            exec(d, "UPDATE playlists SET sort_order = ? WHERE id = ?", {++next, id});
    }
    QSqlQuery q = exec(d, "SELECT id FROM playlists WHERE kind = 'cache'");
    if (q.next()) {
        m_cachePlaylist = q.value(0).toLongLong();
    } else {
        QSqlQuery ins = exec(d, "INSERT INTO playlists(name, kind, created_at, sort_order) VALUES (?, 'cache', ?, 0)",
                             {kCacheName, nowSecs()});
        m_cachePlaylist = ins.lastInsertId().toLongLong();
    }
    return true;
}

// ---------- Réglages ----------

QString Database::setting(const QString &key, const QString &def) const
{
    const auto it = m_settings.constFind(key);
    return it != m_settings.cend() ? *it : def;
}

bool Database::settingBool(const QString &key, bool def) const
{
    const QString v = setting(key);
    return v.isEmpty() ? def : v == QLatin1String("true");
}

void Database::setSetting(const QString &key, const QString &value)
{
    if (const auto it = m_settings.constFind(key); it != m_settings.cend() && *it == value)
        return;
    m_settings.insert(key, value);
    exec(db(), "INSERT INTO settings(key, value) VALUES (?, ?) ON CONFLICT(key) DO UPDATE SET value = excluded.value",
         {key, value});
}

void Database::removeSetting(const QString &key)
{
    if (!m_settings.remove(key))
        return;
    exec(db(), "DELETE FROM settings WHERE key = ?", {key});
}

// ---------- Morceaux ----------

QList<Track> Database::queryTracks(const QString &sql, const QVariantList &binds) const
{
    QSqlQuery q = exec(db(), sql, binds);
    QList<Track> out;
    while (q.next())
        out.append(trackFromQuery(q));
    return out;
}

Track Database::upsertTrack(const Track &t)
{
    const QString key = Matcher::matchKey(t.artist, t.title);
    // Les métadonnées Spotify, plus propres que les titres YouTube, priment.
    exec(db(),
         "INSERT INTO tracks(yt_id, title, artist, album, duration, thumbnail, spotify_id, match_key, added_at) "
         "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?) "
         "ON CONFLICT(yt_id) DO UPDATE SET "
         " title = CASE WHEN excluded.spotify_id IS NOT NULL OR tracks.title = '' OR tracks.title = tracks.yt_id "
         "   THEN excluded.title ELSE tracks.title END,"
         " artist = CASE WHEN excluded.spotify_id IS NOT NULL OR tracks.artist = '' THEN excluded.artist ELSE tracks.artist END,"
         " album = COALESCE(excluded.album, tracks.album),"
         " duration = COALESCE(tracks.duration, excluded.duration),"
         " thumbnail = COALESCE(tracks.thumbnail, excluded.thumbnail),"
         " spotify_id = COALESCE(excluded.spotify_id, tracks.spotify_id),"
         " match_key = CASE WHEN excluded.spotify_id IS NOT NULL OR tracks.match_key IS NULL "
         "   THEN excluded.match_key ELSE tracks.match_key END",
         {t.ytId, t.title.isEmpty() ? t.ytId : t.title, QVariant(t.artist.isEmpty() ? QStringLiteral("") : t.artist), nullable(t.album), nullable(t.duration),
          nullable(t.thumbnail), nullable(t.spotifyId), nullable(key), nowSecs()});
    return trackByYt(t.ytId).value_or(t);
}

std::optional<Track> Database::track(qint64 id) const
{
    auto v = queryTracks(QStringLiteral("SELECT %1 FROM tracks WHERE id = ?").arg(kTrackCols), {id});
    if (v.isEmpty())
        return std::nullopt;
    v.first().styles = trackStyles(id);
    return v.first();
}

std::optional<Track> Database::trackByYt(const QString &ytId) const
{
    const auto v = queryTracks(QStringLiteral("SELECT %1 FROM tracks WHERE yt_id = ?").arg(kTrackCols), {ytId});
    return v.isEmpty() ? std::nullopt : std::optional(v.first());
}

std::optional<Track> Database::findLocalMatch(const QString &spotifyId, const QString &artist, const QString &title) const
{
    if (!spotifyId.isEmpty()) {
        const auto v = queryTracks(
            QStringLiteral("SELECT %1 FROM tracks WHERE spotify_id = ? ORDER BY state = 'ready' DESC LIMIT 1").arg(kTrackCols),
            {spotifyId});
        if (!v.isEmpty())
            return v.first();
    }
    const QString key = Matcher::matchKey(artist, title);
    if (key.isEmpty())
        return std::nullopt;
    const auto v = queryTracks(
        QStringLiteral("SELECT %1 FROM tracks WHERE match_key = ? ORDER BY state = 'ready' DESC LIMIT 1").arg(kTrackCols),
        {key});
    if (!v.isEmpty())
        return v.first();
    QSqlQuery q = exec(db(), "SELECT yt_id FROM match_cache WHERE key = ?", {key});
    if (q.next())
        return trackByYt(q.value(0).toString());
    return std::nullopt;
}

void Database::rememberMatch(const QString &artist, const QString &title, const QString &ytId)
{
    const QString key = Matcher::matchKey(artist, title);
    if (!key.isEmpty())
        exec(db(), "INSERT OR REPLACE INTO match_cache(key, yt_id, created_at) VALUES (?, ?, ?)", {key, ytId, nowSecs()});
}

void Database::setState(qint64 id, const QString &state, const QString &error)
{
    exec(db(), "UPDATE tracks SET state = ?, error = ? WHERE id = ?", {state, nullable(error), id});
}

void Database::setFile(qint64 id, const QString &path, const QString &codec, double bitrate, qint64 size, double duration)
{
    exec(db(),
         "UPDATE tracks SET file_path = ?, codec = ?, bitrate = ?, file_size = ?, state = 'ready', error = NULL, "
         "duration = COALESCE(?, duration) WHERE id = ?",
         {path, nullable(codec), nullable(bitrate), size, nullable(duration), id});
}

void Database::setFilePath(qint64 id, const QString &path)
{
    exec(db(), "UPDATE tracks SET file_path = ? WHERE id = ?", {path, id});
}

void Database::setPlaylistFolder(qint64 id, const QString &folder)
{
    // « Cache local » n'a pas de dossier propre : c'est la bibliothèque d'Orpheus.
    exec(db(), "UPDATE playlists SET folder = ? WHERE id = ? AND kind != 'cache'", {nullable(folder), id});
    ++m_layoutVersion;
}

QString Database::folderForTrack(qint64 trackId) const
{
    // Première playlist (ordre de la barre latérale) contenant le morceau et ayant un dossier.
    QSqlQuery q = exec(db(),
                       "SELECT p.folder FROM playlist_tracks pt JOIN playlists p ON p.id = pt.playlist_id "
                       "WHERE pt.track_id = ? AND p.kind != 'cache' AND p.folder IS NOT NULL AND p.folder != '' "
                       "ORDER BY p.sort_order, p.name COLLATE NOCASE LIMIT 1",
                       {trackId});
    return q.next() ? q.value(0).toString() : QString();
}

QList<qint64> Database::tracksToPlace(const QString &libraryDir) const
{
    // Morceaux en local rangés hors de la bibliothèque, ou présents dans une playlist à dossier.
    const QString prefix = QDir::cleanPath(libraryDir) + '/';
    QSqlQuery q = exec(db(),
                       "SELECT id FROM tracks WHERE state = 'ready' AND file_path IS NOT NULL AND ("
                       " substr(file_path, 1, ?) != ? OR id IN (SELECT pt.track_id FROM playlist_tracks pt "
                       " JOIN playlists p ON p.id = pt.playlist_id "
                       " WHERE p.kind != 'cache' AND p.folder IS NOT NULL AND p.folder != ''))",
                       {prefix.size(), prefix});
    QList<qint64> out;
    while (q.next())
        out << q.value(0).toLongLong();
    return out;
}

void Database::enrichMetadata(qint64 id, const QString &title, const QString &artist, const QString &album)
{
    exec(db(),
         "UPDATE tracks SET "
         " title = CASE WHEN spotify_id IS NULL AND ? IS NOT NULL THEN ? ELSE title END,"
         " artist = CASE WHEN spotify_id IS NULL AND ? IS NOT NULL THEN ? ELSE artist END,"
         " album = COALESCE(album, ?) WHERE id = ?",
         {nullable(title), nullable(title), nullable(artist), nullable(artist), nullable(album), id});
    if (const auto t = track(id); t && t->spotifyId.isEmpty())
        exec(db(), "UPDATE tracks SET match_key = ? WHERE id = ?", {Matcher::matchKey(t->artist, t->title), id});
}

void Database::clearFile(qint64 id)
{
    exec(db(), "UPDATE tracks SET file_path = NULL, codec = NULL, bitrate = NULL, file_size = NULL, state = 'remote' "
               "WHERE id = ?",
         {id});
}

void Database::markStarted(qint64 id)
{
    exec(db(), "UPDATE tracks SET last_played = ? WHERE id = ?", {nowSecs(), id});
    addToPlaylist(m_cachePlaylist, id);
}

qint64 Database::recordPlay(qint64 trackId, double listened)
{
    exec(db(), "UPDATE tracks SET play_count = play_count + 1 WHERE id = ?", {trackId});
    QSqlQuery q = exec(db(), "INSERT INTO plays(track_id, played_at, listened) VALUES (?, ?, ?)", {trackId, nowSecs(), listened});
    return q.lastInsertId().toLongLong();
}

void Database::updatePlay(qint64 playId, double listened)
{
    exec(db(), "UPDATE plays SET listened = ? WHERE id = ?", {listened, playId});
}

ListenStats Database::listenStats(qint64 since) const
{
    ListenStats st;
    QSqlQuery q = exec(db(), "SELECT COALESCE(SUM(listened), 0), COUNT(*), COUNT(DISTINCT track_id) FROM plays WHERE played_at >= ?",
                       {since});
    if (q.next()) {
        st.seconds = q.value(0).toDouble();
        st.plays = q.value(1).toInt();
        st.tracks = q.value(2).toInt();
    }
    return st;
}

QList<TopTrack> Database::topTracks(qint64 since, int limit) const
{
    QStringList cols;
    for (const QString &c : QString(kTrackCols).split(", "))
        cols << "t." + c;
    QSqlQuery q = exec(db(),
                       QStringLiteral("SELECT %1, COUNT(*), SUM(p.listened) FROM plays p JOIN tracks t ON t.id = p.track_id "
                                      "WHERE p.played_at >= ? GROUP BY t.id ORDER BY COUNT(*) DESC, SUM(p.listened) DESC LIMIT ?")
                           .arg(cols.join(", ")),
                       {since, limit});
    const int n = int(cols.size());
    QList<TopTrack> out;
    while (q.next())
        out.append({trackFromQuery(q), q.value(n).toInt(), q.value(n + 1).toDouble()});
    return out;
}

QList<TopArtist> Database::topArtists(qint64 since, int limit, int *distinct) const
{
    QSqlQuery q = exec(db(),
                       "SELECT t.artist, t.title, COUNT(*), SUM(p.listened) FROM plays p JOIN tracks t ON t.id = p.track_id "
                       "WHERE p.played_at >= ? GROUP BY t.id",
                       {since});
    // Regroupement par artiste principal, sans tenir compte de la casse ni des accents
    // (« VALD », « Vald feat. Angèle » → Vald).
    QHash<QString, TopArtist> groups;
    QHash<QString, QHash<QString, int>> spellings;
    while (q.next()) {
        QString artist = q.value(0).toString();
        if (artist.trimmed().isEmpty())
            artist = Matcher::splitYoutubeTitle(q.value(1).toString(), {}).first;
        const QString name = Matcher::primaryArtist(artist);
        const QString key = Matcher::normalize(name);
        if (key.isEmpty())
            continue;
        TopArtist &g = groups[key];
        g.plays += q.value(2).toInt();
        g.seconds += q.value(3).toDouble();
        ++g.tracks;
        spellings[key][name] += q.value(2).toInt();
    }
    QList<TopArtist> out;
    for (auto it = groups.begin(); it != groups.end(); ++it) {
        // Graphie la plus écoutée pour l'affichage.
        const auto &sp = spellings[it.key()];
        int bestCount = -1;
        for (auto s = sp.cbegin(); s != sp.cend(); ++s)
            if (s.value() > bestCount) {
                bestCount = s.value();
                it->name = s.key();
            }
        out.append(*it);
    }
    std::sort(out.begin(), out.end(), [](const TopArtist &a, const TopArtist &b) {
        return a.plays != b.plays ? a.plays > b.plays : a.seconds > b.seconds;
    });
    if (distinct)
        *distinct = int(out.size());
    if (out.size() > limit)
        out.resize(limit);
    return out;
}

std::optional<StoredLyrics> Database::lyrics(qint64 trackId) const
{
    QSqlQuery q = exec(db(), "SELECT status, synced, plain, instrumental, fetched_at FROM lyrics WHERE track_id = ?", {trackId});
    if (!q.next())
        return std::nullopt;
    StoredLyrics l;
    l.status = q.value(0).toString();
    l.synced = q.value(1).toString();
    l.plain = q.value(2).toString();
    l.instrumental = q.value(3).toBool();
    l.fetchedAt = q.value(4).toLongLong();
    return l;
}

void Database::saveLyrics(qint64 trackId, const StoredLyrics &l)
{
    exec(db(),
         "INSERT OR REPLACE INTO lyrics(track_id, status, synced, plain, instrumental, fetched_at) VALUES (?, ?, ?, ?, ?, ?)",
         {trackId, l.status, nullable(l.synced), nullable(l.plain), l.instrumental ? 1 : 0, nowSecs()});
}

QList<Track> Database::tracksNeedingLyrics(int limit) const
{
    QStringList cols;
    for (const QString &c : QString(kTrackCols).split(", "))
        cols << "t." + c;
    return queryTracks(QStringLiteral("SELECT %1 FROM tracks t LEFT JOIN lyrics l ON l.track_id = t.id "
                                      "WHERE t.state = 'ready' AND (l.track_id IS NULL OR (l.status = 'missing' AND l.fetched_at < ?)) "
                                      "ORDER BY COALESCE(t.last_played, t.added_at) DESC LIMIT ?")
                           .arg(cols.join(", ")),
                       {nowSecs() - 7 * 86400, limit});
}

QList<Track> Database::tracksInState(const QString &state) const
{
    return queryTracks(QStringLiteral("SELECT %1 FROM tracks WHERE state = ? ORDER BY id").arg(kTrackCols), {state});
}

QList<Track> Database::searchLocal(const QString &query, int limit) const
{
    // Chaque mot doit apparaître dans le titre, l'artiste ou l'album (dans n'importe quel ordre).
    QStringList conds;
    QVariantList binds;
    for (QString w : query.split(' ', Qt::SkipEmptyParts)) {
        w.remove('%').remove('_');
        if (w.isEmpty())
            continue;
        conds << "(title || ' ' || artist || ' ' || COALESCE(album, '')) LIKE ?";
        binds << '%' + w + '%';
    }
    if (conds.isEmpty())
        return {};
    binds << limit;
    return queryTracks(QStringLiteral("SELECT %1 FROM tracks WHERE state = 'ready' AND %2 ORDER BY play_count DESC LIMIT ?")
                           .arg(kTrackCols, conds.join(" AND ")),
                       binds);
}

// ---------- Cache ----------

QPair<qint64, int> Database::cacheSize() const
{
    QSqlQuery q = exec(db(), "SELECT COALESCE(SUM(file_size), 0), COUNT(*) FROM tracks WHERE state = 'ready'");
    return q.next() ? QPair<qint64, int>(q.value(0).toLongLong(), q.value(1).toInt()) : QPair<qint64, int>(0, 0);
}

QList<Track> Database::evictionCandidates() const
{
    return queryTracks(QStringLiteral("SELECT %1 FROM tracks t WHERE state = 'ready' AND NOT EXISTS ("
                                      " SELECT 1 FROM playlist_tracks pt JOIN playlists p ON p.id = pt.playlist_id"
                                      " WHERE pt.track_id = t.id AND p.kind != 'cache') "
                                      "ORDER BY COALESCE(last_played, added_at) ASC")
                           .arg(kTrackCols));
}

bool Database::isPinned(qint64 trackId) const
{
    QSqlQuery q = exec(db(),
                       "SELECT EXISTS(SELECT 1 FROM playlist_tracks pt JOIN playlists p ON p.id = pt.playlist_id "
                       "WHERE pt.track_id = ? AND p.kind != 'cache')",
                       {trackId});
    return q.next() && q.value(0).toBool();
}

// ---------- Playlists ----------

QList<Playlist> Database::playlists() const
{
    QSqlQuery q = exec(db(),
                       "SELECT p.id, p.name, p.kind, p.source_ref, p.created_at, COUNT(t.id), "
                       " COALESCE(SUM(t.state = 'ready'), 0), COALESCE(SUM(t.duration), 0), "
                       " COALESCE(SUM(CASE WHEN t.state = 'ready' THEN t.file_size END), 0), p.folder "
                       "FROM playlists p LEFT JOIN playlist_tracks pt ON pt.playlist_id = p.id "
                       "LEFT JOIN tracks t ON t.id = pt.track_id "
                       "GROUP BY p.id ORDER BY p.sort_order, p.name COLLATE NOCASE");
    QList<Playlist> out;
    while (q.next()) {
        Playlist p;
        p.id = q.value(0).toLongLong();
        p.name = q.value(1).toString();
        p.kind = q.value(2).toString();
        p.sourceRef = q.value(3).toString();
        p.createdAt = q.value(4).toLongLong();
        p.trackCount = q.value(5).toInt();
        p.readyCount = q.value(6).toInt();
        p.totalDuration = q.value(7).toDouble();
        p.diskSize = q.value(8).toLongLong();
        p.folder = q.value(9).toString();
        out.append(p);
    }
    return out;
}

std::optional<Playlist> Database::playlist(qint64 id) const
{
    for (const Playlist &p : playlists())
        if (p.id == id)
            return p;
    return std::nullopt;
}

qint64 Database::createPlaylist(const QString &name, const QString &kind, const QString &sourceRef)
{
    // Une nouvelle playlist se place en dernier.
    QSqlQuery q = exec(db(),
                       "INSERT INTO playlists(name, kind, source_ref, created_at, sort_order) VALUES (?, ?, ?, ?, "
                       "(SELECT COALESCE(MAX(sort_order), 0) + 1 FROM playlists))",
                       {name, kind, nullable(sourceRef), nowSecs()});
    return q.lastInsertId().toLongLong();
}

void Database::setPlaylistOrder(const QList<qint64> &ids)
{
    ++m_layoutVersion;  // l'ordre décide du dossier d'un morceau présent dans plusieurs playlists
    QSqlDatabase d = db();
    d.transaction();
    for (int i = 0; i < ids.size(); ++i)
        exec(d, "UPDATE playlists SET sort_order = ? WHERE id = ?", {i + 1, ids[i]});
    d.commit();
}

std::optional<qint64> Database::playlistBySource(const QString &kind, const QString &sourceRef) const
{
    QSqlQuery q = exec(db(), "SELECT id FROM playlists WHERE kind = ? AND source_ref = ?", {kind, sourceRef});
    return q.next() ? std::optional(q.value(0).toLongLong()) : std::nullopt;
}

void Database::renamePlaylist(qint64 id, const QString &name)
{
    exec(db(), "UPDATE playlists SET name = ? WHERE id = ?", {name, id});
}

bool Database::deletePlaylist(qint64 id)
{
    if (id == m_cachePlaylist)
        return false;
    ++m_layoutVersion;
    exec(db(), "DELETE FROM playlists WHERE id = ?", {id});
    return true;
}

QList<Track> Database::playlistTracks(qint64 id) const
{
    QStringList cols;
    for (const QString &c : QString(kTrackCols).split(", "))
        cols << "t." + c;
    const int extraColStart = int(cols.size());
    QSqlQuery q = exec(db(),
                       QStringLiteral("SELECT %1, pt.added_at, pt.position FROM playlist_tracks pt "
                                      "JOIN tracks t ON t.id = pt.track_id "
                                      "WHERE pt.playlist_id = ? ORDER BY pt.position")
                           .arg(cols.join(", ")),
                       {id});
    QList<Track> out;
    QHash<qint64, QList<int>> byId;
    while (q.next()) {
        Track t = trackFromQuery(q);
        t.playlistAddedAt = q.value(extraColStart).toLongLong();
        t.playlistPosition = q.value(extraColStart + 1).toInt();
        byId[t.id].append(int(out.size()));
        out.append(t);
    }
    if (!out.isEmpty()) {
        QSqlQuery sq = exec(db(),
                            "SELECT pt.track_id, ts.style FROM playlist_tracks pt "
                            "JOIN track_styles ts ON ts.track_id = pt.track_id "
                            "WHERE pt.playlist_id = ? ORDER BY ts.source DESC, ts.style COLLATE NOCASE",
                            {id});
        while (sq.next()) {
            const qint64 tid = sq.value(0).toLongLong();
            const QString style = sq.value(1).toString();
            for (int idx : byId.value(tid))
                out[idx].styles.append(style);
        }
    }
    return out;
}

void Database::addToPlaylist(qint64 playlistId, qint64 trackId)
{
    if (playlistId != m_cachePlaylist)  // « Cache local » n'a pas de dossier propre
        ++m_layoutVersion;
    exec(db(),
         "INSERT OR IGNORE INTO playlist_tracks(playlist_id, track_id, position, added_at) "
         "VALUES (?, ?, (SELECT COALESCE(MAX(position), 0) + 1 FROM playlist_tracks WHERE playlist_id = ?), ?)",
         {playlistId, trackId, playlistId, nowSecs()});
}

QHash<qint64, bool> Database::playlistsContaining(qint64 trackId, const QString &matchKey) const
{
    QHash<qint64, bool> out;
    if (trackId <= 0 && matchKey.isEmpty())
        return out;
    QSqlQuery q = exec(db(),
                       "SELECT pt.playlist_id, MAX(t.id = ?) FROM playlist_tracks pt JOIN tracks t ON t.id = pt.track_id "
                       "WHERE t.id = ? OR (? != '' AND t.match_key = ?) GROUP BY pt.playlist_id",
                       {trackId, trackId, matchKey, matchKey});
    while (q.next())
        out.insert(q.value(0).toLongLong(), q.value(1).toBool());
    return out;
}

void Database::removeFromPlaylist(qint64 playlistId, qint64 trackId)
{
    exec(db(), "DELETE FROM playlist_tracks WHERE playlist_id = ? AND track_id = ?", {playlistId, trackId});
    if (playlistId != m_cachePlaylist)
        ++m_layoutVersion;
}

void Database::moveInPlaylist(qint64 playlistId, qint64 trackId, int newIndex)
{
    QList<qint64> ids;
    for (const Track &t : playlistTracks(playlistId))
        ids.append(t.id);
    const qsizetype old = ids.indexOf(trackId);
    if (old < 0)
        return;
    ids.removeAt(old);
    ids.insert(qBound(qsizetype(0), qsizetype(newIndex), ids.size()), trackId);
    QSqlDatabase d = db();
    d.transaction();
    for (int i = 0; i < ids.size(); ++i)
        exec(d, "UPDATE playlist_tracks SET position = ? WHERE playlist_id = ? AND track_id = ?", {i + 1, playlistId, ids[i]});
    d.commit();
}

void Database::reorderPlaylistTracks(qint64 playlistId, const QList<qint64> &orderedTrackIds)
{
    const QList<Track> existing = playlistTracks(playlistId);
    if (existing.isEmpty())
        return;
    QSet<qint64> present;
    for (const Track &t : existing)
        present.insert(t.id);

    QList<qint64> finalOrder;
    QSet<qint64> seen;
    for (qint64 id : orderedTrackIds) {
        if (present.contains(id) && !seen.contains(id)) {
            finalOrder.append(id);
            seen.insert(id);
        }
    }
    for (const Track &t : existing) {
        if (!seen.contains(t.id)) {
            finalOrder.append(t.id);
            seen.insert(t.id);
        }
    }

    QSqlDatabase d = db();
    d.transaction();
    for (int i = 0; i < finalOrder.size(); ++i)
        exec(d, "UPDATE playlist_tracks SET position = ? WHERE playlist_id = ? AND track_id = ?",
             {i + 1, playlistId, finalOrder[i]});
    d.commit();
}

// ---------- Styles / Genres ----------

QStringList Database::trackStyles(qint64 trackId) const
{
    QStringList out;
    QSqlQuery q = exec(db(),
                       "SELECT style FROM track_styles WHERE track_id = ? ORDER BY source DESC, style COLLATE NOCASE",
                       {trackId});
    while (q.next())
        out << q.value(0).toString();
    return out;
}

bool Database::hasUserStyles(qint64 trackId) const
{
    QSqlQuery q = exec(db(),
                       "SELECT EXISTS(SELECT 1 FROM track_styles WHERE track_id = ? AND source = 'user') "
                       "OR EXISTS(SELECT 1 FROM style_fetches WHERE track_id = ? AND status = 'user')",
                       {trackId, trackId});
    return q.next() && q.value(0).toBool();
}

void Database::setTrackStyles(qint64 trackId, const QStringList &styles, bool userEdited)
{
    if (trackId <= 0)
        return;
    if (!userEdited && hasUserStyles(trackId))
        return;

    QStringList clean;
    QSet<QString> seen;
    for (const QString &raw : styles) {
        const QString s = raw.trimmed();
        const QString key = s.toLower();
        if (!s.isEmpty() && !seen.contains(key)) {
            seen.insert(key);
            clean << s;
        }
    }

    QSqlDatabase d = db();
    d.transaction();
    exec(d, "DELETE FROM track_styles WHERE track_id = ?", {trackId});
    const QString src = userEdited ? QStringLiteral("user") : QStringLiteral("auto");
    for (const QString &s : std::as_const(clean))
        exec(d, "INSERT OR IGNORE INTO track_styles(track_id, style, source) VALUES (?, ?, ?)", {trackId, s, src});
    if (userEdited) {
        exec(d,
             "INSERT INTO style_fetches(track_id, status, raw_genres, fetched_at) VALUES (?, 'user', NULL, ?) "
             "ON CONFLICT(track_id) DO UPDATE SET status = 'user', fetched_at = excluded.fetched_at",
             {trackId, nowSecs()});
    }
    d.commit();
}

void Database::saveStyleFetch(qint64 trackId, const QString &status, const QString &rawGenres)
{
    if (trackId <= 0)
        return;
    if (hasUserStyles(trackId) && status != QLatin1String("user"))
        return;
    exec(db(),
         "INSERT OR REPLACE INTO style_fetches(track_id, status, raw_genres, fetched_at) VALUES (?, ?, ?, ?)",
         {trackId, status, nullable(rawGenres), nowSecs()});
}

std::optional<QPair<QString, qint64>> Database::styleFetchStatus(qint64 trackId) const
{
    QSqlQuery q = exec(db(), "SELECT status, fetched_at FROM style_fetches WHERE track_id = ?", {trackId});
    if (!q.next())
        return std::nullopt;
    return qMakePair(q.value(0).toString(), q.value(1).toLongLong());
}

QList<Track> Database::tracksNeedingStyles(qint64 priorityPlaylistId, int limit) const
{
    QStringList cols;
    for (const QString &c : QString(kTrackCols).split(", "))
        cols << "t." + c;
    const qint64 retryBefore = nowSecs() - 7 * 86400;
    if (priorityPlaylistId > 0) {
        return queryTracks(
            QStringLiteral("SELECT %1 FROM playlist_tracks pt JOIN tracks t ON t.id = pt.track_id "
                           "LEFT JOIN style_fetches sf ON sf.track_id = t.id "
                           "WHERE pt.playlist_id = ? AND (sf.track_id IS NULL OR (sf.status = 'missing' AND sf.fetched_at < ?)) "
                           "ORDER BY pt.position LIMIT ?")
                .arg(cols.join(", ")),
            {priorityPlaylistId, retryBefore, limit});
    }
    return queryTracks(
        QStringLiteral("SELECT %1 FROM tracks t LEFT JOIN style_fetches sf ON sf.track_id = t.id "
                       "WHERE sf.track_id IS NULL OR (sf.status = 'missing' AND sf.fetched_at < ?) "
                       "ORDER BY t.added_at DESC LIMIT ?")
            .arg(cols.join(", ")),
        {retryBefore, limit});
}

QStringList Database::playlistNamesForTrack(qint64 trackId) const
{
    QStringList out;
    QSqlQuery q = exec(db(),
                       "SELECT p.name FROM playlist_tracks pt JOIN playlists p ON p.id = pt.playlist_id "
                       "WHERE pt.track_id = ? AND p.kind != 'cache'",
                       {trackId});
    while (q.next())
        out << q.value(0).toString();
    return out;
}

QStringList Database::allKnownStyles() const
{
    QStringList out;
    QSqlQuery q = exec(db(), "SELECT DISTINCT style FROM track_styles ORDER BY style COLLATE NOCASE");
    while (q.next())
        out << q.value(0).toString();
    return out;
}

// ---------- Imports ----------

qint64 Database::createJob(const QString &source, const QString &name)
{
    QSqlQuery q = exec(db(), "INSERT INTO import_jobs(source, name, status, created_at) VALUES (?, ?, 'pending', ?)",
                       {source, name, nowSecs()});
    return q.lastInsertId().toLongLong();
}

void Database::updateJob(const ImportJob &j)
{
    exec(db(),
         "UPDATE import_jobs SET name = ?, playlist_id = ?, total = ?, done = ?, failed = ?, status = ?, message = ? "
         "WHERE id = ?",
         {j.name, j.playlistId > 0 ? QVariant(j.playlistId) : QVariant(QMetaType(QMetaType::LongLong)), j.total, j.done,
          j.failed, j.status, nullable(j.message), j.id});
}

QList<ImportJob> Database::jobs() const
{
    QSqlQuery q = exec(db(), "SELECT id, source, name, playlist_id, total, done, failed, status, message, created_at "
                             "FROM import_jobs ORDER BY id DESC LIMIT 30");
    QList<ImportJob> out;
    while (q.next()) {
        ImportJob j;
        j.id = q.value(0).toLongLong();
        j.source = q.value(1).toString();
        j.name = q.value(2).toString();
        j.playlistId = q.value(3).toLongLong();
        j.total = q.value(4).toInt();
        j.done = q.value(5).toInt();
        j.failed = q.value(6).toInt();
        j.status = q.value(7).toString();
        j.message = q.value(8).toString();
        j.createdAt = q.value(9).toLongLong();
        out.append(j);
    }
    return out;
}

void Database::clearFinishedJobs()
{
    exec(db(), "DELETE FROM import_jobs WHERE status NOT IN ('running', 'pending')");
}
