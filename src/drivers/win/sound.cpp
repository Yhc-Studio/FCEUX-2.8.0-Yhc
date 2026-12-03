/* FCE Ultra - NES/Famicom Emulator
*
* Copyright notice for this file:
*  Copyright (C) 2002 Xodnizel and zeromus
*
* This program is free software; you can redistribute it and/or modify
* it under the terms of the GNU General Public License as published by
* the Free Software Foundation; either version 2 of the License, or
* (at your option) any later version.
*
* This program is distributed in the hope that it will be useful,
* but WITHOUT ANY WARRANTY; without even the implied warranty of
* MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
* GNU General Public License for more details.
*
* You should have received a copy of the GNU General Public License
* along with this program; if not, write to the Free Software
* Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
*/

//todo - config synchronization guards
//todo - use correct framerate instead of 60
//todo - find out why fast forwarding at 96khz causes buffering to glitch?

#include <list>
#include "common.h"
#include "main.h"
#include "sound.h"
#include "../../fceu.h"
#include "../../wave.h"
#include "../../driver.h"

// Step18: detect Windows default audio endpoint changes and automatically reopen DirectSound output.
// This fixes cases where switching to headphones/Bluetooth/HDMI leaves the old DirectSound device silent.
#include <objbase.h>
#include <mmdeviceapi.h>
#include <wchar.h>
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "uuid.lib")

extern bool turbo;		//If turbo is running

/// controls whether playback is muted
static bool mute = false;
/// indicates whether we've been coerced into outputting 8bit audio
static int bits;

#undef min
#undef max
#include "oakra.h"

OAKRA_Module_OutputDS* dsout;
bool muteTurbo = true;

int soundVRC6vol = 256;
int soundVRC7vol = 256;
int soundFDSvol = 256;
int soundMMC5vol = 256;
int soundN163vol = 256;
int soundS5Bvol = 256;

#define ADV_MIXER_CHANNEL_COUNT 29
#define ADV_MIXER_USER_PRESET_COUNT 4

// Advanced mixer settings. Channel volume is a child gain of the existing
// chip/APU controls, so the original Sound Configuration sliders remain the
// parent/master controls.
int soundAdvAPUMute[5] = { 0, 0, 0, 0, 0 }; // SQ1, SQ2, TRI, NOISE, DPCM
int soundAdvVRC6Vol[3] = { 256, 256, 256 };
int soundAdvVRC6Mute[3] = { 0, 0, 0 };
int soundAdvVRC7Vol[6] = { 256, 256, 256, 256, 256, 256 };
int soundAdvVRC7Mute[6] = { 0, 0, 0, 0, 0, 0 };
int soundAdvFDSVol[1] = { 256 };
int soundAdvFDSMute[1] = { 0 };
int soundAdvMMC5Vol[3] = { 256, 256, 256 };
int soundAdvMMC5Mute[3] = { 0, 0, 0 };
int soundAdvN163Vol[8] = { 256, 256, 256, 256, 256, 256, 256, 256 };
int soundAdvN163Mute[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
int soundAdvS5BVol[3] = { 256, 256, 256 };
int soundAdvS5BMute[3] = { 0, 0, 0 };

// Solo is intentionally session-only; presets persist volume/mute state only.
int soundAdvSolo[ADV_MIXER_CHANNEL_COUNT] = { 0 };
int soundAdvPresetValid[ADV_MIXER_USER_PRESET_COUNT] = { 0, 0, 0, 0 };
int soundAdvPresetVol[ADV_MIXER_USER_PRESET_COUNT][ADV_MIXER_CHANNEL_COUNT] = { { 0 } };
int soundAdvPresetMute[ADV_MIXER_USER_PRESET_COUNT][ADV_MIXER_CHANNEL_COUNT] = { { 0 } };
int soundAdvPresetSelected = 0;

// Phase 2 stereo/pan mixer. These settings are intentionally independent
// from the legacy mono advanced mixer so switching modes never overwrites
// a user's original FCEUX mix.
int soundMixerMode = 0; // 0 = Original FCEUX Mono, 1 = Stereo/Pan Mixer
int soundStereoVol[ADV_MIXER_CHANNEL_COUNT] = {
	256,256,256,256,256,256,256,256,256,256,256,256,256,256,256,256,256,256,256,256,256,256,256,256,256,256,256,256,256
};
int soundStereoMute[ADV_MIXER_CHANNEL_COUNT] = { 0 };
int soundStereoPan[ADV_MIXER_CHANNEL_COUNT] = {
	128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128,128
};
int soundStereoSolo[ADV_MIXER_CHANNEL_COUNT] = { 0 }; // session-only
int soundStereoWidth = 100; // 0 = mono/narrow, 100 = normal, 200 = extra-wide
int soundStereoPresetWidth[ADV_MIXER_USER_PRESET_COUNT] = { 100,100,100,100 };
int soundStereoPresetValid[ADV_MIXER_USER_PRESET_COUNT] = { 0,0,0,0 };
HWND hAdvancedMixer = 0; // modeless: keep emulation/audio running while tuning
int soundStereoPresetVol[ADV_MIXER_USER_PRESET_COUNT][ADV_MIXER_CHANNEL_COUNT] = { { 0 } };
int soundStereoPresetMute[ADV_MIXER_USER_PRESET_COUNT][ADV_MIXER_CHANNEL_COUNT] = { { 0 } };
int soundStereoPresetPan[ADV_MIXER_USER_PRESET_COUNT][ADV_MIXER_CHANNEL_COUNT] = { { 0 } };
int soundStereoPresetSelected = 0;

static int soundVolumeEditChanging = 0;

static int ClampSoundValue(int value, int maxValue)
{
	if (value < 0) return 0;
	if (value > maxValue) return maxValue;
	return value;
}

static int MixerHasSolo(const int* solo)
{
	for (int i = 0; i < ADV_MIXER_CHANNEL_COUNT; ++i)
		if (solo[i]) return 1;
	return 0;
}

static INLINE int MixerEffectiveVolume(int volume, int muted, int row, const int* solo)
{
	if (muted) return 0;
	if (row >= 0 && row < ADV_MIXER_CHANNEL_COUNT && MixerHasSolo(solo) && !solo[row]) return 0;
	return ClampSoundValue(volume, 256);
}

static INLINE int ScaleParentVolume(int parent, int child)
{
	return ClampSoundValue((int)(((int64)ClampSoundValue(parent, 256) * ClampSoundValue(child, 256)) >> 8), 256);
}

static void ApplyAPUAdvancedVolumeSettings(void)
{
	if (soundMixerMode)
	{
		FCEUI_SetSquare1Volume(ScaleParentVolume(soundSquare1vol, MixerEffectiveVolume(soundStereoVol[0], soundStereoMute[0], 0, soundStereoSolo)));
		FCEUI_SetSquare2Volume(ScaleParentVolume(soundSquare2vol, MixerEffectiveVolume(soundStereoVol[1], soundStereoMute[1], 1, soundStereoSolo)));
		FCEUI_SetTriangleVolume(ScaleParentVolume(soundTrianglevol, MixerEffectiveVolume(soundStereoVol[2], soundStereoMute[2], 2, soundStereoSolo)));
		FCEUI_SetNoiseVolume(ScaleParentVolume(soundNoisevol, MixerEffectiveVolume(soundStereoVol[3], soundStereoMute[3], 3, soundStereoSolo)));
		FCEUI_SetPCMVolume(ScaleParentVolume(soundPCMvol, MixerEffectiveVolume(soundStereoVol[4], soundStereoMute[4], 4, soundStereoSolo)));
	}
	else
	{
		FCEUI_SetSquare1Volume(MixerEffectiveVolume(soundSquare1vol, soundAdvAPUMute[0], 0, soundAdvSolo));
		FCEUI_SetSquare2Volume(MixerEffectiveVolume(soundSquare2vol, soundAdvAPUMute[1], 1, soundAdvSolo));
		FCEUI_SetTriangleVolume(MixerEffectiveVolume(soundTrianglevol, soundAdvAPUMute[2], 2, soundAdvSolo));
		FCEUI_SetNoiseVolume(MixerEffectiveVolume(soundNoisevol, soundAdvAPUMute[3], 3, soundAdvSolo));
		FCEUI_SetPCMVolume(MixerEffectiveVolume(soundPCMvol, soundAdvAPUMute[4], 4, soundAdvSolo));
	}
}

static void ApplyExpansionVolumeSettings(void)
{
	int i;
	FSettings.VRC6Volume = soundVRC6vol;
	FSettings.VRC7Volume = soundVRC7vol;
	FSettings.FDSVolume = soundFDSvol;
	FSettings.MMC5Volume = soundMMC5vol;
	FSettings.N163Volume = soundN163vol;
	FSettings.S5BVolume = soundS5Bvol;
	if (soundMixerMode)
	{
		for (i = 0; i < 3; ++i) FSettings.VRC6ChannelVolume[i] = MixerEffectiveVolume(soundStereoVol[5+i], soundStereoMute[5+i], 5+i, soundStereoSolo);
		FSettings.FDSChannelVolume = MixerEffectiveVolume(soundStereoVol[8], soundStereoMute[8], 8, soundStereoSolo);
		for (i = 0; i < 3; ++i) FSettings.MMC5ChannelVolume[i] = MixerEffectiveVolume(soundStereoVol[9+i], soundStereoMute[9+i], 9+i, soundStereoSolo);
		for (i = 0; i < 6; ++i) FSettings.VRC7ChannelVolume[i] = MixerEffectiveVolume(soundStereoVol[12+i], soundStereoMute[12+i], 12+i, soundStereoSolo);
		for (i = 0; i < 8; ++i) FSettings.N163ChannelVolume[i] = MixerEffectiveVolume(soundStereoVol[18+i], soundStereoMute[18+i], 18+i, soundStereoSolo);
		for (i = 0; i < 3; ++i) FSettings.S5BChannelVolume[i] = MixerEffectiveVolume(soundStereoVol[26+i], soundStereoMute[26+i], 26+i, soundStereoSolo);
	}
	else
	{
		for (i = 0; i < 3; ++i) FSettings.VRC6ChannelVolume[i] = MixerEffectiveVolume(soundAdvVRC6Vol[i], soundAdvVRC6Mute[i], 5+i, soundAdvSolo);
		for (i = 0; i < 6; ++i) FSettings.VRC7ChannelVolume[i] = MixerEffectiveVolume(soundAdvVRC7Vol[i], soundAdvVRC7Mute[i], 12+i, soundAdvSolo);
		FSettings.FDSChannelVolume = MixerEffectiveVolume(soundAdvFDSVol[0], soundAdvFDSMute[0], 8, soundAdvSolo);
		for (i = 0; i < 3; ++i) FSettings.MMC5ChannelVolume[i] = MixerEffectiveVolume(soundAdvMMC5Vol[i], soundAdvMMC5Mute[i], 9+i, soundAdvSolo);
		for (i = 0; i < 8; ++i) FSettings.N163ChannelVolume[i] = MixerEffectiveVolume(soundAdvN163Vol[i], soundAdvN163Mute[i], 18+i, soundAdvSolo);
		for (i = 0; i < 3; ++i) FSettings.S5BChannelVolume[i] = MixerEffectiveVolume(soundAdvS5BVol[i], soundAdvS5BMute[i], 26+i, soundAdvSolo);
	}
}

static void ApplyAdvancedMixerSettings(void)
{
	FSettings.StereoMixer = soundMixerMode ? 1 : 0;
	const int width = ClampSoundValue(soundStereoWidth, 200);
	for (int i = 0; i < ADV_MIXER_CHANNEL_COUNT; ++i)
	{
		const int rawPan = ClampSoundValue(soundStereoPan[i], 256);
		const int widenedPan = 128 + ((rawPan - 128) * width) / 100;
		FSettings.StereoPan[i] = ClampSoundValue(widenedPan, 256);
	}
	ApplyAPUAdvancedVolumeSettings();
	ApplyExpansionVolumeSettings();
}

static void SetSoundVolumeEditValue(HWND hwndDlg, int controlId, int value)
{
	char tbuf[16];
	sprintf(tbuf, "%d", value);
	soundVolumeEditChanging++;
	SetDlgItemText(hwndDlg, controlId, (LPTSTR)tbuf);
	soundVolumeEditChanging--;
}

static void UpdateSoundVolumeEditBoxes(HWND hwndDlg)
{
	SetSoundVolumeEditValue(hwndDlg, IDC_VOLUME_EDIT_MASTER, soundvolume);
	SetSoundVolumeEditValue(hwndDlg, IDC_VOLUME_EDIT_TRIANGLE, soundTrianglevol);
	SetSoundVolumeEditValue(hwndDlg, IDC_VOLUME_EDIT_SQUARE1, soundSquare1vol);
	SetSoundVolumeEditValue(hwndDlg, IDC_VOLUME_EDIT_SQUARE2, soundSquare2vol);
	SetSoundVolumeEditValue(hwndDlg, IDC_VOLUME_EDIT_NOISE, soundNoisevol);
	SetSoundVolumeEditValue(hwndDlg, IDC_VOLUME_EDIT_PCM, soundPCMvol);
	SetSoundVolumeEditValue(hwndDlg, IDC_VOLUME_EDIT_VRC6, soundVRC6vol);
	SetSoundVolumeEditValue(hwndDlg, IDC_VOLUME_EDIT_VRC7, soundVRC7vol);
	SetSoundVolumeEditValue(hwndDlg, IDC_VOLUME_EDIT_FDS, soundFDSvol);
	SetSoundVolumeEditValue(hwndDlg, IDC_VOLUME_EDIT_MMC5, soundMMC5vol);
	SetSoundVolumeEditValue(hwndDlg, IDC_VOLUME_EDIT_N163, soundN163vol);
	SetSoundVolumeEditValue(hwndDlg, IDC_VOLUME_EDIT_S5B, soundS5Bvol);
}

static void EnableSoundVolumeEditControls(HWND hwndDlg, BOOL enabled)
{
	EnableWindow(GetDlgItem(hwndDlg, IDC_VOLUME_EDIT_MASTER), enabled);
	EnableWindow(GetDlgItem(hwndDlg, IDC_VOLUME_EDIT_TRIANGLE), enabled);
	EnableWindow(GetDlgItem(hwndDlg, IDC_VOLUME_EDIT_SQUARE1), enabled);
	EnableWindow(GetDlgItem(hwndDlg, IDC_VOLUME_EDIT_SQUARE2), enabled);
	EnableWindow(GetDlgItem(hwndDlg, IDC_VOLUME_EDIT_NOISE), enabled);
	EnableWindow(GetDlgItem(hwndDlg, IDC_VOLUME_EDIT_PCM), enabled);
	EnableWindow(GetDlgItem(hwndDlg, IDC_VOLUME_EDIT_VRC6), enabled);
	EnableWindow(GetDlgItem(hwndDlg, IDC_VOLUME_EDIT_VRC7), enabled);
	EnableWindow(GetDlgItem(hwndDlg, IDC_VOLUME_EDIT_FDS), enabled);
	EnableWindow(GetDlgItem(hwndDlg, IDC_VOLUME_EDIT_MMC5), enabled);
	EnableWindow(GetDlgItem(hwndDlg, IDC_VOLUME_EDIT_N163), enabled);
	EnableWindow(GetDlgItem(hwndDlg, IDC_VOLUME_EDIT_S5B), enabled);
}

static void UpdateAPUVolumeTrackbars(HWND hwndDlg)
{
	SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR, TBM_SETPOS, 1, soundvolume);
	SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_TRIANGLE, TBM_SETPOS, 1, soundTrianglevol);
	SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_SQUARE1, TBM_SETPOS, 1, soundSquare1vol);
	SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_SQUARE2, TBM_SETPOS, 1, soundSquare2vol);
	SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_NOISE, TBM_SETPOS, 1, soundNoisevol);
	SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_PCM, TBM_SETPOS, 1, soundPCMvol);
}

static void UpdateExpansionVolumeTrackbars(HWND hwndDlg)
{
	SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_VRC6, TBM_SETPOS, 1, soundVRC6vol);
	SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_VRC7, TBM_SETPOS, 1, soundVRC7vol);
	SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_FDS, TBM_SETPOS, 1, soundFDSvol);
	SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_MMC5, TBM_SETPOS, 1, soundMMC5vol);
	SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_N163, TBM_SETPOS, 1, soundN163vol);
	SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_S5B, TBM_SETPOS, 1, soundS5Bvol);
}

static int HandleSoundVolumeScroll(HWND hwndDlg, HWND hScroll)
{
	if (!hScroll) return 0;

	if (GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR) == hScroll)
	{
		soundvolume = (int)SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR, TBM_GETPOS, 0, 0);
		FCEUI_SetSoundVolume(soundvolume);
		SetSoundVolumeEditValue(hwndDlg, IDC_VOLUME_EDIT_MASTER, soundvolume);
		return 1;
	}
	else if (GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR_TRIANGLE) == hScroll)
	{
		soundTrianglevol = (int)SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_TRIANGLE, TBM_GETPOS, 0, 0);
		ApplyAPUAdvancedVolumeSettings();
		SetSoundVolumeEditValue(hwndDlg, IDC_VOLUME_EDIT_TRIANGLE, soundTrianglevol);
		return 1;
	}
	else if (GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR_SQUARE1) == hScroll)
	{
		soundSquare1vol = (int)SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_SQUARE1, TBM_GETPOS, 0, 0);
		ApplyAPUAdvancedVolumeSettings();
		SetSoundVolumeEditValue(hwndDlg, IDC_VOLUME_EDIT_SQUARE1, soundSquare1vol);
		return 1;
	}
	else if (GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR_SQUARE2) == hScroll)
	{
		soundSquare2vol = (int)SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_SQUARE2, TBM_GETPOS, 0, 0);
		ApplyAPUAdvancedVolumeSettings();
		SetSoundVolumeEditValue(hwndDlg, IDC_VOLUME_EDIT_SQUARE2, soundSquare2vol);
		return 1;
	}
	else if (GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR_NOISE) == hScroll)
	{
		soundNoisevol = (int)SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_NOISE, TBM_GETPOS, 0, 0);
		ApplyAPUAdvancedVolumeSettings();
		SetSoundVolumeEditValue(hwndDlg, IDC_VOLUME_EDIT_NOISE, soundNoisevol);
		return 1;
	}
	else if (GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR_PCM) == hScroll)
	{
		soundPCMvol = (int)SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_PCM, TBM_GETPOS, 0, 0);
		ApplyAPUAdvancedVolumeSettings();
		SetSoundVolumeEditValue(hwndDlg, IDC_VOLUME_EDIT_PCM, soundPCMvol);
		return 1;
	}
	else if (GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR_VRC6) == hScroll)
	{
		soundVRC6vol = (int)SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_VRC6, TBM_GETPOS, 0, 0);
		ApplyExpansionVolumeSettings();
		SetSoundVolumeEditValue(hwndDlg, IDC_VOLUME_EDIT_VRC6, soundVRC6vol);
		return 1;
	}
	else if (GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR_VRC7) == hScroll)
	{
		soundVRC7vol = (int)SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_VRC7, TBM_GETPOS, 0, 0);
		ApplyExpansionVolumeSettings();
		SetSoundVolumeEditValue(hwndDlg, IDC_VOLUME_EDIT_VRC7, soundVRC7vol);
		return 1;
	}
	else if (GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR_FDS) == hScroll)
	{
		soundFDSvol = (int)SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_FDS, TBM_GETPOS, 0, 0);
		ApplyExpansionVolumeSettings();
		SetSoundVolumeEditValue(hwndDlg, IDC_VOLUME_EDIT_FDS, soundFDSvol);
		return 1;
	}
	else if (GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR_MMC5) == hScroll)
	{
		soundMMC5vol = (int)SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_MMC5, TBM_GETPOS, 0, 0);
		ApplyExpansionVolumeSettings();
		SetSoundVolumeEditValue(hwndDlg, IDC_VOLUME_EDIT_MMC5, soundMMC5vol);
		return 1;
	}
	else if (GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR_N163) == hScroll)
	{
		soundN163vol = (int)SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_N163, TBM_GETPOS, 0, 0);
		ApplyExpansionVolumeSettings();
		SetSoundVolumeEditValue(hwndDlg, IDC_VOLUME_EDIT_N163, soundN163vol);
		return 1;
	}
	else if (GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR_S5B) == hScroll)
	{
		soundS5Bvol = (int)SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_S5B, TBM_GETPOS, 0, 0);
		ApplyExpansionVolumeSettings();
		SetSoundVolumeEditValue(hwndDlg, IDC_VOLUME_EDIT_S5B, soundS5Bvol);
		return 1;
	}

	return 0;
}

static int HandleSoundVolumeEditChange(HWND hwndDlg, int controlId)
{
	if (soundVolumeEditChanging)
		return 1;

	BOOL ok = FALSE;
	int value = (int)GetDlgItemInt(hwndDlg, controlId, &ok, FALSE);
	if (!ok)
		return 1;

	switch (controlId)
	{
	case IDC_VOLUME_EDIT_MASTER:
		soundvolume = ClampSoundValue(value, 150);
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR, TBM_SETPOS, 1, soundvolume);
		FCEUI_SetSoundVolume(soundvolume);
		if (soundvolume != value) SetSoundVolumeEditValue(hwndDlg, controlId, soundvolume);
		return 1;
	case IDC_VOLUME_EDIT_TRIANGLE:
		soundTrianglevol = ClampSoundValue(value, 256);
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_TRIANGLE, TBM_SETPOS, 1, soundTrianglevol);
		ApplyAPUAdvancedVolumeSettings();
		if (soundTrianglevol != value) SetSoundVolumeEditValue(hwndDlg, controlId, soundTrianglevol);
		return 1;
	case IDC_VOLUME_EDIT_SQUARE1:
		soundSquare1vol = ClampSoundValue(value, 256);
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_SQUARE1, TBM_SETPOS, 1, soundSquare1vol);
		ApplyAPUAdvancedVolumeSettings();
		if (soundSquare1vol != value) SetSoundVolumeEditValue(hwndDlg, controlId, soundSquare1vol);
		return 1;
	case IDC_VOLUME_EDIT_SQUARE2:
		soundSquare2vol = ClampSoundValue(value, 256);
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_SQUARE2, TBM_SETPOS, 1, soundSquare2vol);
		ApplyAPUAdvancedVolumeSettings();
		if (soundSquare2vol != value) SetSoundVolumeEditValue(hwndDlg, controlId, soundSquare2vol);
		return 1;
	case IDC_VOLUME_EDIT_NOISE:
		soundNoisevol = ClampSoundValue(value, 256);
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_NOISE, TBM_SETPOS, 1, soundNoisevol);
		ApplyAPUAdvancedVolumeSettings();
		if (soundNoisevol != value) SetSoundVolumeEditValue(hwndDlg, controlId, soundNoisevol);
		return 1;
	case IDC_VOLUME_EDIT_PCM:
		soundPCMvol = ClampSoundValue(value, 256);
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_PCM, TBM_SETPOS, 1, soundPCMvol);
		ApplyAPUAdvancedVolumeSettings();
		if (soundPCMvol != value) SetSoundVolumeEditValue(hwndDlg, controlId, soundPCMvol);
		return 1;
	case IDC_VOLUME_EDIT_VRC6:
		soundVRC6vol = ClampSoundValue(value, 256);
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_VRC6, TBM_SETPOS, 1, soundVRC6vol);
		ApplyExpansionVolumeSettings();
		if (soundVRC6vol != value) SetSoundVolumeEditValue(hwndDlg, controlId, soundVRC6vol);
		return 1;
	case IDC_VOLUME_EDIT_VRC7:
		soundVRC7vol = ClampSoundValue(value, 256);
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_VRC7, TBM_SETPOS, 1, soundVRC7vol);
		ApplyExpansionVolumeSettings();
		if (soundVRC7vol != value) SetSoundVolumeEditValue(hwndDlg, controlId, soundVRC7vol);
		return 1;
	case IDC_VOLUME_EDIT_FDS:
		soundFDSvol = ClampSoundValue(value, 256);
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_FDS, TBM_SETPOS, 1, soundFDSvol);
		ApplyExpansionVolumeSettings();
		if (soundFDSvol != value) SetSoundVolumeEditValue(hwndDlg, controlId, soundFDSvol);
		return 1;
	case IDC_VOLUME_EDIT_MMC5:
		soundMMC5vol = ClampSoundValue(value, 256);
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_MMC5, TBM_SETPOS, 1, soundMMC5vol);
		ApplyExpansionVolumeSettings();
		if (soundMMC5vol != value) SetSoundVolumeEditValue(hwndDlg, controlId, soundMMC5vol);
		return 1;
	case IDC_VOLUME_EDIT_N163:
		soundN163vol = ClampSoundValue(value, 256);
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_N163, TBM_SETPOS, 1, soundN163vol);
		ApplyExpansionVolumeSettings();
		if (soundN163vol != value) SetSoundVolumeEditValue(hwndDlg, controlId, soundN163vol);
		return 1;
	case IDC_VOLUME_EDIT_S5B:
		soundS5Bvol = ClampSoundValue(value, 256);
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_S5B, TBM_SETPOS, 1, soundS5Bvol);
		ApplyExpansionVolumeSettings();
		if (soundS5Bvol != value) SetSoundVolumeEditValue(hwndDlg, controlId, soundS5Bvol);
		return 1;
	}

	return 0;
}


//prototypes
void UpdateSoundChannelQualityMode(HWND hwndDlg);	//Updates the sound channel volume sliders, disables and renames them for low quality

//manages a set of small buffers which together work as one large buffer capable of resizing itsself and 
//shrinking when a larger buffer is no longer necessary
class BufferSet {
public:

	static const int BufferSize = 1024;
	static const int BufferSizeBits = 10;
	static const int BufferSizeBitmask = 1023;

	class Buffer {
	public:
		int decay, size, length;
		Buffer(int size) { length = 0; this->size = size; data = OAKRA_Module::malloc(size); }
		int getRemaining() { return size - length; }
		void* data;
		~Buffer() { if (data) { OAKRA_Module::free(data); data = nullptr; } }
	};

	std::vector<Buffer*> liveBuffers;
	std::vector<Buffer*> freeBuffers;
	int length;
	int offset; //offset of beginning of addressing into current buffer
	int bufferCount;

	BufferSet() {
		offset = length = bufferCount = 0;
	}

	//causes the oldest free buffer to decay one unit. kills it if it gets too old
	void decay(int threshold) {
		if (freeBuffers.empty()) return;
		if (freeBuffers[0]->decay++ >= threshold) {
			delete freeBuffers[0];
			freeBuffers.erase(freeBuffers.begin());
		}
	}

	Buffer* getBuffer() {
		//try to get a buffer from the free pool first
		//if theres nothing in the free pool, get a new buffer
		if (!freeBuffers.size()) return getNewBuffer();
		//otherwise, return the last thing in the free pool (most recently freed)
		Buffer* ret = *--freeBuffers.end();
		freeBuffers.erase(--freeBuffers.end());
		return ret;
	}

	//adds the buffer to the free list
	void freeBuffer(Buffer* buf) {
		freeBuffers.push_back(buf);
		buf->decay = 0;
		buf->length = 0;
	}

	Buffer* getNewBuffer() {
		bufferCount++;
		return new Buffer(BufferSize);
	}

	short getShortAtIndex(int addr) {
		addr <<= 1; //shorts are 2bytes
		int buffer = (addr + offset) >> BufferSizeBits;
		int ofs = (addr + offset) & BufferSizeBitmask;
		return *(short*)((char*)liveBuffers[buffer]->data + ofs);
	}

	//dequeues the specified number of bytes
	void dequeue(int length) {
		offset += length;
		while (offset >= BufferSize) {
			Buffer* front = liveBuffers[0];
			freeBuffer(front);
			liveBuffers.erase(liveBuffers.begin());
			offset -= BufferSize;
		}
		this->length -= length;
	}

	//not being used now:

	//tries to lock the specified number of bytes for reading.
	//not all the bytes you asked for will be locked (no more than one buffer-full)
	//try again if you didnt get enough.
	//returns the number of bytes locked.
	//int lock(int length, void **ptr) {
	//	int remain = BufferSize-offset;
	//	*ptr = (char*)liveBuffers[0]->data + offset;
	//	if(length<remain)
	//		return length;
	//	else
	//		return remain;
	//}

	void enqueue(int length, void* data) {
		int todo = length;
		int done = 0;

		//if there are no buffers in the queue, then we definitely need one before we start
		if (liveBuffers.empty()) liveBuffers.push_back(getBuffer());

		while (todo) {
			//check the frontmost buffer
			Buffer* end = *--liveBuffers.end();
			int available = std::min(todo, end->getRemaining());
			memcpy((char*)end->data + end->length, (char*)data + done, available);
			end->length += available;
			todo -= available;
			done += available;

			//we're going to need another buffer
			if (todo != 0)
				liveBuffers.push_back(getBuffer());
		}

		this->length += length;
	}
};

class Player : public OAKRA_Module {
public:
	int cursor;
	BufferSet buffers;
	int scale;
	int channels;

	int generate(int samples, void* buf) {
		int64 incr = 256;
		const int frameBytes = channels * 2;
		int64 bufferFrames = frameBytes ? buffers.length / frameBytes : 0;
		if (bufferFrames > soundrate * 3 / 60) {
			int64 behind = bufferFrames - soundrate / 60;
			incr = behind * 256 * 60 / soundrate / 2;
		}
		if (incr < 256) incr = 256;
		incr = (incr * scale) >> 8;
		int destFramesCanGenerate = (int)((bufferFrames << 8) / incr);
		int todo = std::min(destFramesCanGenerate, samples);
		short* sbuf = (short*)buf;
		for (int i = 0; i < todo; ++i) {
			int srcFrame = cursor >> 8;
			for (int ch = 0; ch < channels; ++ch)
				sbuf[i * channels + ch] = buffers.getShortAtIndex(srcFrame * channels + ch);
			cursor += (int)incr;
		}
		buffers.dequeue((cursor >> 8) * frameBytes);
		cursor &= 255;
		if (mute) memset(sbuf, 0, samples * frameBytes);
		else memset(sbuf + todo * channels, 0, (samples - todo) * frameBytes);
		return samples;
	}

	void receive(int bytes, void* buf) {
		dsout->lock(); buffers.enqueue(bytes, buf); buffers.decay(60); dsout->unlock();
	}
	void throttle() {
		for (;;) {
			dsout->lock(); int remain = buffers.length / (channels * 2); dsout->unlock();
			if (remain < soundrate / 60) break;
			Sleep(1);
		}
	}
	void setScale(int value) { dsout->lock(); scale = value; dsout->unlock(); }
	Player() { scale = 256; cursor = 0; channels = 1; }
};

class Player8 : public OAKRA_Module {
public:
	Player* player;
	Player8(Player* value) { player = value; }
	int generate(int samples, void* buf) {
		const int scalarSamples = samples * player->channels;
		short* temp = (short*)alloca(scalarSamples * sizeof(short));
		player->generate(samples, temp);
		unsigned char* dbuf = (unsigned char*)buf;
		for (int i = 0; i < scalarSamples; ++i) dbuf[i] = (temp[i] >> 8) ^ 0x80;
		return samples;
	}
};

static Player* player;
static Player8* player8;

static int soundDeviceReopenInProgress = 0;
static int soundDeviceAutoReopenEnabled = 1;
static int soundDevicePollCounter = 0;
static wchar_t soundDefaultDeviceId[512];
static int soundDefaultDeviceIdValid = 0;
static int soundComInitialized = 0;

static HRESULT SoundEnsureCOMInitialized(void)
{
	HRESULT hr;

	if (soundComInitialized)
		return S_OK;

	hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
	if (SUCCEEDED(hr) || hr == RPC_E_CHANGED_MODE)
	{
		// RPC_E_CHANGED_MODE means the thread already has COM initialized in another apartment.
		// MMDevice usage still works from that initialized COM apartment, so treat it as usable.
		soundComInitialized = 1;
		return S_OK;
	}

	return hr;
}

static int SoundGetDefaultRenderDeviceId(wchar_t* outId, int outCount)
{
	IMMDeviceEnumerator* enumerator = 0;
	IMMDevice* device = 0;
	LPWSTR deviceId = 0;
	HRESULT hr;

	if (!outId || outCount <= 0)
		return 0;
	outId[0] = 0;

	if (FAILED(SoundEnsureCOMInitialized()))
		return 0;

	hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), NULL, CLSCTX_INPROC_SERVER,
		__uuidof(IMMDeviceEnumerator), (void**)&enumerator);
	if (FAILED(hr) || !enumerator)
		return 0;

	hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
	if (SUCCEEDED(hr) && device)
		hr = device->GetId(&deviceId);

	if (SUCCEEDED(hr) && deviceId)
	{
		wcsncpy(outId, deviceId, outCount - 1);
		outId[outCount - 1] = 0;
	}

	if (deviceId)
		CoTaskMemFree(deviceId);
	if (device)
		device->Release();
	if (enumerator)
		enumerator->Release();

	return (SUCCEEDED(hr) && outId[0]) ? 1 : 0;
}

static void SoundRememberCurrentDefaultDevice(void)
{
	wchar_t id[512];

	if (!SoundGetDefaultRenderDeviceId(id, sizeof(id) / sizeof(id[0])))
		return;

	wcsncpy(soundDefaultDeviceId, id, sizeof(soundDefaultDeviceId) / sizeof(soundDefaultDeviceId[0]) - 1);
	soundDefaultDeviceId[sizeof(soundDefaultDeviceId) / sizeof(soundDefaultDeviceId[0]) - 1] = 0;
	soundDefaultDeviceIdValid = 1;
}

static int SoundDefaultDeviceChanged(void)
{
	wchar_t id[512];

	if (!SoundGetDefaultRenderDeviceId(id, sizeof(id) / sizeof(id[0])))
		return 0;

	if (!soundDefaultDeviceIdValid)
	{
		wcsncpy(soundDefaultDeviceId, id, sizeof(soundDefaultDeviceId) / sizeof(soundDefaultDeviceId[0]) - 1);
		soundDefaultDeviceId[sizeof(soundDefaultDeviceId) / sizeof(soundDefaultDeviceId[0]) - 1] = 0;
		soundDefaultDeviceIdValid = 1;
		return 0;
	}

	if (wcscmp(soundDefaultDeviceId, id))
	{
		wcsncpy(soundDefaultDeviceId, id, sizeof(soundDefaultDeviceId) / sizeof(soundDefaultDeviceId[0]) - 1);
		soundDefaultDeviceId[sizeof(soundDefaultDeviceId) / sizeof(soundDefaultDeviceId[0]) - 1] = 0;
		return 1;
	}

	return 0;
}

void RequestSoundDeviceReopen(void)
{
	if (!soundDeviceAutoReopenEnabled || soundDeviceReopenInProgress || !soundo)
		return;

	soundDeviceReopenInProgress = 1;
	TrashSoundNow();
	soundo = InitSound();
	soundDeviceReopenInProgress = 0;
}

void CheckSoundDeviceChange(void)
{
	if (!soundDeviceAutoReopenEnabled || soundDeviceReopenInProgress || !soundo)
		return;

	// Poll only about once per second.  This catches switching the default output
	// device in Windows settings as well as plugging/unplugging headphones.
	if (++soundDevicePollCounter < 60)
		return;
	soundDevicePollCounter = 0;

	if (SoundDefaultDeviceChanged())
		RequestSoundDeviceReopen();
}

static bool trashPending = false;

void TrashSound() {
	trashPending = true;
}

void DoTrashSound() {
	if (dsout) delete dsout;
	if (player) delete player;
	if (player8) delete player8;
	dsout = 0;
	player = 0;
	player8 = 0;
	trashPending = false;
}


void TrashSoundNow() {
	DoTrashSound();
	//is this safe?
}



bool CheckTrashSound() {
	if (trashPending)
	{
		DoTrashSound();
		return true;
	}
	else return false;
}

void win_Throttle() {
	CheckSoundDeviceChange();
	if (CheckTrashSound()) return;
	if (player)
		player->throttle();
}

static bool killsound;
void win_SoundInit(int bits) {
	killsound = false;
	dsout = new OAKRA_Module_OutputDS();
	if (soundoptions & SO_GFOCUS)
		dsout->start(0);
	else
		dsout->start(hAppWnd);

	dsout->beginThread();
	OAKRA_Format fmt;
	fmt.format = bits == 8 ? OAKRA_U8 : OAKRA_S16;
	fmt.channels = FCEU_GetSoundOutputChannels();
	fmt.rate = soundrate;
	fmt.size = OAKRA_Module::calcSize(fmt);
	OAKRA_Voice* voice = dsout->getVoice(fmt);
	if (!voice)
	{
		killsound = true;
		FCEUD_PrintError("Couldn't initialize sound buffers. Sound disabled");
	}

	player = new Player();
	player->channels = fmt.channels;
	player8 = new Player8(player);

	if (voice)
	{
		dsout->lock();
		if (bits == 8) voice->setSource(player8);
		else voice->setSource(player);
		dsout->unlock();
	}
}


int InitSound() {
	bits = 8;

	if (!(soundoptions & SO_FORCE8BIT))
	{
		//no modern system should have this problem, and we dont use primary buffer
		/*if( (!(dscaps.dwFlags&DSCAPS_PRIMARY16BIT) && !(soundoptions&SO_SECONDARY)) ||
		(!(dscaps.dwFlags&DSCAPS_SECONDARY16BIT) && (soundoptions&SO_SECONDARY)))
		FCEUD_PrintError("DirectSound: 16-bit sound is not supported.  Forcing 8-bit sound.");*/

		//if(dscaps.dwFlags&DSCAPS_SECONDARY16BIT)
		bits = 16;
		//else 
		//	FCEUD_PrintError("DirectSound: 16-bit sound is not supported.  Forcing 8-bit sound.")
	}

	ApplyAdvancedMixerSettings();
	win_SoundInit(bits);
	if (killsound)
		TrashSound();

	SoundRememberCurrentDefaultDevice();
	FCEUI_Sound(soundrate);
	return 1;
}


void win_SoundSetScale(int scale) {
	CheckSoundDeviceChange();
	if (CheckTrashSound()) return;
	if (player)
		player->scale = scale;
}

void win_SoundWriteData(int32* buffer, int count) {
	CheckSoundDeviceChange();
	if (CheckTrashSound()) return;
	const int channels = FCEU_GetSoundOutputChannels();
	const int scalarCount = count * channels;
	short* sbuf = (short*)alloca(sizeof(short) * scalarCount);
	for (int i = 0; i < scalarCount; ++i) sbuf[i] = (short)buffer[i];
	if (player) player->receive(scalarCount * 2, sbuf);
}


//--------
//GUI and control APIs


// -------------------------------------------------------------------------
// Advanced per-channel mixer UI (Phase 1.2: visual cleanup + Solo + presets)
// -------------------------------------------------------------------------
#define ADV_MIXER_SLIDER_BASE 1600
#define ADV_MIXER_EDIT_BASE   1700
#define ADV_MIXER_MUTE_BASE   1800
#define ADV_MIXER_SOLO_BASE   1900
#define ADV_MIXER_PAN_BASE    2000
#define ADV_MIXER_PANTEXT_BASE 2100

#define ADV_MIXER_PAGE_COUNT 5

typedef struct AdvancedMixerRow
{
	const char* label;
	int* volume;
	int* muted;
} AdvancedMixerRow;

typedef struct AdvancedMixerPage
{
	const char* tabLabel;
	int firstRow;
	int rowCount;
} AdvancedMixerPage;

static AdvancedMixerRow advancedMixerRows[] =
{
	{ "SQ1",             &soundSquare1vol,       &soundAdvAPUMute[0] },
	{ "SQ2",             &soundSquare2vol,       &soundAdvAPUMute[1] },
	{ "Triangle",        &soundTrianglevol,      &soundAdvAPUMute[2] },
	{ "Noise",           &soundNoisevol,         &soundAdvAPUMute[3] },
	{ "DPCM",            &soundPCMvol,           &soundAdvAPUMute[4] },
	{ "VRC6 Pulse 1",    &soundAdvVRC6Vol[0],    &soundAdvVRC6Mute[0] },
	{ "VRC6 Pulse 2",    &soundAdvVRC6Vol[1],    &soundAdvVRC6Mute[1] },
	{ "VRC6 Saw",        &soundAdvVRC6Vol[2],    &soundAdvVRC6Mute[2] },
	{ "FDS Wave",        &soundAdvFDSVol[0],     &soundAdvFDSMute[0] },
	{ "MMC5 Pulse 1",    &soundAdvMMC5Vol[0],    &soundAdvMMC5Mute[0] },
	{ "MMC5 Pulse 2",    &soundAdvMMC5Vol[1],    &soundAdvMMC5Mute[1] },
	{ "MMC5 PCM",        &soundAdvMMC5Vol[2],    &soundAdvMMC5Mute[2] },
	{ "CH1",             &soundAdvVRC7Vol[0],    &soundAdvVRC7Mute[0] },
	{ "CH2",             &soundAdvVRC7Vol[1],    &soundAdvVRC7Mute[1] },
	{ "CH3",             &soundAdvVRC7Vol[2],    &soundAdvVRC7Mute[2] },
	{ "CH4",             &soundAdvVRC7Vol[3],    &soundAdvVRC7Mute[3] },
	{ "CH5",             &soundAdvVRC7Vol[4],    &soundAdvVRC7Mute[4] },
	{ "CH6",             &soundAdvVRC7Vol[5],    &soundAdvVRC7Mute[5] },
	{ "CH0",             &soundAdvN163Vol[0],    &soundAdvN163Mute[0] },
	{ "CH1",             &soundAdvN163Vol[1],    &soundAdvN163Mute[1] },
	{ "CH2",             &soundAdvN163Vol[2],    &soundAdvN163Mute[2] },
	{ "CH3",             &soundAdvN163Vol[3],    &soundAdvN163Mute[3] },
	{ "CH4",             &soundAdvN163Vol[4],    &soundAdvN163Mute[4] },
	{ "CH5",             &soundAdvN163Vol[5],    &soundAdvN163Mute[5] },
	{ "CH6",             &soundAdvN163Vol[6],    &soundAdvN163Mute[6] },
	{ "CH7",             &soundAdvN163Vol[7],    &soundAdvN163Mute[7] },
	{ "Channel A",       &soundAdvS5BVol[0],     &soundAdvS5BMute[0] },
	{ "Channel B",       &soundAdvS5BVol[1],     &soundAdvS5BMute[1] },
	{ "Channel C",       &soundAdvS5BVol[2],     &soundAdvS5BMute[2] }
};

static AdvancedMixerPage advancedMixerPages[ADV_MIXER_PAGE_COUNT] =
{
	{ "2A03",               0,  5 },
	{ "VRC6 / FDS / MMC5",  5,  7 },
	{ "VRC7",              12,  6 },
	{ "N163",              18,  8 },
	{ "S5B",               26,  3 }
};

#define ADV_MIXER_ROW_COUNT ((int)(sizeof(advancedMixerRows) / sizeof(advancedMixerRows[0])))
static int advancedMixerEditChanging = 0;
static int advancedMixerCurrentPage = 0;
static HWND advancedMixerPageBackgroundWnd = NULL;
static HWND advancedMixerLabelWnd[ADV_MIXER_ROW_COUNT];
static HWND advancedMixerSliderWnd[ADV_MIXER_ROW_COUNT];
static HWND advancedMixerEditWnd[ADV_MIXER_ROW_COUNT];
static HWND advancedMixerMuteWnd[ADV_MIXER_ROW_COUNT];
static HWND advancedMixerSoloWnd[ADV_MIXER_ROW_COUNT];
static HWND advancedMixerPanWnd[ADV_MIXER_ROW_COUNT];
static HWND advancedMixerPanTextWnd[ADV_MIXER_ROW_COUNT];

static INLINE int AdvancedMixerIsStereo(void) { return soundMixerMode ? 1 : 0; }
static INLINE int* AdvancedMixerVolumePtr(int row) { return AdvancedMixerIsStereo() ? &soundStereoVol[row] : advancedMixerRows[row].volume; }
static INLINE int* AdvancedMixerMutePtr(int row) { return AdvancedMixerIsStereo() ? &soundStereoMute[row] : advancedMixerRows[row].muted; }
static INLINE int* AdvancedMixerSoloPtr(int row) { return AdvancedMixerIsStereo() ? &soundStereoSolo[row] : &soundAdvSolo[row]; }
static INLINE int* AdvancedMixerPresetValidPtr(void) { return AdvancedMixerIsStereo() ? soundStereoPresetValid : soundAdvPresetValid; }
static INLINE int* AdvancedMixerPresetSelectedPtr(void) { return AdvancedMixerIsStereo() ? &soundStereoPresetSelected : &soundAdvPresetSelected; }

static const char* kAdvancedMixerPresetDefault = "Default (Flat)";
static const char* kAdvancedMixerPresetUserFmt = "User Preset %d%s";
static const char* kAdvancedMixerPresetEmpty = " (Empty)";
static const char* kAdvancedMixerPresetEmptyMessage = "This preset slot is empty. Save the current mixer settings to the slot first.";
static const char* kAdvancedMixerPresetDefaultSaveMessage = "The built-in Default preset cannot be overwritten. Choose User Preset 1-4 first.";
static const char* kAdvancedMixerPresetClearMessage = "Clear the selected user preset?";
static const char* kAdvancedMixerSoloOff = "Solo: Off";
static const char* kAdvancedMixerSoloFmt = "Solo: %d active";
static const char* kAdvancedMixerPresetGroupMono = "Mono Mixer Preset";
static const char* kAdvancedMixerPresetGroupStereo = "Stereo Mixer Preset";
static const char* kAdvancedMixerInfoMono = "Original Mono mixer. Game audio stays live while this window is open; Volume/Mute/Solo affect only the legacy mono path.";
static const char* kAdvancedMixerInfoStereo = "Stereo/Pan mixer. Game audio stays live; Pan: L100 = hard left, C = center, R100 = hard right.";
static const char* kAdvancedMixerOutputMonoFmt = "Output: Original FCEUX Mono | 1 ch | %d Hz";
static const char* kAdvancedMixerOutputStereoFmt = "Output: Stereo/Pan Mixer | 2 ch | %d Hz";

static int AdvancedMixerDluX(HWND hwndDlg, int value)
{
	RECT r = { 0, 0, value, 0 };
	MapDialogRect(hwndDlg, &r);
	return r.right;
}

static int AdvancedMixerDluY(HWND hwndDlg, int value)
{
	RECT r = { 0, 0, 0, value };
	MapDialogRect(hwndDlg, &r);
	return r.bottom;
}

static void AdvancedMixerSetEdit(HWND hwndDlg, int row)
{
	char buf[16]; if (row < 0 || row >= ADV_MIXER_ROW_COUNT) return;
	sprintf(buf, "%d", *AdvancedMixerVolumePtr(row));
	advancedMixerEditChanging++; SetDlgItemText(hwndDlg, ADV_MIXER_EDIT_BASE + row, buf); advancedMixerEditChanging--;
}

static void AdvancedMixerSetPanText(HWND hwndDlg, int row)
{
	if (!AdvancedMixerIsStereo() || row < 0 || row >= ADV_MIXER_ROW_COUNT) return;
	char buf[16]; int p = ClampSoundValue(soundStereoPan[row],256);
	if (p == 128) strcpy(buf,"C");
	else if (p < 128) sprintf(buf,"L%d", (128-p)*100/128);
	else sprintf(buf,"R%d", (p-128)*100/128);
	SetDlgItemText(hwndDlg, ADV_MIXER_PANTEXT_BASE + row, buf);
}

static int AdvancedMixerSoloCount(void)
{
	int count=0; for(int i=0;i<ADV_MIXER_ROW_COUNT;++i) if(*AdvancedMixerSoloPtr(i)) ++count; return count;
}
static void AdvancedMixerRefreshSoloStatus(HWND hwndDlg)
{
	char buf[64]; int count=AdvancedMixerSoloCount();
	if(!count) SetDlgItemText(hwndDlg,IDC_ADV_MIXER_SOLO_STATUS,kAdvancedMixerSoloOff);
	else { sprintf(buf,kAdvancedMixerSoloFmt,count); SetDlgItemText(hwndDlg,IDC_ADV_MIXER_SOLO_STATUS,buf); }
}
static void AdvancedMixerRefreshRow(HWND hwndDlg,int row)
{
	if(row<0||row>=ADV_MIXER_ROW_COUNT)return;
	SendDlgItemMessage(hwndDlg,ADV_MIXER_SLIDER_BASE+row,TBM_SETPOS,TRUE,ClampSoundValue(*AdvancedMixerVolumePtr(row),256));
	CheckDlgButton(hwndDlg,ADV_MIXER_MUTE_BASE+row,*AdvancedMixerMutePtr(row)?BST_CHECKED:BST_UNCHECKED);
	CheckDlgButton(hwndDlg,ADV_MIXER_SOLO_BASE+row,*AdvancedMixerSoloPtr(row)?BST_CHECKED:BST_UNCHECKED);
	if(AdvancedMixerIsStereo()) { SendDlgItemMessage(hwndDlg,ADV_MIXER_PAN_BASE+row,TBM_SETPOS,TRUE,ClampSoundValue(soundStereoPan[row],256)); AdvancedMixerSetPanText(hwndDlg,row); }
	AdvancedMixerSetEdit(hwndDlg,row);
}
static void AdvancedMixerRefreshAll(HWND hwndDlg){for(int i=0;i<ADV_MIXER_ROW_COUNT;++i)AdvancedMixerRefreshRow(hwndDlg,i);AdvancedMixerRefreshSoloStatus(hwndDlg);}
static void AdvancedMixerClearSolo(void){for(int i=0;i<ADV_MIXER_ROW_COUNT;++i)*AdvancedMixerSoloPtr(i)=0;}

static void AdvancedMixerResetRange(int firstRow,int rowCount)
{
	for(int i=0;i<rowCount;++i){int row=firstRow+i;if(row<0||row>=ADV_MIXER_ROW_COUNT)continue;
		*AdvancedMixerVolumePtr(row)=256;*AdvancedMixerMutePtr(row)=0;*AdvancedMixerSoloPtr(row)=0;
		if(AdvancedMixerIsStereo())soundStereoPan[row]=128;}
}
static void AdvancedMixerResetAPU(void)
{
	if(AdvancedMixerIsStereo()) AdvancedMixerResetRange(0,5);
	else { for(int i=0;i<5;++i){soundAdvAPUMute[i]=0;soundAdvSolo[i]=0;} }
}
static void AdvancedMixerResetExpansion(void)
{
	if(AdvancedMixerIsStereo()) AdvancedMixerResetRange(5,ADV_MIXER_CHANNEL_COUNT-5);
	else { for(int i=0;i<3;++i){soundAdvVRC6Vol[i]=256;soundAdvVRC6Mute[i]=0;} for(int i=0;i<6;++i){soundAdvVRC7Vol[i]=256;soundAdvVRC7Mute[i]=0;}
		soundAdvFDSVol[0]=256;soundAdvFDSMute[0]=0;for(int i=0;i<3;++i){soundAdvMMC5Vol[i]=256;soundAdvMMC5Mute[i]=0;}
		for(int i=0;i<8;++i){soundAdvN163Vol[i]=256;soundAdvN163Mute[i]=0;}for(int i=0;i<3;++i){soundAdvS5BVol[i]=256;soundAdvS5BMute[i]=0;}
		for(int i=5;i<ADV_MIXER_CHANNEL_COUNT;++i)soundAdvSolo[i]=0; }
}
static void AdvancedMixerResetCurrentPage(void){if(advancedMixerCurrentPage<0||advancedMixerCurrentPage>=ADV_MIXER_PAGE_COUNT)advancedMixerCurrentPage=0;AdvancedMixerResetRange(advancedMixerPages[advancedMixerCurrentPage].firstRow,advancedMixerPages[advancedMixerCurrentPage].rowCount);}
static void AdvancedMixerResetAll(void){AdvancedMixerResetRange(0,ADV_MIXER_ROW_COUNT);}

static void AdvancedMixerRefreshWidth(HWND hwndDlg)
{
	if (!hwndDlg) return;
	const int width = ClampSoundValue(soundStereoWidth, 200);
	SendDlgItemMessage(hwndDlg, IDC_ADV_MIXER_WIDTH_SLIDER, TBM_SETPOS, TRUE, width);
	char buf[16]; sprintf(buf, "%d%%", width); SetDlgItemText(hwndDlg, IDC_ADV_MIXER_WIDTH_TEXT, buf);
}

static void AdvancedMixerCenterAllPan(void)
{
	for (int i = 0; i < ADV_MIXER_ROW_COUNT; ++i) soundStereoPan[i] = 128;
}

static void AdvancedMixerSwapLR(void)
{
	for (int i = 0; i < ADV_MIXER_ROW_COUNT; ++i) soundStereoPan[i] = 256 - ClampSoundValue(soundStereoPan[i], 256);
}

static void AdvancedMixerApplyPanLayout(int layout)
{
	static const int apu[5] = { 64,192,128,96,160 };
	static const int vrc6[3] = { 64,192,128 };
	static const int mmc5[3] = { 64,192,128 };
	static const int vrc7[6] = { 48,88,120,136,168,208 };
	static const int n163[8] = { 48,80,112,128,128,144,176,208 };
	static const int s5b[3] = { 64,128,192 };
	if (layout == 0 || layout == 2)
		for (int i = 0; i < 5; ++i) soundStereoPan[i] = apu[i];
	if (layout == 1 || layout == 2)
	{
		for (int i = 0; i < 3; ++i) soundStereoPan[5+i] = vrc6[i];
		soundStereoPan[8] = 128;
		for (int i = 0; i < 3; ++i) soundStereoPan[9+i] = mmc5[i];
		for (int i = 0; i < 6; ++i) soundStereoPan[12+i] = vrc7[i];
		for (int i = 0; i < 8; ++i) soundStereoPan[18+i] = n163[i];
		for (int i = 0; i < 3; ++i) soundStereoPan[26+i] = s5b[i];
	}
}

static void AdvancedMixerRefreshModeUI(HWND hwndDlg)
{
	if (!hwndDlg) return;
	char buf[160];
	SetDlgItemText(hwndDlg, IDC_ADV_MIXER_PRESET_GROUP, AdvancedMixerIsStereo() ? kAdvancedMixerPresetGroupStereo : kAdvancedMixerPresetGroupMono);
	SetDlgItemText(hwndDlg, IDC_ADV_MIXER_INFO, AdvancedMixerIsStereo() ? kAdvancedMixerInfoStereo : kAdvancedMixerInfoMono);
	sprintf(buf, AdvancedMixerIsStereo() ? kAdvancedMixerOutputStereoFmt : kAdvancedMixerOutputMonoFmt, soundrate);
	SetDlgItemText(hwndDlg, IDC_ADV_MIXER_OUTPUT_STATUS, buf);
	const BOOL stereo = AdvancedMixerIsStereo() ? TRUE : FALSE;
	const int stereoIds[] = { IDC_ADV_MIXER_WIDTH_LABEL, IDC_ADV_MIXER_WIDTH_SLIDER, IDC_ADV_MIXER_WIDTH_TEXT,
		IDC_ADV_MIXER_PAN_LAYOUT_LABEL, IDC_ADV_MIXER_PAN_LAYOUT_COMBO, IDC_ADV_MIXER_PAN_LAYOUT_APPLY,
		IDC_ADV_MIXER_CENTER_ALL, IDC_ADV_MIXER_SWAP_LR };
	for (int i = 0; i < (int)(sizeof(stereoIds)/sizeof(stereoIds[0])); ++i) EnableWindow(GetDlgItem(hwndDlg, stereoIds[i]), stereo);
	AdvancedMixerRefreshWidth(hwndDlg);
}

static void AdvancedMixerRefreshPresetCombo(HWND hwndDlg,int keepSelection)
{
	HWND combo=GetDlgItem(hwndDlg,IDC_ADV_MIXER_PRESET_COMBO);if(!combo)return;int* valid=AdvancedMixerPresetValidPtr();int* selectedPtr=AdvancedMixerPresetSelectedPtr();
	int selected=keepSelection;if(selected<0||selected>ADV_MIXER_USER_PRESET_COUNT)selected=ClampSoundValue(*selectedPtr,ADV_MIXER_USER_PRESET_COUNT);
	SendMessage(combo,CB_RESETCONTENT,0,0);SendMessage(combo,CB_ADDSTRING,0,(LPARAM)kAdvancedMixerPresetDefault);
	for(int i=0;i<ADV_MIXER_USER_PRESET_COUNT;++i){char buf[64];sprintf(buf,kAdvancedMixerPresetUserFmt,i+1,valid[i]?"":kAdvancedMixerPresetEmpty);SendMessage(combo,CB_ADDSTRING,0,(LPARAM)buf);}
	SendMessage(combo,CB_SETCURSEL,selected,0);*selectedPtr=selected;
}
static int AdvancedMixerGetPresetSelection(HWND hwndDlg){int sel=(int)SendDlgItemMessage(hwndDlg,IDC_ADV_MIXER_PRESET_COMBO,CB_GETCURSEL,0,0);if(sel<0||sel>ADV_MIXER_USER_PRESET_COUNT)sel=0;return sel;}
static void AdvancedMixerUpdatePresetButtons(HWND hwndDlg){int sel=AdvancedMixerGetPresetSelection(hwndDlg);int* valid=AdvancedMixerPresetValidPtr();EnableWindow(GetDlgItem(hwndDlg,IDC_ADV_MIXER_PRESET_LOAD),(sel==0||valid[sel-1])?TRUE:FALSE);EnableWindow(GetDlgItem(hwndDlg,IDC_ADV_MIXER_PRESET_SAVE),sel>0);EnableWindow(GetDlgItem(hwndDlg,IDC_ADV_MIXER_PRESET_CLEAR),(sel>0&&valid[sel-1])?TRUE:FALSE);}
static BOOL AdvancedMixerLoadPreset(HWND hwndDlg,int sel)
{
	int* selectedPtr=AdvancedMixerPresetSelectedPtr(); if(sel<=0){AdvancedMixerResetAll();AdvancedMixerClearSolo();if(AdvancedMixerIsStereo())soundStereoWidth=100;*selectedPtr=0;return TRUE;} int slot=sel-1; int* valid=AdvancedMixerPresetValidPtr();
	if(slot<0||slot>=ADV_MIXER_USER_PRESET_COUNT||!valid[slot]){MessageBox(hwndDlg,kAdvancedMixerPresetEmptyMessage,"Advanced Mixer",MB_OK|MB_ICONINFORMATION);return FALSE;}
	for(int i=0;i<ADV_MIXER_ROW_COUNT;++i){if(AdvancedMixerIsStereo()){soundStereoVol[i]=ClampSoundValue(soundStereoPresetVol[slot][i],256);soundStereoMute[i]=soundStereoPresetMute[slot][i]?1:0;soundStereoPan[i]=ClampSoundValue(soundStereoPresetPan[slot][i],256);}else{*advancedMixerRows[i].volume=ClampSoundValue(soundAdvPresetVol[slot][i],256);*advancedMixerRows[i].muted=soundAdvPresetMute[slot][i]?1:0;}}
	if(AdvancedMixerIsStereo()) soundStereoWidth=ClampSoundValue(soundStereoPresetWidth[slot],200);
	AdvancedMixerClearSolo();*selectedPtr=sel;return TRUE;
}
static BOOL AdvancedMixerSavePreset(HWND hwndDlg,int sel)
{
	if(sel<=0){MessageBox(hwndDlg,kAdvancedMixerPresetDefaultSaveMessage,"Advanced Mixer",MB_OK|MB_ICONINFORMATION);return FALSE;}int slot=sel-1;if(slot<0||slot>=ADV_MIXER_USER_PRESET_COUNT)return FALSE;
	for(int i=0;i<ADV_MIXER_ROW_COUNT;++i){if(AdvancedMixerIsStereo()){soundStereoPresetVol[slot][i]=ClampSoundValue(soundStereoVol[i],256);soundStereoPresetMute[slot][i]=soundStereoMute[i]?1:0;soundStereoPresetPan[slot][i]=ClampSoundValue(soundStereoPan[i],256);}else{soundAdvPresetVol[slot][i]=ClampSoundValue(*advancedMixerRows[i].volume,256);soundAdvPresetMute[slot][i]=*advancedMixerRows[i].muted?1:0;}}
	if(AdvancedMixerIsStereo()) soundStereoPresetWidth[slot]=ClampSoundValue(soundStereoWidth,200);
	AdvancedMixerPresetValidPtr()[slot]=1;*AdvancedMixerPresetSelectedPtr()=sel;AdvancedMixerRefreshPresetCombo(hwndDlg,sel);AdvancedMixerUpdatePresetButtons(hwndDlg);return TRUE;
}
static void AdvancedMixerClearPreset(HWND hwndDlg,int sel)
{
	if(sel<=0)return;int slot=sel-1;int* valid=AdvancedMixerPresetValidPtr();if(slot<0||slot>=ADV_MIXER_USER_PRESET_COUNT||!valid[slot])return;if(MessageBox(hwndDlg,kAdvancedMixerPresetClearMessage,"Advanced Mixer",MB_YESNO|MB_ICONQUESTION)!=IDYES)return;
	valid[slot]=0;for(int i=0;i<ADV_MIXER_ROW_COUNT;++i){if(AdvancedMixerIsStereo()){soundStereoPresetVol[slot][i]=0;soundStereoPresetMute[slot][i]=0;soundStereoPresetPan[slot][i]=128;}else{soundAdvPresetVol[slot][i]=0;soundAdvPresetMute[slot][i]=0;}}
	if(AdvancedMixerIsStereo()) soundStereoPresetWidth[slot]=100;
	AdvancedMixerRefreshPresetCombo(hwndDlg,sel);AdvancedMixerUpdatePresetButtons(hwndDlg);
}

static void AdvancedMixerGetPageRect(HWND hwndDlg, RECT* pageRect)
{
	HWND tab = GetDlgItem(hwndDlg, IDC_ADV_MIXER_TAB);
	if (!tab)
	{
		SetRectEmpty(pageRect);
		return;
	}

	GetClientRect(tab, pageRect);
	TabCtrl_AdjustRect(tab, FALSE, pageRect);
	MapWindowPoints(tab, hwndDlg, (POINT*)pageRect, 2);
}

static void AdvancedMixerLayoutCurrentPage(HWND hwndDlg)
{
	RECT pageRect; AdvancedMixerGetPageRect(hwndDlg,&pageRect); if(IsRectEmpty(&pageRect))return;
	const int marginX=AdvancedMixerDluX(hwndDlg,8),marginY=AdvancedMixerDluY(hwndDlg,6),headerH=AdvancedMixerDluY(hwndDlg,12),rowStep=AdvancedMixerDluY(hwndDlg,19);
	const int labelW=AdvancedMixerDluX(hwndDlg,82),editW=AdvancedMixerDluX(hwndDlg,34),muteW=AdvancedMixerDluX(hwndDlg,42),soloW=AdvancedMixerDluX(hwndDlg,38),gap=AdvancedMixerDluX(hwndDlg,5);
	const int panW=AdvancedMixerDluX(hwndDlg,92),panTextW=AdvancedMixerDluX(hwndDlg,34),labelH=AdvancedMixerDluY(hwndDlg,12),editH=AdvancedMixerDluY(hwndDlg,13),sliderH=AdvancedMixerDluY(hwndDlg,16);
	const int left=pageRect.left+marginX,right=pageRect.right-marginX,sliderX=left+labelW+gap,soloX=right-soloW,muteX=soloX-gap-muteW;
	int editX,sliderW,panX=0,panTextX=0;
	if(AdvancedMixerIsStereo()){panTextX=muteX-gap-panTextW;panX=panTextX-gap-panW;editX=panX-gap-editW;sliderW=editX-gap-sliderX;}
	else {editX=muteX-gap-editW;sliderW=editX-gap-sliderX;}
	if(sliderW<AdvancedMixerDluX(hwndDlg,80))sliderW=AdvancedMixerDluX(hwndDlg,80);
	if(advancedMixerPageBackgroundWnd)MoveWindow(advancedMixerPageBackgroundWnd,pageRect.left,pageRect.top,pageRect.right-pageRect.left,pageRect.bottom-pageRect.top,TRUE);
	const int headerY=pageRect.top+marginY;
	MoveWindow(GetDlgItem(hwndDlg,IDC_ADV_MIXER_HEADER_CHANNEL),left,headerY,labelW,headerH,TRUE);
	MoveWindow(GetDlgItem(hwndDlg,IDC_ADV_MIXER_HEADER_VOLUME),sliderX,headerY,sliderW+gap+editW,headerH,TRUE);
	HWND panHeader=GetDlgItem(hwndDlg,IDC_ADV_MIXER_HEADER_PAN); ShowWindow(panHeader,AdvancedMixerIsStereo()?SW_SHOW:SW_HIDE);
	if(AdvancedMixerIsStereo())MoveWindow(panHeader,panX,headerY,panW+gap+panTextW,headerH,TRUE);
	MoveWindow(GetDlgItem(hwndDlg,IDC_ADV_MIXER_HEADER_MUTE),muteX,headerY,muteW,headerH,TRUE);MoveWindow(GetDlgItem(hwndDlg,IDC_ADV_MIXER_HEADER_SOLO),soloX,headerY,soloW,headerH,TRUE);
	for(int i=0;i<ADV_MIXER_ROW_COUNT;++i){ShowWindow(advancedMixerLabelWnd[i],SW_HIDE);ShowWindow(advancedMixerSliderWnd[i],SW_HIDE);ShowWindow(advancedMixerEditWnd[i],SW_HIDE);ShowWindow(advancedMixerMuteWnd[i],SW_HIDE);ShowWindow(advancedMixerSoloWnd[i],SW_HIDE);ShowWindow(advancedMixerPanWnd[i],SW_HIDE);ShowWindow(advancedMixerPanTextWnd[i],SW_HIDE);}
	if(advancedMixerCurrentPage<0||advancedMixerCurrentPage>=ADV_MIXER_PAGE_COUNT)advancedMixerCurrentPage=0;const AdvancedMixerPage* page=&advancedMixerPages[advancedMixerCurrentPage];
	for(int i=0;i<page->rowCount;++i){int row=page->firstRow+i,y=headerY+headerH+AdvancedMixerDluY(hwndDlg,2)+i*rowStep;
		MoveWindow(advancedMixerLabelWnd[row],left,y+AdvancedMixerDluY(hwndDlg,2),labelW,labelH,TRUE);MoveWindow(advancedMixerSliderWnd[row],sliderX,y,sliderW,sliderH,TRUE);MoveWindow(advancedMixerEditWnd[row],editX,y,editW,editH,TRUE);
		if(AdvancedMixerIsStereo()){MoveWindow(advancedMixerPanWnd[row],panX,y,panW,sliderH,TRUE);MoveWindow(advancedMixerPanTextWnd[row],panTextX,y,panTextW,editH,TRUE);ShowWindow(advancedMixerPanWnd[row],SW_SHOW);ShowWindow(advancedMixerPanTextWnd[row],SW_SHOW);}
		MoveWindow(advancedMixerMuteWnd[row],muteX,y,muteW,editH,TRUE);MoveWindow(advancedMixerSoloWnd[row],soloX,y,soloW,editH,TRUE);
		ShowWindow(advancedMixerLabelWnd[row],SW_SHOW);ShowWindow(advancedMixerSliderWnd[row],SW_SHOW);ShowWindow(advancedMixerEditWnd[row],SW_SHOW);ShowWindow(advancedMixerMuteWnd[row],SW_SHOW);ShowWindow(advancedMixerSoloWnd[row],SW_SHOW);}
}

static void AdvancedMixerCreateRows(HWND hwndDlg)
{
	HFONT hFont = (HFONT)SendMessage(hwndDlg, WM_GETFONT, 0, 0);
	HWND tab = GetDlgItem(hwndDlg, IDC_ADV_MIXER_TAB);

	advancedMixerCurrentPage = 0;
	for (int i = 0; i < ADV_MIXER_ROW_COUNT; ++i)
	{
		advancedMixerLabelWnd[i] = NULL;
		advancedMixerSliderWnd[i] = NULL;
		advancedMixerEditWnd[i] = NULL;
		advancedMixerMuteWnd[i] = NULL;
		advancedMixerSoloWnd[i] = NULL;
		advancedMixerPanWnd[i] = NULL;
		advancedMixerPanTextWnd[i] = NULL;
	}

	if (tab)
	{
		for (int i = 0; i < ADV_MIXER_PAGE_COUNT; ++i)
		{
			TCITEM item;
			ZeroMemory(&item, sizeof(item));
			item.mask = TCIF_TEXT;
			item.pszText = (LPSTR)advancedMixerPages[i].tabLabel;
			TabCtrl_InsertItem(tab, i, &item);
		}
		TabCtrl_SetCurSel(tab, 0);
	}

	advancedMixerPageBackgroundWnd = CreateWindowEx(0, "STATIC", "",
		WS_CHILD | WS_VISIBLE | WS_DISABLED | SS_LEFT,
		0, 0, 10, 10, hwndDlg, (HMENU)0, fceu_hInstance, NULL);
	if (advancedMixerPageBackgroundWnd && hFont)
		SendMessage(advancedMixerPageBackgroundWnd, WM_SETFONT, (WPARAM)hFont, TRUE);
	for (int i = 0; i < ADV_MIXER_ROW_COUNT; ++i)
	{
		advancedMixerLabelWnd[i] = CreateWindowEx(0, "STATIC", advancedMixerRows[i].label,
			WS_CHILD | SS_LEFT | SS_CENTERIMAGE, 0, 0, 10, 10,
			hwndDlg, (HMENU)0, fceu_hInstance, NULL);
		if (hFont) SendMessage(advancedMixerLabelWnd[i], WM_SETFONT, (WPARAM)hFont, TRUE);

		advancedMixerSliderWnd[i] = CreateWindowEx(0, "msctls_trackbar32", "",
			WS_CHILD | WS_TABSTOP | TBS_HORZ | TBS_NOTICKS,
			0, 0, 10, 10, hwndDlg,
			(HMENU)(INT_PTR)(ADV_MIXER_SLIDER_BASE + i), fceu_hInstance, NULL);
		SendMessage(advancedMixerSliderWnd[i], TBM_SETRANGE, TRUE, MAKELONG(0, 256));
		SendMessage(advancedMixerSliderWnd[i], TBM_SETPAGESIZE, 0, 16);
		if (hFont) SendMessage(advancedMixerSliderWnd[i], WM_SETFONT, (WPARAM)hFont, TRUE);

		advancedMixerEditWnd[i] = CreateWindowEx(WS_EX_CLIENTEDGE, "EDIT", "",
			WS_CHILD | WS_TABSTOP | ES_NUMBER | ES_AUTOHSCROLL,
			0, 0, 10, 10, hwndDlg,
			(HMENU)(INT_PTR)(ADV_MIXER_EDIT_BASE + i), fceu_hInstance, NULL);
		SendMessage(advancedMixerEditWnd[i], EM_SETLIMITTEXT, 3, 0);
		if (hFont) SendMessage(advancedMixerEditWnd[i], WM_SETFONT, (WPARAM)hFont, TRUE);

		advancedMixerMuteWnd[i] = CreateWindowEx(0, "BUTTON", "Mute",
			WS_CHILD | WS_TABSTOP | BS_AUTOCHECKBOX,
			0, 0, 10, 10, hwndDlg,
			(HMENU)(INT_PTR)(ADV_MIXER_MUTE_BASE + i), fceu_hInstance, NULL);
		if (hFont) SendMessage(advancedMixerMuteWnd[i], WM_SETFONT, (WPARAM)hFont, TRUE);

		advancedMixerSoloWnd[i] = CreateWindowEx(0, "BUTTON", "Solo",
			WS_CHILD | WS_TABSTOP | BS_AUTOCHECKBOX,
			0, 0, 10, 10, hwndDlg,
			(HMENU)(INT_PTR)(ADV_MIXER_SOLO_BASE + i), fceu_hInstance, NULL);
		if (hFont) SendMessage(advancedMixerSoloWnd[i], WM_SETFONT, (WPARAM)hFont, TRUE);

		advancedMixerPanWnd[i] = CreateWindowEx(0, "msctls_trackbar32", "",
			WS_CHILD | WS_TABSTOP | TBS_HORZ | TBS_NOTICKS, 0,0,10,10, hwndDlg,
			(HMENU)(INT_PTR)(ADV_MIXER_PAN_BASE + i), fceu_hInstance, NULL);
		SendMessage(advancedMixerPanWnd[i], TBM_SETRANGE, TRUE, MAKELONG(0,256));
		SendMessage(advancedMixerPanWnd[i], TBM_SETPAGESIZE, 0, 16);
		if (hFont) SendMessage(advancedMixerPanWnd[i], WM_SETFONT, (WPARAM)hFont, TRUE);
		advancedMixerPanTextWnd[i] = CreateWindowEx(WS_EX_CLIENTEDGE, "STATIC", "C",
			WS_CHILD | SS_CENTER | SS_CENTERIMAGE, 0,0,10,10, hwndDlg,
			(HMENU)(INT_PTR)(ADV_MIXER_PANTEXT_BASE + i), fceu_hInstance, NULL);
		if (hFont) SendMessage(advancedMixerPanTextWnd[i], WM_SETFONT, (WPARAM)hFont, TRUE);
	}

	const int advancedMixerHeaderIds[] = {
		IDC_ADV_MIXER_HEADER_CHANNEL, IDC_ADV_MIXER_HEADER_VOLUME,
		IDC_ADV_MIXER_HEADER_PAN, IDC_ADV_MIXER_HEADER_MUTE, IDC_ADV_MIXER_HEADER_SOLO
	};
	for (int i = 0; i < 5; ++i)
	{
		HWND header = GetDlgItem(hwndDlg, advancedMixerHeaderIds[i]);
		if (header) SetWindowPos(header, HWND_TOP, 0, 0, 0, 0,
			SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
	}

	HWND panLayout = GetDlgItem(hwndDlg, IDC_ADV_MIXER_PAN_LAYOUT_COMBO);
	if (panLayout) {
		SendMessage(panLayout, CB_ADDSTRING, 0, (LPARAM)"2A03 Spread");
		SendMessage(panLayout, CB_ADDSTRING, 0, (LPARAM)"Expansion Spread");
		SendMessage(panLayout, CB_ADDSTRING, 0, (LPARAM)"Balanced Full Mix");
		SendMessage(panLayout, CB_SETCURSEL, 2, 0);
	}
	SendDlgItemMessage(hwndDlg, IDC_ADV_MIXER_WIDTH_SLIDER, TBM_SETRANGE, TRUE, MAKELONG(0,200));
	SendDlgItemMessage(hwndDlg, IDC_ADV_MIXER_WIDTH_SLIDER, TBM_SETPAGESIZE, 0, 10);
	AdvancedMixerRefreshPresetCombo(hwndDlg, ClampSoundValue(*AdvancedMixerPresetSelectedPtr(), ADV_MIXER_USER_PRESET_COUNT));
	AdvancedMixerUpdatePresetButtons(hwndDlg);
	AdvancedMixerRefreshAll(hwndDlg);
	AdvancedMixerLayoutCurrentPage(hwndDlg);
	AdvancedMixerRefreshModeUI(hwndDlg);
}

static INT_PTR CALLBACK AdvancedMixerDlgProc(HWND hwndDlg, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
	switch (uMsg)
	{
	case WM_INITDIALOG:
		hAdvancedMixer = hwndDlg;
		AdvancedMixerCreateRows(hwndDlg);
		AdvancedMixerRefreshModeUI(hwndDlg);
		return TRUE;

	case WM_SIZE:
		AdvancedMixerLayoutCurrentPage(hwndDlg);
		return TRUE;

	case WM_NOTIFY:
		{
			LPNMHDR hdr = (LPNMHDR)lParam;
			if (hdr && hdr->idFrom == IDC_ADV_MIXER_TAB && hdr->code == TCN_SELCHANGE)
			{
				advancedMixerCurrentPage = TabCtrl_GetCurSel(GetDlgItem(hwndDlg, IDC_ADV_MIXER_TAB));
				if (advancedMixerCurrentPage < 0) advancedMixerCurrentPage = 0;
				AdvancedMixerLayoutCurrentPage(hwndDlg);
				return TRUE;
			}
		}
		break;

	case WM_HSCROLL:
		if ((HWND)lParam)
		{
			int id = GetDlgCtrlID((HWND)lParam);
			if (id == IDC_ADV_MIXER_WIDTH_SLIDER && AdvancedMixerIsStereo()) { soundStereoWidth = (int)SendMessage((HWND)lParam, TBM_GETPOS, 0, 0); AdvancedMixerRefreshWidth(hwndDlg); ApplyAdvancedMixerSettings(); return TRUE; }
			int row = id - ADV_MIXER_SLIDER_BASE;
			if (row >= 0 && row < ADV_MIXER_ROW_COUNT) { *AdvancedMixerVolumePtr(row) = (int)SendMessage((HWND)lParam, TBM_GETPOS, 0, 0); AdvancedMixerSetEdit(hwndDlg,row); ApplyAdvancedMixerSettings(); return TRUE; }
			row = id - ADV_MIXER_PAN_BASE;
			if (AdvancedMixerIsStereo() && row >= 0 && row < ADV_MIXER_ROW_COUNT) { soundStereoPan[row] = (int)SendMessage((HWND)lParam, TBM_GETPOS, 0, 0); AdvancedMixerSetPanText(hwndDlg,row); ApplyAdvancedMixerSettings(); return TRUE; }
		}
		break;

	case WM_COMMAND:
		{
			const int id = LOWORD(wParam);
			const int code = HIWORD(wParam);

			if (id == BTN_CLOSE && code == BN_CLICKED)
			{
				DestroyWindow(hwndDlg);
				return TRUE;
			}
			if (id == IDC_ADV_MIXER_CENTER_ALL && code == BN_CLICKED && AdvancedMixerIsStereo())
			{
				AdvancedMixerCenterAllPan(); AdvancedMixerRefreshAll(hwndDlg); ApplyAdvancedMixerSettings(); return TRUE;
			}
			if (id == IDC_ADV_MIXER_SWAP_LR && code == BN_CLICKED && AdvancedMixerIsStereo())
			{
				AdvancedMixerSwapLR(); AdvancedMixerRefreshAll(hwndDlg); ApplyAdvancedMixerSettings(); return TRUE;
			}
			if (id == IDC_ADV_MIXER_PAN_LAYOUT_APPLY && code == BN_CLICKED && AdvancedMixerIsStereo())
			{
				int layout=(int)SendDlgItemMessage(hwndDlg,IDC_ADV_MIXER_PAN_LAYOUT_COMBO,CB_GETCURSEL,0,0); if(layout<0)layout=2;
				AdvancedMixerApplyPanLayout(layout); AdvancedMixerRefreshAll(hwndDlg); ApplyAdvancedMixerSettings(); return TRUE;
			}
			if (id == IDC_ADV_MIXER_PRESET_COMBO && code == CBN_SELCHANGE)
			{
				*AdvancedMixerPresetSelectedPtr() = AdvancedMixerGetPresetSelection(hwndDlg);
				AdvancedMixerUpdatePresetButtons(hwndDlg);
				return TRUE;
			}
			if (id == IDC_ADV_MIXER_PRESET_LOAD && code == BN_CLICKED)
			{
				if (AdvancedMixerLoadPreset(hwndDlg, AdvancedMixerGetPresetSelection(hwndDlg)))
				{
					AdvancedMixerRefreshAll(hwndDlg);
					AdvancedMixerRefreshModeUI(hwndDlg);
					ApplyAdvancedMixerSettings();
				}
				return TRUE;
			}
			if (id == IDC_ADV_MIXER_PRESET_SAVE && code == BN_CLICKED)
			{
				AdvancedMixerSavePreset(hwndDlg, AdvancedMixerGetPresetSelection(hwndDlg));
				return TRUE;
			}
			if (id == IDC_ADV_MIXER_PRESET_CLEAR && code == BN_CLICKED)
			{
				AdvancedMixerClearPreset(hwndDlg, AdvancedMixerGetPresetSelection(hwndDlg));
				return TRUE;
			}
			if (id == IDC_ADV_MIXER_CLEAR_SOLO && code == BN_CLICKED)
			{
				AdvancedMixerClearSolo();
				AdvancedMixerRefreshAll(hwndDlg);
				ApplyAdvancedMixerSettings();
				return TRUE;
			}
			if (id == IDC_ADV_MIXER_RESET_PAGE && code == BN_CLICKED)
			{
				AdvancedMixerResetCurrentPage();
				AdvancedMixerRefreshAll(hwndDlg);
				ApplyAdvancedMixerSettings();
				return TRUE;
			}
			if (id == IDC_ADV_MIXER_RESET && code == BN_CLICKED)
			{
				AdvancedMixerResetAll();
				if (AdvancedMixerIsStereo()) soundStereoWidth = 100;
				AdvancedMixerRefreshAll(hwndDlg);
				AdvancedMixerRefreshModeUI(hwndDlg);
				ApplyAdvancedMixerSettings();
				return TRUE;
			}

			int row = id - ADV_MIXER_MUTE_BASE;
			if (row >= 0 && row < ADV_MIXER_ROW_COUNT && code == BN_CLICKED)
			{
				*AdvancedMixerMutePtr(row) = (IsDlgButtonChecked(hwndDlg, id) == BST_CHECKED) ? 1 : 0;
				ApplyAdvancedMixerSettings();
				return TRUE;
			}

			row = id - ADV_MIXER_SOLO_BASE;
			if (row >= 0 && row < ADV_MIXER_ROW_COUNT && code == BN_CLICKED)
			{
				*AdvancedMixerSoloPtr(row) = (IsDlgButtonChecked(hwndDlg, id) == BST_CHECKED) ? 1 : 0;
				AdvancedMixerRefreshSoloStatus(hwndDlg);
				ApplyAdvancedMixerSettings();
				return TRUE;
			}

			row = id - ADV_MIXER_EDIT_BASE;
			if (row >= 0 && row < ADV_MIXER_ROW_COUNT && code == EN_CHANGE && !advancedMixerEditChanging)
			{
				BOOL ok = FALSE;
				int value = (int)GetDlgItemInt(hwndDlg, id, &ok, FALSE);
				if (ok)
				{
					value = ClampSoundValue(value, 256);
					*AdvancedMixerVolumePtr(row) = value;
					SendDlgItemMessage(hwndDlg, ADV_MIXER_SLIDER_BASE + row, TBM_SETPOS, TRUE, value);
					ApplyAdvancedMixerSettings();
				}
				return TRUE;
			}
		}
		break;

	case WM_CLOSE:
		DestroyWindow(hwndDlg);
		return TRUE;

	case WM_DESTROY:
		if (hAdvancedMixer == hwndDlg) hAdvancedMixer = 0;
		return TRUE;
	}
	return FALSE;
}

HWND uug = 0;

static void UpdateSD(HWND hwndDlg)
{
	int t;
	if (hAdvancedMixer) AdvancedMixerRefreshModeUI(hAdvancedMixer);

	CheckDlgButton(hwndDlg, CHECK_SOUND_ENABLED, soundo ? BST_CHECKED : BST_UNCHECKED);
	// The option formerly flagged by SO_SECONDARY can no longer be disabled.
	// CheckDlgButton(hwndDlg,123,(soundoptions&SO_SECONDARY)?BST_CHECKED:BST_UNCHECKED);
	CheckDlgButton(hwndDlg, CHECK_SOUND_GLOBAL_FOCUS, (soundoptions & SO_GFOCUS) ? BST_CHECKED : BST_UNCHECKED);
	CheckDlgButton(hwndDlg, CHECK_SOUND_MUTEFA, (soundoptions & SO_MUTEFA) ? BST_CHECKED : BST_UNCHECKED);
	CheckDlgButton(hwndDlg, CHECK_SOUND_MUTETURBO, (muteTurbo) ? BST_CHECKED : BST_UNCHECKED);
	CheckDlgButton(hwndDlg, CHECK_SOUND_SWAPDUTY, (swapDuty) ? BST_CHECKED : BST_UNCHECKED);
	CheckDlgButton(hwndDlg, CHECK_SOUND_LINEARMIXER, (linearMixer) ? BST_CHECKED : BST_UNCHECKED);
	CheckDlgButton(hwndDlg, CHECK_SOUND_REVERSEDPCM, (reverseDPCM) ? BST_CHECKED : BST_UNCHECKED);
	CheckDlgButton(hwndDlg, CHECK_SOUND_NOTRESETPHASE, (notResetPhase) ? BST_CHECKED : BST_UNCHECKED);
	// The option formerly flagged by SO_OLDUP can no longer be enabled.
	// CheckDlgButton(hwndDlg,131,(soundoptions&SO_OLDUP)?BST_CHECKED:BST_UNCHECKED);
	SendDlgItemMessage(hwndDlg, COMBO_SOUND_QUALITY, CB_SETCURSEL, soundquality, (LPARAM)(LPSTR)0);
	t = 0;
	if (soundrate == 22050) t = 1;
	else if (soundrate == 44100) t = 2;
	else if (soundrate == 48000) t = 3;
	else if (soundrate == 96000) t = 4;
	SendDlgItemMessage(hwndDlg, COMBO_SOUND_RATE, CB_SETCURSEL, t, (LPARAM)(LPSTR)0);
	t = 0;
	if (soundoptions & SO_FORCE8BIT) t = 1;
	SendDlgItemMessage(hwndDlg, COMBO_SOUND_8BIT, CB_SETCURSEL, t, (LPARAM)(LPSTR)0);

	SendDlgItemMessage(hwndDlg, IDC_SOUND_MIXER_MODE, CB_SETCURSEL, soundMixerMode ? 1 : 0, 0);
	if (!soundo)
	{
		EnableWindow(GetDlgItem(hwndDlg, CHECK_SOUND_NOTRESETPHASE), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, CHECK_SOUND_REVERSEDPCM), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, CHECK_SOUND_LINEARMIXER), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, CHECK_SOUND_SWAPDUTY), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, CHECK_SOUND_MUTETURBO), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, CHECK_SOUND_MUTEFA), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, COMBO_SOUND_QUALITY), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, COMBO_SOUND_RATE), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, COMBO_SOUND_8BIT), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, CTL_LATENCY_TRACKBAR), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR_TRIANGLE), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR_SQUARE1), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR_SQUARE2), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR_NOISE), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR_PCM), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR_VRC6), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR_VRC7), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR_FDS), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR_MMC5), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR_N163), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR_S5B), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, IDC_SOUND_RESTOREAPUDEFAULTVOL), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, IDC_SOUND_RESTOREEXPDEFAULTVOL), FALSE);
		EnableSoundVolumeEditControls(hwndDlg, FALSE);
		EnableWindow(GetDlgItem(hwndDlg, 124), FALSE);
		//Slider group boxes
		EnableWindow(GetDlgItem(hwndDlg, 125), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, 131), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, 132), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, 133), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, 134), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, 135), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, IDC_GROUP_SOUND_VRC6), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, IDC_GROUP_SOUND_VRC7), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, IDC_GROUP_SOUND_FDS), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, IDC_GROUP_SOUND_MMC5), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, IDC_GROUP_SOUND_N163), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, IDC_GROUP_SOUND_S5B), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, IDC_EXP_VOLUME_GROUP), FALSE);
		//Static text boxes in volume group box
		EnableWindow(GetDlgItem(hwndDlg, ID_SOUND_QUALITYNOTIFY), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, ID_SOUND_TRITOP), FALSE);
		//Volume group box
		EnableWindow(GetDlgItem(hwndDlg, IDC_VOLUMEGROUP), FALSE);
		//Buffer group box
		EnableWindow(GetDlgItem(hwndDlg, 127), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, 65459), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, 65456), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, 65458), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, 65457), FALSE);
		//Misc. Output Format group
		EnableWindow(GetDlgItem(hwndDlg, 65455), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, 65462), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, 65461), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, 65460), FALSE);

	}
	else
	{
		EnableWindow(GetDlgItem(hwndDlg, CHECK_SOUND_NOTRESETPHASE), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, CHECK_SOUND_REVERSEDPCM), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, CHECK_SOUND_LINEARMIXER), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, CHECK_SOUND_SWAPDUTY), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, CHECK_SOUND_MUTETURBO), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, CHECK_SOUND_MUTEFA), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, COMBO_SOUND_QUALITY), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, COMBO_SOUND_RATE), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, COMBO_SOUND_8BIT), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, CTL_LATENCY_TRACKBAR), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR_TRIANGLE), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR_SQUARE1), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR_SQUARE2), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR_NOISE), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR_PCM), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR_VRC6), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR_VRC7), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR_FDS), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR_MMC5), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR_N163), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR_S5B), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, IDC_SOUND_RESTOREAPUDEFAULTVOL), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, IDC_SOUND_RESTOREEXPDEFAULTVOL), TRUE);
		EnableSoundVolumeEditControls(hwndDlg, TRUE);
		EnableWindow(GetDlgItem(hwndDlg, 124), TRUE);
		//Slider group boxes
		EnableWindow(GetDlgItem(hwndDlg, 125), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, 131), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, 132), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, 133), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, 134), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, 135), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, IDC_GROUP_SOUND_VRC6), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, IDC_GROUP_SOUND_VRC7), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, IDC_GROUP_SOUND_FDS), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, IDC_GROUP_SOUND_MMC5), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, IDC_GROUP_SOUND_N163), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, IDC_GROUP_SOUND_S5B), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, IDC_EXP_VOLUME_GROUP), TRUE);
		//Static text boxes in volume group box
		EnableWindow(GetDlgItem(hwndDlg, ID_SOUND_QUALITYNOTIFY), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, ID_SOUND_TRITOP), TRUE);
		//Volume group box
		EnableWindow(GetDlgItem(hwndDlg, IDC_VOLUMEGROUP), TRUE);
		//Buffer group box
		EnableWindow(GetDlgItem(hwndDlg, 127), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, 65459), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, 65456), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, 65458), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, 65457), TRUE);
		//Misc. Output Format group
		EnableWindow(GetDlgItem(hwndDlg, 65455), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, 65462), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, 65461), TRUE);
		EnableWindow(GetDlgItem(hwndDlg, 65460), TRUE);

	}

	UpdateSoundChannelQualityMode(hwndDlg);
}

INT_PTR CALLBACK SoundConCallB(HWND hwndDlg, UINT uMsg, WPARAM wParam, LPARAM lParam)
{

	switch (uMsg) {
	case WM_NCRBUTTONDOWN:
	case WM_NCMBUTTONDOWN:
	case WM_NCLBUTTONDOWN:break;

	case WM_INITDIALOG:
		//Volume Trackbars--------------------------------------------------------------
		//Master
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR, TBM_SETRANGE, 1, MAKELONG(0, 150));
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR, TBM_SETTICFREQ, 25, 0);
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR, TBM_SETPOS, 1, soundvolume);
		//Triangle
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_TRIANGLE, TBM_SETRANGE, 1, MAKELONG(0, 256));
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_TRIANGLE, TBM_SETTICFREQ, 32, 0);
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_TRIANGLE, TBM_SETPOS, 1, soundTrianglevol);
		//Square1
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_SQUARE1, TBM_SETRANGE, 1, MAKELONG(0, 256));
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_SQUARE1, TBM_SETTICFREQ, 32, 0);
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_SQUARE1, TBM_SETPOS, 1, soundSquare1vol);

		//Square2
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_SQUARE2, TBM_SETRANGE, 1, MAKELONG(0, 256));
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_SQUARE2, TBM_SETTICFREQ, 32, 0);
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_SQUARE2, TBM_SETPOS, 1, soundSquare2vol);

		//Noise
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_NOISE, TBM_SETRANGE, 1, MAKELONG(0, 256));
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_NOISE, TBM_SETTICFREQ, 32, 0);
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_NOISE, TBM_SETPOS, 1, soundNoisevol);

		//PCM
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_PCM, TBM_SETRANGE, 1, MAKELONG(0, 256));
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_PCM, TBM_SETTICFREQ, 32, 0);
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_PCM, TBM_SETPOS, 1, soundPCMvol);

		//Expansion chips
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_VRC6, TBM_SETRANGE, 1, MAKELONG(0, 256));
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_VRC6, TBM_SETTICFREQ, 32, 0);
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_VRC6, TBM_SETPOS, 1, soundVRC6vol);
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_VRC7, TBM_SETRANGE, 1, MAKELONG(0, 256));
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_VRC7, TBM_SETTICFREQ, 32, 0);
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_VRC7, TBM_SETPOS, 1, soundVRC7vol);
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_FDS, TBM_SETRANGE, 1, MAKELONG(0, 256));
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_FDS, TBM_SETTICFREQ, 32, 0);
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_FDS, TBM_SETPOS, 1, soundFDSvol);
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_MMC5, TBM_SETRANGE, 1, MAKELONG(0, 256));
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_MMC5, TBM_SETTICFREQ, 32, 0);
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_MMC5, TBM_SETPOS, 1, soundMMC5vol);
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_N163, TBM_SETRANGE, 1, MAKELONG(0, 256));
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_N163, TBM_SETTICFREQ, 32, 0);
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_N163, TBM_SETPOS, 1, soundN163vol);
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_S5B, TBM_SETRANGE, 1, MAKELONG(0, 256));
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_S5B, TBM_SETTICFREQ, 32, 0);
		SendDlgItemMessage(hwndDlg, CTL_VOLUME_TRACKBAR_S5B, TBM_SETPOS, 1, soundS5Bvol);
		UpdateSoundVolumeEditBoxes(hwndDlg);
		ApplyExpansionVolumeSettings();

		/* buffer size time trackbar */
		SendDlgItemMessage(hwndDlg, CTL_LATENCY_TRACKBAR, TBM_SETRANGE, 1, MAKELONG(15, 200));
		SendDlgItemMessage(hwndDlg, CTL_LATENCY_TRACKBAR, TBM_SETTICFREQ, 1, 0);
		SendDlgItemMessage(hwndDlg, CTL_LATENCY_TRACKBAR, TBM_SETPOS, 1, soundbuftime);

		{
			char tbuf[8];
			sprintf(tbuf, "%d", soundbuftime);
			SetDlgItemText(hwndDlg, 666, (LPTSTR)tbuf);
		}

		SendDlgItemMessage(hwndDlg, COMBO_SOUND_QUALITY, CB_ADDSTRING, 0, (LPARAM)(LPSTR)"Low");
		SendDlgItemMessage(hwndDlg, COMBO_SOUND_QUALITY, CB_ADDSTRING, 0, (LPARAM)(LPSTR)"High");
		SendDlgItemMessage(hwndDlg, COMBO_SOUND_QUALITY, CB_ADDSTRING, 0, (LPARAM)(LPSTR)"Highest");

		SendDlgItemMessage(hwndDlg, COMBO_SOUND_RATE, CB_ADDSTRING, 0, (LPARAM)(LPSTR)"11025");
		SendDlgItemMessage(hwndDlg, COMBO_SOUND_RATE, CB_ADDSTRING, 0, (LPARAM)(LPSTR)"22050");
		SendDlgItemMessage(hwndDlg, COMBO_SOUND_RATE, CB_ADDSTRING, 0, (LPARAM)(LPSTR)"44100");
		SendDlgItemMessage(hwndDlg, COMBO_SOUND_RATE, CB_ADDSTRING, 0, (LPARAM)(LPSTR)"48000");
		SendDlgItemMessage(hwndDlg, COMBO_SOUND_RATE, CB_ADDSTRING, 0, (LPARAM)(LPSTR)"96000");

		SendDlgItemMessage(hwndDlg, COMBO_SOUND_8BIT, CB_ADDSTRING, 0, (LPARAM)(LPSTR)"16-Bit");
		SendDlgItemMessage(hwndDlg, COMBO_SOUND_8BIT, CB_ADDSTRING, 0, (LPARAM)(LPSTR)"8-Bit");

		SendDlgItemMessage(hwndDlg, IDC_SOUND_MIXER_MODE, CB_ADDSTRING, 0, (LPARAM)(LPSTR)"Original FCEUX Mono");
		SendDlgItemMessage(hwndDlg, IDC_SOUND_MIXER_MODE, CB_ADDSTRING, 0, (LPARAM)(LPSTR)"Stereo / Pan Mixer");

		UpdateSD(hwndDlg);
		break;
	case WM_VSCROLL:
	{
		if (LOWORD(wParam) == SB_ENDSCROLL)
			return true;

		if (HandleSoundVolumeScroll(hwndDlg, (HWND)lParam))
			return true;

		return true;
	}
	case WM_HSCROLL:
	{
		if (LOWORD(wParam) == SB_ENDSCROLL)
			return true;

		if (HandleSoundVolumeScroll(hwndDlg, (HWND)lParam))
			return true;

		if (GetDlgItem(hwndDlg, CTL_LATENCY_TRACKBAR) == (HWND)lParam)
		{
			char tbuf[8];
			soundbuftime = SendDlgItemMessage(hwndDlg, CTL_LATENCY_TRACKBAR, TBM_GETPOS, 0, 0);
			sprintf(tbuf, "%d", soundbuftime);
			SetDlgItemText(hwndDlg, 666, (LPTSTR)tbuf);
			//soundbufsize=(soundbuftime*soundrate/1000);
		}
	}
	break;
	case WM_CLOSE:
	case WM_QUIT: goto gornk;
	case WM_COMMAND:
		switch (HIWORD(wParam))
		{
		case CBN_SELENDOK:
			switch (LOWORD(wParam))
			{
			case COMBO_SOUND_RATE:
			{
				int tmp;
				tmp = SendDlgItemMessage(hwndDlg, COMBO_SOUND_RATE, CB_GETCURSEL, 0, (LPARAM)(LPSTR)0);
				if (tmp == 0) tmp = 11025;
				else if (tmp == 1) tmp = 22050;
				else if (tmp == 2) tmp = 44100;
				else if (tmp == 3) tmp = 48000;
				else tmp = 96000;
				if (tmp != soundrate)
				{
					soundrate = tmp;
					if (soundrate < 44100)
					{
						soundquality = 0;
						if (!turbo) FCEUI_SetSoundQuality(0);	///If turbo is running, don't do this call, turbo will handle it instead
						UpdateSD(hwndDlg);
					}
					if (soundo)
					{
						TrashSoundNow();
						soundo = InitSound();
						UpdateSD(hwndDlg);
					}
				}
			}
			break;

			case COMBO_SOUND_QUALITY:
				soundquality = SendDlgItemMessage(hwndDlg, COMBO_SOUND_QUALITY, CB_GETCURSEL, 0, (LPARAM)(LPSTR)0);
				if (soundrate < 44100) soundquality = 0;
				if (!turbo) FCEUI_SetSoundQuality(soundquality); //If turbo is running, don't do this call, turbo will handle it instead
				UpdateSD(hwndDlg);
				break;

			case COMBO_SOUND_8BIT:
			{
				int tmp = SendDlgItemMessage(hwndDlg, COMBO_SOUND_8BIT, CB_GETCURSEL, 0, (LPARAM)(LPSTR)0);
				soundoptions &= ~SO_FORCE8BIT;
				if (tmp == 1) soundoptions |= SO_FORCE8BIT;
				if (soundo)
				{
					TrashSoundNow();
					soundo = InitSound();
					UpdateSD(hwndDlg);
				}
			}
			break;

			case IDC_SOUND_MIXER_MODE:
			{
				int newMode = (int)SendDlgItemMessage(hwndDlg, IDC_SOUND_MIXER_MODE, CB_GETCURSEL, 0, 0);
				newMode = newMode == 1 ? 1 : 0;
				if (newMode != soundMixerMode) {
					if (FCEUI_WaveRecordRunning() || FCEUI_AviIsRecording()) {
						MessageBox(hwndDlg, "Stop WAV/AVI recording before changing the mixer mode.", "Mixer Mode", MB_OK | MB_ICONINFORMATION);
						SendDlgItemMessage(hwndDlg, IDC_SOUND_MIXER_MODE, CB_SETCURSEL, soundMixerMode ? 1 : 0, 0);
						break;
					}
					soundMixerMode = newMode;
					ApplyAdvancedMixerSettings();
					if (soundo) { TrashSoundNow(); soundo = InitSound(); }
					UpdateSD(hwndDlg);
					if (hAdvancedMixer)
					{
						AdvancedMixerRefreshPresetCombo(hAdvancedMixer, ClampSoundValue(*AdvancedMixerPresetSelectedPtr(), ADV_MIXER_USER_PRESET_COUNT));
						AdvancedMixerUpdatePresetButtons(hAdvancedMixer);
						AdvancedMixerRefreshAll(hAdvancedMixer);
						AdvancedMixerRefreshModeUI(hAdvancedMixer);
						AdvancedMixerLayoutCurrentPage(hAdvancedMixer);
					}
				}
			}
			break;
			}
			break;

		case EN_CHANGE:
			HandleSoundVolumeEditChange(hwndDlg, LOWORD(wParam));
			break;

		case BN_CLICKED:
			switch (LOWORD(wParam))
			{
				// The option formerly flagged by SO_SECONDARY can no longer be disabled.
#if 0
			case 123:soundoptions ^= SO_SECONDARY;
				if (soundo)
				{
					TrashSoundNow();
					soundo = InitSound();
					UpdateSD(hwndDlg);
				}
				break;
#endif
			case CHECK_SOUND_GLOBAL_FOCUS:soundoptions ^= SO_GFOCUS;
				if (soundo)
				{
					TrashSoundNow();
					soundo = InitSound();
					UpdateSD(hwndDlg);
				}
				break;
			case CHECK_SOUND_MUTEFA:soundoptions ^= SO_MUTEFA;
				break;
				// The option formerly flagged by SO_OLDUP can no longer be enabled.
#if 0
			case 131:soundoptions ^= SO_OLDUP;
				if (soundo)
				{
					TrashSoundNow();
					soundo = InitSound();
					UpdateSD(hwndDlg);
				}
				break;
#endif
			case CHECK_SOUND_MUTETURBO:
				muteTurbo ^= 1;
				break;
			case CHECK_SOUND_SWAPDUTY:
				swapDuty ^= 1;
				break;
			case CHECK_SOUND_LINEARMIXER:
				linearMixer ^= 1;
				break;
			case CHECK_SOUND_REVERSEDPCM:
				reverseDPCM ^= 1;
				break;
			case CHECK_SOUND_NOTRESETPHASE:
				notResetPhase ^= 1;
				break;
			case CHECK_SOUND_ENABLED:soundo = !soundo;
				if (!soundo) TrashSound();
				else soundo = InitSound();
				UpdateSD(hwndDlg);
				break;
			case IDC_SOUND_ADVANCED_MIXER:
				if (!hAdvancedMixer)
					hAdvancedMixer = CreateDialog(fceu_hInstance, "ADVANCEDMIXER", hAppWnd, AdvancedMixerDlgProc);
				else
				{
					ShowWindow(hAdvancedMixer, SW_SHOWNORMAL);
					SetForegroundWindow(hAdvancedMixer);
					SetFocus(hAdvancedMixer);
				}
				ApplyAdvancedMixerSettings();
				break;
			case IDC_SOUND_RESTOREAPUDEFAULTVOL:
				//Restore APU default values
				soundvolume = 150;
				soundTrianglevol = 256;
				soundSquare1vol = 256;
				soundSquare2vol = 256;
				soundNoisevol = 256;
				soundPCMvol = 256;
				AdvancedMixerResetAPU();
				if (hAdvancedMixer) { AdvancedMixerRefreshAll(hAdvancedMixer); AdvancedMixerRefreshModeUI(hAdvancedMixer); }
				//Update APU trackbars and edit boxes
				UpdateAPUVolumeTrackbars(hwndDlg);
				UpdateSoundVolumeEditBoxes(hwndDlg);

				//Set APU sound volumes
				FCEUI_SetSoundVolume(soundvolume);
				ApplyAPUAdvancedVolumeSettings();
				break;
			case IDC_SOUND_RESTOREEXPDEFAULTVOL:
				//Restore expansion chip default values
				soundVRC6vol = 256;
				soundVRC7vol = 256;
				soundFDSvol = 256;
				soundMMC5vol = 256;
				soundN163vol = 256;
				soundS5Bvol = 256;
				AdvancedMixerResetExpansion();
				if (hAdvancedMixer) { AdvancedMixerRefreshAll(hAdvancedMixer); AdvancedMixerRefreshModeUI(hAdvancedMixer); }
				//Update expansion chip trackbars and edit boxes
				UpdateExpansionVolumeTrackbars(hwndDlg);
				UpdateSoundVolumeEditBoxes(hwndDlg);
				ApplyExpansionVolumeSettings();
				break;
			}
		}

		if (!(wParam >> 16))
			switch (wParam & 0xFFFF)
			{
			case BTN_CLOSE:
			gornk:
				DestroyWindow(hwndDlg);
				uug = 0;
				break;
			}
	}
	return 0;
}

void UpdateSoundChannelQualityMode(HWND hwndDlg)
{
	//If high quality, enable all
	//If low quality, we only have two sliders, sq1 and triangle, rename them and disable the others

	if (soundquality)	//If high or highest
	{
		//Enable sliders & corresponding group boxes
		if (soundo)
		{
			EnableWindow(GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR_SQUARE2), TRUE);
			EnableWindow(GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR_NOISE), TRUE);
			EnableWindow(GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR_PCM), TRUE);
			EnableWindow(GetDlgItem(hwndDlg, IDC_VOLUME_EDIT_SQUARE2), TRUE);
			EnableWindow(GetDlgItem(hwndDlg, IDC_VOLUME_EDIT_NOISE), TRUE);
			EnableWindow(GetDlgItem(hwndDlg, IDC_VOLUME_EDIT_PCM), TRUE);
			//Enable group boxes
			EnableWindow(GetDlgItem(hwndDlg, 133), TRUE);
			EnableWindow(GetDlgItem(hwndDlg, 134), TRUE);
			EnableWindow(GetDlgItem(hwndDlg, 135), TRUE);
		}
		//Set text for group boxes
		SetDlgItemText(hwndDlg, ID_SOUND_TRITOP, "");	//Hacky, a static text box above the group box so I have more text space
		SetDlgItemText(hwndDlg, 131, "Triangle");
		SetDlgItemText(hwndDlg, 132, "Square 1");
		SetDlgItemText(hwndDlg, 133, "Square 2");
		SetDlgItemText(hwndDlg, 134, "Noise");
		SetDlgItemText(hwndDlg, 135, "PCM");
		//Set quality message off
		SetDlgItemText(hwndDlg, ID_SOUND_QUALITYNOTIFY, "");
	}
	else				//If low
	{
		//Disable sliders
		EnableWindow(GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR_SQUARE2), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR_NOISE), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, CTL_VOLUME_TRACKBAR_PCM), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, IDC_VOLUME_EDIT_SQUARE2), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, IDC_VOLUME_EDIT_NOISE), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, IDC_VOLUME_EDIT_PCM), FALSE);
		//Disable group boxes
		EnableWindow(GetDlgItem(hwndDlg, 133), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, 134), FALSE);
		EnableWindow(GetDlgItem(hwndDlg, 135), FALSE);
		//Set text for group boxes
			//These disabled until there is some control for pcm & triangle in low quality setting
			//SetDlgItemText(hwndDlg, ID_SOUND_TRITOP, "Triangle/");	//Hacky, a static text box above the group box so I have more text space
			//SetDlgItemText(hwndDlg, 131, "noise/pcm");
		SetDlgItemText(hwndDlg, 131, "Noise");
		SetDlgItemText(hwndDlg, 132, "Square");
		SetDlgItemText(hwndDlg, 133, "Disabled");	//Set Square 2 to disabled
		SetDlgItemText(hwndDlg, 134, "Disabled");	//Set Noise to disabled
		SetDlgItemText(hwndDlg, 135, "Disabled");	//Set PCM to disabled
		//Set quality message on
		SetDlgItemText(hwndDlg, ID_SOUND_QUALITYNOTIFY, "(To enable these, use a higher quality setting)");
	}

	return;
}



/// Shows the sounds configuration dialog.
void ConfigSound()
{
	if (!uug)
	{
		uug = CreateDialog(fceu_hInstance, "SOUNDCONFIG", 0, SoundConCallB);
	}
	else
	{
		SetFocus(uug);
	}
}

void FCEUD_SoundToggle(void)
{
	if (mute)
	{
		mute = false;
		FCEU_DispMessage("Sound unmuted", 0);
	}
	else
	{
		mute = true;
		FCEU_DispMessage("Sound muted", 0);
	}
}

void FCEUD_SoundVolumeAdjust(int n)
{
	switch (n)
	{
	case -1:	soundvolume -= 10; if (soundvolume < 0) soundvolume = 0; break;
	case 0:		soundvolume = 100; break;
	case 1:		soundvolume += 10; if (soundvolume > 150) soundvolume = 150; break;
	}
	mute = false;
	FCEUI_SetSoundVolume(soundvolume);
	FCEU_DispMessage("Sound volume %d.", 0, soundvolume);
}
