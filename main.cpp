// NakedStart LE
//
// Skyrim Legendary Edition port of NakedStart 1.2.1 by Deeme (GPL-3.0-or-later).
// Every new game starts naked: all armor, clothing and jewelry is taken off and
// removed from the inventory, whatever alternate start or start mod hands it out.
//
// Not a translation of the Special Edition build: its library, addresses and
// structures do not exist here. The decisions are the original's (Core.cpp); the
// game side was read out of TESV.exe 1.9.32.0.8 (Engine.cpp, FINDINGS.md).

#include "skse/PluginAPI.h"
#include "skse/skse_version.h"
#include "skse/GameEvents.h"
#include "skse/GameMenus.h"
#include "skse/GameThreads.h"

#include "Core.h"
#include "Engine.h"
#include "Settings.h"
#include "Verify.h"

#include <shlobj.h>
#include <windows.h>

#define PLUGIN_VERSION_STRING	"1.0.1"
#define PLUGIN_NAME				"NakedStartLE"
#define PLUGIN_LOG_FILE			"\\My Games\\Skyrim\\SKSE\\NakedStartLE.log"

IDebugLog		gLog;
PluginHandle	g_pluginHandle = kPluginHandle_Invalid;

namespace
{
	SKSEMessagingInterface *	g_messaging = NULL;
	SKSETaskInterface *			g_tasks = NULL;

	Core::Machine	s_machine;
	DWORD			s_mainThread = 0;
	bool			s_off = false;			// the game is not the one the addresses belong to
	bool			s_sinkAdded = false;
	bool			s_threadLogged = false;
	volatile LONG	s_skipped = 0;			// ticks that arrived on another thread
	unsigned		s_lastGate = 0xFFFFFFFFu;

	volatile LONG	s_active = 0;			// read by the timer thread
	volatile LONG	s_generation = 0;
	volatile LONG	s_pending = 0;			// one tick in flight at most

	void Log(const char * line) { _MESSAGE("%s", line); }

	void Sync()
	{
		InterlockedExchange(&s_active, s_machine.Running() ? 1 : 0);
	}

	void Tick()
	{
		// The task queue is also pumped by the loading thread. Everything below
		// belongs to the game's thread (FATAL F3), so anywhere else it waits.
		if(GetCurrentThreadId() != s_mainThread)
		{
			const LONG n = InterlockedIncrement(&s_skipped);
			if(n == 1 || n % 200 == 0)
				_MESSAGE("tick left alone on thread %u (the game loaded this plugin on %u), %d so far", GetCurrentThreadId(), s_mainThread, (int)n);
			return;
		}
		if(Engine::Disabled() || !s_machine.Running()) { Sync(); return; }

		if(!s_threadLogged)
		{
			s_threadLogged = true;
			_MESSAGE("first tick on thread %u; the game loaded this plugin on %u - the same one",
					 GetCurrentThreadId(), s_mainThread);
		}

		Core::Inputs in;
		Engine::ReadInputs(in);
		const unsigned gate = (in.have3D ? 1u : 0u) | (in.paused ? 2u : 0u) | (in.movementEnabled ? 4u : 0u);
		if(gate != s_lastGate)
		{
			s_lastGate = gate;
			_MESSAGE("player: 3D loaded %d, game paused %d, movement control %d, cell %p", in.have3D, in.paused, in.movementEnabled, in.cell);
		}
		if(s_machine.BeforeStrip(in))
		{
			int removed = 0;
			Engine::StripOnce(s_machine.cfg, removed);
			s_machine.AfterStrip(removed, Engine::MovementEnabled());
		}
		Sync();
	}

	class TickTask : public TaskDelegate
	{
	public:
		virtual void Run() { Tick(); InterlockedExchange(&s_pending, 0); }
		virtual void Dispose() { }		// static: nothing to free
	};
	TickTask s_task;

	// Only times. It never touches the game: it posts one tick every quarter
	// second to the game's own task queue and retires itself when the session ends
	// or another new game replaces it.
	DWORD WINAPI Timer(LPVOID param)
	{
		const LONG generation = (LONG)(size_t)param;
		for(;;)
		{
			Sleep(250);
			if(s_generation != generation || !s_active || Engine::Disabled()) break;
			if(InterlockedCompareExchange(&s_pending, 1, 0) == 0) g_tasks->AddTask(&s_task);
		}
		return 0;
	}

	class MenuSink : public BSTEventSink<MenuOpenCloseEvent>
	{
	public:
		virtual EventResult ReceiveEvent(MenuOpenCloseEvent * evn, EventDispatcher<MenuOpenCloseEvent> *)
		{
			if(evn && evn->opening && !Engine::Disabled())
			{
				s_machine.OnMenu(Core::ClassifyMenu(evn->menuName.data));
				Sync();
			}
			return kEvent_Continue;
		}
	};
	MenuSink s_sink;

	void OnMessage(SKSEMessagingInterface::Message * message)
	{
		if(s_off) return;

		switch(message->type)
		{
			case SKSEMessagingInterface::kMessage_DataLoaded:
			{
				Settings::Load(s_machine.cfg);
				if(!Verify::Run().ok || !Engine::Verify())
				{
					s_off = true;
					_ERROR("ABORTING: the game does not match what this plugin was built for - nothing was changed");
				}
				else
				{
					Engine::SetVerbose(Settings::LogSwitchedOn());
					_MESSAGE("settings: settle %.0f s, ceiling %.0f min, teleport %.0f, itemMenuStops %d, lootMenuSleeps %d, rearm %d, keepJewelry %d, questUnequip %d",
							 s_machine.cfg.settleSeconds, s_machine.cfg.maxMinutes, s_machine.cfg.teleportDistance,
							 s_machine.cfg.stopOnItemMenu, s_machine.cfg.dormantOnLootMenu, s_machine.cfg.rearmOnTeleport,
							 s_machine.cfg.keepJewelry, s_machine.cfg.unequipQuestArmor);
				}
				break;
			}

			case SKSEMessagingInterface::kMessage_NewGame:
			{
				// The menu watcher goes in here, on the game's thread, not at
				// DataLoaded (which arrives on another one).
				if(!s_sinkAdded)
				{
					MenuManager * mm = MenuManager::GetSingleton();
					if(mm)
					{
						mm->MenuOpenCloseEventDispatcher()->AddEventSink(&s_sink);
						s_sinkAdded = true;
					}
				}
				s_machine.NewGame(GetTickCount());
				const LONG generation = InterlockedIncrement(&s_generation);
				Sync();
				HANDLE h = CreateThread(NULL, 0, Timer, (LPVOID)(size_t)generation, 0, NULL);
				if(h) { CloseHandle(h); _MESSAGE("new game message received on thread %u, timer started", GetCurrentThreadId()); }
				else _ERROR("could not start the timer thread");
				break;
			}

			case SKSEMessagingInterface::kMessage_PostLoadGame:
				s_machine.PostLoadGame();
				Sync();
				break;

			default:
				break;
		}
	}
}

extern "C"
{

bool SKSEPlugin_Query(const SKSEInterface * skse, PluginInfo * info)
{
	// Silent by default: no log file, not even an empty one, unless
	// Data\SKSE\Plugins\NakedStartLE.ini says [Debug] EnableLog=1.
	if(Settings::LogSwitchedOn())
		gLog.OpenRelative(CSIDL_MYDOCUMENTS, PLUGIN_LOG_FILE);

	_MESSAGE("NakedStart LE " PLUGIN_VERSION_STRING " (built " __DATE__ " " __TIME__ ")");

	info->infoVersion	= PluginInfo::kInfoVersion;
	info->name			= PLUGIN_NAME;
	info->version		= 1;

	g_pluginHandle = skse->GetPluginHandle();

	if(skse->isEditor)
	{
		_MESSAGE("ABORTING: loaded in the editor");
		return false;
	}
	if(skse->runtimeVersion != RUNTIME_VERSION_1_9_32_0)
	{
		_MESSAGE("ABORTING: unsupported runtime %08X, expected 1.9.32.0 (%08X)",
				 skse->runtimeVersion, RUNTIME_VERSION_1_9_32_0);
		return false;
	}
	return true;
}

bool SKSEPlugin_Load(const SKSEInterface * skse)
{
	s_mainThread = GetCurrentThreadId();
	s_machine.log = Log;

	g_messaging = (SKSEMessagingInterface *)skse->QueryInterface(kInterface_Messaging);
	g_tasks = (SKSETaskInterface *)skse->QueryInterface(kInterface_Task);
	if(!g_messaging || !g_tasks || !g_messaging->RegisterListener(g_pluginHandle, "SKSE", OnMessage))
	{
		_MESSAGE("ABORTING: the messaging or the task interface is not available");
		return false;
	}
	return true;
}

};
