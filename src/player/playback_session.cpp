#include "player/playback_session.h"

#include "player/session_engine.h"

namespace mp {

// 纯转发：把 FFmpeg 相关的类型都关在 SessionEngine 里

PlaybackSession::PlaybackSession(const std::string& path, const SessionOptions& options)
    : engine_(std::make_unique<SessionEngine>(path, options)) {}

PlaybackSession::~PlaybackSession() = default;

void PlaybackSession::start(double start_seconds, float gain) { engine_->start(start_seconds, gain); }

VideoRefresh PlaybackSession::refresh_video(VideoOutput& output) { return engine_->refresh_video(output); }

bool PlaybackSession::finished() const { return engine_->finished(); }

bool PlaybackSession::buffering() const { return engine_->buffering(); }

void PlaybackSession::seek_to(double position_seconds) { engine_->seek_to(position_seconds); }

void PlaybackSession::seek_relative(double delta) { engine_->seek_relative(delta); }

void PlaybackSession::set_paused(bool paused) { engine_->set_paused(paused); }

bool PlaybackSession::paused() const { return engine_->paused(); }

void PlaybackSession::set_gain(float gain) { engine_->set_gain(gain); }

double PlaybackSession::position() const { return engine_->position(); }
double PlaybackSession::buffered_position() const { return engine_->buffered_position(); }

double PlaybackSession::duration() const { return engine_->duration(); }

bool PlaybackSession::seekable() const { return engine_->seekable(); }

bool PlaybackSession::has_audio() const { return engine_->has_audio(); }

bool PlaybackSession::has_video() const { return engine_->has_video(); }

const MediaInfo& PlaybackSession::info() const { return engine_->info(); }

void PlaybackSession::report_sync_stats(double now) { engine_->report_sync_stats(now); }

}  // namespace mp
