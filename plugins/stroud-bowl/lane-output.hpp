// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <obs.hpp>
#include <QString>
#include <atomic>
#include <array>
#include <deque>
#include <mutex>
#include <memory>
#include <vector>

namespace stroud {

inline constexpr int MaxFpsDivisor = 6;

struct LaneSettings {
	QString name;
	QString sceneUuid;
	QString audioId = "silence";
	QString encoder = "obs_nvenc_h264_tex";
	QString server = "rtmps://a.rtmps.youtube.com/live2";
	QString key;
	int width = 1920;
	int height = 1080;
	int bitrate = 8000;
	int fpsDivisor = 1;
	int volume = 100;
	bool muted = false;
};

QString ProtectKey(const QString &key);
QString UnprotectKey(const QString &key);
QString ValidateDestination(const LaneSettings &settings);
QString DefaultEncoder();

// A separate audio output keeps lane gain and mute independent of OBS's main mix.
class LaneAudio {
	struct Packet {
		std::array<std::vector<float>, MAX_AUDIO_CHANNELS> samples;
		size_t offset = 0;
		size_t frames = 0;
	};
	std::mutex mutex;
	std::deque<Packet> packets;
	size_t buffered = 0;
	size_t channels = 0;
	uint32_t sampleRate = 48000;
	audio_t *audio = nullptr;
	OBSSource source;
	int track = -1;
	bool sourceAttached = false;
	bool trackAttached = false;
	std::atomic<float> gain{1.0f};
	std::atomic<bool> muted{false};
	std::atomic<float> peak{0.0f};

	void Push(const audio_data *data, bool silent, float sourceGain);
	static void CaptureSource(void *, obs_source_t *, const audio_data *, bool);
	static void CaptureTrack(void *, size_t, audio_data *);
	static bool Render(void *, uint64_t, uint64_t, uint64_t *, uint32_t, audio_output_data *);

public:
	LaneAudio() = default;
	~LaneAudio();
	bool Open(const QString &id, const QString &name);
	void SetVolume(int volume, bool mute);
	audio_t *Get() const { return audio; }
	float Peak() { return peak.exchange(0.0f); }
	bool SourceRemoved() const { return source && obs_source_removed(source); }
};

enum class LaneState { Idle, Connecting, Live, Reconnecting, Stopping, Error };

class LaneOutput {
	obs_view_t *view = nullptr;
	OBSSource scene;
	std::unique_ptr<LaneAudio> audio;
	obs_encoder_t *videoEncoder = nullptr;
	obs_encoder_t *audioEncoder = nullptr;
	obs_service_t *service = nullptr;
	obs_output_t *output = nullptr;
	std::atomic<LaneState> state{LaneState::Idle};
	std::atomic<bool> requestedStop{false};
	std::atomic<bool> stopped{false};
	std::atomic<int> stopCode{0};
	uint64_t previousBytes = 0;
	uint64_t previousTime = 0;
	uint64_t liveSince = 0;
	LaneSettings settings;
	QString error;

	static void Started(void *, calldata_t *);
	static void Stopped(void *, calldata_t *);
	void Release();
	bool Fail(const QString &message);

public:
	~LaneOutput();
	bool Start(const LaneSettings &config);
	void SwitchScene(obs_source_t *next);
	void Stop();
	void Tick();
	void SetVolume(int volume, bool mute);
	LaneState State() const { return state.load(); }
	bool Busy() const;
	QString Error() const { return error; }
	double kbps = 0.0;
	int dropped = 0;
	int elapsed = 0;
	float Peak() { return audio ? audio->Peak() : 0.0f; }
};
} // namespace stroud
