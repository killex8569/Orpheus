#pragma once

#include <QString>

// Emplacements des données (convention XDG, surchargeable par $ORPHEUS_HOME).
struct Paths {
    QString data;
    QString library;
    QString covers;
    QString bin;  // copie de yt-dlp gérée par Orpheus
    QString db;

    static Paths resolve();
    QString coverFile(const QString &ytId) const;
};

// Chemin du dossier choisi dans le sélecteur d'Android (« content://…/tree/primary:Music/Chill ») ;
// vide si ce n'est pas un dossier du téléphone ou de sa carte SD (Drive…).
QString androidFolderPath(const QString &uri, const QString &internalStorage);

// Cherche un exécutable dans le PATH puis dans quelques emplacements courants.
QString findExecutable(const QString &name);
