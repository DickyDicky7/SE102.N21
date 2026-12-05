# NESContra — Refactoring Design & Plan

> Status: proposal, revised after two code audits (2026-12-05) · Baseline: `567a7f9` (master) · Scope: `src/`, `NESContra.vcxproj`, `build.ps1`
>
> Goal: a clean, layered, testable code base **without changing how the game plays**.
> Every step lands as a small commit that builds with zero warnings in Debug/Release × x64/x86
> and keeps gameplay parity with the baseline.

---

## 1. Principles

1. **Behaviour first.** Refactoring changes structure, not gameplay. Any intentional behaviour
   change (bug fix, timing change, draw-order change) gets its **own commit**, labelled as such,
   and is never mixed with a structural move.
2. **Safety net before surgery.** Tests and a replay harness come before the risky phases
   (§5, Phase 0). Where a phase can't be covered automatically, it lists a manual parity checklist.
3. **Small, reversible steps.** One concern per commit. The build stays green after every commit.
   No long-lived branch that diverges for weeks.
4. **Dependencies point one way:** `Platform → Engine → Game`. The engine never includes game headers.
5. **Ownership is explicit.** `std::unique_ptr` owns; raw pointers and references observe; handles
   refer across lifetimes.
6. **Logic is independent of rendering and of wall-clock time.** A logic tick must produce the
   same result whether or not a frame is drawn and however long the frame took.

---

## 2. Current state — diagnosis

~26 k lines in 177 `.cpp` + 82 `.h` files. The recent bug-fix rounds left the game working
(see the audit of `6768a0f..567a7f9`), but the structure makes every change expensive and risky.
The main problems, most important first:

### 2.1 Game logic depends on rendering
- Animation frames advance inside `HasAnimations::SetAnimation`, which is only called from `Render`.
  25 classes set their hitbox from the current frame in `Render`
  (`_w = GetCurrentFrameW()`), including `Scene` and both terrain types.
- One-shot states (deaths, explosions, appear/open animations) end by polling `GetCurrentFrame()`
  in `Update`, so **the logic waits on frames being drawn**.
- `main.cpp` has to *pause the whole game* while the window is occluded because of this, and
  newly spawned entities have a 0×0 hitbox until their first draw.

### 2.2 Game timers run on the wall clock
- `GetTickCount64()` drives gameplay timers in 15 files (21 call sites, not counting comments):
  firing rates, boss phases, hiding intervals, the `HasWeapons::Fire` throttle, animation frame
  delays and scene transitions.
- The fixed 60 Hz timestep in `main.cpp` therefore governs movement but **not** cadence. Catch-up
  steps, pauses and stalls desync the two. Replays and unit tests can't be deterministic.

### 2.3 Manual memory management everywhere
- About 366 `new`/`Destroy(...)` sites. Every entity keeps three raw state pointers
  (`_state`, `_updateState`, `_handleInputState`) and duplicates the defer/apply boilerplate.
- Cross-entity raw pointers (boss head ↔ hands ↔ gate, final boss ↔ guns, `Enemy::_target` → Bill)
  forced special cases: `Stage::RetainDeadEntity`, `Stage2::_deadBossParts`,
  `ShouldRetainWhenDead` and `Stage1::ProcessSpecialEntity`. These are **three overlapping
  mechanisms** for one problem: "who may delete this, and when?"

### 2.4 `Entity` is a god interface
`src/Abstractions/Object/Entity.h` declares about 60 virtual functions:
- type queries (`IsBullet`, `IsBill`, `IsEnemy`, `IsBridge`, `IsRockFly`, …)
- gameplay hooks (`TakeBulletHit`, `IsLethalToTouch`, `OnBillCollision`, `CreateDroppedItem`, …)
- collision callbacks
- a virtual getter and setter for every position, size, motion and direction field

Consequences:
- `Camera` is an `Entity` only to reuse `GetL/GetR/GetB/GetT`. `Scene` and `Letter` derive from
  `Entity` too, without living in the world.
- `BossStage3Hand` overrides `SetX/SetY` and silently moves its joints. This is a trap: any future
  `SetX` during play collapses the arm.
- Each enemy re-implements the same `IsVulnerableToBullet` / `IsLethalToTouch` / `TakeBulletHit` trio.
- `Enemy<T>` is a template instantiated only with `T = Bill`. Besides the enemies, the props
  `Bridge`, `BridgePart`, `Fire`, `RockFall` and `RockFly` also derive from it, for the target pointer,
  and so does the stage 2 boss's `BossStage3Joint`. `RockFall` also uses its `TakeEnemyBulletHit`:
  it is shootable, not only a target holder.

### 2.5 Global state and singletons
- `Sound::GetInstance()` is called from 30 files.
- `main.cpp` keeps `scene`, `input` and `camera` as globals.
- Several pieces of state are process-wide statics:
  - `HasWeapons::_bullets` is the spawn queue for every shooter.
  - `BulletParticleSystem::_particles`
  - `GraphicsDatabase::{sprites,textures,animations}`
  - `Has{Textures,Sprites,Animations}<T>::_hasBeenLoaded`
  - `Terrain<T>::_tileset`
- `GraphicsHelper` is a fully static class (1,607 lines in the `.cpp` alone) that **exposes its
  device, context and swap-chain pointers publicly**.

### 2.6 Monolithic headers and the include setup
- `Common.h` includes the `*Common.h` of **every** game object and defines the `SPRITE_ID`,
  `TEXTURE_ID` and `ANIMATION_ID` variants: 66 enum types across 23 object families (23, 20
  and 23 alternatives). Adding an object means editing
  the engine's central header, and touching any object ID rebuilds nearly everything.
- `Constants.h` is 795 lines: engine, physics, every enemy, scenes and stages in one file.
- Every source folder is on the include path, and headers are included by bare name
  (`#include "Bill.h"`), so nothing shows a file's layer or owner.
- All 21 Bill state classes, plus their `BillState` base, are declared in `Bill.h` (542 lines), and the same pattern repeats in
  `WallTurret.h`, `Bullet.h`, `Soldier.h` and others.

### 2.7 Stage / world orchestration
- `Stage::Update` (`src/Stages/Stage.cpp`) is one long function that does all of the following:
  - inserts bullets
  - queries the camera
  - updates entities
  - classifies dead and out-of-bounds entities
  - spawns explosions and item drops
  - runs the stage hooks
  - updates effects
  - refits the tree
  - moves the camera and walls
  - checks stage completion
- The rest of a tick lives in `main.cpp` (`main.cpp:247-276`): input capture,
  `Scene::HandleInput`, `Scene::Update` (which runs `Stage::Update`), then
  `Stage::CheckResolveClearCollision`, then the stage camera's `Capture`, which moves the camera
  state after Bill and sets the view matrix. Collision therefore runs **after** the same tick's
  death handling, effects, camera and wall moves, and completion check.
- Entities, and the background and foreground terrain tiles, live in three
  `std::unordered_map<Entity*, QuadTreeNode*>` result sets. **Update, render and collision order,
  and terrain draw order, therefore depend on pointer hashing.** Draw order and tie-breaking can change
  from run to run, and the map values (`QuadTreeNode*`) are never used. The boundary walls live in
  an `unordered_map<std::string, Entity*>`: its order is deterministic but implementation-defined,
  and wall collision follows it.
- `QuadTreeNode` is not a quadtree any more. It is a single node wrapping a `Space::TLAS`, with
  unused `nodes[4]`, `BoundingBox` and `Retrieve` overloads. `QuadTreeNode::Update(root, result)`
  ignores its map argument and refits the whole TLAS.
- `Stage1` and `Stage2` duplicate the boundary-wall setup. `LoadEntities` is a long
  `if (name == "...")` chain in each stage.

### 2.8 Collision response is scattered
- `CollidableEntity` is a mixin with a back-pointer (`_self`) and four resolve callbacks.
- Terrain responses (walls, water, step height, bridges) are copied between `Bill` and `Soldier`
  (for example the step-height check is written out twice in `Bill.cpp` and twice in
  `Soldier.cpp`, against `Constants::Bill::MAX_STEP_HEIGHT` and
  `Constants::Enemies::Soldier::MAX_STEP_HEIGHT`: two constants with the same value).
- `Bill::DynamicResolveOnCollision` is a long switch that mixes terrain, items, obstacles and hazards.
- Composite entities expose their parts through `ForEachCollisionEntity`: the stage 2 boss hand's
  joints are owned by the hand, are not in the tree, and reach collision only through it
  (`Stage.cpp`, `BLAS.cpp`).

### 2.9 Combinatorial state classes
- Bill has 21 states. Most of them are combinations of three things:
  - **posture:** stand, run, lie down, jump, swim
  - **aim:** forward, up, diagonal up, diagonal down
  - **shooting:** yes or no
- `WallTurret` has 15 states, 12 of which are the same "aim at angle N" state with a different angle.

### 2.10 Dead code
These are unused in the current tree (verified with `git grep`):
- `CollidableState`
- `TestingEntity`
- `Space::QueryResult` (`SpatialPartitioning.h/.cpp`)
- `BoundingBox` and the `QuadTreeNode::Retrieve(Entity*, rx, ry, map&)` and
  `Retrieve(BoundingBox, map&)` overloads
- `Enemy::_hp`, `GetHP`, `SetHP`
- `QuadTreeNode::nodes[4]` and `IsSmallestNode`
- all six `QuadTreeNode::Contain`/`Intersect` overloads (`Entity*`, `Camera*`, `BoundingBox`)
- the forward declaration of `WallTurretRight180State` in `WallTurret.h`, which is never defined.
  (The same list of forward declarations leaves out `WallTurretRight150State`, which is defined;
  that is harmless.)

There is also a misspelt filename: `BossState3GateOpenState.cpp`.

The `QuadTreeNode::Retrieve(..., std::vector<Entity*>&)` overloads are unused too, but they are
**kept**: Phase 4 needs a camera query into a vector. They go with `QuadTreeNode` in Phase 6.

---

## 3. Target architecture

### 3.1 Layers

```
┌──────────────────────────────────────────────────────────────┐
│ Game      entities, states, stages, flow screens, UI, tuning │
├──────────────────────────────────────────────────────────────┤
│ Engine    core (handles, FSM, clock), math, spatial, physics,│
│           graphics (renderer, sprite batch, assets), audio API│
├──────────────────────────────────────────────────────────────┤
│ Platform  Win32 window, DirectInput, DirectSound, D3D11, QPC │
└──────────────────────────────────────────────────────────────┘
        dependencies point downwards only
```

### 3.2 Directory layout

```
src/
  main.cpp                         ~40 lines: create Platform, Engine, Game; run loop
  Platform/
    Window.h/.cpp                  Win32 window, DPI, resource-dir discovery
    Clock.h/.cpp                   QPC wrapper
    DirectInputDevice.h/.cpp       implements Engine::IInput
    DirectSoundDevice.h/.cpp       implements Engine::IAudio
  Engine/
    Core/        Types.h (Direction, Rgba…), Assert.h, Handle.h, StateMachine.h,
                 FixedTimestep.h, GameTime.h (tick counter + TickTimer)
    Math/        Vector.h (former DX11Math), Motion.h, Aabb.h, Sweep.h/.cpp
    Spatial/     Bvh, Blas, Tlas, SpatialIndex.h/.cpp
    Physics/     Body.h (position/velocity/accel), Contact.h, CollisionWorld.h/.cpp
    Graphics/    Renderer (device+swapchain), SpriteBatch, PostProcess, DebugDraw,
                 TextureLoader (WIC), AssetRegistry, Animator.h/.cpp, Shaders/*.hlsl
    Audio/       IAudio.h, SoundId.h
    Input/       IInput.h, InputSnapshot.h
  Game/
    Config/      per-domain tuning headers (BillTuning.h, SoldierTuning.h, …)
    World/       World.h/.cpp, EntityRegistry, EntityFactory, StageDefinition,
                 Stage.h/.cpp, DeathSystem, SpawnQueue
    Entities/
      Entity.h/.cpp                slim base (see §3.4)
      Capabilities.h               IDamageable, IHazard, ISurface, ICollectible…
      Bill/  Bill.h/.cpp, BillStates/…, BillAnimations.cpp
      Projectiles/  Bullet…, Weapons/ (R, M, S, L, F, enemy, boss patterns)
      Enemies/  Soldier/, RifleMan/, Cannon/, WallTurret/, Falcon/, AirCraft/,
                ScubaSoldier/, Bosses/Stage1/, Bosses/Stage2/
      Props/    Bridge/, RockFall/, RockFly/, Fire/, Item/
      Effects/  Explosion/, BulletParticles/
      Terrain/  TerrainBlock, TerrainTile
    Camera/      GameCamera.h/.cpp (+ states); not an Entity
    Flow/        GameFlow (former Scene) + screens: Start, Loading, Playing,
                 GameOver, Ending, Credit
    UI/          Letter, Text, Hud
third_party/   tileson/, doctest/
tests/         unit + replay tests (separate vcxproj)
```

- **Includes:** a single include root `src/`, with paths spelled out
  (`#include "Game/Entities/Bill/Bill.h"`). This removes the long `GameIncludeDirs` list.
- **Namespaces:** `platform::`, `engine::`, `game::`. This is optional, but it makes layer
  violations show up as compile errors.

### 3.3 Core building blocks

**`StateMachine<Owner, State>`** replaces the three raw pointers and `DeferState`/`ApplyDeferredState`/`ChangeState`:

```cpp
template <class Owner, class State>
class StateMachine {
public:
    void Start(std::unique_ptr<State> s);              // Enter() once
    void RequestFromUpdate(std::unique_ptr<State> s);  // deferred; newest wins
    void RequestFromInput(std::unique_ptr<State> s);   // deferred; newest wins
    void ChangeNow(std::unique_ptr<State> s);          // collision-time transitions
    void Apply(Owner& o);                              // end of Update: update request, then input request
    State& Current();
private:
    std::unique_ptr<State> _current, _pendingUpdate, _pendingInput;
};
```

- `State::Update` returns `std::unique_ptr<State>`, or `nullptr` for no change.
- The ordering contract documented in `State.h` is kept as is: apply the update request first,
  then the input request, and collision-time changes are final.
- `ChangeNow` and `Apply` keep the details of today's `ChangeState`/`ApplyDeferredState`: the old
  state's `Exit` runs before the new state's `Enter`, a transition to the current state is ignored,
  and a pending slot is cleared before `Enter` runs, so a request made from `Enter` survives.
- `Enter` is called **exactly once** per state. The "re-enter every tick to fire" pattern in
  `Cannon` and `WallTurret` moves to a `Tick()` method, so guards like `_hasReset` disappear.
  `BossStage3Hand` also calls `Enter` by hand on its first update, after placing its joints; that
  becomes an explicit initialisation step. `Bill`'s constructor enters `BillBeginState` by hand;
  that becomes `Start`.

**`GameTime` / `TickTimer`.** `GameTime::Now()` returns the logic tick counter. `TickTimer`
holds durations in ticks; constants are converted once from milliseconds:
`constexpr Ticks FromMs(int ms)`. All `GetTickCount64()` uses in game code move to this.
Only `Platform/Clock` reads real time.

**`Handle<T>`** (id + generation) comes from `EntityRegistry`. Cross-entity references use it:
boss parts, final boss → guns, enemy → target. A dead or destroyed target resolves to `nullptr`
instead of dangling. That removes `RetainDeadEntity`, `_deadBossParts` and the "retained" special
cases.

### 3.4 Entities

```cpp
class Entity {
public:
    EntityKind Kind() const;          // enum: Bill, Bullet, Enemy, Terrain, Prop, Effect
    Body&       body();               // position, size, velocity, acceleration, facing (non-virtual)
    Lifecycle  life() const;          // Alive, Dying, Dead
    virtual void HandleInput(const InputSnapshot&);   // default no-op
    virtual void Update(GameContext&) = 0;            // logic; animation advances after collision
    virtual void Draw(RenderContext&) const = 0;      // pure presentation, const
    virtual void OnDeath(World&) {}                   // explosion, drops, sounds
    // capability lookup (no RTTI, no 20 IsX() virtuals)
    virtual IDamageable* AsDamageable() { return nullptr; }
    virtual IHazard*     AsHazard()     { return nullptr; }
    virtual ISurface*    AsSurface()    { return nullptr; }
    virtual ICollider*   AsCollider()   { return nullptr; }
};
```

- **Getters and setters become non-virtual** on `Body`. Composite entities (the stage 2 boss
  hand) move their parts explicitly in `Update`; they don't hook `SetX`.
- **`Damageable` holds the shared rules:** hit points, invulnerability while
  hidden/closed/dead, and armed/unarmed (final boss). Enemies configure it instead of copying the
  `TakeBulletHit` trio.
- **`Animator`** is a member, not a CRTP base. It is advanced by the logic tick (not by `Render`) and exposes
  `CurrentFrame()`, `FrameSize()` and `Finished()`. The hitbox comes from data (`FrameSize()` or a
  fixed size per state), not from what was last drawn.
  - The logic tells it which animation to play. Today every state picks its animation inside
    `Render` (`bill.SetAnimation(BILL_ANIMATION_ID::NORMAL, …)`). States name it in logic instead,
    through `State::AnimationId()` or `animator.Play(id)` in `Enter`/`Update`, and `Draw` only
    reads the animator.
  - It reads time through a single clock source. In Phase 3 that source still wraps
    `GetTickCount64`; Phase 4 points it at `GameTime`.
  - `Finished()` keeps today's rule: a one-shot animation is finished **once its last frame becomes
    current**, not after the last frame has been shown for its duration. That is what
    `GetCurrentFrame() + 1 >= frames.size()` tests today.
  - It keeps today's frame bookkeeping. The frame index and frame timer are shared by every
    animation an entity plays: switching animation does not reset them, and an index past the end
    of the new animation wraps to 0. After `ResetAnimationFrame` (index -1), the next advance shows
    frame 0 and restarts the timer.
  - It keeps today's advance rule: a frame advances once `now - last > duration`, at most one frame
    per call, and `last` is then set to `now`, not advanced by the duration. Today `now` is read at
    render time from `GetTickCount64` (about 15.6 ms resolution), so a frame lasts its duration
    rounded up to the next drawn frame. Advanced by the 60 Hz tick, it lasts its duration rounded
    up to the next tick.
  - It advances **after collision**, as its own step at the end of the tick. Today a tick runs
    Update (states poll the frame), then collision, then Render (the frame advances and the hitbox
    is resized). So collision uses the previous frame's size, and one-shot states react one tick
    after their last frame becomes current. Advancing inside `Update` would shift both by a tick.
- `Enemy<Bill>` becomes a plain `Targeting` member holding a `Handle<Bill>` target and the
  angle/distance helpers. Enemies use it, and so do the props that need the target (`Bridge`,
  `BridgePart`, `Fire`, `RockFall`, `RockFly`).

### 3.5 World and stage pipeline

`World::Step()` runs fixed, named phases, in **today's order** (`Stage::Update`, then the rest of
the tick body in `main.cpp`, §2.7). Each phase is a small function or system:

| # | Phase | Replaces |
|---|-------|----------|
| 1 | `Respawn`: revive Bill if he is parked; refit if he was | `SetRevivalPoint` + the refit special case |
| 2 | `FlushSpawns`: bullets queued last tick enter the registry; those the camera can't see are destroyed | static `HasWeapons::_bullets` |
| 3 | `GatherActive`: camera query → **`std::vector<Entity*>` sorted by spawn id** | `unordered_map<Entity*, QuadTreeNode*>` |
| 4 | `Update`: active entities, in a stable order (dead ones skipped unless Bill or retained) | first loop of `Stage::Update` |
| 5 | `ResolveDeaths`: `OnDeath` (explosion, sound, item drop), removal, destruction (handles invalidate) | dead-entity loop (the `GetEnemyType()` switch that picks the explosion and sound, `CreateDeathExplosion`, `CreateBulletExplosion`, `CreateDroppedItem`), `ProcessSpecialEntity/Bullet/Explosion`, `RetainDeadEntity`, out-of-view bullet removal |
| 6 | `UpdateEffects` | effect loop |
| 7 | `Refit`: spatial index refit and camera re-query | `QuadTreeNode::Update` + `Retrieve` |
| 8 | `StageCamera` + boundary walls, then `StageRules::CheckComplete` | `TranslateCamera/Walls`, `CheckIfHasDone` |
| 9 | `UpdateParticles` | `BulletParticleSystem::Update` |
| 10 | `Collide`: broadphase, sweep, response dispatch | `CheckResolveClearCollision` (called from `main.cpp`) |
| 11 | `FollowCamera`: camera state follows Bill; view matrix | camera `Capture` in `main.cpp` |
| 12 | `AdvanceAnimations`: animators step, hitbox sizes follow | `SetAnimation` + `_w = GetCurrentFrameW()` in `Render` |

- Collision runs late: a kill made by collision is resolved in the **next** tick's
  `ResolveDeaths`, and collision sees the walls placed earlier in the same tick. Moving `Collide`
  before `ResolveDeaths` (so kills resolve in the same tick) is a behaviour change. If it is
  wanted, do it as its own commit in Phase 4, before the goldens are recorded, not in Phase 6.

- **`StageDefinition` is data:** map path, terrain tileset type, camera mode (horizontal or
  vertical), wall offsets, music track and completion rule.
- **`Stage1` / `Stage2` shrink** to a definition plus a small `StageRules` class for the boss
  and completion logic.
- **`EntityFactory`** is a `name → factory` table registered per entity type. It replaces the
  `LoadEntities` if/else chains, and resource preloading becomes part of each registration.
- **`SpatialIndex`** wraps the TLAS directly (`Insert/Remove/Move/Query(Aabb, out vector&)`).
  `QuadTreeNode` is removed.

### 3.6 Collision

- `Sweep.h` holds the pure swept-AABB maths: today's `AABBSweep{,X,Y}` with the
  `1bb33c5`/`0df5488` semantics kept exactly. It is a free function, so it is unit-testable.
- `CollisionWorld` produces `Contact{a, b, sweep}` records. Responses are dispatched by
  capability:
  - **`GroundMover`** is a component shared by Bill and Soldier. It owns surface tracking,
    step-height limits, falling off edges, landing on walkable surfaces and drowning.
  - `IHazard` → `Bill::Kill()`; `ICollectible` → `Bill::Collect()`; `IPushable` → push-out;
    `IDamageable` ← bullet.
- **Composite entities** keep today's part expansion (`ForEachCollisionEntity`), either as a
  capability (`ICompositeCollider`) or by registering the parts in the `EntityRegistry`.
- The `_self` back-pointer and the four Static/Dynamic resolve callbacks go away.

### 3.7 Rendering, assets, audio

**`Renderer` is an instance owned by `Engine`.** `GraphicsHelper` splits into:
- `Renderer`: device, swap chain, resize, present, device-lost handling
- `SpriteBatch`: instancing ring buffer, texture-change breaks, pipeline cache
- `PostProcess`: cbuffer, LUT, the time and phase wrapping added in `567a7f9`
- `DebugDraw`
- `TextureLoader` (WIC)

No device pointers are public.

**`AssetRegistry`** uses interned IDs: `SpriteId`, `AnimationId` and `TextureId` are 32-bit
handles from `registry.Intern("bill/run")`. This replaces the three `std::variant`s over 66 enums and
removes the game enums from engine headers.
- Each entity type has a `RegisterAssets(AssetRegistry&)` function, called once by the loading
  screen. This replaces the `Has{Textures,Sprites,Animations}<T>` CRTP and its static
  `_hasBeenLoaded` flags, as well as `Stage::PreloadResources<T>()`, which builds throwaway
  instances.
- **Optional later step:** move the sprite rectangles and frame timings from C++ into JSON next to
  the textures. tileson already brings a JSON parser.

**`IAudio` is passed in through `GameContext`.** Gameplay code emits `SoundId`s; Platform plays them.

### 3.8 Game flow

- **`Scene` becomes `GameFlow`.** It owns the current `World`, the lives and score (`Session`)
  and a `StateMachine` of screens.
- **`Bill` no longer holds an `int*` into `Scene`.** He raises a `PlayerDied` event and
  `Session` decrements the life counter.

---

## 4. Conventions (applied as code is touched)

- A `.clang-format` file is committed. Formatting-only commits are kept separate from logic commits.
- **Type names:** `PascalCase`. **Enums:** `enum class` with PascalCase values
  (`TerrainKind::Water`, not `TERRAIN_BLOCK_TYPE::WATER`).
- **Members:** `_camelCase` (already used). Drop the decorative column alignment and the
  `this->` everywhere when a file is rewritten anyway.
- **Ownership:** `unique_ptr` owns; `T&`, `T*` and `Handle<T>` observe. No `Destroy()` in new code.
- **One class per header** for states, or one `XxxStates.h` per entity. No state declarations in
  the entity header.
- **Constants** live next to the code that uses them (`Game/Config/SoldierTuning.h`). Engine
  constants stay in `Engine/`.
- **Names** match the game: the stage 2 boss is `Stage2Boss*`, not `BossStage3*`. Fix the
  `BossState3Gate…` typo.

---

## 5. Plan

Phases are ordered by risk: each one makes the next safer. Phases 1–2 are mechanical.
Phases 3–4 are the only **intentional behaviour changes** and need careful parity checks. Every
phase after them is guarded by the replays from Phase 4.

### Phase 0 — Safety net *(prerequisite, ~1–2 days)*

1. Add `tests/NESContra.Tests.vcxproj` with doctest (header-only, `third_party/doctest`).
   Link the engine sources that have no platform dependencies. Their headers still pull in
   `Common.h` (Windows, D3D11 and DirectInput headers); that compiles fine, as long as the linked
   `.cpp` files make no device calls.
2. Unit tests pinning **current** behaviour:
   - `Motion` integrators
   - `AABB`, `Swept` and `Expand`
   - the swept-AABB cases from the audit: single-axis with the other axis static, interval
     rejection, touching edges and the backoff. First extract the maths of
     `CollidableEntity::AABBSweep{,X,Y}` into free functions on plain boxes and velocities, with a
     result type that holds no `Entity*` (today's `AABBSweepResult` carries `surfaceEntity`; the
     member wrappers fill it in). This is a structural move only; the members call them. Test
     those, so the tests survive Phase 7, which removes the `CollidableEntity` mixin.
   - BVH build, refit and query against brute force
   - the fixed-timestep accumulator, after extracting `FixedTimestep` from `main.cpp`:
     the starting value of 1.5 ticks, snapping, backlog reset to half a tick and the five-tick cap
3. Extract the body of one logic tick from `main.cpp` into `RunLogicTick(...)`: input capture,
   `Scene::HandleInput`, `Scene::Update`, `CheckResolveClearCollision` and the camera `Capture`.
   The game loop calls it; so will the replay harness (Phase 4).
4. Add `.clang-format` (don't reformat yet). Extend `build.ps1` with `-Test` to build and run
   the tests, and `-All` for the four configurations.
5. Write a **manual parity checklist** (keep it in this file, §7) and record a baseline video of
   both stages.

**Exit:** tests pass on the baseline commit; `build.ps1 -All -Test` is green.

### Phase 1 — Hygiene *(no behaviour change, ~2 days)*

1. Delete the dead code listed in §2.10 (keeping the vector `Retrieve` overloads). Rename
   `BossState3GateOpenState.cpp`. In the same commit, update everything that names the deleted
   files: `NESContra.vcxproj` and `.filters` (`CollidableState`, `SpatialPartitioning`,
   `TestingEntity`), `GameIncludeDirs` (`src\Objects\TestingEntity`), and the folder tree in
   `README.md` (`TestingEntity/`, `SpatialPartitioning`).
2. Split `Constants.h` per domain:
   - `Engine/…`: Engine, Screen, Graphics, Physics, Audio, Input
   - `Game/Config/…`: Bill, Weapons, Particles, each enemy, Scene, Stages

   The two step heights already have separate names (`Bill::` and `Enemies::Soldier::`) and only
   share a value. Move each to its own tuning header; don't merge them.
3. Split `Common.h` into `Engine/Core/Types.h` and `Engine/Graphics/AssetTypes.h`. The game-ID
   variants move to `Game/AssetIds.h` for now; they are replaced in Phase 9. Until then the
   engine's asset code (`GraphicsDatabase`, `Has*<T>`) has to include that game header. This is a
   known, temporary exception to the "engine never includes game headers" rule. The rest of
   `Common.h` needs a home too:
   - the game enums `TERRAIN_BLOCK_TYPE` and `ENEMY_TYPE` go to the game side, not to
     `Engine/Core/Types.h`
   - `AABBSweepResult` holds an `Entity*`; it stays with the collision code until Phase 7
   - `Destroy`, `ID<prefix>` and `FormatId` go to `Engine/Core` (`Destroy` is deleted in Phase 2)
4. Move state declarations out of the entity headers, starting with `Bill.h`, `WallTurret.h`,
   `Bullet.h` and `Soldier.h`.
5. Move to the §3.2 folder layout with rooted includes. Do it **one top-level folder per commit**,
   using `git mv` so history is kept, and update the `.vcxproj` and `.filters` files in the same
   commit.

**Exit:** builds and tests green; `git diff --stat` shows only moves and renames plus include edits;
a quick play-through matches the checklist.

### Phase 2 — Ownership & state machines *(no behaviour change, ~3–4 days)*

1. Introduce `StateMachine<Owner, State>` (§3.3). Unit-test the ordering contract copied from
   `State.h`.
2. Migrate entities one per commit, smallest first:
   1. Camera, Explosion, RockFall, Scuba
   2. Soldier, Cannon, WallTurret
   3. bosses, including the manual first-update `Enter` in `BossStage3Hand`
   4. Bill

   For Cannon and WallTurret, split today's "re-Enter every tick" into `Enter` + `Tick`,
   keeping the call order exactly.
3. Replace `Destroy` and raw owning pointers with `unique_ptr`: entity containers, effects,
   walls, the stage in `Scene`, `Scene`/`Input`/`Camera` in `main.cpp`.
4. Replace the `Enemy<T>` template with the `Targeting` member (§3.4), for enemies and props alike.
   It holds a `const Bill*` until Phase 5 turns it into a `Handle<Bill>`. Hit counting
   (`TakeEnemyBulletHit`) is not part of `Targeting`: it stays with the shootable types, `RockFall`
   included, until Phase 5 replaces it with `Damageable`.

**Exit:** no `Destroy(` in `src/`; tests green; parity checklist passes.

### Phase 3 — Decouple logic from rendering *(behaviour change: timing of one-shot animations, ~3 days)*

1. Introduce `Animator` (§3.4), advanced once per logic tick after collision. It still reads the
   wall clock, through a single clock source that Phase 4 switches to `GameTime`; make that source
   replaceable so the animation tests below can drive it. The existing
   `HasAnimations::UpdateAndDrawAnimation(..., draw)` is the starting seam: `Bullet` already calls
   it with `draw` set only while exploding. First move the choice of animation out of `Render`
   (§3.4): each state names its animation in logic. During a transition window, `SetAnimation` in
   `Render` becomes draw-only.
2. Hitbox sizes are set from `Animator::FrameSize()` when the animator advances. **Remove every
   `_w = GetCurrentFrameW()` in `Render`** (25 sites).
3. One-shot states use `animator.Finished()` instead of comparing frame indices. `Finished()` keeps
   today's rule (the last frame has become current, §3.4). `BillDeadState` keeps its own rule: it
   waits for `DEAD_FINAL_FRAME`, not for the last frame.
4. Remove the "pause while occluded because animations live in Render" restriction from
   `main.cpp`. Keep pausing as a product decision if wanted, but it is no longer required.

**Risk:** frame-index polling had hidden dependencies, for example
`ResetAnimationFrame` = -1 semantics, the wrap-around frame, and the frame index and timer shared
across an entity's animations (§3.4). The visible change: today a frame's duration is rounded up to
the next *drawn* frame, so one-shot animations run slightly faster on 120/144 Hz panels than on
60 Hz ones. After this phase they run at the 60 Hz tick rate on every panel.

**Verification:**
- A test per one-shot animation asserting it finishes once its last frame becomes current: after
  the durations of every frame **but the last**, as today, each rounded up by the advance rule
  (§3.4). A test that waited for every frame's duration would lengthen each one-shot by one frame.
  Cover all 12 sites that poll `GetCurrentFrame() + 1 >= frames.size()`:
  - `ExplosionType1State`, `ExplosionType2State`, `ExplosionType3State`
  - `CannonAppearState`, `WallTurretOpeningState`
  - `RifleManHideOnBushAppearState`, `RifleManHideOnBushHideState`
  - `BridgePartState`, `BridgePartExplosionState` (both also stamp a `GetTickCount64` time when
    the animation ends)
  - `GunBossStage1DestroyState`, `FinalBossStage1DestroyState`
  - `EndingSceneState`

  Add `BillDeadState`, which waits for `DEAD_FINAL_FRAME` instead.
- Checklist items S1-2, S1-3, S1-5, S1-6, S1-7, S1-9, S2-4 and G-1.

### Phase 4 — Deterministic game time and order *(behaviour change: cadence and update order, ~4–5 days)*

1. Add `GameTime` and `TickTimer`. Convert all 21 `GetTickCount64()` calls (15 files):
   - the `HasWeapons` throttle. It gates every shooter's bullets (Bill, Soldier, both RifleMen,
     Scuba, Cannon, WallTurret, the gun boss, and the stage 2 boss head and hands), on top of any
     timer the shooter keeps itself
   - Soldier (shoot and lay-down), Scuba and RifleMan (hiding and standing) timers
   - GunBoss phases
   - Bridge part explosions
   - animation delays (the `Animator` clock source from Phase 3)

   Choose how `FromMs` rounds (nearest, floor or ceiling), document it, and pin it in a test. With
   the strict `>` kept, a duration of D ticks lasts D + 1 ticks.
   - scene timers: the `GameOver` blink, `Loading` and `Start`
2. Keep **today's quirks** as explicit, named behaviour, so the change is visible in review:
   - `HasWeapons` swallows each shooter's first fire request
   - the lay-down state compares with `>` while the shoot state uses `>=`
   - the gun boss acts on its first update
   - an animation frame advances only once its duration is strictly exceeded (`>`)
   - timers assume `now` is large, because `GetTickCount64` counts from boot. Three zero sentinels
     rely on it:
     - `HasWeapons` uses `_firingTime == 0` to mean "not primed yet".
     - Soldier starts `_lastFireTime` at 0, so it makes its first fire *attempt* on its first
       shoot-state entry (`now - 0 >= rate`). That attempt goes through `HasWeapons::Fire`, which
       only primes, so the soldier's first bullet leaves one interval later. The comments in
       `SoldierShootState::Enter` and `SoldierLayDownState::Enter` say it fires on entry; correct
       them in the same commit.
     - `GunBossStage1NormalState()` starts `_time` at 0, so the gun acts on its first update.

     A tick counter starting at 0 breaks all three: `HasWeapons` would re-prime a shooter primed at
     tick 0, and the soldier's first attempt and the gun's first action would each slip by an
     interval. Start `GameTime` at an offset larger than the longest interval, or replace all three
     sentinels with an explicit "never" state.
3. Seeded RNG service (`std::mt19937`) replacing `rand()`, which is used for particles only and
   is visual.
4. **Stable order** *(own commit, intentional change)*. Give each entity a spawn id when it is
   inserted, and replace the three `unordered_map<Entity*, QuadTreeNode*>` result sets in `Stage`
   (entities, background and foreground terrain) with `std::vector<Entity*>` sorted by it, using
   the existing vector `Retrieve` overloads. `Stage::Update` erases dead entities and bullets from
   the entity set mid-step; with a vector, mark them and compact once. Update, collision and draw order become spawn order instead
   of pointer-hash order. This has to come before the replays: while the order depends on pointer
   hashing it changes from run to run, and no replay can reproduce its hash.
   - Collision filters TLAS candidates with `_entitiesResult.contains(candidate)`
     (`Stage.cpp:322`). Give it an O(1) replacement, such as an "active this tick" flag set while
     gathering, not a linear search of the vector.
   - `QuadTreeNode::Update(root, result)` ignores its map argument; drop the parameter.
   - Inside collision, the order of each entity's candidates comes from the TLAS query, not from
     spawn ids. It is deterministic once insertion order is, so leave it. The same goes for the
     `_walls` map's order.
   - Check draw-order-sensitive overlaps by eye. Effects (explosions) and Bill are already drawn
     after every entity, so they don't move. What can change is entity over entity: enemies
     overlapping each other, items and bullets over enemies, soldiers over bridge parts.
   - If the pipeline is to be reordered (§3.5), do it here as well, in its own commit.
5. **Replay harness**, now feasible:
   - record `InputSnapshot` per tick
   - inject input: `Input` can only be built from an `HINSTANCE` and `HWND`, and its constructor
     creates DirectInput devices. Add a protected device-less constructor and a `ReplayInput`
     subclass that overrides the virtual `IsKey`/`IsButton` (`IInput` replaces it in Phase 9)
   - drive each tick through `RunLogicTick` from Phase 0 (`World` only arrives in Phase 6) and
     skip `Render`. Driving `Stage::Update` alone would skip collision and the camera step, which
     run in `main.cpp`, and Bill dereferences `_livesLeft`, an `int*` into `Scene`, when he dies
   - until Phase 9 puts rendering and audio behind interfaces, run on a hidden window with a WARP
     D3D11 device, so asset and sprite loading work unchanged, and with sound muted
   - hash Bill and entity state every N ticks
   - store golden replays for stage 1 and stage 2 under `tests/replays/`

**Exit:** within each architecture, the same replay produces the same hash in Debug and Release.
Set `/fp:precise` explicitly in the vcxproj (it is today's default, but unstated) and check
Debug = Release early: optimised builds, x86 especially, can pick different math routines. If they
differ, keep goldens per configuration instead. Keep separate goldens for x64 and x86 in any case:
aiming uses `std::atan` (and the stage 2 boss `std::atan2`), and the two C runtimes can differ in
the last bit, so exact cross-architecture equality is not a goal. From here on, every later phase
must keep the golden hashes unchanged, or update them in a commit that explains the diff.

### Phase 5 — Entity model *(no behaviour change, guarded by replays, ~4–5 days)*

1. **`Body`:** non-virtual getters and setters. Remove the `Entity::SetX/SetY` virtual override in
   `BossStage3Hand`; the hand moves its joints explicitly.
2. **`Camera`:** take it out of `Entity`; it gets its own bounds type. Do the same for `Scene` and
   `Letter`, which derive from `Entity` without living in the world.
3. **Capabilities:**
   - Add `EntityKind` plus capability interfaces (§3.4).
   - Replace the `Is*` type queries and the per-enemy vulnerability/lethality trio with
     `Damageable` configuration.
   - Keep the `1bb33c5` rules: closed, hidden and dead enemies are neither shootable nor lethal.
4. **`Handle<T>` and `EntityRegistry`:** convert boss-part links, gun links and enemy targets;
   then delete `RetainDeadEntity`, `_deadBossParts`, `ShouldRetainWhenDead` and the dead-entity
   branches in `Stage1::ProcessSpecialEntity`. The final boss's "dead turns" countdown becomes its
   own `Dying` lifecycle state.

### Phase 6 — World pipeline & stages *(no behaviour change, guarded by replays, ~3–4 days)*

1. **`World::Step`:** implement the phases in §3.5, in today's order, by moving code out of
   `Stage::Update` and `CheckResolveClearCollision` unchanged. The stable order from Phase 4
   carries over as is. `RunLogicTick`, and with it the replay harness, switches to `World::Step`.
2. **`SpawnQueue`:** replaces the static `HasWeapons::_bullets` and the static particle list, keeping
   today's insertion order.
3. **Stage data:** add `StageDefinition`, `StageRules` and `EntityFactory`; delete the
   duplicated wall setup and the name chains. The wall setup is not an exact copy: stage 2 places
   its bottom and top walls with different offsets, which go into its definition. Keep the order
   the walls are collided in (today, the `_walls` map's iteration order).
4. **Spatial:** add `SpatialIndex`; delete `QuadTreeNode`.

### Phase 7 — Collision response *(no behaviour change, guarded by replays, ~3 days)*

1. Move the sweep free functions extracted in Phase 0 into `Engine/Physics/Sweep.h`. The Phase 0
   test bodies stay untouched; only their include changes.
2. **`CollisionWorld`** + `Contact` dispatch by capability, including the composite-part expansion
   that `ForEachCollisionEntity` does today (§3.6).
3. **`GroundMover`:** extract the duplicated terrain response from Bill and Soldier. Keep Bill's
   behaviour; Soldier keeps its own step height.
4. Remove the `CollidableEntity` mixin and the `_self` back-pointer.

### Phase 8 — State consolidation *(no behaviour change, guarded by replays, ~3–4 days)*

1. **Bill:** model his states as `{Posture, Aim, Shooting}`. Keep the states that really differ
   (Begin, BeginSwim, Dead, Dive, Fall, Jump) and fold the run/swim/shot/aim permutations into a small
   number of parameterised states. Sprite choice becomes a lookup table.
2. **WallTurret:** 12 angle states → one `AimState{angleIndex}` with a rotation step rule.
3. **Bullets:** one weapon pattern per type (`SpawnBullets`) and one flight-behaviour
   object; drop the type-dispatch helpers in `BulletState`.

### Phase 9 — Rendering, assets, services *(no gameplay change, ~4–5 days)*

1. **`GraphicsHelper` split:** into `Renderer`, `SpriteBatch`, `PostProcess`, `DebugDraw` and
   `TextureLoader`; instance-owned, nothing public.
2. **`AssetRegistry`:** interned IDs and `RegisterAssets` per type. Delete the ID variants, the
   `Has*<T>` CRTP and `PreloadResources`.
3. **`IAudio` / `IInput`:** interfaces with Platform implementations, passed via `GameContext`.
   Delete `Sound::GetInstance`. Point the replay harness at null implementations and retire the
   Phase 4 stopgap (hidden window, WARP device, muted sound, `ReplayInput`).
4. **`main.cpp`:** reduce it to the loop. The window, resource discovery and DPI code move to
   `Platform/Window`.
5. **Optional:** retire the `DX11Math` D3DX compatibility layer in favour of DirectXMath types,
   one module at a time.

### Phase 10 — Documentation

Update `README.md`: the folder tree, layer rules, how to add an entity (factory registration,
assets, tuning) and how to run tests and replays.

---

## 6. Sequencing, effort, risk

| Phase | Behaviour change? | Guard | Est. | Risk |
|-------|-------------------|-------|------|------|
| 0 Safety net | no | — | 1–2 d | low |
| 1 Hygiene | no | build + checklist | 2 d | low |
| 2 Ownership / FSM | no | tests + checklist | 3–4 d | medium |
| 3 Logic ⟂ render | **yes** (animation timing) | anim tests + checklist | 3 d | **high** |
| 4 Game time & order | **yes** (cadence, stable order) | replays from here | 4–5 d | **high** |
| 5 Entity model | no | replays | 4–5 d | medium |
| 6 World pipeline | no | replays | 3–4 d | medium |
| 7 Collision | no | sweep tests + replays | 3 d | medium |
| 8 State consolidation | no | replays | 3–4 d | medium |
| 9 Render / assets / services | no | replays + visual check | 4–5 d | low–medium |
| 10 Docs | no | — | 0.5 d | low |

Total is about 6–7 weeks for one developer. Phases 0–2 are worth doing on their own even if the
rest is postponed. Phases 3 and 4 unlock everything after them, because without them nothing can
be verified automatically.

**What can be done in parallel:**
- After Phase 4, the renderer split (9.1) and the `main.cpp`/`Platform/Window` work (9.4) touch only
  engine and platform files and can proceed alongside the entity/world work (5–8).
- `AssetRegistry` (9.2) and `IAudio`/`IInput` (9.3) touch every entity file, and Phase 5 rewrites
  the `Entity` base. Do them after Phase 8, or coordinate them closely with 5–8.
- Phase 1 step 5 (the folder move) should be done in one sitting to avoid merge pain.

---

## 7. Manual parity checklist (until replays exist)

Run on a 60 Hz display and on a 120/144 Hz display.

**Stage 1**
- S1-1: intro drop-in, first landing, walking off a ledge onto a lower platform
- S1-2: the bridge explodes under Bill; Bill falls or rides correctly
- S1-3: Soldier: runs, jumps edges, shoots, lies down; it dies with an explosion
- S1-4: the bush rifleman can't be shot or touched while hidden
- S1-5: the Falcon can only be shot while open; it drops its item, collected once
- S1-6: the closed wall turret is invulnerable; the open one aims and fires on its cadence
- S1-7: Cannon appear animation plays from frame 0 and fires
- S1-8: the aircraft capsules R, L and S spawn, can be shot and drop their items
- S1-9: boss: both guns step and fire; the core absorbs shots until the guns are down, then dies
  with the explosion sequence; the stage clears at the checkpoint

**Stage 2**
- S2-1: vertical scroll, scuba soldiers (hidden ones invulnerable), falling rocks bounce and decay
- S2-2: the moving rock platforms carry Bill
- S2-3: Fire hazards
- S2-4: boss: the hands' joints track the hands, the hands die with their sounds, then the head,
  then the gate; the stage clears

**General**
- G-1: death and respawn: Bill reappears and updates on the first tick; lives decrement
- G-2: game over: continue or end
- G-3: ending and credits pacing
- G-4: weapon pickups R, M, S, L, F: trails and glows centred on the hitbox, impact sparks
- G-5: minimise or occlude the window → resume without a burst; resize and DPI change
- G-6: an hour-long idle session → the post-process grain and scanlines are unchanged

---

## 8. Known behaviours to preserve (from the `6768a0f..567a7f9` audit)

- Closed, hidden and dead enemies are neither shootable nor lethal (`1bb33c5`). This is
  deliberate and differs from the original student build.
- Frame-time snapping (±0.5 ms around whole ticks) and the backlog reset to half a tick
  (`567a7f9`). Panels at about 58–62 Hz run the game at the panel's rate; this is intended.
- `HasWeapons::Fire` primes on a shooter's first call, so the first bullet comes one interval
  later, as in the original game. This holds for every shooter, including those with their own
  timers: a soldier's first `Fire()` only primes. Keep it as a named rule in Phase 4.
- One-shot animations finish when their last frame becomes current, not after it has been shown
  (`GetCurrentFrame() + 1 >= frames.size()`). `BillDeadState` waits for `DEAD_FINAL_FRAME` instead.
- An entity's animation frame index and timer are shared across its animations; switching animation
  keeps them (§3.4).
- Timers compare against a large, boot-relative `now`; the zero sentinels in `HasWeapons`,
  `Soldier` and `GunBossStage1NormalState` rely on it (Phase 4, step 2).
- Collision runs at the end of a tick, after deaths, effects, camera, walls and the completion
  check, so a kill made by collision is resolved on the next tick (§3.5).
- The final boss absorbs shots until both guns are down; the gun boss acts on its first update.
- Each deferred-transition ordering rule in `State.h` (update request, then input request;
  collision-time `ChangeState` is final) carries over into `StateMachine::Apply`.

---

## 9. Out of scope

- New gameplay, levels, or tuning changes.
- Replacing DirectSound or DirectInput (they sit behind interfaces after Phase 9, so this becomes
  easy later).
- An ECS rewrite. The capability-interface model is enough at this size (about 30 entity types).
