# Hacknet: the in-game helper

Hacknet is a 32-bit game on the .NET Framework 4: its code is compiled while it runs, so there is nothing
for signatures to find. This helper runs inside the game instead and calls the game's own classes by name.
The cheat file `games/hacknet/trainer.json` talks to it through a shared block
(docs/platform/CHEAT_FILE.md, "In-game helpers").

```
managed/   the helper (C#, .NET Framework 4.8). Host.cs: the block, the slots and the frame loop. Keep.cs:
           values that are held for a while and put back. Cheats*.cs: what each cheat does. The game's
           members are found by name while it runs, so nothing of the game is needed to build it.
native/    the 32-bit DLL the engine loads (built by ../../x86); it starts the helper in the game's runtime
check/     compares the members the helper names with an installed game, and its ids with the cheat file
```

The normal build (`build.ps1`) needs the .NET SDK but not the game. The helper is a file of its own,
`paradox_hacknet_managed.dll`, next to `paradox_hacknet.dll`.

## How it gets in

The engine loads `paradox_hacknet.dll` into the game with the game's own 32-bit `LoadLibraryW`. The DLL
waits until the game's runtime is loaded and its window is up, then asks the runtime
(`ICLRRuntimeHost::ExecuteInDefaultAppDomain`) to call `Host.Start` with the address of the block.
A session of the game raises `OS.UpdateSubscriptions` on its main thread once per update; the helper adds
itself there, and again when another session is opened. Nothing of the game is patched.

## Changing a cheat

1. Edit `managed/`. An id is registered once and has an entry of the same name in
   `games/hacknet/trainer.json`; the test `hacknet_ids` compares both.
2. Check the result against the installed game, also after every update of the game. It names each member
   that is gone:

   ```
   dotnet run --project check -- game <build>/plugins/hacknet/managed/paradox_hacknet_managed.dll <Hacknet.exe>
   ```

## Rules

- The game's files are only read. None of them, and no code of the game, goes into this repository.
- Everything runs on the game's main thread. A cheat that fails is logged once and leaves the others alone.
- Everything ends by itself when Paradox goes away, and held values are put back (`Keep`).
- Cheats are off in a multiplayer match.
