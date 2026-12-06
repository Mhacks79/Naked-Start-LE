#include "Core.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

namespace Core
{
	void Defaults(Config & c)
	{
		c.settleSeconds     = 45.0f;
		c.maxMinutes        = 20.0f;
		c.teleportDistance  = 1500.0f;
		c.stopOnItemMenu    = true;
		c.dormantOnLootMenu = true;
		c.rearmOnTeleport   = true;
		c.keepJewelry       = false;
		c.unequipQuestArmor = true;
	}

	static float Limit(float v, float lo, float hi, float fallback)
	{
		if(!(v == v)) return fallback;		// NaN
		if(v < lo) return lo;
		if(v > hi) return hi;
		return v;
	}

	void Clamp(Config & c)
	{
		c.settleSeconds    = Limit(c.settleSeconds,    1.0f, 600.0f,  45.0f);
		c.maxMinutes       = Limit(c.maxMinutes,       1.0f, 240.0f,  20.0f);
		c.teleportDistance = Limit(c.teleportDistance, 50.0f, 100000.0f, 1500.0f);
	}

	bool ParseFloat(const char * text, float & out)
	{
		if(!text) return false;
		while(*text == ' ' || *text == '\t') text++;

		bool negative = false;
		if(*text == '-') { negative = true; text++; }
		else if(*text == '+') text++;

		double whole = 0.0, fraction = 0.0, scale = 1.0;
		int digits = 0;
		while(*text >= '0' && *text <= '9') { whole = whole * 10.0 + (*text - '0'); text++; digits++; }
		if(*text == '.' || *text == ',')
		{
			text++;
			while(*text >= '0' && *text <= '9')
			{
				scale /= 10.0;
				fraction += (*text - '0') * scale;
				text++; digits++;
			}
		}
		if(digits == 0) return false;

		while(*text == ' ' || *text == '\t') text++;
		if(*text != 0 && *text != ';' && *text != '#' && *text != '\r' && *text != '\n') return false;

		double v = whole + fraction;
		out = (float)(negative ? -v : v);
		return true;
	}

	bool ParseBool(const char * text)
	{
		if(!text) return false;
		while(*text == ' ' || *text == '\t') text++;
		if(text[0] == '1' && (text[1] == 0 || text[1] == ' ' || text[1] == ';' || text[1] == '\t')) return true;
		return _strnicmp(text, "true", 4) == 0 && (text[4] == 0 || text[4] == ' ' || text[4] == ';' || text[4] == '\t');
	}

	static const char * const kItemMenus[4] = { "InventoryMenu", "ContainerMenu", "BarterMenu", "GiftMenu" };

	MenuKind ClassifyMenu(const char * name)
	{
		if(!name) return kMenuOther;
		for(int i = 0; i < 4; i++)
			if(_stricmp(name, kItemMenus[i]) == 0) return kMenuItem;
		if(_stricmp(name, "LootMenu") == 0) return kMenuLoot;
		return kMenuOther;
	}

	Action Decide(const ItemView & item, const Config & cfg)
	{
		if(item.count <= 0) return kKeep;
		if(cfg.keepJewelry && item.isJewelry) return kKeep;
		// A quest item must stay in the inventory (removing it would break the
		// quest), but it comes off so the character is bare all the same.
		if(item.isQuest) return (cfg.unequipQuestArmor && item.isWorn) ? kUnequipOnly : kKeep;
		return kRemove;
	}

	Machine::Machine()
		: log(0), m_gen(0), m_finished(true), m_running(false), m_dormant(false), m_haveAnchor(false),
		  m_controlSeen(false), m_settle(0), m_total(0), m_lastCell(0), m_lx(0), m_ly(0), m_lz(0), m_startMs(0)
	{
		Defaults(cfg);
	}

	void Machine::Say(const char * fmt, ...)
	{
		if(!log) return;
		char line[256];
		va_list args; va_start(args, fmt);
		vsnprintf(line, sizeof(line), fmt, args);
		va_end(args);
		line[sizeof(line) - 1] = 0;
		log(line);
	}

	void Machine::NewGame(unsigned nowMs)
	{
		m_gen++;
		m_finished = false; m_running = true;
		m_settle = 0; m_dormant = false; m_haveAnchor = false; m_lastCell = 0;
		m_total = 0; m_controlSeen = false; m_startMs = nowMs;
		Say("new game: window armed (generation %d)", m_gen);
	}

	void Machine::Finish(const char * why)
	{
		if(m_finished) return;
		m_finished = true; m_running = false;
		Say("finished (%s), %d pieces removed in all", why, m_total);
	}

	void Machine::PostLoadGame()
	{
		// Loading a save ends any start session still pending: this only acts in
		// a new game, never on a character who is already dressed.
		if(m_running) Finish("save loaded");
	}

	void Machine::OnMenu(MenuKind kind)
	{
		if(!m_running) return;
		if(kind == kMenuItem && cfg.stopOnItemMenu)
		{
			Finish("the player opened an item menu");
		}
		else if(kind == kMenuLoot && cfg.dormantOnLootMenu)
		{
			// A quick-loot window picks items up without opening the container
			// menu. Only sleep: a teleport afterwards wakes it again. And not
			// before one pass was made with the player in control - the window
			// can open beside the player while the race menu is still up.
			if(!m_controlSeen)
				Say("loot menu ignored: no pass with the player in control yet");
			else if(!m_dormant)
			{
				m_dormant = true; m_settle = 0;
				Say("asleep: loot menu opened");
			}
		}
	}

	bool Machine::BeforeStrip(const Inputs & in)
	{
		if(m_finished) return false;

		// Absolute ceiling, counted on the wall clock from the new game.
		const unsigned capMs = (unsigned)(cfg.maxMinutes * 60000.0f);
		if((unsigned)(in.nowMs - m_startMs) > capMs) { Finish("time ceiling"); return false; }

		// Loading screens, the race menu, a start mod's message box: no time
		// counts at all. That is what lets a long intro leave the window open.
		if(!in.have3D || in.paused) { m_settle = 0; return false; }

		// A teleport or a cell change is the start mod saying "you start HERE".
		// It is also when most of them hand out the gear.
		bool teleported = false;
		if(!m_haveAnchor) m_haveAnchor = true;
		else
		{
			const float dx = in.x - m_lx, dy = in.y - m_ly, dz = in.z - m_lz;
			const float dist = sqrtf(dx * dx + dy * dy + dz * dz);
			if(in.cell != m_lastCell || dist > cfg.teleportDistance) teleported = true;
		}
		m_lastCell = in.cell; m_lx = in.x; m_ly = in.y; m_lz = in.z;

		if(teleported && cfg.rearmOnTeleport)
		{
			if(m_dormant) Say("woken: teleport or new cell");
			m_dormant = false; m_settle = 0;
		}

		return !m_dormant;
	}

	void Machine::AfterStrip(int removed, bool movementEnabled)
	{
		if(m_finished) return;
		if(movementEnabled) m_controlSeen = true;
		if(removed > 0)
		{
			m_total += removed; m_settle = 0;
			Say("removed %d pieces (total %d)", removed, m_total);
			return;
		}
		// Quiet only counts while the player really has control, so the Helgen
		// cart, a fade or a start mod's cutscene do not use the window up.
		if(!movementEnabled) { m_settle = 0; return; }

		int needed = (int)(cfg.settleSeconds * 1000.0f / 250.0f);
		if(needed < 1) needed = 1;
		if(++m_settle >= needed)
		{
			m_dormant = true; m_settle = 0;
			Say("asleep after %.0f s in control (a teleport wakes it)", cfg.settleSeconds);
		}
	}
}
