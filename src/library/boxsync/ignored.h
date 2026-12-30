#pragma once

#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QString>

// andy-custom CP250 (Andy): new songs on the box that he never wants on this computer.
// Ctrl+B leaves them out without asking. The box keeps them.
namespace boxsync {

struct IgnoredFile {
    QString relpath; // on the box, relative to the music folder
    QString name;    // "Artist - Title"
    qint64 size = 0;
    qint64 rev = 0; // of the box when he ignored it, to ask the box for it again
};

/// Kept in boxsync_state.json: "ignored" and "offer_again".
class IgnoreList {
  public:
    void read(const QJsonObject& state);
    void write(QJsonObject* pState) const;

    void add(const IgnoredFile& file);
    /// Taken off the list: the next sync offers the file again.
    void offerAgain(const QString& relpath);
    /// It is on this computer now.
    void arrived(const QString& relpath);

    /// `file` = one entry of a box song's "files". Both know a file that was moved on the
    /// box since ("old_paths") and go on with its new place.
    bool isIgnored(const QJsonObject& file);
    bool isWantedAgain(const QJsonObject& file);
    bool isWantedAgain(const QString& relpath) const {
        return m_offerAgain.contains(relpath);
    }

    /// The box only tells what is new since `lastRev`. Goes further back if a file is to be
    /// offered again.
    qint64 fetchSince(qint64 lastRev);
    /// The songs that only came because of that and have nothing to offer are taken out.
    /// A file that is no longer on the box is forgotten.
    void dropReread(QList<QJsonObject>* pSongs, qint64 lastRev);

    QList<IgnoredFile> files() const {
        return m_ignored.values();
    }

  private:
    QMap<QString, IgnoredFile> m_ignored; // by relpath
    QMap<QString, qint64> m_offerAgain;   // relpath -> rev
    QMap<QString, qint64> m_asked;        // of those, the ones this sync asked the box for
};

/// The newest revision of a box song and its files.
qint64 newestRevOf(const QJsonObject& song);

} // namespace boxsync
