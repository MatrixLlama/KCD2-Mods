# Theatrical AutoDice: reverse-engineering notes (WHGame.dll build 15693)

Static analysis only; nothing below has been observed in a running game yet. Addresses are RVAs.

## Input actions -> handlers (C_Dice constructor 0x2E7EC5C registers them, action map "dice_interaction")
| action | handler | what it does |
|---|---|---|
| dice_hold | 0x2E8FA84 | if `vtbl[47]` (input state `+0x498 == 5`): die under the cursor (`+0x4F0` index) -> its C_DieModel (`+0x48`) -> `HoldDie(model, die+0x28 id, !(die+0x40))` 0x2E97F64 |
| dice_score | 0x2E91B3C | gate, then model `0x2E9848C`: state `CanScore` (vtbl[18]) then `Score` (vtbl[19]) = set held dice aside and throw the rest; then UI refresh 0x2E92D20 |
| dice_pass | 0x2E919E0 | gate, then state `Pass(delegate = model+0x18, false)` (vtbl[22]); UI refresh |
| dice_badge_use | 0x2E8F86C | not used by the mod |
| dice_exit_badge_effect | 0x2E90388 | not used |

`HoldDie` 0x2E97F64 = `state(model+0x108)->vtbl[12](model+0x18, id, hold)`; the player-turn state queues a
hold command through the delegate (0x2E764B8 -> delegate vtbl[19]). The mod calls 0x2E97F64 directly with
the die id instead of moving the cursor: same function, same command, no cursor needed.

## Objects
- **C_Dice** (minigame, RTTI `.?AVC_Dice@playermodule@wh@@`, vtable 0x3F72098). vtbl[14] 0x2E9272C =
  per-frame update (same slot as C_Sharpening's). `+0x498` input state (5 = player may act; vtbl[47]),
  `+0x4A0` C_DiceGameModel* (getter 0x2E8B054 creates it lazily: the mod only reads the field),
  `+0x4B0 + 16*i` per-player visual objects (dice entities at `+0xF0`), `+0x4F0` hovered die index.
  vtbl[46] 0x2E91AD0 = give up (uses model `+0x20`, so player 0 is the human).
- **C_DiceGameModel** (vtable 0x473F178, delegate vtable at `+0x18` 0x473F368).
  `+0x20`/`+0x30` shared_ptr<C_DiceGamePlayerModel> player 0 (Henry) / 1 (from Lua `Dice.SetScore`
  0x2ECF8C8), `+0x50 + 0x40*i` per-player combination tables, `+0x100` target score (cvar
  `wh_pl_DiceTargetScore`, clamped to 100000; ctor 0x2E7F41C), `+0x108` current state (shared_ptr).
  Delegate vtbl[10] 0x2E947F4 = score the dice with held == flag: `(delegate, flag, int* score, bool, bool)
  -> bool all-scoring` (CanScore calls it with `(true, &s, 0, 0)`).
- **States** (I_DiceGameModelState, layout from libKCD2): `+0x18` = the player model the state is for.
  vtbl[4] returns it. PlayerTurn (vtable 0x3F711E0) is the state in which a player picks dice.
  Others: Initial, PlayerChange, CheckPassiveBadge, Rolling, Holding, Scoring, Bust, Passing, Ending, End,
  CheckBustBadge, BadgeDiceSelecting, ChangingDieValue, ExtraRolling, ReRolling, Null.
- **C_DiceGamePlayerModel** (vtable 0x473F198, ctor 0x2E7F608): `+0x18` points this turn (0x2E8B508 adds a
  selection to it), `+0x30` banked total (setter 0x2E95554), `+0x50` model, `+0x58` player index,
  dice: small-vector header at `+0xD0` with begin `+0xD8`, end `+0xE0` (shared_ptr<C_DieModel>, 16 bytes);
  a second one at `+0x160` (begin `+0x168`) - role not confirmed (dice set aside?).
- **C_DieModel** (vtable 0x473F160, ctor 0x2E7F76C, alloc 0xC8 incl. 0x10 control block):
  `+0x28` id, `+0x40` held, `+0x58` face 0..5, `+0x88` float side weights[6] (ctor sets 1.0),
  `+0xA0` first side value: 6 = joker face (devil's head die; item SideValues "6 1 2 3 4 5").
  Collect 0x2E89FF4 builds `{face, side0 == 6}` pairs from the dice with held == flag.

## Scoring (0x2E8DC9C builds each player's table; matcher 0x2E94138 is greedy over that table)
single 1 = 100, single 5 = 50, 1-5 = 500, 2-6 = 750, 1-6 = 1500, three of a kind 1 = 1000 / n = n*100,
each extra die doubles. One extra combination depends on a badge (global 0x55EDDDC). Joker matching is
in 0x2E86078. Badges can change per-player tables; the mod reads the game's own score of the held set
(delegate vtbl[10]) before acting and logs any difference from its own count.

## Die state (+0x40), learned from the round-1 test (2026-10-14)
`+0x40` is a state byte, not a bool: 0 = free on the table, 1 = held this throw, 2 = set aside on an earlier
throw of this turn. All six dice stay in the `+0xD8` vector for the whole turn. The scorer (collect 0x2E89FF4
with flag 1) counts only state 1; the visual-dice loop 0x2E8BE7C and 0x2E99004 skip state 2. `dice_hold`
calls HoldDie with `state != 1`, so "clicking" a locked die asks to hold it again; the game ignores it.
v0.1.0 read any non-zero state as held: it planned with locked dice ([1# 1 3 3 2 1] planned 1000, the game
scored 200) and tried to release a locked 5 until it gave up. v0.1.1 plans only with the dice just thrown
(state 0/1), passes the locked dice to the engine as set aside, never holds or releases a locked die
(src/dice_turn.h), and re-decides pass / throw again with the game's own score when it differs.
The log marks held dice `*` and locked dice `#`.

## Round-1 results for the original assumptions
1. Table vector holds only the dice on the table: **false** (see above; fixed in 0.1.1).
2. PlayerTurn is entered after the dice have landed: **confirmed** (state 0x3F71A00 rolling, then 0x3F711E0).
3. `dice_pass` banks the held selection with the turn points: **confirmed** (turn 100 + held 200 -> total +300).
4. Player 0 is Henry: **confirmed**.

## Best dice (F6; not seen in a running game yet)
Framework global -> CCryAction::GetClientActor (vtbl[64], as AutoMarksman) -> C_Player; soul `+0x668`, its inventory soul
`+0x198`, vtbl[0] = inventory, items vector `+0x08` (as Autobrew). C_Item: class `+0x48`, amount `+0x50`. A die is an item
whose class has the S_DieItemClass vtable (libKCD2): internal name `+0x18`, side weights `+0xC8` (6 floats), side values
`+0xE0` (first = 6: devil's head). Message: `Game.SendInfoText` through CScriptSystem::ExecuteBuffer, as AutoFollow.
The offsets were checked in the game's code (timestamp 0x6A39042B): 0x2E7AF58 copies `+0xC8`/`+0xE0` of the item class into
the die model; the soul getter is `vtbl[132]` = `(soul+0x198)->vtbl[0]`; 0xC3C058 copies the items from inventory `+0x08`.

## Picking them in the dice window (1.2.0; addresses for timestamp 0x6A39042B)
| what | where |
|---|---|
| C_Dice opens the window (input state 2 -> 3) | 0x2E82BC0: makes a C_OpenInventoryDiceAction (`C_Dice+0x5A8`) with filter `die.*.*` (+ badges) |
| the action opens it | its vtbl[27] 0x2E785E0: modules 0x93A288 `+0x1C8` = I_UIItemSelection, vtbl[1](parameters), kind 5, listener = action `+0xE8` |
| window | C_UIItemSelection: interface at `+0x58`; from there `+0x10` kind, `+0x58` C_UIItemSelectionInventory (the list) |
| list | `+0x5E8` C_ItemIndexer of the picked items (vector `+0x660`), `+0x688` listener (null when closed), `+0x690`/`+0x6D0` pick / put back callbacks |
| a click on a die | 0x2B7FF6C -> 0x8E7D90(list, vector<C_Item*>*, pick, amount, tell window) |
| pick callback for dice | 0x2E741C0: one item = one die; with six dice chosen the first one is put back |
| listener -> dice game | 0x2E80314 -> add 0x2E73C0C / remove 0x2E84174: item ids in the player's set `C_Dice+0x4B0+16*player`, `+0x60` |
| window confirmed | 0x2E80358 -> 0x2E8228C: state 4, then 0x2E83238 fills the empty places with ordinary dice and sets the weights |

The mod calls 0x8E7D90, like a click, so window and dice game stay in step; it never closes or confirms the window. It acts only if
the window's kind is 5 and its listener belongs to a C_OpenInventoryDiceAction. Everything is checked before the first change.
Offline test: the DLL image mapped in memory, the game's own functions for picking, putting back, the limit of six and the
dice game's set, called by the mod's code; only memory allocation, the item registry and the change log were replaced.
Not covered there: the drawing of the window (Flash).

Engine: 1.0.0 gave every die left the average weights, also for the throws after hot dice. With good dice left and bad
dice set aside it threw again far too often (2 weighted + 4 ordinary: 24% fewer points a turn than possible, 4 Grozav's
+ 2 weighted: 41%). 1.1.0 solves the turn exactly over (set of dice left, turn score). Devil's head alone: 0 points
(player sources agree); if the game asks Henry to choose and only a head could score, the mod tries it once and learns.
