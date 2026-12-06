// NakedStart LE - the part that decides, and needs no game to run.
//
// Everything here is plain C++: no SKSE header, no Windows call. The bench in
// tests\ links this very file against a pretend game, so the rules below are
// the ones that ship.
//
// Port of NakedStart 1.2.1 by Deeme (GPL-3.0-or-later) to Skyrim Legendary Edition.
#pragma once

namespace Core
{
	struct Config
	{
		float settleSeconds;     // seconds in control with nothing to remove before it sleeps
		float maxMinutes;        // absolute ceiling for one start session
		float teleportDistance;  // position jump that counts as a teleport inside one cell
		bool  stopOnItemMenu;    // an item menu ends the session for good
		bool  dormantOnLootMenu; // a quick-loot window puts it to sleep (a teleport wakes it)
		bool  rearmOnTeleport;   // teleport or cell change wakes it again
		bool  keepJewelry;       // rings, amulets and circlets stay
		bool  unequipQuestArmor; // a quest item is taken off but never removed
	};

	void Defaults(Config & c);
	// The one place a value is made safe. The INI read and anything that sets a
	// field go through it, so a bad value cannot survive either way (FATAL F5).
	void Clamp(Config & c);

	// Decimals are read on the digits, never through the process locale (F5).
	// Accepts "45", "0.5", "0,5", "-3", and ignores a trailing "; comment".
	bool ParseFloat(const char * text, float & out);
	// 1, true (any case). Anything else is false.
	bool ParseBool(const char * text);

	enum MenuKind { kMenuOther = 0, kMenuItem, kMenuLoot };
	MenuKind ClassifyMenu(const char * name);

	enum Action { kKeep = 0, kRemove, kUnequipOnly };
	struct ItemView
	{
		bool isJewelry;
		bool isQuest;
		bool isWorn;
		int  count;
	};
	Action Decide(const ItemView & item, const Config & cfg);

	struct Inputs
	{
		bool         have3D;           // the player has a loaded 3D
		bool         paused;           // a menu that pauses the game is open
		bool         movementEnabled;  // the player has control of movement
		const void * cell;
		float        x, y, z;
		unsigned     nowMs;
	};

	typedef void (*LogFn)(const char * line);

	// The session. One instance, touched only on the game's thread.
	class Machine
	{
	public:
		Machine();

		Config cfg;
		LogFn  log;

		void NewGame(unsigned nowMs);
		void PostLoadGame();
		void OnMenu(MenuKind kind);

		// Called once per tick. True means: remove the clothes now, then call
		// AfterStrip with what happened.
		bool BeforeStrip(const Inputs & in);
		void AfterStrip(int removed, bool movementEnabled);

		bool Running() const   { return m_running; }
		bool Finished() const  { return m_finished; }
		bool Dormant() const   { return m_dormant; }
		int  Generation() const { return m_gen; }
		int  TotalRemoved() const { return m_total; }

	private:
		void Finish(const char * why);
		void Say(const char * fmt, ...);

		int          m_gen;
		bool         m_finished, m_running, m_dormant, m_haveAnchor, m_controlSeen;
		int          m_settle, m_total;
		const void * m_lastCell;
		float        m_lx, m_ly, m_lz;
		unsigned     m_startMs;
	};
}
