# Ages of Conflict: the in-game helper

Ages of Conflict is a Unity game on the Mono runtime: its code is compiled while it runs, so there is nothing
for signatures to find. This helper runs inside the game instead and calls the game's own classes by
name. The cheat file `games/ages-of-conflict/trainer.json` talks to it through a shared block
(docs/platform/CHEAT_FILE.md, "In-game helpers").

```
managed/   the helper (C#). Host.cs: the block, the slots and the frame loop. Keep.cs: values that are
           held for a while and put back. Cheats*.cs: what each cheat does. Hidden.cs: the few private
           members it needs.
native/    the DLL the engine loads; it carries the helper inside and starts it in the game's runtime
stubs/     names and shapes of the game members the helper uses, without any code of the game
stubgen/   writes the stubs, and checks the helper
```

The normal build (`build.ps1`) needs the .NET SDK but not the game: it compiles against `stubs/`.

## How it gets in

The loader waits for `mono-2.0-bdwgc.dll`, attaches its thread to the runtime and calls `Host.Start`.
That waits until the game's own assemblies are loaded (Mono remembers one it could not find), then goes to
Unity's main thread through Unity's own way there (`Awaitable.MainThreadAsync`).
From there it posts its frame function to Unity's queue again each frame. Nothing of the game is patched.

## Changing a cheat

1. Edit `managed/`. An id is registered once (`Flag`, `Button`, `Number`, `Setting`, `Times`,
   `Choice`) and has an entry of the same name in `games/ages-of-conflict/trainer.json`; the test
   `ages_of_conflict_ids` compares both.
2. When it uses a new member of the game, build it against the installed game and write the stubs
   again. `<Managed>` is the folder `Ages of Conflict_Data/Managed` of the game:

   ```
   dotnet build managed -c Release -p:GameFolder="<Managed>" -o out
   dotnet run --project stubgen -- write out/paradox_ages_of_conflict_managed.dll "<Managed>" stubs
   ```

3. Build with the stubs and check the result against the installed game, also after every update of
   the game. It compiles every method and names each member that is gone:

   ```
   dotnet run --project stubgen -- check <build>/plugins/ages-of-conflict/managed/paradox_ages_of_conflict_managed.dll "<Managed>"
   ```

## Rules

- The game's files are only read. None of them, and no code of the game, goes into this repository.
- Everything runs on the game's main thread. A cheat that fails is logged once and leaves the others
  alone.
- Everything ends by itself when Paradox goes away, and held values are put back (`Keep`).
- The game has no multiplayer, so there is nothing to check for it.
