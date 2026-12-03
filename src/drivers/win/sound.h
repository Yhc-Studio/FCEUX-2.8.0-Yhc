extern int32 fps_scale;

void ConfigSound();
int InitSound();
void TrashSound();
void TrashSoundNow();
void RequestSoundDeviceReopen();
void CheckSoundDeviceChange();
void win_SoundSetScale(int scale);
void win_SoundWriteData(int32* buffer, int count);
void win_Throttle();

// Phase 2: core output format helper.  The Win32 sound.cpp includes this
// local header (not src/sound.h), so keep the declaration visible here.
int FCEU_GetSoundOutputChannels(void);
extern bool muteTurbo;
extern int soundo;
