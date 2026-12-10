// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

#ifndef FRAMELACE_CAPTURESOURCE_H
#define FRAMELACE_CAPTURESOURCE_H

#include <QList>
#include <QString>

#include <functional>

extern "C" {
#include <libavutil/frame.h>
}

// A video input on this computer (an HDMI capture card, or a virtual camera
// such as OBS's for testing) used as the picture source instead of Remote Play.
struct CaptureDeviceInfo
{
	QString id;
	QString name;
};

class CaptureSource
{
	public:
		// Called on a capture thread for every frame the device delivers. The frame is
		// NV12 in system memory and the callback owns it. pts_s is the capture time in
		// seconds on a monotonic clock.
		using FrameCallback = std::function<void(AVFrame *frame, double pts_s)>;
		// Called on a capture thread if capture stops on its own (device unplugged,
		// access denied).
		using ErrorCallback = std::function<void(const QString &message)>;

		static bool Supported();
		static QList<CaptureDeviceInfo> Devices();

		CaptureSource();
		~CaptureSource();
		CaptureSource(const CaptureSource &) = delete;
		CaptureSource &operator=(const CaptureSource &) = delete;

		// Opens the device and starts delivering frames. Returns false with a
		// message in error if it could not be opened.
		bool Start(const QString &device_id, FrameCallback frame_cb, ErrorCallback error_cb, QString *error);
		void Stop();

		QString DeviceName() const;
		// The mode that was picked, for the log ("1920x1080 @ 60").
		QString ModeDescription() const;

	private:
		struct Impl;
		Impl *impl;
};

#endif // FRAMELACE_CAPTURESOURCE_H
