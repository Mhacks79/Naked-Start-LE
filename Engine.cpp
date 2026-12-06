// The game side of NakedStart LE. Every address below was read out of TESV.exe
// 1.9.32.0.8; FINDINGS.md has the evidence for each one.

#include "skse/PluginAPI.h"
#include "skse/GameAPI.h"
#include "skse/GameBSExtraData.h"
#include "skse/GameExtraData.h"
#include "skse/GameForms.h"
#include "skse/GameFormComponents.h"
#include "skse/GameObjects.h"
#include "skse/GameReferences.h"

#include "Engine.h"

#include <windows.h>
#include <string.h>

namespace
{
	PlayerCharacter ** const g_thePlayerPtr = (PlayerCharacter **)0x01B2E8E4;	// the player singleton, as in the SDK
	const UInt32 kAddr_MenuManager     = 0x012E3548;	// MenuManager*  (SDK GetSingleton)
	const UInt32 kOff_NumPauseGame     = 0xC8;			// counter, +1 per open menu with the pause flag
	const UInt32 kAddr_ControlMap      = 0x012E7458;	// ControlMap*
	const UInt32 kOff_EnabledControls  = 0x90;
	const UInt32 kControl_Movement     = 0x00000001;	// Game.DisablePlayerControls(abMovement) -> 0x401 (0x1 = movement, 0x400 = jumping)
	const UInt32 kAddr_EquipManager    = 0x012E5FAC;	// EquipManager*
	const UInt32 kAddr_Unequip         = 0x006EE560;	// EquipManager::UnequipItem, ret 0x28
	const UInt32 kSlot_RemoveItem      = 0x56;			// TESObjectREFR::RemoveItem, vtable +0x158
	const UInt32 kReason_Remove        = 4;				// what RemoveAllItems passes with no "keep" flag (0x00481120)
	const UInt32 kFlag_QuestItem       = 0x00400000;	// TESForm flags bit 22, tested by 0x004D5620
	const UInt32 kMaxEntries           = 2048;			// loop bound over a list the engine owns
	const int    kMaxSnapshot          = 256;
	const int    kMaxFaults            = 3;

	typedef void (__thiscall * RemoveItemFn)(TESObjectREFR *, UInt32 *, TESForm *, SInt32, UInt32,
											 BaseExtraList *, TESObjectREFR *, void *, void *);
	typedef bool (__thiscall * UnequipFn)(void *, Actor *, TESForm *, BaseExtraList *, SInt32, void *,
										  bool, bool, bool, bool, void *);

	volatile LONG s_faults = 0;
	bool          s_verbose = false;
	int           s_lastSeen = -1, s_lastRemoved = -1, s_lastUnequipped = -1, s_lastAfter = -1;

	// Four-aligned and below the kernel's top. Not 0x80000000: a large-address-
	// aware game keeps its heap above 2 GB (FATAL F9).
	inline bool Ok(const void * p)
	{
		const UInt32 v = (UInt32)p;
		return v != 0 && (v & 3) == 0 && v < 0xFFFF0000;
	}

	int ReportFault(EXCEPTION_POINTERS * ep)
	{
		InterlockedIncrement(&s_faults);
		const EXCEPTION_RECORD * r = ep->ExceptionRecord;
		_MESSAGE("FAULT %08X at %p (reading %p), fault %d of %d",
				 r->ExceptionCode, r->ExceptionAddress,
				 r->NumberParameters >= 2 ? (void *)r->ExceptionInformation[1] : NULL,
				 (int)s_faults, kMaxFaults);
		return EXCEPTION_EXECUTE_HANDLER;
	}

	struct Snap
	{
		TESForm *		form;
		BaseExtraList *	worn;
		int				total;
		bool			jewelry, quest, isWorn;
		int				delta, baseN;		// diagnosis only: change in the list, count in the base container
		bool			inChanges;
	};

	BSExtraData * FindExtra(const BaseExtraList * list, UInt32 type)
	{
		if(!Ok(list)) return NULL;
		BSExtraData * d = list->m_data;
		for(int guard = 0; Ok(d) && guard < 256; guard++, d = d->next)
			if(d->GetType() == type) return d;
		return NULL;
	}

	bool HasExtra(const BaseExtraList * list, UInt32 type)
	{
		return Ok(list) && Ok(list->m_presence) && list->m_presence->HasType(type);
	}

	int BaseCount(TESForm * base, TESForm * item)
	{
		if(!Ok(base) || base->formType != kFormType_NPC) return 0;
		TESContainer & c = static_cast<TESNPC *>(base)->container;
		if(!Ok(c.entries) || c.numEntries > 4096) return 0;
		int total = 0;
		for(UInt32 i = 0; i < c.numEntries; i++)
		{
			TESContainer::Entry * e = c.entries[i];
			if(Ok(e) && e->form == item) total += (int)e->count;
		}
		return total;
	}

	bool IsJewelry(TESForm * form)
	{
		const UInt32 mask = static_cast<TESObjectARMO *>(form)->bipedObject.GetSlotMask();
		const UInt32 jewel = BGSBipedObjectForm::kPart_Amulet | BGSBipedObjectForm::kPart_Ring | BGSBipedObjectForm::kPart_Circlet;
		return mask != 0 && (mask & ~jewel) == 0;
	}

	// A copy of what is worth acting on, taken before anything is removed:
	// removing walks and frees the very list being read.
	int Collect(PlayerCharacter * player, Snap * out, int max)
	{
		int n = 0;
		ExtraContainerChanges * xc = Ok(player) ? static_cast<ExtraContainerChanges *>(
			FindExtra(&player->extraData, kExtraData_ContainerChanges)) : NULL;
		TESForm * base = player->baseForm;

		if(Ok(xc) && Ok(xc->data) && Ok(xc->data->objList))
		{
			tList<InventoryEntryData>::Iterator it = xc->data->objList->Begin();
			for(UInt32 guard = 0; !it.End() && guard < kMaxEntries; guard++)
			{
				InventoryEntryData * e = it.Get();
				++it;
				if(!Ok(e) || !Ok(e->type) || e->type->formType != kFormType_Armor) continue;

				const int total = (int)e->countDelta + BaseCount(base, e->type);
				if(total <= 0 || n >= max) continue;

				Snap & s = out[n++];
				s.form = e->type; s.worn = NULL; s.total = total;
				s.delta = (int)e->countDelta; s.baseN = total - (int)e->countDelta; s.inChanges = true;
				s.jewelry = IsJewelry(e->type);
				s.isWorn = false;
				s.quest = (e->type->flags & kFlag_QuestItem) != 0;

				if(Ok(e->extendDataList))
				{
					tList<BaseExtraList>::Iterator xi = e->extendDataList->Begin();
					for(UInt32 g2 = 0; !xi.End() && g2 < kMaxEntries; g2++)
					{
						BaseExtraList * x = xi.Get();
						++xi;
						if(!Ok(x)) continue;
						if(HasExtra(x, kExtraData_Worn) || HasExtra(x, kExtraData_WornLeft)) { s.isWorn = true; if(!s.worn) s.worn = x; }
						// An alias on the item is how a quest holds it, as for a reference (0x004D5620).
						if(HasExtra(x, kExtraData_AliasInstanceArray)) s.quest = true;
					}
				}
			}
		}

		// Armor that sits in the player's base container and was never touched
		// has no entry in the changes list.
		if(Ok(base) && base->formType == kFormType_NPC)
		{
			TESContainer & c = static_cast<TESNPC *>(base)->container;
			if(Ok(c.entries) && c.numEntries <= 4096)
			{
				for(UInt32 i = 0; i < c.numEntries && n < max; i++)
				{
					TESContainer::Entry * e = c.entries[i];
					if(!Ok(e) || !Ok(e->form) || e->form->formType != kFormType_Armor || (int)e->count <= 0) continue;
					bool seen = false;
					for(int k = 0; k < n; k++) if(out[k].form == e->form) seen = true;
					if(seen) continue;
					Snap & s = out[n++];
					s.form = e->form; s.worn = NULL; s.total = (int)e->count;
					s.delta = 0; s.baseN = (int)e->count; s.inChanges = false;
					s.jewelry = IsJewelry(e->form); s.isWorn = false;
					s.quest = (e->form->flags & kFlag_QuestItem) != 0;
				}
			}
		}
		return n;
	}

	int StripBody(PlayerCharacter * player, const Core::Config & cfg)
	{
		Snap snaps[kMaxSnapshot];
		const int n = Collect(player, snaps, kMaxSnapshot);
		int removed = 0, unequipped = 0, worn = 0, quest = 0, jewelry = 0;

		for(int i = 0; i < n; i++)
		{
			worn += snaps[i].isWorn; quest += snaps[i].quest; jewelry += snaps[i].jewelry;
			Core::ItemView v;
			v.isJewelry = snaps[i].jewelry; v.isQuest = snaps[i].quest;
			v.isWorn = snaps[i].isWorn; v.count = snaps[i].total;

			const Core::Action a = Core::Decide(v, cfg);
			if(a == Core::kRemove)
			{
				void ** vtable = *(void ***)player;
				RemoveItemFn fn = (RemoveItemFn)vtable[kSlot_RemoveItem];
				UInt32 handle = 0;
				// Count of the whole stack, no extra list, nowhere to move it to:
				// the same call the game makes for RemoveAllItems with no target.
				fn(player, &handle, snaps[i].form, snaps[i].total, kReason_Remove, NULL, NULL, NULL, NULL);
				removed++;
			}
			else if(a == Core::kUnequipOnly)
			{
				void * equip = *(void **)kAddr_EquipManager;
				if(Ok(equip))
				{
					UnequipFn fn = (UnequipFn)kAddr_Unequip;
					// Same arguments SKSE's own Actor.UnequipItem uses. The worn list may
					// be destroyed by the call; it is not touched again.
					fn(equip, player, snaps[i].form, snaps[i].worn, 1, NULL, false, false, true, false, NULL);
					unequipped++;
				}
			}
		}

		// What the removal could not take (a log from a tester showed one entry that
		// stayed): if it is still worn, at least take it off, so the player is bare.
		int after = -1, stubbornWorn = 0;
		Snap again[kMaxSnapshot];
		if(removed || unequipped)
		{
			after = Collect(player, again, kMaxSnapshot);
			void * equip = *(void **)kAddr_EquipManager;
			for(int i = 0; i < after && Ok(equip); i++)
			{
				Core::ItemView v;
				v.isJewelry = again[i].jewelry; v.isQuest = again[i].quest;
				v.isWorn = again[i].isWorn; v.count = again[i].total;
				if(!again[i].isWorn || Core::Decide(v, cfg) != Core::kRemove) continue;
				UnequipFn fn = (UnequipFn)kAddr_Unequip;
				fn(equip, player, again[i].form, again[i].worn, 1, NULL, false, false, true, false, NULL);
				stubbornWorn++;
			}
		}

		// Diagnosis for a tester: what the pass saw and whether the pieces are really
		// gone afterwards. One line per change, never one per tick.
		if(s_verbose)
		{
			if(n != s_lastSeen || removed != s_lastRemoved || unequipped != s_lastUnequipped || after != s_lastAfter)
			{
				s_lastSeen = n; s_lastRemoved = removed; s_lastUnequipped = unequipped; s_lastAfter = after;
				_MESSAGE("pass: %d armor entries (worn %d, quest %d, jewelry %d) -> removed %d, unequipped %d, entries left afterwards %d (%d of them still worn, taken off)",
						 n, worn, quest, jewelry, removed, unequipped, after, stubbornWorn);
				for(int i = 0; i < n && i < 16; i++)
					_MESSAGE("   before: form %08X total %d (changes list %d, base container %d, in list %d) worn %d quest %d",
							 snaps[i].form->formID, snaps[i].total, snaps[i].delta, snaps[i].baseN, snaps[i].inChanges, snaps[i].isWorn, snaps[i].quest);
				for(int i = 0; i < after && i < 16; i++)
					_MESSAGE("   left:   form %08X total %d (changes list %d, base container %d, in list %d) worn %d quest %d",
							 again[i].form->formID, again[i].total, again[i].delta, again[i].baseN, again[i].inChanges, again[i].isWorn, again[i].quest);
			}
		}
		return removed;
	}

	const UInt32 kPlayerVtableSlot  = 0x010D2174;	// PlayerCharacter vtable 0x010D201C + 0x56 * 4
	const UInt32 kExpected_RemoveItem = 0x006B9480;	// what that slot holds in the unmodified game

	// The table in Signatures.h covers the bytes. This one question it cannot
	// answer: does the slot we call through still lead to code? Another plugin
	// may legitimately have replaced it, and then the call goes through them.
	bool SlotLooksSane()
	{
		const UInt32 slot = *(const UInt32 *)kPlayerVtableSlot;
		if(slot == kExpected_RemoveItem) return true;
		_MESSAGE("RemoveItem slot holds %08X instead of %08X: another plugin sits in front, calling through it", slot, kExpected_RemoveItem);
		return slot >= 0x400000u + 0x10000u && slot < 0xFFFF0000;
	}
}

namespace Engine
{
	bool Disabled() { return s_faults >= kMaxFaults; }
	void SetVerbose(bool on) { s_verbose = on; }
	unsigned FaultCount() { return (unsigned)s_faults; }

	bool Verify()
	{
		__try { return SlotLooksSane(); }
		__except(ReportFault(GetExceptionInformation())) { return false; }
	}

	bool MovementEnabled()
	{
		__try
		{
			const UInt8 * map = *(UInt8 * const *)kAddr_ControlMap;
			if(!Ok(map)) return false;
			return (*(const UInt32 *)(map + kOff_EnabledControls) & kControl_Movement) != 0;
		}
		__except(ReportFault(GetExceptionInformation())) { return false; }
	}

	bool ReadInputs(Core::Inputs & in)
	{
		memset(&in, 0, sizeof(in));
		in.nowMs = GetTickCount();
		__try
		{
			PlayerCharacter * player = *g_thePlayerPtr;
			if(!Ok(player)) return true;				// not there yet: have3D stays false

			const UInt8 * mm = *(UInt8 * const *)kAddr_MenuManager;
			in.paused = Ok(mm) && *(const SInt32 *)(mm + kOff_NumPauseGame) > 0;

			in.have3D = player->GetNiNode() != NULL;
			in.cell = player->parentCell;
			in.x = player->pos.x; in.y = player->pos.y; in.z = player->pos.z;
			in.movementEnabled = MovementEnabled();
			return true;
		}
		__except(ReportFault(GetExceptionInformation()))
		{
			in.have3D = false;
			return false;
		}
	}

	bool StripOnce(const Core::Config & cfg, int & removed)
	{
		removed = 0;
		__try
		{
			PlayerCharacter * player = *g_thePlayerPtr;
			if(!Ok(player)) return true;
			removed = StripBody(player, cfg);
			return true;
		}
		__except(ReportFault(GetExceptionInformation())) { removed = 0; return false; }
	}
}
