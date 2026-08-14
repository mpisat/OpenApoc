# OpenApoc Issues

Verified against commit `b137e12967aa83bfc0edd8889ed39818b2d36de9` on 2026-08-13.

## 1. Real-time combat move orders are lost after a temporary obstruction

**Status:** Fixed on `masterfork`. The requested destination is no longer replaced by a partial
path endpoint. A move blocked by a moving unit now retries the original destination for a bounded
period before giving up. The complete test suite passes; the one-tile tactical integration test
described below is still desirable for broader movement coverage.

**Difficulty:** Medium. The fix is conceptually small, but it affects battle mission state and needs an integration test to avoid introducing movement loops or unreachable-destination regressions.

### Symptom

In real-time combat, a unit following a move order may stop permanently when another unit temporarily blocks its path. Moving the blocker away does not make the original unit resume toward its requested destination.

Before the investigation log was overwritten, 16 occurrences of the following runtime sequence were captured:

```text
closest path ends at origin
GotoLocation finished
No next unit mission, going idle
```

The original log is no longer available to re-query; this sequence is retained here as previously captured investigation evidence.

### Root cause

The initial route ignores moving units. When the moving unit encounters an occupied tile, it asks a compatible friendly unit to give way. `BattleUnit::requestGiveWay()` silently rejects the request whenever the blocker is busy, while the requester still consumes an attempt and snoozes.

After the attempts expire, `BattleUnitMission::advanceAlongPath()` clears the planned path, marks moving units as obstacles, and queues `RestartNextMission`. The restarted `GotoLocation` then recalculates a closest path:

- If that path ends at the unit's current position, the mission is cancelled and removed.
- If a partial path exists, `setPathTo()` overwrites `targetLocation` with the partial path's endpoint.

In both cases, the original player-requested destination can be lost. There is no surviving mission or retry watchdog to resume it after the obstruction clears. A non-hostile unit with a different owner can reach the restart branch immediately because the give-way attempt is restricted to identical owners.

Relevant code:

- `game/state/battle/battleunitmission.cpp`: `setPathTo()`, especially the closest-path cancellation and `targetLocation` assignment.
- `game/state/battle/battleunitmission.cpp`: `advanceAlongPath()`, especially the blocker and `RestartNextMission` handling.
- `game/state/battle/battleunit.cpp`: `requestGiveWay()`, which rejects busy blockers without reporting acceptance to the requester.

### Required behavior

A temporary moving obstruction must not erase or replace the final destination requested by the player. Once the obstruction clears, the unit must resume pathfinding toward that original destination. Permanently unreachable destinations must still terminate without an infinite retry loop.

### Proposed fix direction

Keep the requested final destination separate from the endpoint of the currently reachable partial path. Treat a path blocked by a moving unit as a temporary failure with a bounded retry/backoff instead of cancelling the move order or replacing its final target. The retry policy must also define behavior for friendly and non-hostile different-owner blockers.

### Regression test

Add a real-time battle mission integration test with a one-tile choke:

1. Unit A receives a move order to target T.
2. Busy moving unit B temporarily occupies the choke.
3. Advance updates until A enters the blocked/repath branch.
4. Move B aside.
5. Assert that A still has T as its final destination and reaches T within a bounded tick budget.

Cover both a same-owner busy blocker and a non-hostile different-owner blocker. A TileMap-only pathfinding test is insufficient because the bug is caused by mission mutation and mission removal.

## 2. Destroying an empty player base can invalidate occupant iterators and crash

**Status:** Fixed and covered by a regression test on `masterfork`. `Base::die()` now iterates
copies of both occupant sets, and `Vehicle::die()` clears its reciprocal building reference.

**Difficulty:** Easy. This is a local container-invalidation fix plus focused regression tests.

### Symptom

After creating another base, time progression can crash the game. Adding facilities is correlated with the report but is not the crashing code path captured in the crash reports.

Four reports from 2026-08-11 have the same stack:

```text
std::__tree_const_iterator<StateRef<Vehicle>>::operator++()
Base::die(GameState&, bool)
Building::detect(GameState&, ...)
Building::updateDetection(GameState&, ...)
GameState::updateEndOfFiveMinutes(...)
GameState::update(...)
GameState::updateTurbo(...)
CityView::update(...)
```

Crash reports:

- `~/Library/Logs/DiagnosticReports/OpenApoc-2026-08-11-090721.ips`
- `~/Library/Logs/DiagnosticReports/OpenApoc-2026-08-11-090851.ips`
- `~/Library/Logs/DiagnosticReports/OpenApoc-2026-08-11-090907.ips`
- `~/Library/Logs/DiagnosticReports/OpenApoc-2026-08-11-091007.ips`

### Root cause

`Base::die()` directly iterates `building->currentAgents` and `building->currentVehicles`, calling `Agent::die()` and `Vehicle::die()` for each entry. Those functions immediately erase themselves from the same building sets. Erasing the current element invalidates the range-for iterator. The captured crash occurs while incrementing the vehicle-set iterator.

Relevant code:

- `game/state/city/base.cpp`: `Base::die()` iterates the live building occupant sets.
- `game/state/shared/agent.cpp`: `Agent::die()` erases itself from `currentBuilding->currentAgents`.
- `game/state/city/vehicle.cpp`: `Vehicle::die()` erases itself from `currentBuilding->currentVehicles`.
- `game/state/city/building.cpp`: base detection can call `Base::die()` for a detected, unoccupied player base.

The reports prove the detection/destruction path but do not encode the base ID. The failure is consistent with the newly created base described by the player, but that identity is not independently proven by the reports.

Alien detection is advanced by the five-minute game-state update. The configured interval for a real detection attempt is 70, 80, 85, 95, or 110 game minutes depending on difficulty. When aliens are detected in an unoccupied player base, `Building::detect()` calls `Base::die()`. Empty parked vehicles do not make the building occupied, but they do enter the invalidating vehicle loop during destruction.

Facility construction is not the recorded trigger: facility build time is advanced by the end-of-day update, while all four captured crashes came through the five-minute detection update.

### Required behavior

Destroying a base must safely remove every agent and vehicle in its building without iterator invalidation, regardless of whether occupant removal happens immediately inside `die()`.

### Proposed fix direction

Copy `currentAgents` and `currentVehicles` before iterating, then invoke `die()` on the copied references. This matches the existing defensive-copy pattern already used elsewhere when `die()` mutates the source container.

### Regression tests

Extend the existing second-base fixture in `tests/test_lab_assignment.cpp`:

1. Put a vehicle in the second base building, call `Base::die()`, and assert that destruction completes and the vehicle is removed.
2. Repeat with an agent to protect the analogous loop.
3. Add an integration case that makes an empty player base detectable and advances the five-minute update path, ensuring the recorded crash route is exercised.

Run the focused tests under AddressSanitizer in addition to the normal build so iterator and lifetime errors fail deterministically.

## 3. Demolishing a laboratory leaves an orphaned research lab

**Status:** Fixed and covered by a regression test on `masterfork`. The registered lab is erased
before the facility clears its lab reference.

**Difficulty:** Easy. This is an ordering error in one facility-demolition branch plus a focused regression test.

### Symptom

Demolishing a laboratory can leave its lab object behind in `state.research.labs` after the facility no longer references it. This stale object can retain inconsistent research state.

### Root cause

`Base::destroyFacility()` unassigns agents and clears the current project, then executes these operations in the wrong order:

```cpp
facility->lab = "";
state.research.labs.erase(facility->lab.id);
```

Clearing `facility->lab` first discards the real lab ID. The following erase therefore uses the empty ID and does not remove the actual lab entry.

Relevant code:

- `game/state/city/base.cpp`: `Base::destroyFacility()`, in the `if (facility->lab)` branch.

This defect is verified independently but did not cause the four recorded `Base::die()` crashes.

### Required behavior

Demolishing a laboratory must unassign its agents and project, remove the corresponding entry from `state.research.labs`, and then clear the facility's lab reference.

### Proposed fix direction

Erase the lab by its valid ID before clearing `facility->lab`, or save the ID in a local value and erase using that saved value after clearing.

### Regression test

Create a laboratory with a registered lab object, demolish the facility, and assert that:

1. The lab ID is absent from `state.research.labs`.
2. Previously assigned agents have no lab assignment.
3. Any active research project no longer references the demolished lab.

## 4. Kneeling units can be assigned an incompatible running state and stall

**Status:** Fixed and covered by a focused movement-start regression on `masterfork`. A kneeling
runner now requests a standing transition before selecting the running animation; automatic
kneeling remains an idle preference.

**Difficulty:** Medium. The invalid combination is easy to detect, but the fix must coordinate stance transitions, movement startup, and automatic re-kneeling without breaking explicit player stance orders.

### Symptom

The current OpenApoc log contains eight occurrences of:

```text
void OpenApoc::BattleUnit::setMovementState(MovementState):
setMovementState 2 incompatible with current body states 2 to 2
```

The numeric values mean:

- Movement state `2`: `MovementState::Running`.
- Current body state `2`: `BodyState::Kneeling`.
- Target body state `2`: `BodyState::Kneeling`.

This is an attempt to start a running animation while the unit is remaining kneeling. The animation pack has no frame sequence for that combination, so `setMovementState()` logs an error and returns without changing `current_movement_state`.

### Root cause

`OpenApoc.NewFeature.RunAndKneel` defaults to enabled. At battle initialization, player units are assigned both `KneelingMode::Kneeling` and `MovementMode::Running`.

An idle unit consequently kneels. When it later receives a `GotoLocation` mission:

1. The mission preserves the unit's kneeling body state as its target body state.
2. `BattleUnit::getNewGoal()` acquires a destination and marks the unit as not at its goal.
3. `BattleUnit::startMoving()` selects `MovementState::Running` because the movement mode is running and the current body state is not prone. It does not exclude kneeling.
4. `BattleUnit::setMovementState()` finds no running animation for kneeling-to-kneeling, logs the error, and leaves `current_movement_state` as `None`.
5. `BattleUnit::updateMovementNormal()` does not advance toward a non-current goal while the movement state is `None`.

The result is not merely a noisy diagnostic: the unit can retain a move goal while having no active movement state, leaving it stalled.

Relevant code:

- `framework/options.cpp`: `OpenApoc.NewFeature.RunAndKneel` is enabled by default.
- `game/state/battle/battle.cpp`: battle initialization combines kneeling mode with running mode.
- `game/state/battle/battleunitmission.cpp`: `gotoLocation()` preserves the current target body state.
- `game/state/battle/battleunit.cpp`: `startMoving()` selects running while kneeling.
- `game/state/battle/battleunit.cpp`: `setMovementState()` rejects the missing animation and returns.
- `game/state/battle/battleunit.cpp`: `updateMovementNormal()` cannot move a unit whose movement state remains `None`.

### Required behavior

A kneeling unit ordered to run must stand before running, retain the user's automatic-kneel preference, complete the move order, and kneel again after becoming idle. Failure to select a movement animation must not leave an active goal permanently paired with `MovementState::None`.

### Proposed fix direction

Make movement startup request a valid standing or flying posture before starting normal or running movement. Preserve `KneelingMode::Kneeling` as an idle preference rather than using it as the movement mission's required body state. Also make movement-state selection failure recoverable so an acquired goal cannot silently deadlock with movement disabled.

### Regression test

Add a real-time battle-unit integration test:

1. Enable `RunAndKneel` or explicitly assign kneeling mode plus running mode.
2. Let a player unit reach `BodyState::Kneeling` while idle.
3. Give it a reachable `GotoLocation` order.
4. Assert that it transitions to a movement-compatible posture, enters `MovementState::Running`, and reaches the requested target within a bounded tick budget.
5. Assert that it returns to `BodyState::Kneeling` after becoming idle.
6. Assert that the incompatible-state error is not emitted.

## 5. Group move reads past the start of the leader's path when that path is 3 tiles or shorter

**Status:** Fixed on `masterfork`. The reverse-iterator walk is capped at `path.size() - 1`, so it
always references an actual path node. The complete build and test suite pass; a full group-move
battle fixture is still desirable.

**Difficulty:** Easy. One loop bound plus a regression test.

### Symptom

Ordering a multi-unit group to move a short distance can produce a nonsensical formation: units array themselves around the destination using a direction derived from uninitialized memory instead of the leader's approach direction.

There is no error message for this. It is silent, so it does not appear in the log at all.

### Root cause

`Battle::groupMove()` computes the group's approach direction by stepping backwards from the end of the leader's planned path:

```cpp
auto fromIt = leadMission->currentPlannedPath.rbegin();
int fromLimit = std::min(3, (int)leadMission->currentPlannedPath.size());
for (int i = 0; i < fromLimit; i++)
{
    fromIt++;
}
Vec2<int> dir = {clamp(targetLocation.x - fromIt->x, -1, 1),
                 clamp(targetLocation.y - fromIt->y, -1, 1)};
```

When the path has 3 or fewer nodes, `fromLimit` equals the path size, so incrementing `rbegin()` that many times lands exactly on `rend()`. Dereferencing `fromIt` then reads the list's sentinel node, which has no stored value. `currentPlannedPath` is a `std::list<Vec3<int>>`, so this reads adjacent list bookkeeping rather than a tile position.

The resulting garbage `dir` selects the offset table and the rotation:

```cpp
bool diagonal = dir.x != 0 && dir.y != 0;
auto &targetOffsets = diagonal ? targetOffsetsDiagonal : targetOffsetsLinear;
int rotation = diagonal ? rotationDiagonal.at(dir) : rotationLinear.at(dir);
```

`dir` is clamped to the range -1 to 1 on both axes, so `rotationDiagonal.at()` and `rotationLinear.at()` always find a key and never throw. The bad value therefore propagates silently into the formation layout instead of failing loudly.

Path sizes of 1, 2, and 3 all hit this. `setPathTo()` pushes the unit's current position before the route, so a group move to an adjacent tile lands squarely in the affected range.

Relevant code:

- `game/state/tilemap/pathfinding.cpp`: `Battle::groupMove()`, the `fromIt` walk and the `dir` computation that follows it.

### Required behavior

The approach direction must be derived from an actual tile in the leader's path. A path too short to look back three nodes must fall back to the first node of the path, not to the end iterator.

### Proposed fix direction

Bound the walk by the number of steps that actually exist: `std::min(3, size - 1)`. For a single-node path this leaves `fromIt` at the only element, `dir` becomes `{0, 0}`, and the existing `dir.y = -1` fallback already handles that case.

### Regression test

Add a battle test that issues a group move for two or more units to a tile one or two steps away, and assert that every unit receives a `GotoLocation` mission with a destination inside the expected formation footprint. Run it under AddressSanitizer, which flags the invalid read directly.

## 6. Mothership map parts start unsupported and collapse at mission start

**Status:** Fixed and covered by an extracted-tileset regression on `masterfork`. Visual inspection
confirmed `FT_77` is the hanging organic decoration. The extractor now corrects only
`58ufo8` feature 77 to floating, preventing its five intentional unsupported placements from
collapsing at mission start.

**Difficulty:** Medium. The map link-up code is generic, so the fix is either a support-rule extraction correction or an additional link-up rule, and it needs the specific map to verify.

### Symptom

On the UFO Type 8 map, a small number of map parts have no support at battle start and begin collapsing as soon as the mission starts.

`BATTLEMAP_58ufo8` is the eighth UFO battle map, extracted from `xcom3/maps/58ufo8` (`tools/extractors/extractors.cpp`). This is the map the current session's log was captured on, and it is the same mission the issue 4 error was observed in.

The current log reports 158 initially unlinked parts:

```text
135 x  MP BATTLEMAPPART_58ufo8_FT_<n> SBT <n> at {x,y,z} is UNLINKED
 16 x  MP BATTLEMAPPART_58ufo8_GD_<n> SBT <n> at {x,y,z} is UNLINKED
  4 x  MP BATTLEMAPPART_58ufo8_RW_<n> SBT <n> at {x,y,z} is UNLINKED
  3 x  MP BATTLEMAPPART_58ufo8_LW_<n> SBT <n> at {x,y,z} is UNLINKED
```

The recovery pass rescues all but five, which are reported as doomed:

```text
MP BATTLEMAPPART_58ufo8_FT_77 SBT 0 at {65,60,2} is going to fall
MP BATTLEMAPPART_58ufo8_FT_77 SBT 0 at {68,37,2} is going to fall
MP BATTLEMAPPART_58ufo8_FT_77 SBT 0 at {72,35,2} is going to fall
MP BATTLEMAPPART_58ufo8_FT_77 SBT 0 at {74,33,2} is going to fall
MP BATTLEMAPPART_58ufo8_FT_77 SBT 0 at {76,31,2} is going to fall
```

All five are the same feature type, `FT_77`, all on level 2, all with vanilla supported-by id 0.

### Root cause

`Battle::initialMapPartLinkUp()` queues every non-destroyed map part for collapse, then cancels the collapse for any part that can find support. It reports the parts that are still unsupported, runs three progressively looser `attachToSomething()` passes, and reports whatever is left as "going to fall".

Anything still flagged after that keeps a positive `ticksUntilCollapse`. `BattleMapPart::update()` decrements it and calls `collapse()` once it reaches zero, so those five parts start falling within one `TICKS_MULTIPLIER` of the battle starting.

`FT_77` having a vanilla supported-by id of 0 means the extracted rules give it no support source at all, which is why even the loosest link-up pass cannot save it.

Relevant code:

- `game/state/battle/battle.cpp`: `Battle::initialMapPartLinkUp()`, the two reporting loops and the three `attachToSomething()` iterations between them.
- `game/state/battle/battlemappart.cpp`: `BattleMapPart::update()`, which turns a leftover `ticksUntilCollapse` into an actual collapse.
- `game/state/battle/battlemappart.cpp`: `queueCollapse()` / `cancelCollapse()`.

The 158 initial UNLINKED reports are not themselves a defect; they are emitted before the recovery passes run and 153 of them are then rescued. Only the five surviving parts represent broken map state.

### Required behavior

A map that has not been damaged must not have map parts collapsing at mission start.

### Regression test

Load `BATTLEMAP_58ufo8`, run `initialMapPartLinkUp()`, and assert that no map part still has `willCollapse()` set. Generalize the assertion over every battle map that can be generated headlessly so other maps with the same class of defect are caught.

Confirming this visually in game would strengthen the report: start a UFO Type 8 mission and watch level 2 around tiles {65,60} and {76,31} for falling scenery in the first second.

## 7. Non-random sector placement iterates the wrong axis

**Status:** Fixed on `masterfork`. The unused and incorrect axis loops were removed; each
occurrence now makes one deterministic `placeSector()` call.

**Difficulty:** Easy, but the correct fix is to delete the loops rather than repair them.

### Root cause

In `BattleMap::generateMap()`, the non-random generator branch nests three loops to place a sector:

```cpp
for (int x = 0; x <= size.x - secRefs[remaining_sectors[i]]->size.x; x++)
{
    for (int y = 0; y <= size.y - secRefs[remaining_sectors[i]]->size.z; y++)
    {
        for (int z = 0; z <= size.z - secRefs[remaining_sectors[i]]->size.z; z++)
        {
            placed = placeSector(state, sec_map, size, secRefs[remaining_sectors[i]]);
```

Two separate problems:

1. The `y` bound subtracts the sector's `size.z` instead of its `size.y`. If a sector is taller than the map is deep, the loop body never executes and the sector is silently skipped.
2. `placeSector()` takes no position argument. It searches for a free slot itself and is deterministic for a given `sec_map`. The loop variables `x`, `y`, and `z` are never used in the call, so the nesting is a retry counter for an operation that cannot produce a different answer on retry.

Relevant code:

- `game/state/rules/battle/battlemap.cpp`: the non-random branch of `generateMap()`.
- `game/state/rules/battle/battlemap.cpp`: `placeSector()`, whose signature confirms no position parameter.

### Proposed fix direction

Replace the three loops with a single `placeSector()` call and keep the surrounding `while (sec_num_placed < occurrence_max)` loop, which is what actually drives repeated placement.

## 8. Routine tracing is logged at warning level, which buries real errors

**Status:** Fixed on `masterfork`. Routine mission, AI, click, group-move, map-generation-attempt,
and pre-recovery map-link tracing is now debug-level; the repeated take-cover TODO warning was
removed; genuine terminal failures remain warnings.

**Difficulty:** Easy but broad. It touches many call sites.

### Symptom

The log is dominated by warning-level messages that describe normal operation, so genuine problems are hard to find. In the current session's log, warning-level output is almost entirely tracing:

```text
 60 x  Unit BATTLEUNIT_<n> mission "GotoLocation {x,y,z}" starting
 13 x  Click at tile x, y, z
 13 x  Group move order issued to ...
  4 x  Unit ... mission "GotoLocation" finished
  4 x  No next unit mission, going idle
```

The previous session's log, before it was overwritten, was worse: 677 mission-start warnings, 357 snooze-start warnings, 355 snooze-finish warnings, 212 "going idle" warnings, and 108 copies of `Implement take cover (for now proning instead)`.

Two categories deserve separate treatment:

1. **Per-frame tracing at warning level.** Mission start and finish, AI decisions, mouse clicks, and group-move narration are informational. They belong at `LogInfo` or `LogDebug`.
2. **Unimplemented-feature notices in hot paths.** `UnitAIHelper::getTakeCoverMovement()` calls `LogWarning("Implement take cover (for now proning instead)")` every time the AI considers cover, which is once per AI decision per unit. This is a build-time TODO being reported at runtime frequency. Note the substance is real: the AI has no cover behavior and simply goes prone instead.

There is also one misleading line. `Battle::groupMove()` logs the failure text on the success path:

```cpp
if (missionAdded)
{
    log += format("\nUnit could not path to target, trying next one.");
    itUnit++;
}
```

This block runs for every unit that successfully received a mission, including the unit chosen as leader. The preceding block has already logged the success. The iterator advance is correct; only the message is wrong.

Relevant code:

- `game/state/battle/battleunitmission.cpp`: `BattleUnitMission::start()` mission-start tracing.
- `game/state/battle/battleunit.cpp`: `popFinishedMissions()` and `updateAI()` tracing.
- `game/state/battle/ai/unitaihelper.cpp`: `getTakeCoverMovement()`, the per-decision TODO warning.
- `game/state/tilemap/pathfinding.cpp`: `Battle::groupMove()`, the mislabelled success branch.
- `game/state/rules/battle/battlemap.cpp`: `generateMap()` reports "Failed to place mandatory sectors" and "Failed (totally) to generate a map" for the expected small-size attempt that `loadBattle()` always makes first, before retrying at a larger size. These are normal and should not be warnings.

### Required behavior

Warning level should mean something a developer needs to look at. Normal-operation tracing should be demotable without recompiling.

### Proposed fix direction

Demote per-frame tracing to `LogInfo` or `LogDebug`, and hoist the take-cover TODO out of the per-decision path so it fires at most once per battle or is simply removed in favor of a source comment. Fix the `groupMove()` message to match its branch.

## 9. A vehicle sent through a dimension gate can be stranded between dimensions permanently

**Status:** Fixed and partially covered by a focused regression on `masterfork`. Between-dimension
vehicles now update regardless of the viewed city, player orders are rejected during transit, and
non-forced mission clearing preserves `ArriveFromDimensionGate`. The regression proves an order
cannot replace the arrival mission; a full two-city portal traversal fixture remains desirable.

**Difficulty:** Medium. Three separate defects combine here; each fix is small, but they must be done together or the vehicle stays unrecoverable.

### Symptom

Sending a Bio-Trans to the alien dimension left it visible in the owned-vehicle list but not present on any map. Selecting it moved the view to an empty corner of the map. Every move order was rejected and the vehicle could never be recovered.

The current log records the failing order with a stack trace:

```text
I Vehicle mission GotoPortal {92,45,9}: Pathing to {92,45,9}
E VehicleMission::setPathTo: Mission GotoLocation {92,45,9}: Take off before pathfinding!
    OpenApoc::VehicleMission::setPathTo(...)
    OpenApoc::Vehicle::addMission(...)
    OpenApoc::VehicleMission::start(...)
    OpenApoc::Vehicle::addMission(...)
    OpenApoc::Vehicle::setMission(...)
    OpenApoc::CityView::orderMove(...)
    OpenApoc::CityView::handleMouseDown(...)
```

The vehicle's own history ends abruptly:

```text
I Vehicle Biotrans 1 mission "GotoPortal {119,69,8}" finished
I Vehicle Biotrans 1 mission "ArriveFromDimensionGate in 262 ticks" starting
```

There is no further `Biotrans 1` line anywhere in the log, and `Vehicle::leaveDimensionGate()` logs `Leaving dimension gate {0}` at info level, which never appears. The vehicle never arrived.

`{119,69,8}` is a portal in `CITYMAP_HUMAN` and `{92,45,9}` is a portal in `CITYMAP_ALIEN`, both confirmed against the portal lists in `saves/ufo.save`. So the vehicle left the human city correctly and was ordered around while nominally in the alien city.

### Root cause

`Vehicle::enterDimensionGate()` puts the vehicle into a limbo state: it removes the tile object, sets `position` to `{-9001, -9001, -9001}`, and sets `betweenDimensions = true`. The only thing that can bring it back is the `ArriveFromDimensionGate` mission, whose `start()` calls `leaveDimensionGate()` once its timer expires.

Three defects turn that limbo into a permanent one.

**a. The arrival timer only runs while the player is viewing the destination dimension.**

`GameState::update()` updates vehicle missions under a city filter:

```cpp
for (auto &v : this->vehicles)
{
    if (v.second->city == current_city)
    {
        ...
        v.second->update(*this, ticks);
    }
}
```

`VehicleMission::update()` for `ArriveFromDimensionGate` is what decrements `timeToSnooze` and then queues the `RestartNextMission` that re-enters `start()`. `GotoPortal` sets `v.city` to the destination city before queueing the arrival mission, so a vehicle sent to the alien dimension stops updating the moment it enters the gate and does not resume until the player switches dimensions. The nominal delay is one to two seconds of game time, but no game time passes for that vehicle at all.

**b. A vehicle in limbo is listed, selectable, and orderable.**

`CityView`'s owned-vehicle list explicitly exempts between-dimensions vehicles from the dimension filter:

```cpp
const auto vehicleIsFromAnotherDimensionAndMustBeIgnored =
    showCurrentDimensionVehicles && vehicle->city != state->current_city &&
    !vehicle->betweenDimensions;
```

The `!vehicle->betweenDimensions` term means a limbo vehicle is never filtered out, in either dimension. It appears in the list with no map presence.

**c. Ordering it deletes the only mission that can rescue it.**

`Vehicle::setMission()` guards `GotoPortal` and `GotoLocation` against `crashed || sliding || falling || carriedVehicle`, but not against `betweenDimensions`. It then calls `clearMissions()`, which erases everything except in-progress `Land` and `TakeOff` missions. `ArriveFromDimensionGate` is neither, so it is erased.

After that the vehicle has `betweenDimensions == true`, no tile object, position `{-9001, -9001, -9001}`, and no mission that will ever call `leaveDimensionGate()`. Every subsequent order reaches `setPathTo()`, which bails out at `if (!vehicleTile)` with the `Take off before pathfinding!` error seen in the log. The vehicle is unrecoverable for the rest of the save.

The "outside of map" appearance comes from selection: `CityView` calls `setScreenCenterTile(vehicle->position)`, and `TileView::setScreenCenterTile()` clamps to `{0, 0, 0}`. City scenery starts at tile 20 on both x and y, so the view lands on empty ground beyond the built-up area. The vehicle itself is not drawn at all, having no tile object.

Relevant code:

- `game/state/city/vehicle.cpp`: `enterDimensionGate()` and `leaveDimensionGate()`.
- `game/state/city/vehiclemission.cpp`: `GotoPortal` port-out in `VehicleMission::update()`, which sets `v.city` and queues the arrival mission.
- `game/state/city/vehiclemission.cpp`: `ArriveFromDimensionGate` in `VehicleMission::update()` and in `VehicleMission::start()`.
- `game/state/gamestate.cpp`: the `v.second->city == current_city` vehicle update filter.
- `game/ui/tileview/cityview.cpp`: the owned-vehicle list filter and `orderMove()`.
- `game/state/city/vehicle.cpp`: `setMission()` and `clearMissions()`.
- `game/state/city/vehiclemission.cpp`: `setPathTo()`, the `Take off before pathfinding!` guard.

### Required behavior

A vehicle that enters a dimension gate must always arrive. Its arrival must not depend on which dimension the player happens to be viewing, and no player action taken while it is in transit may prevent it from arriving.

### Proposed fix direction

Fix all three:

1. Advance `ArriveFromDimensionGate` regardless of which city is current. Either exempt between-dimensions vehicles from the `city == current_city` filter in `GameState::update()`, or drive the arrival from a timer that runs independently of the city view.
2. Reject orders for a vehicle whose `betweenDimensions` is set. Add it to the guard list in `setMission()` alongside `crashed`, `sliding`, and `falling`.
3. Protect the mission itself. Give `ArriveFromDimensionGate` the same exemption in `clearMissions()` that `Land` and `TakeOff` already have, so that even a mis-routed order cannot strand the vehicle.

Item 2 alone would leave the vehicle frozen until the player visits the other dimension. Item 1 alone would leave a narrow window where an order still strands it. Item 3 is the backstop.

Whether limbo vehicles should stay in the owned-vehicle list is a separate design question. Keeping them visible is reasonable, since the player needs to know where their craft is, but the list entry should be non-orderable and should not recenter the view on `{-9001, -9001, -9001}`.

### Regression test

1. Put a player vehicle with a dimension shifter in the human city, give it a `GotoPortal` mission, and run it to completion.
2. Advance the game state with `current_city` still set to the human city for longer than the arrival delay.
3. Assert that the vehicle has arrived: `betweenDimensions` is false, it has a tile object, and its position is a valid tile in the alien city.
4. Repeat, and this time issue a `gotoPortal` order while the vehicle is still between dimensions. Assert the order is rejected and that the vehicle still arrives.

## 10. Cross-city vehicle attack missions permanently disable maximum game speed

**Status:** Fixed and covered by a focused regression on `masterfork`.

### Symptom

After a UFO interception and tactical mission, maximum game speed remains unavailable even when
there is no visible combat in the current city.

### Root cause

`VehicleMission::isFinishedInternal()` kept an `AttackVehicle` mission alive after its target moved
to another city. `GameState::canTurbo()` treats every active vehicle attack mission in the current
city as combat, so the stale mission permanently blocked turbo speed. The affected save contained
five police attack missions targeting a living alien craft in the alien dimension.

### Fix and regression

An attack mission now finishes when its target's city differs from the attacker's city, matching
the existing cross-city handling for follow missions. The regression
`test_attack_vehicle_finishes_when_target_changes_city` covers this state transition. A headless
replay of `saves/1.save` reduced the stale cross-city attacks from five to zero after one update and
changed `canTurbo()` from false to true.

## 11. Upper-level mothership battles can become severely CPU-bound

**Status:** Reported but not yet reproduced or profiled. Awaiting a tactical save captured while
the slowdown is active. Do not optimize this path until a profile identifies the bottleneck.

### Symptom

Large Alien Dimension mothership or UFO battles run extremely slowly while viewing/selecting an
agent around the dense upper levels. Moving to an agent elsewhere, especially on simpler or lower
terrain, restores normal speed without ending or otherwise changing the battle.

### Verified code behavior

- Real-time mode does not calculate the turn-based movement path preview, so that preview is not a
  credible explanation for this report.
- Unit selection does not directly request a tactical line-of-sight refresh.
- Isometric rendering in `BattleTileView::render()` traverses every Z-level from ground level up to
  the displayed level, then every map render layer and every in-view X/Y tile on each level.
- `BattleView::zoomAt()` changes the displayed Z-level to the selected location's Z coordinate plus
  one. Moving the view from an upper-level agent to a lower-level agent can therefore substantially
  reduce rendering work even though the battle simulation is unchanged.
- Active tactical battles are serialized as `GameState::current_battle`. The saved battle includes
  `battleViewZLevel`, `battleViewScreenCenter`, and `battleViewSelectedUnits`, so a save made during
  the slowdown should preserve the state needed for replay.

These facts make upper-level rendering the leading hypothesis, but they do not prove it. The
bottleneck could still be battle simulation, visibility, AI, or another subsystem correlated with
that location.

### Required reproduction artifact

During the slowdown, pause the tactical battle and create a manual save before selecting or moving
the view to the faster agent. Preserve that `.save` file. On load, first confirm that the same
selected unit, camera position, Z-level, and slowdown return. Then compare profiles before and after
switching to the known fast agent.

### Profiling and acceptance criteria

Profile frame time with the same loaded state and divide it between `BattleView::update()` /
`GameState::update()` and `BattleTileView::render()`. A fix is acceptable only if it materially
reduces frame time in the original saved scenario without changing visibility, rendered geometry,
unit behavior, or simulation results.

## Fork verification

The implementation is in `/Users/muratpisat/Developer/OpenApoc-fork` on branch `masterfork`.
On 2026-08-14:

- The complete `OpenApoc` build succeeded.
- `ctest --test-dir build --output-on-failure` passed all 11 tests.
- New focused regressions cover base occupant destruction, laboratory demolition,
  dimension-gate arrival mission protection, UFO8 `FT_77` metadata, and kneeling-runner startup.
- `git diff --check` reported no whitespace errors.

The fixes are committed to the fork's `masterfork` branch.

## Investigation artifact note

While running the existing `test_lab_assignment` executable during diagnosis, the OpenApoc logger unexpectedly truncated and replaced `~/Library/Application Support/OpenApoc/log.txt` with test output despite configuration read/save being disabled. Immediately afterward, the resulting log was 526,025 bytes; subsequent gameplay has added new output to it. Source files, save games, and the macOS `.ips` crash reports were not affected. Recovering the text that existed before truncation requires Time Machine or another backup.
