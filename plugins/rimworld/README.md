# RimWorld: the in-game helper

RimWorld 1.7 runs on .NET and compiles its code while it runs, so there is nothing for signatures to
find. This helper runs inside the game instead and calls the game's own classes by name. The cheat
file `games/rimworld/trainer.json` talks to it through a shared block (docs/platform/CHEAT_FILE.md,
"In-game helpers").

```
managed/   the helper (C#). Host.cs: the block, the slots and the frame loop. Stats.cs: changes to
           stats. Cheats*.cs: what each cheat does, one file per category. Hidden.cs: the few
           private fields it needs.
native/    the DLL the engine loads; it carries the helper inside and starts it in the game's runtime
stubs/     names and shapes of the game members the helper uses, without any code of the game
stubgen/   writes the stubs, and checks the helper
```

The normal build (`build.ps1`) needs the .NET SDK but not the game: it compiles against `stubs/`.

## Changing a cheat

1. Edit `managed/`. An id is registered once (`Flag`, `Button`, `Number`, `Setting`, `Choice`) and has
   an entry of the same name in `games/rimworld/trainer.json`; the test `rimworld_ids` compares both.
2. When it uses a new member of the game, build it against the installed game and write the stubs
   again:

   ```
   dotnet build managed -c Release -p:GameFolder="<RimWorld folder>" -o out
   dotnet run --project stubgen -- write out/paradox_rimworld_managed.dll "<RimWorld folder>" stubs
   ```

3. Build with the stubs and check the result against the installed game, also after every update of
   the game. It compiles every method and names each member that is gone:

   ```
   dotnet run --project stubgen -- check <build>/plugins/rimworld/managed/paradox_rimworld_managed.dll "<RimWorld folder>"
   ```

## Rules

- The game's files are only read. None of them, and no code of the game, goes into this repository.
- Everything runs on the game's main thread. A cheat that fails is logged once and leaves the others
  alone.
- Everything ends by itself when Paradox goes away, and nothing works while the Multiplayer mod is in
  a session.
