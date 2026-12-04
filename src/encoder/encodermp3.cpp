#include "encoder/encodermp3.h"

#include <limits.h>

#include <QObject>
#include <QtDebug>

#include "audio/types.h"
#include "encoder/encodercallback.h"
#include "encoder/encodermp3settings.h"

// Automatic thresholds for switching the encoder to mono
// They have been chosen by testing and to keep the same number
// of values for the slider.
// The threshold of bitrate (CBR/ABR) at which the encoder
// with switch to mono encoding
const int EncoderMp3::MONO_BITRATE_THRESHOLD = 100;
// The threshold of quality (VBR) at which the encoder
// with switch to mono encoding. Values from 0 to 6 encode at 44Khz
const int EncoderMp3::MONO_VBR_THRESHOLD = 8;
// Quality offset to subtract to the quality value when
// switching to mono encoding.
const int EncoderMp3::MONO_VBR_OFFSET = 4;


EncoderMp3::EncoderMp3(EncoderCallback* pCallback)
        : m_lameFlags(nullptr),
          m_bitrate(128),
          m_bufferOut(nullptr),
          m_bufferOutSize(0),
          m_bufferIn{nullptr, nullptr},
          m_bufferInSize(0),
          m_pCallback(pCallback) {
}

EncoderMp3::~EncoderMp3() {
    flush();
    if (m_lameFlags != nullptr) {
        lame_close(m_lameFlags);
    }
    // free requested buffers
    if (m_bufferIn[0] != nullptr) {
        free(m_bufferIn[0]);
    }
    if (m_bufferIn[1] != nullptr) {
        free(m_bufferIn[1]);
    }
    if (m_bufferOut != nullptr) {
        free(m_bufferOut);
    }
}

namespace {

// Size of an ID3v2 tag at the start of the bytes (header + body + footer),
// 0 if there is none.
std::size_t id3v2TagSize(const unsigned char* bytes, std::size_t size) {
    if (size < 10 || bytes[0] != 'I' || bytes[1] != 'D' || bytes[2] != '3') {
        return 0;
    }
    const std::size_t body = (static_cast<std::size_t>(bytes[6] & 0x7F) << 21) |
            (static_cast<std::size_t>(bytes[7] & 0x7F) << 14) |
            (static_cast<std::size_t>(bytes[8] & 0x7F) << 7) |
            static_cast<std::size_t>(bytes[9] & 0x7F);
    const bool footer = (bytes[5] & 0x10) != 0;
    return 10 + body + (footer ? 10 : 0);
}

} // namespace

void EncoderMp3::setEncoderSettings(const EncoderSettings& settings) {
    m_bitrate = settings.getQuality();

    int modeoption = settings.getSelectedOption(EncoderMp3Settings::ENCODING_MODE_GROUP);
    m_encoding_mode = (modeoption==0) ? vbr_off : (modeoption==1) ? vbr_abr : vbr_default;

    if (m_encoding_mode == vbr_off) {
        if (m_bitrate > MONO_BITRATE_THRESHOLD ) {
            m_stereo_mode = JOINT_STEREO;
        } else {
            m_stereo_mode = MONO;
        }
    } else {
        // Inverting range: vbr 0 best, 9 worst. slider 0 min to max.
        int val = settings.getQualityValues().size() - 1 - settings.getQualityIndex();
        if (val < MONO_VBR_THRESHOLD) {
            m_stereo_mode = JOINT_STEREO;
            m_vbr_index = val;
        } else {
            m_vbr_index = val-4;
            m_stereo_mode = MONO;
        }
    }
    // Check if the user has forced a stereo mode.
    switch (settings.getChannelMode()) {
        case EncoderSettings::ChannelMode::MONO:  m_stereo_mode = MONO; break;
        case EncoderSettings::ChannelMode::STEREO: m_stereo_mode = JOINT_STEREO; break;
        default: break;
    }
}

int EncoderMp3::bufferOutGrow(std::size_t bufferSize) {
    if (m_bufferOutSize >= bufferSize) {
        return 0;
    }

    m_bufferOut = (unsigned char*)realloc(m_bufferOut, bufferSize);
    if (m_bufferOut == nullptr) {
        return -1;
    }

    m_bufferOutSize = bufferSize;
    return 0;
}

int EncoderMp3::bufferInGrow(std::size_t bufferSize) {
    if (m_bufferInSize >= bufferSize) {
        return 0;
    }

    m_bufferIn[0] = (float*)realloc(m_bufferIn[0], bufferSize * sizeof(float));
    m_bufferIn[1] = (float*)realloc(m_bufferIn[1], bufferSize * sizeof(float));
    if ((m_bufferIn[0] == nullptr) || (m_bufferIn[1] == nullptr)) {
        return -1;
    }

    m_bufferInSize = bufferSize;
    return 0;
}

// Using this method requires to call method 'write()' or 'sendPackages()'
// depending on which context you use the class (broadcast or recording to HDD)
void EncoderMp3::flush() {
    if (m_lameFlags == nullptr) {
        return;
    }
    // Flush also writes ID3 tags.
    int rc = lame_encode_flush(m_lameFlags, m_bufferOut, static_cast<int>(m_bufferOutSize));
    if (rc < 0) {
        return;
    }
    // end encoded audio to broadcast or file
    m_pCallback->write(nullptr, m_bufferOut, 0, rc);

    // `lame_get_lametag_frame` returns the number of bytes copied into buffer,
    // or the required buffer size, if the provided buffer is too small.
    // Function failed, if the return value is larger than `m_bufferOutSize`!
    std::size_t numBytes =
            lame_get_lametag_frame(m_lameFlags, m_bufferOut, m_bufferOutSize);
    if (numBytes > m_bufferOutSize) {
        bufferOutGrow(numBytes);
        numBytes = lame_get_lametag_frame(
                m_lameFlags, m_bufferOut, m_bufferOutSize);
    }
    // Write the lame/xing header. It replaces the empty frame LAME wrote at
    // the start of the audio, i.e. right after the ID3v2 tag (a seek to 0
    // would overwrite the tag).
    m_pCallback->seek(static_cast<int>(m_id3v2TagSize));
    m_pCallback->write(nullptr, m_bufferOut, 0, static_cast<int>(numBytes));
}

void EncoderMp3::encodeBuffer(const CSAMPLE* samples, const std::size_t bufferSize) {
    if (m_lameFlags == nullptr) {
        return;
    }
    std::size_t outsize = 0;
    int rc = 0;

    outsize = (int)((1.25 * bufferSize + 7200) + 1);
    if (!m_firstOutputSeen) {
        // The first output also carries the whole ID3v2 tag (incl. padding);
        // with a too small buffer LAME fails every call.
        outsize += m_id3v2TagPending;
    }
    bufferOutGrow(outsize);

    bufferInGrow(bufferSize);

    // Deinterleave samples. We use normalized floats in the engine [-1.0, 1.0]
    // but LAME expects samples in the range [SHRT_MIN, SHRT_MAX].
    for (std::size_t i = 0; i < bufferSize / 2; ++i) {
        m_bufferIn[0][i] = samples[i*2] * SHRT_MAX;
        m_bufferIn[1][i] = samples[i*2+1] * SHRT_MAX;
    }
    rc = lame_encode_buffer_float(m_lameFlags,
            m_bufferIn[0],
            m_bufferIn[1],
            static_cast<int>(bufferSize / 2),
            m_bufferOut,
            static_cast<int>(m_bufferOutSize));
    if (rc < 0) {
        return;
    }
    if (!m_firstOutputSeen && rc > 0) {
        // LAME puts its ID3v2 tag (if any) in front of the first frame;
        // flush() must put the final LAME/Xing frame after it, not over it.
        m_firstOutputSeen = true;
        m_id3v2TagSize = id3v2TagSize(m_bufferOut, static_cast<std::size_t>(rc));
    }
    //write encoded audio to broadcast stream or file
    m_pCallback->write(nullptr, m_bufferOut, 0, rc);
}

void EncoderMp3::initStream() {
    m_bufferOutSize = (size_t)((1.25 * 20000 + 7200) + 1);
    m_bufferOut = (unsigned char *)malloc(m_bufferOutSize);

    m_bufferIn[0] = (float *)malloc(m_bufferOutSize * sizeof(float));
    m_bufferIn[1] = (float *)malloc(m_bufferOutSize * sizeof(float));
}

int EncoderMp3::initEncoder(mixxx::audio::SampleRate sampleRate, QString* pUserErrorMessage) {
    unsigned long samplerate_in = sampleRate;
    // samplerate_out 0 means "let LAME pick the appropriate one"
    unsigned long samplerate_out = (samplerate_in > 48000 ? 48000 : 0);

    m_lameFlags = lame_init();

    if (m_lameFlags == nullptr) {
        qDebug() << "Unable to initialize lame";
        if (pUserErrorMessage) {
            *pUserErrorMessage = QObject::tr(
                    "MP3 encoding is not supported. Lame could not be "
                    "initialized");
        }
        return -1;
    }

    lame_set_in_samplerate(m_lameFlags, samplerate_in);
    lame_set_out_samplerate(m_lameFlags, samplerate_out);

    // Input channels into the encoder
    lame_set_num_channels(m_lameFlags, 2);
    // Output channels (on the mp3 file)
    // mode = 0,1,2,3 = stereo, jstereo, dual channel (not supported), mono
    // Note: JOINT_STEREO is not "forced joint stereo" (That is lame_set_force_ms )
    lame_set_mode(m_lameFlags, m_stereo_mode);

    if (m_encoding_mode == vbr_off) {
        qDebug() << " CBR mode with bitrate: " << m_bitrate;
        lame_set_brate(m_lameFlags, m_bitrate);
    } else if (m_encoding_mode == vbr_abr) {
        qDebug() << " ABR mode with bitrate: " << m_bitrate;
        lame_set_VBR(m_lameFlags, vbr_abr);
        lame_set_VBR_mean_bitrate_kbps(m_lameFlags, m_bitrate);
    } else {
        qDebug() << " VBR mode with value: " << m_vbr_index;
        lame_set_VBR(m_lameFlags, vbr_default);
        lame_set_VBR_q(m_lameFlags, m_vbr_index);
    }

    lame_set_quality(m_lameFlags, 2);

    //ID3 Tag if fields are not NULL
    id3tag_init(m_lameFlags);
    if (!m_metaDataTitle.isEmpty()) {
        id3tag_set_title(m_lameFlags, m_metaDataTitle.toLatin1().constData());
    }
    if (!m_metaDataArtist.isEmpty()) {
        id3tag_set_artist(m_lameFlags, m_metaDataArtist.toLatin1().constData());
    }
    if (!m_metaDataAlbum.isEmpty()) {
        id3tag_set_album(m_lameFlags,m_metaDataAlbum.toLatin1().constData());
    }
    if (m_id3v2PaddingBytes > 0) {
        // LAME writes an ID3v2 tag (in front of the first frame) only once
        // a field is set; "encoded by" is harmless and always there.
        // id3tag_set_fieldvalue, not id3tag_set_textinfo_latin1: the Windows
        // LAME DLL (lame.def) does not export the latter -> link error (CP157).
        id3tag_set_fieldvalue(m_lameFlags, "TSSE=Mixxx");
        id3tag_set_pad(m_lameFlags, m_id3v2PaddingBytes);
    }

    int ret = lame_init_params(m_lameFlags);
    if (ret < 0) {
        qDebug() << "Unable to initialize MP3 parameters. return code:" << ret;
        return -1;
    }
    m_id3v2TagSize = 0;
    m_firstOutputSeen = false;
    m_id3v2TagPending = lame_get_id3v2_tag(m_lameFlags, nullptr, 0);

    initStream();

    return 0;
}

void EncoderMp3::updateMetaData(const QString& artist, const QString& title, const QString& album) {
    m_metaDataTitle = title;
    m_metaDataArtist = artist;
    m_metaDataAlbum = album;
}
