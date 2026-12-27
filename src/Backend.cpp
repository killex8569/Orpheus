#include "Backend.h"

#include <QClipboard>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QLocale>
#include <QRandomGenerator>
#include <QTemporaryFile>
#include <QUrl>
#include <algorithm>

#include "Matcher.h"
#ifdef Q_OS_ANDROID
#include "AndroidBridge.h"
#endif

// Recherche dans une playlist ou dans la file d'attente.
static bool matchesFilter(const Track &t, const QString &filter)
{
    return Matcher::containsWords(t.title + ' ' + t.artist + ' ' + t.album + ' ' + t.styles.join(' '), filter);
}

Backend::Backend(const Paths &paths, QObject *parent)
    : QObject(parent), m_paths(paths), m_search(&m_paths), m_local(&m_paths), m_playlistTracks(&m_paths), m_queue(&m_paths),
      m_statsTracks(&m_paths)
{
}

Backend::~Backend()
{
    // Quitter le Jam tant que le lecteur existe : sinon ~JamSession le fait après la
    // destruction de Player (objet frère détruit avant), d'où un plantage à la fermeture.
    if (m_jam)
        m_jam->leave();
}

bool Backend::init(QString *error)
{
    if (!m_db.open(m_paths.db, error))
        return false;
    m_yt = new YtDlp(m_paths.bin, this);
    m_yt->setCookiesBrowser(m_db.setting("yt_cookies_browser"));
    connect(m_yt, &YtDlp::cookiesUnavailable, this, [this](const QString &browser) {
        QString msg = QStringLiteral("Cookies de %1 illisibles : Orpheus continue sans eux.").arg(browser);
#ifdef Q_OS_WIN
        // Chrome/Edge/Brave verrouillent et chiffrent leurs cookies sous Windows.
        if (browser != QLatin1String("firefox"))
            msg += QStringLiteral(" Sous Windows, seul Firefox fonctionne (Paramètres → YouTube).");
#else
        msg += QStringLiteral(" Fermez le navigateur ou choisissez-en un autre dans les paramètres.");
#endif
        emit toast(msg, true);
    });
    m_dl = new Downloader(&m_db, m_yt, m_paths, this);
    connect(m_dl, &Downloader::placementDone, this, [this](int moved, int failed) {
        if (failed > 0)
            emit toast(QStringLiteral("%1 fichier(s) n'ont pas pu être déplacés (dossier inaccessible ou morceau en cours "
                                      "de lecture) : nouvel essai au prochain changement ou au prochain lancement").arg(failed),
                       true);
        else if (moved > 0)
            emit toast(QStringLiteral("%1 fichier(s) rangé(s)").arg(moved), false);
        refreshPlaylists();
    });
    m_spotify = new Spotify(&m_db, this);
    m_spotifyWeb = new SpotifyWeb(&m_db, this);
    m_player = new Player(&m_db, m_dl, m_yt, this);
    m_resolver = std::make_unique<TrackResolver>(&m_db, m_yt);
    m_importer = new Importer(&m_db, m_yt, m_spotify, m_spotifyWeb, m_dl, m_resolver.get(), this);
    m_lyrics = new LyricsService(&m_db, this);
    m_genres = new GenreService(&m_db, this);
    m_jam = new JamController(&m_db, m_player, &m_paths, this);
    connect(m_jam, &JamController::toast, this, &Backend::toast);
    connect(m_jam, &JamController::queueChanged, this, &Backend::updateMarks);
    m_updates = new UpdateChecker(this);
    connect(m_updates, &UpdateChecker::updateFound, this, [this](const QString &v) {
        emit toast(QStringLiteral("Mise à jour disponible : Orpheus %1 (onglet Mises à jour)").arg(v), false);
    });
    m_searchSource = m_db.setting("search_source", "youtube");

    connect(m_player, &Player::stateChanged, this, &Backend::playerChanged);
    connect(m_player, &Player::trackChanged, this, &Backend::trackChanged);
    connect(m_player, &Player::trackChanged, this, &Backend::playerChanged);
    connect(m_player, &Player::queueChanged, this, [this] {
        refreshQueue();
    });
    connect(m_player, &Player::trackChanged, this, [this] { m_lyrics->setCurrent(m_player->current(), m_player->duration()); });
    connect(m_lyrics, &LyricsService::changed, this, &Backend::lyricsChanged);
    connect(m_importer, &Importer::jobsChanged, this, &Backend::refreshJobs);
    connect(m_importer, &Importer::progress, this, &Backend::scheduleRefresh);
    connect(m_importer, &Importer::playlistsChanged, this, &Backend::refreshPlaylists);
    connect(m_importer, &Importer::toast, this, &Backend::toast);
    connect(m_importer, &Importer::finished, this, [this](qint64 playlistId) {
        refreshPlaylists();
        markImported();
        m_genres->enqueuePlaylist(playlistId, true);
        if (m_currentPlaylistId == playlistId)
            openPlaylist(playlistId);
    });
    connect(m_player, &Player::seeked, this, &Backend::seeked);
    connect(m_player, &Player::playCounted, this, [this] { loadStats(m_statsDays); });
    connect(m_player, &Player::errorOccurred, this, [this](const QString &m) { emit toast(m, true); });
    connect(m_dl, &Downloader::statusChanged, this, &Backend::downloadsChanged);
    connect(m_dl, &Downloader::progress, this, &Backend::downloadsChanged);
    connect(m_dl, &Downloader::finished, this, [this](qint64 id, bool ok, const QString &) {
        // Morceau gardé en local : ses paroles aussi, pour l'écoute hors ligne.
        if (ok) {
            m_lyrics->enqueue(id);
            m_genres->enqueueTrack(id, false);
        }
        if (const auto t = m_db.track(id)) {
            for (TrackModel *m : {&m_search, &m_local, &m_playlistTracks, m_jam->queue()})
                m->updateTrack(*t);
        }
        scheduleRefresh();
    });
    connect(m_genres, &GenreService::statusChanged, this, &Backend::stylesStatusChanged);
    connect(m_genres, &GenreService::trackStylesChanged, this, [this](qint64 id) {
        if (const auto t = m_db.track(id)) {
            for (TrackModel *m : {&m_search, &m_local, &m_playlistTracks, &m_queue, &m_statsTracks, m_jam->queue()})
                m->updateTrack(*t);
        }
        emit stylesCatalogChanged();
        if (m_currentPlaylistId > 0 && !m_styleRefreshTimer.isActive())
            m_styleRefreshTimer.start();
    });

    // Position du lecteur rafraîchie 4 fois par seconde pendant la lecture.
    m_positionTimer.setInterval(250);
    connect(&m_positionTimer, &QTimer::timeout, this, &Backend::positionChanged);
    m_positionTimer.start();
    m_refreshTimer.setSingleShot(true);
    m_refreshTimer.setInterval(700);
    connect(&m_refreshTimer, &QTimer::timeout, this, [this] {
        refreshPlaylists();
        refreshJobs();
    });
    m_styleRefreshTimer.setSingleShot(true);
    m_styleRefreshTimer.setInterval(800);
    connect(&m_styleRefreshTimer, &QTimer::timeout, this, [this] {
        if (m_currentPlaylistId <= 0)
            return;
        if (m_playlistSort == QLatin1String("style_asc") || !m_playlistStyleFilter.isEmpty())
            openPlaylist(m_currentPlaylistId);
        else
            updateCurrentPlaylistStyles();
    });

    m_targetPlaylistId = m_db.setting("target_playlist").toLongLong();
    refreshPlaylists();
    refreshJobs();
    m_player->restoreQueue();
    m_yt->selectNewest([this](QString v) {
        m_ytdlpVersion = v;
        emit accountsChanged();
        // Copie gérée : installée puis mise à jour silencieusement à chaque démarrage.
        // Les paquets du système ont souvent des semaines de retard, et YouTube
        // refuse alors les téléchargements (HTTP 403).
        m_yt->updateManaged([this](QString msg, bool ok) {
            if (!ok)
                qWarning() << "mise à jour de yt-dlp impossible :" << msg;
            m_yt->version([this](QString v2) {
                m_ytdlpVersion = v2;
                emit accountsChanged();
            });
        });
    });
    // Les téléchargements en attente reprennent quelques secondes après le démarrage.
    QTimer::singleShot(3000, m_dl, &Downloader::resumePending);
    // Paroles des morceaux déjà en local, récupérées tranquillement en arrière-plan.
    QTimer::singleShot(15000, m_lyrics, &LyricsService::enqueueMissing);
    // Genres/styles musicaux récupérés doucement en arrière-plan (iTunes / Deezer).
    QTimer::singleShot(20000, m_genres, &GenreService::enqueueMissing);
    // Une seule vérification des mises à jour au lancement (désactivable).
    if (m_db.settingBool("update_check", true))
        QTimer::singleShot(4000, m_updates, &UpdateChecker::check);
    loadStats(m_statsDays);
    return true;
}

// ---------- Propriétés ----------

QString Backend::cover() const
{
    const auto t = m_player->current();
    if (!t)
        return {};
    const QString local = m_paths.coverFile(t->ytId);
    if (QFileInfo::exists(local))
        return QUrl::fromLocalFile(local).toString();
    return t->thumbnail.startsWith("http") ? t->thumbnail : thumbUrl(t->ytId);
}

QString Backend::quality() const
{
    const auto t = m_player->current();
    return (t && m_player->source() == "local") ? t->quality() : QString();
}

double Backend::cacheProgress() const
{
    const auto t = m_player->current();
    return t ? m_dl->progressOf(t->id) : -1;
}

QString Backend::downloadsText() const
{
    const int n = downloadsCount();
    if (n == 0)
        return {};
    const QString active = m_dl->activeTitle();
    return QStringLiteral("%1 téléchargement(s)%2").arg(n).arg(active.isEmpty() ? QString() : "\n" + active);
}

QString Backend::ytdlpInfo() const
{
    if (m_yt->binary().isEmpty())
        return QStringLiteral("yt-dlp introuvable");
    return QStringLiteral("%1 (%2)%3")
        .arg(m_yt->binary(), m_ytdlpVersion, m_yt->isManaged() ? QStringLiteral(" — géré par Orpheus") : QString());
}

QString Backend::cacheInfo() const
{
    const auto [bytes, count] = m_db.cacheSize();
    return QStringLiteral("%1 (%2 morceaux)").arg(QLocale().formattedDataSize(bytes)).arg(count);
}

// ---------- Rafraîchissements ----------

void Backend::refreshPlaylists()
{
    // Playlists, dossiers ou ordre modifiés : les fichiers concernés sont rangés.
    if (m_db.layoutVersion() != m_placedLayout) {
        m_placedLayout = m_db.layoutVersion();
        m_dl->schedulePlacement();
    }
    m_playlists.clear();
    for (const Playlist &p : m_db.playlists())
        m_playlists.append(p.toMap());
    emit playlistsChanged();
    if (m_currentPlaylistId > 0) {
        if (const auto p = m_db.playlist(m_currentPlaylistId)) {
            m_currentPlaylist = p->toMap();
            emit currentPlaylistChanged();
        }
    }
    updateMarks();
    emit downloadsChanged();
}

QString Backend::targetPlaylistName() const
{
    const auto p = m_targetPlaylistId > 0 ? m_db.playlist(m_targetPlaylistId) : std::nullopt;
    return p && p->kind != "cache" ? p->name : QString();
}

void Backend::setTargetPlaylist(qint64 id)
{
    if (id == m_targetPlaylistId)
        return;
    m_targetPlaylistId = id;
    m_db.setSetting("target_playlist", QString::number(id));
}

void Backend::updateMarks()
{
    QSet<qint64> ids;
    QSet<QString> keys;
    // Pendant un Jam : morceaux de la file commune ; sinon, playlist en cours de remplissage.
    const bool jam = m_jam && m_jam->active();
    if (jam || !targetPlaylistName().isEmpty()) {
        for (const Track &t : jam ? m_jam->queue()->tracks() : m_db.playlistTracks(m_targetPlaylistId)) {
            ids.insert(t.id);
            if (const QString k = Matcher::matchKey(t.artist, t.title); !k.isEmpty())
                keys.insert(k);
        }
    }
    m_search.setMarks(ids, keys);
    m_local.setMarks(ids, keys);
}

QVariantMap Backend::playlistMarks(const QString &list, int row)
{
    QVariantMap out;
    TrackModel *m = model(list);
    const Track *t = m ? m->at(row) : nullptr;
    if (!t)
        return out;
    qint64 id = t->id;
    if (id <= 0 && !t->ytId.isEmpty())
        if (const auto known = m_db.trackByYt(t->ytId))
            id = known->id;
    const auto found = m_db.playlistsContaining(id, Matcher::matchKey(t->artist, t->title));
    for (auto it = found.cbegin(); it != found.cend(); ++it)
        out.insert(QString::number(it.key()), it.value() ? QStringLiteral("same") : QStringLiteral("similar"));
    return out;
}

void Backend::refreshJobs()
{
    m_jobs.clear();
    for (const ImportJob &j : m_db.jobs())
        m_jobs.append(j.toMap());
    emit jobsChanged();
}

void Backend::scheduleRefresh()
{
    if (!m_refreshTimer.isActive())
        m_refreshTimer.start();
}

TrackModel *Backend::model(const QString &list)
{
    if (list == "search")
        return &m_search;
    if (list == "local")
        return &m_local;
    if (list == "playlist")
        return &m_playlistTracks;
    if (list == "queue")
        return &m_queue;
    if (list == "stats")
        return &m_statsTracks;
    if (list == "jam")
        return m_jam->queue();
    return nullptr;
}

// ---------- Recherche et lecture ----------

void Backend::search(const QString &text, const QString &source)
{
    const QString q = text.trimmed();
    if (q.isEmpty())
        return;
    m_searchSource = source;
    m_searching = true;
    m_searchError.clear();
    const quint64 seq = ++m_searchSeq;
    m_local.setTracks(m_db.searchLocal(q, 6));
    emit searchChanged();

    auto finish = [this, seq](QList<Track> tracks, QString err) {
        if (seq != m_searchSeq)
            return;  // une recherche plus récente a été lancée
        // Signale ce qui est déjà connu localement.
        for (Track &t : tracks) {
            const auto known = t.ytId.isEmpty() ? m_db.findLocalMatch(t.spotifyId, t.artist, t.title) : m_db.trackByYt(t.ytId);
            if (known) {
                if (t.ytId.isEmpty())
                    t.ytId = known->ytId;
                t.id = known->id;
                t.state = known->state;
                t.filePath = known->filePath;
                t.codec = known->codec;
                t.bitrate = known->bitrate;
            }
        }
        m_search.setTracks(tracks);
        m_searching = false;
        m_searchError = err;
        emit searchChanged();
    };
    // Lien YouTube collé directement.
    const QString vid = q.contains("youtu") ? videoIdFrom(q) : QString();
    if (!vid.isEmpty()) {
        Track t;
        t.ytId = vid;
        finish({m_db.upsertTrack(t)}, {});
        return;
    }
    if (source == "spotify")
        m_spotify->search(q, finish);
    else
        m_yt->search(q, 20, finish);
}

void Backend::play(const QString &list, int row)
{
    TrackModel *m = model(list);
    const Track *t = m ? m->at(row) : nullptr;
    if (!t)
        return;
    if (list == "jam") {
        m_jam->jumpTo(row);
        return;
    }
    if (m_jam->active()) {
        // Déjà dans le Jam (en cours ou à venir) : on le lit au lieu de l'ajouter en double.
        if (const int at = m_jam->upcomingIndex(t->ytId); at >= 0 && !t->ytId.isEmpty()) {
            if (at != m_jam->currentIndex())
                m_jam->jumpTo(at);
            else if (!m_jam->playing())
                m_jam->togglePlay();
            return;
        }
        addToJam({*t});
        return;
    }
    if (list == "queue") {
        m_player->jump(m_queueRows.value(row, -1));
        return;
    }
    if (list == "playlist") {
        // Toute la playlist est lue (tri et filtre de style respectés) : on part du morceau choisi.
        const QList<Track> all = orderedPlaylistTracks(m_currentPlaylistId);
        int start = row;
        for (int i = 0; i < all.size(); ++i)
            if (all[i].id == t->id) {
                start = i;
                break;
            }
        m_playingPlaylistId = m_currentPlaylistId;
        m_player->playList(all, start, m_player->shuffle());
        return;
    }
    // Recherche : les résultats suivants déjà identifiés (YouTube) forment la file.
    QList<Track> context;
    // (sans les vidéos de plus de 15 min : compilations, lives complets…).
    for (int i = row + 1; i < m->count(); ++i)
        if (!m->at(i)->ytId.isEmpty() && m->at(i)->duration < 15 * 60)
            context.append(*m->at(i));
    if (t->ytId.isEmpty())
        emit toast(QStringLiteral("Recherche de la meilleure source sur YouTube…"), false);
    resolve(*t, [this, context](std::optional<Track> tr, QString err) {
        if (!tr) {
            emit toast(err, true);
            return;
        }
        QList<Track> list{*tr};
        for (const Track &c : context) {
            const Track r = m_db.upsertTrack(c);
            if (r.id != tr->id)
                list.append(r);
        }
        // Les résultats affichés connaissent désormais leur id local (surbrillance, menus).
        for (const Track &r : std::as_const(list)) {
            m_search.updateTrack(r);
            m_local.updateTrack(r);
        }
        m_playingPlaylistId = 0;
        // Les résultats suivants ne sont pas téléchargés d'avance : seul leur flux est préparé.
        m_player->playList(list, 0, m_player->shuffle(), true);
    });
}

void Backend::trackAction(const QString &list, int row, const QString &action, const QVariant &arg)
{
    TrackModel *m = model(list);
    const Track *tp = m ? m->at(row) : nullptr;
    if (!tp)
        return;
    const Track t = *tp;
    if (action == "removeFromJam") {
        m_jam->removeAt(row);
    } else if ((action == "next" || action == "enqueue") && m_jam->active()) {
        addToJam({t});
    } else if (action == "next" || action == "enqueue") {
        const bool playNext = action == "next";
        resolve(t, [this, playNext](std::optional<Track> r, QString err) {
            if (!r) {
                emit toast(err, true);
                return;
            }
            m_player->enqueue(*r, playNext);
            emit toast(playNext ? QStringLiteral("Sera lu ensuite") : QStringLiteral("Ajouté à la file"), false);
        });
    } else if (action == "addTo") {
        const qint64 pid = arg.toLongLong();
        resolve(t, [this, pid](std::optional<Track> r, QString err) {
            if (!r) {
                emit toast(err, true);
                return;
            }
            const auto p = m_db.playlist(pid);
            setTargetPlaylist(pid);
            if (m_db.playlistsContaining(r->id, {}).value(pid, false)) {
                emit toast(QStringLiteral("Déjà dans « %1 »").arg(p ? p->name : QString()), false);
                updateMarks();
                emit playlistsChanged();
                return;
            }
            m_db.addToPlaylist(pid, r->id);
            // Une playlist personnelle sert à garder les morceaux : on les télécharge.
            if (m_db.settingBool("auto_cache", true))
                m_dl->enqueue(r->id);
            emit toast(QStringLiteral("Ajouté à « %1 »").arg(p ? p->name : QString()), false);
            refreshPlaylists();
        });
    } else if (action == "download") {
        resolve(t, [this](std::optional<Track> r, QString err) {
            if (!r) {
                emit toast(err, true);
                return;
            }
            m_dl->enqueue(r->id);
            emit toast(QStringLiteral("Téléchargement ajouté à la file"), false);
        });
    } else if (action == "deleteFile" && t.id > 0) {
        m_dl->removeFile(t.id);
        if (auto fresh = m_db.track(t.id))
            m->updateTrack(*fresh);
        scheduleRefresh();
        emit toast(QStringLiteral("Fichier local supprimé"), false);
    } else if (action == "copyLink" && !t.ytId.isEmpty()) {
        copyText(watchUrl(t.ytId));
        emit toast(QStringLiteral("Lien copié"), false);
    } else if (action == "removeFromPlaylist" && m_currentPlaylistId > 0) {
        m_db.removeFromPlaylist(m_currentPlaylistId, t.id);
        // Retirer du cache supprime le fichier, sauf s'il sert dans une playlist personnelle.
        if (m_currentPlaylistId == m_db.cachePlaylistId() && !m_db.isPinned(t.id))
            m_dl->removeFile(t.id);
        openPlaylist(m_currentPlaylistId);
        scheduleRefresh();
    } else if (action == "removeFromQueue") {
        m_player->removeAt(m_queueRows.value(row, -1));
    } else if (action == "moveUp" || action == "moveDown") {
        const int to = action == "moveUp" ? row - 1 : row + 1;
        if (to < 0 || to >= m->count())
            return;
        if (list == "queue" && m_queueFilter.isEmpty()) {
            m_player->moveItem(row, to);
        } else if (list == "playlist" && m_playlistFilter.isEmpty() && m_playlistStyleFilter.isEmpty()
                   && m_playlistSort == QLatin1String("order")) {
            m_db.moveInPlaylist(m_currentPlaylistId, t.id, to);
            openPlaylist(m_currentPlaylistId);
        }
    }
}

// ---------- Commandes de lecture (locales, ou communes pendant un Jam) ----------

void Backend::togglePlay()
{
    m_jam->active() ? m_jam->togglePlay() : m_player->toggle();
}

void Backend::next()
{
    m_jam->active() ? m_jam->next() : m_player->next();
}

void Backend::prev()
{
    m_jam->active() ? m_jam->prev() : m_player->prev();
}

void Backend::seek(double pos)
{
    m_jam->active() ? m_jam->seek(pos) : m_player->seek(pos);
}

bool Backend::jamBlocks()
{
    if (m_jam->active())
        emit toast(QStringLiteral("Indisponible pendant un Jam"), false);
    return m_jam->active();
}

void Backend::toggleShuffle()
{
    if (!jamBlocks())
        m_player->setShuffle(!m_player->shuffle());
}

void Backend::cycleRepeat()
{
    if (!jamBlocks())
        m_player->setRepeat((m_player->repeat() + 1) % 3);
}

void Backend::clearQueue()
{
    if (!jamBlocks())
        m_player->clearQueue();
}

void Backend::filterQueue(const QString &text)
{
    const QString f = text.trimmed();
    if (f == m_queueFilter)
        return;
    m_queueFilter = f;
    refreshQueue();
}

void Backend::refreshQueue()
{
    const QList<Track> &all = m_player->queue();
    QList<Track> shown;
    m_queueRows.clear();
    for (int i = 0; i < all.size(); ++i)
        if (matchesFilter(all[i], m_queueFilter)) {
            shown.append(all[i]);
            m_queueRows.append(i);
        }
    m_queue.setTracks(shown);
    emit trackChanged();
}

void Backend::addToJam(const QList<Track> &tracks)
{
    // Morceaux déjà identifiés : envoyés tels quels ; sinon (résultat Spotify) on
    // cherche d'abord la source YouTube, que chacun téléchargera de son côté.
    QList<Track> ready;
    for (const Track &t : tracks) {
        if (!t.ytId.isEmpty()) {
            ready.append(t);
            continue;
        }
        emit toast(QStringLiteral("Recherche de la meilleure source sur YouTube…"), false);
        resolve(t, [this](std::optional<Track> r, QString err) {
            if (!r) {
                emit toast(err, true);
                return;
            }
            if (m_jam->add({*r}))
                emit toast(QStringLiteral("Ajouté au Jam : %1").arg(r->title), false);
            else
                emit toast(QStringLiteral("Déjà dans le Jam : %1").arg(r->title), false);
        });
    }
    if (ready.isEmpty())
        return;
    const int n = m_jam->add(ready);
    if (n == 1)
        emit toast(QStringLiteral("Ajouté au Jam : %1").arg(ready.first().title), false);
    else if (n > 1)
        emit toast(QStringLiteral("%1 morceaux ajoutés au Jam").arg(n), false);
    else if (ready.size() == 1)
        emit toast(QStringLiteral("Déjà dans le Jam : %1").arg(ready.first().title), false);
    else
        emit toast(QStringLiteral("Ces morceaux sont déjà dans le Jam"), false);
}

// ---------- Playlists ----------

qint64 Backend::createPlaylist(const QString &name, const QString &addFromList, int row)
{
    const QString n = name.trimmed();
    if (n.isEmpty())
        return 0;
    const qint64 id = m_db.createPlaylist(n, "user");
    setTargetPlaylist(id);
    if (!addFromList.isEmpty() && row >= 0)
        trackAction(addFromList, row, "addTo", id);
    refreshPlaylists();
    return id;
}

void Backend::sortPlaylistTracks(QList<Track> &tracks, const QString &sort) const
{
    if (sort == QLatin1String("order") || sort.isEmpty())
        return;

    auto norm = [](const QString &s) { return Matcher::normalize(s); };
    std::stable_sort(tracks.begin(), tracks.end(), [&](const Track &a, const Track &b) {
        if (sort == QLatin1String("added_desc"))
            return a.playlistAddedAt != b.playlistAddedAt ? a.playlistAddedAt > b.playlistAddedAt
                                                          : a.playlistPosition > b.playlistPosition;
        if (sort == QLatin1String("added_asc"))
            return a.playlistAddedAt != b.playlistAddedAt ? a.playlistAddedAt < b.playlistAddedAt
                                                          : a.playlistPosition < b.playlistPosition;
        if (sort == QLatin1String("title_asc"))
            return norm(a.title) < norm(b.title);
        if (sort == QLatin1String("title_desc"))
            return norm(a.title) > norm(b.title);
        if (sort == QLatin1String("artist_asc")) {
            const QString aa = norm(a.artist), ba = norm(b.artist);
            if (aa != ba)
                return aa < ba;
            const QString al = norm(a.album), bl = norm(b.album);
            return al != bl ? al < bl : norm(a.title) < norm(b.title);
        }
        if (sort == QLatin1String("album_asc")) {
            const QString al = norm(a.album), bl = norm(b.album);
            if (al.isEmpty() != bl.isEmpty())
                return bl.isEmpty();
            return al != bl ? al < bl : norm(a.title) < norm(b.title);
        }
        if (sort == QLatin1String("duration_asc"))
            return a.duration < b.duration;
        if (sort == QLatin1String("duration_desc"))
            return a.duration > b.duration;
        if (sort == QLatin1String("plays_desc"))
            return a.playCount != b.playCount ? a.playCount > b.playCount : norm(a.title) < norm(b.title);
        if (sort == QLatin1String("style_asc")) {
            const QString sa = a.styles.isEmpty() ? QString() : norm(a.styles.first());
            const QString sb = b.styles.isEmpty() ? QString() : norm(b.styles.first());
            if (sa.isEmpty() != sb.isEmpty())
                return sb.isEmpty();
            return sa != sb ? sa < sb : norm(a.title) < norm(b.title);
        }
        return false;
    });
}

QList<Track> Backend::orderedPlaylistTracks(qint64 id) const
{
    QList<Track> tracks = m_db.playlistTracks(id);
    if (id == m_currentPlaylistId && !m_playlistStyleFilter.isEmpty()) {
        tracks.removeIf([this](const Track &t) {
            return !std::any_of(t.styles.cbegin(), t.styles.cend(), [this](const QString &s) {
                return s.compare(m_playlistStyleFilter, Qt::CaseInsensitive) == 0;
            });
        });
    }
    const QString sort = m_db.setting(QStringLiteral("playlist_sort_%1").arg(id), QStringLiteral("order"));
    sortPlaylistTracks(tracks, sort);
    return tracks;
}

void Backend::updateCurrentPlaylistStyles()
{
    if (m_currentPlaylistId <= 0)
        return;
    const QList<Track> all = m_db.playlistTracks(m_currentPlaylistId);
    QHash<QString, int> counts;
    QHash<QString, QString> display;
    for (const Track &t : all) {
        QSet<QString> seenInTrack;
        for (const QString &s : t.styles) {
            const QString k = s.toLower();
            if (seenInTrack.contains(k))
                continue;
            seenInTrack.insert(k);
            counts[k] += 1;
            if (!display.contains(k))
                display.insert(k, s);
        }
    }
    struct Entry {
        QString name;
        int count;
    };
    QList<Entry> list;
    for (auto it = counts.cbegin(); it != counts.cend(); ++it)
        list.append({display.value(it.key()), it.value()});
    std::sort(list.begin(), list.end(), [](const Entry &a, const Entry &b) {
        return a.count != b.count ? a.count > b.count : a.name.compare(b.name, Qt::CaseInsensitive) < 0;
    });
    m_playlistStyles.clear();
    for (const Entry &e : list)
        m_playlistStyles.append(QVariantMap{{"name", e.name}, {"count", e.count}});
    emit currentPlaylistChanged();
}

void Backend::openPlaylist(qint64 id)
{
    const auto p = m_db.playlist(id);
    if (!p)
        return;
    if (id != m_currentPlaylistId) {
        m_playlistFilter.clear();
        m_playlistStyleFilter.clear();
        m_playlistSort = m_db.setting(QStringLiteral("playlist_sort_%1").arg(id), QStringLiteral("order"));
    }
    m_currentPlaylistId = id;
    m_currentPlaylist = p->toMap();
    if (p->kind == "user" && id != m_targetPlaylistId) {
        // Playlist personnelle ouverte : c'est elle qu'on complète.
        setTargetPlaylist(id);
        updateMarks();
        emit playlistsChanged();
    }
    QList<Track> allTracks = m_db.playlistTracks(id);
    // Détection locale instantanée pour les morceaux encore sans style.
    for (Track &t : allTracks) {
        if (t.styles.isEmpty() && !m_db.hasUserStyles(t.id)) {
            const QStringList inferred = GenreService::inferFromMetadata(t.title, t.artist, t.album, {p->name});
            if (!inferred.isEmpty()) {
                m_db.setTrackStyles(t.id, inferred, false);
                t.styles = inferred;
            }
        }
    }
    // Comptage des styles sur toute la playlist (avant filtres).
    QHash<QString, int> counts;
    QHash<QString, QString> display;
    for (const Track &t : std::as_const(allTracks)) {
        QSet<QString> seenInTrack;
        for (const QString &s : t.styles) {
            const QString k = s.toLower();
            if (seenInTrack.contains(k))
                continue;
            seenInTrack.insert(k);
            counts[k] += 1;
            if (!display.contains(k))
                display.insert(k, s);
        }
    }
    struct StyleEntry {
        QString name;
        int count;
    };
    QList<StyleEntry> styleList;
    for (auto it = counts.cbegin(); it != counts.cend(); ++it)
        styleList.append({display.value(it.key()), it.value()});
    std::sort(styleList.begin(), styleList.end(), [](const StyleEntry &a, const StyleEntry &b) {
        return a.count != b.count ? a.count > b.count : a.name.compare(b.name, Qt::CaseInsensitive) < 0;
    });
    m_playlistStyles.clear();
    for (const StyleEntry &e : styleList)
        m_playlistStyles.append(QVariantMap{{"name", e.name}, {"count", e.count}});

    QList<Track> tracks = std::move(allTracks);
    if (!m_playlistStyleFilter.isEmpty()) {
        tracks.removeIf([this](const Track &t) {
            return !std::any_of(t.styles.cbegin(), t.styles.cend(), [this](const QString &s) {
                return s.compare(m_playlistStyleFilter, Qt::CaseInsensitive) == 0;
            });
        });
    }
    sortPlaylistTracks(tracks, m_playlistSort);
    if (!m_playlistFilter.isEmpty()) {
        tracks.removeIf([this](const Track &t) { return !matchesFilter(t, m_playlistFilter); });
    }
    m_playlistTracks.setTracks(tracks);
    emit currentPlaylistChanged();
}

void Backend::filterPlaylist(const QString &text)
{
    const QString f = text.trimmed();
    if (f == m_playlistFilter)
        return;
    m_playlistFilter = f;
    if (m_currentPlaylistId > 0)
        openPlaylist(m_currentPlaylistId);
}

void Backend::setPlaylistSort(const QString &sort)
{
    const QString clean = sort.trimmed().isEmpty() ? QStringLiteral("order") : sort.trimmed();
    if (clean == m_playlistSort)
        return;
    m_playlistSort = clean;
    if (m_currentPlaylistId > 0) {
        const QString key = QStringLiteral("playlist_sort_%1").arg(m_currentPlaylistId);
        if (clean == QLatin1String("order"))
            m_db.removeSetting(key);
        else
            m_db.setSetting(key, clean);
        openPlaylist(m_currentPlaylistId);
    }
}

void Backend::setPlaylistStyleFilter(const QString &style)
{
    const QString clean = style.trimmed();
    const QString next = clean.compare(m_playlistStyleFilter, Qt::CaseInsensitive) == 0 ? QString() : clean;
    if (next == m_playlistStyleFilter)
        return;
    m_playlistStyleFilter = next;
    if (m_currentPlaylistId > 0)
        openPlaylist(m_currentPlaylistId);
}

QStringList Backend::allStyles() const
{
    QStringList out = GenreService::predefinedStyles();
    QSet<QString> seen;
    for (const QString &s : std::as_const(out))
        seen.insert(s.toLower());
    for (const QString &s : m_db.allKnownStyles()) {
        const QString k = s.toLower();
        if (!seen.contains(k)) {
            seen.insert(k);
            out << s;
        }
    }
    return out;
}

void Backend::setTrackStyles(qint64 trackId, const QStringList &styles)
{
    if (trackId <= 0)
        return;
    m_db.setTrackStyles(trackId, styles, true);
    if (const auto t = m_db.track(trackId)) {
        for (TrackModel *m : {&m_search, &m_local, &m_playlistTracks, &m_queue, &m_statsTracks, m_jam->queue()})
            m->updateTrack(*t);
    }
    emit stylesCatalogChanged();
    if (m_currentPlaylistId > 0) {
        if (m_playlistSort == QLatin1String("style_asc") || !m_playlistStyleFilter.isEmpty())
            openPlaylist(m_currentPlaylistId);
        else
            updateCurrentPlaylistStyles();
    }
}

QStringList Backend::stylesForTrack(const QString &list, int row)
{
    TrackModel *m = model(list);
    const Track *t = m ? m->at(row) : nullptr;
    if (!t)
        return {};
    return t->id > 0 ? m_db.trackStyles(t->id) : t->styles;
}

void Backend::detectTrackStyles(qint64 trackId)
{
    if (trackId <= 0)
        return;
    m_genres->enqueueTrack(trackId, true);
    emit toast(QStringLiteral("Détection du style en cours…"), false);
}

void Backend::analyzePlaylistStyles(qint64 playlistId)
{
    if (playlistId <= 0)
        return;
    m_genres->enqueuePlaylist(playlistId, true);
    if (m_genres->running())
        emit toast(QStringLiteral("Analyse des styles lancée (%1 morceau(x))").arg(m_genres->remaining()), false);
    else
        emit toast(QStringLiteral("Tous les styles de cette playlist sont déjà analysés"), false);
    openPlaylist(playlistId);
}

void Backend::playPlaylist(qint64 id, bool shuffleOn)
{
    auto tracks = orderedPlaylistTracks(id);
    if (tracks.isEmpty()) {
        emit toast(QStringLiteral("Playlist vide"), true);
        return;
    }
    if (m_jam->active()) {
        // Pendant un Jam : la playlist rejoint la file commune (mélangée si demandé).
        if (shuffleOn)
            std::shuffle(tracks.begin(), tracks.end(), *QRandomGenerator::global());
        addToJam(tracks);
        return;
    }
    const int start = shuffleOn ? int(QRandomGenerator::global()->bounded(int(tracks.size()))) : 0;
    m_playingPlaylistId = id;
    m_player->playList(tracks, start, shuffleOn);
}

void Backend::shufflePlaylist(qint64 id)
{
    if (m_jam->active()) {
        playPlaylist(id, true);
        return;
    }
    const bool on = !m_player->shuffle();
    // Playlist en cours de lecture (ou rien à lire) : on bascule simplement le mode,
    // la file est mélangée en entier ou remise dans l'ordre de la playlist.
    if ((m_playingPlaylistId == id && m_player->current()) || !on) {
        m_player->setShuffle(on);
        return;
    }
    playPlaylist(id, true);
}

void Backend::renamePlaylist(qint64 id, const QString &name)
{
    if (name.trimmed().isEmpty())
        return;
    m_db.renamePlaylist(id, name.trimmed());
    refreshPlaylists();
}

void Backend::movePlaylist(qint64 id, int index)
{
    // Toutes les playlists se déplacent, « Cache local » compris (comme les salons Discord).
    QList<qint64> ids;
    for (const Playlist &p : m_db.playlists())
        ids << p.id;
    const int from = int(ids.indexOf(id));
    const int to = qBound(0, index, int(ids.size()) - 1);
    if (from < 0 || from == to)
        return;
    ids.move(from, to);
    m_db.setPlaylistOrder(ids);
    refreshPlaylists();
}

QString Backend::checkedFolder(const QString &folder, QString *error) const
{
    QString path = folder.trimmed();
    if (path.startsWith(QLatin1String("file:")))
        path = QUrl(path).toLocalFile();
#ifdef Q_OS_ANDROID
    const QString useMusic = QStringLiteral("Orpheus ne peut pas écrire dans ce dossier : choisissez « Music » (mémoire du "
                                            "téléphone), ou créez un dossier à l'intérieur");
    if (path.startsWith(QLatin1String("content:"))) {
        path = androidFolderPath(path, AndroidBridge::sharedStorage());
        if (path.isEmpty()) {
            *error = useMusic;
            return {};
        }
    }
#endif
    path = path.isEmpty() ? QString() : QDir::cleanPath(QDir::fromNativeSeparators(path));
    if (path.isEmpty())
        return {};
    const QFileInfo info(path);
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    const Qt::CaseSensitivity cs = Qt::CaseInsensitive;
#else
    const Qt::CaseSensitivity cs = Qt::CaseSensitive;
#endif
    const QString data = QDir::cleanPath(m_paths.data);
    if (!info.isAbsolute() || info.isRoot()) {
        *error = QStringLiteral("Choisissez un dossier précis (pas la racine d'un disque)");
        return {};
    }
    if (path.compare(data, cs) == 0 || path.startsWith(data + "/", cs)) {
        *error = QStringLiteral("Ce dossier appartient déjà à Orpheus : choisissez-en un autre");
        return {};
    }
    // Dossier créé au besoin, puis essai d'écriture (droits, disque en lecture seule…).
    // « .opus » : dans Music, Android n'accepte que des fichiers audio.
    QTemporaryFile probe(path + "/.orpheus-XXXXXX.opus");
    if (!QDir().mkpath(path) || !probe.open()) {
#ifdef Q_OS_ANDROID
        *error = AndroidBridge::requestStoragePermission()
                     ? QStringLiteral("Autorisez l'accès aux fichiers, puis choisissez de nouveau le dossier")
                     : useMusic;
#else
        *error = QStringLiteral("Impossible d'écrire dans « %1 »").arg(QDir::toNativeSeparators(path));
#endif
        return {};
    }
    return path;
}

void Backend::setPlaylistFolder(qint64 id, const QString &folder)
{
    const auto p = m_db.playlist(id);
    if (!p || p->kind == QLatin1String("cache"))
        return;
    QString error;
    const QString path = checkedFolder(folder, &error);
    if (!error.isEmpty()) {
        emit toast(error, true);
        return;
    }
    if (path == p->folder)
        return;
    m_db.setPlaylistFolder(id, path);
    emit toast(path.isEmpty() ? QStringLiteral("« %1 » : morceaux remis dans la bibliothèque d'Orpheus").arg(p->name)
                              : QStringLiteral("« %1 » : morceaux rangés dans %2").arg(p->name, localPath(path)),
               false);
    refreshPlaylists();
}

QString Backend::folderUrl(const QString &path) const
{
    return QUrl::fromLocalFile(path.isEmpty() ? m_paths.library : path).toString();
}

QString Backend::localPath(const QString &urlOrPath) const
{
    QString p = urlOrPath.startsWith(QLatin1String("file:")) ? QUrl(urlOrPath).toLocalFile() : urlOrPath;
#ifdef Q_OS_ANDROID
    // « Music/Chill » plutôt que « /storage/emulated/0/Music/Chill ».
    const QString storage = AndroidBridge::sharedStorage();
    if (p.startsWith(QLatin1String("content:")))
        p = androidFolderPath(p, storage);
    if (p.startsWith(storage + "/"))
        p.remove(0, storage.size() + 1);
#endif
    return QDir::toNativeSeparators(p);
}

void Backend::deletePlaylist(qint64 id)
{
    if (!m_db.deletePlaylist(id))
        return;
    // Les fichiers deviennent éligibles au nettoyage normal du cache.
    m_dl->enforceCacheLimit();
    if (m_currentPlaylistId == id)
        m_currentPlaylistId = 0;
    refreshPlaylists();
    emit toast(QStringLiteral("Playlist supprimée"), false);
}

void Backend::downloadPlaylist(qint64 id)
{
    int n = 0;
    for (const Track &t : m_db.playlistTracks(id))
        if (!t.isLocal()) {
            m_dl->enqueue(t.id);
            ++n;
        }
    emit toast(n ? QStringLiteral("%1 morceau(x) en file de téléchargement").arg(n)
                 : QStringLiteral("Tout est déjà en local"),
               false);
    openPlaylist(id);
}

// ---------- Comptes ----------

void Backend::loadRemote(const QString &kind)
{
    m_remoteLoading = true;
    m_remoteError.clear();
    emit remoteChanged();
    auto done = [this, kind](QList<RemotePlaylist> list, QString err) {
        QVariantList v;
        for (const RemotePlaylist &p : list)
            v.append(p.toMap());
        (kind == "youtube" ? m_remoteYoutube : m_remoteSpotify) = v;
        m_remoteError = err;
        m_remoteLoading = false;
        markImported();
    };
    if (kind == "youtube")
        m_yt->accountPlaylists(done);
    else if (m_spotifyWeb->isConnected())
        m_spotifyWeb->playlists(done);  // compte gratuit accepté
    else
        m_spotify->playlists(done);
}

void Backend::markImported()
{
    // Même clé de source que l'import (Importer::run) : « playlist:<id> » ou l'id YouTube.
    auto mark = [this](QVariantList &list, bool spotify) {
        for (QVariant &item : list) {
            QVariantMap m = item.toMap();
            const QString url = m.value("url").toString();
            QString ref;
            if (spotify) {
                const auto sp = parseSpotifyUrl(url);
                ref = url == "spotify:liked" ? QStringLiteral("playlist:liked") : sp.first + ":" + sp.second;
            } else {
                ref = m.value("id").toString();
            }
            const auto id = m_db.playlistBySource(spotify ? "spotify" : "youtube", ref);
            m["imported"] = id.has_value();
            m["playlistId"] = id.value_or(0);
            item = m;
        }
    };
    mark(m_remoteSpotify, true);
    mark(m_remoteYoutube, false);
    emit remoteChanged();
}

void Backend::importSelection(const QVariantList &items, bool download, const QString &folder)
{
    QString error;
    const QString parent = checkedFolder(folder, &error);
    if (!error.isEmpty()) {
        emit toast(error, true);
        return;
    }
    QList<QPair<QString, QString>> list;
    for (const QVariant &v : items) {
        const QVariantMap m = v.toMap();
        list.append({m.value("url").toString(), m.value("title").toString()});
    }
    if (list.isEmpty())
        return;
    m_db.setSetting("import_download", download ? "true" : "false");
    if (parent.isEmpty())
        m_db.removeSetting("import_folder");
    else
        m_db.setSetting("import_folder", parent);
    m_importer->importMany(list, {download, parent});
}

void Backend::clearJobs()
{
    m_db.clearFinishedJobs();
    refreshJobs();
}

void Backend::spotifyLogin()
{
    emit toast(QStringLiteral("Connexion dans votre navigateur…"), false);
    m_spotify->login([this](QString err) {
        emit toast(err.isEmpty() ? QStringLiteral("Compte Spotify connecté") : err, !err.isEmpty());
        emit accountsChanged();
    });
}

void Backend::spotifyLogout()
{
    m_spotify->logout();
    emit accountsChanged();
}

void Backend::spotifyConnectBrowser(const QString &browser)
{
    if (m_spotifyConnecting)
        return;
    m_db.setSetting("spotify_cookies_browser", browser);
    m_spotifyConnecting = true;
    m_spotifyError.clear();
    emit accountsChanged();
    emit toast(QStringLiteral("Lecture de la session Spotify dans %1…").arg(browser), false);
    m_yt->browserCookie(browser, "spotify.com", "sp_dc", [this, browser](QString value, QString err) {
        if (!err.isEmpty()) {
#ifdef Q_OS_WIN
            // Chrome/Edge/Brave chiffrent leurs cookies sous Windows (yt-dlp ne peut pas les lire).
            if (browser != QLatin1String("firefox"))
                err += QStringLiteral(". Sous Windows, utilisez Firefox, ou collez la valeur du cookie sp_dc");
#endif
            finishSpotifyConnect(err);
            return;
        }
        m_spotifyWeb->connectCookie(value, browser, [this](QString e) { finishSpotifyConnect(e); });
    });
}

void Backend::spotifyConnectCookie(const QString &value, const QString &source)
{
    if (m_spotifyConnecting)
        return;
    m_spotifyConnecting = true;
    m_spotifyError.clear();
    emit accountsChanged();
    m_spotifyWeb->connectCookie(value, source, [this](QString e) { finishSpotifyConnect(e); });
}

void Backend::spotifyConnectInApp()
{
#ifdef Q_OS_ANDROID
    AndroidBridge::showSpotifyLogin();
#endif
}

void Backend::finishSpotifyConnect(const QString &error)
{
    m_spotifyConnecting = false;
    m_spotifyError = error;
    emit toast(error.isEmpty() ? QStringLiteral("Compte Spotify connecté") : error, !error.isEmpty());
    if (error.isEmpty()) {
        // Les playlists affichées venaient peut-être de l'autre méthode de connexion.
        m_remoteSpotify.clear();
        emit remoteChanged();
    }
    emit accountsChanged();
}

void Backend::spotifySessionLogout()
{
    m_spotifyWeb->logout();
    m_remoteSpotify.clear();
    emit remoteChanged();
    emit accountsChanged();
}

void Backend::updateYtDlp()
{
    emit toast(QStringLiteral("Mise à jour de yt-dlp…"), false);
    m_yt->updateManaged([this](QString msg, bool ok) {
        emit toast(msg, !ok);
        m_yt->version([this](QString v) {
            m_ytdlpVersion = v;
            emit accountsChanged();
        });
    });
}

// ---------- Réglages ----------

void Backend::setSetting(const QString &key, const QString &value)
{
    if (value.isEmpty())
        m_db.removeSetting(key);
    else
        m_db.setSetting(key, value);
    if (key == "yt_cookies_browser")
        m_yt->setCookiesBrowser(value);
    if (key == "search_source") {
        m_searchSource = value;
        emit searchChanged();
    }
    if (key == "cache_max_mb")
        m_dl->enforceCacheLimit();
    emit accountsChanged();
}

void Backend::copyText(const QString &text)
{
    QGuiApplication::clipboard()->setText(text);
}

void Backend::moveTaskToBack()
{
#ifdef Q_OS_ANDROID
    AndroidBridge::moveTaskToBack();
#endif
}

// ---------- Paroles ----------

int Backend::lyricsIndex() const
{
    // Légère avance : la position n'est relue que 4 fois par seconde.
    return m_lyrics->indexAt(m_player->position() + 0.25);
}

// ---------- Statistiques ----------

namespace {

QString listenTime(double seconds)
{
    const qint64 mins = qint64(seconds / 60);
    if (mins < 60)
        return QStringLiteral("%1 min").arg(mins);
    const qint64 h = mins / 60, m = mins % 60;
    return m ? QStringLiteral("%1 h %2 min").arg(h).arg(m) : QStringLiteral("%1 h").arg(h);
}

QString playsText(int n)
{
    return n > 1 ? QStringLiteral("%1 écoutes").arg(n) : QStringLiteral("%1 écoute").arg(n);
}

}  // namespace

void Backend::loadStats(int days)
{
    m_statsDays = days;
    const qint64 since = days > 0 ? nowSecs() - qint64(days) * 86400 : 0;
    const ListenStats st = m_db.listenStats(since);
    int artistCount = 0;
    const QList<TopArtist> artists = m_db.topArtists(since, 15, &artistCount);
    QList<Track> tracks;
    QStringList extra;
    for (const TopTrack &tt : m_db.topTracks(since, 50)) {
        tracks.append(tt.track);
        extra.append(playsText(tt.plays) + QStringLiteral(" · ") + listenTime(tt.seconds));
    }
    m_statsTracks.setTracks(tracks, extra);
    m_stats = {{"days", days},
               {"time", listenTime(st.seconds)},
               {"plays", st.plays},
               {"tracks", st.tracks},
               {"artists", artistCount}};
    m_statsArtists.clear();
    const int maxPlays = artists.isEmpty() ? 1 : artists.first().plays;
    for (const TopArtist &a : artists)
        m_statsArtists.append(QVariantMap{{"name", a.name},
                                          {"plays", a.plays},
                                          {"playsText", playsText(a.plays)},
                                          {"time", listenTime(a.seconds)},
                                          {"tracks", a.tracks},
                                          {"share", double(a.plays) / maxPlays}});
    emit statsChanged();
}
