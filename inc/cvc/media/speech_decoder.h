/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#ifndef __CVC_MEDIA_SPEECH_DECODER_H__
#define __CVC_MEDIA_SPEECH_DECODER_H__

// The speech service's decoder for recordings that are not WAV (docs/roadmap/ARIADNE_SPEECH.md,
// G1): MP3, Ogg Vorbis and Opus, FLAC, AAC and M4A, and the sound of a video file (MP4, MOV, MKV,
// WebM), decoded by FFmpeg (cvc/media/decoder.h) with no picture decoded, mixed to one channel.

namespace cvc {
class app;
namespace media {

// Make cvcMedia's decoder the one `app`'s speech.transcribe uses for what is not WAV
// (speech_service::set_decoder). Returns false, registering nothing, without FFmpeg. ari and arigl
// call it at setup, beside register_ariadne_player.
bool register_speech_decoder(cvc::app &app);

} // namespace media
} // namespace cvc

#endif // __CVC_MEDIA_SPEECH_DECODER_H__
