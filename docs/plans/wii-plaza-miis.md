# Plaza Miis on the Wii port

## Finding

The plaza's 3D picture has no Mii draws: the sky (environment cube) and two small meshes at the
origin are all that reach the scene target. On the Wii U the Miis of the plaza (WaraWara Plaza)
come from Miiverse topics fetched in the background (Olive / BOSS). Both updates are patched out
(`rt.c`: 0x8056d924 Olive update, 0x8056d92c BOSS update), so the plaza has no Miis to place.

## Code found so far

RTTI names in the menu image (base 0x80400000):

| Name | String | Type-name getter |
|------|--------|------------------|
| `LoungeMiiHolder` | 0x80aa4f84, 0x80aa4ffc | 0x805b6cb0 (returns 0x80aa4f84) |
| `TopicDataHolder` | 0x80aa121c | |
| `cLoungeMii` | 0x80aa1c3b | |
| `OtherTopic` / `OtherTopicOfficial` | 0x80aa9e7c | |

`LoungeMiiHolder` sits at 0x805b5xxx-0x805b6xxx, next to the methods `miibtn_stub[]` turns into
`return 0` (0x805b72cc-0x805b9bf8). Check first that those stubs only hit the GamePad Mii
buttons and not the plaza holder itself.

## Result: the plaza-only patches are not the cause

Harness with `KEEPGRID=1 BIGMEM=1` (app grid init/draw/update/calc and the Mii button stubs not
applied) against `BIGMEM=1` alone, frame 20: the same 3D draws (sky 667 triangles, two meshes at
the origin, no Mii draws). The stubbed methods are called from `LoungeCameraController`
(callers 0x805a8d50-0x805a9744, its type-name getter is 0x805a8b84), not from the Mii holder.
So the Miis are missing for lack of data, not because of the rewrite.

## Plan

1. Map `LoungeMiiHolder` and `TopicDataHolder`: constructor, the update that takes topic data,
   the call that spawns a `cLoungeMii` per entry.
2. (done, see above) The plaza-only patches do not cut the spawn path.
3. Feed local Miis: build the holder's entries from `RFL_DB.dat` (the user's Wii Miis, already
   read for the Mii data elsewhere), with empty topic text, no network.
4. Check the camera: the floor at the origin is at ndc y -2.3; the camera may follow the Mii crowd.

## Account Mii from RFL_DB.dat (done, no Mii in the plaza yet)

`act.c` answers `nn::act::GetMiiEx` with the first named Mii of `wiiu/RFL_DB.dat` on the SD
card (the Wii's `shared2/menu/FaceLib/RFL_DB.dat`), converted from RFLCharData (0x4A bytes,
big-endian bit fields) to FFLStoreData (0x60 bytes, version 3, little-endian bit fields,
CRC16-CCITT at 0x5E). Harness with a synthetic database (one Mii "Testmii"): the menu calls
GetMiiEx and gets the Mii, but frame 20 still has no Mii draws. `tools/ffl_check.py` on the harness dump (`/tmp/simdump/act_mii.bin`): CRC and all value ranges
are valid. GetMiiEx stores the Mii in the account cache (0x804b1ed0, 12 slots of 0x98 bytes).
So the plaza does not place account Miis by itself; next is the code that turns topic entries
into `cLoungeMii` objects (step 3).

## LoungeMiiHolder map (in progress)

vtable at 0x80aa50d8 (entries are pairs of function and this-offset): 0x805b6984, 0x805b6988,
0x805b6cb0 (type name), 0x805b698c, 0x80443d10, 0x805b6804, ..., 0x805b6c58, 0x80443d8c,
0x805b6408, 0x805b63e0, 0x805b6458, 0x805b5cec, 0x805b65ac, then a second base at this-offset
0x40000/0xfffc0000 with 0x805b42f4. Its code (0x805b42f4-0x805b6cb0) calls into the class right
after it (0x805b7b18, 0x805b8a9c; same range as `miibtn_stub[]`) and into 0x805b13c0,
0x805af974, 0x8058eb38/4c/0c and 0x80577b58/98. Candidates for "one Mii per entry": the
callers of 0x805b7b18 and 0x805b8a9c.

Harness (NORENDER, breakpoints, up to frame 1500): none of 0x805b5298, 0x805b63ac, 0x805b6560,
0x805b665c, 0x805b5cec, 0x805b65ac runs. The holder is apparently never updated, probably never
created: find who creates it (the vtable is not loaded with a plain lis/addi pair; look for its
allocation size and the callers of its methods through other objects) and whether that path
depends on the Olive/BOSS updates that `rt.c` patches out (0x8056d924, 0x8056d92c).

`KEEPOLV=1` (harness: the Olive/BOSS update patches left out): the menu crashes early on a null
pointer at 0x80482e94 (lr 0x80482efc) before any holder method runs; the Olive path needs
library state the HLE does not provide. Next: find the holder's creator statically instead.

## Who creates the holder

- Constructor 0x805b42fc (object 0x448 bytes; vtables 0x80aa503c at +0x78, 0x80aa5154 at +4).
- Only reached through the factory stub 0x805b0ac8 (`li r3,0; b ctor`), which a static
  initializer (0x805b0b58) registers with 0x80443ed0 under hashed keys at 0x80b5570c/0x80b55710
  (0xb9ca6b8b, 0xbe39d4c3). So the holder is created by name from scene data, not by code.
- None of the files left out of the SD package (`build/sd_removed`) is plaza-Mii related.
- Next: find the lookup side of the 0x80443ed0 registry, break on it in the harness and see
  which keys the plaza asks for; check whether 0xb9ca6b8b is ever requested.

Correction (the harness counted BPONCE over all breakpoints; it now counts per address): the
holder IS created. `LoungeDioramaController` (constructor 0x805ae570, 0x310 bytes) registers two
children at construction: slot 0 (factory 0x805b0ac0 -> 0x805ab3f8) and slot 1, the
`LoungeMiiHolder` (factory 0x805b0ac8 -> constructor 0x805b42fc, reached from 0x805ae65c). But
the holder's other methods (0x805b5cec, 0x805b65ac, 0x805b5298, 0x805b63ac, 0x805b6560,
0x805b665c) never run up to frame 1600. Next: find which of its vtable entries are its
init/update and what gates them (likely "topic data ready").

## Activation gate

- Holder methods that run: 0x805b6d6c, 0x805b6a6c, 0x805b698c, 0x805b4948, 0x805b6c58 and the
  per-frame calc 0x805b5710 (called from the diorama controller, 0x805aef2c).
- The calc returns at once while 0x805a5c8c says "not started": that is `!(actor+0x2e4)`. The
  flag (and the pointer at +0x2e0) is set by each lounge actor's start method (holder 0x805b63e0,
  cube holder 0x805ae408, actor manager 0x805a627c); none of them is ever called, for any lounge
  actor. The lounge as a whole is never started.
- Harness `FORCEACT=1` makes 0x805a5c8c return "started": no crash, the holder's calc runs past
  the gate, but frame 60 still has the same 29 draws (no Miis). The holder has nothing to place:
  its list is filled elsewhere (topic data).
- Next: find who calls the lounge actors' start method (the vtable slot of 0x805b63e0 /
  0x805ae408) and what it waits for; then fill the holder's Mii list from RFL_DB.dat.

## Who starts the lounge

Chain (all addresses in men.rpx as loaded at 0x80400000):
- Lounge actors' start method sits at vtable slot 0xfc (vtable at actor+0x78); the diorama
  controller calls it for its children at 0x805aeff0/0x805af078, in 0x805aef58.
- 0x805aef58 is called only from 0x805a8ec0 (LoungeCameraController), which then calls the
  GamePad Mii button object (0x805b72cc, 0x805b9d04; `miibtn_stub[]`).
- 0x805a8ec0 is called from 0x806451fc/0x80645220 inside 0x80645144, gated by 0x80566634 and
  0x8056f06c (byte 0xd4 of the object from 0x8056ee50).
- 0x80645144 is a state function of a state machine (thunk 0x80649558, state table entries of
  0x20 bytes around 0x80ab62ec). None of the states 0x806448ac, 0x80644c24, 0x80644c64,
  0x80644ce4, 0x80644e88, 0x80644f50, 0x80645144, 0x8064557c runs in the harness: the owner of
  this state machine is never stepped. Next: find that owner (who stores the table / calls the
  state machine update) and why it does not run (the plaza-only patches or the account flow).

## Plaza start thunk (in progress)

`rt.c plaza_start()`: the camera controller constructor (0x805a6380, end 0x805a6850) leaves its
object in `plaza_state[0]`; a thunk in the per-frame slot 0x8061a81c calls 0x805a8ec0 once the
controller's +0x20 (diorama controller) is set. Harness: the controller exists (0x928ae2dc) but
its +0x20 stays 0, so nothing is called yet (calling at once crashed in 0x805aef58 on the null
diorama). The launcher's state machine must also hand the camera controller its diorama (and
+0x1c, the Mii button container). Next: capture the diorama controller (constructor 0x805ae570,
object in r29) the same way, set camera+0x20 (and +0x1c to the plaza_only dummy) before the call,
and test with breakpoints on the lounge actors' start (0x805b63e0, 0x805ae408).

Result: with the diorama captured (constructor end 0x805ae884) and the camera linked to it
(+0x20) and to an empty Mii button container (+0x1c, always: the field is never set without the
launcher), 0x805a8ec0 runs, the diorama starts its children, and the lounge actors' start methods
run (cube holder 0x805ae408, Mii holder 0x805b63e0). No crash up to frame 1560. Frame 60 still
has the same 29 draws: the started lounge has nothing new to draw yet (no Miis in the holder).
Next: the holder's Mii list (fields around +0x38c/+0x390 read by its calc 0x805b5710).

## Plaza unpaused

The Mii holder's calc stopped at the global byte 0x80b65709, which the diorama (0x805aee8c) sets
every frame while 0x8061f508 says "paused": the byte at +0x20 of the launcher's scene object,
written each frame by 0x80643da0 from 0x80643810. That function returns "paused" while the
launcher's state machine is in one of its own states, which it never leaves without the launcher.
`plaza_start()` now makes 0x80643810 return 0. Result: 37 draws and 4 clears per frame instead of
29/3 (more 480x270 passes and depth effects run; no crash to frame 1500), but the TV pass
(802CF700) now writes black: probably a fade-in that never advances. Next: look at the TV pass's
constants (TRACEFRAME dumps draw/dN_psc.bin) and find the fade value and who drives it.

Black TV picture, findings so far: the scene target 802B2500 is right (lilac-grey) and 802B0300
(luma) too; only the TV pass (802CF700) writes 0. Its GX2PixelShader struct says the program is
0x20 bytes (just the CF words), although its CF jumps to ALU clauses at 32 and 50 (x8 bytes).
Fixed on the way, without changing the black: shader structs are latched at bind time like the
colour buffer and textures, and the decoded-shader cache is keyed on program contents as well as
its address. Next: dump 0x600 bytes of that program (draw dump now does) and check what the size
field means for this shader; then log the VM registers per ALU clause for one pixel.

`shader_get` decodes only `size` bytes; for the TV pass that is just the CF words, so its ALU
clauses were never decoded (output 0 = black). Decoding the clauses the CF points at (harness
`FULLCF=1`) makes the harness about ten times slower: it no longer reaches frame 60 within half
an hour, so the result is not checked yet. Off by default until it is.

## Black TV picture: solved

The real cause: `tools/shader_keep.txt` (the list of shaders `szsshader.py`/`packshrink.py`
keep in the shader archives) was measured while the plaza was paused, so the post-effect
shaders the running plaza uses were stripped to 0x20-byte stubs (CF words only, output 0).
The harness now logs `STUBSHADER` with the first 8 words whenever a stub is drawn with; the
eleven shaders it found were matched against the original `agl_resource_cafe.szs` (from
Men.pack) and added to the keep list; the archive in `build/sd` was rebuilt. The decoding
extension (FULLCF) is gone again. Harness: frames 60-240 show the plaza background, 37 draws per
frame, ten times faster than with FULLCF.

## Holder calc after the gate

- +0x38c is a small state: 0 counts +0x394 up to 0x8058fd50() (a constant 180 frames), then 2.
  It is a timer, not the Mii list. +0x438 is the frame counter of the 180-frame branch.
- From 0x805b5894 the calc walks 7 slots at +0x368 (pointers, cleared each frame) and reads
  +0x2fc/+0x35c/+0x360; the Mii entries must live behind those slots or behind +0x2e8 (the
  object the start method stored from its argument, see 0x805b63e0: +0x2e0/+0x2ec).
- The 180-frame branch (0x805b57a4 -> 0x80620510, 0x8056ea1c -> 0x805a7504) is never reached;
  check +0x43c/+0x43d over time.
- Rest of the calc: reads +0x2fc and +0x2e8 (the object handed in at start), copies a position
  (+0x7c..+0x84 of an object) to +0x3a4..+0x3ac, and while +0x38c is 0 calls 0x805b4bf0 (uses
  +0x354, calls 0x80854a64). Then a ring at +0x428..+0x434, 0x805b0b04 (always 1) and work on
  +0x3b8 (0x8084e59c, 0x8084dce0). Next: what 0x805b4bf0 builds and what +0x354 holds.
- 0x805b4bf0 only ends the timer (state 2). 0x805b4c38 sets a random delay at +0x354
  (0x80854a64 is a random number; 60..120 or 180..300 frames). 0x805b4cb4 uses it and calls
  0x8058d884(*(arg), 900): a timed request on another object; candidate for "show the next Mii".
  Follow 0x8058d884 and who calls 0x805b4cb4.

## Another source: the Wii U Mii database

The menu (static FFL in men.rpx) opens `user/common/db/FFL_ODB.dat` (the Mii Maker database),
`FFL_ODB_OLD.dat` and `FFL_HDB.dat` under `wiiu/mlc01/sys/save/00000000/00000000/` (log lines
157-161); none exists, the HLE makes empty RAM files. The user's dump has no such file. If the
plaza takes local Miis from the database, generating `FFL_ODB.dat` from `RFL_DB.dat` (act.c
already converts one Mii) is the most direct way. The exact layout of FFL_ODB.dat (header
"FFOC", entry size 0x5C or 0x60, count, CRC position) still has to be confirmed, e.g. from the
code that reads it (search men.rpx for the "FFOC" magic / the file names at 0x80af1ee4).

FFL_ODB.dat layout, read from the FFL code in men.rpx: magic "FFOC" checked at 0x807e3a8c,
entries at +8 of 0x5C bytes (0x807e38ac: `mulli 0x5c; addi 8`), 3000 of them (0x807e3b04:
`cmplwi 0xbb8`), and a CRC over the whole 0x43840 bytes that must come out 0 (0x807e3a80 ->
0x807ead48). The loader now makes this file from RFL_DB.dat on first open (fs.c FSOpenFile,
act.c act_ffl_odb). Harness with the synthetic database: "Mii database: Wii Miis 1", no assert,
but frame 180 still has the same 37 draws. Next: check that FFL accepted it (break on the verify
0x807e3aa8 and see its result) and whether the plaza takes database Miis at all.

Checked: FFL accepts the generated database (verify 0x807e3aa8 returns 1, size 0x43840). The
entry getters 0x807e38ac/0x807e38bc are only called inside FFL (0x807e3b20, 0x807e3c90,
0x807e3e28): the plaza does not read database Miis directly. The plaza's Miis come from the
topic data path; that is where local entries have to go in.

TopicDataHolder: its name at 0x80aa121c sits in a table of state/holder entries next to
"OliveFavoritePostDataHolder", preceded by function pointers 0x8057c64c, 0x80482b74, 0x8057c5d4:
the topic holder belongs to the Olive (Miiverse) module around 0x8057xxxx, the same module whose
update (0x8056d924 -> 0x8057b558) crashes under KEEPOLV. Local Miis for the plaza therefore mean
filling the Olive module's topic data without its network library: map 0x8057c5d4/0x8057c64c and
the crash at 0x80482e94 (null object; MCP_TitleListByAppType is called just before).

KEEPOLV crash: the Olive update 0x8057b52c calls a virtual getter on its object (+8, slot 0xc)
and passes the result to 0x80482ee4 -> 0x80482e80, which reads +0x10 of it: the getter returns
null (the Olive module's worker object was never set up because its library init is skipped or
fails in the HLE). Next: find what that getter returns normally and where it is created (Olive
init path), and whether a stub nn_olv init (success, no network) lets it be created.

The object of the Olive update (0x8057b52c) is the topic data holder itself (vtables 0x80aa12a0 /
0x80aa12c0, next to its name; harness object 0x92561048). Its getter (slot 0xc of the +8 base,
0x8057afa8 -> 0x8057c4cc) returns holder+0x10, a worker that only the network path would create.
No nn_olv function is called at all in the harness. Next: rather than run Olive, find the holder's
entry list (fields after +0x14; its constructor 0x8057afb0 allocates 0x48 bytes and names itself
via 0x80482b80 with the string at 0x80aa122c) and the reader that hands entries to the plaza;
fill that list from RFL_DB.dat and keep the Olive update off.

Topic holder methods (vtables 0x80aa12a0/0x80aa12c0: 0x8057c5cc, 0x8057b070, 0x8057c4cc,
0x8057afa8, 0x8057cd3c, 0x8057cd64, 0x8057cd68, 0x8057cd7c, 0x8057cdd0, 0x8057cd94): none runs
in the harness (Olive update off). Nothing in the plaza polls the holder; entries must be pushed
to the plaza by the Olive path when topics arrive. Next: find that push (the code after a
successful topic download that hands entries to the lounge, e.g. callers into 0x805a0000-0x805c0000
from 0x8057xxxx) and call it with local entries built from RFL_DB.dat.

Calls from 0x8058xxxx into the holder: 0x80583978 -> 0x805b6718 (count check: +0x30c * +0x330
against +0x314 - 1), 0x80583db0 -> 0x805b6778 (constant 1200), 0x8058453c -> 0x805b6708 (+0x318
minus 1), 0x8058ba90/0x8058bb30 -> 0x805b66cc (byte +0x334 of the holder's +0x2e8 object).
The holder keeps Mii counts at +0x314/+0x318 (inc/dec helpers 0x805b66d8..0x805b6708). The code
around 0x80583000-0x8058c000 is therefore probably the plaza Mii actor (cLoungeMii) and its
manager. Next: find that class's name getter/vtable and its creator, and what it creates Miis
from (where the 0x5C/0x60 Mii data comes in).

Correction: the only type-name getter in 0x80580000-0x8058e000 is `LoungeCube` (0x805806f8 ->
0x80aa17c0): the code calling the holder's counters is the cube class, not a Mii actor. The plaza
Mii actor (cLoungeMii, name at 0x80aa1c3b) is still to be found; search for that name's users and
for FFL model creation calls in the lounge code.

## Where this stands (end of 2026-12-31)

Done: plaza started without the launcher, unpaused, TV picture right (background), account Mii
and Mii database from RFL_DB.dat. Open: the plaza's Miis come from Miiverse topics pushed in by
the Olive module; no local path found yet. Candidates to follow: the cLoungeMii users, the cube
class (0x8058xxxx) and how it is told about Miis, and the Olive code that pushes topic entries.

## 2027-01-01: the plaza Mii actor

"cLoungeMii" is a model/resource name ("LoungeMii" at 0x80aa1c3c, next to "skl_root"), used at
0x8058fcf0 (lis/addi). The function pointers in front of it (0x8058fb34, 0x8058f95c) put the Mii
actor's code around 0x8058f000. Next: the function containing 0x8058fcf0 (model load), its class
(constructor, vtable), who creates it, and where its Mii data comes from.
- `LoungeMii` is the plaza Mii actor class: type-name getter 0x8058fcf0, vtable 0x80aa20cc,
  constructor 0x805819cc/0x805819d0 (stores the vtable at 0x80581a00). The Mii holder registers
  it as a child factory (0x805b6ca8 -> ctor; registration 0x805b6dd0 from 0x805b4400, 12 slots)
  and the harness shows the LoungeMii constructors running: the 12 plaza Mii actors EXIST, they
  just never get Mii data. Next: the LoungeMii methods (vtable 0x80aa20cc), which run, and which
  one takes the Mii (FFLStoreData / character info) to build its FFL model.
- LoungeMii methods (vtable 0x80aa20cc) that run: 0x80582a0c, 0x8058fbb4, 0x8058fbb8, 0x8058fbdc,
  0x8058fcf0, 0x80442ce0, 0x80442d2c, 0x805613b0. Never run: 0x805839e4 (movement: random,
  0x805acd2c), 0x805844e0 (uses the holder counters, 0x8058fe34, 0x8080a2dc, 0x805a5450),
  0x8058f814 and the rest. The LoungeMii code itself makes no FFL calls (only 0x8080a2dc once):
  the Mii models must come from a separate model manager with 12 slots (the "Mii slots 12"
  found during the memory work). Next: find that manager (FFL model creation callers) and how a
  slot gets its store data; fill slots from RFL_DB.dat and trigger 0x805844e0-like start.
- FFL model creation in the harness (the FFL RGBA8 surface at lr 0x807ee590) is reached from
  0x808721e0 <- 0x80476990 <- 0x80476aac <- 0x80477140 <- 0x8083c8e0 <- 0x8047ee50 <- 0x804e65a8
  <- 0x806195a8 (frame loop). The code around 0x80476000-0x80478000 (no type-name getter) is a
  Mii model/icon builder with a request state at +0x368 (0x80476af0..). Next: find how requests
  get into it (who writes its queue, the Mii data it is handed) and whether LoungeMii or the Mii
  holder ever submit requests; submit ones built from RFL_DB.dat.
- The 0xd5 constants found earlier are assert codes, not a slot count.
- Correction: the 0x80476xxx path is the Mii slot manager's buffer sizing, not model creation.
  Object 0x801a0188 (in GroupMii) holds 213 (0xd5) slots: +0x368 count, +0x39c/+0x3a0 size arrays.
  0x804769dc builds a descriptor per slot (zeroed 0x60-byte store data buffer, 0x50-byte buffer,
  resolution 0x80) and 0x80476948 asks FFL for the buffer sizes (0x8087222c/0x808721cc/
  0x80872290/0x80872314); the surface calculation at 0x807ee590 happens there. So the 213 plaza
  Mii slots exist; next: find the function that loads store data into a slot and builds its model
  (writers of the slot's 0x60 data / callers of the FFL char model init), then feed it RFL_DB Miis.

## Injection point candidates (2027-01-01)

- Slot model creation: 0x804758d8 (makes a 0x21c object and the FFL model via 0x80872ce0 /
  0x80872b98), called only from the slot fill 0x80475fb4 (0x80476124/0x80476174).
- 0x80475fb4 is called from 0x804dcb38 ("set Mii"): copies 0x60 bytes of store data from its r5
  (or a default at 0x80a8e428 when none) into a request and fills a slot of the manager *r6.
- 0x804dcb38 never runs in the harness. Callers: 0x804dff34 (in 0x804dff04: object r31 with a
  busy byte +5, manager at +0x40) and 0x804e13f4 (object r28: +8 count, +0xc array of 0x64-byte
  entries, +0x48 slot, +0x54 manager; r5 = store data). The 0x64-byte entry list looks like the
  plaza's Mii list (0x60 store data + 4).
- Next: find the functions containing 0x804dff34 and 0x804e13f4, their objects and callers, and
  call one of them (thunk, like plaza_start) with store data from RFL_DB.dat (act.c rfl_to_ffl).

## Miis reach the plaza (2027-01-01)

- The lounge's Mii assigner (0x805b187c, object at Mii holder +0x308, called each frame from
  0x805b5cd4) takes 0x188-byte records, one per Miiverse post, queued with
  0x805b3268(assigner, record); 0x805b8a9c(record, seat, post, 0) builds a record from a post:
  post+0x20 poster id (duplicates dropped), +0x24 Mii store data (0x60), +0x84/+0x88 types (0..6),
  +0x90/+0xc8 the post text as two sead strings (pointer + vtable), +0xdc. Record: +0x100 type,
  +0x104 id, +0x108 store data, +0x174/+0x178/+0x17c/+0x180, +0x184 flag.
- The assigner then does everything itself: Mii list (assigner +0x28) add 0x804e12f4 -> slot
  manager set-Mii 0x804dcb38 -> slot fill 0x80475fb4 -> model 0x804758d8 (FFL), waiting queue
  +0x2c, hand-over 0x80582598(actor, index, list entry) to a LoungeMii, then its method at vtable
  +0xa4 (0x805839e4).
- Loader: HLE stub PLAZA_MII_ID on the holder's call queues a made-up post per Wii Mii once
  (rt.c plaza_mii, act.c act_plaza_miis). Memory: slot heaps 0..PLAZA_MIIS-1 full size (0x50560),
  the other 211 1 KB (plaza_mii_heaps); MiiWorkHeap 0x2A000 (a model build takes 0x28ccc);
  Mii list heap (lr 0x804e0b60) 0xF000 (~29 KB per Mii); GroupMii 0x118000.
- Verified in the harness: record queued, FFL model built, LoungeMii gets the Mii, no crash.
- The extra Mii allocations ran the renderer heap out (all textures white); WIIT textures are now
  sampled at most 64x64 on the Wii, the picture is back.
- Not visible yet: the frame still has 37 draws (post effects, lilac background); the plaza's 3D
  models (floor, cubes, Miis) are not drawn at all. Next: find why the diorama's models are not
  drawn (render layer / camera / scene draw list), then the Mii should appear with them.
