#pragma once
#include <xplat/noise/core/ClientSession.h>
#include "muse_audio.h"
struct MuseVoiceIo {
    musegadgets::noise::core::ClientSession &session;
    musegadgets::noise::core::ByteSpan service, envelope;
    bool (*flush)(void *);
    void *context;
};
bool muse_voice_tick(MuseVoiceIo &io, uint32_t session);
void muse_voice_frame(const musegadgets::noise::core::ServiceFrameView &frame);
void muse_voice_disconnected(uint32_t session);
