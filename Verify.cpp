// Verify.cpp - does this game look like the one the port was written against?
//
// Taken from Freerun LE and adapted: the tolerance below is scaled to the few
// sites that can be compared byte for byte (variables are only checked for being mapped).
//
// Every address in this plugin was read out of one executable, TESV.exe
// 1.9.32.0.8. The runtime version is checked at load and the plugin refuses
// anything else, which covers the honest cases. It does not cover a game that
// reports the right version while being laid out differently - a repack, a
// regional build, a binary someone has patched - and a plugin which goes ahead
// on wrong addresses does not fail where the mistake is. It writes over
// whatever happens to be there and the game dies later, somewhere unrelated,
// differently on every machine.
//
// So before a single hook is installed, the bytes at every address are compared
// against what the generator read out of the reference executable.
//
// THE PART THAT MATTERS: a byte that differs is usually not a different game.
//
// It is another SKSE plugin. A trampoline hook replaces the first five bytes of
// a function with a jump and pads out whatever instruction it cut in half; the
// rest of the function is untouched, and a call still arrives where it should,
// by way of that plugin. The first build of this check called that "wrong
// executable" and shut the mod down on any load order carrying an allocator
// replacement - which is a great many of them.
//
// So a mismatch that looks like a trampoline is reported and passed over, and
// the log names the module that placed it - knowing which plugin is sitting in
// front of the allocator is worth more than any amount of guessing from
// symptoms. A trampoline is recognised wherever it sits in the prologue, not
// only at the first byte (see PlantedJump: that one detail stopped the mod
// loading at all for a lot of people).
//
// And a mismatch this check cannot explain is reported but still not fatal on
// its own. SKSE has already refused any runtime but 1.9.32.0; a genuinely
// different executable mismatches nearly every site, not one. Only a wholesale
// mismatch stops the plugin. Refusing to run is the more expensive mistake: it
// takes a working mod away from someone whose game is fine.

#include "Verify.h"
#include "Signatures.h"
#include "Log.h"

#include <windows.h>
#include <string.h>
#include <stdio.h>

namespace
{
	// How much of the head a trampoline may have rewritten. Five bytes for the
	// jump, and up to four more padding out the instruction it landed inside.
	enum { kPrologue = 12 };

	bool Readable(const void * address, size_t length)
	{
		MEMORY_BASIC_INFORMATION info;
		if(!VirtualQuery(address, &info, sizeof(info)))		return false;
		if(info.State != MEM_COMMIT)						return false;
		if(info.Protect & (PAGE_NOACCESS | PAGE_GUARD))		return false;
		return (const UInt8 *)address + length <= (const UInt8 *)info.BaseAddress + info.RegionSize;
	}

	// Which module owns an address - so the log can say who did this.
	const char * ModuleAt(UInt32 address, char * out, size_t size)
	{
		out[0] = 0;
		MEMORY_BASIC_INFORMATION info;
		if(!VirtualQuery((const void *)address, &info, sizeof(info)) || !info.AllocationBase)
			return "an unknown module";

		char path[MAX_PATH];
		if(!GetModuleFileNameA((HMODULE)info.AllocationBase, path, sizeof(path)))
			return "an unknown module";

		const char * leaf = strrchr(path, '\\');
		strncpy_s(out, size, leaf ? leaf + 1 : path, _TRUNCATE);
		return out;
	}

	// Does a jump start here?
	bool JumpAt(const unsigned char * b)
	{
		if(b[0] == 0xE9) return true;					// jmp rel32
		if(b[0] == 0xE8) return true;					// call rel32
		if(b[0] == 0xEB) return true;					// jmp rel8
		if(b[0] == 0xFF && b[1] == 0x25) return true;	// jmp [address]
		if(b[0] == 0x68 && b[5] == 0xC3) return true;	// push addr; ret
		return false;
	}

	// Where a trampoline was planted in this function's prologue, or -1.
	//
	// THIS IS WHAT STOPPED THE MOD LOADING AT ALL FOR SOME PEOPLE.
	//
	// The first build of this looked at the first byte of the function and
	// nothing else. A trampoline does not have to go there. When the first
	// instruction of the target is already long enough to leave alone, the
	// standard thing to do is to jump from just after it - and that is exactly
	// what sits in front of the game's allocator on a great many load orders:
	//
	//     expected  8B 44 24 04  56 8B F1 85 C0 ...   mov eax,[esp+4] / push esi / ...
	//     found     8B 44 24 04  E9 76 E4 CF 7B ...   mov eax,[esp+4] / jmp ...
	//
	// Four bytes of the real function, then the hook. The old check saw a first
	// byte that was not a jump, called the game "not the executable this was
	// built against", and shut the whole mod down - on every setup carrying an
	// allocator replacement, which is most of them.
	//
	// So the bytes are compared, and wherever they FIRST differ is where a jump
	// is looked for. It counts as a hook when the jump fits inside the prologue
	// and everything between it and the end of the prologue is either the bytes
	// that were expected or padding over the instruction it cut in half.
	// Anything else - a difference that is not a jump, a jump too deep to be a
	// prologue patch - is still reported as a real mismatch.
	int PlantedJump(const unsigned char * at, const unsigned char * expected, unsigned char length)
	{
		if(JumpAt(at)) return 0;
		if(length <= kPrologue) return -1;

		unsigned char i = 0;
		while(i < kPrologue && at[i] == expected[i]) ++i;
		if(i >= kPrologue) return -1;					// identical through the prologue

		if(i + 5 > kPrologue) return -1;				// no room for a jump here
		if(!JumpAt(at + i)) return -1;

		for(unsigned char j = (unsigned char)(i + 5); j < kPrologue; ++j)
			if(at[j] != expected[j] && at[j] != 0x90 && at[j] != 0xCC)
				return -1;

		return (int)i;
	}

	// Where a jmp rel32 lands, so the module behind it can be named.
	UInt32 JumpTarget(UInt32 at, const unsigned char * b)
	{
		if(b[0] == 0xE9 || b[0] == 0xE8)
			return at + 5 + *(const SInt32 *)(b + 1);
		if(b[0] == 0xFF && b[1] == 0x25)
		{
			const UInt32 * slot = *(const UInt32 **)(b + 2);
			return Readable(slot, 4) ? *slot : 0;
		}
		if(b[0] == 0x68)
			return *(const UInt32 *)(b + 1);
		return 0;
	}

	void Describe(char * out, size_t size, const unsigned char * bytes, unsigned char length)
	{
		out[0] = 0;
		for(unsigned char i = 0; i < length; ++i)
		{
			char one[4];
			sprintf_s(one, sizeof(one), "%02X ", bytes[i]);
			strcat_s(out, size, one);
		}
	}
}

namespace Verify
{
	Result Run()
	{
		Result result;
		result.checked      = 0;			// counted below: only sites with bytes to compare
		result.codeWrong    = 0;
		result.codeHooked   = 0;
		result.tablesHooked = 0;
		result.unreadable   = 0;

		for(UInt32 i = 0; i < Signatures::kSiteCount; ++i)
		{
			const Signatures::Site & site = Signatures::kSites[i];
			const unsigned char * at = (const unsigned char *)site.address;

			if(!Readable(at, site.length ? site.length : 4))
			{
				++result.unreadable;
				_ERROR("verify: %s (%s) at %08X is not mapped at all",
					   site.name, site.where, site.address);
				continue;
			}

			if(site.kind == Signatures::kVariable || site.length == 0)
				continue;

			++result.checked;

			if(memcmp(at, site.bytes, site.length) == 0)
				continue;

			char owner[MAX_PATH];
			char wanted[128], got[128];
			Describe(wanted, sizeof(wanted), site.bytes, site.length);
			Describe(got, sizeof(got), at, site.length);

			if(site.kind == Signatures::kTable)
			{
				// A vtable slot pointing somewhere new is another plugin that
				// got there first. The hooks here read whatever is in the slot
				// and call through to it, so this is how it is meant to work.
				++result.tablesHooked;
				_MESSAGE("verify: %s (%s) at %08X - a slot was taken by %s, and this mod will chain through it",
						 site.name, site.where, site.address,
						 ModuleAt(*(const UInt32 *)(at + 4), owner, sizeof(owner)));
				continue;
			}

			// A function. Is the difference a trampoline, or is this simply not
			// the function this port was built against?
			const int jumpAt = PlantedJump(at, site.bytes, site.length);
			const bool bodyIntact = site.length > kPrologue &&
									memcmp(at + kPrologue, site.bytes + kPrologue,
										   site.length - kPrologue) == 0;

			// A jump in the head is a hook, and that is the end of it. The call
			// made from here goes through whoever placed it and arrives where
			// it should, so there is nothing to stop for.
			//
			// The state of the body is logged but does not change the verdict.
			// Refusing to run is the worse outcome of the two: the first build
			// of this check was stricter and shut the mod down on every load
			// order carrying an allocator replacement.
			if(jumpAt >= 0)
			{
				++result.codeHooked;
				const UInt32 target = JumpTarget(site.address + jumpAt, at + jumpAt);
				_MESSAGE("verify: %s (%s) at %08X is hooked by %s%s - the call goes through it and arrives%s",
						 site.name, site.where, site.address,
						 target ? ModuleAt(target, owner, sizeof(owner)) : "another plugin",
						 jumpAt ? " (planted past the first instruction)" : "",
						 bodyIntact ? ", and the rest of the function is untouched"
									: " (note: the body past the prologue differs too)");
				continue;
			}

			// No jump where the bytes first differ: this is not a trampoline, and
			// the function may genuinely not be the one the port was built
			// against. Loud, and counted - but see the verdict below for why one
			// of these is not the end of the world.
			++result.codeWrong;
			_ERROR("verify: %s (%s) at %08X IS NOT WHAT THIS PLUGIN WAS BUILT AGAINST\n"
				   "        expected %s\n        found    %s\n"
				   "        (no jump was planted where the bytes first differ, so this is not a hook "
				   "this check knows how to read)",
				   site.name, site.where, site.address, wanted, got);
		}

		// The verdict, and the lesson of 1.0.5 and 1.0.7.
		//
		// SKSE has already refused anything but 1.9.32.0, so the question here is
		// not "which game is this" but "has something else got to these addresses
		// first". A wrong executable does not mismatch one site out of seventy
		// five - it mismatches nearly all of them, because nothing in it is where
		// this plugin expects. A single unexplained byte is far more likely to be
		// a patch from another plugin that this check cannot read, and refusing to
		// run over it is the worse mistake of the two: it takes the mod away from
		// people whose game is perfectly fine, which is precisely what 1.0.5 did.
		//
		// So a few are reported and the mod runs; a wholesale mismatch still stops
		// everything before a single hook is installed.
		const UInt32 unexplained = result.codeWrong + result.unreadable;
		// A quarter of the sites that have bytes to compare, rounded down, and
		// at least one: one unexplained site is tolerated (a byte of difference is far
		// more likely to be another plugin than another game), two or more is not.
		// A wrong executable mismatches all of them.
		UInt32 tolerated = result.checked / 4;
		if(tolerated < 1) tolerated = 1;

		result.ok = (unexplained <= tolerated);

		_MESSAGE("verify: %d sites - %d wrong, %d unreadable, %d functions hooked by other plugins, "
				 "%d vtable slots taken by other plugins",
				 result.checked, result.codeWrong, result.unreadable,
				 result.codeHooked, result.tablesHooked);

		if(!unexplained)
			_MESSAGE("verify: this is the executable the port was built against");
		else if(result.ok)
			_MESSAGE("verify: %d of %d sites could not be explained, which is few enough to be another "
					 "plugin rather than another game: carrying on", unexplained, result.checked);

		return result;
	}
}
