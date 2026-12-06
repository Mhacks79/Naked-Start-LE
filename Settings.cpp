#include "Settings.h"

#include <windows.h>
#include <string.h>

namespace
{
	bool IniPath(char * path, size_t size)
	{
		const DWORD length = GetModuleFileNameA(NULL, path, (DWORD)size);
		if(length == 0 || length >= size) return false;
		char * slash = strrchr(path, '\\');
		if(!slash) return false;
		slash[1] = 0;
		return strcat_s(path, size, "Data\\SKSE\\Plugins\\NakedStartLE.ini") == 0;
	}

	bool Read(const char * path, const char * key, char * value, size_t size)
	{
		value[0] = 0;
		GetPrivateProfileStringA("General", key, "", value, (DWORD)size, path);
		return value[0] != 0;
	}
}

namespace Settings
{
	void Load(Core::Config & cfg)
	{
		Core::Defaults(cfg);
		char path[MAX_PATH];
		if(!IniPath(path, sizeof(path))) return;

		char v[64];
		float f;
		if(Read(path, "fSettleSeconds", v, sizeof(v)) && Core::ParseFloat(v, f)) cfg.settleSeconds = f;
		if(Read(path, "fMaxMinutes", v, sizeof(v)) && Core::ParseFloat(v, f)) cfg.maxMinutes = f;
		if(Read(path, "fTeleportDistance", v, sizeof(v)) && Core::ParseFloat(v, f)) cfg.teleportDistance = f;
		if(Read(path, "bStopOnItemMenu", v, sizeof(v)))    cfg.stopOnItemMenu    = Core::ParseBool(v);
		if(Read(path, "bDormantOnLootMenu", v, sizeof(v))) cfg.dormantOnLootMenu = Core::ParseBool(v);
		if(Read(path, "bRearmOnTeleport", v, sizeof(v)))   cfg.rearmOnTeleport   = Core::ParseBool(v);
		if(Read(path, "bKeepJewelry", v, sizeof(v)))       cfg.keepJewelry       = Core::ParseBool(v);
		if(Read(path, "bUnequipQuestArmor", v, sizeof(v))) cfg.unequipQuestArmor = Core::ParseBool(v);
		Core::Clamp(cfg);
	}

	bool LogSwitchedOn()
	{
		char path[MAX_PATH];
		if(!IniPath(path, sizeof(path))) return false;
		char value[16] = "";
		GetPrivateProfileStringA("Debug", "EnableLog", "0", value, sizeof(value), path);
		return Core::ParseBool(value);
	}
}
