#pragma once
#include "Core.h"

// Everything that touches the game. Each entry point is a guarded call: a fault
// inside is caught, counted, and after three the plugin switches itself off.
namespace Engine
{
	// Is this the executable the addresses were read from? Wholesale mismatch
	// only (FATAL F7): a trampoline from another plugin is normal.
	bool Verify();

	bool ReadInputs(Core::Inputs & in);                       // false: not ready, do nothing this tick
	bool StripOnce(const Core::Config & cfg, int & removed);  // false: a fault was caught
	bool MovementEnabled();
	void SetVerbose(bool on);                                 // log what each pass saw and did (only when the log is on)

	bool Disabled();
	unsigned FaultCount();
}
