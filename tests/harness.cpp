// harness.cpp - the offline bench for NakedStart LE.
//
// It runs the plugin's REAL code (Core.cpp, Engine.cpp, Settings.cpp, Verify.cpp)
// against a fake Skyrim built inside its own process: a player with an inventory
// laid out the way the engine lays it out, a vtable whose slot 0x56 is a stub that
// records what it was handed, the unequip function as a stub with its real
// argument count.
//
//   build.bat  &&  build\harness.exe        ->  "N checks, 0 failures"
//   prove_both_ways.py                       ->  puts each rule back to nothing and
//                                                requires the bench to go red
//
// What this does NOT prove: that the real game accepts the calls. Nothing here has
// been in a running game.

#include "fakegame.h"

#include "../Core.h"
#include "../Engine.h"
#include "../Settings.h"
#include "../Verify.h"
#include "../Signatures.h"

#include "common/IDebugLog.h"
#include "skse/skse_version.h"
#include "skse/GameReferences.h"
#include "skse/GameForms.h"
#include "skse/GameObjects.h"
#include "skse/GameExtraData.h"

#include <locale.h>
#include <stdlib.h>

IDebugLog gLog;

static const unsigned long kClaimedBlocks[] =
{
	0x00400000,		// the fake PE header
	0x006B0000,		// 0x006B9480 PlayerCharacter RemoveItem
	0x006E0000,		// 0x006EE560 EquipManager::UnequipItem
	0x010D0000,		// 0x010D2174 the player vtable slot
	0x012E0000,		// 0x012E3548 menu manager, 0x012E5FAC equip manager, 0x012E7458 control map
	0x01B20000,		// 0x01B2E8E4 the player singleton
};

FAKEGAME_CLAIM(kClaimedBlocks)

using FakeGame::Check;

// ============================================================================
// the fake game - offsets are the SDK's, and the bench cross-checks them below

static const int kFormFlags = 0x08, kFormType = 0x12;
static const int kArmoParts = 0xE4;			// TESObjectARMO::bipedObject.data.parts
static const int kRefBase = 0x24, kRefPos = 0x34, kRefCell = 0x40, kRefExtra = 0x48;
static const int kNpcContainerEntries = 0x5C, kNpcContainerCount = 0x60;

static unsigned char g_player[0x400];
static unsigned char g_npc[0x400];
static void *        g_playerVtable[0x90];
static unsigned char g_menuManager[0x200];
static unsigned char g_controlMap[0x200];
static unsigned char g_equipManager[0x40];
static unsigned char g_node[0x40];
static bool          g_hasNode = true;

// -- forms
struct Form { unsigned char b[0x120]; };
static Form g_armorWorn, g_armorStack, g_ring, g_questFlag, g_questAlias, g_baseOnly, g_sword, g_unwornKept;

static void MakeForm(Form & f, unsigned char type, unsigned long flags, unsigned long parts)
{
	memset(&f, 0, sizeof(f));
	f.b[kFormType] = type;
	*(unsigned long *)(f.b + kFormFlags) = flags;
	*(unsigned long *)(f.b + kArmoParts) = parts;
}

// -- extras
static void * g_extraVtable[2];
static UInt32 __fastcall FakeGetType(void *, void *) { return kExtraData_ContainerChanges; }
static UInt32 __fastcall FakeGetTypeDecoy(void *, void *) { return kExtraData_Health; }
static void * g_decoyVtable[2];

struct ExtraBlock { void * vtbl; void * next; void * data; };
static ExtraBlock g_xcExtra, g_decoy;

struct Presence { unsigned char bits[0x18]; };
struct ExtraList { void * data; Presence * presence; };
static Presence g_pWorn, g_pAlias, g_pNone;
static ExtraList g_lWorn, g_lAlias, g_lPlain;

struct Node { void * item; Node * next; };
struct Entry { void * type; Node * extend; int countDelta; };

static Entry g_entries[16];
static Node  g_entryNodes[16];
static Node  g_extNodes[16][2];
static int   g_entryCount;

struct ChangesData { Node * objList; void * owner; float w, a; };
static ChangesData g_changes;

static void SetBit(Presence & p, int type) { p.bits[type >> 3] |= (unsigned char)(1 << (type & 7)); }

// base container
struct BaseEntry { unsigned long count; void * form; void * data; };
static BaseEntry g_baseEntries[8];
static BaseEntry * g_baseEntryPtrs[8];

// -- what the stubs saw
struct Removal { void * form; int count; unsigned reason; void * extra; void * moveTo; };
struct UnequipCall { void * form; void * extra; int count; void * manager; };
static Removal g_removals[64];
static int     g_removalCount, g_removalWrongSelf;
static UnequipCall g_unequips[16];
static int     g_unequipCount;
static bool    g_poisonOnRemove = true;
static void *  g_refuseForm = NULL;			// the stub does nothing for this item

static Entry * FindEntry(void * form)
{
	for(int i = 0; i < g_entryCount; i++) if(g_entries[i].type == form) return &g_entries[i];
	return NULL;
}

// thiscall(ref, UInt32 * handle, TESForm * item, SInt32 count, UInt32 reason, BaseExtraList * extra,
//          TESObjectREFR * moveTo, void * dropLoc, void * rot): eight stack arguments, ret 0x20.
static void __fastcall StubRemoveItem(void * self, void *, UInt32 * handle, void * item, SInt32 count,
									  UInt32 reason, void * extra, void * moveTo, void *, void *)
{
	if(self != g_player) g_removalWrongSelf++;
	if(g_removalCount < 64)
	{
		Removal & r = g_removals[g_removalCount++];
		r.form = item; r.count = count; r.reason = reason; r.extra = extra; r.moveTo = moveTo;
	}
	if(handle) *handle = 0;
	if(item == g_refuseForm) return;
	// The engine frees what it takes out. Anything the plugin reads from the list
	// after this call reads a freed entry.
	for(int i = 0; i < 8; i++) if(g_baseEntries[i].form == item) g_baseEntries[i].count = 0;
	Entry * e = FindEntry(item);
	if(e && g_poisonOnRemove) { e->type = (void *)0x00000013; e->countDelta = 0x7BAD; }
}

static void * __fastcall StubGetNiNode(void *) { return g_hasNode ? (void *)g_node : NULL; }

// thiscall(EquipManager*, Actor*, TESForm*, BaseExtraList*, SInt32, BGSEquipSlot*, bool, bool, bool, bool, void*),
// ten stack arguments, ret 0x28.
static bool __fastcall StubUnequip(void * mgr, void *, void * actor, void * item, void * extra, SInt32 count,
								   void *, bool, bool, bool, bool, void *)
{
	if(actor != g_player) g_removalWrongSelf++;
	if(g_unequipCount < 16)
	{
		UnequipCall & u = g_unequips[g_unequipCount++];
		u.form = item; u.extra = extra; u.count = count; u.manager = mgr;
	}
	return true;
}

static void AddEntry(Form & form, int delta, ExtraList * a = NULL, ExtraList * b = NULL)
{
	Entry & e = g_entries[g_entryCount];
	Node * ext = g_extNodes[g_entryCount];
	ext[0].item = a; ext[0].next = b ? &ext[1] : NULL;
	ext[1].item = b; ext[1].next = NULL;
	e.type = &form; e.extend = ext; e.countDelta = delta;
	g_entryNodes[g_entryCount].item = &e;
	g_entryNodes[g_entryCount].next = NULL;
	if(g_entryCount) g_entryNodes[g_entryCount - 1].next = &g_entryNodes[g_entryCount];
	g_entryCount++;
}

static void BuildWorld(bool jewelry = true)
{
	memset(g_player, 0, sizeof(g_player)); memset(g_npc, 0, sizeof(g_npc));
	memset(g_menuManager, 0, sizeof(g_menuManager)); memset(g_controlMap, 0, sizeof(g_controlMap));
	g_entryCount = 0; g_removalCount = 0; g_removalWrongSelf = 0; g_unequipCount = 0; g_hasNode = true;
	memset(g_entries, 0, sizeof(g_entries)); memset(g_entryNodes, 0, sizeof(g_entryNodes)); memset(g_extNodes, 0, sizeof(g_extNodes));

	const unsigned char kArmor = kFormType_Armor, kWeapon = kFormType_Weapon;
	MakeForm(g_armorWorn,  kArmor, 0, 0x4);						// body
	MakeForm(g_armorStack, kArmor, 0, 0x80);						// feet
	MakeForm(g_ring,       kArmor, 0, BGSBipedObjectForm::kPart_Ring);
	MakeForm(g_questFlag,  kArmor, 0x00400000, 0x4);				// the quest-item flag on the form
	MakeForm(g_questAlias, kArmor, 0, 0x8);						// held by a quest alias through an extra
	MakeForm(g_baseOnly,   kArmor, 0, 0x10);						// lives only in the base container
	MakeForm(g_sword,      kWeapon, 0, 0);
	MakeForm(g_unwornKept, kArmor, 0, BGSBipedObjectForm::kPart_Amulet | BGSBipedObjectForm::kPart_Circlet);

	memset(&g_pWorn, 0, sizeof(g_pWorn)); memset(&g_pAlias, 0, sizeof(g_pAlias)); memset(&g_pNone, 0, sizeof(g_pNone));
	SetBit(g_pWorn, kExtraData_Worn); SetBit(g_pAlias, kExtraData_AliasInstanceArray);
	g_lWorn.data = NULL; g_lWorn.presence = &g_pWorn;
	g_lAlias.data = NULL; g_lAlias.presence = &g_pAlias;
	g_lPlain.data = NULL; g_lPlain.presence = &g_pNone;

	AddEntry(g_armorWorn, 1, &g_lWorn);					// worn, removable
	AddEntry(g_armorStack, 2, &g_lPlain);					// 2 here + 1 in the base container
	AddEntry(g_sword, 1);									// not armor
	AddEntry(g_questFlag, 1, &g_lWorn);					// quest flag, worn: unequip only
	AddEntry(g_questAlias, 1, &g_lAlias);					// quest alias, not worn: stays
	AddEntry(g_unwornKept, 0);							// count 0: nothing to do
	if(jewelry) AddEntry(g_ring, 1, &g_lPlain);

	g_changes.objList = &g_entryNodes[0]; g_changes.owner = g_player; g_changes.w = g_changes.a = 0;

	g_xcExtra.vtbl = g_extraVtable; g_xcExtra.next = NULL; g_xcExtra.data = &g_changes;
	g_decoy.vtbl = g_decoyVtable; g_decoy.next = &g_xcExtra; g_decoy.data = NULL;

	// the base container: armor[2] x1 is the stack above, plus one that is only here
	memset(g_baseEntries, 0, sizeof(g_baseEntries));
	g_baseEntries[0].count = 1; g_baseEntries[0].form = &g_armorStack;
	g_baseEntries[1].count = 1; g_baseEntries[1].form = &g_baseOnly;
	g_baseEntries[2].count = 5; g_baseEntries[2].form = &g_sword;
	for(int i = 0; i < 3; i++) g_baseEntryPtrs[i] = &g_baseEntries[i];
	g_npc[kFormType] = kFormType_NPC;
	*(void ***)(g_npc + kNpcContainerEntries) = (void **)g_baseEntryPtrs;
	*(unsigned long *)(g_npc + kNpcContainerCount) = 3;

	*(void ***)g_player = g_playerVtable;
	g_player[kFormType] = kFormType_Character;
	*(void **)(g_player + kRefBase) = g_npc;
	*(void **)(g_player + kRefExtra) = &g_decoy;				// BaseExtraList::m_data
	*(void **)(g_player + kRefExtra + 4) = &g_pNone;			// m_presence

	FakeGame::WritePointer(0x01B2E8E4, g_player);
	FakeGame::WritePointer(0x012E3548, g_menuManager);
	FakeGame::WritePointer(0x012E7458, g_controlMap);
	FakeGame::WritePointer(0x012E5FAC, g_equipManager);
}

static void RestorePristine()
{
	for(unsigned i = 0; i < Signatures::kSiteCount; i++)
	{
		const Signatures::Site & s = Signatures::kSites[i];
		if(!FakeGame::EnsurePage(s.address, 0x20)) { FakeGame::stubFailures++; continue; }
		if(s.length) memcpy((void *)s.address, s.bytes, s.length);
	}
}

static void InstallStubs()
{
	FakeGame::WriteStub(0x006EE560, (const void *)StubUnequip);
}

static void BuildFakeGame()
{
	g_extraVtable[0] = NULL; g_extraVtable[1] = (void *)FakeGetType;
	g_decoyVtable[0] = NULL; g_decoyVtable[1] = (void *)FakeGetTypeDecoy;
	for(int i = 0; i < 0x90; i++) g_playerVtable[i] = NULL;
	g_playerVtable[0x56] = (void *)StubRemoveItem;
	g_playerVtable[0x70] = (void *)StubGetNiNode;
	BuildWorld();

	RestorePristine();
	InstallStubs();
}

// ============================================================================
// the tests

static Core::Config Cfg() { Core::Config c; Core::Defaults(c); return c; }

static Core::Inputs In(bool have3D = true, bool paused = false, bool move = true, const void * cell = (const void *)0x1000,
					   float x = 0, float y = 0, float z = 0, unsigned now = 1000)
{
	Core::Inputs i; i.have3D = have3D; i.paused = paused; i.movementEnabled = move;
	i.cell = cell; i.x = x; i.y = y; i.z = z; i.nowMs = now;
	return i;
}

// One tick the way main.cpp runs it, with the strip counted.
static int Step(Core::Machine & m, const Core::Inputs & in, int removed = 0, bool * stripped = NULL)
{
	const bool strip = m.BeforeStrip(in);
	if(stripped) *stripped = strip;
	if(strip) m.AfterStrip(removed, in.movementEnabled);
	return strip ? 1 : 0;
}

static void TestParsing()
{
	printf("-- parsing\n");
	float f = -1;
	Check(Core::ParseFloat("45", f) && f == 45.0f, "45");
	Check(Core::ParseFloat("0.5", f) && FakeGame::Near(f, 0.5f), "0.5");
	Check(Core::ParseFloat("0,5", f) && FakeGame::Near(f, 0.5f), "0,5 reads as 0.5 whatever the locale");
	Check(Core::ParseFloat("  1500.25 ; a comment", f) && FakeGame::Near(f, 1500.25f, 0.01f), "a trailing comment is ignored");
	Check(Core::ParseFloat("-3", f) && f == -3.0f, "negative");
	Check(!Core::ParseFloat("abc", f), "text is refused");
	Check(!Core::ParseFloat("", f), "empty is refused");
	Check(!Core::ParseFloat("12abc", f), "trailing junk is refused");
	Check(!Core::ParseFloat(NULL, f), "null is refused");

	// FATAL F5: the C locale must not change the result
	setlocale(LC_ALL, "French_France.1252");
	Check(Core::ParseFloat("0.9500", f) && FakeGame::Near(f, 0.95f, 0.0001f), "0.9500 under a French locale");
	setlocale(LC_ALL, "C");

	Check(Core::ParseBool("1") && Core::ParseBool("true") && Core::ParseBool("TRUE") && Core::ParseBool("True ; yes"), "true spellings");
	Check(!Core::ParseBool("0") && !Core::ParseBool("") && !Core::ParseBool("yes") && !Core::ParseBool("10") && !Core::ParseBool("truex") && !Core::ParseBool(NULL), "false spellings");

	Core::Config c = Cfg();
	c.settleSeconds = 0; c.maxMinutes = 99999; c.teleportDistance = -5;
	Core::Clamp(c);
	Check(c.settleSeconds == 1.0f && c.maxMinutes == 240.0f && c.teleportDistance == 50.0f, "values are clamped");
	unsigned long nanbits = 0x7FC00000; memcpy(&c.settleSeconds, &nanbits, 4);
	Core::Clamp(c);
	Check(c.settleSeconds == 45.0f, "NaN falls back to the default");

	Check(Core::ClassifyMenu("InventoryMenu") == Core::kMenuItem, "InventoryMenu is an item menu");
	Check(Core::ClassifyMenu("ContainerMenu") == Core::kMenuItem, "ContainerMenu is an item menu");
	Check(Core::ClassifyMenu("BarterMenu") == Core::kMenuItem, "BarterMenu is an item menu");
	Check(Core::ClassifyMenu("GiftMenu") == Core::kMenuItem, "GiftMenu is an item menu");
	Check(Core::ClassifyMenu("LootMenu") == Core::kMenuLoot, "LootMenu is the loot window");
	Check(Core::ClassifyMenu("RaceSex Menu") == Core::kMenuOther && Core::ClassifyMenu("MessageBoxMenu") == Core::kMenuOther
		  && Core::ClassifyMenu("") == Core::kMenuOther && Core::ClassifyMenu(NULL) == Core::kMenuOther, "others are others");
}

static void TestDecide()
{
	printf("-- what happens to each piece\n");
	Core::Config c = Cfg();
	Core::ItemView v = { false, false, false, 1 };
	Check(Core::Decide(v, c) == Core::kRemove, "plain armor is removed");
	v.isWorn = true;
	Check(Core::Decide(v, c) == Core::kRemove, "worn armor is removed");
	Core::ItemView none = { false, false, false, 0 };
	Check(Core::Decide(none, c) == Core::kKeep, "count 0 does nothing");
	Core::ItemView neg = { false, false, true, -2 };
	Check(Core::Decide(neg, c) == Core::kKeep, "negative count does nothing");

	Core::ItemView ring = { true, false, true, 1 };
	Check(Core::Decide(ring, c) == Core::kRemove, "jewelry goes by default");
	c.keepJewelry = true;
	Check(Core::Decide(ring, c) == Core::kKeep, "jewelry stays with bKeepJewelry");
	Check(Core::Decide(v, c) == Core::kRemove, "armor still goes with bKeepJewelry");

	c = Cfg();
	Core::ItemView quest = { false, true, true, 1 };
	Check(Core::Decide(quest, c) == Core::kUnequipOnly, "worn quest armor comes off and stays");
	quest.isWorn = false;
	Check(Core::Decide(quest, c) == Core::kKeep, "unworn quest armor is left alone");
	quest.isWorn = true; c.unequipQuestArmor = false;
	Check(Core::Decide(quest, c) == Core::kKeep, "quest armor stays on with bUnequipQuestArmor=0");
	Core::ItemView questRing = { true, true, true, 1 };
	c = Cfg(); c.keepJewelry = true;
	Check(Core::Decide(questRing, c) == Core::kKeep, "quest jewelry with keepJewelry is untouched");
}

static void TestMachine()
{
	printf("-- the session\n");
	Core::Machine m; m.cfg = Cfg();
	bool s = false;

	Check(!m.BeforeStrip(In()), "before any new game nothing happens");
	m.NewGame(1000);
	Check(m.Running() && !m.Finished() && !m.Dormant() && m.Generation() == 1, "a new game arms it");

	Step(m, In(false), 0, &s);
	Check(!s, "no 3D loaded: no pass");
	Step(m, In(true, true), 0, &s);
	Check(!s, "a pausing menu is open: no pass");
	Step(m, In(true, false, false), 0, &s);
	Check(s, "3D loaded, nothing paused: a pass");

	// quiet time: 45 s = 180 ticks of 250 ms, only with control
	Core::Machine q; q.cfg = Cfg(); q.NewGame(0);
	for(int i = 0; i < 179; i++) Step(q, In());
	Check(!q.Dormant(), "179 quiet ticks: still awake");
	Step(q, In());
	Check(q.Dormant(), "the 180th puts it to sleep (45 s)");
	Step(q, In(true, false, true), 0, &s);
	Check(!s, "asleep: no more passes");

	Core::Machine p; p.cfg = Cfg(); p.NewGame(0);
	for(int i = 0; i < 179; i++) Step(p, In());
	Step(p, In(true, true));			// a menu opens: the count starts over
	for(int i = 0; i < 179; i++) Step(p, In());
	Check(!p.Dormant(), "a paused tick resets the quiet count");

	Core::Machine nc; nc.cfg = Cfg(); nc.NewGame(0);
	for(int i = 0; i < 500; i++) Step(nc, In(true, false, false));
	Check(!nc.Dormant(), "no control of the character: it never sleeps (cart ride, cutscene)");

	Core::Machine rm; rm.cfg = Cfg(); rm.NewGame(0);
	for(int i = 0; i < 100; i++) Step(rm, In());
	Step(rm, In(true, false, true), 3);
	for(int i = 0; i < 100; i++) Step(rm, In());
	Check(!rm.Dormant() && rm.TotalRemoved() == 3, "removing something starts the quiet count over");

	// teleport wakes it
	Core::Machine t; t.cfg = Cfg(); t.NewGame(0);
	for(int i = 0; i < 180; i++) Step(t, In());
	Check(t.Dormant(), "asleep");
	Step(t, In(true, false, true, (const void *)0x2000), 0, &s);
	Check(!t.Dormant() && s, "a new cell wakes it, and that very tick does a pass");
	for(int i = 0; i < 180; i++) Step(t, In(true, false, true, (const void *)0x2000));
	Check(t.Dormant(), "asleep again");
	Step(t, In(true, false, true, (const void *)0x2000, 1000, 0, 0), 0, &s);
	Check(t.Dormant() && !s, "a 1000 unit move in the same cell is not a teleport");
	Step(t, In(true, false, true, (const void *)0x2000, 2600, 0, 0), 0, &s);
	Check(!t.Dormant() && s, "a 1600 unit jump in the same cell is a teleport");

	Core::Machine nr; nr.cfg = Cfg(); nr.cfg.rearmOnTeleport = false; nr.NewGame(0);
	for(int i = 0; i < 180; i++) Step(nr, In());
	Step(nr, In(true, false, true, (const void *)0x2000), 0, &s);
	Check(nr.Dormant() && !s, "bRearmOnTeleport=0: a new cell does not wake it");

	// item menus end it for good
	Core::Machine im; im.cfg = Cfg(); im.NewGame(0);
	Step(im, In());
	im.OnMenu(Core::kMenuOther);
	Check(im.Running(), "some other menu changes nothing");
	im.OnMenu(Core::kMenuItem);
	Check(im.Finished() && !im.Running(), "an item menu ends it");
	Step(im, In(true, false, true, (const void *)0x9000), 0, &s);
	Check(!s, "finished: not even a teleport brings it back");

	Core::Machine ni; ni.cfg = Cfg(); ni.cfg.stopOnItemMenu = false; ni.NewGame(0);
	ni.OnMenu(Core::kMenuItem);
	Check(ni.Running(), "bStopOnItemMenu=0: an item menu does not end it");

	// the 1.2.1 regression: the quick-loot window opening beside the player while
	// the race menu is still up must not put it to sleep
	Core::Machine lm; lm.cfg = Cfg(); lm.NewGame(0);
	Step(lm, In(true, true, false));	// race menu: paused, no pass
	lm.OnMenu(Core::kMenuLoot);
	Check(!lm.Dormant(), "a loot window before any pass with control is ignored");
	Step(lm, In(true, false, true), 0, &s);
	lm.OnMenu(Core::kMenuLoot);
	Check(lm.Dormant(), "after a pass with control the loot window puts it to sleep");
	Step(lm, In(true, false, true, (const void *)0x5000), 0, &s);
	Check(!lm.Dormant() && s, "and a teleport wakes it again");

	Core::Machine nl; nl.cfg = Cfg(); nl.cfg.dormantOnLootMenu = false; nl.NewGame(0);
	Step(nl, In()); nl.OnMenu(Core::kMenuLoot);
	Check(!nl.Dormant(), "bDormantOnLootMenu=0: nothing happens");

	// saves
	Core::Machine sv; sv.cfg = Cfg(); sv.NewGame(0);
	sv.PostLoadGame();
	Check(sv.Finished(), "loading a save ends the session");
	Core::Machine idle; idle.cfg = Cfg();
	idle.PostLoadGame(); idle.OnMenu(Core::kMenuItem);
	Check(!idle.Running(), "with no session, a load or a menu starts nothing");

	// the ceiling, on the wall clock, even while paused
	Core::Machine cap; cap.cfg = Cfg(); cap.NewGame(5000);
	Check(!cap.BeforeStrip(In(true, true, true, (const void *)1, 0, 0, 0, 5000 + 19 * 60000)) && !cap.Finished(), "19 minutes: still running");
	cap.BeforeStrip(In(true, true, true, (const void *)1, 0, 0, 0, 5000 + 20 * 60000 + 1));
	Check(cap.Finished(), "past 20 minutes it stops, even while a menu is open");
	Core::Machine wrap; wrap.cfg = Cfg(); wrap.NewGame(0xFFFFF000u);
	wrap.BeforeStrip(In(true, false, true, (const void *)1, 0, 0, 0, 0x00000800u));
	Check(!wrap.Finished(), "the tick counter wrapping around is not 49 days");
	Core::Machine nearWrap; nearWrap.cfg = Cfg(); nearWrap.NewGame(0xFFF00000u);
	nearWrap.BeforeStrip(In(true, false, true, (const void *)1, 0, 0, 0, 0xFFF00000u + 1000u));
	Check(!nearWrap.Finished(), "a start just below the wrap point is not a finished session a second later");

	// another new game replaces the session
	Core::Machine ng; ng.cfg = Cfg(); ng.NewGame(0);
	for(int i = 0; i < 180; i++) Step(ng, In());
	ng.OnMenu(Core::kMenuItem);
	ng.NewGame(0);
	Check(ng.Generation() == 2 && ng.Running() && !ng.Dormant() && ng.TotalRemoved() == 0, "a second new game starts clean");
}

static void ResetCalls() { g_removalCount = 0; g_removalWrongSelf = 0; g_unequipCount = 0; }

static void TestEngine()
{
	printf("-- the game side\n");

	// layout cross-check: the offsets this bench uses are the SDK's
	Check((size_t)&((TESForm *)0)->flags == (size_t)kFormFlags, "TESForm::flags offset");
	Check((size_t)&((TESForm *)0)->formType == (size_t)kFormType, "TESForm::formType offset");
	Check((size_t)&((TESObjectARMO *)0)->bipedObject.data.parts == (size_t)kArmoParts, "TESObjectARMO parts offset");
	Check((size_t)&((TESObjectREFR *)0)->baseForm == (size_t)kRefBase, "baseForm offset");
	Check((size_t)&((TESObjectREFR *)0)->pos == (size_t)kRefPos, "pos offset");
	Check((size_t)&((TESObjectREFR *)0)->parentCell == (size_t)kRefCell, "parentCell offset");
	Check((size_t)&((TESObjectREFR *)0)->extraData == (size_t)kRefExtra, "extraData offset");
	Check((size_t)&((TESNPC *)0)->container.entries == (size_t)kNpcContainerEntries, "container entries offset");
	Check((size_t)&((TESNPC *)0)->container.numEntries == (size_t)kNpcContainerCount, "container count offset");

	InstallStubs();

	// --- readiness and inputs
	Core::Inputs in;
	BuildWorld();
	*(SInt32 *)(g_menuManager + 0xC8) = 0;
	*(UInt32 *)(g_controlMap + 0x90) = 0x401;
	*(void **)(g_player + kRefCell) = (void *)0x3000;
	*(float *)(g_player + kRefPos) = 1; *(float *)(g_player + kRefPos + 4) = 2; *(float *)(g_player + kRefPos + 8) = 3;
	Check(Engine::ReadInputs(in) && in.have3D && !in.paused && in.movementEnabled && in.cell == (void *)0x3000
		  && in.x == 1 && in.y == 2 && in.z == 3, "inputs are read");
	*(SInt32 *)(g_menuManager + 0xC8) = 2;
	Engine::ReadInputs(in);
	Check(in.paused, "a pause count above zero is paused");
	*(SInt32 *)(g_menuManager + 0xC8) = 0;
	*(UInt32 *)(g_controlMap + 0x90) = 0x400;		// jumping only
	Check(!Engine::MovementEnabled(), "jumping alone is not movement");
	*(UInt32 *)(g_controlMap + 0x90) = 0x1;
	Check(Engine::MovementEnabled(), "bit 0 is movement");
	g_hasNode = false;
	Engine::ReadInputs(in);
	Check(!in.have3D, "no 3D: not ready");
	g_hasNode = true;
	FakeGame::WritePointer(0x01B2E8E4, NULL);
	Check(Engine::ReadInputs(in) && !in.have3D, "no player yet: not ready, no fault");
	FakeGame::WritePointer(0x01B2E8E4, g_player);
	FakeGame::WritePointer(0x012E7458, NULL);
	Check(!Engine::MovementEnabled(), "no control map: not enabled, no fault");
	FakeGame::WritePointer(0x012E7458, g_controlMap);

	// --- stripping with the default settings
	Core::Config c = Cfg();
	int removed = 0;
	BuildWorld();
	Check(Engine::StripOnce(c, removed), "the pass completes");
	Check(removed == 4, "4 entries removed: worn armor, the stack, the base-only armor, the ring (got %d)", removed);
	Check(g_removalCount == 4, "4 RemoveItem calls (got %d)", g_removalCount);
	Check(g_removalWrongSelf == 0, "every call came with the player as this");

	bool sawWorn = false, sawStack = false, sawBase = false, sawRing = false, sawOther = false, allOk = true;
	for(int i = 0; i < g_removalCount; i++)
	{
		const Removal & r = g_removals[i];
		if(r.form == &g_armorWorn)  { sawWorn = true;  allOk &= r.count == 1; }
		else if(r.form == &g_armorStack) { sawStack = true; allOk &= r.count == 3; }
		else if(r.form == &g_baseOnly)   { sawBase = true;  allOk &= r.count == 1; }
		else if(r.form == &g_ring)       { sawRing = true;  allOk &= r.count == 1; }
		else sawOther = true;
		allOk &= (r.reason == 4 && r.extra == NULL && r.moveTo == NULL);
	}
	Check(sawWorn && sawStack && sawBase && sawRing, "worn, stacked (2 + 1 in the base container), base-only and jewelry are all removed");
	Check(!sawOther, "the sword, the quest items and the empty entry are not touched");
	Check(allOk, "count is the whole stack, reason 4, no extra list, nowhere to move it");
	Check(g_unequipCount == 1 && g_unequips[0].form == &g_questFlag && g_unequips[0].extra == &g_lWorn
		  && g_unequips[0].count == 1 && g_unequips[0].manager == g_equipManager,
		  "the worn quest armor is unequipped once, with its worn list, through the equip manager");

	// a second pass finds nothing left
	ResetCalls();
	Check(Engine::StripOnce(c, removed) && removed == 0 && g_removalCount == 0, "a second pass removes nothing");

	// --- settings reach the engine
	BuildWorld(); ResetCalls(); c = Cfg(); c.keepJewelry = true;
	Engine::StripOnce(c, removed);
	bool ringGone = false;
	for(int i = 0; i < g_removalCount; i++) if(g_removals[i].form == &g_ring) ringGone = true;
	Check(!ringGone && removed == 3, "bKeepJewelry=1: the ring stays (removed %d)", removed);

	BuildWorld(); ResetCalls(); c = Cfg(); c.unequipQuestArmor = false;
	Engine::StripOnce(c, removed);
	Check(g_unequipCount == 0, "bUnequipQuestArmor=0: nothing is unequipped");

	// the player's AIProcess-style chain: no extra data at all
	BuildWorld(); ResetCalls();
	*(void **)(g_player + kRefExtra) = NULL;
	Check(Engine::StripOnce(Cfg(), removed) && removed == 2 && g_removalCount == 2,
		  "no changes list: only what sits in the base container (two armors), without a fault");

	// a freed entry in the middle of the list must not be read after a removal
	BuildWorld(); ResetCalls(); g_poisonOnRemove = true;
	Check(Engine::StripOnce(Cfg(), removed) && removed == 4 && Engine::FaultCount() == 0, "removing while the list is being freed does not fault");

	// an item the game refuses to remove, still worn afterwards: it is taken off instead
	BuildWorld(); ResetCalls(); g_refuseForm = &g_armorWorn;
	Check(Engine::StripOnce(Cfg(), removed) && g_removalCount == 4, "the refused item was asked for");
	{
		bool offWorn = false;
		for(int i = 0; i < g_unequipCount; i++) if(g_unequips[i].form == &g_armorWorn) offWorn = true;
		Check(offWorn && g_unequipCount == 2, "an entry that stays worn after the removal is unequipped (got %d unequips)", g_unequipCount);
	}
	g_refuseForm = NULL;
	BuildWorld(); ResetCalls();
	Check(Engine::StripOnce(Cfg(), removed) && g_unequipCount == 1, "when everything goes, the fallback unequips nothing more");

	// the diagnostic pass (log on) changes nothing about what is removed, and survives the freed list too
	Engine::SetVerbose(true);
	BuildWorld(); ResetCalls();
	Check(Engine::StripOnce(Cfg(), removed) && removed == 4 && g_removalCount == 4 && Engine::FaultCount() == 0, "verbose pass removes the same and does not fault");
	BuildWorld(); ResetCalls(); g_poisonOnRemove = true;
	Check(Engine::StripOnce(Cfg(), removed) && removed == 4 && Engine::FaultCount() == 0, "verbose pass with a list freed under it does not fault");
	Engine::SetVerbose(false);

	// --- the startup check, against the real bytes of the game
	BuildWorld();
	RestorePristine();
	FakeGame::WritePointer(0x010D2174, (const void *)0x006B9480);
	Check(Verify::Run().ok, "pristine game: the startup check passes");
	// another plugin in front of the vtable slot and a jump over a function: still fine
	{
		const Signatures::Site * unequip = NULL;
		for(unsigned i = 0; i < Signatures::kSiteCount; i++) if(Signatures::kSites[i].address == 0x006EE560) unequip = &Signatures::kSites[i];
		Check(unequip != NULL, "the unequip function is in the signature table");
		FakeGame::WriteStub(0x006EE560, (const void *)StubUnequip);
		FakeGame::WritePointer(0x010D2174, (const void *)StubRemoveItem);
		Verify::Result r = Verify::Run();
		Check(r.ok && r.codeHooked >= 1, "a jump over a function and a taken vtable slot are normal");
		Check(Engine::Verify(), "the slot check accepts a slot another plugin took");
	}
	// both code sites scribbled: a different game
	{
		FakeGame::EnsurePage(0x006B9480, 16);
		memset((void *)0x006B9480, 0x90, 16);
		memset((void *)0x006EE560, 0x90, 16);
		Verify::Result r = Verify::Run();
		Check(!r.ok, "a wholesale mismatch is refused");
	}
}

static void TestFaultGuard()
{
	printf("-- faults\n");
	InstallStubs();	// the previous test scribbled the unequip function
	BuildWorld(); ResetCalls();
	const unsigned before = Engine::FaultCount();

	// an entry whose type points at unmapped, aligned memory
	g_entries[0].type = (void *)0x00000104;
	int removed = 7;
	bool ok = Engine::StripOnce(Cfg(), removed);
	Check(!ok && removed == 0, "an unreadable entry is caught, not crashed on");
	Check(Engine::FaultCount() == before + 1, "and counted");

	// a second and a third: then it switches itself off
	BuildWorld();
	g_entries[0].type = (void *)0x00000104;
	Engine::StripOnce(Cfg(), removed);
	BuildWorld();
	g_entries[0].type = (void *)0x00000104;
	Engine::StripOnce(Cfg(), removed);
	Check(Engine::Disabled(), "three faults switch it off");
}

static void WriteIni(const char * text)
{
	char path[MAX_PATH];
	GetModuleFileNameA(NULL, path, MAX_PATH);
	char * slash = strrchr(path, 0x5C); slash[1] = 0;
	strcat_s(path, "Data"); CreateDirectoryA(path, NULL);
	strcat_s(path, "\\SKSE"); CreateDirectoryA(path, NULL);
	strcat_s(path, "\\Plugins"); CreateDirectoryA(path, NULL);
	strcat_s(path, "\\NakedStartLE.ini");
	FILE * f = fopen(path, "wb");
	if(f) { fputs(text, f); fclose(f); }
}

static void TestSettings()
{
	printf("-- settings\n");
	Core::Config c, d = Cfg();
	Settings::Load(c);
	Check(c.settleSeconds == d.settleSeconds && c.maxMinutes == d.maxMinutes && c.stopOnItemMenu == d.stopOnItemMenu,
		  "no INI: the defaults");
	Check(!Settings::LogSwitchedOn(), "no INI: no log");

	// the file that ships
	FILE * shipped = fopen("..\\..\\NakedStartLE.ini", "rb");
	if(!shipped) shipped = fopen("..\\NakedStartLE.ini", "rb");
	Check(shipped != NULL, "the shipped INI is found");
	if(shipped)
	{
		static char text[8192]; size_t n = fread(text, 1, sizeof(text) - 1, shipped); text[n] = 0; fclose(shipped);
		WriteIni(text);
		Settings::Load(c);
		Check(c.settleSeconds == 45 && c.maxMinutes == 20 && c.teleportDistance == 1500 && c.stopOnItemMenu && c.rearmOnTeleport
			  && !c.keepJewelry && c.unequipQuestArmor && c.dormantOnLootMenu, "the shipped INI reads back as the defaults");
		Check(!Settings::LogSwitchedOn(), "the shipped INI keeps the log off");
	}

	WriteIni("[General]\r\nfSettleSeconds = 12,5 ; comma decimals\r\nfMaxMinutes = 9999\r\nbKeepJewelry = true\r\nbStopOnItemMenu = 0\r\n"
			 "fTeleportDistance = banana\r\nbRearmOnTeleport = 0\r\n[Debug]\r\nEnableLog = 1\r\n");
	Settings::Load(c);
	Check(FakeGame::Near(c.settleSeconds, 12.5f, 0.001f), "12,5 reads as 12.5");
	Check(c.maxMinutes == 240.0f, "9999 minutes is clamped");
	Check(c.keepJewelry && !c.stopOnItemMenu && !c.rearmOnTeleport, "booleans");
	Check(c.teleportDistance == 1500.0f, "text in a number leaves the default");
	Check(Settings::LogSwitchedOn(), "EnableLog = 1 switches the log on");

	WriteIni("[Debug]\r\nEnableLog = true\r\n");
	Check(Settings::LogSwitchedOn(), "EnableLog = true switches the log on");
	WriteIni("[Debug]\r\nEnableLog = 0\r\n");
	Check(!Settings::LogSwitchedOn(), "EnableLog = 0 keeps it off");
}

static void RunTests()
{
	TestSettings();
	TestParsing();
	TestDecide();
	TestMachine();
	TestEngine();
	TestFaultGuard();
}

int main()
{
	if(GetEnvironmentVariableA("FAKEGAME_CHILD", NULL, 0))
	{
		char path[MAX_PATH];
		GetTempPathA(sizeof(path), path);
		strcat_s(path, "nakedstart_bench.log");
		gLog.Open(path);
	}
	return FakeGame::Run(BuildFakeGame, RunTests);
}
