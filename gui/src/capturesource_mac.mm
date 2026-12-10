// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

// Capture card input on macOS through AVFoundation. Frames come out as NV12 in
// system memory, the same shape the Remote Play decoder hands to the renderer.
// Compiled with ARC.

#import <AVFoundation/AVFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>

#include "capturesource.h"

#include <QObject>

#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>

// FFmpeg's enum AVMediaType clashes with AVFoundation's AVMediaType in C++
#define AVMediaType FFmpegAVMediaType
extern "C" {
#include <libavutil/frame.h>
#include <libavutil/pixfmt.h>
}
#undef AVMediaType

struct CaptureCallbacks
{
	std::mutex mutex;
	bool active = false;
	CaptureSource::FrameCallback frame_cb;
	CaptureSource::ErrorCallback error_cb;

	void Error(const QString &message)
	{
		CaptureSource::ErrorCallback cb;
		{
			std::lock_guard<std::mutex> lock(mutex);
			if(!active)
				return;
			cb = error_cb;
		}
		if(cb)
			cb(message);
	}
};

static AVFrame *FrameFromPixelBuffer(CVPixelBufferRef pb)
{
	const OSType fmt = CVPixelBufferGetPixelFormatType(pb);
	const bool full_range = fmt == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange;
	if(!full_range && fmt != kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange)
		return nullptr;
	if(CVPixelBufferGetPlaneCount(pb) != 2)
		return nullptr;

	const int width = static_cast<int>(CVPixelBufferGetWidth(pb));
	const int height = static_cast<int>(CVPixelBufferGetHeight(pb));
	if(width <= 0 || height <= 0)
		return nullptr;

	AVFrame *frame = av_frame_alloc();
	if(!frame)
		return nullptr;
	frame->format = AV_PIX_FMT_NV12;
	frame->width = width;
	frame->height = height;
	frame->color_range = full_range ? AVCOL_RANGE_JPEG : AVCOL_RANGE_MPEG;
	// HDMI from a console at 720p and up is BT.709
	frame->colorspace = AVCOL_SPC_BT709;
	frame->color_primaries = AVCOL_PRI_BT709;
	frame->color_trc = AVCOL_TRC_BT709;
	frame->chroma_location = AVCHROMA_LOC_LEFT;
	if(av_frame_get_buffer(frame, 64) < 0)
	{
		av_frame_free(&frame);
		return nullptr;
	}

	if(CVPixelBufferLockBaseAddress(pb, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess)
	{
		av_frame_free(&frame);
		return nullptr;
	}
	for(int plane = 0; plane < 2; plane++)
	{
		const uint8_t *src = static_cast<const uint8_t *>(CVPixelBufferGetBaseAddressOfPlane(pb, plane));
		const size_t src_stride = CVPixelBufferGetBytesPerRowOfPlane(pb, plane);
		const int rows = plane == 0 ? height : (height + 1) / 2;
		// NV12: the chroma plane is width bytes wide as well (interleaved U and V)
		const size_t row_bytes = static_cast<size_t>(plane == 0 ? width : ((width + 1) / 2) * 2);
		uint8_t *dst = frame->data[plane];
		const size_t dst_stride = static_cast<size_t>(frame->linesize[plane]);
		if(!src)
		{
			CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
			av_frame_free(&frame);
			return nullptr;
		}
		for(int y = 0; y < rows; y++)
			std::memcpy(dst + y * dst_stride, src + y * src_stride, std::min(row_bytes, std::min(src_stride, dst_stride)));
	}
	CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
	return frame;
}

@interface FramelaceCaptureDelegate : NSObject <AVCaptureVideoDataOutputSampleBufferDelegate>
{
	@public std::shared_ptr<CaptureCallbacks> callbacks;
}
@end

@implementation FramelaceCaptureDelegate
- (void)captureOutput:(AVCaptureOutput *)output didOutputSampleBuffer:(CMSampleBufferRef)sampleBuffer fromConnection:(AVCaptureConnection *)connection
{
	(void)output;
	(void)connection;
	std::shared_ptr<CaptureCallbacks> cbs = callbacks;
	if(!cbs)
		return;
	CaptureSource::FrameCallback cb;
	{
		std::lock_guard<std::mutex> lock(cbs->mutex);
		if(!cbs->active)
			return;
		cb = cbs->frame_cb;
	}
	CVImageBufferRef image = CMSampleBufferGetImageBuffer(sampleBuffer);
	if(!image || !cb)
		return;
	AVFrame *frame = FrameFromPixelBuffer(image);
	if(!frame)
		return;
	const CMTime t = CMSampleBufferGetPresentationTimeStamp(sampleBuffer);
	double pts = CMTimeGetSeconds(CMTIME_IS_NUMERIC(t) ? t : CMClockGetTime(CMClockGetHostTimeClock()));
	cb(frame, pts);
}
@end

static NSArray<AVCaptureDevice *> *VideoDevices()
{
	NSMutableArray<AVCaptureDeviceType> *types = [NSMutableArray array];
	if(@available(macOS 14.0, *))
		[types addObject:AVCaptureDeviceTypeExternal];
	else
	{
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
		[types addObject:AVCaptureDeviceTypeExternalUnknown];
#pragma clang diagnostic pop
	}
	[types addObject:AVCaptureDeviceTypeBuiltInWideAngleCamera];
	if(@available(macOS 14.0, *))
		[types addObject:AVCaptureDeviceTypeContinuityCamera];
	AVCaptureDeviceDiscoverySession *discovery = [AVCaptureDeviceDiscoverySession
		discoverySessionWithDeviceTypes:types
		mediaType:AVMediaTypeVideo
		position:AVCaptureDevicePositionUnspecified];
	return discovery.devices;
}

static NSArray<AVCaptureDevice *> *AudioInputs()
{
	NSMutableArray<AVCaptureDeviceType> *types = [NSMutableArray array];
	if(@available(macOS 14.0, *))
	{
		[types addObject:AVCaptureDeviceTypeMicrophone];
		[types addObject:AVCaptureDeviceTypeExternal];
	}
	else
	{
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
		[types addObject:AVCaptureDeviceTypeBuiltInMicrophone];
		[types addObject:AVCaptureDeviceTypeExternalUnknown];
#pragma clang diagnostic pop
	}
	AVCaptureDeviceDiscoverySession *discovery = [AVCaptureDeviceDiscoverySession
		discoverySessionWithDeviceTypes:types
		mediaType:AVMediaTypeAudio
		position:AVCaptureDevicePositionUnspecified];
	return discovery.devices;
}

static AVCaptureDevice *AudioDeviceFor(AVCaptureDevice *video, const QString &choice)
{
	if(choice == QLatin1String(CaptureSource::AudioNone))
		return nil;
	if(!choice.isEmpty())
		return [AVCaptureDevice deviceWithUniqueID:choice.toNSString()];
	if([video hasMediaType:AVMediaTypeAudio])
		return video;
	NSArray<AVCaptureDevice *> *inputs = AudioInputs();
	// A USB capture card shows up as a camera and a microphone of the same model.
	// Never fall back to another microphone: that would play the room.
	for(AVCaptureDevice *audio in inputs)
	{
		if(video.modelID.length > 0 && [audio.modelID isEqualToString:video.modelID])
			return audio;
	}
	for(AVCaptureDevice *audio in inputs)
	{
		if([audio.localizedName isEqualToString:video.localizedName])
			return audio;
	}
	return nil;
}

// Prefer 1920x1080 at 60, then the biggest frame up to 1080p that does 60, then
// whatever runs fastest.
static void PickFormat(AVCaptureDevice *device, AVCaptureDeviceFormat **out_format, AVFrameRateRange **out_range)
{
	AVCaptureDeviceFormat *best = nil;
	AVFrameRateRange *best_range = nil;
	long best_score = -1;
	for(AVCaptureDeviceFormat *format in device.formats)
	{
		CMVideoDimensions dim = CMVideoFormatDescriptionGetDimensions(format.formatDescription);
		for(AVFrameRateRange *range in format.videoSupportedFrameRateRanges)
		{
			const double fps = std::min(range.maxFrameRate, 60.5);
			long score = 0;
			if(fps >= 59.0)
				score += 1000000000L;
			if(dim.width <= 1920 && dim.height <= 1080)
				score += 100000000L;
			if(dim.width == 1920 && dim.height == 1080)
				score += 10000000L;
			score += static_cast<long>(fps * 1000) * 1000 / 61;
			score += std::min<long>(static_cast<long>(dim.width) * dim.height / 10000, 999);
			if(score > best_score)
			{
				best_score = score;
				best = format;
				best_range = range;
			}
		}
	}
	*out_format = best;
	*out_range = best_range;
}

struct CaptureSource::Impl
{
	AVCaptureSession *session = nil;
	FramelaceCaptureDelegate *delegate = nil;
	AVCaptureVideoDataOutput *video_output = nil;
	dispatch_queue_t queue = nullptr;
	std::shared_ptr<CaptureCallbacks> callbacks = std::make_shared<CaptureCallbacks>();
	id runtime_error_observer = nil;
	id disconnect_observer = nil;
	QString device_name;
	QString audio_choice;
	QString mode;
	std::atomic<bool> waiting_permission{false};

	bool Configure(AVCaptureDevice *device, QString *error);
	void RemoveObservers();
};

bool CaptureSource::Impl::Configure(AVCaptureDevice *device, QString *error)
{
	NSError *ns_error = nil;
	AVCaptureDeviceInput *input = [AVCaptureDeviceInput deviceInputWithDevice:device error:&ns_error];
	if(!input)
	{
		if(error)
			*error = QObject::tr("Could not open %1: %2").arg(device_name,
				QString::fromNSString(ns_error.localizedDescription ?: @"unknown error"));
		return false;
	}

	session = [[AVCaptureSession alloc] init];
	[session beginConfiguration];
	if(![session canAddInput:input])
	{
		[session commitConfiguration];
		if(error)
			*error = QObject::tr("%1 cannot be used as a video input.").arg(device_name);
		return false;
	}
	[session addInput:input];

	video_output = [[AVCaptureVideoDataOutput alloc] init];
	video_output.alwaysDiscardsLateVideoFrames = YES;
	video_output.videoSettings = @{
		(id)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange)
	};
	delegate = [[FramelaceCaptureDelegate alloc] init];
	delegate->callbacks = callbacks;
	queue = dispatch_queue_create("framelace.capture",
		dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0));
	[video_output setSampleBufferDelegate:delegate queue:queue];
	if(![session canAddOutput:video_output])
	{
		[session commitConfiguration];
		if(error)
			*error = QObject::tr("%1 cannot deliver video frames.").arg(device_name);
		return false;
	}
	[session addOutput:video_output];

	AVCaptureDeviceFormat *format = nil;
	AVFrameRateRange *range = nil;
	PickFormat(device, &format, &range);
	if(format && range && [device lockForConfiguration:&ns_error])
	{
		device.activeFormat = format;
		// The fastest the range allows, capped at 60
		CMTime frame_duration = range.minFrameDuration;
		if(range.maxFrameRate > 60.5)
			frame_duration = CMTimeMake(1, 60);
		device.activeVideoMinFrameDuration = frame_duration;
		device.activeVideoMaxFrameDuration = frame_duration;
		[device unlockForConfiguration];
		CMVideoDimensions dim = CMVideoFormatDescriptionGetDimensions(format.formatDescription);
		mode = QStringLiteral("%1x%2 @ %3").arg(dim.width).arg(dim.height)
			.arg(std::min(range.maxFrameRate, 60.0), 0, 'f', 0);
	}
	else
		mode = QStringLiteral("default format");

	// The card's sound, played straight to the speakers
	AVCaptureDevice *audio_device = AudioDeviceFor(device, audio_choice);
	if(audio_device && audio_device != device)
	{
		AVCaptureDeviceInput *audio_input = [AVCaptureDeviceInput deviceInputWithDevice:audio_device error:nil];
		if(audio_input && [session canAddInput:audio_input])
			[session addInput:audio_input];
	}
	if(audio_device)
	{
		AVCaptureAudioPreviewOutput *audio_out = [[AVCaptureAudioPreviewOutput alloc] init];
		audio_out.volume = 1.0f;
		if([session canAddOutput:audio_out])
			[session addOutput:audio_out];
		mode += QStringLiteral(", sound from %1").arg(QString::fromNSString(audio_device.localizedName));
	}
	else
		mode += audio_choice == QLatin1String(CaptureSource::AudioNone)
			? QStringLiteral(", sound off") : QStringLiteral(", no sound device found");

	[session commitConfiguration];

	std::shared_ptr<CaptureCallbacks> cbs = callbacks;
	runtime_error_observer = [[NSNotificationCenter defaultCenter]
		addObserverForName:AVCaptureSessionRuntimeErrorNotification object:session queue:nil
		usingBlock:^(NSNotification *note) {
			NSError *e = note.userInfo[AVCaptureSessionErrorKey];
			cbs->Error(QObject::tr("Capture stopped: %1").arg(
				QString::fromNSString(e.localizedDescription ?: @"unknown error")));
		}];
	disconnect_observer = [[NSNotificationCenter defaultCenter]
		addObserverForName:AVCaptureDeviceWasDisconnectedNotification object:device queue:nil
		usingBlock:^(NSNotification *) {
			cbs->Error(QObject::tr("The capture device was disconnected."));
		}];

	[session startRunning];
	return true;
}

void CaptureSource::Impl::RemoveObservers()
{
	if(runtime_error_observer)
		[[NSNotificationCenter defaultCenter] removeObserver:runtime_error_observer];
	if(disconnect_observer)
		[[NSNotificationCenter defaultCenter] removeObserver:disconnect_observer];
	runtime_error_observer = nil;
	disconnect_observer = nil;
}

bool CaptureSource::Supported()
{
	return true;
}

QList<CaptureDeviceInfo> CaptureSource::Devices()
{
	QList<CaptureDeviceInfo> list;
	@autoreleasepool {
		for(AVCaptureDevice *device in VideoDevices())
			list.append({ QString::fromNSString(device.uniqueID), QString::fromNSString(device.localizedName) });
	}
	return list;
}

CaptureSource::CaptureSource() : impl(new Impl) {}

CaptureSource::~CaptureSource()
{
	Stop();
	delete impl;
}

QList<CaptureDeviceInfo> CaptureSource::AudioDevices()
{
	QList<CaptureDeviceInfo> list;
	@autoreleasepool {
		for(AVCaptureDevice *device in AudioInputs())
			list.append({ QString::fromNSString(device.uniqueID), QString::fromNSString(device.localizedName) });
	}
	return list;
}

bool CaptureSource::Start(const QString &device_id, const QString &audio_device_id, FrameCallback frame_cb, ErrorCallback error_cb, AudioCallback, QString *error)
{
	Stop();
	@autoreleasepool {
		AVCaptureDevice *device = [AVCaptureDevice deviceWithUniqueID:device_id.toNSString()];
		if(!device)
		{
			if(error)
				*error = QObject::tr("The capture device is not connected.");
			return false;
		}
		impl->device_name = QString::fromNSString(device.localizedName);
		impl->audio_choice = audio_device_id;
		{
			std::lock_guard<std::mutex> lock(impl->callbacks->mutex);
			impl->callbacks->frame_cb = std::move(frame_cb);
			impl->callbacks->error_cb = std::move(error_cb);
			impl->callbacks->active = true;
		}

		switch([AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeVideo])
		{
			case AVAuthorizationStatusAuthorized:
				break;
			case AVAuthorizationStatusNotDetermined:
			{
				// Ask, then start from the answer; until then no frames come
				std::shared_ptr<CaptureCallbacks> cbs = impl->callbacks;
				Impl *p = impl;
				[AVCaptureDevice requestAccessForMediaType:AVMediaTypeVideo completionHandler:^(BOOL granted) {
					dispatch_async(dispatch_get_main_queue(), ^{
						{
							std::lock_guard<std::mutex> lock(cbs->mutex);
							if(!cbs->active)
								return; // stopped meanwhile; p may be gone
						}
						if(!granted)
						{
							cbs->Error(QObject::tr("Framelace was not allowed to use the camera. Allow it in System Settings > Privacy & Security > Camera."));
							return;
						}
						p->waiting_permission = false;
						QString err;
						if(!p->Configure(device, &err))
							cbs->Error(err);
					});
				}];
				impl->mode = QStringLiteral("waiting for camera permission");
				impl->waiting_permission = true;
				return true;
			}
			default:
			{
				std::lock_guard<std::mutex> lock(impl->callbacks->mutex);
				impl->callbacks->active = false;
				if(error)
					*error = QObject::tr("Framelace is not allowed to use the camera. Allow it in System Settings > Privacy & Security > Camera, then try again.");
				return false;
			}
		}

		if(!impl->Configure(device, error))
		{
			Stop();
			return false;
		}
	}
	return true;
}

void CaptureSource::Stop()
{
	{
		std::lock_guard<std::mutex> lock(impl->callbacks->mutex);
		impl->callbacks->active = false;
		impl->waiting_permission = false;
		impl->callbacks->frame_cb = nullptr;
		impl->callbacks->error_cb = nullptr;
	}
	@autoreleasepool {
		impl->RemoveObservers();
		if(impl->session)
		{
			[impl->session stopRunning];
			if(impl->video_output)
				[impl->video_output setSampleBufferDelegate:nil queue:nullptr];
		}
		if(impl->queue)
		{
			// Let a frame that is being handled finish before the callbacks go away
			dispatch_sync(impl->queue, ^{});
		}
		impl->session = nil;
		impl->video_output = nil;
		impl->delegate = nil;
		impl->queue = nullptr;
	}
	// New callbacks for a later Start, so a late permission answer for this one
	// sees it stopped
	impl->callbacks = std::make_shared<CaptureCallbacks>();
}

bool CaptureSource::WaitingForPermission() const
{
	return impl->waiting_permission;
}

QString CaptureSource::DeviceName() const
{
	return impl->device_name;
}

QString CaptureSource::ModeDescription() const
{
	return impl->mode;
}
