// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

// Capture card input is macOS only for now; other platforms list no devices.

#include "capturesource.h"

#include <QObject>

struct CaptureSource::Impl {};

bool CaptureSource::Supported() { return false; }
QList<CaptureDeviceInfo> CaptureSource::Devices() { return {}; }
QList<CaptureDeviceInfo> CaptureSource::AudioDevices() { return {}; }

CaptureSource::CaptureSource() : impl(nullptr) {}
CaptureSource::~CaptureSource() {}

bool CaptureSource::Start(const QString &, const QString &, FrameCallback, ErrorCallback, AudioCallback, QString *error)
{
	if(error)
		*error = QObject::tr("Capture cards are not supported on this platform yet.");
	return false;
}

void CaptureSource::Stop() {}
bool CaptureSource::WaitingForPermission() const { return false; }
QString CaptureSource::DeviceName() const { return QString(); }
QString CaptureSource::ModeDescription() const { return QString(); }
