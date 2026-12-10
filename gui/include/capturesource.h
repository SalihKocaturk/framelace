// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

#ifndef FRAMELACE_CAPTURESOURCE_H
#define FRAMELACE_CAPTURESOURCE_H

#include <QList>
#include <QString>

#include <cstddef>
#include <cstdint>
#include <functional>

struct AVFrame;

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
		// Called on a capture thread with interleaved signed 16-bit samples, when the
		// source does not play the card's sound itself (the macOS one does).
		using AudioCallback = std::function<void(const int16_t *samples, size_t frames, unsigned channels, unsigned rate)>;

		static bool Supported();
		static QList<CaptureDeviceInfo> Devices();
		// Sound inputs that can carry a card's sound
		static QList<CaptureDeviceInfo> AudioDevices();
		// For Start's audio_device_id
		static constexpr const char *AudioAuto = "";
		static constexpr const char *AudioNone = "none";

		CaptureSource();
		~CaptureSource();
		CaptureSource(const CaptureSource &) = delete;
		CaptureSource &operator=(const CaptureSource &) = delete;

		// Opens the device and starts delivering frames. Returns false with a
		// message in error if it could not be opened. audio_device_id picks the
		// sound input: AudioAuto finds the card's own, AudioNone plays nothing.
		bool Start(const QString &device_id, const QString &audio_device_id, FrameCallback frame_cb, ErrorCallback error_cb, AudioCallback audio_cb, QString *error);
		void Stop();

		// Still waiting for the user to allow camera access
		bool WaitingForPermission() const;
		QString DeviceName() const;
		// The mode that was picked, for the log ("1920x1080 @ 60").
		QString ModeDescription() const;

	private:
		struct Impl;
		Impl *impl;
};

#endif // FRAMELACE_CAPTURESOURCE_H
