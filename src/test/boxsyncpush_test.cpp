#include <gtest/gtest.h>

#include <QApplication>
#include <QCheckBox>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMenu>
#include <QMenuBar>
#include <QNetworkReply>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSqlQuery>
#include <QUrlQuery>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QTreeWidget>
#include <functional>
#include <utility>

#include "library/boxsync/boxsync.h"
#include "controllers/defs_controllers.h"
#include "library/boxsync/incoming.h"
#include "library/boxsync/replaced.h"
#include "library/dao/analysisdao.h"
#include "library/dao/playlistdao.h"
#include "library/drivestems.h"
#include "library/externaldrive.h"
#include "library/stempairfollower.h"
#include "library/trackcollection.h"
#include "library/trackedits/tagedit.h"
#include "sources/metadatasourcetaglib.h"
#include "test/librarytest.h"
#include "track/bargrid.h"
#include "track/track.h"
#include "track/trackmetadata.h"

// andy-custom CP153 (TAG_IN_MIXXX_PLAN step 3): Ctrl+B pushes the outbox first, then asks
// what to load from the box. The real BoxSync against a tiny fake box on localhost.

namespace te = mixxx::trackedits;

namespace {

const QByteArray kToken = QByteArrayLiteral("test-token-0123456789abcdef");

struct Request {
    QByteArray method;
    QString path;
    QByteArray body;
    QString query = QString();
};

/// One HTTP/1.1 request per connection, answered with JSON, then closed.
class FakeBox : public QObject {
  public:
    using Handler = std::function<QPair<int, QJsonObject>(const Request&)>;

    /// helloKey: the token this server "knows" for the CP161 hello proof (an
    /// impostor uses another one).
    explicit FakeBox(Handler handler, QByteArray helloKey = kToken)
            : m_handler(std::move(handler)),
              m_helloKey(std::move(helloKey)) {
        m_server.listen(QHostAddress::LocalHost, 0);
        connect(&m_server, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket* pSocket = m_server.nextPendingConnection()) {
                connect(pSocket, &QTcpSocket::readyRead, this, [this, pSocket] {
                    onData(pSocket);
                });
                connect(pSocket, &QTcpSocket::disconnected, pSocket, &QObject::deleteLater);
            }
        });
    }

    QString url() const {
        return QStringLiteral("http://127.0.0.1:%1").arg(m_server.serverPort());
    }
    QStringList paths() const {
        QStringList out;
        for (const auto& r : m_requests) {
            out << r.path;
        }
        return out;
    }
    QList<Request> requests() const {
        return m_requests;
    }
    /// CP161: /api/hello requests (not in paths()).
    int hellos() const {
        return m_hellos;
    }
    /// CP161: any request at all carried an Authorization header.
    bool sawToken() const {
        return m_sawToken;
    }

  private:
    void onData(QTcpSocket* pSocket) {
        QByteArray& buffer = m_buffers[pSocket];
        buffer += pSocket->readAll();
        const int headerEnd = buffer.indexOf("\r\n\r\n");
        if (headerEnd < 0) {
            return;
        }
        const QList<QByteArray> lines = buffer.left(headerEnd).split('\n');
        qint64 length = 0;
        bool authorized = false;
        for (const QByteArray& line : lines) {
            const QByteArray lower = line.trimmed().toLower();
            if (lower.startsWith("content-length:")) {
                length = lower.mid(15).trimmed().toLongLong();
            }
            // header names are case-insensitive; Qt 6.8 (CI buildenv) sends
            // them lowercase ("authorization:"), newer Qt keeps the case (CP157)
            if (lower.startsWith("authorization:")) {
                m_sawToken = true;
                authorized = line.trimmed().mid(14).trimmed() == "Bearer " + kToken;
            }
        }
        if (buffer.size() < headerEnd + 4 + length) {
            return; // body not complete yet
        }
        const QList<QByteArray> first = lines.first().trimmed().split(' ');
        Request request{first.value(0),
                QString::fromUtf8(first.value(1)).section(QChar('?'), 0, 0),
                buffer.mid(headerEnd + 4, length),
                QString::fromUtf8(QByteArray::fromPercentEncoding(first.value(1).mid(
                        first.value(1).indexOf('?') + 1)))};
        m_buffers.remove(pSocket);
        if (request.path == QStringLiteral("/api/hello")) {
            // CP161: the box proves it knows the token, no token needed here
            ++m_hellos;
            const QByteArray nonce =
                    QUrlQuery(QUrl(QString::fromUtf8(first.value(1))))
                            .queryItemValue(QStringLiteral("n"))
                            .toLatin1();
            answer(pSocket,
                    200,
                    QJsonObject{{"proof",
                            QString::fromLatin1(boxsync::helloProof(m_helloKey, nonce))}});
            return;
        }
        m_requests.append(request);
        const auto [status, json] = authorized
                ? m_handler(request)
                : QPair<int, QJsonObject>{401, QJsonObject{{"error", "token"}}};
        if (status == 0) {
            return; // a dead connection: the answer never comes
        }
        answer(pSocket, status, json);
    }

    static void answer(QTcpSocket* pSocket, int status, const QJsonObject& json) {
        // CP196: {"__raw": base64} answers raw bytes (controller files)
        const QByteArray body = json.contains(QStringLiteral("__raw"))
                ? QByteArray::fromBase64(json.value(QStringLiteral("__raw")).toString().toLatin1())
                : QJsonDocument(json).toJson(QJsonDocument::Compact);
        pSocket->write("HTTP/1.1 " + QByteArray::number(status) +
                " X\r\nContent-Type: application/json\r\nContent-Length: " +
                QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
        pSocket->disconnectFromHost();
    }

    Handler m_handler;
    QByteArray m_helloKey;
    int m_hellos = 0;
    bool m_sawToken = false;
    QTcpServer m_server;
    QHash<QTcpSocket*, QByteArray> m_buffers;
    QList<Request> m_requests;
};

/// The box answers every endpoint the sync touches; tests override /api/edits + /api/changes.
QPair<int, QJsonObject> defaultAnswer(const Request& r) {
    if (r.path == QStringLiteral("/api/info")) {
        return {200, QJsonObject{{"rev", 1}}};
    }
    if (r.path == QStringLiteral("/api/changes")) {
        return {200, QJsonObject{{"rev", 1}, {"songs", QJsonArray()}, {"more", false}}};
    }
    if (r.path == QStringLiteral("/api/missing")) {
        return {200, QJsonObject{{"missing", QJsonArray()}}};
    }
    if (r.path == QStringLiteral("/api/sidefiles")) {
        return {200, QJsonObject{{"files", QJsonArray()}}};
    }
    if (r.path == QStringLiteral("/api/mixxxdb")) {
        return {200, QJsonObject{{"status", "unchanged"}}};
    }
    return {404, QJsonObject{{"error", "not found"}}};
}

class BoxSyncPushFlowTest : public LibraryTest {
  protected:
    void SetUp() override {
        m_root = QDir(getTestDataDir().filePath(QStringLiteral("lib")));
        ASSERT_TRUE(QDir().mkpath(m_root.filePath(QStringLiteral("2026"))));
        m_pathA = m_root.filePath(QStringLiteral("2026/a.mp3"));
        m_pathB = m_root.filePath(QStringLiteral("2026/b.mp3"));
        const QString source = getTestDir().filePath(QStringLiteral("id3-test-data/artist.mp3"));
        mixxxtest::copyFile(source, m_pathA);
        mixxxtest::copyFile(source, m_pathB);
        m_trackA = getOrAddTrackByLocation(m_pathA);
        m_trackB = getOrAddTrackByLocation(m_pathB);
        ASSERT_TRUE(m_trackA && m_trackB);
        m_trackA->setComment(QStringLiteral("Fusion!"));
        m_trackB->setComment(QStringLiteral("Fusion!"));
        trackCollectionManager()->saveTrack(m_trackA);
        trackCollectionManager()->saveTrack(m_trackB);
    }

    void TearDown() override {
        // dialogs the sync left open
        const auto topLevels = QApplication::topLevelWidgets();
        for (QWidget* pWidget : topLevels) {
            pWidget->close();
        }
    }

    QString settingsPath() const {
        return config()->getSettingsPath();
    }

    void writeConfig(const FakeBox& box) {
        QFile file(QDir(settingsPath()).filePath(QStringLiteral("boxsync.json")));
        ASSERT_TRUE(file.open(QIODevice::WriteOnly));
        file.write(QJsonDocument(QJsonObject{{"urls", QJsonArray{box.url()}},
                                         {"token", QString::fromLatin1(kToken)},
                                         {"library_root", m_root.path()}})
                           .toJson());
    }

    /// One outbox entry per song (A with an empty relpath: the push fills it in).
    QStringList writeOutbox() {
        te::TagEdit edit;
        edit.add = {QStringLiteral("Pop!")};
        edit.energy = QStringLiteral("7");
        const QDateTime time = QDateTime::currentDateTime();
        const QJsonObject a = te::makeOutboxEntry(edit,
                m_pathA,
                QString(),
                QStringLiteral("Artist A"),
                QStringLiteral("Title A"),
                QStringLiteral("Fusion!"),
                QString(),
                time);
        const QJsonObject b = te::makeOutboxEntry(edit,
                m_pathB,
                QStringLiteral("2026/b.mp3"),
                QStringLiteral("Artist B"),
                QStringLiteral("Title B"),
                QStringLiteral("Fusion!"),
                QString(),
                time);
        EXPECT_TRUE(te::appendToOutbox(settingsPath(), {a, b}));
        return {a.value(QStringLiteral("id")).toString(), b.value(QStringLiteral("id")).toString()};
    }

    QStringList outboxIds() const {
        QStringList ids;
        const auto outbox = te::readOutbox(settingsPath());
        for (const QJsonObject& entry : outbox) {
            ids << entry.value(QStringLiteral("id")).toString();
        }
        return ids;
    }

    static bool waitForPath(const FakeBox& box, const QString& path, int timeoutMs = 10000) {
        return QTest::qWaitFor([&box, &path] { return box.paths().contains(path); }, timeoutMs);
    }

    /// Done: the dialog offers "OK" (CP169), Failed / unreachable: "Close".
    static bool waitForEnd() {
        return QTest::qWaitFor(
                [] {
                    return visibleButton(QStringLiteral("OK")) != nullptr ||
                            visibleButton(QStringLiteral("Close")) != nullptr;
                },
                10000);
    }

    QList<qint64> savedOwnRevs() const {
        QFile file(QDir(settingsPath()).filePath(QStringLiteral("boxsync_state.json")));
        QList<qint64> revs;
        if (file.open(QIODevice::ReadOnly)) {
            const auto ownRevs = QJsonDocument::fromJson(file.readAll())
                                         .object()
                                         .value(QStringLiteral("own_revs"))
                                         .toArray();
            for (const auto& rev : ownRevs) {
                revs.append(rev.toInteger());
            }
        }
        return revs;
    }

    static QPushButton* visibleButton(const QString& text) {
        const auto topLevels = QApplication::topLevelWidgets();
        for (QWidget* pTop : topLevels) {
            const auto buttons = pTop->findChildren<QPushButton*>();
            for (QPushButton* pButton : buttons) {
                if (pButton->isVisible() && pButton->text() == text) {
                    return pButton;
                }
            }
        }
        return nullptr;
    }

    qint64 savedLastRev() const {
        QFile file(QDir(settingsPath()).filePath(QStringLiteral("boxsync_state.json")));
        if (!file.open(QIODevice::ReadOnly)) {
            return -1;
        }
        return QJsonDocument::fromJson(file.readAll())
                .object()
                .value(QStringLiteral("last_rev"))
                .toInteger(-1);
    }

    QDir m_root;
    QString m_pathA;
    QString m_pathB;
    TrackPointer m_trackA;
    TrackPointer m_trackB;
};

TEST_F(BoxSyncPushFlowTest, PushConfirmsArchivesAndTakesTheBoxValues) {
    const QStringList ids = writeOutbox();
    const QString boxComment = QStringLiteral("Pop!, Fusion!, AndyS");
    FakeBox box([&](const Request& r) -> QPair<int, QJsonObject> {
        if (r.path == QStringLiteral("/api/edits")) {
            return {200,
                    QJsonObject{{"rev", 2},
                            {"results",
                                    QJsonArray{QJsonObject{{"id", ids[0]},
                                                       {"status", "confirmed"},
                                                       {"comment", boxComment},
                                                       {"grouping", "77777 high energy"},
                                                       {"warnings",
                                                               QJsonArray{"energy: box had 5, "
                                                                          "yours (7) is newer"}}},
                                            QJsonObject{{"id", ids[1]},
                                                    {"status", "failed"},
                                                    {"error", "MP3 write-back not proven"}}}}}};
        }
        return defaultAnswer(r);
    });
    writeConfig(box);
    BoxSync sync(trackCollectionManager(), config(), nullptr);
    sync.start();
    ASSERT_TRUE(waitForEnd());
    QTest::qWait(100);

    // N1: DB backup first, then the push before anything else is asked of the box
    const QStringList paths = box.paths();
    ASSERT_GE(paths.size(), 6);
    EXPECT_EQ(QStringLiteral("/api/info"), paths[0]);
    EXPECT_EQ(QStringLiteral("/api/mixxxdb"), paths[1]);
    // CP240: files he moved here come before his edits, so the box finds the songs
    EXPECT_EQ(QStringLiteral("/api/places"), paths[2]);
    EXPECT_EQ(QStringLiteral("/api/edits"), paths[3]);
    // CP181: suggested change markers are fetched after the push, before the pull
    EXPECT_EQ(QStringLiteral("/api/markers"), paths[4]);
    EXPECT_EQ(QStringLiteral("/api/changes"), paths[5]);

    // wire format: only the box's keys, relpath filled in
    const QJsonArray sent = QJsonDocument::fromJson(box.requests().at(3).body)
                                    .object()
                                    .value(QStringLiteral("edits"))
                                    .toArray();
    ASSERT_EQ(2, sent.size());
    EXPECT_EQ(QStringLiteral("2026/a.mp3"),
            sent[0].toObject().value(QStringLiteral("relpath")).toString());
    for (const auto& entry : sent) {
        EXPECT_FALSE(entry.toObject().contains(QStringLiteral("location")));
        EXPECT_FALSE(entry.toObject().contains(QStringLiteral("artist")));
        EXPECT_FALSE(entry.toObject().contains(QStringLiteral("source")));
    }

    // A confirmed: archived, gone from the outbox, Mixxx row = the box's values
    EXPECT_EQ(QStringList{ids[1]}, outboxIds());
    QFile archive(te::archiveFilePath(settingsPath(), QDate::currentDate()));
    ASSERT_TRUE(archive.open(QIODevice::ReadOnly));
    const QByteArray archived = archive.readAll();
    EXPECT_TRUE(archived.contains(ids[0].toUtf8()));
    EXPECT_FALSE(archived.contains(ids[1].toUtf8()));
    EXPECT_EQ(boxComment, m_trackA->getComment());
    EXPECT_EQ(QStringLiteral("77777 high energy"), m_trackA->getGrouping());
    // B failed: stays in the outbox, its row is left alone
    EXPECT_EQ(QStringLiteral("Fusion!"), m_trackB->getComment());
    EXPECT_EQ(1, sync.unsyncedCount());
}

// Audit 2026-12-24: approving the BPM of a song the box has no tags for (a stem that is
// not linked to its original) must not clear the tags it has in Mixxx; removing his last
// tag still does.
TEST_F(BoxSyncPushFlowTest, ApprovedBpmKeepsTagsTheBoxDoesNotHave) {
    m_trackA->setGrouping(QStringLiteral("77777 high energy"));
    trackCollectionManager()->saveTrack(m_trackA);
    const QJsonObject a = boxsync::makeApprovedBpmEntry(m_pathA,
            QStringLiteral("2026/a.mp3"),
            98.0,
            QStringLiteral("Artist A"),
            QStringLiteral("Title A"),
            QDateTime::currentDateTime());
    te::TagEdit edit;
    edit.remove = {QStringLiteral("Fusion!")};
    const QJsonObject b = te::makeOutboxEntry(edit,
            m_pathB,
            QStringLiteral("2026/b.mp3"),
            QStringLiteral("Artist B"),
            QStringLiteral("Title B"),
            QStringLiteral("Fusion!"),
            QString(),
            QDateTime::currentDateTime());
    ASSERT_TRUE(te::appendToOutbox(settingsPath(), {a, b}));
    FakeBox box([&](const Request& r) -> QPair<int, QJsonObject> {
        if (r.path == QStringLiteral("/api/edits")) {
            QJsonArray results;
            for (const QJsonObject& entry : {a, b}) {
                results.append(QJsonObject{{"id", entry.value(QStringLiteral("id"))},
                        {"status", "confirmed"},
                        {"comment", QJsonValue()},
                        {"grouping", QJsonValue()}});
            }
            return {200, QJsonObject{{"rev", 2}, {"results", results}}};
        }
        return defaultAnswer(r);
    });
    writeConfig(box);
    BoxSync sync(trackCollectionManager(), config(), nullptr);
    sync.start();
    ASSERT_TRUE(waitForEnd());
    QTest::qWait(100);
    EXPECT_TRUE(outboxIds().isEmpty());
    EXPECT_EQ(QStringLiteral("Fusion!"), m_trackA->getComment());
    EXPECT_EQ(QStringLiteral("77777 high energy"), m_trackA->getGrouping());
    EXPECT_EQ(QString(), m_trackB->getComment());
}

// CP161: a server that can't prove it
// knows the token - another device at the box's address on a venue network -
// gets no token, no edits and no DB backup; the edits stay for the real box.
TEST_F(BoxSyncPushFlowTest, ImpostorBoxNeverGetsTheToken) {
    const QStringList ids = writeOutbox();
    FakeBox box(defaultAnswer, QByteArrayLiteral("not-the-real-token"));
    writeConfig(box);
    BoxSync sync(trackCollectionManager(), config(), nullptr);
    sync.start();
    ASSERT_TRUE(waitForEnd());
    QTest::qWait(200);
    EXPECT_EQ(1, box.hellos());
    EXPECT_TRUE(box.paths().isEmpty()) << box.paths().join(QChar(' ')).toStdString();
    EXPECT_FALSE(box.sawToken());
    EXPECT_EQ(ids, outboxIds());
}

TEST(BoxSyncHelloTest, ProofIsHmacSha256OfTheNonce) {
    // python: hmac.new(b"tok", b"tagdb-hello:00ff", hashlib.sha256).hexdigest()
    // (= what the box server's /api/hello answers)
    const QByteArray proof = boxsync::helloProof("tok", "00ff");
    EXPECT_EQ(QByteArrayLiteral(
                      "71595ce9440d0bf6756fba1ae6836f2090434ebc330adc1eb04ac189881a4134"),
            proof);
    EXPECT_NE(proof, boxsync::helloProof("tok2", "00ff"));
    EXPECT_NE(proof, boxsync::helloProof("tok", "00fe"));
}

TEST_F(BoxSyncPushFlowTest, FailedPushStopsBeforeThePull) {
    const QStringList ids = writeOutbox();
    FakeBox box([&](const Request& r) -> QPair<int, QJsonObject> {
        if (r.path == QStringLiteral("/api/edits")) {
            return {500, QJsonObject{{"error", "boom"}}};
        }
        return defaultAnswer(r);
    });
    writeConfig(box);
    BoxSync sync(trackCollectionManager(), config(), nullptr);
    sync.start();
    ASSERT_TRUE(waitForEnd());
    QTest::qWait(200);
    EXPECT_EQ(QStringList({QStringLiteral("/api/info"),
                      QStringLiteral("/api/mixxxdb"),
                      QStringLiteral("/api/places"),
                      QStringLiteral("/api/edits")}),
            box.paths());
    EXPECT_EQ(1, box.hellos()); // CP161: proof first, once
    EXPECT_EQ(ids, outboxIds()); // nothing lost, nothing archived
    EXPECT_FALSE(QFile::exists(te::archiveFilePath(settingsPath(), QDate::currentDate())));
    EXPECT_EQ(QStringLiteral("Fusion!"), m_trackA->getComment());
    EXPECT_EQ(2, sync.unsyncedCount());
}

// CP209 ANDY'S WISH (2026-12-21, push stuck on a weak network, dialog said "HTTP 200"):
// "show the real error instead of HTTP 200" - and when sending fails, ask: download
// anyway, but don't overwrite the songs where I changed something.
TEST(BoxSyncPushErrorTest, ShowsTheRealErrorNotHttp200) {
    // The screenshot case: the box answered 200, then the reply stalled (transfer timeout).
    const QString stalled = boxsync::pushErrorText(
            200, QNetworkReply::OperationCanceledError, QStringLiteral("Operation canceled"));
    EXPECT_NE(QStringLiteral("HTTP 200"), stalled);
    EXPECT_TRUE(stalled.contains(QStringLiteral("stuck"))) << stalled.toStdString();
    EXPECT_TRUE(stalled.contains(QStringLiteral("2 minutes"))) << stalled.toStdString();
    // No answer at all, timed out.
    EXPECT_TRUE(boxsync::pushErrorText(0, QNetworkReply::OperationCanceledError, QString())
                        .startsWith(QStringLiteral("no answer from the box")));
    // Any other network error: Qt's own words (+ the status when there was one).
    EXPECT_EQ(QStringLiteral("Connection closed"),
            boxsync::pushErrorText(
                    0, QNetworkReply::RemoteHostClosedError, QStringLiteral("Connection closed")));
    EXPECT_EQ(QStringLiteral("Server error (HTTP 500)"),
            boxsync::pushErrorText(500,
                    QNetworkReply::InternalServerError,
                    QStringLiteral("Server error")));
    EXPECT_TRUE(boxsync::pushErrorText(404, QNetworkReply::ContentNotFoundError, QString())
                        .contains(QStringLiteral("/api/edits")));
}

TEST_F(BoxSyncPushFlowTest, FailedPushOffersDownloadAnywayAndKeepsEditedSongs) {
    const QStringList ids = writeOutbox(); // songs A and B have edits waiting
    FakeBox box([&](const Request& r) -> QPair<int, QJsonObject> {
        if (r.path == QStringLiteral("/api/edits")) {
            return {500, QJsonObject{{"error", "boom"}}};
        }
        if (r.path == QStringLiteral("/api/changes")) {
            // the box changed song A elsewhere - A has an unsent edit here
            const QJsonObject song{{"id", 7},
                    {"rev", 5},
                    {"comment", "Box!"},
                    {"files",
                            QJsonArray{QJsonObject{{"id", 70},
                                    {"relpath", "2026/a.mp3"},
                                    {"missing", 0},
                                    {"size", 1}}}}};
            return {200, QJsonObject{{"rev", 5}, {"songs", QJsonArray{song}}, {"more", false}}};
        }
        return defaultAnswer(r);
    });
    writeConfig(box);
    BoxSync sync(trackCollectionManager(), config(), nullptr);
    sync.start();
    QPushButton* pAnyway = nullptr;
    ASSERT_TRUE(QTest::qWaitFor(
            [&pAnyway] {
                pAnyway = visibleButton(QStringLiteral("Download anyway"));
                return pAnyway != nullptr;
            },
            10000));
    EXPECT_NE(nullptr, visibleButton(QStringLiteral("Close"))); // or stop here, as before
    EXPECT_FALSE(box.paths().contains(QStringLiteral("/api/changes"))); // asks first
    pAnyway->click();
    // the usual pull question follows; even "Load" must leave the edited song alone
    QPushButton* pLoad = nullptr;
    ASSERT_TRUE(QTest::qWaitFor(
            [&pLoad] {
                pLoad = visibleButton(QStringLiteral("Load"));
                return pLoad != nullptr;
            },
            10000));
    pLoad->click();
    ASSERT_TRUE(waitForEnd());
    QTest::qWait(200);
    EXPECT_TRUE(box.paths().contains(QStringLiteral("/api/changes")));
    EXPECT_TRUE(box.paths().contains(QStringLiteral("/api/sidefiles")));
    EXPECT_EQ(1, box.paths().count(QStringLiteral("/api/edits"))); // not sent again
    EXPECT_EQ(QStringLiteral("Fusion!"), m_trackA->getComment()); // the edited song keeps its version
    EXPECT_EQ(ids, outboxIds()); // the edits wait for the next sync
    EXPECT_EQ(2, sync.unsyncedCount());
}

// N1 (Andy): the DB goes to the box BEFORE anything from the
// box can touch it; if that fails, nothing else happens.
TEST_F(BoxSyncPushFlowTest, FailedStartBackupStopsTheSync) {
    const QStringList ids = writeOutbox();
    FakeBox box([&](const Request& r) -> QPair<int, QJsonObject> {
        if (r.path == QStringLiteral("/api/mixxxdb")) {
            return {500, QJsonObject{{"error", "disk full"}}};
        }
        return defaultAnswer(r);
    });
    writeConfig(box);
    BoxSync sync(trackCollectionManager(), config(), nullptr);
    sync.start();
    ASSERT_TRUE(waitForEnd());
    QTest::qWait(200);
    EXPECT_EQ(QStringList({QStringLiteral("/api/info"), QStringLiteral("/api/mixxxdb")}),
            box.paths());
    EXPECT_EQ(ids, outboxIds());
    EXPECT_EQ(QStringLiteral("Fusion!"), m_trackA->getComment());
}

// N1: an unchanged DB is not uploaded a second time at the end.
TEST_F(BoxSyncPushFlowTest, EndBackupOnlyWhenTheSyncChangedTheDb) {
    FakeBox box(defaultAnswer);
    writeConfig(box);
    BoxSync sync(trackCollectionManager(), config(), nullptr);
    sync.start();
    ASSERT_TRUE(waitForEnd());
    QTest::qWait(100);
    EXPECT_EQ(1, box.paths().count(QStringLiteral("/api/mixxxdb")))
            << box.paths().join(QChar(' ')).toStdString();
}

// CP233, Andy: the choruses the box found come with Ctrl+B, faded until he confirms
// them, on pads 9 and up. More songs than one batch.
TEST_F(BoxSyncPushFlowTest, SuggestedChorusesArriveFadedOnPadsNineUp) {
    constexpr int kSongs = 45;
    QStringList paths{m_pathA};
    for (int i = 1; i < kSongs; ++i) {
        paths << m_root.filePath(QStringLiteral("2026/c%1.mp3").arg(i));
        mixxxtest::copyFile(m_pathA, paths.last());
        ASSERT_TRUE(getOrAddTrackByLocation(paths.last()));
    }
    double shift = 0;
    FakeBox box([&](const Request& r) {
        if (r.path != QStringLiteral("/api/markers")) {
            return defaultAnswer(r);
        }
        // like the real box: choruses only for a Mixxx that asks
        QJsonObject markers;
        if (r.query == QStringLiteral("chorus=1")) {
            for (const QString& path : std::as_const(paths)) {
                markers.insert(QStringLiteral("2026/") + QFileInfo(path).fileName(),
                        QJsonArray{QJsonObject{{"kind", "chorus"}, {"sec", 40 + shift}},
                                QJsonObject{{"kind", "chorus"}, {"sec", 90 + shift}},
                                QJsonObject{{"kind", "bridge"}, {"sec", 70}}});
            }
        }
        return QPair<int, QJsonObject>{200, QJsonObject{{"markers", markers}}};
    });
    writeConfig(box);
    // his own loop pads
    m_trackA->createAndAddCue(mixxx::CueType::HotCue,
            4,
            mixxx::audio::FramePos(1000),
            mixxx::audio::kInvalidFramePos,
            mixxx::bargrid::kNoTypeColor);
    {
        BoxSync sync(trackCollectionManager(), config(), nullptr);
        sync.start();
        ASSERT_TRUE(waitForEnd());
        QTest::qWait(100);
    }
    const QString faded = mixxx::bargrid::autoMarkerLabel(
            mixxx::bargrid::MarkerKind::Chorus, QString());
    for (const QString& path : std::as_const(paths)) {
        const TrackPointer pTrack = getOrAddTrackByLocation(path);
        for (int slot : {8, 9}) {
            const CuePointer pCue = pTrack->findHotcueByIndex(slot);
            ASSERT_TRUE(pCue) << path.toStdString() << " " << slot;
            EXPECT_EQ(faded, pCue->getLabel());
            EXPECT_NEAR(slot == 8 ? 40.0 : 90.0,
                    pCue->getPosition().value() / pTrack->getSampleRate().toDouble(),
                    0.01);
        }
        EXPECT_FALSE(pTrack->findHotcueByIndex(10)); // "bridge" is unknown here: left out
        EXPECT_FALSE(pTrack->findHotcueByIndex(5));
    }
    EXPECT_EQ(QString(), m_trackA->findHotcueByIndex(4)->getLabel());

    // One deleted, one confirmed. Calculated again on the box, a beat later: nothing comes back.
    m_trackA->removeCue(m_trackA->findHotcueByIndex(8));
    mixxx::bargrid::setUnchecked(m_trackA->findHotcueByIndex(9).get(), false);
    shift = 1;
    TearDown(); // the first sync's window
    {
        BoxSync sync(trackCollectionManager(), config(), nullptr);
        sync.start();
        ASSERT_TRUE(waitForEnd());
        QTest::qWait(100);
    }
    EXPECT_EQ(2, box.paths().count(QStringLiteral("/api/markers")));
    EXPECT_FALSE(m_trackA->findHotcueByIndex(8));
    EXPECT_EQ(mixxx::bargrid::kChorusMarker, m_trackA->findHotcueByIndex(9)->getLabel());
    EXPECT_FALSE(m_trackA->findHotcueByIndex(10));
}

// A suggested marker is offered once. If Mixxx crashes before the song is saved, it must
// not count as placed, or it is lost for good (the song can stay in memory for minutes).
TEST_F(BoxSyncPushFlowTest, SuggestedMarkerIsSavedBeforeItCountsAsPlaced) {
    FakeBox box([](const Request& r) -> QPair<int, QJsonObject> {
        if (r.path == QStringLiteral("/api/markers")) {
            return {200,
                    QJsonObject{{"markers",
                            QJsonObject{{"2026/a.mp3",
                                    QJsonArray{QJsonObject{{"kind", "chorus"}, {"sec", 40}}}}}}}};
        }
        return defaultAnswer(r);
    });
    writeConfig(box);
    BoxSync sync(trackCollectionManager(), config(), nullptr);
    sync.start();
    ASSERT_TRUE(waitForEnd());
    ASSERT_TRUE(m_trackA->findHotcueByIndex(8)); // still in memory
    const auto count = [this](const QString& sql) {
        QSqlQuery query(dbConnection());
        EXPECT_TRUE(query.exec(sql.arg(m_trackA->getId().toString())) && query.next());
        return query.value(0).toInt();
    };
    ASSERT_EQ(1,
            count(QStringLiteral(
                    "SELECT count(*) FROM andy_auto_marker_placed WHERE track_id = %1")));
    EXPECT_EQ(1,
            count(QStringLiteral(
                    "SELECT count(*) FROM cues WHERE track_id = %1 AND hotcue = 8")));
}

QPair<int, QJsonObject> boxWithOneChangedSong(const Request& r) {
    if (r.path == QStringLiteral("/api/changes")) {
        const QJsonObject song{{"id", 7},
                {"rev", 5},
                {"comment", "Box!"},
                {"files",
                        QJsonArray{QJsonObject{
                                {"id", 70}, {"relpath", "2026/a.mp3"}, {"missing", 0}, {"size", 1}}}}};
        return {200, QJsonObject{{"rev", 5}, {"songs", QJsonArray{song}}, {"more", false}}};
    }
    return defaultAnswer(r);
}

TEST_F(BoxSyncPushFlowTest, PullAsksFirstAndLoadTakesTheTags) {
    FakeBox box(&boxWithOneChangedSong);
    writeConfig(box);
    BoxSync sync(trackCollectionManager(), config(), nullptr);
    sync.start();
    QPushButton* pLoad = nullptr;
    ASSERT_TRUE(QTest::qWaitFor(
            [&pLoad] {
                pLoad = visibleButton(QStringLiteral("Load"));
                return pLoad != nullptr;
            },
            10000));
    // nothing applied before the answer; no outbox → no push
    EXPECT_EQ(QStringLiteral("Fusion!"), m_trackA->getComment());
    EXPECT_FALSE(box.paths().contains(QStringLiteral("/api/edits")));
    pLoad->click();
    ASSERT_TRUE(waitForEnd());
    QTest::qWait(100);
    EXPECT_EQ(QStringLiteral("Box!"), m_trackA->getComment());
    EXPECT_EQ(5, savedLastRev());
    EXPECT_TRUE(box.paths().contains(QStringLiteral("/api/sidefiles")));
    // N1: backed up before and - the box's tags changed it - after the sync
    EXPECT_EQ(2, box.paths().count(QStringLiteral("/api/mixxxdb")));
}

// Audit 2026-12-24: he can go on tagging while the pull question is open.
// Windows: a path in other upper / lower case is the same file. The box's spelling must not
// make a second track of the song, without his cues.
TEST_F(BoxSyncPushFlowTest, OtherUpperLowerCaseIsTheSameSong) {
    if (mixxx::externaldrive::kPathCase == Qt::CaseSensitive) {
        GTEST_SKIP() << "two files here";
    }
    FakeBox box([](const Request& r) -> QPair<int, QJsonObject> {
        auto [status, json] = boxWithOneChangedSong(r);
        QByteArray text = QJsonDocument(json).toJson();
        text.replace("2026/a.mp3", "2026/A.mp3");
        return {status, QJsonDocument::fromJson(text).object()};
    });
    writeConfig(box);
    BoxSync sync(trackCollectionManager(), config(), nullptr);
    sync.start();
    ASSERT_TRUE(QTest::qWaitFor(
            [] { return visibleButton(QStringLiteral("Load")) != nullptr; }, 10000));
    visibleButton(QStringLiteral("Load"))->click();
    ASSERT_TRUE(waitForEnd());
    EXPECT_EQ(QStringLiteral("Box!"), m_trackA->getComment());
    QSqlQuery query(dbConnection());
    ASSERT_TRUE(query.exec(QStringLiteral("SELECT count(*) FROM library")) && query.next());
    EXPECT_EQ(2, query.value(0).toInt());
}

// He renames a.mp3 to A.mp3: the track takes the new spelling.
TEST_F(BoxSyncPushFlowTest, OnlyUpperLowerCaseRenamedStaysTheSameTrack) {
    if (mixxx::externaldrive::kPathCase == Qt::CaseSensitive) {
        GTEST_SKIP() << "two files here";
    }
    const TrackId id = m_trackA->getId();
    m_trackA.reset();
    const QString newPath = m_root.filePath(QStringLiteral("2026/A.mp3"));
    ASSERT_TRUE(QFile::rename(m_pathA, newPath));
    boxsync::PlaceHere place;
    place.boxRelpath = QStringLiteral("2026/a.mp3");
    place.relpath = QStringLiteral("2026/A.mp3");
    place.beforeRelpaths = {place.boxRelpath};
    EXPECT_EQ(1,
            boxsync::followMovesHere(dbConnection(), settingsPath(), m_root.path(), {place})
                    .size());
    EXPECT_EQ(newPath, internalCollection()->getTrackDAO().getTrackLocation(id));
}

TEST_F(BoxSyncPushFlowTest, SongTaggedWhileThePullQuestionIsOpenKeepsItsTags) {
    FakeBox box(&boxWithOneChangedSong);
    writeConfig(box);
    BoxSync sync(trackCollectionManager(), config(), nullptr);
    sync.start();
    QPushButton* pLoad = nullptr;
    ASSERT_TRUE(QTest::qWaitFor(
            [&pLoad] {
                pLoad = visibleButton(QStringLiteral("Load"));
                return pLoad != nullptr;
            },
            10000));
    // Ctrl+T on both songs: outbox + Mixxx rows (Library::tagTracks)
    const QStringList ids = writeOutbox();
    m_trackA->setComment(QStringLiteral("Fusion!, Pop!"));
    trackCollectionManager()->saveTrack(m_trackA);
    pLoad->click();
    ASSERT_TRUE(waitForEnd());
    QTest::qWait(100);
    EXPECT_EQ(QStringLiteral("Fusion!, Pop!"), m_trackA->getComment());
    EXPECT_EQ(ids, outboxIds()); // goes to the box at the next sync
}

TEST_F(BoxSyncPushFlowTest, PullNotNowLoadsNothingAndAsksAgain) {
    FakeBox box(&boxWithOneChangedSong);
    writeConfig(box);
    BoxSync sync(trackCollectionManager(), config(), nullptr);
    sync.start();
    QPushButton* pNotNow = nullptr;
    ASSERT_TRUE(QTest::qWaitFor(
            [&pNotNow] {
                pNotNow = visibleButton(QStringLiteral("Not now"));
                return pNotNow != nullptr;
            },
            10000));
    pNotNow->click();
    ASSERT_TRUE(waitForEnd());
    QTest::qWait(100);
    EXPECT_EQ(QStringLiteral("Fusion!"), m_trackA->getComment());
    EXPECT_FALSE(box.paths().contains(QStringLiteral("/api/sidefiles")));
    EXPECT_EQ(0, savedLastRev()); // the same changes are offered next sync
}

// ---------- CP169 own edits coming back (Andy 2026-12-05, note C2) ----------

TEST(BoxSyncEchoTest, OwnRevsAndTheEchoRule) {
    boxsync::PushOutcome outcome;
    outcome.confirmed.insert(QStringLiteral("a"), QJsonObject{{"status", "confirmed"}, {"rev", 6}});
    // confirmed without a change on the box: no rev
    outcome.confirmed.insert(QStringLiteral("b"), QJsonObject{{"status", "confirmed"}});
    outcome.problems.insert(QStringLiteral("c"), QStringLiteral("failed"));
    const QSet<qint64> own = boxsync::ownRevsOf(outcome);
    EXPECT_EQ(QSet<qint64>{6}, own);

    const QSet<qint64> fileChanged = boxsync::songIdsWithChangedFiles(
            QJsonArray{QJsonObject{{"id", 90}, {"song_id", 9}, {"rev", 6}}});
    EXPECT_EQ(QSet<qint64>{9}, fileChanged);
    EXPECT_TRUE(boxsync::isOwnRevEcho(QJsonObject{{"id", 7}, {"rev", 6}}, own, fileChanged));
    // a newer rev (someone else changed it after us) is a real change
    EXPECT_FALSE(boxsync::isOwnRevEcho(QJsonObject{{"id", 7}, {"rev", 8}}, own, fileChanged));
    // our rev, but one of its files changed too (new FLAC, move)
    EXPECT_FALSE(boxsync::isOwnRevEcho(QJsonObject{{"id", 9}, {"rev", 6}}, own, fileChanged));
    EXPECT_FALSE(boxsync::isOwnRevEcho(QJsonObject{{"id", 7}}, own, fileChanged));
}

namespace {

const QString kEchoComment = QStringLiteral("Pop!, Fusion!, AndyS");

QJsonObject confirmedWithRev(const QString& id, int rev) {
    return QJsonObject{{"id", id}, {"status", "confirmed"}, {"comment", kEchoComment}, {"rev", rev}};
}

QJsonObject changedSong(int id, int rev, const QString& relpath, const QString& comment) {
    return QJsonObject{{"id", id},
            {"rev", rev},
            {"comment", comment},
            {"files",
                    QJsonArray{QJsonObject{
                            {"id", id * 10}, {"relpath", relpath}, {"missing", 0}, {"size", 1}}}}};
}

} // namespace

TEST_F(BoxSyncPushFlowTest, OwnEditsComingBackAreNotOffered) {
    const QStringList ids = writeOutbox();
    FakeBox box([&](const Request& r) -> QPair<int, QJsonObject> {
        if (r.path == QStringLiteral("/api/edits")) {
            return {200,
                    QJsonObject{{"rev", 7},
                            {"results",
                                    QJsonArray{confirmedWithRev(ids[0], 6),
                                            confirmedWithRev(ids[1], 7)}}}};
        }
        if (r.path == QStringLiteral("/api/changes")) {
            return {200,
                    QJsonObject{{"rev", 7},
                            {"songs",
                                    QJsonArray{changedSong(1, 6, "2026/a.mp3", kEchoComment),
                                            changedSong(2, 7, "2026/b.mp3", kEchoComment)}},
                            {"more", false}}};
        }
        return defaultAnswer(r);
    });
    writeConfig(box);
    BoxSync sync(trackCollectionManager(), config(), nullptr);
    sync.start();
    // no "load changes?" question: straight to the summary, which waits for OK
    ASSERT_TRUE(QTest::qWaitFor(
            [] { return visibleButton(QStringLiteral("OK")) != nullptr; }, 10000));
    EXPECT_EQ(nullptr, visibleButton(QStringLiteral("Load")));
    QTest::qWait(100);
    EXPECT_EQ(kEchoComment, m_trackA->getComment());
    EXPECT_EQ(kEchoComment, m_trackB->getComment());
    EXPECT_EQ(7, savedLastRev());
    EXPECT_TRUE(savedOwnRevs().isEmpty()); // passed by last_rev → forgotten
    // C1: still open after the old auto-close time
    QTest::qWait(4500);
    EXPECT_NE(nullptr, visibleButton(QStringLiteral("OK")));
}

TEST_F(BoxSyncPushFlowTest, OwnEditsStayKnownWhenThePullIsDeclined) {
    const QStringList ids = writeOutbox();
    FakeBox box([&](const Request& r) -> QPair<int, QJsonObject> {
        if (r.path == QStringLiteral("/api/edits")) {
            return {200,
                    QJsonObject{{"rev", 7},
                            {"results",
                                    QJsonArray{confirmedWithRev(ids[0], 6),
                                            confirmedWithRev(ids[1], 7)}}}};
        }
        if (r.path == QStringLiteral("/api/changes")) {
            // A: our edit coming back. B: changed AGAIN on the box after our edit
            // (rev 8) → a real change, offered.
            return {200,
                    QJsonObject{{"rev", 8},
                            {"songs",
                                    QJsonArray{changedSong(1, 6, "2026/a.mp3", kEchoComment),
                                            changedSong(2, 8, "2026/b.mp3", "Box!")}},
                            {"more", false}}};
        }
        return defaultAnswer(r);
    });
    writeConfig(box);
    BoxSync sync(trackCollectionManager(), config(), nullptr);
    sync.start();
    QPushButton* pNotNow = nullptr;
    ASSERT_TRUE(QTest::qWaitFor(
            [&pNotNow] {
                pNotNow = visibleButton(QStringLiteral("Not now"));
                return pNotNow != nullptr;
            },
            10000));
    bool offeredOne = false;
    const auto topLevels = QApplication::topLevelWidgets();
    for (QWidget* pTop : topLevels) {
        const auto checks = pTop->findChildren<QCheckBox*>();
        for (QCheckBox* pCheck : checks) {
            if (pCheck->isVisible() && pCheck->text().contains(QStringLiteral("1 song"))) {
                offeredOne = true;
            }
        }
    }
    EXPECT_TRUE(offeredOne) << "only B is a change from the box";
    pNotNow->click();
    ASSERT_TRUE(waitForEnd());
    QTest::qWait(100);
    EXPECT_EQ(0, savedLastRev());
    EXPECT_EQ(QList<qint64>({6, 7}), savedOwnRevs()); // next sync still knows they're ours
}

// ---------- CP154 BPM/key (TAG_IN_MIXXX_PLAN step 4) ----------

TEST(BoxSyncBpmKeyTest, ChangesOnlyWhatMixxxHasAndWhatMoved) {
    boxsync::BpmKeyMap baseline{{"a", {97.53, "Am"}},
            {"b", {120.0, "C"}},
            {"c", {100.0, "Dm"}},
            {"d", {90.0, "Em"}}};
    boxsync::BpmKeyMap current{{"a", {97.5305, "Am"}}, // rounding noise only
            {"b", {60.0, "C"}},                       // halved
            {"c", {0, ""}},                            // cleared: never sent
            {"d", {90.0, "Gm"}},                       // key only
            {"e", {128.0, ""}}};                       // new song, BPM only
    const auto changes = boxsync::bpmKeyChanges(baseline, current);
    ASSERT_EQ(3, changes.size());
    EXPECT_EQ(QStringLiteral("b"), changes[0].location);
    EXPECT_TRUE(changes[0].hasBpm);
    EXPECT_TRUE(changes[0].bpmHigh); // had a value, now another one: Andy adjusted it
    EXPECT_FALSE(changes[0].hasKey);
    EXPECT_EQ(QStringLiteral("d"), changes[1].location);
    EXPECT_FALSE(changes[1].hasBpm);
    EXPECT_TRUE(changes[1].hasKey);
    EXPECT_TRUE(changes[1].keyHigh);
    EXPECT_EQ(QStringLiteral("e"), changes[2].location);
    EXPECT_TRUE(changes[2].hasBpm);
    EXPECT_FALSE(changes[2].bpmHigh); // new song = analysis
    EXPECT_FALSE(changes[2].hasKey);

    // a field that was empty and now has a value = analysis too
    const auto filled = boxsync::bpmKeyChanges(
            boxsync::BpmKeyMap{{"f", {0, ""}}}, boxsync::BpmKeyMap{{"f", {100.0, "Am"}}});
    ASSERT_EQ(1, filled.size());
    EXPECT_FALSE(filled[0].bpmHigh);
    EXPECT_FALSE(filled[0].keyHigh);
}

TEST(BoxSyncBpmKeyTest, BaselineRoundTripAndEntryShape) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    boxsync::BpmKeyMap map;
    EXPECT_FALSE(boxsync::readBpmKeyBaseline(dir.path(), &map)); // first run
    const boxsync::BpmKeyMap written{{"C:/m/a.mp3", {97.531234, "F#m"}}, {"C:/m/b.mp3", {0, ""}}};
    ASSERT_TRUE(boxsync::writeBpmKeyBaseline(dir.path(), written));
    ASSERT_TRUE(boxsync::readBpmKeyBaseline(dir.path(), &map));
    ASSERT_EQ(2, map.size());
    EXPECT_DOUBLE_EQ(97.531234, map.value("C:/m/a.mp3").bpm);
    EXPECT_EQ(QStringLiteral("F#m"), map.value("C:/m/a.mp3").key);

    boxsync::BpmKeyChange change{"C:/m/a.mp3", {97.531234, "F#m"}, true, false, true, false};
    const QJsonObject entry = boxsync::makeBpmKeyEntry(change,
            QStringLiteral("2026/a.mp3"),
            QStringLiteral("Artist"),
            QStringLiteral("Title"),
            QDateTime::currentDateTime());
    EXPECT_FALSE(entry.value(QStringLiteral("id")).toString().isEmpty());
    EXPECT_FALSE(entry.contains(QStringLiteral("key"))); // only what changed
    EXPECT_FALSE(entry.contains(QStringLiteral("add")));
    const QJsonObject wire = boxsync::wireEntry(entry, QStringLiteral("C:/m"));
    EXPECT_DOUBLE_EQ(97.531234, wire.value(QStringLiteral("bpm")).toDouble());
    EXPECT_EQ(QStringLiteral("high"), wire.value(QStringLiteral("bpm_conf")).toString());
    EXPECT_FALSE(wire.contains(QStringLiteral("key_conf")));
    EXPECT_EQ(QStringLiteral("2026/a.mp3"), wire.value(QStringLiteral("relpath")).toString());
    EXPECT_FALSE(wire.contains(QStringLiteral("location")));
}

TEST_F(BoxSyncPushFlowTest, BpmKeyFirstSyncOnlySnapshotsThenSendsChanges) {
    QList<QJsonArray> pushed;
    FakeBox box([&](const Request& r) -> QPair<int, QJsonObject> {
        if (r.path == QStringLiteral("/api/edits")) {
            const QJsonArray edits =
                    QJsonDocument::fromJson(r.body).object().value(QStringLiteral("edits")).toArray();
            pushed.append(edits);
            QJsonArray results;
            for (const auto& e : edits) {
                results.append(QJsonObject{{"id", e.toObject().value(QStringLiteral("id"))},
                        {"status", "confirmed"},
                        {"comment", "Fusion!"},
                        {"grouping", ""}});
            }
            return {200, QJsonObject{{"rev", 2}, {"results", results}}};
        }
        return defaultAnswer(r);
    });
    writeConfig(box);
    {
        // first sync with this build: snapshot only, nothing sent
        BoxSync sync(trackCollectionManager(), config(), nullptr);
        sync.start();
        ASSERT_TRUE(waitForEnd());
        QTest::qWait(100);
    }
    EXPECT_TRUE(pushed.isEmpty());
    EXPECT_TRUE(QFile::exists(boxsync::bpmKeyBaselinePath(settingsPath())));

    m_trackA->trySetBpm(97.53);
    m_trackA->setKey(mixxx::track::io::key::A_MINOR, mixxx::track::io::key::USER);
    trackCollectionManager()->saveTrack(m_trackA);
    const auto topLevels = QApplication::topLevelWidgets();
    for (QWidget* pWidget : topLevels) {
        pWidget->close();
    }
    {
        BoxSync sync(trackCollectionManager(), config(), nullptr);
        sync.start();
        ASSERT_TRUE(waitForEnd());
        QTest::qWait(100);
        EXPECT_EQ(0, sync.unsyncedCount()); // confirmed → archived
    }
    ASSERT_EQ(1, pushed.size());
    ASSERT_EQ(1, pushed[0].size()); // only song A
    const QJsonObject sent = pushed[0][0].toObject();
    EXPECT_EQ(QStringLiteral("2026/a.mp3"), sent.value(QStringLiteral("relpath")).toString());
    EXPECT_NEAR(97.53, sent.value(QStringLiteral("bpm")).toDouble(), 0.001);
    EXPECT_EQ(QStringLiteral("Am"), sent.value(QStringLiteral("key")).toString());
    // the test file has no BPM/key: these are new values = analysis, low confidence
    EXPECT_EQ(QStringLiteral("low"), sent.value(QStringLiteral("bpm_conf")).toString());
    EXPECT_EQ(QStringLiteral("low"), sent.value(QStringLiteral("key_conf")).toString());
    EXPECT_FALSE(sent.contains(QStringLiteral("add")));
    EXPECT_FALSE(sent.contains(QStringLiteral("base_comment")));
    EXPECT_EQ(QStringLiteral("Fusion!"), m_trackA->getComment());

    // nothing changed since → nothing sent again
    const auto topLevelsNow = QApplication::topLevelWidgets();
    for (QWidget* pWidget : topLevelsNow) {
        pWidget->close();
    }
    {
        BoxSync sync(trackCollectionManager(), config(), nullptr);
        sync.start();
        ASSERT_TRUE(waitForEnd());
        QTest::qWait(100);
    }
    EXPECT_EQ(1, pushed.size());

    // Andy halves it: had a value, now another = high confidence, BPM only
    m_trackA->trySetBpm(97.53 / 2);
    trackCollectionManager()->saveTrack(m_trackA);
    const auto topLevelsLast = QApplication::topLevelWidgets();
    for (QWidget* pWidget : topLevelsLast) {
        pWidget->close();
    }
    {
        BoxSync sync(trackCollectionManager(), config(), nullptr);
        sync.start();
        ASSERT_TRUE(waitForEnd());
        QTest::qWait(100);
    }
    ASSERT_EQ(2, pushed.size());
    ASSERT_EQ(1, pushed[1].size());
    const QJsonObject halved = pushed[1][0].toObject();
    EXPECT_EQ(QStringLiteral("high"), halved.value(QStringLiteral("bpm_conf")).toString());
    EXPECT_FALSE(halved.contains(QStringLiteral("key")));
}

// CP184 (roadmap G4): a BPM change on a LOADED track is only in memory until the track
// leaves the cache - Ctrl+B must save the loaded tracks first, or it syncs the old value.
TEST_F(BoxSyncPushFlowTest, SyncSavesLoadedTracksBeforeReadingBpm) {
    QList<QJsonArray> pushed;
    FakeBox box([&](const Request& r) -> QPair<int, QJsonObject> {
        if (r.path == QStringLiteral("/api/edits")) {
            const QJsonArray edits =
                    QJsonDocument::fromJson(r.body).object().value(QStringLiteral("edits")).toArray();
            pushed.append(edits);
            QJsonArray results;
            for (const auto& e : edits) {
                results.append(QJsonObject{{"id", e.toObject().value(QStringLiteral("id"))},
                        {"status", "confirmed"},
                        {"comment", ""},
                        {"grouping", ""}});
            }
            return {200, QJsonObject{{"rev", 2}, {"results", results}}};
        }
        return defaultAnswer(r);
    });
    writeConfig(box);
    m_trackA->trySetBpm(140.42);
    trackCollectionManager()->saveTrack(m_trackA);
    {
        // first sync: baseline only
        BoxSync sync(trackCollectionManager(), config(), nullptr);
        sync.start();
        ASSERT_TRUE(waitForEnd());
        QTest::qWait(100);
    }
    EXPECT_TRUE(pushed.isEmpty());

    // Andy halves the BPM of the track in a deck - NOT saved to the DB yet
    m_trackA->trySetBpm(70.21);
    ASSERT_TRUE(m_trackA->isDirty());
    const auto topLevels = QApplication::topLevelWidgets();
    for (QWidget* pWidget : topLevels) {
        pWidget->close();
    }
    {
        BoxSync sync(trackCollectionManager(), config(), nullptr);
        sync.setLoadedTracksProvider([this]() { return TrackPointerList{m_trackA}; });
        sync.start();
        ASSERT_TRUE(waitForEnd());
        QTest::qWait(100);
    }
    EXPECT_FALSE(m_trackA->isDirty());
    ASSERT_EQ(1, pushed.size());
    ASSERT_EQ(1, pushed[0].size());
    const QJsonObject sent = pushed[0][0].toObject();
    EXPECT_EQ(QStringLiteral("2026/a.mp3"), sent.value(QStringLiteral("relpath")).toString());
    EXPECT_NEAR(70.21, sent.value(QStringLiteral("bpm")).toDouble(), 0.001);
    EXPECT_EQ(QStringLiteral("high"), sent.value(QStringLiteral("bpm_conf")).toString());
}

// CP185 (roadmap G1): the summary at the top of the Ctrl+B window can be selected and copied.
TEST_F(BoxSyncPushFlowTest, SummaryTextIsSelectable) {
    FakeBox box([&](const Request& r) -> QPair<int, QJsonObject> { return defaultAnswer(r); });
    writeConfig(box);
    BoxSync sync(trackCollectionManager(), config(), nullptr);
    sync.start();
    ASSERT_TRUE(waitForEnd());
    QTest::qWait(100);
    int textLabels = 0;
    const auto topLevels = QApplication::topLevelWidgets();
    for (QWidget* pTop : topLevels) {
        if (!pTop->isVisible()) {
            continue;
        }
        const auto labels = pTop->findChildren<QLabel*>();
        for (QLabel* pLabel : labels) {
            if (!pLabel->isVisible() || pLabel->text().isEmpty()) {
                continue;
            }
            ++textLabels;
            EXPECT_TRUE(pLabel->textInteractionFlags().testFlag(Qt::TextSelectableByMouse))
                    << pLabel->text().toStdString();
            EXPECT_TRUE(pLabel->textInteractionFlags().testFlag(Qt::TextSelectableByKeyboard))
                    << pLabel->text().toStdString();
        }
    }
    EXPECT_GE(textLabels, 1);
}

// ---------- CP156 laptop MP3 scan (step 5) ----------

TEST(BoxSyncLaptopFileTest, DiffsTheFilesOwnTagsOnly) {
    boxsync::LaptopFile before;
    before.comment = QStringLiteral("AAAAA, Fusion!, Pop!, clawybright42, AndySTTT");
    before.grouping = QStringLiteral("77777 high energy");
    boxsync::LaptopFile now = before;
    const QDateTime time(QDate(2026, 12, 4), QTime(1, 50));

    // only reordered / machine field changed / AndyS token gone -> nothing to send
    now.comment = QStringLiteral("Pop!, AAAAA, Fusion!, clawybright55");
    EXPECT_TRUE(boxsync::laptopFileEntry(
            QStringLiteral("2026/a.mp3"), QStringLiteral("/l/2026/a.mp3"), before, now, {}, {}, time)
                    .isEmpty());

    // a tagger run: +Sad!, -Pop!, a dated rating, energy 7 -> 5
    now.comment = QStringLiteral("AAAAA, Fusion!, Sad!, BBB261204, clawybright42");
    now.grouping = QStringLiteral("55555 midlevel energy");
    const QJsonObject entry = boxsync::laptopFileEntry(QStringLiteral("2026/a.mp3"),
            QStringLiteral("/l/2026/a.mp3"),
            before,
            now,
            QStringLiteral("Artist"),
            QStringLiteral("Title"),
            time);
    ASSERT_FALSE(entry.isEmpty());
    EXPECT_EQ(QJsonArray{QStringLiteral("Sad!")}, entry.value(QStringLiteral("add")).toArray());
    EXPECT_EQ(QJsonArray{QStringLiteral("Pop!")}, entry.value(QStringLiteral("remove")).toArray());
    EXPECT_EQ(QStringLiteral("B"),
            entry.value(QStringLiteral("rates")).toObject().value(QStringLiteral("261204")).toString());
    EXPECT_EQ(QStringLiteral("5"), entry.value(QStringLiteral("energy")).toString());
    EXPECT_EQ(QStringLiteral("laptop-file"), entry.value(QStringLiteral("source")).toString());
    EXPECT_EQ(before.comment, entry.value(QStringLiteral("base_comment")).toString());
    EXPECT_FALSE(entry.contains(QStringLiteral("bpm")));
    // the box gets only its own keys
    const QJsonObject wire = boxsync::wireEntry(entry, QStringLiteral("/l"));
    EXPECT_FALSE(wire.contains(QStringLiteral("source")));
    EXPECT_FALSE(wire.contains(QStringLiteral("location")));
    EXPECT_EQ(QStringLiteral("2026/a.mp3"), wire.value(QStringLiteral("relpath")).toString());

    // energy code removed on the laptop -> "" (the box removes it too)
    now = before;
    now.grouping = QString();
    const QJsonObject cleared = boxsync::laptopFileEntry(
            QStringLiteral("2026/a.mp3"), QStringLiteral("/l/2026/a.mp3"), before, now, {}, {}, time);
    ASSERT_TRUE(cleared.contains(QStringLiteral("energy")));
    EXPECT_EQ(QString(), cleared.value(QStringLiteral("energy")).toString());
    EXPECT_TRUE(cleared.value(QStringLiteral("add")).toArray().isEmpty());
}

TEST(BoxSyncLaptopFileTest, ListRoundTrip) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    boxsync::LaptopFileMap map;
    map.insert(QStringLiteral("2026/a.mp3"),
            boxsync::LaptopFile{12345678901LL,
                    1764800000123LL,
                    QStringLiteral("Fusion!, \U0001F99E x"),
                    QStringLiteral("77777 high energy")});
    boxsync::LaptopFileMap back;
    EXPECT_FALSE(boxsync::readLaptopFiles(dir.path(), &back));
    ASSERT_TRUE(boxsync::writeLaptopFiles(dir.path(), map));
    ASSERT_TRUE(boxsync::readLaptopFiles(dir.path(), &back));
    ASSERT_EQ(1, back.size());
    const boxsync::LaptopFile& a = back.value(QStringLiteral("2026/a.mp3"));
    EXPECT_EQ(12345678901LL, a.size);
    EXPECT_EQ(1764800000123LL, a.mtimeMs);
    EXPECT_EQ(QStringLiteral("Fusion!, \U0001F99E x"), a.comment);
    EXPECT_EQ(QStringLiteral("77777 high energy"), a.grouping);
}

namespace {
void writeFileTags(const QString& path, const QString& comment, const QString& grouping) {
    mixxx::TrackMetadata metadata;
    metadata.refTrackInfo().setTitle(QStringLiteral("Title"));
    metadata.refTrackInfo().setComment(comment);
    metadata.refTrackInfo().setGrouping(grouping);
    const auto exported = mixxx::MetadataSourceTagLib(path, QStringLiteral("mp3"))
                                  .exportTrackMetadata(metadata);
    ASSERT_EQ(mixxx::MetadataSource::ExportResult::Succeeded, exported.first);
}
} // namespace

TEST_F(BoxSyncPushFlowTest, LaptopScanRemembersFirstThenSendsFileTagChanges) {
    QList<QJsonArray> pushed;
    FakeBox box([&](const Request& r) -> QPair<int, QJsonObject> {
        if (r.path == QStringLiteral("/api/edits")) {
            const QJsonArray edits =
                    QJsonDocument::fromJson(r.body).object().value(QStringLiteral("edits")).toArray();
            pushed.append(edits);
            QJsonArray results;
            for (const auto& e : edits) {
                results.append(QJsonObject{{"id", e.toObject().value(QStringLiteral("id"))},
                        {"status", "confirmed"},
                        {"comment", "Fusion!, Pop!"},
                        {"grouping", "77777 high energy"}});
            }
            return {200, QJsonObject{{"rev", 2}, {"results", results}}};
        }
        return defaultAnswer(r);
    });
    writeConfig(box);
    writeFileTags(m_pathA, QStringLiteral("Fusion!"), QString());
    writeFileTags(m_pathB, QStringLiteral("Fusion!"), QString());
    {
        // first sync with this build: the files are only remembered
        BoxSync sync(trackCollectionManager(), config(), nullptr);
        sync.start();
        ASSERT_TRUE(waitForEnd());
        QTest::qWait(100);
    }
    EXPECT_TRUE(pushed.isEmpty());
    boxsync::LaptopFileMap files;
    ASSERT_TRUE(boxsync::readLaptopFiles(settingsPath(), &files));
    EXPECT_EQ(2, files.size());
    EXPECT_EQ(QStringLiteral("Fusion!"), files.value(QStringLiteral("2026/a.mp3")).comment);

    // a tagger on the laptop changes song A's file
    QTest::qWait(20); // a different mtime even on coarse clocks
    writeFileTags(m_pathA, QStringLiteral("Fusion!, Pop!"), QStringLiteral("77777 high energy"));
    const auto topLevels = QApplication::topLevelWidgets();
    for (QWidget* pWidget : topLevels) {
        pWidget->close();
    }
    {
        BoxSync sync(trackCollectionManager(), config(), nullptr);
        sync.start();
        ASSERT_TRUE(waitForEnd());
        QTest::qWait(100);
        EXPECT_EQ(0, sync.unsyncedCount()); // confirmed -> archived
    }
    ASSERT_EQ(1, pushed.size());
    ASSERT_EQ(1, pushed[0].size()); // only song A
    const QJsonObject sent = pushed[0][0].toObject();
    EXPECT_EQ(QStringLiteral("2026/a.mp3"), sent.value(QStringLiteral("relpath")).toString());
    EXPECT_EQ(QJsonArray{QStringLiteral("Pop!")}, sent.value(QStringLiteral("add")).toArray());
    EXPECT_TRUE(sent.value(QStringLiteral("remove")).toArray().isEmpty());
    EXPECT_EQ(QStringLiteral("7"), sent.value(QStringLiteral("energy")).toString());
    EXPECT_FALSE(sent.contains(QStringLiteral("source")));
    // the Mixxx row took the box's answer
    EXPECT_EQ(QStringLiteral("Fusion!, Pop!"), m_trackA->getComment());
    EXPECT_EQ(QStringLiteral("77777 high energy"), m_trackA->getGrouping());

    // nothing changed since -> nothing sent again
    const auto topLevelsNow = QApplication::topLevelWidgets();
    for (QWidget* pWidget : topLevelsNow) {
        pWidget->close();
    }
    {
        BoxSync sync(trackCollectionManager(), config(), nullptr);
        sync.start();
        ASSERT_TRUE(waitForEnd());
        QTest::qWait(100);
    }
    EXPECT_EQ(1, pushed.size());
}

// ---------- CP196 (M3) Clawy's playlists + controller pair (Andy 2026-12-09) ----------

TEST(BoxSyncIncomingTest, NamesVersionsAndFileNames) {
    EXPECT_EQ(QStringLiteral("Incoming/🦞 Warmup"), boxsync::incomingPlaylistName(QStringLiteral("Warmup")));
    EXPECT_EQ(QStringLiteral("Incoming/🦞 Warmup"),
            boxsync::incomingPlaylistName(QStringLiteral("🦞 Warmup")));
    EXPECT_EQ(QStringLiteral("Incoming/🦞 Late-Peak"),
            boxsync::incomingPlaylistName(QStringLiteral("Late/Peak")));
    const auto parsed = boxsync::parseIncomingPlaylists(QJsonObject{{"playlists",
            QJsonArray{QJsonObject{{"id", 3}, {"name", "A"}, {"tracks", QJsonArray{"x.mp3"}}},
                    QJsonObject{{"id", 4}, {"name", ""}},
                    QJsonObject{{"name", "no id"}}}}});
    ASSERT_EQ(1, parsed.size());
    EXPECT_EQ(3, parsed[0].id);
    EXPECT_EQ(QStringList{QStringLiteral("x.mp3")}, parsed[0].relpaths);
    EXPECT_EQ(46, boxsync::controllerVersionOf("x\n console.log(\"using version v46 \");"));
    EXPECT_EQ(-1, boxsync::controllerVersionOf("no version"));
    EXPECT_TRUE(boxsync::isSafeControllerFileName(QStringLiteral("akaiAPC1_CURRENT.midi.xml")));
    EXPECT_TRUE(boxsync::isSafeControllerFileName(QStringLiteral("myController.js")));
    EXPECT_FALSE(boxsync::isSafeControllerFileName(QStringLiteral("../myController.js")));
    EXPECT_FALSE(boxsync::isSafeControllerFileName(QStringLiteral("evil.dll")));
    EXPECT_FALSE(boxsync::isSafeControllerFileName(QStringLiteral(".hidden.js")));
}

TEST(BoxSyncIncomingTest, InstallBacksUpThenWritesThePair) {
    QTemporaryDir tmp;
    QDir dir(tmp.path());
    QFile old(dir.filePath(QStringLiteral("myController.js")));
    ASSERT_TRUE(old.open(QIODevice::WriteOnly));
    old.write("using version v45");
    old.close();
    QString error;
    const QStringList written = boxsync::installControllerFiles(tmp.path(),
            {{QStringLiteral("myController.js"), QByteArrayLiteral("using version v46")},
                    {QStringLiteral("pad.midi.xml"), QByteArrayLiteral("<xml/>")}},
            45,
            QDateTime(QDate(2026, 12, 9), QTime(11, 0)),
            &error);
    ASSERT_EQ(2, written.size()) << error.toStdString();
    EXPECT_TRUE(written[0].endsWith(QStringLiteral("pad.midi.xml"))); // XML first
    QFile now(dir.filePath(QStringLiteral("myController.js")));
    ASSERT_TRUE(now.open(QIODevice::ReadOnly));
    EXPECT_EQ(QByteArrayLiteral("using version v46"), now.readAll());
    QFile backup(dir.filePath(
            QStringLiteral("andy_backup/myController.js.v45-20261209-110000.bak")));
    ASSERT_TRUE(backup.open(QIODevice::ReadOnly));
    EXPECT_EQ(QByteArrayLiteral("using version v45"), backup.readAll());
    // a name the box must never pick
    EXPECT_TRUE(boxsync::installControllerFiles(tmp.path(),
            {{QStringLiteral("../x.js"), QByteArrayLiteral("x")}},
            46,
            QDateTime::currentDateTime(),
            &error)
                        .isEmpty());
}

TEST_F(BoxSyncPushFlowTest, ClawyPlaylistsLandInIncomingAndAResendReplacesThem) {
    QJsonArray tracks{QStringLiteral("2026/a.mp3"),
            QStringLiteral("2026/b.mp3"),
            QStringLiteral("2026/not-here.mp3")};
    qint64 nextId = 7;
    QList<QJsonArray> acks;
    auto handler = [&](const Request& r) -> QPair<int, QJsonObject> {
        if (r.path == QStringLiteral("/api/playlists")) {
            return {200, QJsonObject{{"playlists",
                                 QJsonArray{QJsonObject{{"id", nextId},
                                         {"name", "🦞 Warmup"},
                                         {"tracks", tracks}}}}}};
        }
        if (r.path == QStringLiteral("/api/playlists/delivered")) {
            acks << QJsonDocument::fromJson(r.body).object().value(QStringLiteral("ids")).toArray();
            return {200, QJsonObject{{"delivered", 1}}};
        }
        return defaultAnswer(r);
    };
    FakeBox box(handler);
    writeConfig(box);
    PlaylistDAO& dao = internalCollection()->getPlaylistDAO();
    // one of HIS playlists with the same leaf name: never touched (ours lives in Incoming/)
    const int his = dao.createPlaylist(QStringLiteral("Warmup"));
    dao.appendTracksToPlaylist({m_trackB->getId()}, his);
    {
        BoxSync sync(trackCollectionManager(), config(), nullptr);
        sync.start();
        ASSERT_TRUE(waitForEnd());
        QTest::qWait(100);
    }
    const int ours = dao.getPlaylistIdFromName(QStringLiteral("Incoming/🦞 Warmup"));
    ASSERT_GE(ours, 0);
    EXPECT_EQ((QList<TrackId>{m_trackA->getId(), m_trackB->getId()}),
            dao.getTrackIdsInPlaylistOrder(ours));
    ASSERT_EQ(1, acks.size());
    EXPECT_EQ(QJsonArray{7}, acks[0]);
    // resent with other contents → the same playlist, contents swapped
    const auto topLevels = QApplication::topLevelWidgets();
    for (QWidget* pWidget : topLevels) {
        pWidget->close();
    }
    nextId = 8;
    tracks = QJsonArray{QStringLiteral("2026/b.mp3")};
    {
        BoxSync sync(trackCollectionManager(), config(), nullptr);
        sync.start();
        ASSERT_TRUE(waitForEnd());
        QTest::qWait(100);
    }
    EXPECT_EQ(ours, dao.getPlaylistIdFromName(QStringLiteral("Incoming/🦞 Warmup")));
    EXPECT_EQ(QList<TrackId>{m_trackB->getId()}, dao.getTrackIdsInPlaylistOrder(ours));
    EXPECT_EQ(QList<TrackId>{m_trackB->getId()}, dao.getTrackIdsInPlaylistOrder(his));
    ASSERT_EQ(2, acks.size());
    // locked by Andy → left alone, still reported delivered
    const auto topLevelsNow = QApplication::topLevelWidgets();
    for (QWidget* pWidget : topLevelsNow) {
        pWidget->close();
    }
    dao.setPlaylistLocked(ours, true);
    nextId = 9;
    tracks = QJsonArray{QStringLiteral("2026/a.mp3")};
    {
        BoxSync sync(trackCollectionManager(), config(), nullptr);
        sync.start();
        ASSERT_TRUE(waitForEnd());
        QTest::qWait(100);
    }
    EXPECT_EQ(QList<TrackId>{m_trackB->getId()}, dao.getTrackIdsInPlaylistOrder(ours));
    ASSERT_EQ(3, acks.size());
    EXPECT_EQ(QJsonArray{9}, acks[2]);
}

namespace {

QPair<int, QJsonObject> controllerBox(const Request& r, int version, const QByteArray& js) {
    const QByteArray xml = QByteArrayLiteral("<MixxxControllerPreset/>");
    if (r.path == QStringLiteral("/api/controller")) {
        auto file = [](const QString& name, const QByteArray& data) {
            return QJsonObject{{"name", name},
                    {"size", data.size()},
                    {"sha256",
                            QString::fromLatin1(QCryptographicHash::hash(
                                    data, QCryptographicHash::Sha256)
                                                        .toHex())}};
        };
        return {200, QJsonObject{{"version", version},
                             {"files", QJsonArray{file(QStringLiteral("pad.midi.xml"), xml),
                                               file(QStringLiteral("myController.js"), js)}}}};
    }
    if (r.path == QStringLiteral("/api/controller/myController.js")) {
        return {200, QJsonObject{{"__raw", QString::fromLatin1(js.toBase64())}}};
    }
    if (r.path == QStringLiteral("/api/controller/pad.midi.xml")) {
        return {200, QJsonObject{{"__raw", QString::fromLatin1(xml.toBase64())}}};
    }
    return defaultAnswer(r);
}

} // namespace

TEST_F(BoxSyncPushFlowTest, NewerControllerIsOfferedTickedAndInstalled) {
    const QByteArray js = QByteArrayLiteral("console.log(\"using version v47 \");");
    FakeBox box([&js](const Request& r) { return controllerBox(r, 47, js); });
    writeConfig(box);
    const QDir mappings(userMappingsPath(config()));
    ASSERT_TRUE(QDir().mkpath(mappings.absolutePath()));
    QFile local(mappings.filePath(QStringLiteral("myController.js")));
    ASSERT_TRUE(local.open(QIODevice::WriteOnly));
    local.write("using version v46");
    local.close();
    QStringList reloaded;
    BoxSync sync(trackCollectionManager(), config(), nullptr);
    sync.setControllerReloader([&reloaded](const QStringList& paths) { reloaded = paths; });
    sync.start();
    QPushButton* pLoad = nullptr;
    ASSERT_TRUE(QTest::qWaitFor(
            [&pLoad] {
                pLoad = visibleButton(QStringLiteral("Load"));
                return pLoad != nullptr;
            },
            10000)); // nothing else changed on the box: asked for the controller alone
    QCheckBox* pCheck = nullptr;
    const auto topLevels = QApplication::topLevelWidgets();
    for (QWidget* pTop : topLevels) {
        const auto boxes = pTop->findChildren<QCheckBox*>();
        for (QCheckBox* pBox : boxes) {
            if (pBox->isVisible() && pBox->text().contains(QStringLiteral("controller v47"))) {
                pCheck = pBox;
            }
        }
    }
    ASSERT_NE(nullptr, pCheck);
    EXPECT_TRUE(pCheck->isChecked());
    EXPECT_TRUE(pCheck->text().contains(QStringLiteral("v46")));
    pLoad->click();
    ASSERT_TRUE(waitForEnd());
    QTest::qWait(100);
    QFile now(mappings.filePath(QStringLiteral("myController.js")));
    ASSERT_TRUE(now.open(QIODevice::ReadOnly));
    EXPECT_EQ(js, now.readAll());
    EXPECT_TRUE(QFile::exists(mappings.filePath(QStringLiteral("pad.midi.xml"))));
    EXPECT_EQ(1,
            QDir(mappings.filePath(QStringLiteral("andy_backup")))
                    .entryList({QStringLiteral("myController.js.v46-*.bak")})
                    .size());
    EXPECT_EQ(2, reloaded.size());
}

TEST_F(BoxSyncPushFlowTest, ControllerUntickedOrSameVersionIsLeftAlone) {
    const QByteArray js = QByteArrayLiteral("using version v47");
    FakeBox box([&js](const Request& r) { return controllerBox(r, 47, js); });
    writeConfig(box);
    const QDir mappings(userMappingsPath(config()));
    ASSERT_TRUE(QDir().mkpath(mappings.absolutePath()));
    QFile local(mappings.filePath(QStringLiteral("myController.js")));
    ASSERT_TRUE(local.open(QIODevice::WriteOnly));
    local.write("using version v46");
    local.close();
    int reloads = 0;
    {
        BoxSync sync(trackCollectionManager(), config(), nullptr);
        sync.setControllerReloader([&reloads](const QStringList&) { ++reloads; });
        sync.start();
        QPushButton* pLoad = nullptr;
        ASSERT_TRUE(QTest::qWaitFor(
                [&pLoad] {
                    pLoad = visibleButton(QStringLiteral("Load"));
                    return pLoad != nullptr;
                },
                10000));
        const auto topLevels = QApplication::topLevelWidgets();
        for (QWidget* pTop : topLevels) {
            const auto boxes = pTop->findChildren<QCheckBox*>();
            for (QCheckBox* pBox : boxes) {
                if (pBox->isVisible() && pBox->text().contains(QStringLiteral("controller"))) {
                    pBox->setChecked(false);
                }
            }
        }
        pLoad->click();
        ASSERT_TRUE(waitForEnd());
        QTest::qWait(100);
    }
    EXPECT_EQ(0, reloads);
    EXPECT_FALSE(box.paths().contains(QStringLiteral("/api/controller/myController.js")));
    // same version on both sides: no question at all
    const auto topLevels = QApplication::topLevelWidgets();
    for (QWidget* pWidget : topLevels) {
        pWidget->close();
    }
    ASSERT_TRUE(local.open(QIODevice::WriteOnly | QIODevice::Truncate));
    local.write("using version v47");
    local.close();
    {
        BoxSync sync(trackCollectionManager(), config(), nullptr);
        sync.start();
        ASSERT_TRUE(waitForEnd());
        QTest::qWait(100);
        EXPECT_EQ(nullptr, visibleButton(QStringLiteral("Load")));
    }
}

// ---------- CP226 audit 2026-12-24, box sync ----------

/// The dialog's button with this text, once it is visible.
QPushButton* waitForButton(const QString& text) {
    QPushButton* pFound = nullptr;
    (void)QTest::qWaitFor(
            [&] {
                const auto topLevels = QApplication::topLevelWidgets();
                for (QWidget* pTop : topLevels) {
                    const auto buttons = pTop->findChildren<QPushButton*>();
                    for (QPushButton* pButton : buttons) {
                        if (pButton->isVisible() && pButton->text() == text) {
                            pFound = pButton;
                        }
                    }
                }
                return pFound != nullptr;
            },
            10000);
    return pFound;
}

QString dialogText() {
    QString text;
    const auto topLevels = QApplication::topLevelWidgets();
    for (QWidget* pTop : topLevels) {
        const auto labels = pTop->findChildren<QLabel*>();
        for (QLabel* pLabel : labels) {
            text += pLabel->text() + QChar('\n');
        }
    }
    return text;
}

/// Songs the box offers for download: file ids 70, 71, ... at revs 5, 6, ...
QPair<int, QJsonObject> boxWithNewSongs(const QStringList& relpaths, qint64 size) {
    QJsonArray songs;
    for (int i = 0; i < relpaths.size(); ++i) {
        songs << QJsonObject{{"id", 7 + i},
                {"rev", 5 + i},
                {"comment", "New!"},
                {"files",
                        QJsonArray{QJsonObject{{"id", 70 + i},
                                {"relpath", relpaths.at(i)},
                                {"missing", 0},
                                {"size", size}}}}};
    }
    return {200,
            QJsonObject{{"rev", 4 + relpaths.size()}, {"songs", songs}, {"more", false}}};
}

// 3,1: energy removed on the phone goes away here, any other empty box value does not.
TEST_F(BoxSyncPushFlowTest, EnergyRemovedOnThePhoneGoesAwayHere) {
    for (const TrackPointer& pTrack : {m_trackA, m_trackB}) {
        pTrack->setGrouping(QStringLiteral("77777 high energy"));
        trackCollectionManager()->saveTrack(pTrack);
    }
    FakeBox box([](const Request& r) -> QPair<int, QJsonObject> {
        if (r.path != QStringLiteral("/api/changes")) {
            return defaultAnswer(r);
        }
        const auto song = [](int id, const QString& relpath, const QJsonValue& cleared) {
            return QJsonObject{{"id", id},
                    {"rev", 5},
                    {"comment", QJsonValue()},
                    {"grouping", QJsonValue()},
                    {"cleared", cleared},
                    {"files",
                            QJsonArray{QJsonObject{{"id", id},
                                    {"relpath", relpath},
                                    {"missing", 0},
                                    {"size", 1}}}}};
        };
        return {200,
                QJsonObject{{"rev", 5},
                        {"songs",
                                QJsonArray{song(1, QStringLiteral("2026/a.mp3"), "grouping"),
                                        song(2, QStringLiteral("2026/b.mp3"), QJsonValue())}},
                        {"more", false}}};
    });
    writeConfig(box);
    BoxSync sync(trackCollectionManager(), config(), nullptr);
    sync.start();
    QPushButton* pLoad = waitForButton(QStringLiteral("Load"));
    ASSERT_NE(nullptr, pLoad);
    pLoad->click();
    ASSERT_TRUE(waitForEnd());
    EXPECT_EQ(QString(), m_trackA->getGrouping());
    EXPECT_EQ(QStringLiteral("Fusion!"), m_trackA->getComment()); // not marked: kept
    EXPECT_EQ(QStringLiteral("77777 high energy"), m_trackB->getGrouping());
    EXPECT_EQ(QStringLiteral("Fusion!"), m_trackB->getComment());
}

// 3,2: skip the new songs → the playlist stays queued, and comes complete with them.
TEST_F(BoxSyncPushFlowTest, ClawyPlaylistWaitsForSkippedSongs) {
    QFile source(m_pathA);
    ASSERT_TRUE(source.open(QIODevice::ReadOnly));
    const QByteArray mp3 = source.readAll();
    int acks = 0;
    FakeBox box([&](const Request& r) -> QPair<int, QJsonObject> {
        if (r.path == QStringLiteral("/api/changes")) {
            return boxWithNewSongs({QStringLiteral("2026/new.mp3")}, mp3.size());
        }
        if (r.path == QStringLiteral("/api/file/70")) {
            return {200, QJsonObject{{"__raw", QString::fromLatin1(mp3.toBase64())}}};
        }
        if (r.path == QStringLiteral("/api/playlists")) {
            return {200,
                    QJsonObject{{"playlists",
                            QJsonArray{QJsonObject{{"id", 7},
                                    {"name", "Warmup"},
                                    {"rev", 5},
                                    {"tracks", QJsonArray{"2026/a.mp3", "2026/new.mp3"}}}}}}};
        }
        if (r.path == QStringLiteral("/api/playlists/delivered")) {
            ++acks;
            return {200, QJsonObject{{"delivered", 1}}};
        }
        return defaultAnswer(r);
    });
    writeConfig(box);
    PlaylistDAO& dao = internalCollection()->getPlaylistDAO();
    const QString name = QStringLiteral("Incoming/🦞 Warmup");
    {
        BoxSync sync(trackCollectionManager(), config(), nullptr);
        sync.start();
        QPushButton* pNotNow = waitForButton(QStringLiteral("Not now"));
        ASSERT_NE(nullptr, pNotNow);
        pNotNow->click();
        ASSERT_TRUE(waitForEnd());
        EXPECT_LT(dao.getPlaylistIdFromName(name), 0);
        EXPECT_EQ(0, acks);
        EXPECT_TRUE(dialogText().contains(QStringLiteral("Warmup (1 of 2 songs missing)")))
                << dialogText().toStdString();
    }
    {
        BoxSync sync(trackCollectionManager(), config(), nullptr);
        sync.start();
        QPushButton* pLoad = waitForButton(QStringLiteral("Load"));
        ASSERT_NE(nullptr, pLoad);
        pLoad->click();
        ASSERT_TRUE(waitForEnd());
    }
    const int ours = dao.getPlaylistIdFromName(name);
    ASSERT_GE(ours, 0);
    EXPECT_EQ(2, dao.getTrackIdsInPlaylistOrder(ours).size());
    EXPECT_EQ(1, acks);
}

// 3,2: songs the box got after this sync's list, and an update without any song here.
TEST_F(BoxSyncPushFlowTest, ClawyPlaylistIsNeverEmptiedByAnUpdate) {
    QJsonObject playlist{{"id", 7}, {"name", "Peak"}, {"tracks", QJsonArray{"2026/a.mp3"}}};
    QList<QJsonArray> acks;
    FakeBox box([&](const Request& r) -> QPair<int, QJsonObject> {
        if (r.path == QStringLiteral("/api/playlists")) {
            return {200, QJsonObject{{"playlists", QJsonArray{playlist}}}};
        }
        if (r.path == QStringLiteral("/api/playlists/delivered")) {
            acks << QJsonDocument::fromJson(r.body).object().value(QStringLiteral("ids")).toArray();
            return {200, QJsonObject{{"delivered", 1}}};
        }
        return defaultAnswer(r);
    });
    writeConfig(box);
    PlaylistDAO& dao = internalCollection()->getPlaylistDAO();
    const auto syncOnce = [&] {
        const auto topLevels = QApplication::topLevelWidgets();
        for (QWidget* pWidget : topLevels) {
            pWidget->close();
        }
        BoxSync sync(trackCollectionManager(), config(), nullptr);
        sync.start();
        return waitForEnd();
    };
    ASSERT_TRUE(syncOnce());
    const int ours = dao.getPlaylistIdFromName(QStringLiteral("Incoming/🦞 Peak"));
    ASSERT_GE(ours, 0);
    ASSERT_EQ(1, acks.size());
    // none of the new songs is here
    playlist = QJsonObject{{"id", 8}, {"name", "Peak"}, {"tracks", QJsonArray{"2026/x.mp3"}}};
    ASSERT_TRUE(syncOnce());
    EXPECT_EQ(QList<TrackId>{m_trackA->getId()}, dao.getTrackIdsInPlaylistOrder(ours));
    // one is here, the other reached the box after this sync's list (box rev 1)
    playlist = QJsonObject{{"id", 9},
            {"name", "Peak"},
            {"rev", 2},
            {"tracks", QJsonArray{"2026/b.mp3", "2026/x.mp3"}}};
    ASSERT_TRUE(syncOnce());
    EXPECT_EQ(QList<TrackId>{m_trackA->getId()}, dao.getTrackIdsInPlaylistOrder(ours));
    EXPECT_EQ(1, acks.size());
    // no sync brings the other one any more: left out, the rest arrives
    playlist.insert(QStringLiteral("rev"), 1);
    ASSERT_TRUE(syncOnce());
    EXPECT_EQ(QList<TrackId>{m_trackB->getId()}, dao.getTrackIdsInPlaylistOrder(ours));
    EXPECT_EQ(2, acks.size());
}

// 3,4: a dead connection while songs download.
TEST_F(BoxSyncPushFlowTest, StopDownloadingSkipsTheRestUntilNextSync) {
    FakeBox box([](const Request& r) -> QPair<int, QJsonObject> {
        if (r.path == QStringLiteral("/api/changes")) {
            return boxWithNewSongs({QStringLiteral("2026/new1.mp3"),
                                           QStringLiteral("2026/new2.mp3"),
                                           QStringLiteral("2026/new3.mp3")},
                    1000);
        }
        if (r.path.startsWith(QStringLiteral("/api/file/"))) {
            return {0, QJsonObject()};
        }
        return defaultAnswer(r);
    });
    writeConfig(box);
    BoxSync sync(trackCollectionManager(), config(), nullptr);
    sync.start();
    QPushButton* pLoad = waitForButton(QStringLiteral("Load"));
    ASSERT_NE(nullptr, pLoad);
    pLoad->click();
    ASSERT_TRUE(waitForPath(box, QStringLiteral("/api/file/70")));
    QPushButton* pStop = waitForButton(QStringLiteral("Stop downloading"));
    ASSERT_NE(nullptr, pStop);
    pStop->click();
    ASSERT_TRUE(waitForEnd());
    EXPECT_FALSE(pStop->isVisible());
    EXPECT_FALSE(box.paths().contains(QStringLiteral("/api/file/71")));
    EXPECT_TRUE(box.paths().contains(QStringLiteral("/api/sidefiles"))); // the rest still runs
    EXPECT_EQ(4, savedLastRev()); // all three (revs 5-7) are offered again
    EXPECT_TRUE(QDir(m_root.filePath(QStringLiteral("2026")))
                        .entryList({QStringLiteral("new*")}, QDir::Files)
                        .isEmpty());
}

// 3,5: external drive not plugged in.
TEST_F(BoxSyncPushFlowTest, SyncStopsWhenTheMusicFolderIsMissing) {
    FakeBox box(&defaultAnswer);
    writeConfig(box);
    boxsync::LaptopFileMap known;
    known.insert(QStringLiteral("2026/a.mp3"), boxsync::LaptopFile{1, 2, "Fusion!", ""});
    ASSERT_TRUE(boxsync::writeLaptopFiles(settingsPath(), known));
    const QString away = m_root.path() + QStringLiteral("-away");
    ASSERT_TRUE(QDir().rename(m_root.path(), away));
    BoxSync sync(trackCollectionManager(), config(), nullptr);
    sync.start();
    EXPECT_TRUE(waitForEnd());
    EXPECT_EQ(0, box.hellos());
    EXPECT_TRUE(dialogText().contains(QStringLiteral("external drive"))) << dialogText().toStdString();
    boxsync::LaptopFileMap after;
    ASSERT_TRUE(boxsync::readLaptopFiles(settingsPath(), &after));
    EXPECT_EQ(1, after.size()); // the MP3s it knew are not forgotten
    ASSERT_TRUE(QDir().rename(away, m_root.path()));
}

// 6,6 + 7,3: rating logs and smart playlists travel along, only what the box lacks.
TEST_F(BoxSyncPushFlowTest, RatingLogsAndSmartPlaylistsAreBackedUp) {
    const QDir settings(settingsPath());
    ASSERT_TRUE(settings.mkpath(QStringLiteral("live_sessions")));
    const auto write = [&](const QString& name, const QByteArray& data) {
        QFile file(settings.filePath(name));
        return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
    };
    ASSERT_TRUE(write(QStringLiteral("andys_smart_playlists.ini"), "[A]\nquery=x\n"));
    ASSERT_TRUE(write(QStringLiteral("live_sessions/261201_one.jsonl"), "old\n"));
    ASSERT_TRUE(write(QStringLiteral("live_sessions/261224_two.jsonl"), "new\n"));
    const QString oldSha = QString::fromLatin1(
            QCryptographicHash::hash("old\n", QCryptographicHash::Sha256).toHex());
    FakeBox box([&](const Request& r) -> QPair<int, QJsonObject> {
        if (r.path == QStringLiteral("/api/settings")) {
            return r.method == "GET"
                    ? QPair<int, QJsonObject>{200,
                              QJsonObject{{"files",
                                      QJsonArray{QJsonObject{
                                              {"name", "live_sessions/261201_one.jsonl"},
                                              {"sha256", oldSha}}}}}}
                    : QPair<int, QJsonObject>{200, QJsonObject{{"status", "stored"}}};
        }
        return defaultAnswer(r);
    });
    writeConfig(box);
    BoxSync sync(trackCollectionManager(), config(), nullptr);
    sync.start();
    ASSERT_TRUE(waitForEnd());
    QStringList sent;
    const auto requests = box.requests();
    for (const Request& r : requests) {
        if (r.path == QStringLiteral("/api/settings") && r.method == "PUT") {
            sent << r.query.section(QChar('&'), 0, 0) + QChar(' ') + QString::fromUtf8(r.body);
        }
    }
    EXPECT_EQ((QStringList{QStringLiteral("name=andys_smart_playlists.ini [A]\nquery=x\n"),
                      QStringLiteral("name=live_sessions/261224_two.jsonl new\n")}),
            sent);
}

// ---------- CP232 songs whose audio was replaced on the box ----------

const QByteArray kOldAudio = QByteArrayLiteral(
        "33b8ec644369b32cca04cb4e36ae93f6a5b7ece9fdef9be5fee34cc1b4ad430a"); // artist.mp3
const QByteArray kNewAudio = QByteArrayLiteral(
        "85fd6c3491cd45500395e15e753fa27f9025938f34dc38b99a97bde2c8c7b84a"); // …-vbr.mp3

QString id3TestFile(const QString& name) {
    return MixxxTest::getOrInitTestDir().filePath(QStringLiteral("id3-test-data/") + name);
}

/// The box's own numbers (music-tools/tagdb/tagdb.py audio_hash) for Mixxx's test files.
TEST(BoxSyncReplacedTest, AudioHashIsTheSameAsOnTheBox) {
    const auto hashOf = [](const QString& name) {
        return QString::fromLatin1(boxsync::audioHash(id3TestFile(name)));
    };
    const QString cover = QStringLiteral("cover-test-øé~ł€˚");
    EXPECT_EQ(QString::fromLatin1(kOldAudio), hashOf(QStringLiteral("artist.mp3")));    // ID3v1
    EXPECT_EQ(QString::fromLatin1(kOldAudio), hashOf(QStringLiteral("TOAL_TPE2.mp3"))); // ID3v2
    EXPECT_EQ(QString::fromLatin1(kNewAudio), hashOf(cover + QStringLiteral("-vbr.mp3")));
    EXPECT_EQ(QStringLiteral("c0e3b177bb4f905abc1f2e4cea4705ce4292951a13cdb385197fc1f8b267d81f"),
            hashOf(cover + QStringLiteral(".flac")));
    EXPECT_EQ(QStringLiteral("60ccdbe0cdcdc7a62727fad98874e6bd73ebcff69dfa4c77e61cb9f3837022d0"),
            hashOf(cover + QStringLiteral("-ffmpeg-aac.m4a")));
    EXPECT_TRUE(boxsync::audioHash(QStringLiteral("/nowhere/x.mp3")).isEmpty());

    // an APE block at the end doesn't count either
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("ape.mp3.boxsync-part"));
    ASSERT_TRUE(QFile::copy(id3TestFile(QStringLiteral("empty.mp3")), path));
    QFile file(path);
    ASSERT_TRUE(file.setPermissions(QFile::ReadOwner | QFile::WriteOwner));
    ASSERT_TRUE(file.open(QIODevice::Append));
    file.write(QByteArray("0123456789") + QByteArray("APETAGEX") +
            QByteArray("\xd0\x07\x00\x00", 4) + QByteArray("\x2a\x00\x00\x00", 4) + // 10 + 32
            QByteArray(16, '\0'));
    file.close();
    EXPECT_EQ(kOldAudio, boxsync::audioHash(path, QStringLiteral("mp3")));
}

class BoxSyncReplacedFlowTest : public BoxSyncPushFlowTest {
  protected:
    void SetUp() override {
        BoxSyncPushFlowTest::SetUp();
        // the box's version of song A: other audio, its own tags and gain
        m_newFile = getTestDataDir().filePath(QStringLiteral("new.mp3"));
        mixxxtest::copyFile(id3TestFile(QStringLiteral("cover-test-øé~ł€˚-vbr.mp3")), m_newFile);
        mixxx::TrackMetadata metadata;
        metadata.refTrackInfo().setTitle(QStringLiteral("Title"));
        metadata.refTrackInfo().setComment(QStringLiteral("Fusion!, Box!"));
        metadata.refTrackInfo().setReplayGain(mixxx::ReplayGain(0.5, CSAMPLE(0.9)));
        ASSERT_EQ(mixxx::MetadataSource::ExportResult::Succeeded,
                mixxx::MetadataSourceTagLib(m_newFile, QStringLiteral("mp3"))
                        .exportTrackMetadata(metadata)
                        .first);
        ASSERT_EQ(kNewAudio, boxsync::audioHash(m_newFile));
        QFile file(m_newFile);
        ASSERT_TRUE(file.open(QIODevice::ReadOnly));
        m_newBytes = file.readAll();
        m_served = m_newBytes;
        m_boxFile = QJsonObject{{"id", 70},
                {"relpath", "2026/a.mp3"},
                {"missing", 0},
                {"size", m_newBytes.size()},
                {"audio_hash", QString::fromLatin1(kNewAudio)},
                {"old_hashes", QJsonArray{QString::fromLatin1(kOldAudio)}},
                {"seconds", 0.1},
                {"samplerate", 44100}};
    }

    /// The real rule of the box: only songs newer than what this computer has.
    FakeBox::Handler handler() {
        return [this](const Request& r) -> QPair<int, QJsonObject> {
            if (r.path == QStringLiteral("/api/changes")) {
                const qint64 since =
                        QUrlQuery(r.query).queryItemValue(QStringLiteral("since")).toLongLong();
                QJsonArray songs;
                if (since < m_rev) {
                    songs << QJsonObject{{"id", 7},
                            {"rev", m_rev},
                            {"artist", "Artist A"},
                            {"title", "Title A"},
                            {"comment", "Fusion!"},
                            {"files", QJsonArray{m_boxFile}}};
                }
                return {200, QJsonObject{{"rev", m_rev}, {"songs", songs}, {"more", false}}};
            }
            if (r.path == QStringLiteral("/api/file/70")) {
                return {200, QJsonObject{{"__raw", QString::fromLatin1(m_served.toBase64())}}};
            }
            return defaultAnswer(r);
        };
    }

    /// One sync, answering the replace question with `button`. Empty = there must be none.
    void syncAndAnswer(const QString& button, const TrackPointerList& onDecks = {}) {
        BoxSync sync(trackCollectionManager(), config(), nullptr);
        sync.setLoadedTracksProvider([onDecks] { return onDecks; });
        sync.start();
        if (!button.isEmpty()) {
            QPushButton* pButton = waitForButton(button);
            ASSERT_NE(nullptr, pButton);
            EXPECT_TRUE(boxAudioAt(m_pathA) == kOldAudio); // nothing before his answer
            m_question = dialogText();
            const auto topLevels = QApplication::topLevelWidgets();
            for (QWidget* pTop : topLevels) {
                const auto lists = pTop->findChildren<QPlainTextEdit*>();
                for (QPlainTextEdit* pList : lists) {
                    EXPECT_TRUE(pList->isVisible());
                    m_question += pList->toPlainText();
                }
            }
            pButton->click();
        }
        ASSERT_TRUE(waitForEnd());
        EXPECT_EQ(nullptr, visibleButton(QStringLiteral("Replace")));
        m_summary = dialogText();
        EXPECT_TRUE(QDir(m_root.filePath(QStringLiteral("2026")))
                            .entryList({QStringLiteral("*.boxsync-*")}, QDir::Files)
                            .isEmpty());
    }

    static QByteArray boxAudioAt(const QString& path) {
        return boxsync::audioHash(path);
    }

    QString m_newFile;
    QByteArray m_newBytes;
    QByteArray m_served; // what /api/file answers
    QJsonObject m_boxFile;
    qint64 m_rev = 5;
    QString m_question;
    QString m_summary;
};

// Andy: Mixxx offers the new version when a song's audio was replaced on the box, and swaps
// it only after his yes. Hotcues, loops, beat grid, playlists and play count stay; waveform
// and gain are new.
TEST_F(BoxSyncReplacedFlowTest, ReplaceSwapsTheAudioAndKeepsHisWork) {
    const auto pBeats = mixxx::Beats::fromConstTempo(
            m_trackA->getSampleRate(), mixxx::audio::FramePos(100), mixxx::Bpm(93));
    ASSERT_TRUE(m_trackA->trySetBeats(pBeats));
    m_trackA->createAndAddCue(mixxx::CueType::HotCue,
            2,
            mixxx::audio::FramePos(1000),
            mixxx::audio::kInvalidFramePos);
    m_trackA->createAndAddCue(mixxx::CueType::Loop,
            3,
            mixxx::audio::FramePos(2000),
            mixxx::audio::FramePos(3000));
    m_trackA->setReplayGain(mixxx::ReplayGain(2.0, CSAMPLE(0.5)));
    m_trackA->setPlayCounter(PlayCounter(4));
    trackCollectionManager()->saveTrack(m_trackA);
    const TrackId id = m_trackA->getId();
    PlaylistDAO& playlists = internalCollection()->getPlaylistDAO();
    const int playlist = playlists.createPlaylist(QStringLiteral("Set"));
    ASSERT_TRUE(playlists.appendTrackToPlaylist(id, playlist));
    AnalysisDao& analyses = internalCollection()->getAnalysisDAO();
    AnalysisDao::AnalysisInfo waveform;
    waveform.trackId = id;
    waveform.type = AnalysisDao::TYPE_WAVEFORM;
    waveform.data = QByteArray("old waveform");
    ASSERT_TRUE(analyses.saveAnalysis(&waveform));
    const QSqlDatabase db = internalCollection()->database();
    ASSERT_TRUE(mixxx::stempair::ensureOffsetTable(db));
    ASSERT_TRUE(mixxx::stempair::storeOffset(db, m_trackB->getId(), id, 0.02, 0.9));

    FakeBox box(handler());
    writeConfig(box);
    writeFileTags(m_pathA, QStringLiteral("Fusion!"), QString());
    syncAndAnswer(QStringLiteral("Replace"));

    EXPECT_TRUE(m_question.contains(QStringLiteral("Artist A - Title A"))) << m_question.toStdString();
    EXPECT_FALSE(m_question.contains(QStringLiteral("cues may be off")));
    EXPECT_TRUE(m_summary.contains(QStringLiteral("1 song(s) replaced"))) << m_summary.toStdString();
    QFile file(m_pathA);
    ASSERT_TRUE(file.open(QIODevice::ReadOnly));
    EXPECT_TRUE(m_newBytes == file.readAll());
    EXPECT_EQ(5, savedLastRev());
    // his work, read back from the database
    m_trackA.reset();
    const TrackPointer pTrack = trackCollectionManager()->getTrackById(id);
    ASSERT_TRUE(pTrack);
    EXPECT_EQ(m_pathA, pTrack->getLocation());
    const CuePointer pHotcue = pTrack->findHotcueByIndex(2);
    ASSERT_TRUE(pHotcue);
    EXPECT_EQ(mixxx::audio::FramePos(1000), pHotcue->getPosition());
    const CuePointer pLoop = pTrack->findHotcueByIndex(3);
    ASSERT_TRUE(pLoop);
    EXPECT_EQ(mixxx::audio::FramePos(3000), pLoop->getEndPosition());
    ASSERT_TRUE(pTrack->getBeats());
    EXPECT_EQ(pBeats->toByteArray(), pTrack->getBeats()->toByteArray());
    EXPECT_EQ(4, pTrack->getTimesPlayed());
    EXPECT_EQ(QStringLiteral("Fusion!"), pTrack->getComment());
    EXPECT_TRUE(playlists.isTrackInPlaylist(id, playlist));
    // what belongs to the old audio is gone
    EXPECT_NEAR(0.5, pTrack->getReplayGain().getRatio(), 0.001);
    EXPECT_TRUE(analyses.getAnalysesForTrack(id).isEmpty());
    EXPECT_FALSE(mixxx::stempair::cachedOffset(db, m_trackB->getId(), id).has_value());

    // next sync: nothing to replace, and the new file's tags are not taken for his edits
    m_rev = 6;
    syncAndAnswer(QString());
    EXPECT_FALSE(box.paths().contains(QStringLiteral("/api/edits")));
    EXPECT_EQ(1, box.paths().count(QStringLiteral("/api/file/70")));
}

// Andy: his no is remembered and not asked again for that version.
TEST_F(BoxSyncReplacedFlowTest, KeepMineIsRememberedForThatVersion) {
    FakeBox box(handler());
    writeConfig(box);
    syncAndAnswer(QStringLiteral("Keep mine"));
    EXPECT_TRUE(m_summary.contains(QStringLiteral("keep your version")));
    EXPECT_EQ(5, savedLastRev());
    m_rev = 6; // e.g. a tag of the song changed on the box
    syncAndAnswer(QString());
    EXPECT_EQ(kOldAudio, boxAudioAt(m_pathA));
    EXPECT_FALSE(box.paths().contains(QStringLiteral("/api/file/70")));
    // yet another version on the box: asked again
    m_rev = 7;
    m_boxFile.insert(QStringLiteral("audio_hash"), QString(64, QChar('a')));
    syncAndAnswer(QStringLiteral("Keep mine"));
}

TEST_F(BoxSyncReplacedFlowTest, NotNowAsksAgainNextSync) {
    FakeBox box(handler());
    writeConfig(box);
    syncAndAnswer(QStringLiteral("Not now"));
    EXPECT_EQ(kOldAudio, boxAudioAt(m_pathA));
    EXPECT_EQ(4, savedLastRev());
    syncAndAnswer(QStringLiteral("Replace"));
    EXPECT_EQ(kNewAudio, boxAudioAt(m_pathA));
}

// Never under a song he has loaded.
TEST_F(BoxSyncReplacedFlowTest, SongOnADeckIsLeftAloneUntilNextSync) {
    FakeBox box(handler());
    writeConfig(box);
    syncAndAnswer(QStringLiteral("Replace"), {m_trackA});
    EXPECT_EQ(kOldAudio, boxAudioAt(m_pathA));
    EXPECT_TRUE(m_summary.contains(QStringLiteral("on a deck"))) << m_summary.toStdString();
    EXPECT_FALSE(box.paths().contains(QStringLiteral("/api/file/70")));
    EXPECT_EQ(4, savedLastRev());
    syncAndAnswer(QStringLiteral("Replace"));
    EXPECT_EQ(kNewAudio, boxAudioAt(m_pathA));
}

// A failed or cut-off download leaves the old file as it is.
TEST_F(BoxSyncReplacedFlowTest, BrokenDownloadLeavesTheOldFile) {
    m_trackA->setReplayGain(mixxx::ReplayGain(2.0, CSAMPLE(0.5)));
    trackCollectionManager()->saveTrack(m_trackA);
    FakeBox box(handler());
    writeConfig(box);
    m_served = m_newBytes.left(m_newBytes.size() / 2);
    syncAndAnswer(QStringLiteral("Replace"));
    EXPECT_EQ(kOldAudio, boxAudioAt(m_pathA));
    EXPECT_TRUE(m_summary.contains(QStringLiteral("could NOT be replaced"))) << m_summary.toStdString();
    EXPECT_NEAR(2.0, m_trackA->getReplayGain().getRatio(), 0.001);
    EXPECT_EQ(4, savedLastRev());
    m_served = m_newBytes;
    syncAndAnswer(QStringLiteral("Replace"));
    EXPECT_EQ(kNewAudio, boxAudioAt(m_pathA));
}

// Another length: the question says so. Another sample rate: every cue would be off.
TEST_F(BoxSyncReplacedFlowTest, OtherLengthIsSaidOtherSampleRateIsNotOffered) {
    FakeBox box(handler());
    writeConfig(box);
    m_boxFile.insert(QStringLiteral("seconds"), 2.6);
    syncAndAnswer(QStringLiteral("Not now"));
    EXPECT_TRUE(m_question.contains(QStringLiteral("2.5 s longer, cues may be off")))
            << m_question.toStdString();
    m_boxFile.insert(QStringLiteral("samplerate"), 48000);
    syncAndAnswer(QString());
    EXPECT_TRUE(m_summary.contains(QStringLiteral("another sample rate"))) << m_summary.toStdString();
    EXPECT_EQ(kOldAudio, boxAudioAt(m_pathA));
    EXPECT_EQ(5, savedLastRev());
}

// Audio here that the box never had is his own: no question. Same with an older box server.
TEST_F(BoxSyncReplacedFlowTest, OnlyAnEarlierBoxVersionIsOffered) {
    FakeBox box(handler());
    writeConfig(box);
    m_boxFile.insert(QStringLiteral("old_hashes"), QJsonArray{QString(64, QChar('b'))});
    syncAndAnswer(QString());
    m_rev = 6;
    m_boxFile.remove(QStringLiteral("old_hashes"));
    BoxSync sync(trackCollectionManager(), config(), nullptr);
    sync.start();
    QPushButton* pLoad = waitForButton(QStringLiteral("Load")); // = an ordinary change
    ASSERT_NE(nullptr, pLoad);
    pLoad->click();
    ASSERT_TRUE(waitForEnd());
    EXPECT_EQ(kOldAudio, boxAudioAt(m_pathA));
    EXPECT_FALSE(box.paths().contains(QStringLiteral("/api/file/70")));
}

// Mixxx closed between the two renames: the old file comes back.
TEST_F(BoxSyncReplacedFlowTest, InterruptedSwapPutsTheOldFileBack) {
    const QString aside = m_pathA + QStringLiteral(".boxsync-old");
    ASSERT_TRUE(QFile::rename(m_pathA, aside));
    boxsync::recoverOldFile(m_pathA);
    EXPECT_EQ(kOldAudio, boxAudioAt(m_pathA));
    EXPECT_FALSE(QFile::exists(aside));
}

} // namespace

namespace {

/// 2026/a.stem.m4a is only on the external drive.
class BoxSyncDriveStemTest : public BoxSyncPushFlowTest {
  protected:
    void SetUp() override {
        BoxSyncPushFlowTest::SetUp();
        m_drive = QDir(getTestDataDir().filePath(QStringLiteral("E")));
        ASSERT_TRUE(QDir().mkpath(m_drive.filePath(QStringLiteral("2026"))));
        m_onDrive = m_drive.filePath(QStringLiteral("2026/a.stem.m4a"));
        m_onLaptop = m_root.filePath(QStringLiteral("2026/a.stem.m4a"));
        mixxxtest::copyFile(getTestDir().filePath(QStringLiteral(
                                    "stems/sin_AAC_256kbps_VBR.stem.mp4")),
                m_onDrive);
        m_pStem = getOrAddTrackByLocation(m_onDrive);
        ASSERT_TRUE(m_pStem);
        m_stem = m_pStem->getId();
        m_pStem->trySetBpm(100);
        trackCollectionManager()->saveTrack(m_pStem);
        plugIn();
    }

    void plugIn() {
        mixxx::drivestems::resolve(dbConnection(),
                mixxx::drivestems::readDrive({m_root.path()}, m_drive.path()));
    }

    void unplug() {
        m_pStem.reset();
        ASSERT_TRUE(QFile::rename(m_onDrive, m_onDrive + QStringLiteral(".away")));
        mixxx::drivestems::resolve(dbConnection(), mixxx::drivestems::Drive{});
    }

    QPair<int, QJsonObject> answer(const Request& r) {
        if (r.path == QStringLiteral("/api/edits")) {
            const QJsonArray edits =
                    QJsonDocument::fromJson(r.body).object().value(QStringLiteral("edits")).toArray();
            QJsonArray results;
            for (const auto& edit : edits) {
                m_pushed.append(edit.toObject());
                results.append(QJsonObject{{"id", edit.toObject().value(QStringLiteral("id"))},
                        {"status", "confirmed"},
                        {"comment", "Confirmed!"},
                        {"grouping", ""}});
            }
            return {200, QJsonObject{{"rev", 2}, {"results", results}}};
        }
        if (r.path == QStringLiteral("/api/markers")) {
            return {200,
                    QJsonObject{{"markers",
                            QJsonObject{{"2026/a.stem.m4a",
                                    QJsonArray{QJsonObject{
                                            {"kind", "chorus"}, {"sec", 0.5}}}}}}}};
        }
        if (r.path == QStringLiteral("/api/changes")) {
            const QJsonObject song{{"id", 7},
                    {"rev", 5},
                    {"comment", "Box!"},
                    {"files",
                            QJsonArray{QJsonObject{{"id", 70},
                                    {"relpath", "2026/a.stem.m4a"},
                                    {"missing", 0},
                                    {"size", 1}}}}};
            return {200, QJsonObject{{"rev", 5}, {"songs", QJsonArray{song}}, {"more", false}}};
        }
        return defaultAnswer(r);
    }

    /// Ctrl+B, "load" when it asks. The text of the question about new songs.
    QString sync() {
        QString files;
        TearDown(); // windows of an earlier one
        BoxSync sync(trackCollectionManager(), config(), nullptr);
        sync.start();
        QPushButton* pLoad = nullptr;
        EXPECT_TRUE(QTest::qWaitFor(
                [&pLoad] {
                    pLoad = visibleButton(QStringLiteral("Load"));
                    return pLoad || visibleButton(QStringLiteral("OK")) ||
                            visibleButton(QStringLiteral("Close"));
                },
                10000));
        if (pLoad) {
            const auto topLevels = QApplication::topLevelWidgets();
            for (QWidget* pTop : topLevels) {
                const auto boxes = pTop->findChildren<QCheckBox*>();
                for (QCheckBox* pBox : boxes) {
                    if (pBox->text().startsWith(QStringLiteral("New songs"))) {
                        files = pBox->text();
                    }
                }
            }
            pLoad->click();
        }
        EXPECT_TRUE(waitForEnd());
        QTest::qWait(100);
        return files;
    }

    QDir m_drive;
    QString m_onDrive;
    QString m_onLaptop;
    TrackPointer m_pStem;
    TrackId m_stem;
    QList<QJsonObject> m_pushed;
};

} // namespace

// ANDY'S WISH (plan of 2026-12-09, built 2026-12-27): Ctrl+B treats a stem on the
// external drive like one on the laptop: same tags, markers and BPM, and it isn't
// downloaded to the laptop again.
TEST_F(BoxSyncDriveStemTest, StemOnTheDriveSyncsLikeOneOnTheLaptop) {
    FakeBox box([this](const Request& r) { return answer(r); });
    writeConfig(box);
    const QString question = sync();
    EXPECT_TRUE(question.contains(QStringLiteral("0 file(s)"))) << question.toStdString();
    EXPECT_FALSE(box.paths().contains(QStringLiteral("/api/file/70")));
    EXPECT_FALSE(QFile::exists(m_onLaptop));
    EXPECT_EQ(QStringLiteral("Box!"), m_pStem->getComment());
    EXPECT_TRUE(m_pStem->findHotcueByIndex(8)); // the chorus

    // His BPM goes to the box under the path the box knows.
    EXPECT_TRUE(m_pushed.isEmpty());
    m_pStem->trySetBpm(97);
    trackCollectionManager()->saveTrack(m_pStem);
    sync();
    ASSERT_EQ(1, m_pushed.size());
    EXPECT_EQ(QStringLiteral("2026/a.stem.m4a"),
            m_pushed[0].value(QStringLiteral("relpath")).toString());
    EXPECT_NEAR(97, m_pushed[0].value(QStringLiteral("bpm")).toDouble(), 0.001);
    EXPECT_EQ(QStringLiteral("high"), m_pushed[0].value(QStringLiteral("bpm_conf")).toString());

    // Copied to the laptop: still the same song, nothing to send.
    ASSERT_TRUE(QFile::copy(m_onDrive, m_onLaptop));
    m_pStem.reset();
    plugIn();
    sync();
    EXPECT_EQ(1, m_pushed.size());
}

// The drive is away: the box has the stem, he has it too, just not here.
TEST_F(BoxSyncDriveStemTest, HiddenStemIsNotDownloadedAndKeepsItsTagsUpToDate) {
    FakeBox box([this](const Request& r) { return answer(r); });
    writeConfig(box);
    m_pStem->trySetBpm(97);
    trackCollectionManager()->saveTrack(m_pStem);
    unplug();
    const QString question = sync();
    EXPECT_TRUE(question.contains(QStringLiteral("0 file(s)"))) << question.toStdString();
    EXPECT_FALSE(box.paths().contains(QStringLiteral("/api/file/70")));
    EXPECT_FALSE(QFile::exists(m_onLaptop));
    ASSERT_TRUE(QFile::rename(m_onDrive + QStringLiteral(".away"), m_onDrive));
    plugIn();
    m_pStem = trackCollectionManager()->getTrackById(m_stem);
    ASSERT_TRUE(m_pStem);
    EXPECT_EQ(QStringLiteral("Box!"), m_pStem->getComment());
    // Coming back is no edit: nothing goes to the box.
    sync();
    EXPECT_TRUE(m_pushed.isEmpty());
}

// A stem that was made for the drive, the box has never seen it: the first analysis
// must not wait in the outbox for good.
TEST_F(BoxSyncDriveStemTest, FirstAnalysisOfADriveStemIsNotSent) {
    FakeBox box([](const Request& r) { return defaultAnswer(r); });
    writeConfig(box);
    m_pStem->trySetBeats(nullptr);
    trackCollectionManager()->saveTrack(m_pStem);
    sync();
    m_pStem->trySetBpm(100);
    trackCollectionManager()->saveTrack(m_pStem);
    sync();
    EXPECT_FALSE(box.paths().contains(QStringLiteral("/api/edits")));
    EXPECT_TRUE(outboxIds().isEmpty());
}

namespace {

/// Song A was moved on the box from 2026/a.mp3 to stems/NUO/a2.mp3.
class BoxSyncMovedFlowTest : public BoxSyncPushFlowTest {
  protected:
    void SetUp() override {
        BoxSyncPushFlowTest::SetUp();
        m_newPath = m_root.filePath(QStringLiteral("stems/NUO/a2.mp3"));
        m_id = m_trackA->getId();
        m_trackA->trySetBpm(97);
        m_trackA->createAndAddCue(mixxx::CueType::HotCue,
                2,
                mixxx::audio::FramePos(1000),
                mixxx::audio::kInvalidFramePos);
        trackCollectionManager()->saveTrack(m_trackA);
        m_trackA.reset();
        m_trackB.reset();
        PlaylistDAO& playlists = internalCollection()->getPlaylistDAO();
        m_playlist = playlists.createPlaylist(QStringLiteral("Set"));
        m_history = playlists.createPlaylist(QStringLiteral("History"), PlaylistDAO::PLHT_SET_LOG);
        ASSERT_TRUE(playlists.appendTrackToPlaylist(m_id, m_playlist));
        ASSERT_TRUE(playlists.appendTrackToPlaylist(m_id, m_history));
        m_boxFile = QJsonObject{{"id", 70},
                {"relpath", "stems/NUO/a2.mp3"},
                {"old_paths", QJsonArray{"older/a.mp3", "2026/a.mp3"}},
                {"missing", 0},
                {"rev", 9},
                {"size", QFileInfo(m_pathA).size()},
                {"audio_hash", QString::fromLatin1(kOldAudio)},
                {"old_hashes", QJsonArray()}};
    }

    FakeBox::Handler handler() {
        return [this](const Request& r) -> QPair<int, QJsonObject> {
            if (r.path == QStringLiteral("/api/changes")) {
                const qint64 since =
                        QUrlQuery(r.query).queryItemValue(QStringLiteral("since")).toLongLong();
                QJsonArray songs;
                if (since < m_rev) {
                    // the song itself is older, only its file row changed
                    songs << QJsonObject{{"id", 7},
                            {"rev", 3},
                            {"artist", "Artist A"},
                            {"title", "Title A"},
                            {"comment", m_boxComment},
                            {"files", QJsonArray{m_boxFile}}};
                }
                return {200,
                        QJsonObject{{"rev", m_rev},
                                {"songs", songs},
                                {"files", QJsonArray{QJsonObject{{"song_id", 7}}}},
                                {"more", false}}};
            }
            if (r.path == QStringLiteral("/api/missing")) {
                m_askedForUpload = r.body;
                return defaultAnswer(r);
            }
            if (r.path == QStringLiteral("/api/edits")) {
                const QJsonArray edits = QJsonDocument::fromJson(r.body)
                                                 .object()
                                                 .value(QStringLiteral("edits"))
                                                 .toArray();
                QJsonArray results;
                for (const auto& edit : edits) {
                    m_pushed.append(edit.toObject());
                    results.append(QJsonObject{{"id", edit.toObject().value(QStringLiteral("id"))},
                            {"status", "failed"},
                            {"error", "not now"}});
                }
                return {200, QJsonObject{{"rev", m_rev}, {"results", results}}};
            }
            return defaultAnswer(r);
        };
    }

    static QCheckBox* movedBox() {
        const auto topLevels = QApplication::topLevelWidgets();
        for (QWidget* pTop : topLevels) {
            const auto boxes = pTop->findChildren<QCheckBox*>();
            for (QCheckBox* pBox : boxes) {
                if (pBox->isVisible() && pBox->text().startsWith(QStringLiteral("Moved on"))) {
                    return pBox;
                }
            }
        }
        return nullptr;
    }

    /// One Ctrl+B. `button` = his answer, empty = there must be no question.
    void syncAndAnswer(const QString& button, bool tickMoves = true) {
        TearDown(); // windows of an earlier one
        BoxSync sync(trackCollectionManager(), config(), nullptr);
        sync.setLoadedTracksProvider([this] { return m_onDecks; });
        m_filesMovedHere = 0;
        QObject::connect(&sync, &BoxSync::filesMovedHere, &sync, [this] { ++m_filesMovedHere; });
        sync.start();
        m_question.clear();
        if (!button.isEmpty()) {
            QPushButton* pButton = nullptr;
            ASSERT_TRUE(QTest::qWaitFor(
                    [&] {
                        pButton = visibleButton(button);
                        return pButton != nullptr;
                    },
                    10000));
            if (QCheckBox* pBox = movedBox()) {
                EXPECT_TRUE(pBox->isChecked());
                m_question = pBox->text();
                pBox->setChecked(tickMoves);
            }
            pButton->click();
        }
        ASSERT_TRUE(waitForEnd());
        m_summary.clear();
        const auto topLevels = QApplication::topLevelWidgets();
        for (QWidget* pTop : topLevels) {
            const auto labels = pTop->findChildren<QLabel*>();
            for (QLabel* pLabel : labels) {
                m_summary += pLabel->text() + QChar('\n');
            }
        }
    }

    QString value(const QString& sql) {
        QSqlQuery query(dbConnection());
        EXPECT_TRUE(query.exec(sql)) << qPrintable(sql);
        return query.next() ? query.value(0).toString() : QString();
    }
    QString locationOf(TrackId id) {
        return value(QStringLiteral(
                "SELECT location || '|' || directory || '|' || filename || '|' || fs_deleted "
                "FROM track_locations WHERE id = (SELECT location FROM library WHERE id = %1)")
                        .arg(id.toString()));
    }
    QString placed(const QString& path) {
        const QFileInfo info(path);
        return path + QChar('|') + info.absolutePath() + QChar('|') + info.fileName() +
                QStringLiteral("|0");
    }

    /// Everything he has on the song is still there, on the same track.
    void expectHisWork() {
        const TrackPointer pTrack = trackCollectionManager()->getTrackById(m_id);
        ASSERT_TRUE(pTrack);
        EXPECT_TRUE(pTrack->findHotcueByIndex(2));
        EXPECT_NEAR(97, pTrack->getBpm(), 0.001);
        PlaylistDAO& playlists = internalCollection()->getPlaylistDAO();
        EXPECT_TRUE(playlists.isTrackInPlaylist(m_id, m_playlist));
        EXPECT_TRUE(playlists.isTrackInPlaylist(m_id, m_history));
    }

    TrackPointerList m_onDecks;
    QString m_newPath;
    TrackId m_id;
    int m_playlist = -1;
    int m_history = -1;
    qint64 m_rev = 9;
    QString m_boxComment = QStringLiteral("Fusion!");
    QJsonObject m_boxFile;
    QByteArray m_askedForUpload;
    QList<QJsonObject> m_pushed;
    int m_filesMovedHere = 0; // CP249: tells the external drive
    QString m_question;
    QString m_summary;
};

} // namespace

// ANDY'S WISH: "if you move something on the box, then Ctrl+B would sync that too." The
// file is moved, not loaded again, and stays the same track with everything on it.
TEST_F(BoxSyncMovedFlowTest, FileMovedOnTheBoxIsMovedHere) {
    m_rev = 1;
    FakeBox box([this](const Request& r) -> QPair<int, QJsonObject> {
        return m_rev == 1 ? defaultAnswer(r) : handler()(r);
    });
    writeConfig(box);
    syncAndAnswer(QString()); // BPM / key and the laptop's MP3 tags are remembered by path
    const QString tracks = value(QStringLiteral("SELECT count(*) FROM library"));

    m_rev = 9;
    syncAndAnswer(QStringLiteral("Load"));
    EXPECT_TRUE(m_question.contains(QStringLiteral("1 file(s)"))) << m_question.toStdString();
    EXPECT_TRUE(m_summary.contains(QStringLiteral("1 file(s) moved like on the box")))
            << m_summary.toStdString();
    EXPECT_FALSE(QFile::exists(m_pathA));
    EXPECT_EQ(kOldAudio, boxsync::audioHash(m_newPath));
    EXPECT_FALSE(box.paths().contains(QStringLiteral("/api/file/70")));
    EXPECT_EQ(placed(m_newPath), locationOf(m_id));
    EXPECT_EQ(tracks, value(QStringLiteral("SELECT count(*) FROM library")));
    expectHisWork();
    EXPECT_EQ(9, savedLastRev());
    EXPECT_EQ(1, m_filesMovedHere);

    // Next time: no question, and it doesn't count as a new song with a new BPM or new tags.
    syncAndAnswer(QString());
    EXPECT_FALSE(box.paths().contains(QStringLiteral("/api/edits")));
    boxsync::LaptopFileMap files;
    ASSERT_TRUE(boxsync::readLaptopFiles(settingsPath(), &files));
    EXPECT_TRUE(files.contains(QStringLiteral("stems/NUO/a2.mp3")));
    EXPECT_FALSE(files.contains(QStringLiteral("2026/a.mp3")));
}

// Ctrl+B again while the files are being moved only shows the window, it doesn't start a
// second sync in the middle.
TEST_F(BoxSyncMovedFlowTest, SyncAgainWhileMovingStartsNoSecondOne) {
    FakeBox box(handler());
    writeConfig(box);
    BoxSync sync(trackCollectionManager(), config(), nullptr);
    sync.start();
    QPushButton* pLoad = nullptr;
    ASSERT_TRUE(QTest::qWaitFor(
            [&] {
                pLoad = visibleButton(QStringLiteral("Load"));
                return pLoad != nullptr;
            },
            10000));
    ASSERT_TRUE(movedBox());
    pLoad->click(); // the first file is moved in the next round of the event loop
    ASSERT_TRUE(QFile::exists(m_pathA));
    sync.start();
    ASSERT_TRUE(waitForEnd());
    EXPECT_EQ(1, box.paths().count(QStringLiteral("/api/info")));
    EXPECT_FALSE(QFile::exists(m_pathA));
    EXPECT_EQ(placed(m_newPath), locationOf(m_id));
    expectHisWork();
}

// Andy: no = asked again next time. Until then the song works as before.
TEST_F(BoxSyncMovedFlowTest, NoLeavesTheFileAndAsksAgain) {
    FakeBox box(handler());
    writeConfig(box);
    m_boxComment = QStringLiteral("Box!");
    syncAndAnswer(QStringLiteral("Load"), false);
    EXPECT_TRUE(QFile::exists(m_pathA));
    EXPECT_FALSE(QFile::exists(m_newPath));
    EXPECT_EQ(placed(m_pathA), locationOf(m_id));
    // its tags arrive, and it is neither loaded from the box nor offered as a new song
    EXPECT_EQ(QStringLiteral("Box!"), trackCollectionManager()->getTrackById(m_id)->getComment());
    EXPECT_FALSE(box.paths().contains(QStringLiteral("/api/file/70")));
    EXPECT_TRUE(m_askedForUpload.contains("2026/b.mp3"));
    EXPECT_FALSE(m_askedForUpload.contains("2026/a.mp3"));
    EXPECT_EQ(8, savedLastRev());

    syncAndAnswer(QStringLiteral("Not now"));
    EXPECT_FALSE(m_question.isEmpty());
    EXPECT_TRUE(QFile::exists(m_pathA));

    syncAndAnswer(QStringLiteral("Load"));
    EXPECT_FALSE(m_question.isEmpty());
    EXPECT_EQ(placed(m_newPath), locationOf(m_id));
    expectHisWork();
}

// The box writes tags into its MP3s, so the size differs: the audio decides.
TEST_F(BoxSyncMovedFlowTest, OnlyTheSameSongIsMoved) {
    FakeBox box(handler());
    writeConfig(box);
    m_boxFile[QStringLiteral("size")] = 12345;
    m_boxFile[QStringLiteral("audio_hash")] = QString::fromLatin1(kNewAudio);
    syncAndAnswer(QStringLiteral("Load")); // another song that had this path once
    EXPECT_TRUE(m_question.isEmpty());
    EXPECT_TRUE(QFile::exists(m_pathA));
    EXPECT_TRUE(box.paths().contains(QStringLiteral("/api/file/70"))); // a new song

    m_boxFile[QStringLiteral("audio_hash")] = QString::fromLatin1(kOldAudio);
    syncAndAnswer(QStringLiteral("Load"));
    EXPECT_FALSE(m_question.isEmpty());
    EXPECT_EQ(placed(m_newPath), locationOf(m_id));
}

// A song on a deck has its file open: next time.
TEST_F(BoxSyncMovedFlowTest, SongOnADeckIsMovedNextTime) {
    FakeBox box(handler());
    writeConfig(box);
    m_onDecks = {trackCollectionManager()->getTrackById(m_id)};
    syncAndAnswer(QStringLiteral("Load"));
    EXPECT_TRUE(m_summary.contains(QStringLiteral("in use"))) << m_summary.toStdString();
    EXPECT_TRUE(QFile::exists(m_pathA));
    EXPECT_EQ(8, savedLastRev());
    m_onDecks.clear();
    syncAndAnswer(QStringLiteral("Load"));
    EXPECT_EQ(placed(m_newPath), locationOf(m_id));
    expectHisWork();
}

// The song that is just selected in the library is in Mixxx' memory too, but not in use:
// it moves with the others.
TEST_F(BoxSyncMovedFlowTest, SelectedSongMovesWithTheOthers) {
    FakeBox box(handler());
    writeConfig(box);
    TrackPointer pSelected = trackCollectionManager()->getTrackById(m_id);
    syncAndAnswer(QStringLiteral("Load"));
    EXPECT_FALSE(m_summary.contains(QStringLiteral("in use"))) << m_summary.toStdString();
    EXPECT_EQ(9, savedLastRev());
    EXPECT_EQ(m_newPath, pSelected->getLocation());
    pSelected->setComment(QStringLiteral("Later!"));
    pSelected.reset(); // saved now
    EXPECT_EQ(placed(m_newPath), locationOf(m_id));
    EXPECT_EQ(QStringLiteral("Later!"),
            trackCollectionManager()->getTrackById(m_id)->getComment());
    expectHisWork();
}

// ANDY'S WISH (2026-12-24): Clawy's playlists arrive complete. A song that was moved on the
// box and isn't here at the new place yet (he said no, or it is on a deck) is still here.
TEST_F(BoxSyncMovedFlowTest, ClawyPlaylistTakesTheSongFromItsOldPlace) {
    int acks = 0;
    FakeBox box([&](const Request& r) -> QPair<int, QJsonObject> {
        if (r.path == QStringLiteral("/api/playlists")) {
            return {200,
                    QJsonObject{{"playlists",
                            QJsonArray{QJsonObject{{"id", 7},
                                    {"name", "Warmup"},
                                    {"rev", 9},
                                    {"tracks", QJsonArray{"stems/NUO/a2.mp3", "2026/b.mp3"}}}}}}};
        }
        if (r.path == QStringLiteral("/api/playlists/delivered")) {
            ++acks;
            return {200, QJsonObject{{"delivered", 1}}};
        }
        return handler()(r);
    });
    writeConfig(box);
    syncAndAnswer(QStringLiteral("Load"), false); // not moved here
    PlaylistDAO& playlists = internalCollection()->getPlaylistDAO();
    const int ours = playlists.getPlaylistIdFromName(QStringLiteral("Incoming/🦞 Warmup"));
    ASSERT_GE(ours, 0);
    EXPECT_EQ(1, acks);
    EXPECT_TRUE(playlists.isTrackInPlaylist(m_id, ours)) << m_summary.toStdString();
    EXPECT_EQ(2, playlists.getTrackIdsInPlaylistOrder(ours).size());
}

// Mixxx was closed after the file was moved and before the library knew it.
TEST_F(BoxSyncMovedFlowTest, HalfFinishedMoveIsFinished) {
    ASSERT_TRUE(QDir().mkpath(QFileInfo(m_newPath).absolutePath()));
    ASSERT_TRUE(QFile::rename(m_pathA, m_newPath));
    FakeBox box(handler());
    writeConfig(box);
    syncAndAnswer(QStringLiteral("Load"));
    EXPECT_EQ(placed(m_newPath), locationOf(m_id));
    EXPECT_EQ(QStringLiteral("2"), value(QStringLiteral("SELECT count(*) FROM library")));
    expectHisWork();
}

// Never over a file, and a lost track with the new path keeps its play history.
TEST_F(BoxSyncMovedFlowTest, WhatIsAtTheNewPlaceIsKept) {
    ASSERT_TRUE(QDir().mkpath(QFileInfo(m_newPath).absolutePath()));
    ASSERT_TRUE(QFile::copy(m_pathB, m_newPath));
    FakeBox box(handler());
    writeConfig(box);
    TrackPointer pOther = getOrAddTrackByLocation(m_newPath);
    ASSERT_TRUE(pOther);
    const TrackId other = pOther->getId();
    pOther.reset();
    ASSERT_TRUE(internalCollection()->getPlaylistDAO().appendTrackToPlaylist(other, m_history));
    m_boxComment = QStringLiteral("Box!");
    syncAndAnswer(QStringLiteral("Load"));
    EXPECT_TRUE(m_question.isEmpty());
    EXPECT_TRUE(m_summary.contains(QStringLiteral("left alone: Artist A - Title A")))
            << m_summary.toStdString();
    EXPECT_TRUE(QFile::exists(m_pathA));
    EXPECT_EQ(placed(m_pathA), locationOf(m_id));

    ASSERT_TRUE(QFile::remove(m_newPath)); // now only its track is left, hidden
    value(QStringLiteral("UPDATE library SET mixxx_deleted = 1 WHERE id = %1").arg(other.toString()));
    m_rev = 10;
    m_boxFile[QStringLiteral("rev")] = 10;
    syncAndAnswer(QStringLiteral("Load"));
    EXPECT_FALSE(m_question.isEmpty());
    EXPECT_EQ(placed(m_newPath), locationOf(m_id));
    EXPECT_TRUE(locationOf(other).startsWith(m_pathA + QChar('|')));
    EXPECT_TRUE(locationOf(other).endsWith(QStringLiteral("|1")));
    EXPECT_TRUE(internalCollection()->getPlaylistDAO().isTrackInPlaylist(other, m_history));
    expectHisWork();
}

// An edit the box hasn't taken yet goes along with the file.
TEST_F(BoxSyncMovedFlowTest, WaitingEditGoesAlong) {
    writeOutbox();
    FakeBox box(handler());
    writeConfig(box);
    m_boxComment = QStringLiteral("Box!");
    syncAndAnswer(QStringLiteral("Load"));
    EXPECT_EQ(placed(m_newPath), locationOf(m_id));
    const auto outbox = te::readOutbox(settingsPath());
    ASSERT_EQ(2, outbox.size());
    EXPECT_EQ(m_newPath, outbox[0].value(QStringLiteral("location")).toString());
    EXPECT_EQ(QStringLiteral("stems/NUO/a2.mp3"),
            outbox[0].value(QStringLiteral("relpath")).toString());
    EXPECT_EQ(m_pathB, outbox[1].value(QStringLiteral("location")).toString());
    // and the box doesn't cover it
    EXPECT_EQ(QStringLiteral("Fusion!"),
            trackCollectionManager()->getTrackById(m_id)->getComment());
}

namespace {

/// He moved song A on this computer from 2026/a.mp3 to neu/a2.mp3.
class BoxSyncMovedHereTest : public BoxSyncMovedFlowTest {
  protected:
    void SetUp() override {
        BoxSyncMovedFlowTest::SetUp();
        m_newPath = m_root.filePath(QStringLiteral("neu/a2.mp3"));
        m_absent = QJsonObject{{"id", 70},
                {"relpath", "2026/a.mp3"},
                {"was", "2026/a.mp3"},
                {"artist", "Artist A"},
                {"title", "Title A"},
                {"hashes", QJsonArray{QString::fromLatin1(kOldAudio)}},
                {"kept", false}};
        m_boxFile[QStringLiteral("relpath")] = "2026/a.mp3";
        m_boxFile[QStringLiteral("old_paths")] = QJsonArray();
        m_rev = 1;
    }

    void moveByHand() {
        ASSERT_TRUE(QDir().mkpath(QFileInfo(m_newPath).absolutePath()));
        ASSERT_TRUE(QFile::rename(m_pathA, m_newPath));
    }

    /// Answers like music-tools/tagdb/places.py.
    FakeBox::Handler places() {
        return [this](const Request& r) -> QPair<int, QJsonObject> {
            const QJsonObject body = QJsonDocument::fromJson(r.body).object();
            if (r.path == QStringLiteral("/api/places")) {
                m_sent = r.body;
                const QString box = m_absent.value(QStringLiteral("relpath")).toString();
                const bool isStrange = r.body.contains("neu/a2.mp3") &&
                        box != QStringLiteral("neu/a2.mp3");
                if (!m_broughtBack.isEmpty()) { // told once, then it is where the box has it
                    const QJsonArray before{std::exchange(m_broughtBack, QString()), box};
                    return {200,
                            QJsonObject{{"kept",
                                    QJsonArray{QJsonObject{{"id", 70},
                                            {"relpath", box},
                                            {"path", box},
                                            {"before", before}}}}}};
                }
                if (m_isKept && isStrange) {
                    return {200,
                            QJsonObject{{"kept",
                                    QJsonArray{QJsonObject{{"id", 70},
                                            {"relpath", box},
                                            {"path", "neu/a2.mp3"}}}}}};
                }
                return {200,
                        QJsonObject{{"unknown",
                                            isStrange ? QJsonArray{"neu/a2.mp3"} : QJsonArray()},
                                {"absent", isStrange ? QJsonArray{m_absent} : QJsonArray()}}};
            }
            if (r.path == QStringLiteral("/api/moves")) {
                m_moves = body.value(QStringLiteral("moves")).toArray();
                m_keep = body.value(QStringLiteral("keep")).toArray();
                if (m_moves.isEmpty()) {
                    m_isKept = !m_keep.at(0).toObject().contains(QStringLiteral("later"));
                    return {200, QJsonObject{{"moved", QJsonArray()}}};
                }
                if (!m_boxProblem.isEmpty()) {
                    return {200,
                            QJsonObject{{"moved", QJsonArray()},
                                    {"failed",
                                            QJsonArray{QJsonObject{
                                                    {"id", 70}, {"why", m_boxProblem}}}}}};
                }
                m_rev = 9; // the box's move is a change on the box
                m_absent[QStringLiteral("relpath")] = "neu/a2.mp3";
                m_boxFile[QStringLiteral("relpath")] = "neu/a2.mp3";
                return {200, QJsonObject{{"moved", QJsonArray{70}}}};
            }
            if (r.path == QStringLiteral("/api/changes") && m_rev == 1) {
                return defaultAnswer(r);
            }
            return handler()(r);
        };
    }

    /// The text of the list with the old and new places.
    static QString shownList() {
        const auto topLevels = QApplication::topLevelWidgets();
        for (QWidget* pTop : topLevels) {
            const auto lists = pTop->findChildren<QPlainTextEdit*>();
            for (QPlainTextEdit* pList : lists) {
                if (pList->isVisible()) {
                    return pList->toPlainText();
                }
            }
        }
        return QString();
    }

    /// One Ctrl+B with an answer to "You moved ..."; then no other question may come.
    void syncAndSay(const QString& button) {
        TearDown();
        m_moves = QJsonArray();
        m_keep = QJsonArray();
        BoxSync sync(trackCollectionManager(), config(), nullptr);
        sync.setLoadedTracksProvider([this] { return m_onDecks; });
        m_filesMovedHere = 0;
        QObject::connect(&sync, &BoxSync::filesMovedHere, &sync, [this] { ++m_filesMovedHere; });
        sync.start();
        ASSERT_TRUE(QTest::qWaitFor([&] { return visibleButton(button) != nullptr; }, 10000));
        m_list = shownList();
        visibleButton(button)->click();
        ASSERT_TRUE(waitForEnd());
        m_summary.clear();
        const auto topLevels = QApplication::topLevelWidgets();
        for (QWidget* pTop : topLevels) {
            const auto labels = pTop->findChildren<QLabel*>();
            for (QLabel* pLabel : labels) {
                m_summary += pLabel->text() + QChar('\n');
            }
        }
    }

    /// What a library scan makes of a renamed file: a new track, the old one is missing.
    TrackId scanFindsTheNewFile() {
        const TrackPointer pNew = getOrAddTrackByLocation(m_newPath);
        pNew->setComment(QStringLiteral("Fusion!")); // as in the file's tags
        value(QStringLiteral("UPDATE track_locations SET fs_deleted = 1 WHERE location = '%1'")
                        .arg(m_pathA));
        return pNew->getId();
    }
    /// Songs in the library whose file is there.
    QString songsHere() {
        return value(QStringLiteral(
                "SELECT count(*) FROM library JOIN track_locations "
                "ON track_locations.id = library.location WHERE fs_deleted = 0"));
    }

    QJsonObject m_absent;
    QString m_broughtBack; // relpath he had it at before he put it back
    QByteArray m_sent;
    QJsonArray m_moves;
    QJsonArray m_keep;
    bool m_isKept = false;
    QString m_boxProblem;
    QString m_list;
};

const QString kYes = QStringLiteral("Move on the box");
const QString kNo = QStringLiteral("No, leave the box as it is");

} // namespace

// ANDY'S WISH: files he moved on the laptop are moved on the box too, but it asks first.
TEST_F(BoxSyncMovedHereTest, YesMovesItOnTheBoxToo) {
    FakeBox box(places());
    writeConfig(box);
    syncAndAnswer(QString()); // nothing moved, no question; BPM / key and tags are remembered
    const QString tracks = value(QStringLiteral("SELECT count(*) FROM library"));
    moveByHand(); // no library scan since then

    syncAndSay(kYes);
    EXPECT_EQ(QStringLiteral("Artist A - Title A   (2026/a.mp3 → neu/a2.mp3)"), m_list);
    EXPECT_EQ(1, m_filesMovedHere);
    ASSERT_EQ(1, m_moves.size());
    EXPECT_TRUE(m_keep.isEmpty());
    EXPECT_EQ((QJsonObject{{"id", 70},
                      {"relpath", "2026/a.mp3"},
                      {"path", "neu/a2.mp3"},
                      {"size", QFileInfo(m_newPath).size()}}),
            m_moves.at(0).toObject());
    EXPECT_TRUE(m_summary.contains(QStringLiteral("1 file(s) moved on the box like here")))
            << m_summary.toStdString();
    EXPECT_EQ(placed(m_newPath), locationOf(m_id)); // the same track
    EXPECT_EQ(tracks, value(QStringLiteral("SELECT count(*) FROM library")));
    expectHisWork();
    EXPECT_FALSE(box.paths().contains(QStringLiteral("/api/file/70")));
    EXPECT_FALSE(box.paths().contains(QStringLiteral("/api/edits"))); // no "new" BPM or tags
    EXPECT_EQ(9, savedLastRev());

    syncAndAnswer(QString()); // next time: quiet
    EXPECT_FALSE(box.paths().contains(QStringLiteral("/api/edits")));
}

// Andy: no = the box stays as it is. It isn't asked again, the song isn't loaded again and
// not offered as an upload, and tags from the box still arrive.
TEST_F(BoxSyncMovedHereTest, NoLeavesTheBoxAndIsRemembered) {
    FakeBox box(places());
    writeConfig(box);
    moveByHand();
    syncAndSay(kNo);
    EXPECT_TRUE(m_moves.isEmpty());
    ASSERT_EQ(1, m_keep.size());
    EXPECT_FALSE(m_keep.at(0).toObject().contains(QStringLiteral("later")));
    EXPECT_TRUE(QFile::exists(m_newPath));
    EXPECT_EQ(placed(m_newPath), locationOf(m_id));
    EXPECT_TRUE(m_askedForUpload.contains("2026/b.mp3"));
    EXPECT_FALSE(m_askedForUpload.contains("neu/a2.mp3"));

    syncAndAnswer(QString());
    EXPECT_EQ(QString(), m_question);

    m_rev = 9;
    m_boxComment = QStringLiteral("Box!");
    syncAndAnswer(QStringLiteral("Load"));
    EXPECT_TRUE(m_question.isEmpty()) << m_question.toStdString(); // not "moved on the box"
    EXPECT_FALSE(box.paths().contains(QStringLiteral("/api/file/70")));
    EXPECT_FALSE(QFile::exists(m_pathA));
    EXPECT_EQ(QStringLiteral("Box!"), trackCollectionManager()->getTrackById(m_id)->getComment());
    EXPECT_FALSE(m_askedForUpload.contains("neu/a2.mp3"));
}

// Not now = asked again next time.
TEST_F(BoxSyncMovedHereTest, NotNowAsksAgain) {
    FakeBox box(places());
    writeConfig(box);
    moveByHand();
    syncAndSay(QStringLiteral("Not now"));
    ASSERT_EQ(1, m_keep.size());
    EXPECT_TRUE(m_keep.at(0).toObject().value(QStringLiteral("later")).toBool());
    EXPECT_TRUE(m_summary.contains(QStringLiteral("asked again next sync")));
    EXPECT_FALSE(m_askedForUpload.contains("neu/a2.mp3"));
    syncAndSay(kYes);
    EXPECT_EQ(1, m_moves.size());
}

// The box couldn't move it: said with the reason, and the song is not loaded again.
TEST_F(BoxSyncMovedHereTest, ProblemOnTheBoxIsSaid) {
    FakeBox box(places());
    writeConfig(box);
    moveByHand();
    m_boxProblem = QStringLiteral("there is a file already");
    syncAndSay(kYes);
    EXPECT_TRUE(m_summary.contains(QStringLiteral("Artist A - Title A (there is a file already)")))
            << m_summary.toStdString();
    EXPECT_FALSE(m_askedForUpload.contains("neu/a2.mp3"));
}

// Another song at a new place, or a second copy, is no move.
TEST_F(BoxSyncMovedHereTest, OnlyAMovedFileIsAskedAbout) {
    FakeBox box(places());
    writeConfig(box);
    ASSERT_TRUE(QDir().mkpath(QFileInfo(m_newPath).absolutePath()));
    ASSERT_TRUE(QFile::copy(m_pathA, m_newPath));
    syncAndAnswer(QString()); // the first one is still here
    EXPECT_FALSE(box.paths().contains(QStringLiteral("/api/moves")));

    ASSERT_TRUE(QFile::remove(m_pathA));
    m_absent[QStringLiteral("hashes")] = QJsonArray{QString::fromLatin1(kNewAudio)};
    syncAndAnswer(QString());
    EXPECT_FALSE(box.paths().contains(QStringLiteral("/api/moves")));
    EXPECT_TRUE(m_askedForUpload.contains("neu/a2.mp3")); // a new file
}

// An edit that waits goes along, so the box finds the song.
TEST_F(BoxSyncMovedHereTest, WaitingEditGoesAlong) {
    writeOutbox();
    FakeBox box(places());
    writeConfig(box);
    moveByHand();
    syncAndSay(kYes);
    EXPECT_EQ(QStringLiteral("neu/a2.mp3"),
            m_pushed.at(0).value(QStringLiteral("relpath")).toString());
    EXPECT_EQ(placed(m_newPath), locationOf(m_id));
    expectHisWork();
}

// Audit 2026-12-28, his typical way: right-click a song, Open in File Browser, rename it.
// It is still selected, so Mixxx has it in memory. There is no second chance: after his yes
// the box has nothing to ask any more.
TEST_F(BoxSyncMovedHereTest, SongThatIsStillSelectedKeepsItsCues) {
    FakeBox box(places());
    writeConfig(box);
    syncAndAnswer(QString());
    const QString tracks = value(QStringLiteral("SELECT count(*) FROM library"));
    TrackPointer pSelected = trackCollectionManager()->getTrackById(m_id);
    moveByHand();
    syncAndSay(kYes);
    EXPECT_EQ(m_newPath, pSelected->getLocation());
    pSelected.reset();
    EXPECT_EQ(placed(m_newPath), locationOf(m_id));
    EXPECT_EQ(tracks, value(QStringLiteral("SELECT count(*) FROM library"))); // no second one
    expectHisWork();
}

// Renamed, then the library scanned, then Ctrl+B: the scan doesn't know a renamed song and
// made a second track without anything on it.
TEST_F(BoxSyncMovedHereTest, RenamedAndScannedSongKeepsItsCues) {
    FakeBox box(places());
    writeConfig(box);
    moveByHand();
    const TrackId second = scanFindsTheNewFile();
    ASSERT_TRUE(second.isValid());
    ASSERT_NE(m_id, second);
    TrackPointer pSelected = trackCollectionManager()->getTrackById(second); // he looks at it
    syncAndSay(kYes);
    EXPECT_EQ(placed(m_newPath), locationOf(m_id));
    EXPECT_EQ(QStringLiteral("2"), songsHere());
    expectHisWork();
    // Mixxx finds his track by the file now, not the empty one
    EXPECT_EQ(m_id, getOrAddTrackByLocation(m_newPath)->getId());
    pSelected.reset();
    EXPECT_EQ(placed(m_newPath), locationOf(m_id));
}

// He has worked on the second track already: nothing is decided for him.
TEST_F(BoxSyncMovedHereTest, SecondTrackWithHisCuesIsLeftAlone) {
    FakeBox box(places());
    writeConfig(box);
    moveByHand();
    const TrackId second = scanFindsTheNewFile();
    {
        const TrackPointer pSecond = trackCollectionManager()->getTrackById(second);
        pSecond->createAndAddCue(mixxx::CueType::HotCue,
                0,
                mixxx::audio::FramePos(2000),
                mixxx::audio::kInvalidFramePos);
    }
    syncAndSay(kYes);
    EXPECT_EQ(placed(m_newPath), locationOf(second));
    EXPECT_TRUE(trackCollectionManager()->getTrackById(second)->findHotcueByIndex(0));
    EXPECT_TRUE(locationOf(m_id).startsWith(m_pathA + QChar('|')));
}

// Renamed, "Not now", then he renames it back: the track comes back as well.
TEST_F(BoxSyncMovedHereTest, SongHeRenamedBackKeepsItsCues) {
    FakeBox box(places());
    writeConfig(box);
    moveByHand();
    syncAndSay(QStringLiteral("Not now"));
    EXPECT_EQ(placed(m_newPath), locationOf(m_id));

    ASSERT_TRUE(QFile::rename(m_newPath, m_pathA));
    m_broughtBack = QStringLiteral("neu/a2.mp3");
    syncAndAnswer(QString());
    EXPECT_EQ(placed(m_pathA), locationOf(m_id));
    EXPECT_EQ(QStringLiteral("2"), songsHere());
    expectHisWork();
}

// Moved on the box as well since the last sync: the track is still where it was before that.
TEST_F(BoxSyncMovedHereTest, SongMovedOnBothSidesKeepsItsCues) {
    FakeBox box(places());
    writeConfig(box);
    moveByHand();
    m_absent[QStringLiteral("relpath")] = "box/a.mp3";
    m_absent[QStringLiteral("was")] = "box/a.mp3";
    m_absent[QStringLiteral("before")] = QJsonArray{"box/a.mp3", "2026/a.mp3"};
    syncAndSay(kYes);
    EXPECT_EQ(QStringLiteral("Artist A - Title A   (box/a.mp3 → neu/a2.mp3)"), m_list);
    EXPECT_EQ(placed(m_newPath), locationOf(m_id));
    EXPECT_EQ(QStringLiteral("2"), songsHere());
    expectHisWork();
}

// A stem that is only on the external drive stays where it is, and isn't loaded again.
TEST_F(BoxSyncDriveStemTest, StemMovedOnTheBoxStaysOnTheDrive) {
    FakeBox box([this](const Request& r) -> QPair<int, QJsonObject> {
        auto [status, json] = answer(r);
        if (r.path == QStringLiteral("/api/changes")) {
            QJsonObject song = json.value(QStringLiteral("songs")).toArray().at(0).toObject();
            QJsonObject file = song.value(QStringLiteral("files")).toArray().at(0).toObject();
            file[QStringLiteral("relpath")] = QStringLiteral("NUO/a.stem.m4a");
            file[QStringLiteral("old_paths")] = QJsonArray{"2026/a.stem.m4a"};
            song[QStringLiteral("files")] = QJsonArray{file};
            json[QStringLiteral("songs")] = QJsonArray{song};
        }
        return {status, json};
    });
    writeConfig(box);
    const QString question = sync();
    EXPECT_TRUE(question.contains(QStringLiteral("0 file(s)"))) << question.toStdString();
    EXPECT_FALSE(box.paths().contains(QStringLiteral("/api/file/70")));
    EXPECT_TRUE(QFile::exists(m_onDrive));
    EXPECT_EQ(QStringLiteral("Box!"), m_pStem->getComment());
}

namespace {

/// The box has three new songs. Only what is newer than "since" is told, like the real one.
class BoxSyncIgnoreTest : public BoxSyncPushFlowTest {
  protected:
    void SetUp() override {
        BoxSyncPushFlowTest::SetUp();
        QFile source(m_pathA);
        ASSERT_TRUE(source.open(QIODevice::ReadOnly));
        m_mp3 = source.readAll();
        m_songs = {song(1, 5, QStringLiteral("2026/a.mp3")), // is here
                song(2, 6, QStringLiteral("2026/keep.mp3")),
                song(3, 7, QStringLiteral("stems/NUO/no.stem.m4a")),
                song(4, 8, QStringLiteral("2026/no.mp3"))};
    }

    QJsonObject song(int id, int rev, const QString& relpath) const {
        return QJsonObject{{"id", id},
                {"rev", rev},
                {"artist", "Artist"},
                {"title", QStringLiteral("Title %1").arg(id)},
                {"files",
                        QJsonArray{QJsonObject{{"id", 70 + id},
                                {"rev", rev},
                                {"relpath", relpath},
                                {"missing", 0},
                                {"size", m_mp3.size()}}}}};
    }

    QPair<int, QJsonObject> answer(const Request& r) {
        if (r.path == QStringLiteral("/api/changes")) {
            const int since = QUrlQuery(r.query).queryItemValue(QStringLiteral("since")).toInt();
            m_since << since;
            QJsonArray songs;
            int rev = 0;
            for (const QJsonObject& song : std::as_const(m_songs)) {
                const int songRev = song.value(QStringLiteral("rev")).toInt();
                rev = std::max(rev, songRev);
                if (songRev > since) {
                    songs.append(song);
                }
            }
            return {200, QJsonObject{{"rev", rev}, {"songs", songs}, {"more", false}}};
        }
        if (r.path.startsWith(QStringLiteral("/api/file/"))) {
            return {200, QJsonObject{{"__raw", QString::fromLatin1(m_mp3.toBase64())}}};
        }
        if (r.path == QStringLiteral("/api/playlists") && !m_playlist.isEmpty()) {
            return {200, QJsonObject{{"playlists", QJsonArray{m_playlist}}}};
        }
        return defaultAnswer(r);
    }

    static QTreeWidget* visibleTable() {
        const auto topLevels = QApplication::topLevelWidgets();
        for (QWidget* pTop : topLevels) {
            const auto tables = pTop->findChildren<QTreeWidget*>();
            for (QTreeWidget* pTable : tables) {
                if (pTable->isVisible()) {
                    return pTable;
                }
            }
        }
        return nullptr;
    }

    /// "Artist - Title | place" of every row.
    static QStringList rows(const QTreeWidget* pTable) {
        QStringList rows;
        for (int i = 0; pTable && i < pTable->topLevelItemCount(); ++i) {
            rows << pTable->topLevelItem(i)->text(0) + QStringLiteral(" | ") +
                            pTable->topLevelItem(i)->text(1);
        }
        return rows;
    }

    static void select(QTreeWidget* pTable, const QStringList& relpaths) {
        for (int i = 0; i < pTable->topLevelItemCount(); ++i) {
            QTreeWidgetItem* pRow = pTable->topLevelItem(i);
            pRow->setSelected(relpaths.contains(pRow->text(1)));
        }
    }

    /// Ctrl+B until it asks (true) or is through (false).
    static bool startAndAsks(BoxSync* pSync) {
        pSync->start();
        EXPECT_TRUE(QTest::qWaitFor(
                [] {
                    return visibleButton(QStringLiteral("Load")) ||
                            visibleButton(QStringLiteral("OK")) ||
                            visibleButton(QStringLiteral("Close"));
                },
                10000));
        return visibleButton(QStringLiteral("Load")) != nullptr;
    }

    /// The new songs in the question, by "Show songs".
    static QStringList newSongs() {
        QPushButton* pShow = visibleButton(QStringLiteral("Show songs"));
        if (pShow) {
            pShow->click();
        }
        return rows(visibleTable());
    }

    static bool press(const QString& button) {
        QPushButton* pButton = visibleButton(button);
        if (!pButton || !pButton->isEnabled()) {
            return false;
        }
        pButton->click();
        return true;
    }

    /// Ignores the two "no" songs, loads the rest.
    void ignoreTwo() {
        BoxSync sync(trackCollectionManager(), config(), nullptr);
        ASSERT_TRUE(startAndAsks(&sync));
        newSongs();
        ASSERT_TRUE(visibleTable());
        select(visibleTable(),
                {QStringLiteral("stems/NUO/no.stem.m4a"), QStringLiteral("2026/no.mp3")});
        ASSERT_TRUE(press(QStringLiteral("Never import")));
        ASSERT_TRUE(press(QStringLiteral("Load")));
        ASSERT_TRUE(waitForEnd());
        TearDown();
    }

    bool isHere(const QString& relpath) const {
        return QFile::exists(m_root.filePath(relpath));
    }

    QByteArray m_mp3;
    QList<QJsonObject> m_songs;
    QJsonObject m_playlist;
    QList<int> m_since;
};

} // namespace

// ANDY'S WISH (2026-12-30): "I want to know where that song lives. Like is it a stem file or
// where like relative to my library?" and "an ignore list that I can say those songs I don't
// want to import and I will never want to import them."
TEST_F(BoxSyncIgnoreTest, NewSongsShowTheirPlaceAndCanBeIgnoredForGood) {
    FakeBox box([this](const Request& r) { return answer(r); });
    writeConfig(box);
    {
        BoxSync sync(trackCollectionManager(), config(), nullptr);
        ASSERT_TRUE(startAndAsks(&sync));
        EXPECT_EQ(QStringList({QStringLiteral("Artist - Title 2 | 2026/keep.mp3"),
                          QStringLiteral("Artist - Title 3 | stems/NUO/no.stem.m4a"),
                          QStringLiteral("Artist - Title 4 | 2026/no.mp3")}),
                newSongs());
        EXPECT_FALSE(press(QStringLiteral("Never import"))); // nothing selected
        ASSERT_TRUE(visibleTable());
        select(visibleTable(),
                {QStringLiteral("stems/NUO/no.stem.m4a"), QStringLiteral("2026/no.mp3")});
        EXPECT_TRUE(press(QStringLiteral("Never import")));
        EXPECT_EQ(QStringList(QStringLiteral("Artist - Title 2 | 2026/keep.mp3")),
                rows(visibleTable()));
        ASSERT_TRUE(press(QStringLiteral("Load")));
        ASSERT_TRUE(waitForEnd());
        EXPECT_TRUE(dialogText().contains(QStringLiteral("2 song(s) never to be imported")))
                << dialogText().toStdString();
        TearDown();
    }
    EXPECT_TRUE(isHere(QStringLiteral("2026/keep.mp3")));
    EXPECT_FALSE(isHere(QStringLiteral("2026/no.mp3")));
    EXPECT_FALSE(isHere(QStringLiteral("stems/NUO/no.stem.m4a")));
    EXPECT_EQ(8, savedLastRev()); // the two don't hold the next syncs back

    // Later one gets other tags and the other is moved on the box: still never.
    m_songs[2] = song(3, 9, QStringLiteral("stems/NUO/no.stem.m4a"));
    m_songs[3] = song(4, 10, QStringLiteral("2027/no.mp3"));
    QJsonObject file = m_songs[3].value(QStringLiteral("files")).toArray().at(0).toObject();
    file.insert(QStringLiteral("old_paths"), QJsonArray{QStringLiteral("2026/no.mp3")});
    m_songs[3].insert(QStringLiteral("files"), QJsonArray{file});
    {
        BoxSync sync(trackCollectionManager(), config(), nullptr);
        EXPECT_FALSE(startAndAsks(&sync));
        TearDown();
        sync.showIgnoredSongs();
        EXPECT_EQ(QStringList({QStringLiteral("Artist - Title 3 | stems/NUO/no.stem.m4a"),
                          QStringLiteral("Artist - Title 4 | 2027/no.mp3")}),
                rows(visibleTable()));
    }
}

// "Not now" after "Never import": the list is kept, the other song is offered again. With all
// new songs ignored there is nothing left to ask.
TEST_F(BoxSyncIgnoreTest, IgnoredStaysIgnoredAfterNotNowAndTheLastOneEndsTheQuestion) {
    FakeBox box([this](const Request& r) { return answer(r); });
    writeConfig(box);
    m_songs.removeFirst();
    {
        BoxSync sync(trackCollectionManager(), config(), nullptr);
        ASSERT_TRUE(startAndAsks(&sync));
        newSongs();
        ASSERT_TRUE(visibleTable());
        select(visibleTable(), {QStringLiteral("2026/no.mp3")});
        ASSERT_TRUE(press(QStringLiteral("Never import")));
        ASSERT_TRUE(press(QStringLiteral("Not now")));
        ASSERT_TRUE(waitForEnd());
        TearDown();
    }
    BoxSync sync(trackCollectionManager(), config(), nullptr);
    ASSERT_TRUE(startAndAsks(&sync));
    EXPECT_EQ(QStringList({QStringLiteral("Artist - Title 2 | 2026/keep.mp3"),
                      QStringLiteral("Artist - Title 3 | stems/NUO/no.stem.m4a")}),
            newSongs());
    ASSERT_TRUE(visibleTable());
    visibleTable()->selectAll();
    ASSERT_TRUE(press(QStringLiteral("Never import")));
    ASSERT_TRUE(waitForEnd());
    EXPECT_FALSE(isHere(QStringLiteral("2026/keep.mp3")));
    EXPECT_EQ(8, savedLastRev());
}

// Menu Box > Ignored songs > "Offer again".
TEST_F(BoxSyncIgnoreTest, OfferAgainBringsOnlyThatSongBack) {
    FakeBox box([this](const Request& r) { return answer(r); });
    writeConfig(box);
    ignoreTwo();
    {
        QMenuBar menuBar;
        BoxSync sync(trackCollectionManager(), config(), nullptr);
        sync.attachToMenuBar(&menuBar);
        QAction* pIgnored = nullptr;
        const auto actions = menuBar.actions().at(0)->menu()->actions();
        for (QAction* pAction : actions) {
            if (pAction->text().startsWith(QStringLiteral("Ignored songs"))) {
                pIgnored = pAction;
            }
        }
        ASSERT_TRUE(pIgnored);
        pIgnored->trigger();
        ASSERT_TRUE(visibleTable());
        select(visibleTable(), {QStringLiteral("stems/NUO/no.stem.m4a")});
        ASSERT_TRUE(press(QStringLiteral("Offer again")));
        EXPECT_EQ(QStringList(QStringLiteral("Artist - Title 4 | 2026/no.mp3")),
                rows(visibleTable()));
        TearDown();
    }
    EXPECT_EQ(8, savedLastRev());
    for (const QString& button : {QStringLiteral("Not now"), QStringLiteral("Load")}) {
        m_since.clear();
        BoxSync sync(trackCollectionManager(), config(), nullptr);
        ASSERT_TRUE(startAndAsks(&sync)) << button.toStdString();
        EXPECT_EQ(QList<int>({6}), m_since);
        // Not the other one, and the songs loaded long ago are no changes.
        EXPECT_EQ(QStringList(QStringLiteral("Artist - Title 3 | stems/NUO/no.stem.m4a")),
                newSongs());
        const auto topLevels = QApplication::topLevelWidgets();
        for (QWidget* pTop : topLevels) {
            const auto boxes = pTop->findChildren<QCheckBox*>();
            for (QCheckBox* pBox : boxes) {
                if (pBox->isVisible() && pBox->text().startsWith(QStringLiteral("Tags changed"))) {
                    EXPECT_TRUE(pBox->text().contains(QStringLiteral(" 0 song(s)")))
                            << pBox->text().toStdString();
                }
            }
        }
        ASSERT_TRUE(press(button));
        ASSERT_TRUE(waitForEnd());
        EXPECT_EQ(8, savedLastRev());
        TearDown();
    }
    EXPECT_TRUE(isHere(QStringLiteral("stems/NUO/no.stem.m4a")));
    m_since.clear();
    BoxSync sync(trackCollectionManager(), config(), nullptr);
    EXPECT_FALSE(startAndAsks(&sync));
    EXPECT_EQ(QList<int>({8}), m_since); // back to normal
}

// Deleted on the box meanwhile: forgotten, not asked for at every sync.
TEST_F(BoxSyncIgnoreTest, OfferAgainOfASongTheBoxNoLongerHas) {
    FakeBox box([this](const Request& r) { return answer(r); });
    writeConfig(box);
    ignoreTwo();
    BoxSync sync(trackCollectionManager(), config(), nullptr);
    sync.showIgnoredSongs();
    ASSERT_TRUE(visibleTable());
    select(visibleTable(), {QStringLiteral("stems/NUO/no.stem.m4a")});
    ASSERT_TRUE(press(QStringLiteral("Offer again")));
    TearDown();
    m_songs.removeAt(2);
    for (const int since : {6, 8}) {
        m_since.clear();
        EXPECT_FALSE(startAndAsks(&sync));
        EXPECT_EQ(QList<int>({since}), m_since);
        TearDown();
    }
}

// A playlist from Clawy waits for songs that are still to come, not for ignored ones.
TEST_F(BoxSyncIgnoreTest, ClawyPlaylistDoesNotWaitForIgnoredSongs) {
    FakeBox box([this](const Request& r) { return answer(r); });
    writeConfig(box);
    m_playlist = QJsonObject{{"id", 7},
            {"name", "Warmup"},
            {"rev", 5},
            {"tracks", QJsonArray{"2026/a.mp3", "2026/no.mp3"}}};
    ignoreTwo();
    PlaylistDAO& dao = internalCollection()->getPlaylistDAO();
    const int id = dao.getPlaylistIdFromName(QStringLiteral("Incoming/🦞 Warmup"));
    ASSERT_GE(id, 0);
    EXPECT_EQ(1, dao.getTrackIdsInPlaylistOrder(id).size());
}
