#pragma once

#include <lame/lame.h>

#include "util/types.h"
#include "encoder/encoder.h"

class EncoderMp3 final : public Encoder {
  public:
    static const int MONO_BITRATE_THRESHOLD;
    static const int MONO_VBR_THRESHOLD;
    static const int MONO_VBR_OFFSET;

    EncoderMp3(EncoderCallback* callback=nullptr);
    ~EncoderMp3() override;

    int initEncoder(mixxx::audio::SampleRate sampleRate, QString* pUserErrorMessage) override;
    void encodeBuffer(const CSAMPLE* samples, const std::size_t bufferSize) override;
    void updateMetaData(const QString& artist, const QString& title, const QString& album) override;
    void flush() override;
    void setEncoderSettings(const EncoderSettings& settings) override;
    // Recordings only (not broadcast): spare room in the ID3v2 tag at the
    // start of the file, so a tag added after the recording (the set
    // tracklist) fits in place instead of TagLib rewriting the whole file.
    // Call before initEncoder().
    void setId3v2Padding(std::size_t bytes) {
        m_id3v2PaddingBytes = bytes;
    }

  private:
    void initStream();
    int bufferOutGrow(std::size_t bufferSize);
    int bufferInGrow(std::size_t bufferSize);

    lame_t m_lameFlags;
    QString m_metaDataTitle;
    QString m_metaDataArtist;
    QString m_metaDataAlbum;

    int m_bitrate;
    int m_vbr_index;
    vbr_mode m_encoding_mode;
    MPEG_mode_e m_stereo_mode;
    unsigned char *m_bufferOut;
    std::size_t m_bufferOutSize;
    float* m_bufferIn[2];
    std::size_t m_bufferInSize;

    EncoderCallback* m_pCallback;
    std::size_t m_id3v2PaddingBytes = 0;
    std::size_t m_id3v2TagSize = 0;
    bool m_firstOutputSeen = false;
    std::size_t m_id3v2TagPending = 0;
};
