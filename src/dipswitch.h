#ifndef FCEU_DIPSWITCH_H
#define FCEU_DIPSWITCH_H

#include "types.h"
#include <string>
#include <vector>

struct FCEUDIPChoice {
	uint32 value;
	std::string name;
};

struct FCEUDIPSetting {
	uint32 mask;
	uint32 def;
	std::string name;
	std::vector<FCEUDIPChoice> choices;
};

struct FCEUDIPGame {
	std::string name;
	uint32 prgCRC32;
	std::vector<uint32> crc32s;
	std::vector<FCEUDIPSetting> settings;
};

typedef uint32 (*FCEUDIPGetCallback)(void);
typedef void (*FCEUDIPSetCallback)(uint32 value);
typedef void (*FCEUDIPSyncCallback)(void);

/* Saved in fceux.cfg by the Windows front-end.  OFF preserves legacy FCEUX behavior. */
extern int FCEUDipSwitchEnabled;

void FCEU_DIP_SetDatabasePath(const char* path);
void FCEU_DIP_BeginGame(uint32 prgCRC32);
void FCEU_DIP_ClearGame(void);

int FCEU_DIP_IsEnabled(void);
void FCEU_DIP_SetEnabled(int enabled);
int FCEU_DIP_IsMatched(void);
int FCEU_DIP_HasAdapter(void);
int FCEU_DIP_IsActive(void);

const FCEUDIPGame* FCEU_DIP_GetGame(void);
const char* FCEU_DIP_GetAdapterName(void);
uint32 FCEU_DIP_GetValue(void);
uint32 FCEU_DIP_GetDefaultValue(void);
void FCEU_DIP_SetValue(uint32 value);
void FCEU_DIP_ResetToDefault(void);

/* Mapper integration.  Register during mapper init. */
void FCEU_DIP_RegisterAdapter(const char* name,
	FCEUDIPGetCallback getter,
	FCEUDIPSetCallback setter,
	FCEUDIPSyncCallback syncer);
void FCEU_DIP_RegisterAdapterNormalized(const char* name,
	FCEUDIPGetCallback getter,
	FCEUDIPSetCallback setter,
	FCEUDIPSyncCallback syncer);
void FCEU_DIP_RegisterLegacyByte(const char* name, uint8* value, uint8 mask,
	FCEUDIPSyncCallback syncer);
void FCEU_DIP_RegisterLegacyUInt32(const char* name, uint32* value, uint32 mask,
	FCEUDIPSyncCallback syncer);
void FCEU_DIP_ReapplyCurrent(void);

/* Useful for mapper code that needs the NRS/raw database value directly. */
uint32 FCEU_DIP_GetRawValueOr(uint32 legacyValue);

#endif
