// SPDX-License-Identifier: GPL-2.0-or-later
#include "lane-output.hpp"

#include <windows.h>
#include <wincrypt.h>
#include <util/platform.h>
#include <QByteArray>
#include <QUrl>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace stroud {
QString ProtectKey(const QString &key)
{
	if (key.isEmpty()) {
		return {};
	}
	QByteArray plain = key.toUtf8();
	DATA_BLOB input{static_cast<DWORD>(plain.size()), reinterpret_cast<BYTE *>(plain.data())};
	DATA_BLOB encrypted{};
	if (!CryptProtectData(&input, L"StroudBowl stream key", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN,
			      &encrypted)) {
		return {};
	}
	const QByteArray result(reinterpret_cast<char *>(encrypted.pbData), encrypted.cbData);
	SecureZeroMemory(plain.data(), plain.size());
	LocalFree(encrypted.pbData);
	return QString::fromLatin1(result.toBase64());
}

QString UnprotectKey(const QString &key)
{
	auto bytes = QByteArray::fromBase64(key.toLatin1());
	if (bytes.isEmpty()) {
		return {};
	}
	DATA_BLOB input{static_cast<DWORD>(bytes.size()), reinterpret_cast<BYTE *>(bytes.data())};
	DATA_BLOB plain{};
	if (!CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &plain)) {
		return {};
	}
	QString result = QString::fromUtf8(reinterpret_cast<char *>(plain.pbData), plain.cbData);
	SecureZeroMemory(plain.pbData, plain.cbData);
	LocalFree(plain.pbData);
	return result;
}

QString ValidateDestination(const LaneSettings &settings)
{
	const QUrl url(settings.server);
	if (!url.isValid() || url.host().isEmpty() || (url.scheme() != "rtmps" && url.scheme() != "rtmp") ||
	    !url.userInfo().isEmpty() || url.hasQuery() || url.hasFragment()) {
		return "Enter an RTMP or RTMPS server URL without a stream key, query or login.";
	}
	if (settings.key.trimmed().isEmpty()) {
		return "Enter a unique stream key for this lane.";
	}
	for (const QChar c : settings.key + settings.server) {
		if (c.isSpace() || c.category() == QChar::Other_Control) {
			return "The server URL and stream key cannot contain spaces or control characters.";
		}
	}
	if (settings.key.size() > 1024) {
		return "The stream key is too long.";
	}
	return {};
}

QString DefaultEncoder()
{
	for (const char *id : {"obs_nvenc_h264_tex", "jim_nvenc", "obs_qsv11_v2", "obs_x264"}) {
		const char *candidate = nullptr;
		for (size_t i = 0; obs_enum_encoder_types(i, &candidate); i++) {
			if (strcmp(id, candidate) == 0) {
				return id;
			}
		}
	}
	return {};
}

bool LaneAudio::Open(const QString &id, const QString &name)
{
	obs_audio_info info{};
	if (!obs_get_audio_info(&info)) {
		return false;
	}
	channels = get_audio_channels(info.speakers);
	sampleRate = info.samples_per_sec;
	if (id.startsWith("track:")) {
		bool ok = false;
		track = id.mid(6).toInt(&ok) - 1;
		if (!ok || track < 0 || track >= MAX_AUDIO_MIXES) {
			return false;
		}
	} else if (id != "silence") {
		source = OBSSourceAutoRelease(obs_get_source_by_uuid(id.toUtf8().constData()));
		if (!source || !(obs_source_get_output_flags(source) & OBS_SOURCE_AUDIO) ||
		    obs_source_get_type(source) == OBS_SOURCE_TYPE_SCENE) {
			return false;
		}
	}
	const QByteArray label = name.toUtf8();
	audio_output_info ai{};
	ai.name = label.constData();
	ai.samples_per_sec = sampleRate;
	ai.format = AUDIO_FORMAT_FLOAT_PLANAR;
	ai.speakers = info.speakers;
	ai.input_callback = Render;
	ai.input_param = this;
	if (audio_output_open(&audio, &ai) != AUDIO_OUTPUT_SUCCESS) {
		return false;
	}
	if (source) {
		obs_source_inc_active(source);
		sourceAttached = true;
		obs_source_add_audio_capture_callback(source, CaptureSource, this);
	}
	if (track >= 0) {
		obs_add_raw_audio_callback(static_cast<size_t>(track), nullptr, CaptureTrack, this);
		trackAttached = true;
	}
	return true;
}

LaneAudio::~LaneAudio()
{
	if (sourceAttached) {
		obs_source_remove_audio_capture_callback(source, CaptureSource, this);
		obs_source_dec_active(source);
	}
	if (trackAttached) {
		obs_remove_raw_audio_callback(static_cast<size_t>(track), CaptureTrack, this);
	}
	if (audio) {
		audio_output_close(audio);
	}
}

void LaneAudio::SetVolume(int volume, bool mute)
{
	gain.store(static_cast<float>(volume) / 100.0f);
	muted.store(mute);
}

void LaneAudio::Push(const audio_data *data, bool silent, float sourceGain)
{
	if (!data->frames || data->frames > sampleRate) {
		return;
	}
	Packet packet;
	packet.frames = data->frames;
	for (size_t ch = 0; ch < channels; ++ch) {
		packet.samples[ch].resize(data->frames, 0.0f);
		if (!silent && data->data[ch]) {
			const auto *samples = reinterpret_cast<const float *>(data->data[ch]);
			for (uint32_t i = 0; i < data->frames; ++i) {
				packet.samples[ch][i] = samples[i] * sourceGain;
			}
		}
	}
	std::lock_guard<std::mutex> lock(mutex);
	// Keep latency bounded after a stalled source; do not replay seconds of old audio.
	while (!packets.empty() && buffered + packet.frames > sampleRate / 4) {
		buffered -= packets.front().frames - packets.front().offset;
		packets.pop_front();
	}
	buffered += packet.frames;
	packets.push_back(std::move(packet));
}

void LaneAudio::CaptureSource(void *data, obs_source_t *source, const audio_data *audio, bool mute)
{
	static_cast<LaneAudio *>(data)->Push(audio, mute, obs_source_get_volume(source));
}

void LaneAudio::CaptureTrack(void *data, size_t, audio_data *audio)
{
	static_cast<LaneAudio *>(data)->Push(audio, false, 1.0f);
}

bool LaneAudio::Render(void *data, uint64_t start, uint64_t, uint64_t *timestamp, uint32_t mixers,
		       audio_output_data *mixes)
{
	auto &self = *static_cast<LaneAudio *>(data);
	*timestamp = start;
	std::lock_guard<std::mutex> lock(self.mutex);
	size_t offset = 0;
	float level = 0.0f;
	const float gain = self.muted.load() ? 0.0f : self.gain.load();
	while (offset < AUDIO_OUTPUT_FRAMES && !self.packets.empty()) {
		auto &packet = self.packets.front();
		const size_t count = std::min(size_t(AUDIO_OUTPUT_FRAMES) - offset, packet.frames - packet.offset);
		for (size_t ch = 0; ch < self.channels; ++ch) {
			for (size_t i = 0; i < count; ++i) {
				const float value =
					std::clamp(packet.samples[ch][packet.offset + i] * gain, -1.0f, 1.0f);
				level = std::max(level, std::abs(value));
				for (size_t mix = 0; mix < MAX_AUDIO_MIXES; ++mix) {
					if (mixers & (1u << mix)) {
						mixes[mix].data[ch][offset + i] = value;
					}
				}
			}
		}
		packet.offset += count;
		self.buffered -= count;
		offset += count;
		if (packet.offset == packet.frames) {
			self.packets.pop_front();
		}
	}
	self.peak.store(level);
	return true;
}

LaneOutput::~LaneOutput()
{
	Stop();
}

bool LaneOutput::Busy() const
{
	const auto current = state.load();
	return current == LaneState::Connecting || current == LaneState::Live || current == LaneState::Reconnecting ||
	       current == LaneState::Stopping;
}

bool LaneOutput::Fail(const QString &message)
{
	error = message;
	Release();
	state.store(LaneState::Error);
	return false;
}

bool LaneOutput::Start(const LaneSettings &config)
{
	if (Busy()) {
		return false;
	}
	Release();
	settings = config;
	error.clear();
	kbps = 0;
	dropped = 0;
	elapsed = 0;
	previousBytes = 0;
	liveSince = 0;
	previousTime = os_gettime_ns();
	requestedStop.store(false);
	stopped.store(false);
	stopCode.store(0);

	const QString invalid = ValidateDestination(settings);
	if (!invalid.isEmpty()) {
		return Fail(invalid);
	}
	scene = OBSSourceAutoRelease(obs_get_source_by_uuid(settings.sceneUuid.toUtf8().constData()));
	if (!scene || obs_source_removed(scene) || obs_source_get_type(scene) != OBS_SOURCE_TYPE_SCENE) {
		return Fail("Choose an existing OBS scene for this lane.");
	}

	obs_video_info vi{};
	if (!obs_get_video_info(&vi)) {
		return Fail("OBS video is not ready.");
	}
	vi.output_width = static_cast<uint32_t>(settings.width);
	vi.output_height = static_cast<uint32_t>(settings.height);
	vi.output_format = VIDEO_FORMAT_NV12;
	vi.colorspace = VIDEO_CS_709;
	vi.range = VIDEO_RANGE_PARTIAL;

	view = obs_view_create();
	obs_view_set_source(view, 0, scene);
	video_t *video = obs_view_add2(view, &vi);
	if (!video) {
		return Fail("Could not create this lane's video output.");
	}
	audio = std::make_unique<LaneAudio>();
	if (!audio->Open(settings.audioId, settings.name)) {
		return Fail("The selected audio source is unavailable. Choose a source, audio mix or silence.");
	}
	audio->SetVolume(settings.volume, settings.muted);

	OBSDataAutoRelease vs = obs_encoder_defaults(settings.encoder.toUtf8().constData());
	if (!vs) {
		return Fail("This encoder is unavailable. Open Configure and select an installed H.264 encoder.");
	}
	obs_data_set_string(vs, "rate_control", "CBR");
	obs_data_set_int(vs, "bitrate", settings.bitrate);
	obs_data_set_int(vs, "keyint_sec", 2);
	obs_data_set_bool(vs, "lookahead", false);
	obs_data_set_bool(vs, "psycho_aq", false);
	obs_data_set_string(vs, "multipass", "disabled");
	if (settings.encoder.contains("nvenc")) {
		obs_data_set_string(vs, "preset", "p4");
		obs_data_set_string(vs, "preset2", "p4");
	} else if (settings.encoder == "obs_x264") {
		obs_data_set_string(vs, "preset", "veryfast");
	}
	const QByteArray name = settings.name.toUtf8();
	videoEncoder = obs_video_encoder_create(settings.encoder.toUtf8().constData(), name.constData(), vs, nullptr);
	if (!videoEncoder) {
		return Fail("Could not create the video encoder.");
	}
	obs_encoder_set_video(videoEncoder, video);
	if (settings.fpsDivisor < 1 || settings.fpsDivisor > MaxFpsDivisor ||
	    !obs_encoder_set_frame_rate_divisor(videoEncoder, static_cast<uint32_t>(settings.fpsDivisor))) {
		return Fail("Could not apply the frame rate. Check this lane in Stream settings.");
	}

	OBSDataAutoRelease as = obs_data_create();
	obs_data_set_int(as, "bitrate", 160);
	audioEncoder = obs_audio_encoder_create("ffmpeg_aac", name.constData(), as, 0, nullptr);
	if (!audioEncoder) {
		return Fail("The AAC audio encoder is unavailable.");
	}
	obs_encoder_set_audio(audioEncoder, audio->Get());

	OBSDataAutoRelease ss = obs_data_create();
	obs_data_set_string(ss, "server", settings.server.toUtf8().constData());
	obs_data_set_string(ss, "key", settings.key.toUtf8().constData());
	service = obs_service_create("rtmp_custom", name.constData(), ss, nullptr);
	OBSDataAutoRelease os = obs_data_create();
	obs_data_set_int(os, "max_shutdown_time_sec", 5);
	output = obs_output_create("rtmp_output", name.constData(), os, nullptr);
	if (!service || !output) {
		return Fail("OBS's RTMP streaming modules are unavailable.");
	}
	obs_output_set_service(output, service);
	obs_output_set_video_encoder(output, videoEncoder);
	obs_output_set_audio_encoder(output, audioEncoder, 0);
	obs_output_set_reconnect_settings(output, 60, 3);
	signal_handler_connect(obs_output_get_signal_handler(output), "start", Started, this);
	signal_handler_connect(obs_output_get_signal_handler(output), "stop", Stopped, this);
	state.store(LaneState::Connecting);
	if (!obs_output_start(output)) {
		return Fail("Could not start encoding. Check OBS's log, GPU capacity and encoder settings.");
	}
	return true;
}

void LaneOutput::Started(void *data, calldata_t *)
{
	auto &self = *static_cast<LaneOutput *>(data);
	if (!self.requestedStop.load()) {
		self.state.store(LaneState::Live);
	}
}

void LaneOutput::Stopped(void *data, calldata_t *cd)
{
	auto &self = *static_cast<LaneOutput *>(data);
	self.stopCode.store(static_cast<int>(calldata_int(cd, "code")));
	self.stopped.store(true);
}

void LaneOutput::Tick()
{
	if (!output) {
		return;
	}
	if (stopped.load()) {
		const bool failed = !requestedStop.load() && stopCode.load() != OBS_OUTPUT_SUCCESS;
		if (failed) {
			error = QString::fromUtf8(obs_output_get_last_error(output));
			if (error.isEmpty()) {
				error = QString("Stream stopped (code %1). Check the key, connection and encoder.")
						.arg(stopCode.load());
			}
			if (!settings.key.isEmpty()) {
				error.replace(settings.key, "[hidden]");
			}
		}
		Release();
		state.store(failed ? LaneState::Error : LaneState::Idle);
		return;
	}
	if ((scene && obs_source_removed(scene)) || (audio && audio->SourceRemoved())) {
		Stop();
		error = "A selected scene or audio source was removed. Configure this lane again.";
		state.store(LaneState::Error);
		return;
	}
	if (obs_output_reconnecting(output)) {
		state.store(LaneState::Reconnecting);
	} else if (state.load() == LaneState::Reconnecting && obs_output_active(output)) {
		state.store(LaneState::Live);
	}
	const uint64_t now = os_gettime_ns();
	const uint64_t bytes = obs_output_get_total_bytes(output);
	if (now > previousTime && bytes >= previousBytes) {
		kbps = double(bytes - previousBytes) * 8.0 * 1000000.0 / double(now - previousTime);
	} else {
		kbps = 0;
	}
	previousTime = now;
	previousBytes = bytes;
	if (state.load() == LaneState::Live && !liveSince) {
		liveSince = now;
	}
	if (liveSince) {
		elapsed = static_cast<int>((now - liveSince) / 1000000000ULL);
	}
	dropped = obs_output_get_frames_dropped(output);
}

void LaneOutput::Release()
{
	if (output) {
		signal_handler_disconnect(obs_output_get_signal_handler(output), "start", Started, this);
		signal_handler_disconnect(obs_output_get_signal_handler(output), "stop", Stopped, this);
		obs_output_force_stop(output);
		obs_output_release(output);
		output = nullptr;
	}
	if (videoEncoder) {
		obs_encoder_release(videoEncoder);
	}
	if (audioEncoder) {
		obs_encoder_release(audioEncoder);
	}
	videoEncoder = nullptr;
	audioEncoder = nullptr;
	if (service) {
		obs_service_release(service);
	}
	service = nullptr;
	audio.reset();
	if (view) {
		obs_view_remove(view);
		obs_view_set_source(view, 0, nullptr);
		obs_view_destroy(view);
		view = nullptr;
	}
	scene = nullptr;
	settings.key.clear();
}

void LaneOutput::SwitchScene(obs_source_t *next)
{
	if (view && next) {
		obs_view_set_source(view, 0, next);
		scene = next;
	}
}

void LaneOutput::Stop()
{
	requestedStop.store(true);
	state.store(LaneState::Stopping);
	Release();
	state.store(LaneState::Idle);
	kbps = 0;
}

void LaneOutput::SetVolume(int volume, bool mute)
{
	if (audio) {
		audio->SetVolume(volume, mute);
	}
}
} // namespace stroud
