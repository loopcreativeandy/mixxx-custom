#include "library/settracklist.h"

#include <gtest/gtest.h>
#include <id3v2header.h>
#include <id3v2tag.h>
#include <mpegfile.h>

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <cmath>
#include <cstring>
#include <vector>

#include "audio/types.h"
#include "encoder/encodercallback.h"
#include "encoder/encodermp3.h"
#include "encoder/encodermp3settings.h"
#include "test/mixxxtest.h"
#include "track/taglib/trackmetadata_file.h"

using namespace mixxx::settracklist;

namespace {

// What the recording's own tags keep (F3): everything but the locations.
QList<Entry> withoutLocations(QList<Entry> entries) {
    for (Entry& entry : entries) {
        entry.location.clear();
    }
    return entries;
}

QList<Entry> sampleEntries() {
    return {
            Entry{QStringLiteral("D:/Music/Zouk/Paperweight.mp3"),
                    QStringLiteral("Nora Vell"),
                    QStringLiteral("Paperweight"),
                    0,
                    95000},
            Entry{QStringLiteral("D:/Music/Zouk/Farol – Ao Vivo.flac"),
                    QStringLiteral("Tico Lunar, Mira Solenne"),
                    QStringLiteral("Farol (Ao Vivo) ü"),
                    81000,
                    200000,
                    143000},
    };
}

QByteArray withoutId3v1(const QByteArray& bytes) {
    if (bytes.size() >= 128 && bytes.mid(bytes.size() - 128, 3) == "TAG") {
        return bytes.left(bytes.size() - 128);
    }
    return bytes;
}

// A recording "file" in memory: the MP3 encoder seeks back to the start of
// the audio at the end to write the LAME/Xing frame.
class MemoryRecording : public EncoderCallback {
  public:
    void write(const unsigned char* header,
            const unsigned char* body,
            int headerLen,
            int bodyLen) override {
        put(header, headerLen);
        put(body, bodyLen);
    }
    int tell() override {
        return m_pos;
    }
    void seek(int pos) override {
        m_pos = pos;
    }
    int filelen() override {
        return static_cast<int>(m_data.size());
    }
    const QByteArray& data() const {
        return m_data;
    }

  private:
    void put(const unsigned char* bytes, int len) {
        if (!bytes || len <= 0) {
            return;
        }
        if (m_pos + len > m_data.size()) {
            m_data.resize(m_pos + len);
        }
        std::memcpy(m_data.data() + m_pos, bytes, len);
        m_pos += len;
    }
    QByteArray m_data;
    int m_pos = 0;
};

class SetTracklistTest : public MixxxTest {
  protected:
    // Copies a test file into a temp dir, so tags can be written.
    QString copyTestFile(const QString& name) {
        const QString source = getTestDir().filePath(QStringLiteral("id3-test-data/") + name);
        const QString target = m_tempDir.filePath(QStringLiteral("set_") + name);
        EXPECT_TRUE(QFile::copy(source, target)) << source.toStdString();
        QFile::setPermissions(target, QFile::ReadOwner | QFile::WriteOwner);
        return target;
    }

    void expectTagRoundTrip(const QString& name) {
        const QString location = copyTestFile(name);
        ASSERT_TRUE(write(location, sampleEntries()));
        // With the sidecar next to it: the full list, locations included.
        EXPECT_EQ(sampleEntries(), read(location)) << name.toStdString();
        // Without the sidecar the list comes from the tags - which never hold
        // a local file path (audit F3).
        ASSERT_TRUE(QFile::remove(sidecarPath(location)));
        EXPECT_EQ(withoutLocations(sampleEntries()), read(location)) << name.toStdString();
        QFile file(location);
        ASSERT_TRUE(file.open(QIODevice::ReadOnly));
        const QByteArray bytes = file.readAll();
        EXPECT_FALSE(bytes.contains("D:/Music")) << name.toStdString();
        EXPECT_FALSE(bytes.contains("\"location\"")) << name.toStdString();
        expectNoLeftovers();
    }

    // Audit F4: the copy-and-swap leaves nothing behind.
    void expectNoLeftovers() {
        const QStringList files = QDir(m_tempDir.path()).entryList(QDir::Files);
        for (const QString& file : files) {
            EXPECT_FALSE(file.contains(QStringLiteral(".tracklist-"))) << file.toStdString();
        }
    }

    // Three seconds of a sine, recorded like Mixxx does (with ID3v2 room).
    QString recordMp3(std::size_t padding) {
        MemoryRecording recording;
        {
            EncoderMp3 encoder(&recording);
            encoder.setEncoderSettings(EncoderMp3Settings(config()));
            encoder.setId3v2Padding(padding);
            EXPECT_EQ(0, encoder.initEncoder(mixxx::audio::SampleRate(44100), nullptr));
            std::vector<CSAMPLE> buffer(2 * 1024);
            int frame = 0;
            for (int chunk = 0; chunk < 3 * 44100 / 1024; ++chunk) {
                for (std::size_t i = 0; i < buffer.size(); i += 2, ++frame) {
                    buffer[i] = buffer[i + 1] =
                            0.5f * std::sin(2.0f * 3.14159265f * 440.0f * frame / 44100.0f);
                }
                encoder.encodeBuffer(buffer.data(), buffer.size());
            }
            encoder.flush();
        }
        const QString location = m_tempDir.filePath(QStringLiteral("recording.mp3"));
        QFile file(location);
        EXPECT_TRUE(file.open(QIODevice::WriteOnly));
        file.write(recording.data());
        return location;
    }

    QTemporaryDir m_tempDir;
};

TEST_F(SetTracklistTest, JsonRoundTrip) {
    EXPECT_EQ(sampleEntries(), fromJson(toJson(sampleEntries())));
}

TEST_F(SetTracklistTest, MainMsOnlyWhenKnown) {
    // IDEA-42: only songs that became the main song carry mainMs; older
    // tracklists without it read as -1.
    const QByteArray json = toJson(sampleEntries());
    EXPECT_EQ(1, json.count("mainMs"));
    EXPECT_TRUE(json.contains("\"mainMs\":143000"));
    const QList<Entry> entries = fromJson(json);
    ASSERT_EQ(2, entries.size());
    EXPECT_EQ(-1, entries[0].mainMillis);
    EXPECT_EQ(143000, entries[1].mainMillis);
}

TEST_F(SetTracklistTest, TagJsonLeavesLocationsOut) {
    const QByteArray json = toJson(sampleEntries(), false);
    EXPECT_FALSE(json.contains("location"));
    EXPECT_FALSE(json.contains("D:/Music"));
    EXPECT_EQ(withoutLocations(sampleEntries()), fromJson(json));
}

TEST_F(SetTracklistTest, ForeignJsonIsNotASet) {
    EXPECT_TRUE(fromJson(QByteArrayLiteral("{\"tracks\":[{\"title\":\"x\"}]}")).isEmpty());
    EXPECT_TRUE(fromJson(QByteArrayLiteral("not json")).isEmpty());
    EXPECT_TRUE(fromJson(QByteArray()).isEmpty());
}

TEST_F(SetTracklistTest, SidecarSitsNextToTheRecording) {
    EXPECT_EQ(QStringLiteral("/rec/2001-02-03_21h15m30s_Zouk_X__Paperweight.tracks.json"),
            sidecarPath(QStringLiteral("/rec/2001-02-03_21h15m30s_Zouk_X__Paperweight.mp3")));
}

TEST_F(SetTracklistTest, ReachedThirtySecondsInOrAtTheEnd) {
    EXPECT_EQ(81000 + 30000, reachedAtMillis(sampleEntries().at(1)));
    EXPECT_EQ(5000 + 12000, reachedAtMillis(Entry{{}, {}, QStringLiteral("t"), 5000, 12000}));
}

TEST_F(SetTracklistTest, Mp3TagRoundTrip) {
    expectTagRoundTrip(QStringLiteral("cover-test-øé~ł€˚-png.mp3"));
}

TEST_F(SetTracklistTest, FlacTagRoundTrip) {
    expectTagRoundTrip(QStringLiteral("cover-test-øé~ł€˚.flac"));
}

TEST_F(SetTracklistTest, OggTagRoundTrip) {
    expectTagRoundTrip(QStringLiteral("cover-test-øé~ł€˚.ogg"));
}

// Audit F4: a recording has room in its ID3v2 tag, so the tracklist is
// written into it in place: same file size, audio bytes untouched.
TEST_F(SetTracklistTest, RecordingTagIsWrittenInPlace) {
    // TagLib shrinks a padding larger than 1 % of the file (min 1 KiB) when it
    // saves - a real set is big enough for the 64 KiB room Mixxx reserves, a
    // three-second test file only for about 1 KiB.
    const QString location = recordMp3(1024);
    QFile before(location);
    ASSERT_TRUE(before.open(QIODevice::ReadOnly));
    const QByteArray oldBytes = before.readAll();
    before.close();
    ASSERT_TRUE(oldBytes.startsWith("ID3"));
    unsigned int tagSize = 0;
    {
        TagLib::MPEG::File mpeg(TAGLIB_FILENAME_FROM_QSTRING(location));
        ASSERT_TRUE(mpeg.isValid());
        ASSERT_TRUE(mpeg.hasID3v2Tag());
        tagSize = mpeg.ID3v2Tag()->header()->completeTagSize();
        EXPECT_GE(tagSize, 1024u);
        // The LAME/Xing frame landed after the tag, not over it.
        EXPECT_NEAR(3000, mpeg.audioProperties()->lengthInMilliseconds(), 100);
    }
    EXPECT_EQ(static_cast<char>(0xFF), oldBytes.at(tagSize));
    EXPECT_GT(oldBytes.indexOf("Info", tagSize), static_cast<int>(tagSize));

    ASSERT_TRUE(write(location, sampleEntries()));
    QFile after(location);
    ASSERT_TRUE(after.open(QIODevice::ReadOnly));
    const QByteArray newBytes = after.readAll();
    // Same ID3v2 tag size, the audio bytes after it untouched. (TagLib may
    // append a 128-byte ID3v1 tag at the end - that moves nothing.)
    {
        TagLib::MPEG::File mpeg(TAGLIB_FILENAME_FROM_QSTRING(location));
        ASSERT_TRUE(mpeg.hasID3v2Tag());
        EXPECT_EQ(tagSize, mpeg.ID3v2Tag()->header()->completeTagSize());
    }
    EXPECT_EQ(withoutId3v1(oldBytes).mid(tagSize), withoutId3v1(newBytes).mid(tagSize));
    ASSERT_TRUE(QFile::remove(sidecarPath(location)));
    EXPECT_EQ(withoutLocations(sampleEntries()), read(location));
    expectNoLeftovers();
}

// Without room (no padding) the tag still gets in, via a checked copy.
TEST_F(SetTracklistTest, RecordingWithoutRoomGoesViaCopy) {
    const QString location = recordMp3(0);
    ASSERT_TRUE(write(location, sampleEntries()));
    ASSERT_TRUE(QFile::remove(sidecarPath(location)));
    EXPECT_EQ(withoutLocations(sampleEntries()), read(location));
    TagLib::MPEG::File mpeg(TAGLIB_FILENAME_FROM_QSTRING(location));
    ASSERT_TRUE(mpeg.isValid());
    EXPECT_NEAR(3000, mpeg.audioProperties()->lengthInMilliseconds(), 100);
    expectNoLeftovers();
}

TEST_F(SetTracklistTest, SidecarAloneIsEnough) {
    const QString location = copyTestFile(QStringLiteral("cover-test-øé~ł€˚.wav"));
    ASSERT_TRUE(write(location, sampleEntries()));
    EXPECT_TRUE(QFile::exists(sidecarPath(location)));
    EXPECT_EQ(sampleEntries(), read(location));
}

TEST_F(SetTracklistTest, PlainTrackIsNotASet) {
    const QString location = copyTestFile(QStringLiteral("cover-test-øé~ł€˚-jpg.mp3"));
    EXPECT_TRUE(read(location).isEmpty());
}

} // namespace
