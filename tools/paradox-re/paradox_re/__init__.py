"""Paradox RE - game-agnostic memory research toolkit of Paradox Trainers.

Finds game values in a running x64 Windows process, narrows them down, finds stable pointer paths
from a module base, finds the code that reads/writes them, builds robust AOB signatures with resolve
steps and writes ready-to-use sigs.ini entries; after a game update it re-finds broken signatures.

Core modules (shared, see CONTRACTS.md):
    process   Process: open, modules, regions, read/write, typed values, pointer chains
    types     ValueType: i8 u8 i16 u16 i32 u32 i64 u64 f32 f64
    pe        PEImage: PE32+ mapping (from file or from a running process)
    sigsfile  SigsFile / SigEntry: lossless sigs.ini read/write
    sigdsl    Pattern + resolve DSL (port of the trainer's sigs.cpp)
    native    optional C accelerator loader (native/pre_native.dll)
    util      tables, hex formatting, CLI plumbing
Feature modules: scan, pointers, access, sigmaker, updater.
Product layer: cli (command line, --profile), wizard (the guided 'find'), profiles (game settings).

Command line:  python -P -m paradox_re <command> ...   (or paradox-re.cmd)
"""
__version__ = "0.1.0"
__all__ = ["__version__"]
