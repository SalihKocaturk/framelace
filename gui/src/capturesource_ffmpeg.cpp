// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

// Capture card input through FFmpeg's device inputs: DirectShow on Windows,
// which lists USB capture cards (UVC) and OBS's virtual camera alike. Frames
// are decoded (cards send raw YUY2/NV12 or MJPEG) and converted to NV12; the
// card's sound is decoded to 16-bit stereo and handed to the session to play.

#include "capturesource.h"

#include <chiaki/time.h>

#include <QObject>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <thread>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavdevice/avdevice.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <libavutil/time.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

#ifndef FRAMELACE_CAPTURE_FORMAT
#define FRAMELACE_CAPTURE_FORMAT "dshow"
#endif

// av_err2str is a C99 compound literal, not usable from C++
static QString ErrorString(int err)
{
	char buf[AV_ERROR_MAX_STRING_SIZE] = {};
	av_strerror(err, buf, sizeof(buf));
	return QString::fromUtf8(buf);
}

static const AVInputFormat *CaptureFormat()
{
	static std::once_flag once;
	std::call_once(once, [] { avdevice_register_all(); });
	return av_find_input_format(FRAMELACE_CAPTURE_FORMAT);
}

struct DeviceEntry
{
	QString id;
	QString name;
	bool video = false;
	bool audio = false;
};

static QList<DeviceEntry> ListDevices()
{
	QList<DeviceEntry> list;
	const AVInputFormat *fmt = CaptureFormat();
	if(!fmt)
		return list;
	AVDeviceInfoList *devices = nullptr;
	if(avdevice_list_input_sources(fmt, nullptr, nullptr, &devices) < 0 || !devices)
		return list;
	for(int i = 0; i < devices->nb_devices; i++)
	{
		const AVDeviceInfo *d = devices->devices[i];
		DeviceEntry e;
		e.id = QString::fromUtf8(d->device_name);
		e.name = QString::fromUtf8(d->device_description ? d->device_description : d->device_name);
		for(int t = 0; t < d->nb_media_types; t++)
		{
			e.video = e.video || d->media_types[t] == AVMEDIA_TYPE_VIDEO;
			e.audio = e.audio || d->media_types[t] == AVMEDIA_TYPE_AUDIO;
		}
		if(d->nb_media_types == 0)
			e.video = true;
		list.append(e);
	}
	avdevice_free_list_devices(&devices);
	return list;
}

// A USB capture card shows up as a camera and a microphone with related names
// ("USB3 Video" and "Digital Audio Interface (USB3 Video)"). Never fall back to
// another microphone: that would play the room.
static const DeviceEntry *AudioDeviceFor(const QString &video_name, const QList<DeviceEntry> &devices)
{
	for(const DeviceEntry &d : devices)
	{
		if(!d.audio)
			continue;
		if(d.name.contains(video_name, Qt::CaseInsensitive) || video_name.contains(d.name, Qt::CaseInsensitive))
			return &d;
	}
	return nullptr;
}

struct CaptureSource::Impl
{
	std::thread thread;
	std::atomic<bool> stop{false};
	QString device_name;
	QString mode;
	std::mutex mode_mutex;

	void Run(AVFormatContext *ctx, FrameCallback frame_cb, ErrorCallback error_cb, AudioCallback audio_cb);
};

static int InterruptCb(void *opaque)
{
	return static_cast<std::atomic<bool> *>(opaque)->load() ? 1 : 0;
}

static AVCodecContext *OpenDecoder(AVStream *stream)
{
	const AVCodec *codec = avcodec_find_decoder(stream->codecpar->codec_id);
	if(!codec)
		return nullptr;
	AVCodecContext *dec = avcodec_alloc_context3(codec);
	if(!dec)
		return nullptr;
	if(avcodec_parameters_to_context(dec, stream->codecpar) < 0 || avcodec_open2(dec, codec, nullptr) < 0)
	{
		avcodec_free_context(&dec);
		return nullptr;
	}
	return dec;
}

void CaptureSource::Impl::Run(AVFormatContext *ctx, FrameCallback frame_cb, ErrorCallback error_cb, AudioCallback audio_cb)
{
	int video_index = av_find_best_stream(ctx, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
	int audio_index = av_find_best_stream(ctx, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
	AVCodecContext *vdec = video_index >= 0 ? OpenDecoder(ctx->streams[video_index]) : nullptr;
	AVCodecContext *adec = audio_index >= 0 && audio_cb ? OpenDecoder(ctx->streams[audio_index]) : nullptr;
	if(!vdec)
	{
		if(error_cb)
			error_cb(QObject::tr("%1 cannot deliver video frames.").arg(device_name));
		avcodec_free_context(&adec);
		avformat_close_input(&ctx);
		return;
	}

	SwsContext *sws = nullptr;
	SwrContext *swr = nullptr;
	AVPacket *pkt = av_packet_alloc();
	AVFrame *decoded = av_frame_alloc();
	std::vector<int16_t> pcm;
	// Frame times from the device's own timestamps: DirectShow stamps every
	// frame exactly 16.7 ms apart, while the frames reach this thread up to
	// ~6 ms early or late. Map the timestamps onto the app's clock with the
	// smallest delay seen (followed slowly, for clock drift) so frame
	// generation is paced by when the console sent a frame, not by when
	// this thread got it.
	const AVRational us = { 1, 1000000 };
	const AVRational video_tb = ctx->streams[video_index]->time_base;
	int64_t clock_offset_us = 0;
	bool have_offset = false;

	while(!stop.load())
	{
		const int r = av_read_frame(ctx, pkt);
		if(r == AVERROR(EAGAIN))
		{
			av_usleep(1000);
			continue;
		}
		if(r < 0)
		{
			if(!stop.load() && error_cb)
				error_cb(QObject::tr("Capture stopped: %1").arg(ErrorString(r)));
			break;
		}
		const int64_t arrival_us = static_cast<int64_t>(chiaki_time_now_monotonic_us());

		if(pkt->stream_index == video_index && avcodec_send_packet(vdec, pkt) >= 0)
		{
			while(avcodec_receive_frame(vdec, decoded) >= 0)
			{
				int64_t frame_us = arrival_us;
				const int64_t ts = decoded->best_effort_timestamp != AV_NOPTS_VALUE ? decoded->best_effort_timestamp : decoded->pts;
				if(ts != AV_NOPTS_VALUE)
				{
					const int64_t ts_us = av_rescale_q(ts, video_tb, us);
					const int64_t offset = arrival_us - ts_us;
					// First frame, a faster path, or a jump (device restarted its clock)
					if(!have_offset || offset < clock_offset_us || offset - clock_offset_us > 200000)
						clock_offset_us = offset;
					else
						clock_offset_us += 2; // up to 120 us/s of drift at 60 fps
					have_offset = true;
					frame_us = ts_us + clock_offset_us;
				}
				const double arrival = frame_us / 1000000.0;
				AVFrame *out = nullptr;
				if(decoded->format == AV_PIX_FMT_NV12)
				{
					out = av_frame_clone(decoded);
				}
				else
				{
					sws = sws_getCachedContext(sws, decoded->width, decoded->height, static_cast<AVPixelFormat>(decoded->format),
						decoded->width, decoded->height, AV_PIX_FMT_NV12, SWS_POINT, nullptr, nullptr, nullptr);
					out = av_frame_alloc();
					if(sws && out)
					{
						out->format = AV_PIX_FMT_NV12;
						out->width = decoded->width;
						out->height = decoded->height;
						if(av_frame_get_buffer(out, 64) >= 0)
							sws_scale(sws, decoded->data, decoded->linesize, 0, decoded->height, out->data, out->linesize);
						else
							av_frame_free(&out);
					}
					else
						av_frame_free(&out);
				}
				if(out)
				{
					// MJPEG decodes to full range; raw HDMI video is limited range BT.709
					const bool full = decoded->color_range == AVCOL_RANGE_JPEG
						|| decoded->format == AV_PIX_FMT_YUVJ420P || decoded->format == AV_PIX_FMT_YUVJ422P
						|| decoded->format == AV_PIX_FMT_YUVJ444P;
					out->color_range = full ? AVCOL_RANGE_JPEG : AVCOL_RANGE_MPEG;
					out->colorspace = AVCOL_SPC_BT709;
					out->color_primaries = AVCOL_PRI_BT709;
					out->color_trc = AVCOL_TRC_BT709;
					out->chroma_location = AVCHROMA_LOC_LEFT;
					frame_cb(out, arrival);
				}
				av_frame_unref(decoded);
			}
		}
		else if(adec && pkt->stream_index == audio_index && avcodec_send_packet(adec, pkt) >= 0)
		{
			while(avcodec_receive_frame(adec, decoded) >= 0)
			{
				const int rate = decoded->sample_rate;
				if(!swr)
				{
					AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
					if(swr_alloc_set_opts2(&swr, &stereo, AV_SAMPLE_FMT_S16, rate,
							&decoded->ch_layout, static_cast<AVSampleFormat>(decoded->format), rate, 0, nullptr) < 0
						|| swr_init(swr) < 0)
						swr_free(&swr);
				}
				if(swr)
				{
					const int max_out = swr_get_out_samples(swr, decoded->nb_samples);
					pcm.resize(static_cast<size_t>(std::max(max_out, 0)) * 2);
					uint8_t *dst = reinterpret_cast<uint8_t *>(pcm.data());
					const int n = swr_convert(swr, &dst, max_out, decoded->extended_data, decoded->nb_samples);
					if(n > 0)
						audio_cb(pcm.data(), static_cast<size_t>(n), 2, static_cast<unsigned>(rate));
				}
				av_frame_unref(decoded);
			}
		}
		av_packet_unref(pkt);
	}

	av_frame_free(&decoded);
	av_packet_free(&pkt);
	sws_freeContext(sws);
	swr_free(&swr);
	avcodec_free_context(&vdec);
	avcodec_free_context(&adec);
	avformat_close_input(&ctx);
}

bool CaptureSource::Supported()
{
	return CaptureFormat() != nullptr;
}

QList<CaptureDeviceInfo> CaptureSource::AudioDevices()
{
	QList<CaptureDeviceInfo> list;
	for(const DeviceEntry &d : ListDevices())
		if(d.audio)
			list.append({ d.id, d.name });
	return list;
}

QList<CaptureDeviceInfo> CaptureSource::Devices()
{
	QList<CaptureDeviceInfo> list;
	for(const DeviceEntry &d : ListDevices())
		if(d.video)
			list.append({ d.id, d.name });
	return list;
}

CaptureSource::CaptureSource() : impl(new Impl) {}

CaptureSource::~CaptureSource()
{
	Stop();
	delete impl;
}

bool CaptureSource::Start(const QString &device_id, const QString &audio_device_id, FrameCallback frame_cb, ErrorCallback error_cb, AudioCallback audio_cb, QString *error)
{
	Stop();
	const AVInputFormat *fmt = CaptureFormat();
	if(!fmt)
	{
		if(error)
			*error = QObject::tr("Capture cards are not supported on this platform yet.");
		return false;
	}

	const QList<DeviceEntry> devices = ListDevices();
	impl->device_name.clear();
	for(const DeviceEntry &d : devices)
		if(d.video && d.id == device_id)
			impl->device_name = d.name;
	// Inputs that cannot list their devices: take the id as the name
	if(devices.isEmpty())
		impl->device_name = device_id;
	if(impl->device_name.isEmpty())
	{
		if(error)
			*error = QObject::tr("The capture device is not connected.");
		return false;
	}
	const DeviceEntry *audio = nullptr;
	if(audio_cb && audio_device_id.isEmpty())
		audio = AudioDeviceFor(impl->device_name, devices);
	else if(audio_cb && audio_device_id != QLatin1String(AudioNone))
		for(const DeviceEntry &d : devices)
			if(d.audio && d.id == audio_device_id)
				audio = &d;
	const QString audio_id = audio ? audio->id : QString();
	const QString audio_name = audio ? audio->name : QString();

#ifdef _WIN32
	const QString video_url = QStringLiteral("video=%1").arg(device_id);
	QStringList urls;
	if(!audio_id.isEmpty())
		urls.append(video_url + QStringLiteral(":audio=%1").arg(audio_id));
	urls.append(video_url);
#else
	const QStringList urls = { device_id };
#endif

	// Ask for 1080p60 first, then whatever the device gives by default
	struct Attempt { const char *size; const char *rate; };
	const Attempt attempts[] = { { "1920x1080", "60" }, { nullptr, "60" }, { nullptr, nullptr } };
	AVFormatContext *ctx = nullptr;
	int r = AVERROR(EINVAL);
	QString picked;
	bool with_audio = false;
	for(const QString &url : urls)
	for(const Attempt &a : attempts)
	{
		if(r >= 0)
			break;
		ctx = avformat_alloc_context();
		ctx->interrupt_callback.callback = InterruptCb;
		ctx->interrupt_callback.opaque = &impl->stop;
		AVDictionary *opts = nullptr;
		if(a.size)
			av_dict_set(&opts, "video_size", a.size, 0);
		if(a.rate)
			av_dict_set(&opts, "framerate", a.rate, 0);
		// A big real-time buffer so a slow moment does not drop frames inside DirectShow
		av_dict_set(&opts, "rtbufsize", "256M", 0);
		av_dict_set(&opts, "audio_buffer_size", "20", 0);
		r = avformat_open_input(&ctx, url.toUtf8().constData(), fmt, &opts);
		av_dict_free(&opts);
		if(r >= 0)
		{
			picked = QStringLiteral("%1 @ %2").arg(a.size ? a.size : "default size", a.rate ? a.rate : "default rate");
			with_audio = url.contains(QStringLiteral(":audio="));
			break;
		}
		ctx = nullptr; // freed by avformat_open_input on failure
	}
	if(r < 0)
	{
		if(error)
			*error = QObject::tr("Could not open %1: %2").arg(impl->device_name, ErrorString(r));
		return false;
	}
	avformat_find_stream_info(ctx, nullptr);

	QString description = picked;
	const int vi = av_find_best_stream(ctx, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
	if(vi >= 0)
	{
		const AVStream *st = ctx->streams[vi];
		const double fps = av_q2d(st->avg_frame_rate.num ? st->avg_frame_rate : st->r_frame_rate);
		description = QStringLiteral("%1x%2 @ %3 (%4)")
			.arg(st->codecpar->width).arg(st->codecpar->height)
			.arg(fps > 0 && fps <= 240 ? QString::number(fps, 'f', 0) : QStringLiteral("?"))
			.arg(QString::fromUtf8(avcodec_get_name(st->codecpar->codec_id)));
	}
	description += !with_audio ? QStringLiteral(", no sound device found")
		: QStringLiteral(", sound from %1").arg(audio_name);
	{
		std::lock_guard<std::mutex> lock(impl->mode_mutex);
		impl->mode = description;
	}

	impl->stop = false;
	Impl *p = impl;
	impl->thread = std::thread([p, ctx, frame_cb, error_cb, audio_cb]() {
		p->Run(ctx, frame_cb, error_cb, audio_cb);
	});
	return true;
}

void CaptureSource::Stop()
{
	impl->stop = true;
	if(impl->thread.joinable())
		impl->thread.join();
}

bool CaptureSource::WaitingForPermission() const
{
	return false;
}

QString CaptureSource::DeviceName() const
{
	return impl->device_name;
}

QString CaptureSource::ModeDescription() const
{
	std::lock_guard<std::mutex> lock(impl->mode_mutex);
	return impl->mode;
}
