#pragma once
#include "Core.h"

namespace Settings
{
	// Data\SKSE\Plugins\NakedStartLE.ini beside the game's executable, never a
	// relative path (the working directory belongs to whatever launched the game).
	// Missing file or missing key leaves the default. Every value goes through
	// Core::Clamp.
	void Load(Core::Config & cfg);
	// [Debug] EnableLog=1 (or true). Read before anything is written anywhere.
	bool LogSwitchedOn();
}
