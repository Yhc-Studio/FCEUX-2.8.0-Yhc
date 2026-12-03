#include "dipswitch.h"
#include "fceu.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

int FCEUDipSwitchEnabled = 0;

namespace {
struct DIPAdapter {
	std::string name;
	FCEUDIPGetCallback getter;
	FCEUDIPSetCallback setter;
	FCEUDIPSyncCallback syncer;
	uint8* bytePtr;
	uint8 byteMask;
	uint32* wordPtr;
	uint32 wordMask;
	bool normalizeReadback;
	DIPAdapter() : getter(0), setter(0), syncer(0), bytePtr(0), byteMask(0xFF), wordPtr(0), wordMask(0xFFFFFFFFu), normalizeReadback(false) {}
};

std::string g_databasePath;
FCEUDIPGame g_game;
DIPAdapter g_adapter;
bool g_matched = false;
bool g_valueValid = false;
uint32 g_value = 0;
uint32 g_defaultValue = 0;

static std::string trim(const std::string& s) {
	size_t b = 0, e = s.size();
	while (b < e && std::isspace((unsigned char)s[b])) ++b;
	while (e > b && std::isspace((unsigned char)s[e - 1])) --e;
	return s.substr(b, e - b);
}

static std::string lower(const std::string& s) {
	std::string r(s);
	for (size_t i = 0; i < r.size(); ++i) r[i] = (char)std::tolower((unsigned char)r[i]);
	return r;
}

static std::string quoted(const std::string& s) {
	size_t a = s.find('"');
	if (a == std::string::npos) return std::string();
	size_t b = s.rfind('"');
	if (b == std::string::npos || b <= a) return std::string();
	return s.substr(a + 1, b - a - 1);
}

static uint32 numberAfter(const std::string& line, const char* key, uint32 def = 0) {
	std::string l = lower(line);
	std::string k = lower(key);
	size_t p = l.find(k);
	if (p == std::string::npos) return def;
	p += k.size();
	while (p < line.size() && std::isspace((unsigned char)line[p])) ++p;
	char* endp = 0;
	unsigned long v = std::strtoul(line.c_str() + p, &endp, 0);
	return endp == line.c_str() + p ? def : (uint32)v;
}

static void clearAdapter() {
	g_adapter = DIPAdapter();
}

static uint32 adapterGet() {
	if (g_adapter.getter) return g_adapter.getter();
	if (g_adapter.bytePtr) return *g_adapter.bytePtr;
	if (g_adapter.wordPtr) return *g_adapter.wordPtr;
	return g_value;
}

static void adapterSet(uint32 v) {
	if (g_adapter.setter) g_adapter.setter(v);
	else if (g_adapter.bytePtr) *g_adapter.bytePtr = (uint8)(v & g_adapter.byteMask);
	else if (g_adapter.wordPtr) *g_adapter.wordPtr = (v & g_adapter.wordMask);
	if (g_adapter.syncer) g_adapter.syncer();
}

static void finalizeDefaults() {
	g_defaultValue = 0;
	for (size_t i = 0; i < g_game.settings.size(); ++i) {
		const FCEUDIPSetting& st = g_game.settings[i];
		uint32 selected = st.def;
		/* Keep only values actually listed by the database when possible. */
		for (size_t c = 0; c < st.choices.size(); ++c) {
			if (st.choices[c].value == st.def) {
				selected = st.choices[c].value;
				break;
			}
		}
		g_defaultValue = (g_defaultValue & ~st.mask) | (selected & st.mask);
	}
	g_value = g_defaultValue;
	g_valueValid = true;
}

static bool parseDatabase(uint32 targetCRC) {
	if (g_databasePath.empty() || !targetCRC) return false;
	std::ifstream in(g_databasePath.c_str(), std::ios::in | std::ios::binary);
	if (!in) return false;

	FCEUDIPGame cur;
	bool haveGame = false;
	bool crcMatched = false;
	FCEUDIPSetting* currentSetting = 0;
	std::string line;
	bool first = true;

	while (std::getline(in, line)) {
		if (first) {
			first = false;
			if (line.size() >= 3 && (unsigned char)line[0] == 0xEF &&
				(unsigned char)line[1] == 0xBB && (unsigned char)line[2] == 0xBF)
				line.erase(0, 3);
		}
		if (!line.empty() && line[line.size() - 1] == '\r') line.erase(line.size() - 1);
		std::string s = trim(line);
		if (s.empty() || s[0] == ';' || s[0] == '#') continue;
		std::string ls = lower(s);

		if (ls.find("game") == 0 && ls.find("name") != std::string::npos) {
			if (haveGame && crcMatched) {
				g_game = cur;
				g_game.prgCRC32 = targetCRC;
				return true;
			}
			cur = FCEUDIPGame();
			cur.name = quoted(s);
			haveGame = true;
			crcMatched = false;
			currentSetting = 0;
			continue;
		}
		if (!haveGame) continue;

		if (ls.find("crc") == 0) {
			uint32 crc = numberAfter(s, "crc", 0);
			cur.crc32s.push_back(crc);
			if (crc == targetCRC) crcMatched = true;
			continue;
		}
		if (ls.find("setting") == 0 && ls.find("mask") != std::string::npos) {
			FCEUDIPSetting st;
			st.mask = numberAfter(s, "mask", 0);
			st.def = numberAfter(s, "default", 0);
			st.name = quoted(s);
			cur.settings.push_back(st);
			currentSetting = &cur.settings.back();
			continue;
		}
		if (ls.find("choice") == 0 && currentSetting) {
			FCEUDIPChoice ch;
			ch.value = numberAfter(s, "value", 0);
			ch.name = quoted(s);
			currentSetting->choices.push_back(ch);
			continue;
		}
	}

	if (haveGame && crcMatched) {
		g_game = cur;
		g_game.prgCRC32 = targetCRC;
		return true;
	}
	return false;
}
} // namespace

void FCEU_DIP_SetDatabasePath(const char* path) {
	g_databasePath = path ? path : "";
}

void FCEU_DIP_BeginGame(uint32 prgCRC32) {
	g_game = FCEUDIPGame();
	g_matched = false;
	g_valueValid = false;
	g_value = g_defaultValue = 0;
	clearAdapter();
	if (parseDatabase(prgCRC32)) {
		g_matched = true;
		finalizeDefaults();
		FCEU_printf("DIP database: matched %s (PRG CRC32 %08X), default=%02X\n",
			g_game.name.c_str(), prgCRC32, (unsigned)g_defaultValue);
	} else {
		FCEU_printf("DIP database: no entry for PRG CRC32 %08X\n", prgCRC32);
	}
}

void FCEU_DIP_ClearGame(void) {
	g_game = FCEUDIPGame();
	g_matched = false;
	g_valueValid = false;
	g_value = g_defaultValue = 0;
	clearAdapter();
}

int FCEU_DIP_IsEnabled(void) { return FCEUDipSwitchEnabled != 0; }

void FCEU_DIP_SetEnabled(int enabled) {
	FCEUDipSwitchEnabled = enabled ? 1 : 0;
	if (FCEUDipSwitchEnabled) {
		if (!g_valueValid && (g_adapter.getter || g_adapter.bytePtr || g_adapter.wordPtr)) {
			g_value = g_defaultValue = adapterGet();
			g_valueValid = true;
		}
		FCEU_DIP_ReapplyCurrent();
	}
}

int FCEU_DIP_IsMatched(void) { return g_matched ? 1 : 0; }
int FCEU_DIP_HasAdapter(void) {
	if (g_adapter.getter || g_adapter.setter || g_adapter.bytePtr || g_adapter.wordPtr) return 1;
	/* Some database-backed boards (e.g. Mapper 1) read the unified value
	 * directly and only need a named adapter when a database match exists. */
	return (g_matched && !g_adapter.name.empty()) ? 1 : 0;
}
int FCEU_DIP_IsActive(void) { return FCEU_DIP_IsEnabled() && FCEU_DIP_HasAdapter() && g_valueValid; }

const FCEUDIPGame* FCEU_DIP_GetGame(void) { return g_matched ? &g_game : 0; }
const char* FCEU_DIP_GetAdapterName(void) { return g_adapter.name.empty() ? "" : g_adapter.name.c_str(); }
uint32 FCEU_DIP_GetValue(void) {
	if (!g_valueValid && (g_adapter.getter || g_adapter.bytePtr || g_adapter.wordPtr)) return adapterGet();
	return g_value;
}
uint32 FCEU_DIP_GetDefaultValue(void) {
	if (!g_valueValid && (g_adapter.getter || g_adapter.bytePtr || g_adapter.wordPtr)) return adapterGet();
	return g_defaultValue;
}

void FCEU_DIP_SetValue(uint32 value) {
	g_value = value;
	g_valueValid = true;
	if (FCEU_DIP_IsEnabled()) {
		FCEU_DIP_ReapplyCurrent();
		/* Phase 1.2 safety: concrete adapters may mask or normalize values.
		 * Read the effective value back so the UI/lock state never keeps an
		 * invalid raw value that the mapper itself did not actually accept. */
		if (g_adapter.normalizeReadback && (g_adapter.getter || g_adapter.bytePtr || g_adapter.wordPtr))
			g_value = adapterGet();
	}
}

void FCEU_DIP_ResetToDefault(void) {
	if (g_matched) {
		FCEU_DIP_SetValue(g_defaultValue);
	} else if (g_adapter.getter || g_adapter.bytePtr || g_adapter.wordPtr) {
		FCEU_DIP_SetValue(g_defaultValue);
	}
}

void FCEU_DIP_RegisterAdapter(const char* name,
	FCEUDIPGetCallback getter,
	FCEUDIPSetCallback setter,
	FCEUDIPSyncCallback syncer) {
	g_adapter = DIPAdapter();
	g_adapter.name = name ? name : "Mapper DIP";
	g_adapter.getter = getter;
	g_adapter.setter = setter;
	g_adapter.syncer = syncer;
}

void FCEU_DIP_RegisterAdapterNormalized(const char* name,
	FCEUDIPGetCallback getter,
	FCEUDIPSetCallback setter,
	FCEUDIPSyncCallback syncer) {
	FCEU_DIP_RegisterAdapter(name, getter, setter, syncer);
	g_adapter.normalizeReadback = true;
}

void FCEU_DIP_RegisterLegacyByte(const char* name, uint8* value, uint8 mask,
	FCEUDIPSyncCallback syncer) {
	g_adapter = DIPAdapter();
	g_adapter.name = name ? name : "Legacy DIP";
	g_adapter.bytePtr = value;
	g_adapter.byteMask = mask;
	g_adapter.syncer = syncer;
	g_adapter.normalizeReadback = true;
}


void FCEU_DIP_RegisterLegacyUInt32(const char* name, uint32* value, uint32 mask,
	FCEUDIPSyncCallback syncer) {
	g_adapter = DIPAdapter();
	g_adapter.name = name ? name : "Legacy DIP";
	g_adapter.wordPtr = value;
	g_adapter.wordMask = mask;
	g_adapter.syncer = syncer;
	g_adapter.normalizeReadback = true;
}

void FCEU_DIP_ReapplyCurrent(void) {
	if (!FCEUDipSwitchEnabled || !FCEU_DIP_HasAdapter()) return;
	if (!g_valueValid) {
		/* Legacy/no-database boards are registered before their Power callback.
		 * Capture only after Power initialized the mapper, so a stale static DIP
		 * value from a previously closed ROM cannot leak into the new game. */
		if (g_adapter.getter || g_adapter.bytePtr || g_adapter.wordPtr) {
			g_value = g_defaultValue = adapterGet();
			g_valueValid = true;
		}
		return;
	}
	adapterSet(g_value);
}

uint32 FCEU_DIP_GetRawValueOr(uint32 legacyValue) {
	return (FCEUDipSwitchEnabled && g_valueValid) ? g_value : legacyValue;
}
