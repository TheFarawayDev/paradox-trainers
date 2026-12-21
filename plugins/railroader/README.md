# Railroader: the in-game helper

Railroader is a Unity game on the Mono runtime: its code is compiled while it runs, so there is nothing
for signatures to find. This helper runs inside the game instead and calls the game's own classes by
name. The cheat file `games/railroader/trainer.json` talks to it through a shared block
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
Unity's main thread by waiting for the next frame there (`Canvas.willRenderCanvases` and
`Application.onBeforeRender`, whichever comes first).
From there it posts its frame function to Unity's queue again each frame. Nothing of the game is patched.

## Changing a cheat

1. Edit `managed/`. An id is registered once (`Flag`, `Button`, `Number`, `Setting`, `Times`,
   `Choice`) and has an entry of the same name in `games/railroader/trainer.json`; the test
   `railroader_ids` compares both.
2. When it uses a new member of the game, build it against the installed game and write the stubs
   again. `<Managed>` is the folder `Railroader_Data/Managed` of the game:

   ```
   dotnet build managed -c Release -p:GameFolder="<Managed>" -o out
   dotnet run --project stubgen -- write out/paradox_railroader_managed.dll "<Managed>" stubs
   ```

3. Build with the stubs and check the result against the installed game, also after every update of
   the game. It compiles every method and names each member that is gone:

   ```
   dotnet run --project stubgen -- check <build>/plugins/railroader/managed/paradox_railroader_managed.dll "<Managed>"
   ```

## Rules

- The game's files are only read. None of them, and no code of the game, goes into this repository.
- Everything runs on the game's main thread. A cheat that fails is logged once and leaves the others
  alone.
- Everything ends by itself when Paradox goes away, and held values are put back (`Keep`).
- Cheats are off while the game is joined to, or hosts, a multiplayer game.
