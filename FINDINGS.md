# NakedStart LE - what was read out of TESV.exe 1.9.32.0.8

Port of NakedStart 1.2.1 (Deeme, GPL-3.0-or-later). 1.0.1 was reported working in game by a tester (Optional Quick Start start). Not measured by me.
The same rows are in CommonLibLE (`commonlible\data\addresses.csv`, `EVIDENCE.md` section
"NakedStart LE - 2026-12-06").

| Need | LE fact | Evidence |
|---|---|---|
| Player singleton | `[0x01B2E8E4]` | SKSE LE SDK `g_thePlayer`; `cmp esi,[0x01B2E8E4]` at 0x006B94E3 |
| Remove armor | PlayerCharacter vtable 0x010D201C slot 0x56 -> 0x006B9480, `ret 0x20` (8 stack args) | `le_vtable_slot.py`, ret at 0x006B956E |
| Removal reason | 4, no extra list, no destination | RemoveAllItems worker 0x00481120: `(-(flag != 0) & 0xFFFFFFFD) + 4` |
| Unequip a worn quest piece | `EquipManager::UnequipItem` 0x006EE560, ret 0x28; manager `[0x012E5FAC]` | SKSE's own Papyrus `Actor.UnequipItem` uses the same arguments |
| Quest item | form flags bit 22 (0x00400000), or extra type 0x88 | 0x004D5620 for a reference; applied to an inventory entry by inference |
| Game paused | `[MenuManager+0xC8] > 0`, MenuManager `[0x012E3548]` | counter add/dec 0x00A5D13F..0x00A5D162, test 0x00A5D6C8 |
| Movement control | `[ControlMap+0x90] & 1`, ControlMap `[0x012E7458]` | `Game.DisablePlayerControls` body 0x008F2FF0: abMovement -> 0x401 |
| Player 3D loaded | `GetNiNode()` vtable slot 0x70 non-null | `Is3DLoaded` Papyrus 0x00902950 (CommonLibLE row) |
| Menu events | `MenuManager::MenuOpenCloseEventDispatcher` | SKSE LE SDK; names InventoryMenu, ContainerMenu, BarterMenu, GiftMenu, LootMenu |

## Decisions that differ from the Special Edition build

- Silent by default: no log unless `[Debug] EnableLog = 1`.
- The timer thread only posts a tick; every read and write of the game happens in the SKSE task queue on the thread
  that loaded the plugin (the queue is also pumped by the loading thread, F24).
- The menu watcher is added at `kMessage_NewGame`, not at `kMessage_DataLoaded`, which does not arrive on the game thread.
- Decimal numbers are read on the digits, with a dot or a comma (F5); every value goes through one clamp.
- One fault guard around every entry into the game; three faults switch the plugin off.

## Found with a tester's log (1.0.1)

- Ticks do arrive on the thread that loaded the plugin (same id in the log); a few arrive on the loading thread and are skipped.
- Slot 0x56 removed 7 of 8 armor entries in the first pass. One entry stayed after the call, twice. Cause not identified
  (probably an item of the player's base container). 1.0.1 takes such a piece off if it is still worn.

## Not verified

- Which entry stays after RemoveItem, and why.
- Start mods other than Optional Quick Start.
- The entry-level quest rule (inferred from the reference-level test).
- Interaction with mods that re-add items every tick.
