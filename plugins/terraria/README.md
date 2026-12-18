# Terraria: the in-game helper

Terraria is a 32-bit game on the .NET Framework 4: its code is compiled while it runs, so there is
nothing for signatures to find. This helper runs inside the game instead and calls the game's own classes
by name. The cheat file `games/terraria/trainer.json` talks to it through a shared block
(docs/platform/CHEAT_FILE.md, "In-game helpers").

```
managed/   the helper (C#, .NET Framework 4.8). Host.cs: the block, the slots and the frame loop. Keep.cs:
           values that are held for a while and put back. Cheats*.cs: what each cheat does. Hidden.cs: the
           private members it needs, and every member whose type comes from XNA, by name.
native/    the 32-bit DLL the engine loads (built by ../../x86); it starts the helper in the game's runtime
stubs/     names and shapes of the game members the helper uses, without any code of the game
stubgen/   writes the stubs, and checks the helper and the cheat file
```

The normal build (`build.ps1`) needs the .NET SDK but not the game: it compiles against `stubs/`. The
helper is a file of its own, `paradox_terraria_managed.dll`, next to `paradox_terraria.dll`.

## How it gets in

The engine loads `paradox_terraria.dll` into the game with the game's own 32-bit `LoadLibraryW`. The DLL
waits until the game's runtime is loaded and its window is up, then asks the runtime
(`ICLRRuntimeHost::ExecuteInDefaultAppDomain`) to call `Host.Start` with the address of the block.
`Start` waits until the game has made `Main.instance`, then adds itself to
`Main.OnTickForThirdPartySoftwareOnly`, an event the game raises on its main thread once per update for
software like this. Nothing of the game is patched.

## Changing a cheat

1. Edit `managed/`. An id is registered once (`Flag`, `Button`, `Number`, `Setting`, `Choice`) and has an
   entry of the same name in `games/terraria/trainer.json`; the test `terraria_ids` compares both.
2. When it uses a new member of the game, build it against the installed game and write the stubs again.
   `<Game>` is the game's folder:

   ```
   dotnet build managed -c Release -p:GameFolder="<Game>" -o game
   dotnet run --project stubgen -- write game/paradox_terraria_managed.dll "<Game>/Terraria.exe" stubs
   ```

   A member whose type comes from XNA (a `Vector2`, say) cannot be in the stubs; reach it through
   `Hidden.cs`, by name, and `write` says which one it is.
3. Build with the stubs, then check that both builds use the game in exactly the same way, also after
   every update of the game (build the game one again first):

   ```
   dotnet run --project stubgen -- check <build>/plugins/terraria/managed/paradox_terraria_managed.dll game/paradox_terraria_managed.dll
   ```

## Rules

- The game's files are only read. None of them, and no code of the game, goes into this repository.
- Everything runs on the game's main thread. A cheat that fails is logged once and leaves the others
  alone.
- Everything ends by itself when Paradox goes away, and held values are put back (`Keep`).
- In a multiplayer game the helper turns every cheat off and says so (`multiplayer: "blocked"`).
