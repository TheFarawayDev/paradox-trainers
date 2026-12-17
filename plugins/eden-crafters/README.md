# Eden Crafters: the in-game helper

Eden Crafters runs on Java, which makes its code while the game runs, so there is nothing for
signatures to find. This helper runs inside the game instead. The cheat file
`games/eden-crafters/trainer.json` talks to it through a shared block (docs/platform/CHEAT_FILE.md,
"In-game helpers").

```
java/      the helper. Names.java: finds the game's hidden names by what the code does. ClassFile.java:
           reads a class and puts a call in front of a method. Game.java: the game's classes and the
           list of changed methods. Hooks.java: what those methods ask. Host.java: the block, the slots
           and the frame loop. Cheats.java: what each cheat does.
native/    the DLL the engine loads; it carries the helper inside and starts it in the game's Java
test/      checks
```

The normal build (`build.ps1`) needs a Java development kit (17 or newer) but not the game.

## How it works

1. The DLL waits for the game's Java, then defines the helper's classes next to the game's own.
2. The helper reads the game's classes, finds the names it needs, and gives 9 of them back to Java with
   a question at the start of some methods: "is this free just now?". With every switch off the answer
   is no, and the game does what it always did.
3. Everything else happens once a frame on the game's main thread.

## Changing a cheat

1. Edit `java/`. An id is registered once (`flag`, `button`, `number`, `setting`, `choice`) and has an
   entry of the same name in `games/eden-crafters/trainer.json`; the test `eden_crafters_ids` compares
   both. The test `eden_crafters_start` loads the DLL into a small Java program.
2. Most of the game's names are hidden and change with every build. Never write one down: describe in
   `Names.java` what the member does. `paradox-re java` shows the classes.
3. Check the result against a copy of the game's jar (copy it and name it `game.jar`), also after every
   update of the game. It starts nothing; it names what is gone and has Java verify every change:

   ```
   java -cp "<build>/plugins/eden-crafters/helper.jar;<build>/plugins/eden-crafters/checks" paradox.eden.CheckGame game.jar
   ```

   A cheat whose member or method is gone is greyed out; the others go on working.

## Co-op

There is no sync layer. Cheats ask for things the way the game itself does (give, pay, set a value of the
world), and the game tells everyone.

- Your own player, bag, building and crafting: for the host and for guests.
- The planet, machines, vehicles and saves: only for the host, whose game runs them. For a guest these
  are greyed out.

## Rules

- The game's files are only read. None of them, and no code of the game, goes into this repository.
- A cheat that fails is logged once and leaves the others alone.
- Everything ends by itself when Paradox goes away.
