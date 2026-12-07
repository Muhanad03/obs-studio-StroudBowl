// SPDX-License-Identifier: GPL-2.0-or-later
// Integration test: real H.264/AAC over five loopback RTMP connections.
#include "../lane-output.hpp"
#include <obs-module.h>
#include <util/platform.h>
#include <QCoreApplication>
#include <QDir>
#include <thread>
#include <atomic>
#include <cstdio>
#include <cmath>
#include <chrono>
extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
}

struct Tone {
	obs_source_t *source;
	std::atomic<bool> running{true};
	std::thread thread;
	Tone(obs_source_t *s, double hz)
		: source(s),
		  thread([this, hz] {
			  uint64_t frame = 0;
			  auto next = std::chrono::steady_clock::now();
			  while (running.load()) {
				  std::array<float, 480> buffer{};
				  for (size_t i = 0; i < buffer.size(); ++i) {
					  buffer[i] = float(
						  0.2 * std::sin(6.283185307179586 * hz * double(frame++) / 48000.0));
				  }
				  obs_source_audio audio{};
				  audio.data[0] = reinterpret_cast<const uint8_t *>(buffer.data());
				  audio.data[1] = audio.data[0];
				  audio.frames = 480;
				  audio.speakers = SPEAKERS_STEREO;
				  audio.format = AUDIO_FORMAT_FLOAT_PLANAR;
				  audio.samples_per_sec = 48000;
				  audio.timestamp = os_gettime_ns();
				  obs_source_output_audio(source, &audio);
				  next += std::chrono::milliseconds(10);
				  std::this_thread::sleep_until(next);
			  }
		  })
	{
	}
	~Tone()
	{
		running.store(false);
		thread.join();
	}
};

struct Receiver {
	std::atomic<bool> quit{false};
	std::atomic<int> audioFrames{0}, videoFrames{0};
	std::atomic<double> frequency{0}, rms{0}, luma{0};
	std::atomic<double> receivedFps{0};
	int port;
	std::thread thread;
	explicit Receiver(int p) : port(p), thread([this] { Run(); }) {}
	~Receiver()
	{
		quit.store(true);
		if (thread.joinable()) {
			thread.join();
		}
	}
	void Run()
	{
		auto *format = avformat_alloc_context();
		format->interrupt_callback = {[](void *p) { return static_cast<Receiver *>(p)->quit.load() ? 1 : 0; },
					      this};
		AVDictionary *options = nullptr;
		av_dict_set(&options, "listen", "1", 0);
		av_dict_set(&options, "timeout", "15", 0);
		std::string address = "rtmp://127.0.0.1:" + std::to_string(port) + "/live/test";
		const int opened = avformat_open_input(&format, address.c_str(), nullptr, &options);
		av_dict_free(&options);
		if (opened < 0) {
			if (format) {
				avformat_free_context(format);
			}
			return;
		}
		std::array<AVCodecContext *, 8> decoders{};
		auto *packet = av_packet_alloc();
		auto *frame = av_frame_alloc();
		int64_t firstVideoDts = AV_NOPTS_VALUE;
		int timestampedPackets = 0;
		while (!quit.load() && av_read_frame(format, packet) >= 0) {
			const int index = packet->stream_index;
			if (index >= 0 && index < int(decoders.size())) {
				auto *parameters = format->streams[index]->codecpar;
				if (parameters->codec_type == AVMEDIA_TYPE_VIDEO && packet->dts != AV_NOPTS_VALUE) {
					if (firstVideoDts == AV_NOPTS_VALUE) {
						firstVideoDts = packet->dts;
					}
					double seconds = (packet->dts - firstVideoDts) *
							 av_q2d(format->streams[index]->time_base);
					if (seconds > 0) {
						receivedFps.store(timestampedPackets / seconds);
					}
					++timestampedPackets;
				}
				auto *&decoder = decoders[index];
				if (!decoder) {
					auto *codec = avcodec_find_decoder(parameters->codec_id);
					if (codec) {
						decoder = avcodec_alloc_context3(codec);
						avcodec_parameters_to_context(decoder, parameters);
						if (avcodec_open2(decoder, codec, nullptr) < 0) {
							avcodec_free_context(&decoder);
						}
					}
				}
				if (decoder && avcodec_send_packet(decoder, packet) >= 0) {
					while (avcodec_receive_frame(decoder, frame) >= 0) {
						if (parameters->codec_type == AVMEDIA_TYPE_AUDIO &&
						    frame->format == AV_SAMPLE_FMT_FLTP) {
							auto *samples = reinterpret_cast<float *>(frame->data[0]);
							double squares = 0;
							int crossings = 0;
							for (int i = 0; i < frame->nb_samples; ++i) {
								squares += samples[i] * samples[i];
								if (i && samples[i - 1] <= 0 && samples[i] > 0) {
									++crossings;
								}
							}
							rms.store(std::sqrt(squares / frame->nb_samples));
							frequency.store(double(crossings) * frame->sample_rate /
									frame->nb_samples);
							audioFrames.fetch_add(1);
						} else if (parameters->codec_type == AVMEDIA_TYPE_VIDEO) {
							luma.store(
								frame->data[0][(frame->height / 2) * frame->linesize[0] +
									       frame->width / 2]);
							videoFrames.fetch_add(1);
						}
						av_frame_unref(frame);
					}
				}
			}
			av_packet_unref(packet);
		}
		av_packet_free(&packet);
		av_frame_free(&frame);
		for (auto *decoder : decoders) {
			if (decoder) {
				avcodec_free_context(&decoder);
			}
		}
		avformat_close_input(&format);
	}
};

static bool Check(bool passed, const char *message)
{
	std::printf("%s: %s\n", passed ? "PASS" : "FAIL", message);
	std::fflush(stdout);
	return passed;
}

int main(int argc, char **argv)
{
	QCoreApplication app(argc, argv);
	const bool mixedFps = app.arguments().contains("--mixed-fps");
	const bool hardware = app.arguments().contains("--nvenc");
	const uint32_t width = hardware ? 1920 : 640;
	const uint32_t height = hardware ? 1080 : 360;
	QDir::setCurrent(QCoreApplication::applicationDirPath());
	bool ok = true;
	const QString secret = "synthetic-test-key";
	ok &= Check(stroud::UnprotectKey(stroud::ProtectKey(secret)) == secret, "Windows encrypted key round trip");
	stroud::LaneSettings invalid;
	invalid.key = secret;
	invalid.server = "https://example.com";
	ok &= Check(!stroud::ValidateDestination(invalid).isEmpty(), "reject non-RTMP destinations");

	if (!obs_startup("en-US", nullptr, nullptr)) {
		return 2;
	}
	// libobs resolves its data directory from the portable runtime.
	obs_audio_info ai{48000, SPEAKERS_STEREO};
	if (!obs_reset_audio(&ai)) {
		return 2;
	}
	obs_video_info vi{};
	vi.graphics_module = "libobs-d3d11";
	vi.fps_num = mixedFps ? 60 : 30;
	vi.fps_den = 1;
	vi.base_width = vi.output_width = width;
	vi.base_height = vi.output_height = height;
	vi.output_format = VIDEO_FORMAT_NV12;
	vi.gpu_conversion = true;
	vi.colorspace = VIDEO_CS_709;
	vi.range = VIDEO_RANGE_PARTIAL;
	vi.scale_type = OBS_SCALE_BILINEAR;
	if (obs_reset_video(&vi) != OBS_VIDEO_SUCCESS) {
		return 2;
	}
	for (const char *name : {"image-source", "obs-x264", "obs-ffmpeg", "obs-outputs", "rtmp-services"}) {
		obs_module_t *module = nullptr;
		const QString dll = QString("../../core/%1/%1.dll").arg(name);
		const QString data = QString("../../core/%1/data").arg(name);
		if (obs_open_module(&module, dll.toUtf8().constData(), data.toUtf8().constData()) != MODULE_SUCCESS ||
		    !obs_init_module(module)) {
			return 2;
		}
	}
	if (hardware) {
		obs_module_t *module = nullptr;
		if (obs_open_module(&module, "../../core/obs-nvenc/obs-nvenc.dll", "../../core/obs-nvenc/data") !=
			    MODULE_SUCCESS ||
		    !obs_init_module(module)) {
			return 2;
		}
	}
	obs_source_info tone{};
	tone.id = "stroudbowl_test_tone";
	tone.type = OBS_SOURCE_TYPE_INPUT;
	tone.output_flags = OBS_SOURCE_AUDIO;
	tone.get_name = [](void *) {
		return "Test tone";
	};
	tone.create = [](obs_data_t *s, obs_source_t *source) -> void * {
		return new Tone(source, obs_data_get_double(s, "frequency"));
	};
	tone.destroy = [](void *data) {
		delete static_cast<Tone *>(data);
	};
	obs_register_source(&tone);

	{
		constexpr size_t streamCount = 6;
		constexpr std::array<int, streamCount> divisors{1, 2, 4, 2, 4, 2};
		std::array<std::unique_ptr<Receiver>, streamCount> receivers;
		std::array<OBSSceneAutoRelease, streamCount> scenes;
		std::array<OBSSource, streamCount> sounds;
		std::array<stroud::LaneOutput, streamCount> lanes;
		for (size_t i = 0; i < streamCount; ++i) {
			receivers[i] = std::make_unique<Receiver>(19360 + int(i));
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		for (size_t i = 0; i < streamCount; ++i) {
			const QByteArray name = QString("Test lane %1").arg(i + 1).toUtf8();
			scenes[i] = obs_scene_create(name.constData());
			OBSDataAutoRelease colorSettings = obs_data_create();
			const uint32_t gray = uint32_t(30 + i * 45);
			obs_data_set_int(colorSettings, "color", 0xff000000u | gray | (gray << 8) | (gray << 16));
			obs_data_set_int(colorSettings, "width", width);
			obs_data_set_int(colorSettings, "height", height);
			OBSSourceAutoRelease color =
				obs_source_create("color_source_v3", name.constData(), colorSettings, nullptr);
			obs_scene_add(scenes[i], color);
			OBSDataAutoRelease soundSettings = obs_data_create();
			obs_data_set_double(soundSettings, "frequency", 300.0 + double(i) * 200.0);
			sounds[i] = OBSSourceAutoRelease(
				obs_source_create("stroudbowl_test_tone", name.constData(), soundSettings, nullptr));
			stroud::LaneSettings settings;
			settings.name = QString::fromUtf8(name);
			settings.sceneUuid = obs_source_get_uuid(obs_scene_get_source(scenes[i]));
			settings.audioId = obs_source_get_uuid(sounds[i]);
			settings.encoder = hardware ? "obs_nvenc_h264_tex" : "obs_x264";
			settings.width = int(width);
			settings.height = int(height);
			settings.fpsDivisor = mixedFps ? divisors[i] : 1;
			settings.bitrate = hardware ? 8000 : 1000;
			settings.server = QString("rtmp://127.0.0.1:%1/live").arg(19360 + i);
			settings.key = "test";
			ok &= Check(lanes[i].Start(settings), name.constData());
		}
		auto pump = [&](int milliseconds) {
			for (int t = 0; t < milliseconds; t += 100) {
				QCoreApplication::processEvents();
				for (auto &lane : lanes) {
					lane.Tick();
				}
				std::this_thread::sleep_for(std::chrono::milliseconds(100));
			}
		};
		pump(6500);
		for (size_t i = 0; i < streamCount; ++i) {
			auto &r = *receivers[i];
			std::printf("Lane %zu: video=%d audio=%d Hz=%.1f RMS=%.4f luma=%.1f\n", i + 1,
				    r.videoFrames.load(), r.audioFrames.load(), r.frequency.load(), r.rms.load(),
				    r.luma.load());
			double expectedFps = double(vi.fps_num) / vi.fps_den / (mixedFps ? divisors[i] : 1);
			std::printf("Lane %zu: received %.2f fps, expected %.2f fps\n", i + 1, r.receivedFps.load(),
				    expectedFps);
			ok &= Check(std::abs(r.receivedFps.load() - expectedFps) < expectedFps * 0.05,
				    "lane RTMP timestamps follow its selected FPS");
			ok &= Check(lanes[i].State() == stroud::LaneState::Live && r.videoFrames > 30 &&
					    r.audioFrames > 30,
				    "lane delivers real H.264 and AAC over RTMP");
			ok &= Check(std::abs(r.frequency.load() - (300.0 + double(i) * 200.0)) < 65.0,
				    "lane carries its own audio frequency");
			if (i) {
				ok &= Check(r.luma.load() > receivers[i - 1]->luma.load() + 20,
					    "lane carries its own video");
			}
		}
		lanes[0].SwitchScene(obs_scene_get_source(scenes.back()));
		pump(1000);
		ok &= Check(std::abs(receivers[0]->luma.load() - receivers.back()->luma.load()) < 5 &&
				    receivers[1]->luma.load() < receivers.back()->luma.load() - 20 &&
				    std::abs(receivers[0]->frequency.load() - 300.0) < 65.0 &&
				    lanes[0].State() == stroud::LaneState::Live,
			    "live scene switch preserves stream and lane audio");
		lanes[0].SetVolume(100, true);
		lanes[1].SetVolume(50, false);
		pump(2000);
		ok &= Check(receivers[0]->rms < 0.002, "mute silences only lane 1");
		ok &= Check(receivers[1]->rms > 0.055 && receivers[1]->rms < 0.09, "lane 2 volume halves amplitude");
		ok &= Check(receivers[2]->rms > 0.12, "other lanes retain their audio");

		receivers[3]->quit.store(true);
		receivers[3].reset();
		pump(1000);
		receivers[3] = std::make_unique<Receiver>(19363);
		pump(6000);
		ok &= Check(lanes[3].State() == stroud::LaneState::Live && receivers[3]->videoFrames > 15,
			    "lane reconnects after receiver interruption");
		obs_source_remove(sounds[2]);
		pump(500);
		ok &= Check(lanes[2].State() == stroud::LaneState::Error && lanes[4].State() == stroud::LaneState::Live,
			    "removing one lane's audio source stops only that lane");

		lanes[0].Stop();
		const int before = receivers[4]->videoFrames;
		pump(1000);
		ok &= Check(lanes[0].State() == stroud::LaneState::Idle && receivers[4]->videoFrames > before + 10,
			    "stopping one lane leaves others streaming");
		for (auto &lane : lanes) {
			lane.Stop();
		}
		for (auto &r : receivers) {
			r->quit.store(true);
		}
	}
	obs_enum_scenes(
		[](void *, obs_source_t *source) {
			obs_source_remove(source);
			return true;
		},
		nullptr);
	obs_enum_sources(
		[](void *, obs_source_t *source) {
			obs_source_remove(source);
			return true;
		},
		nullptr);
	while (obs_wait_for_destroy_queue()) {
	}

	obs_shutdown();
	std::printf("RESULT: %s\n", ok ? "PASS" : "FAIL");
	return ok ? 0 : 1;
}
