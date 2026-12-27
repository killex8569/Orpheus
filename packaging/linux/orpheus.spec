# Paquet RPM d'Orpheus (Fedora). Construit par .github/workflows/installers.yml :
#   rpmbuild -ba -D "orpheus_version 1.4.0" packaging/linux/orpheus.spec
# avec l'archive des sources orpheus-<version>.tar.gz dans le dossier SOURCES.
%{!?orpheus_version: %global orpheus_version 1.4.0}
%bcond_without tests

Name:           orpheus
Version:        %{orpheus_version}
Release:        1%{?dist}
Summary:        Lecteur de musique : YouTube, Spotify et cache local
# Aucune licence n'est encore indiquée dans le dépôt.
License:        LicenseRef-Unspecified
URL:            https://github.com/killex8569/Orpheus
Source0:        orpheus-%{version}.tar.gz

BuildRequires:  cmake >= 3.21
BuildRequires:  ninja-build
BuildRequires:  gcc-c++
BuildRequires:  cmake(Qt6Core) >= 6.5
BuildRequires:  cmake(Qt6Quick)
BuildRequires:  cmake(Qt6QuickControls2)
BuildRequires:  cmake(Qt6Sql)
BuildRequires:  cmake(Qt6Network)
BuildRequires:  cmake(Qt6DBus)
BuildRequires:  cmake(Qt6Test)
BuildRequires:  pkgconfig(mpv)
BuildRequires:  desktop-file-utils

# Chargés à l'exécution, donc invisibles pour la détection automatique des dépendances :
# icônes SVG, base SQLite, modules QML (contrôles, mises en page, dialogues).
Requires:       qt6-qtsvg
Requires:       qt6-qtdeclarative
# Enregistrement des morceaux par yt-dlp (ffmpeg-free de Fedora ou ffmpeg de RPM Fusion).
Requires:       /usr/bin/ffmpeg
# Copie de yt-dlp gérée par Orpheus (archive Python), téléchargée avec curl.
Requires:       python3
Requires:       curl
# Moteur JavaScript demandé par YouTube (deno n'est pas dans Fedora).
Recommends:     nodejs
Recommends:     yt-dlp

%description
Orpheus est un lecteur de musique de bureau en C++/Qt 6, avec lecture par libmpv.
Il cherche sur YouTube ou Spotify, garde chaque morceau écouté dans un cache local
(lu ensuite depuis le disque), importe des playlists YouTube et Spotify, affiche les
paroles synchronisées, tient des statistiques d'écoute et permet l'écoute partagée
(Jam) sur le réseau local.

%prep
%autosetup -n orpheus-%{version}

%build
%cmake -G Ninja -DORPHEUS_PACKAGE=rpm
%cmake_build

%install
%cmake_install

%check
desktop-file-validate %{buildroot}%{_datadir}/applications/orpheus.desktop
%if %{with tests}
%{_vpath_builddir}/orpheus_tests -silent
%endif

%files
%doc README.md
%{_bindir}/orpheus
%{_datadir}/applications/orpheus.desktop
%{_datadir}/icons/hicolor/scalable/apps/orpheus.svg

%changelog
* Sun Dec 27 2026 killex8569 - 1.4.0-1
- Recherche dans la file d'attente (Ctrl+F), file et position reprises au redémarrage
- Titres : un même morceau écrit différemment par Spotify et YouTube n'est plus téléchargé
  deux fois ; les versions remix, live, slowed… ne remplacent plus l'original
- Les listes gardent leur position pendant les téléchargements
- Android : lecteur plein écran, pause pendant un appel, quand une autre application joue du
  son ou quand le casque est débranché, en-tête des playlists défilant, menu « Ajouter à une
  playlist » qui se referme

* Tue Dec 22 2026 killex8569 - 1.3.7-1
- Android : notification de lecture complète (pochette en fond, barre de progression,
  boutons aléatoire et répéter), aussi sur l'écran verrouillé
- Android : le lecteur reste dans les réglages rapides après une longue pause

* Wed Dec 16 2026 killex8569 - 1.3.6-1
- Android : connexion au compte Spotify dans Orpheus (page de connexion de Spotify),
  sans copier le cookie à la main
- Android : boutons aléatoire et répéter dans la barre de lecture
- Android : un dossier par playlist dans Music, aussi à l'import

* Wed Dec 16 2026 killex8569 - 1.3.5-1
- Android : la lecture continue écran éteint ou en arrière-plan (morceau suivant,
  boutons de la notification et du casque, téléchargements)
- Android : un appui sur un morceau ou une playlist n'ouvre plus son menu, le clavier
  se range après une recherche
- Android : nouveaux morceaux lancés bien plus vite (sans défi JavaScript de YouTube),
  recherche possible dès le premier lancement
- Lecture du fichier dès qu'il est téléchargé, même si le streaming se préparait
- Recherche relancée si yt-dlp se met à jour pendant qu'elle tourne

* Fri Nov 27 2026 tristanroux - 1.3.4-1
- Android : contexte Activity/ApplicationContext relu à chaque appel JNI
  pour survivre au relancement de QtActivity, et stabilisation du test CI
  émulateur Android 15

* Thu Nov 26 2026 tristanroux - 1.3.3-1
- Android : suppression des boucles de mise en page QML dans la barre de
  styles et le dialogue des tags

* Thu Nov 26 2026 tristanroux - 1.3.2-1
- Android : barre de filtres par style sur une ligne défilable et dialogue
  d'édition des styles adapté aux écrans de téléphone

* Thu Nov 26 2026 tristanroux - 1.3.1-1
- macOS : correction de la détection de libmpv (libarchive keg-only dans
  Homebrew) pour la compilation CI et locale

* Thu Nov 26 2026 tristanroux - 1.3.0-1
- Barre de volume corrigée en fenêtre étroite / ancrée à droite sous
  Windows ; tri persistant des playlists et conservation de l'ordre
  distant lors des synchronisations ; détection automatique, tags
  manuels et filtrage par styles / genres musicaux

* Sun Nov 15 2026 killex8569 - 1.2.1-1
- Android : APK signé avec une clé permanente (les versions suivantes
  s'installent par-dessus) ; interface sous les barres système corrigée
  sous Android 15

* Mon Nov 09 2026 killex8569 - 1.2.0-1
- Version Android (APK) ; correction d'un plantage à la fermeture pendant un
  Jam et de plusieurs bugs (mise à jour de yt-dlp sans curl, lecture d'une
  file remplie sans morceau en cours, fuites mémoire)

* Tue Nov 03 2026 killex8569 - 1.1.2-1
- Compte Spotify gratuit (session du navigateur), choix des playlists à
  importer, téléchargement et dossier au moment de l'import

* Mon Nov 02 2026 killex8569 - 1.1.1-1
- Premier paquet RPM : rejoindre un Jam par son nom, dossier par playlist,
  ordre des playlists, correction des doublons dans le Jam
