# Supreme Ruler 2030 reverse-engineering notes

Static analysis of SupremeRuler2030.exe (x64, image base 0x140000000, no ASLR). Verified findings; RVAs relative to image base. Raw data: re_findings.json.

## fieldtable

VERIFICATION RESULT. I re-scanned all 28 signatures. Each matches exactly once, except the two that are documented as 2-match (the treaty and type-switch sigs), and each resolves to the claimed RVA. I re-read the parser, section handler, serializer entry, CVP/UNITS/OOB/PEOPLE/TREATIES/REGIONPRODUCTS cases, the treasury/products cheats and the treasury descriptor block in func_4400. The core claims hold. Corrections:
(a) The "Sync Error in Entry ..." strings ARE in the binary as ASCII. They are just missing from the tool's string index. Locations: 0xCD6470 (plain), 0xCD63F0 (CPlayer variant), 0xCD63A0 ("Sync Error # Entries ..."), 0xCD6390. All are referenced in func_6CB615 at 0x6CB693 / 0x6CB71C / 0x6CB639. That code compares two per-entry BYTE checksum arrays. "Type" is a checksum category (type 3 = CPlayer: entry/6 = playnum, entry%6 = section). It is NOT the field-table type code. So the conclusion that the descriptor tables are not used for MP checksums still stands.
(b) CRegion+4 (u16) is the region's index in g_RegionList. func_BFB070 rebuilds the list: list[0] = slot[0], then for each slotted region it does ++[0x18494D8], region->listIndex(+4) = idx, list[idx] = region. +8 (u16) is the scenario CVP id.
(c) The player region pointer 0x18495F8 is always assigned as g_RegionList[0x18494E0] (5217CC, 67B06C, 72A5FB). 0x18494EC is written with the same index alongside it.
(d) The regionId sig offset was wrong: the movzx is at match+0x1E and its disp8 is at match+0x21, not match+0x1C.
(e) Several original sigs embed the very literal they "resolve" (e.g. 40 9D F1 01, 20 0D 75 00, A4 4D 01 00). Those break exactly when the offset changes on a patch. I added wildcarded, verified-unique alternatives.
(f) 338 of the 933 descriptor names (all of GMC/OPTIONS and others) carry a trailing ':' (e.g. "fogofwar:", "gamespeed:"). Runtime name lookup must use the exact string, or strip ':'.

WHAT THE TABLES ARE. func_4400 is the C++ dynamic initializer for g_FieldTables[92][512] at RVA 0xD06CE0 (entry 0x20 bytes, table 0x4000 bytes, last byte 0xE76CDF). Entry layout, confirmed from the parser (rsi = entry+0x10):
- +0x00 char* name (NULL = positional column; "" = continuation)
- +0x08 int32 type (0 terminates a table)
- +0x10 int64 offset
- +0x18 uint32 bitmask (type 8; the parser uses mask<<i for arrays)
- +0x1C uint32 count (0/1 = scalar; cmovl to at least 1)

Table 0 (static .data) holds the section keywords, and the index is the section id: 0 END, 2 UNITS, 3 TERRAIN, 5 LOCALIZE, 6 GMC, 7 OOB, 8 OOF, 9 CVP, 21 RAWPROD, 23 WMDATA, 30 RTREATIES, 31 RTREATIESTEXT, 32 WTREATIES, 33 WTREATIESTEXT, 34 WMVOTES, 36 PEOPLE, 39 TTR, 45 NEWSITEMS, 47 SAV, 51 OPTIONS, 55 REGIONPRODUCTS, 65 REGIONSCEN, 66 CVPREL, ... 90 NAVALTRANSIT (entry 91 is ""). func_4400 fills tables 2..91 with offsetof() values computed via dummy pointer globals (mov rax,[DUMMY]; add rax,imm; sub rax,[DUMMY]). I re-verified this for treasury: 0x19E2D..0x19E59 writes name 0xCD3A18, type 0xA and offset 0x14B88 into entry 0xD2AF80 = CVP#21. There is no ASLR (DllCharacteristics 0x8120, no DYNAMIC_BASE), but the trainer should still compute the base from the module handle.

TYPE CODES. Re-derived from jump table 0x69027C (and the continuation copy at 0x6902A4):
- 1 -> func_3CA70, dword
- 2 -> func_3CB70 (strtoul-style), dword
- 3 -> float
- 4 -> free old string, then func_3CBF0, qword char*
- 5 -> func_3C9F0, byte
- 6 -> func_3CA70, word
- 7 -> func_3CB70, word
- 8 -> bool via func_3C950: or/and-not of mask<<i
- 9 -> func_3CA70, low byte
- 10 -> float widened to double (cvtss2sd, movsd)

The signedness of 5 vs 9 and of 6 vs 7 is inferred only from which converter is called; the stores themselves are identical.

RUNTIME USE. The only rip-relative refs into 0xD06CE0..0xE76CE0 outside func_4400 are in func_68FC60 (parser) and func_692CF8 (serializer). The only image-relative disp refs are four in func_68FC60. I re-verified this with a decoded-instruction scan.
- Parser callers: 3D2E5, 535C50, 68CEC0 (Localize), 68CFE6 (HAPX), 6934B0 (scenario), BE81D0 (maps).
- Writer callers: 68D100, 6933D0 (registry/options), BE82B0.

The tables drive text data, scenario, INI and GUI I/O. The offsets are the live in-memory layout, e.g. the cheat treasury does addsd on [player+0x14B88].

SECTION HANDLER func_6905F0. It switches on sectionId-2 (jump table 0x692B68):
- CVP case 0x690928: id->slot map u16 at world+0xB11AEC (world = 0x17C9020), slot counter 0x18494D4 (max 0x3FF), new(0x1BDD8) + ctor 0x693A70 (plain zeroing, no vtable), slot array world+0x74ED20, sets u16 [region+8] = id.
- UNITS 0x690631: id 1..0x55EF into [0x1849610] + id*0x168.
- OOB/OOF 0x6907FD: new(0x260), vtable 0xC75028; [unit+0x18] = ++[0x1849584] | 0x80000000; +0x1E = hdrId%100; +0x2B = hdrId/100.
- RTREATIES 0x6913FB: [0x1F17CB8] + id*0x20.
- WTREATIES 0x69142F: [0x1F17CC0] + id*0x20.
- WMVOTES 0x691463: [0x1F17CC8] + id*0x18.
- PEOPLE 0x69149F: [0x1F27D58] + id*0xC8, writes id at +0.
- REGIONPRODUCTS 0x691EAE: product 0..11 at region + 0x14DA4 + p*0x150.

HOW THE TRAINER SHOULD USE THIS:
1. Resolve g_FieldTables via the serializer lea sig.
2. Find the section by name in table 0, and the field by exact name in table[sec].
3. Read the offset, type, mask and count at runtime.
4. Get region pointers from g_RegionList (0x1F19D40) [0..[0x18494D8]], with the player's index at 0x18494E0 or the pointer at 0x18495F8.

For MP sync, address regions by the stable CVP id (+8). Do not use the list index (+4) or the slot, because they depend on load order and are rebuilt by func_BFB070. Unit ids (+0x18 of CUnit) come from the counter 0x1849584, which MP code also bumps (func_6C87B7 at 0x6C87EB).

| name | kind | rva | struct+off | type | conf |
|---|---|---|---|---|---|
| g_FieldTables (descriptor tables [92][512] x 0x20; table 0 = section keywords) | global | 0xD06CE0 |  | struct {char* name; int32 type; int32 pad; int64 offset; uint32 mask;  | high |
| func_4400 field-descriptor static initializer | function | 0x4400 |  | func(void) -> void | high |
| DataFile_ParseSections (table-driven text parser) | function | 0x68FC40 |  | func(rcx=CParseCtx* {+0 tokenizer*, +8 int sectionId, +0xC int headerA | high |
| DataFile_SectionHandler (record alloc/finalize; edx=1 begin, 2 end record, 3 end section) | function | 0x6905F0 |  | func(rcx=CParseCtx*, edx=phase) -> HRESULT | high |
| DataFile_WriteSection (serializer; writes '&&%s' then fields) | function | 0x692CE0 |  | func(rcx=CParseCtx*) -> HRESULT | medium |
| Descriptor type-code switch (parser) | constant | 0x68FE40 |  | type codes: 1 int32, 2 uint32(strtoul), 3 float, 4 char*, 5 uint8, 6 i | high |
| Region pointer list by index (g_RegionList[idx], idx 0..[0x18494D8]) | global | 0x1F19D40 |  | CRegion*[1024] (= world 0x17C9020 + 0x750D20) | high |
| Region list rebuild function (assigns CRegion+4 list index) | function | 0xBFB070 |  | func(rcx=world 0x17C9020) -> void | high |
| Local player region index (into g_RegionList) | global | 0x18494E0 |  | int32 | high |
| Player region pointer | global | 0x18495F8 |  | CRegion* | high |
| Region list max index (inclusive) | global | 0x18494D8 |  | int32 | high |
| Region slot array and id->slot map (world object 0x17C9020) | global | 0x1F17D40 |  | CRegion*[1024] at world+0x74ED20; u16 idToSlot[0x3264] at world+0xB11A | high |
| CRegion struct size + constructor | struct_size | 0x693A70 | CRegion (dummy base .data_F3C8D0)+0x1BDD8 | size | high |
| CRegion.listIndex (index into g_RegionList) | field_offset |  | CRegion (F3C8D0)+0x4 | uint16 | high |
| CRegion.regionId (scenario CVP id) | field_offset |  | CRegion (F3C8D0)+0x8 | uint16 | high |
| CRegion.treasury | field_offset |  | CRegion (F3C8D0)+0x14B88 | double | high |
| CRegion.civapproval | field_offset |  | CRegion (F3C8D0)+0x14B04 | float | high |
| CRegion.milapproval | field_offset |  | CRegion (F3C8D0)+0x14B08 | float | high |
| CRegion.loyalty | field_offset |  | CRegion (F3C8D0)+0x14B34 | float | high |
| CRegion.refpopulation | field_offset |  | CRegion (F3C8D0)+0x14B48 | float | medium |
| CRegion.gdpc | field_offset |  | CRegion (F3C8D0)+0x14C50 | float | high |
| CRegion.defcon | field_offset |  | CRegion (F3C8D0)+0xA6D4 | int32 | high |
| CRegion.alertlevel | field_offset |  | CRegion (F3C8D0)+0x14CCC | float | high |
| CRegion.product[p] sub-record (12 products, stride 0x150; +0 = stock) | field_offset |  | CRegion (F3C8D0)+0x14DA4 | float at product+0 (stock); REGIONPRODUCTS columns at product+0x120/+0 | high |
| CRegion other CVP scalars (resolve by name) | field_offset |  | CRegion (F3C8D0)+0x14CD0 | float: techlevel 0x14CD0, inflation 0x14C60, unemployment 0x14B68, nat | high |
| Unit design array pointer (CUnitDesign[], stride 0x168, index = SR5ID 1..0x55EF) | global | 0x1849610 |  | CUnitDesign* (array base) | high |
| CUnitDesign key fields (positional, DEFAULT.UNIT header order) | field_offset |  | CUnitDesign (F3C880)+0x4C | name char* 0x0, ClassNum u8 0x8, YearAvail-1900 u8 0xA, Speed u16 0x2C | medium |
| CUnit (OOB/OOF battalion instance) size and fields | field_offset |  | CUnit (F3C8C8)+0x90 | vtable +0 (0xC75028); uniqueId u32 +0x18; designId u16 +0x1C; hdr%100  | medium |
| Unit unique-id counter (CUnit+0x18 = ++counter / 0x80000000) | global | 0x1849584 |  | int32 | medium |
| GMC game settings object (live) | global | 0x22D79D0 |  | struct GMC: gamespeed u8 +0x14, svictorycond u8 +0x15, difficulty u8[3 | high |
| CPerson array pointer (stride 0xC8, id at +0) | global | 0x1F27D58 |  | CPerson* base (index 1..[0x18490A0)-1) | high |
| Regional/world treaty definitions (RTREATIES [0x1F17CB8], WTREATIES [0x1F17CC0], stride 0x | global | 0x1F17CB8 |  | RTreaty* (u8 +0 packagedWith, u8 +1 filter, int16 +2 prereq, float +4  | medium |
| WMVOTES definitions pointer (stride 0x18, id 0..0x7F) | global | 0x1F17CC8 |  | WMVote* array base | medium |
| MP entry checksum compare / sync error reporter (not field-table based) | other | 0x6CB693 |  | code site: per-entry byte checksum compare; r12d = checksum type (3 =  | high |

Open questions:
- Is CRegion.refpopulation (0x14B48) the live population, or is it the double at 0x14C48 (no descriptor) that is read right after it at 0x4997B2? Needs a runtime check.
- What is the dword at CRegion+0? Code at 0x49978C treats 0 and 5 as special (inactive or eliminated status?). Not resolved statically.
- Names of the REGIONPRODUCTS columns (product+0x120/+0x124/+0x128) and of the other 0x150-byte product fields (production/demand/price). Shipped CVPs have empty REGIONPRODUCTS sections, so there is no header to name them. func_4DF5xx reads product+0x14 (0x14DB8), which is a candidate for production.
- What is the product-definition array at [0x1F17CE8] (stride 0x84)? Its +0x18 float gates 'cheat products' per product.
- The runtime region-relations matrix: CVPREL only fills a temporary vector at load. Not located here.
- Where is the global CUnit list? Units are registered by func_742D50 / func_7A2B00 at end of record. Also, does func_6C87B7 (which bumps unit-id counter 0x1849584) run in the MP message path? If so, the counter must stay in lock-step across peers.
- What does 0x18494EC (always written with the same value as the player index 0x18494E0) mean? Viewed/selected region vs controlled region?
- The MP checksum categories ('Type %d' in func_6CB615): which game data each type covers, and how the byte checksums are computed. Belongs to the MP-sync area.
- PEOPLE column names are only roughly aligned (44 header columns vs 29 entries). Low confidence.

## country

Verified, static only, SupremeRuler2030.exe v1348 (x64, image base 0x140000000). I re-scanned every signature: each matches exactly once and resolves to the claimed RVA. The one exception is the discovered-bitset signature, whose immediate is at match+38, not match+37. I re-read the disassembly behind each semantic claim. Corrections (details in each finding):
(a) Cheat arguments are parsed with strrchr, i.e. the text after the LAST space, not the first. func_C30620 is strrchr; func_C30750 is strstr; func_C540E0 is a case-sensitive strcmp.
(b) The relation arrays are the other way round from the original claim. The scenario &&CVPREL loader func_720C90 adds DipRel (record+0xC) to +0x16F10 and CivRel (record+0x10) to +0x15F10. So 0x16F10 = DipRel, 0x15F10 = CivRel, 0x17F10 = BelliRel.
(c) The product stockpile is confirmed by the debug string 'stock: %f, capacity: %f, demand: %f', which reads +0x14DA4/+0x14DB0/+0x14DB4 + i*0x150. Product order comes from Localize/LOCALEN/Variables.ini 'products' (the name pointers are at g_F3D080).
(d) The field-descriptor type codes were wrong. 'defcon' has type 1, not 2. Types 1 and 2 are both 32-bit ints, and 7 and 9 are unidentified.
(e) g_18495F8 is not always table[g_18494E0]: func_76CE50 and func_76D760 cycle it (and g_1849600) through other regions.
(f) g_1849020 is the current/active hex map. It is normally the same as *(world+0) but is switched at 0xBDD250/0xBDDE6A.

WORLD SINGLETON / REGION TABLES
- World object: .data 0x17C9020 (code does lea r15,[0x17C9020]). Its +0 qword is the main hex-grid pointer.
- +0x750D20 (= 0x1F19D40): Region*[1024] indexed by runtime index. [0] is the neutral/world region. Valid indices are 1..g_18494D8 inclusive.
- func_BFB070 registers regions: it walks CVP IDs 1..0x3263, does 'cmp edx,0x3FF; jge skip; inc edx', and sets word+4 = index. It also counts regions with no flag 0x20 in +0xA0 and parentregion(+0x76) == 0 into g_18494DC. Finally it sets g_18494E0 = g_18494EC = (table[1] != 0).
- +0x74ED20 (= 0x1F17D40): Region*[0x400] slot table.
- +0xB11AEC (= 0x22DAB0C): u16[0x3264] map from CVP ID to slot.
- Lookup pattern used everywhere: if id < 0x3264 and map[id] != 0, use slot[map[id]]. Otherwise linear-scan table[0..count] for word+8 == id. id 0 gives table[0].
- Region records: calloc(0x1BDD8), then ctor func_693A70.
- Header: dword +0 state (0 unused; cheat loops skip 0 and 5; func_76CE50 looks for state 2); u16 +4 runtime index; u16 +8 CVP ID; byte +0x1C govtype; u16 +0x76 parentregion; u16 +0x88 federalregion; u16 +0x8C master/colonizer index (0 = independent); dword +0xA0 flags (type-8 descriptor bits); int +0x1BD90 player-slot index into world+0x77EF68 (stride 0x38, byte 2 = human slot).
- Bitset fields (+0xA600, +0x1A3B0+t*8, +0x1A800, +0x1A808, tech+0x50, ...) are qword pointers to 0x80-byte bitsets. They are allocated lazily by the game (calloc via func_C2F760(0x80)) and may be NULL. A trainer must allocate them itself or skip.

LOCAL PLAYER
- g_18494E0 (int): local/controlled region index.
- g_18495F8: Region* of the region being acted on. Normally table[g_18494E0], but func_76CE50 and func_76D760 iterate it over regions (state == 2) or set it to table[0].
- g_18494EC / g_1849600: the human's own region index and pointer. In MP, func_4C4DB0 also accepts commands whose source is g_18494EC or a puppet of it.
- g_178438C: UI-selected region index, the default target for colonize, annex, liberate, revolt, love, hate and treaty.
- g_1784318..0x178433F: a HexRef for the hex under the cursor {grid*, hex16*, a*, b*, int16 x, int16 y, int idx}. 'cheat becomeregion' and 'cheat approval' default to the owner region of *(u16*)g_1784320, and spawnunit uses the packed x/y at g_1784338.

FIELD-NAME TABLES
- func_4400 builds one 0x4000-byte descriptor table per scenario section at 0xD06CE0 + sectionIdx*0x4000. Section 9 is 'CVP', the region table, at 0xD2ACE0..0xD2B980 (0x20 bytes per entry).
- Entry layout: char* name @0; int type @8; qword offset @0x10 (the init code computes base+off-base with template g_F3C8D0); dword @0x18 = bit mask for type 8 (e.g. nocapland: off 0xA0, mask 4), otherwise 0; dword @0x1C = count for arrays.
- Type codes: 1 and 2 are 32-bit ints (defcon is 1; regioncolor and electiondate are 2); 3 float; 4 string; 5 byte; 6 int16; 8 bitflag; 10 double; 7 and 9 unknown.
- The table is zero in the file and filled at runtime, so walk it by name after init.

KEY OFFSETS
- treasury double +0x14B88.
- civapproval / milapproval float +0x14B04 / +0x14B08.
- refpopulation +0x14B48, poptotalarmy +0x14B60, popminreserve +0x14B64.
- GDP total double +0x14C48; gdpc float +0x14C50.
- defcon int32 +0xA6D4.
- techlevel float +0x14CD0.
- capital x/y int16 +0xA618 / +0xA61A.
- Per-product block i (stride 0x150): stock +0x14DA4, capacity +0x14DB0, demand +0x14DB4. Products: 0 Agriculture … 10 Military Goods; slot 11 is normally disabled by WMData.
- Relations float[1024]: DipRel +0x16F10, CivRel +0x15F10, BelliRel +0x17F10.
- At-war bitset ptr +0xA600. The CVPREL loader sets it (together with +0x100) when Treatynum == -1.
- Treaty bitset ptrs +0x1A3B0 + treatyId*8.
- Discovered / known bitsets +0x1A800 / +0x1A808.
- AI-init bytes +0xA9FC..+0xA9FF.

CHEAT CONSOLE
- func_5232A0(this = &g_1784310, const char*). The only caller is the console edit box in func_66112A at 0x665371; no lowercasing happens there.
- First instruction: return if byte g_F39674 (MP flag) != 0.
- Ungated after that: allowcheats (or g_22D79EC, 0x40), uniquesaves (or g_F3AF80, 0x100000), log on/off, mpsynccheck (g_F3968A = 1, logging on), cleanreg, the output* dumps, and devcheat (sets 0x40 itself).
- Everything from 'cheat onedaybuild' on requires bit 0x40 of g_22D79EC. That bit is cleared at 0x72823A on game start/load.
- Matching uses strcmp for exact commands and strstr for commands with arguments. The argument is strtol(strrchr(cmd,' ')+1), via func_529480 or inline.
- Toggle bits: g_F3AF80 (0x2 allunit, 0x4 onedaybuild, 0x8 endday, ...), g_F3AF88 (0x400 dipaccept), g_F3AF84 (0x40000000 for '007'), g_F3AF70 (0x20000 fullmapshow).

ACTIONS
- Colonize func_7680C0; annex = per-hex func_736FB0; liberate func_766B40; revolt func_766450; treaty func_701AA0; spawn func_793CA0.
- Tech: set the bit in *(tech+0x50) and, for research-list nodes, call func_721440(node, 1, 0x8000000, 1). Then call func_BFB220(&world, -1).

MP-RELEVANT
- func_4C4D70 builds a 0x58-byte command (magic 0x20001, type @8, timestamp @0xC, src u16 @0x10, player byte @0x12, seq @0x14, target @0x20).
- func_4C4DB0(msg, broadcast) rules:
  - Always accepts src == g_18494E0.
  - In SP, accepts anything.
  - In MP, accepts src == g_18494EC or a region whose master is it.
  - Otherwise it requires byte g_230F361 (probably the host flag) and rejects sources whose slot byte == 2 (human) unless they are a puppet of a non-human master.
  - It then broadcasts through func_C182B0 if MP && broadcast, executes locally via func_4C5020(msg, 0), and notifies observers under the critical section g_22D77A0.
- Cheats worldwar and saddam use type 0xB1 (declare war); revolt uses 0xC6 and 0xB1. Everything else is a raw local write and would desync in MP.

| name | kind | rva | struct+off | type | conf |
|---|---|---|---|---|---|
| g_LocalPlayerRegionIndex (g_18494E0) | global | 18494E0 |  | int32 (runtime region index) | high |
| g_CurrentRegionPtr (g_18495F8) | global | 18495F8 |  | ptr Region* | high |
| g_OwnRegionIndex / g_OwnRegionPtr (g_18494EC / g_1849600) | global | 18494EC |  | int32 index; companion Region* at RVA 0x1849600 | medium |
| g_SelectedRegionIndex (g_178438C) | global | 178438C |  | int32 region index (UI selection) | medium |
| World singleton base (g_17C9020) | global | 17C9020 |  | static object: +0 main HexGrid*; +0x74ECC8 WMData*; +0x74ED20 slot tab | high |
| Region pointer table (g_1F19D40) | global | 1F19D40 |  | Region* [1024] (stride 8), indexed by runtime index; [0] = neutral/wor | high |
| Region count / max index (g_18494D8) | global | 18494D8 |  | int32 (highest valid index, inclusive; max 0x3FF) | high |
| Region ID -> slot map and slot table | global | 22DAB0C | World+B11AEC | uint16[0x3264] CVP ID -> slot; slot table Region*[0x400] at RVA 0x1F17 | high |
| Region struct size and constructor | struct_size | 693A70 | Region+1BDD8 | size 0x1BDD8; func_693A70(Region* this) ctor | high |
| Region header fields (state/index/ID/govtype/parent/master) | field_offset |  | Region+0x0 / 0x4 / 0x8 / 0x1C / 0x76 / 0x8C | +0 int32 state (0 unused, 5 skipped by cheat loops, 2 looked for by th | high |
| CVP field descriptor table (name -> offset, built by func_4400) | global | D2ACE0 | FieldDesc[]+20 | struct {char* name; int32 type; int32 pad; int64 offset; int32 mask_or | high |
| Region.treasury | field_offset |  | Region+14B88 | double | high |
| Region.civapproval / milapproval | field_offset |  | Region+14B04 / 14B08 | float 0..1 | high |
| Region.population (refpopulation) and army/reserve pops | field_offset |  | Region+14B48 / 14B60 / 14B64 | float | high |
| Region.GDP total / GDP per capita | field_offset |  | Region+14C48 / 14C50 | double total GDP @0x14C48; float GDP/c @0x14C50 | high |
| Region.defcon | field_offset |  | Region+A6D4 | int32 (1..5) | high |
| Region per-product stock / capacity / demand | field_offset |  | Region+14DA4 / 14DB0 / 14DB4 + i*0x150 | float[12] each, stride 0x150; i = 0 AGRICULTURE, 1 RUBBER, 2 TIMBER, 3 | high |
| Product name table g_F3D080 | global | F3D080 |  | char*[14] product names (runtime-filled from Variables.ini 'products') | medium |
| Region.techlevel | field_offset |  | Region+14CD0 | float | high |
| Region relation arrays (DipRel / CivRel / BelliRel) | field_offset |  | Region+16F10 (DipRel) / 15F10 (CivRel) / 17F10 (BelliRel) | float[1024] each, indexed by the other region's runtime index | medium |
| func_720C90 ApplyScenarioRelation (CVPREL record) | function | 720C90 |  | func(rcx=Region* owner, rdx=rec* {int ownerId, relId, treaty, float di | medium |
| Region at-war bitset | field_offset |  | Region+A600 | ptr to uint64[16] bitset (bit = region index); may be NULL | high |
| Region treaty bitsets | field_offset |  | Region+1A3B0 + treatyId*8 | ptr to bitset per treaty ID (rtreaties.csv IDs, e.g. 6 = Peace); may b | medium |
| Region discovered / known region bitsets | field_offset |  | Region+1A800 / 1A808 | ptr to 1024-bit bitset (lazily calloc'd 0x80 by func_C2F760) | medium |
| Region capital hex | field_offset |  | Region+A618 | int16 x @0xA618, int16 y @0xA61A (packed int32) | high |
| Region AI-init bytes and player slot | field_offset |  | Region+A9FC..A9FF / 1BD90 | 4 bytes (AI init levels, 0 or 100); int32 player slot index into world | medium |
| Cursor HexRef (g_1784318; hex16* at g_1784320, packed x/y at g_1784338) | global | 1784318 |  | struct {HexGrid* grid; u16* hex16; void* a; void* b; int16 x; int16 y; | medium |
| Cheat dispatcher: ExecuteConsoleCommand func_5232A0(this=&g_1784310, const char* cmd) | function | 5232A0 |  | func(rcx=&g_1784310 game/UI object, rdx=const char* command) -> void | high |
| MP flag g_F39674 (cheat gate #1) | global | F39674 |  | byte (1 = multiplayer session) | high |
| Cheats-enabled bit (allowcheats) in g_22D79EC | global | 22D79EC |  | dword flags; bit 0x40 = cheats allowed | high |
| Cheat toggle flags g_F3AF80 | global | F3AF80 |  | dword bitfield: 0x2 allunit, 0x4 onedaybuild, 0x8 endday, 0x10 eventno | high |
| g_DipAcceptFlags g_F3AF88 (dipaccept/mutualdef/democracy) and g_F3AF84 (007) | global | F3AF88 |  | dword bitfield: F3AF88 0x400 = dipaccept, 0x80 = mutualdef, 0x1 = demo | high |
| fullmapshow flag g_F3AF70 bit 0x20000 | global | F3AF70 |  | dword bitfield (0x20000 = reveal map); map view object ptr at RVA 0xF3 | high |
| instantwin globals (g_1849508 game-over flag, g_1849510 winner bitset) | global | 1849508 |  | int32 flag; ptr bitset at 0x1849510 | high |
| Game day counter g_18494C4 | global | 18494C4 |  | int32 (current game day) | medium |
| Technology table (g_1849620 array ptr, g_1849098 count) | global | 1849620 | Tech+88 | ptr to Tech[count], stride 0x88: +1 byte level, +0x50 ptr to owning-re | high |
| func_721440 SetNodeFlag (complete research) | function | 721440 |  | func(rcx=ResearchNode*, dl=wordIndex, r8d=mask, r9b=set) -> void | high |
| func_BFB220 World::Recalc(-1) | function | BFB220 |  | func(rcx=&world(0x17C9020), edx=-1) -> void | medium |
| func_7680C0 Region::Colonize(targetIdx) | function | 7680C0 |  | func(rcx=Region* colonizer, edx=int targetRegionIndex, r8b=1) -> void | high |
| func_736FB0 Hex::SetOwner (annex / map paint) | function | 736FB0 |  | func(rcx=HexRef* {+0 grid*, +8 hex16*, +0x10 &a[i], +0x18 &b[i], +0x20 | high |
| Active hex map pointer g_1849020 | global | 1849020 |  | ptr HexGrid: +0 hex array (16 B/hex, u16 owner region index at +0), +8 | medium |
| func_766B40 Region::Liberate | function | 766B40 |  | func(rcx=Region* target, edx=u16 target->master(+0x8C), r8b=1, r9d=-1, | medium |
| func_766450 Region::SpawnRebelRegion (revolt) | function | 766450 |  | func(rcx=Region*, dl=0/1, r8d=packed capital hex (+0xA618), r9d=4) ->  | medium |
| func_701AA0 SetTreaty | function | 701AA0 |  | func(rcx=Region* a, dl=bool side, r8d=int treatyId, r9b=bool enable, [ | medium |
| Command message ctor func_4C4D70 and post func_4C4DB0 (game-native, MP-broadcast) | function | 4C4DB0 | CmdMsg+58 | ctor func(rcx=msg(0x58), edx=type, r8w=srcRegionIdx) -> msg; post func | high |
| func_793CA0 SpawnUnit | function | 793CA0 |  | func(rcx=Region* owner, edx=unitDesignId (1..0x55EF), r8d=count, r9d=p | medium |
| func_75EB20 Region::RecalcPopulation | function | 75EB20 |  | func(rcx=Region*) -> void | low |
| func_521760 SetLocalPlayerFromSlot | function | 521760 |  | func(rcx=&g_1784310, edx=playerSlot) -> void | medium |
| func_729530 SetGameMode (sets MP flag) | function | 729530 |  | func(rcx=this, edx=mode) -> ...; modes 3, 4 and >5 => g_F39674 = 1; mo | high |
| WMData object ptr g_1F17CE8 | global | 1F17CE8 |  | ptr (world+0x74ECC8). Per-product records at +0x18 + i*0x84: +0 (abs 0 | medium |
| mpsynccheck debug flag g_F3968A | global | F3968A |  | byte (1 = MP sync-check diagnostics requested) | low |

Open questions:
- DipRel=+0x16F10 / CivRel=+0x15F10 rests on the CVPREL record field order {ownerId, relId, treaty, f@0xC, f@0x10, f@0x14} matching the documented column order. The CSV parser that fills the records (section index 66 'CVPREL', array at scen+0x833860) was not located. Confirm at runtime against the diplomacy screen.
- Region state values: 0 = unused and 5 is skipped by cheats. func_76CE50/76D760 look for state 2 when they move g_18495F8/g_1849600 to another region (hot-seat or observer?). The full state enum is unconfirmed.
- g_230F361 (the MP 'accept non-own commands' gate in func_4C4DB0) is probably 'is host' but was not confirmed. Slot byte value 2 is read as human-controlled.
- g_F3968A (mpsynccheck) has no rip-relative readers. Where it is consumed, and what diagnostics it enables, needs the MP/sync area.
- Liberate (func_766B40) -1/-1 arguments and revolt (func_766450) dl/r9d=4 semantics were not traced.
- Field-descriptor type codes 7 and 9, and the difference between types 1 and 2 (both 32-bit), are unresolved.
- func_BFB220 and func_75EB20: their exact recalculation scope is inferred from call context only.
- Bitsets (war, treaty, discovered, tech owners) are lazily allocated by func_C2F760(0x80). A trainer that writes them must allocate with the game's allocator, or with compatible calloc semantics if that is safe.

## mpsync

VERIFIER PASS. I re-scanned every signature from the original report with a script (scratch_mpsync_verify/v.py, v3-v5.py) and re-read all the core disassembly.
- All function, hook and global signatures match exactly once and resolve to the claimed RVAs.
- Two signatures were not unique or not patch-safe and are fixed: the CCommand layout signature matched both 4C4D20 and 4C4D70, and the PeerEntry signature hard-coded an image-relative imm32.
- The tail-jump hook signature depended on padding and the next function; it is replaced.
- No finding was refuted. Several semantics were corrected or upgraded (pause replication, cmd 0x8003, barrier behaviour, allocator, SyncCompare freeing). The open questions about the ack-interval config are resolved.

TRANSPORT (verified)
- The game uses legacy ISteamNetworking006 P2P plus ISteamMatchmaking009 lobbies. Interfaces are reached with SteamInternal_ContextInit (IAT 0xC56770) on 3-qword context blocks: E778C8 Networking, D05368 MatchMaking, D04040 User, D04058 Friends.
- Every send is SendP2PPacket(steamID, buf, len, 2 = Reliable, channel 0), vtable slot 0.
- The receive thread C1BA30 does the following in a loop:
  1. Sleep(10), then poll the stop event [230F568] with timeout 0.
  2. Check that byte [D01329] is set and that ISteamUser::BLoggedOn returns true.
  3. Loop over IsP2PPacketAvailable(&size, 0) and ReadP2PPacket(0x22F1C10, 0x1D4C0, &size, &steamID, 0).
  4. Store GetTickCount into session+0x294 (0x230F3A4).
  5. Reject packets with size < 8 or size > 0x1D4C0.
- Ids with (id & 0xFFFF0000) == 0x20000 go to 6CA370(session, pkt, senderSteamID, pkt, size).
- If sessionActive, ids 0x12001..0x12008 are handled through the jump table at C1BDB0:
  - 0x12001: client only. Requires sender == host CSteamID and size 0xC. Sets localSlot (must be <= 31).
  - 0x12002: client only. Requires sender == host and size 0x708. Copies 0x700 bytes into the peer table under CS session+0x2B8, then PostMessage(hwnd, 0x8000, 6).
  - 0x12004 / 0x12005: host only. Set / clear the ready bit of peer[pkt+8].+0x14, then re-broadcast the table. There is no bounds or sender check on the slot.
  - 0x12008: chat, handled by 6CA8E0.
- Only channel 0 is consumed, so a mod can use any other P2P channel freely.

SESSION
- g_NetSession is at 0x230F110. Fields:
  - +0x251 isHost
  - +0x29C sessionActive
  - +0x2A0 completed joins (set to 1 at C186A5, incremented when a 0x20004 join completes)
  - +0x2A4 localSlot
  - +0x2A8 byte
  - +0x2AC connected count
  - +0x2B0 max players (16)
  - +0x2B8 CRITICAL_SECTION
  - +0x2E0 PeerEntry* (static array 0x1F47F88, 32 entries of 0x38 bytes)
  - +0x2E8 host CSteamID
  - +0x320 lobby CSteamID
  - +0x458 receive-thread stop event
  - +0x460 SRLOG logger (enable byte at logger+0x1D4 = 0x230F744)
  - +0x5D8 HWND
- The ctor C1F790 registers Steam callbacks 337, 334, 1202, 1203, 333, 304, 505 and 506. It also stores CCallResult ids 0x201 (513), 0x1F8 (504) and 0x1FE (510) at +0x33C, +0x364 and +0x42C.
- Host create (C1B710) puts the host in slot 1. Slot 0 is reserved (state 5), because destination 0 means "all" and -1 means "host".
- Peer entry layout: +0 state (2 = connected), +1 flags (bit0 lagging, bit2 save transfer), +2 u16 country, +4 u64 SteamID, +0xC last acked tick, +0x14 ready flags, +0x18 name.

SEND
- C182B0(hdr, slot, includeSelf, extra, extraLen) concatenates [hdr+4] bytes of header with the extra bytes (temporary buffer from operator new) and sends:
  - slot 0: to every state==2 entry, skipping localSlot unless includeSelf.
  - slot -1: to the host CSteamID.
  - slot n: to peer[n] without checking its state.
- It returns E_FAIL if sessionActive == 0, or if extraLen != 0 and extra == NULL.
- C18430 sends to an explicit CSteamID.

LOCKSTEP
- g_Game is 0x1849028. Fields: +0x49C day, +0x4B0 max country index, +0x4B8 local country, +0x4C4 extra country id (purpose unknown), +0x524 tick (one per game minute), +0x528 lockstep delay, +0x530 minutes left (1440 per day), +0x560 sequence counter.
- AdvanceDays 76DE20(game, n): for each day it calls SimulateDay 7873E0 (skipped if [F3AF80] & 8), increments the day, resets minutes, calls 76E2B0 and posts 0x8002. Then it runs the MP autosave "%0.12s-MPA-%u"; with option F3AF7C & 0x100 only the host autosaves. Finally it tail-jumps to SendSyncChecksums 6CBB00 when isMultiplayer is set.
- Each tick in SimulateDay:
  1. Read the queue head [1F27E08] under CS 22D77A0 and release the lock.
  2. If cmd.execTick <= curTick, run CCommand_Execute 4C5020(cmd, 1) under CS 22D7958 (hook site 7875B7).
  3. Re-lock 22D77A0, unlink the node, then free the payload (+0x50), the 0x58-byte command and the 0x20-byte node with free C2F72C.
  4. After the simulation: inc tick and dec minutes (78B903).
  5. If event [F36630] is not signalled:
     - When tick % min(SysACKSlices [D001F8], delay/2) == 0, send {0x20005, 0x10, slot, tick} to all with includeSelf=1 (78B9CD).
     - Spin in the barrier 6CB300 (78BA36) with WaitForMultipleObjects. Every SysSleepSkipDef [D00200] iterations (0 means 120) it calls Sleep(SysSleepTurnprocDef [D001FC]).
- The barrier clears bit0 on every peer, then marks every connected peer except self with ack <\ tick - delay + 2 as lagging (bit0), and returns false if any were marked. It does not exit early.
- SysACKSlices, SysSleepTurnprocDef and SysSleepSkipDef are REG_DWORD values under HKCU\Software\BattleGoat\Supreme Ruler 2030. They are read by 39CE0 into the registry-config struct at D001A0 (+0x58, +0x5C, +0x60). Defaults: 15 (clamped to >= 1), 5, and 0.

COMMANDS
- 4C4D20(cmd, type) sets:
  - +0 = 0x20001, +4 = 0x58, +8 = type, +0x18 = 0
  - +0x10 = (u16) local country, +0x12 = (u8) localSlot
  - +0xC = curTick + delay
- 4C4DB0(cmd, broadcast) runs these steps:
  1. Validate a foreign country. An invalid one returns early without freeing the command, so always use your own country.
  2. Set seq +0x14 = (localSlot << 24) | ++[1849588].
  3. If broadcast and MP, C182B0(cmd, 0, 0, cmd+0x50, cmd+0x3C) sends the raw 0x58 bytes plus the payload to all other peers.
  4. Run the pre-pass 4C5020(cmd, 0).
  5. Allocate a 0x20 node (vtable CCCC70) and insert it into the list sorted by (execTick, seq) under CS 22D77A0. The head 1F27E08 is the smallest; 1F27E18 is the count.
- Receiver 6CA370 case 0x20001:
  - Requires size >= 0x58 and ([E9BE70] == 2 || [F39698] != 0).
  - Copies 0x50 bytes into a calloc'd command, resets +0x50, and copies the payload only if size >= 0x58 + len (otherwise len = 0).
  - Runs the pre-pass only for type & 0x8000, then does the same sorted insert. There is no other sender validation.
- 4C5020 always continues to the switch. For a foreign country it only zeroes +0x40/+0x48, which are local pointers. It never rejects at execute time.
  - dl=1 (apply) writes CPlayer+0xA5F0+...
  - dl=0 (pre-pass) writes CPlayer+0xF0+...
- Notice that the checksummed CPlayer ranges include the applied block (+0xA618) but exclude the pending block (+0xF0 onwards).
- Types:
  - Jump tables cover 0x13..0x80 and 0x85..0x183; 0x84 writes +0xEC.
  - 0x8001: at dl=1, SyncCompare(world, country, [+0x28], [+0x20], [+0x3C], [+0x50]), then +0x50 = 0.
  - 0x8002: dl=1, CPlayer+0 = p0.
  - 0x8003: 6CBED0(world, dl, p0, execTick).
  - 0x8004: 6CBFC0 MP save.
  - 0x8005 / 0x8006: pre-pass only.
- Every other type, including 0x7000-0x7FFF, falls to the common tail: dl=0 increments CPlayer+0x1BAFC (u16), dl=1 decrements it if > 0. This counter is outside all checksummed ranges, so custom types are inert to the game.
- Allocator: C35690 is CRT calloc(count, size). C2F760 is operator new, which is calloc(n, 1). C2F72C is free / sized delete.
- The pending queue is also restored from savegames (BDFBBC re-inserts 0x58-byte records) and cleared by BE7710 and 531C43.
- MOD INJECTION:
  1. cmd = C35690(0x58, 1).
  2. 4C4D20(cmd, 0x7xxx); set params / +0x3C len / +0x50 = C2F760(len).
  3. 4C4DB0(cmd, 1).
  4. Hook 4C5020 (or the call at 7875B7) and act when dl == 1 and the type is yours. Every machine executes it at the same tick in (tick, seq) order.

GAME SPEED / PAUSE IS LOCKSTEPPED
- SetGameSpeed 532790(uiMgr 0xE9BE70, level, force) converts the level to milliseconds per tick using table F3C16C, which is filled at runtime.
- In MP without force it does not apply the speed locally. If [uiMgr] == 2 it issues system command 0x8003 with +0x20 = ms per tick.
- 6CBED0 handles 0x8003:
  - A non-zero speed is applied immediately at pre-pass (issue or receive) and records F46A1C = execTick + 1.
  - Zero (pause) is applied only at execute time, and only if execTick >= F46A1C.
  - Applying writes F396E8 = ms per tick (0 = paused) and sets or resets the events F36638 / F39660.
- So the host's sync-error pause 532790(E9BE70, 0, 0) is replicated: every machine pauses on the same tick.

SYNC CHECKER (verified in detail)
- SendSyncChecksums 6CBB00 runs only when isMultiplayer is set. Steps:
  1. Stamp 2288B50 = curTick.
  2. For type 0..5: free the old array [2288B70 + t*8], then BuildChecksums 6CB7F0(world 17C9020, t, &arr) and store the count at 2288B54 + t*4.
  3. Only when isHost == 0 and dl == 0: issue cmd 0x8001 with +0x20 = t, +0x28 = stamp, +0x3C = count, +0x50 = the global array pointer itself (not a copy).
- Clients send all six types, including the empty ones (count 0, NULL payload).
- Only type 2 and type 3 produce data:
  - Type 2 walks the unit list [1F17CD0] (next pointer at +8) under CS world+0xB0E7D0, with up to 0x249F0 entries. Units are skipped if +0xF4 bit15 is set, word +0x1C == 0, +0xF4 bit30 is set, or float +0x90 == 0. Each entry byte = (u8)(sum of bytes +0x48..+0xF0) + (u8)word[+0x1C].
  - Type 3 covers each country 0..[18494D8] inclusive from [1F19D40 + i*8], 6 bytes each. These are low-byte sums of CPlayer ranges +0x1C/0xD4, +0xA618/0x11C, +0x14AF0/0x2B4, +0x14DA4/0xFDC, +0x15D80/0x4630 and +0x14AF0/0x58.
- SyncCompare 6CB5D0 runs on every machine whose local country != sender country:
  - It returns at once if our array for that type is NULL.
  - A count mismatch logs "Sync Error # Entries".
  - Otherwise each differing byte is logged through SRLog C1F610(230F570). For type 3 it logs playnum = i/6 and section = i%6.
  - If any byte differs it calls Chat_PostSystemMessage 6CA970(session, refreshUI = F3AF7C bit7, "Multiplayer Sync Error (%d)", n).
  - If isHost && (F3AF7C & 0x80) it calls 532790(E9BE70, 0, 0), the replicated pause above.
  - With no mismatch it logs "MP Sync Check Passed".
  - Finally it calls C1F5C0(logger, 0) and frees theirBytes (C2F72C). The caller then nulls cmd+0x50 so the queue does not free it again.
- On the sender, +0x50 is the live global array, and it is nulled the same way.
- SRLog writes only when logger+0x1D4 (0x230F744) is set:
  - Console "log on" or "mpsynccheck" sets it. "mpsynccheck" also sets F3968A = 1 and ORs 2 into F3AF7C.
  - "log off" clears both.
  - There is also a "-mpsynccheck" command-line switch (68524).
- There is no automatic repair.

STATE TRANSFER
- The host save buffer is [1F27DF8], size [1F27E00].
- Async subtype 0x6E (host only, requires a payload and a buffer) streams it as 0xEA60-byte 0x6F chunks.
- 0x6F is handled on the client ("Receiving Game Started/Complete/ERROR/SIZE ERROR").
- 0x6B: peer[msg+0x10].ack = msg+0x18.
- 0x6C: country assignment.
- 0x70: host kicks a player, allowed only while [E9BE70] == 1 (setup) and [F39698] == 0.
- 0x20004 (host): sends the settings 22D79D0 (0xA8 bytes) and the lobby info 22F02B0 (0x80 bytes), then for the matching peer clears flag bit2, re-broadcasts the table and increments session+0x2A0.

ROBUSTNESS NOTES FOR A REPAIR MOD
- The 0x20005 handler writes peer[[p+8]].+0xC with no slot bounds check.
- The 0x12004/0x12005 handlers write [p+8] unchecked.
- The 0x20001 receiver trusts the country and slot fields in the packet.

| name | kind | rva | struct+off | type | conf |
|---|---|---|---|---|---|
| SyncCompare (formats Sync Error / Multiplayer Sync Error) | function | 6CB5D0 |  | func(rcx=world 0x17C9020, edx=fromCountry, r8d=theirStampTick(unused), | high |
| BuildChecksums | function | 6CB7F0 |  | func(rcx=world 0x17C9020, edx=type, r8=uint8** out) -> int count | high |
| ByteSum (checksum primitive) | function | 6CBA00 |  | func(rcx=unused, edx=len, r8=uint8* data) -> int (caller keeps low byt | high |
| SendSyncChecksums (per-day, clients issue cmd 0x8001) | function | 6CBB00 |  | func(rcx=world 0x17C9020, dl=suppressSend) -> void | high |
| AdvanceDays (per-day driver) | function | 76DE20 |  | func(rcx=g_Game 0x1849028, edx=numDays) -> void | high |
| SimulateDay (lockstep tick loop) | function | 7873E0 |  | func(rcx=g_Game 0x1849028) -> void | high |
| CCommand_Execute / dispatcher (switch on command type) | function | 4C5020 |  | func(rcx=CCommand*, dl=execute(0=prepass, 1=apply at tick)) -> void | high |
| CCommand_Init(type) | function | 4C4D20 |  | func(rcx=CCommand* (0x58 bytes), edx=type) -> CCommand* | high |
| CCommand_InitForCountry(type, country) | function | 4C4D70 |  | func(rcx=CCommand*, edx=type, r8w=country) -> CCommand* | high |
| CCommand_Issue (seq, broadcast, prepass, enqueue) | function | 4C4DB0 |  | func(rcx=CCommand* (calloc'd, ownership taken), dl=broadcast) -> void | high |
| CmdQueue node compare (execTick, seq) | function | 4C8AC0 |  | func(rcx=newNode, rdx=existingNode) -> int (1 if new < existing) | high |
| Net_SendToSlot (header+payload, P2P channel 0 reliable) | function | C182B0 |  | func(rcx=pkt hdr (size at +4), edx=slot (0=all connected, -1=host, n=s | high |
| Net_SendToSteamID | function | C18430 |  | func(rcx=pkt hdr, rdx=CSteamID (by value), r8=payload, r9d=payloadLen) | high |
| Net_BroadcastPeerTable (packet 0x12002) | function | C1A160 |  | func(rcx=CNetSession* 0x230F110) -> HRESULT | high |
| Net_HostAcceptNewPeer (assign slot, send 0x12001) | function | C1A280 |  | func(rcx=CNetSession*, rdx=CSteamID) -> HRESULT | high |
| Net_AcceptP2PSession (P2PSessionRequest_t handler body) | function | C188D0 |  | func(rcx=this, rdx=P2PSessionRequest_t*) -> bool | high |
| Net_ReceiveThread (ReadP2PPacket loop + session packet switch) | function | C1BA30 |  | thread proc (no meaningful args) -> 0x35 | high |
| Net_HandleGamePacket (switch on 0x20001..0x20006) | function | 6CA370 |  | func(rcx=CNetSession*, rdx=pkt, r8=senderSteamID (value), r9=pkt, [rsp | high |
| Chat_PostSystemMessage (printf to local chat) | function | 6CA970 |  | func(rcx=CNetSession*, dl=notifyUI, r8=fmt, ...) -> void | high |
| Lockstep_CanAdvance (barrier) | function | 6CB300 |  | func(rcx=g_Game 0x1849028) -> bool | high |
| AsyncMsg_Process (0x20002 subtypes 0x65..0x70 incl. save-file transfer) | function | 52B8B0 |  | func(rcx=AsyncMsg* (0x28 hdr)) -> void | high |
| AsyncMsg_Queue/Send | function | 52B750 |  | func(rcx=AsyncMsg*, dl=send) -> void | high |
| SetGameSpeed (MP: replicated via cmd 0x8003) | function | 532790 |  | func(rcx=uiMgr 0xE9BE70, edx=speedLevel 0..6 (0=pause), r8b=forceLocal | high |
| Cmd 0x8003 handler (lockstep game speed / pause) | function | 6CBED0 |  | func(rcx=world, dl=execute, r8d=msPerTick (0=pause), r9d=cmd execTick) | high |
| SRLog printf (sync detail log file) | function | C1F610 |  | func(rcx=logger 0x230F570, rdx=fmt, ...) -> void | high |
| SetGameMode (sets isMultiplayer) | function | 729530 |  | func(rcx=?, edx=mode) -> HRESULT | medium |
| CNetSession ctor (registers Steam callbacks) | function | C1F790 |  | func(rcx=CNetSession* 0x230F110) -> CNetSession* | high |
| CNetSession_HostCreate | function | C1B710 |  | func(rcx=CNetSession*) -> HRESULT | high |
| CNetSession_ResetPeerTable(localSlot) | function | C19890 |  | func(rcx=CNetSession*, edx=localSlot) -> void | high |
| LobbyChatUpdate / host migration handler | function | C18BA0 |  | func(rcx=CNetSession*, rdx=callback data) -> void | medium |
| MP synchronized save (cmd 0x8004) | function | 6CBFC0 |  | func(rcx=world, dl=execute) -> void | high |
| HOOK: queued command executed at its tick | hook_site | 7875B7 |  | call 4C5020(rcx=cmd, dl=1) | high |
| HOOK: tick increment (end of each simulated minute) | hook_site | 78B903 |  | inc dword [rsi] (rsi=&g_Game+0x524); dec [rdi+0x530] | high |
| HOOK: SyncCompare call in 0x8001 handler | hook_site | 4C863E |  | call 6CB5D0 | high |
| HOOK: ReadP2PPacket call (raw receive) | hook_site | C1BB5A |  | call [vtbl+0x10] ISteamNetworking::ReadP2PPacket | high |
| HOOK: game packet dispatch call | hook_site | C1BBB5 |  | call 6CA370 | high |
| HOOK: lockstep tick ack send (0x20005) | hook_site | 78B9CD |  | call C182B0(hdr{0x20005,0x10,slot,tick}, 0, includeSelf=1, 0, 0) | high |
| HOOK: lockstep barrier call | hook_site | 78BA36 |  | call 6CB300(rcx=g_Game) -> al | high |
| HOOK: per-day checksum broadcast tail-jump | hook_site | 76E010 |  | jmp 6CBB00(rcx=0x17C9020, edx=0) | high |
| HOOK: receive of 0x20001 game command | hook_site | 6CA3E6 |  | case 0x20001 in 6CA370 (ebx=size>=0x58, rbp=packet) | high |
| HOOK: SetGameSpeed issues cmd 0x8003 | hook_site | 532A09 |  | mov edx,0x8003; call 4C4D20; ... mov [rbp+20h],esi(msPerTick); call 4C | high |
| g_NetSession (CNetSession instance) | global | 230F110 |  | CNetSession (size >= 0x5E0) | high |
| isHost | global | 230F361 | CNetSession+0x251 | byte (bool) | high |
| sessionActive | global | 230F3AC | CNetSession+0x29C | byte (bool) | high |
| localNetSlot | global | 230F3B4 | CNetSession+0x2A4 | int32 (0..31; host=1) | high |
| connectedPlayerCount | global | 230F3BC | CNetSession+0x2AC | int32 | medium |
| peerTablePtr | global | 230F3F0 | CNetSession+0x2E0 | ptr to PeerEntry[32] (points to 0x1F47F88) | high |
| peerTable static array | global | 1F47F88 |  | PeerEntry[32], 0x38 each | high |
| hostSteamID | global | 230F3F8 | CNetSession+0x2E8 | uint64 CSteamID | high |
| lobbySteamID | field_offset |  | CNetSession+0x320 | uint64 CSteamID (global 0x230F430) | high |
| session HWND (PostMessage target) | global | 230F6E8 | CNetSession+0x5D8 | HWND | medium |
| isMultiplayer | global | F39674 |  | byte (bool) | high |
| localCountry (local player number) | global | 18494E0 | CGame+0x4B8 | int32 country id | high |
| curTick (game minute counter) | global | 184954C | CGame+0x524 | uint32 | high |
| lockstepDelay (command lead ticks) | global | 1849550 | CGame+0x528 | int32 | high |
| maxCountryIndex | global | 18494D8 | CGame+0x4B0 | int32 (inclusive upper bound) | high |
| g_Game (day/tick manager) | global | 1849028 |  | CGame | high |
| cmdSeqCounter | global | 1849588 | CGame+0x560 | int32 | high |
| cmdQueueHead (next to execute) + queue CS | global | 1F27E08 |  | QueueNode* (node: +0 vtbl CCCC70, +8 link toward tail, +0x10 link towa | high |
| cmdQueueTail | global | 1F27E10 |  | QueueNode* | high |
| cmdQueueCount | global | 1F27E18 |  | int32 | high |
| syncChecksumArrays[6] | global | 2288B70 |  | uint8*[6] (indexed by type) | high |
| syncChecksumCounts[6] | global | 2288B54 |  | int32[6] | high |
| syncChecksumStampTick | global | 2288B50 |  | uint32 | high |
| countryPtrArray (CPlayer*) | global | 1F19D40 |  | CPlayer*[maxCountryIndex+1] | high |
| unitListHead | global | 1F17CD0 |  | Unit* (next at +8) | medium |
| optionsFlags (bit 0x80 = Sync Error Pause, bit 2 = mpsynccheck) | global | F3AF7C |  | uint32 bitfield | high |
| syncLogEnabled | global | 230F744 | CNetSession+0x634 (logger 0x230F570 + 0x1D4) | byte | high |
| SRLOG logger object | global | 230F570 | CNetSession+0x460 | logger object (enable byte +0x1D4, filename at +0x230) | high |
| mpHostSettings (packet 0x20003 block) | global | 22D79D0 |  | 0xA8 bytes; +8 lockstepDelay | medium |
| saveTransferBuffer (host game file for joins) | global | 1F27DF8 |  | uint8* (size dword at 0x1F27E00) | high |
| gameState (dword at UI/game manager 0xE9BE70) | global | E9BE70 |  | int32 (1=setup/lobby, 2=running) - first field of the UI/game manager  | medium |
| netRecvBuffer | global | 22F1C10 |  | uint8[0x1D4C0] | high |
| SteamNetworking006 context block | global | E778C8 |  | void*[3] {initFn,counter,ISteamNetworking*}; iface at +0x10 | high |
| SteamMatchMaking009 context block | global | D05368 |  | void*[3]; iface at +0x10 | high |
| SteamUser023 context block | global | D04040 |  | void*[3]; iface at +0x10 | high |
| SteamFriends018 context block | global | D04058 |  | void*[3]; iface at +0x10 | high |
| RegConfig struct (HKCU\Software\BattleGoat\Supreme Ruler 2030) | global | D001A0 |  | struct {HKEY +0; ... +0x58 SysACKSlices; +0x5C SysSleepTurnprocDef; +0 | high |
| SysACKSlices (lockstep ack interval, ticks) | global | D001F8 | RegConfig+0x58 | int32 (default 15, clamped >= 1; effective = min(this, delay/2)) | high |
| SysSleepTurnprocDef (barrier Sleep ms) | global | D001FC | RegConfig+0x5C | int32 ms (default 5) | medium |
| SysSleepSkipDef (barrier spin count before Sleep) | global | D00200 | RegConfig+0x60 | int32 (0 => 120) | medium |
| msPerTick (current game speed; 0 = paused) | global | F396E8 |  | int32 ms per simulated minute | high |
| lastUnpauseExecTick guard (cmd 0x8003) | global | F46A1C |  | uint32 tick | medium |
| CCommand layout | struct_size |  | CCommand+0x58 | +0 u32 0x20001; +4 u32 0x58; +8 u32 type; +0xC u32 execTick; +0x10 u16 | high |
| PeerEntry layout | struct_size |  | PeerEntry+0x38 | +0 u8 state(2=connected,5=reserved); +1 u8 flags(b0 lag,b2 xfer); +2 u | high |
| Packet ids and constants | constant |  |  | u32 | high |

Open questions:
- What is event [F36630]? SimulateDay skips the 0x20005 ack and the barrier while it is signalled (78B965). It is probably a single-player or 'not networked' run event; needs a runtime check.
- The speed table F3C16C (milliseconds per tick for each speed level) is zero in the file image and filled at runtime. Its source (config key) was not found.
- The host never sends its own checksums (only clients with isHost==0 issue 0x8001). Clients therefore compare only against other clients and never against the host. A desync between host and the only client is detected only on the host. A mod watchdog should broadcast host checksums itself, for example as a custom 0x7xxx command.
- The checksum is a weak byte sum. Types 0, 1, 4 and 5 are empty, so diplomacy, hexes, tech and markets outside the hashed CPlayer ranges are not checked. The hashed ranges (+0x1C/0xD4, +0xA618/0x11C, +0x14AF0/0x2B4, +0x14DA4/0xFDC, +0x15D80/0x4630) should be cross-checked with the country-struct area. Note that +0xA618 lies inside the applied-order block (CPlayer+0xA5F0) that 4C5020 writes at dl=1.
- Can the hot-join save transfer (async 0x6E/0x6F plus buffer 0x1F27DF8) be re-triggered mid-game? The client side probably requires the setup state. Pending commands are serialized in saves (BDFBBC re-inserts them), which helps a resync. Needs a runtime test.
- Meaning of g_Game+0x4C4 (0x18494EC), which 4C4DB0 and 4C5020 treat as an always-allowed foreign country (observer or spectator?).
- ISteamFriends018 vtable+0x30 is used in C1A3B0 and its return value is formatted as the peer name. In the public SDK order, slot 6 is GetFriendPersonaState and GetFriendPersonaName is slot 7. Check this against the SDK header actually shipped (steam_api64.dll version).
- For SysSleepSkipDef, the default of 0 assumes r15d is unchanged between 3A4E8 and 3B228 in 39CE0. Not exhaustively verified.
- Security: the 0x20005 (slot index), 0x12004/0x12005 (slot index) and 0x20001 (country/slot fields) handlers trust packet fields without bounds or sender checks. A peer can write out of bounds of the peer table. A repair mod that hooks the receive path should validate them.

## clock

Verified against SupremeRuler2030.exe. I re-scanned every signature (all unique except TurnCounter's, which I replaced, and the informational descriptor pattern) and re-read the disassembly. The overall architecture holds, but several details were wrong or overstated and are corrected below.

Version: three constant .data dwords give 12.1.1376 (E78340=12, E78344=1, E78348=1376; static bytes 0C/01/0x560). A full rip-relative sweep finds no writer. The values are logged by 'Log On.  SR Version %d.%d.%d   - DLCs %X' (fmt CD69A8, DLC mask D0132C). Both the loader (6938CD) and the save path (BE8706) pack them as (maj<<24|min<<16|build)=0x0C010560 into the World+0xB0EA00 version field.

Threads and frame:
- WinMain func_66FF0 is called from the CRT at C2FCFD.
- The main loop at 67150 calls PeekMessageA(PM_NOREMOVE). If a message is waiting it runs GetMessageA/Translate/Dispatch. Otherwise it calls Sleep(0), then Frame(&UI E9BE70)=func_52EDB0, func_51E000(&1784310) (net manager pump), SteamAPI_RunCallbacks and an optional Discord callback.
- Frame ends with lea rcx,E786D0; call Renderer::Present func_45580, which does swapchain->Present(1,0) and handles DEVICE_REMOVED/RESET via func_47140. func_45580 has 4 callers (52F7B3 in Frame, plus 40966, 68971, 68BB0 in front-end/editor paths), so hooking it covers every presented frame.
- The WndProc (func_672E0, registered for 'SRClass' in func_C1E330) dispatches WM_APP+2 (0x8002) to func_52F930(&UI, wParam). That function only acts when UI.mode==2. wParam 1 is posted by the sim thread at end of turn; wParam 2 is posted by AdvanceDays at end of day. This gives a main-thread 'new day' notification.
- A WM_TIMER-style handler (timer id 1; StartGame calls SetTimer with 250 ms at 7282A0) also pumps func_51E000. Only when UI.mode==0 does it call func_530BD0, the 10-minute map-editor AUTOSAVE.

Simulation runs on a dedicated thread created in StartGame (CreateThread(func_7466C0)).
- SimThreadProc waits on WaitForMultipleObjectsEx({F36630 quit, F36638 run}) and exits when quit is signalled.
- Each turn it resets per-country counters for countries 0..[18494D8], then calls AdvanceDays(&clock 1849028, [18494E4]=1).
- It then runs per-country end-of-turn functions and optionally func_792E40. It increments the saturating bytes 18495B4/18495B5, does inc turn [18494D0], PostMessage(hwnd,0x8002,1,0) and a lock inc on F39738.
- AdvanceDays(func_76DE20), per day:
  - if !(F3AF80&8) ('cheat endday') it calls DayProcess func_7873E0;
  - then inc day(+0x49C), xor +0x538 with 1, +0x530=1440, +0x534=0, call func_76E2B0, PostMessage(hwnd,0x8002,2,0).
  - The autosave countdown 2288BB8 is decremented once per AdvanceDays call (= per turn; 1 day per turn). At 0 it writes the rotating autosave through SaveGameByName func_5227C0. The name is '%0.12s-MPA-%u' in MP or '%s-%0.12s-%u' in SP; MP can be suppressed by nomplayautosave (F3AF7C&0x100). The countdown is then reloaded from autosaveturns F3C108.
  - In MP it finally tail-calls func_6CBB00(World,0).
  - func_76DA40 is a duplicate of the turn body with no static callers.

DayProcess loops one slice per game minute while clock+0x530 (minutes left) != 0. For each slice:
- It computes timeBlock = 11-(12*minutesLeft-1)/1440, which gives twelve 120-minute blocks 0..11.
- Under the queue lock 22D77A0 it pops queue nodes (head 1F27E08) whose Cmd+0xC <= slice(+0x524). Each command runs CommandExecute(cmd,1) bracketed by Enter/Leave 22D7958.
- It enters 22D7958 (78768C) and runs the world update.
- While still holding 22D7958 it calls func_792450(&clock,0), the scheduled-event processor (list 1F33E40, items due at +0x524). If timeBlock!=0 and minutesLeft%5==0 it calls func_499730(clock, block, n).
- It leaves 22D7958, increments the slice (+0x524), decrements minutes (+0x530) and calls func_530B00(UI).
- If clock+0x494==1 it decrements +0x52C. At 0 it auto-pauses: F396E4=level, RequestGameSpeed(0), clears +0x538 bit 2. This looks like a run-N-slices mode set up by command handler func_4CCE50.
- It checks the quit event, then sends a 0x20005 slice ack (func_C182B0) every min([D001F8], delay/2) slices.
- It blocks in WaitForMultipleObjectsEx({quit,run}) + func_6CB300 until the MP gate passes. This wait also blocks the sim mid-day when the run event is reset (pause).
- It throttles with Sleep(min(1000, tickAtSliceStart + 1000/rate - now)) when that exceeds 4 ms. The throttle is skipped when rate==0, or when fastturn (F3AF7C&0x40) AND F396EC bit0 are both set.

Commands (important correction for speed and pause semantics):
- CommandCreate func_4C4D20 stamps:
  - +0 0x20001
  - +4 size 0x58
  - +8 type
  - +0x10 local country [18494E0]
  - +0x12 local net slot [230F3B4]
  - +0xC scheduled slice = slice(+0x524) + delay(+0x528 = 1849550, copied from scenario 22D79D8)
- Submit func_4C4DB0:
  - stamps +0x14 = (slot<<24)|++[1849588];
  - sends to peers if MP;
  - IMMEDIATELY calls CommandExecute(cmd,0) on the calling (UI) thread, without SimStateLock;
  - then queues the command for scheduled execution CommandExecute(cmd,1) on the sim thread.
- The net receive path (6CA4A1) also runs CommandExecute(cmd,0) immediately for types with bit 0x8000 before queueing. Speed command 0x8003 has that bit.
- SetGameSpeed(World, dl=isScheduledPass, rate, slice) acts as follows:
  - SP: acts only on the immediate pass (dl=0).
  - MP, rate>0: applied immediately (dl=0) and records F46A1C=slice+1.
  - MP, pause (rate 0): applied only on the scheduled pass (dl=1), so it is synchronized, and only if slice >= F46A1C.
  - So speed is effectively local/immediate and pause is lockstepped.
- The MP gate func_6CB300 blocks while any connected remote player (table World+0x77EF68 = 1F47F88, stride 0x38, +0 status 2 = connected, +0xC acked slice; local slot [230F3B4] skipped) has ackedSlice < slice - delay + 2. Peers may therefore lag by up to delay-2 slices, not '2 slices'.

Speed and pause:
- F396E8 = slices/sec (0 = paused). Its only writer is SetGameSpeed, which also Set/ResetEvents F36638 (sim run event) and F39660, and sets bit 0x2000 of 1788578 iff rate==0.
- RequestGameSpeed func_532790(&UI, level, bool):
  - Bails out early if F39686 or 17C89E0 is set.
  - Speedlock (22D79F0 bit 25) forces level [22D79E4] (or 3 if that is 0), unless the local country's bit is set in the bitset at [1849510].
  - Clamps the level to 6.
  - rate = speedrateslices[level]*(1+bspeeddouble); with bspeeddouble and level 6, rate = 2000.
  - Always updates UI+0x9D874 (level byte) and UI+0x9D878 (requested rate) plus the pause bits (13/14) of 1788578.
  - Only when UI.mode==2 does it build and submit command 0x8003 (+0x20 = rate).
- The pause toggle (66710F) does: rate!=0 ? Request(0) and set 1788578|=0x4000 : Request(F396E4).
- F396E4 = speed level to resume to. Writers:
  - SetGameSpeed via func_532740 (rate to level);
  - the UI (6670F5, 594C69);
  - the sim auto-pause (78B931);
  - default 2 in func_4CCE50;
  - 3 in SaveGame BE8A01.
- speedrateslices = int[7] at prefs F3AF70+0x11FC = F3C16C (zero statically, filled at runtime). Prefs offsets are consistent across fields:
  - +0x1198 autosaveturns (read by AdvanceDays);
  - +0xC bit 0x40 fastturn (read by the throttle);
  - +0 bit 0x800 bspeeddouble (read by RequestGameSpeed).

Clock object 1849028 = World 17C9020 + 0x80008. Fields:
- +0x494 run-N-slices mode (from scenario 22D79E0)
- +0x49C day (JDN-like, default 0x2584E1)
- +0x4A8 turn
- +0x4B0 max country index
- +0x4B8 local country
- +0x4BC days per turn (1)
- +0x524 slice
- +0x528 command delay
- +0x52C slice countdown
- +0x530 minutes left
- +0x534 time block
- +0x538 day flags
- +0x560 command sequence counter
- +0x5D0 local Country*

UI mode E9BE70 values:
- 0 = map editor (writers 68725 under MapEditor flag F39687, and func_68C50)
- 1 = front end (6885C, 68A8E, 5312EF, ExitToMenu 530DC1)
- 2 = in game (only EnterGame at 72B5AE)

Field descriptors: each entry is {+0 name, +8 type, +0x10 offset, +0x18 mask, +0x1C count}. This is confirmed: the speedrateslices name at DD4640 has its offset 0x11FC at DD4650, and the gamespeed: name at D1FD00 has its offset at D1FD10 = 22D79E4.

Trainer guidance:
- Deterministic sim-thread hooks: the call at 78B89B to func_792450 (per slice, SimStateLock already held), DayProcess (per day) and the queued CommandExecute(cmd,1).
- Writes from the ImGui/Present thread should take EnterCriticalSection(22D7958). Note, however, that the game's own UI thread rarely does this (only 668866 and BDD227), and its immediate CommandExecute(cmd,0) runs without the lock.

| name | kind | rva | struct+off | type | conf |
|---|---|---|---|---|---|
| GameVersionMajor/Minor/Build (12.1.1376) | global | E78340 |  | int32[3] (E78340=12 major, E78344=1 minor, E78348=1376 build); packed  | high |
| LogOn version print site (version + DLC mask) | other | 7283F8 |  | code: mov eax,[DLCmask D0132C]; lea rdx,fmt CD69A8; mov r9d,[minor]; l | high |
| MainWindow HWND | global | 230F6E8 | CApp (230F570)+0x178 | HWND (qword) | high |
| CApp object (hInstance at +0, log writer) | global | 230F570 |  | struct; +0 HINSTANCE, +0x2C AppState2 (230F59C), +0x178 HWND | high |
| WndProc (SRClass) | function | 672E0 |  | func(rcx=HWND, edx=msg, r8=wParam, r9=lParam) -> LRESULT | high |
| WM_APP+2 dispatch (main-thread end-of-turn/end-of-day notification) | hook_site | 6786F |  | code in WndProc: msg-0x8000 switch; 0x8002 -> func_52F930(rcx=&UI E9BE | high |
| WinMain | function | 66FF0 |  | func(rcx=hInst, rdx=hPrev, r8=cmdline, r9d=nShow) -> int | high |
| Main loop idle tick: Frame(&UI) + net pump + SteamAPI_RunCallbacks | hook_site | 671A2 |  | code: lea rcx,[E9BE70]; call func_52EDB0; lea rcx,[1784310]; call func | high |
| Frame (per-frame UI update + render) | function | 52EDB0 |  | func(rcx=&UI E9BE70) -> void | high |
| Renderer singleton (D3D11 device/context/swapchain) | global | E786D0 |  | struct: +0 D3D_FEATURE_LEVEL, +8 ID3D11Device*, +0x10 ID3D11DeviceCont | high |
| Device | field_offset |  | Renderer (E786D0)+0x8 | ID3D11Device* | high |
| SwapChain | field_offset |  | Renderer (E786D0)+0x18 | IDXGISwapChain1* | high |
| Renderer::Present (per-frame present, ImGui hook point) | function | 45580 |  | func(rcx=&Renderer) -> void (calls swapchain->Present(1,0); on DXGI_ER | high |
| UI/game-state object; mode dword (0=map editor, 1=front end/menu, 2=in game) | global | E9BE70 |  | int32 mode at +0 (object is large: +0x99050 root window, +0x9D874 last | high |
| EnterGame (sets mode=2 after a scenario/save is loaded) | function | 72B570 |  | func(rcx=?, dl=bool, r8b=bool) -> ? | medium |
| ExitToMenu (mode=1, 230F59C=3) | function | 530C90 |  | func(rcx=&UI E9BE70, dl=bool) -> void | medium |
| AppState2 (secondary state: 1 entering/in game, 3 exiting/loading, 0, 6) | global | 230F59C | CApp (230F570)+0x2C | int32 | low |
| World object (CWorld) | global | 17C9020 |  | struct (~11MB): +0x80000 current Country* (1849020), +0x80008 clock su | high |
| GameClock object | global | 1849028 | CWorld (17C9020)+0x80008 | struct (fields below; also +0x494 run-N-slices mode, +0x52C slice coun | high |
| CurrentDay (Julian-day-style day number) | global | 18494C4 | GameClock (1849028)+0x49C | int32 | high |
| TurnCounter | global | 18494D0 | GameClock (1849028)+0x4A8 | int32 | high |
| SliceCounter (absolute game-minute tick; MP lockstep clock) | global | 184954C | GameClock (1849028)+0x524 | uint32 | high |
| CommandDelaySlices (scheduling lead for every command; MP gate tolerance) | global | 1849550 | GameClock (1849028)+0x528 | int32 (copied from scenario/settings 22D79D8 at game start) | high |
| MinutesLeftInDay (1440..0; time of day = 1440 - value) | global | 1849558 | GameClock (1849028)+0x530 | int32 | high |
| TimeBlock (2-hour period of day 0..11) | field_offset |  | GameClock (1849028)+0x534 | byte | high |
| DaysPerTurn | global | 18494E4 | GameClock (1849028)+0x4BC | int32 (=1) | high |
| LocalPlayerCountryIndex / LocalPlayerCountryPtr | global | 18494E0 | GameClock (1849028)+0x4B8 | int32 index; pointer at 18495F8 (+0x5D0) = Country* | high |
| SimThreadProc | function | 7466C0 |  | DWORD WINAPI(void*) | high |
| AdvanceDays | function | 76DE20 |  | func(rcx=&GameClock, edx=days) -> void | high |
| DayProcess (simulation step: runs 1440 slices of a day on the sim thread) | function | 7873E0 |  | func(rcx=&GameClock) -> void | high |
| PerSliceEventProcessor (clean per-slice hook, same simulated moment on all clients) | hook_site | 792450 |  | func(rcx=&GameClock, dl=bool) -> void | high |
| SimStateLock (CRITICAL_SECTION held while a slice mutates world state) | global | 22D7958 |  | CRITICAL_SECTION | medium |
| MP lockstep gate | function | 6CB300 |  | func(rcx=&GameClock) -> bool | high |
| IsMultiplayer flag | global | F39674 |  | byte (bool) | medium |
| GameSpeedRate (slices per second; 0 = paused) | global | F396E8 |  | int32 | high |
| SimThrottle / fastturn check (per-slice real-time pacing) | hook_site | 78BA3F |  | code: if(!((F3AF7C&0x40)&&(F396EC&1)) && rate) Sleep(min(1000, t0+1000 | high |
| SetGameSpeed (executes speed command 0x8003) | function | 6CBED0 |  | func(rcx=&World, dl=isScheduledPass (0 = immediate execution from Subm | high |
| RequestGameSpeed (UI -> command 0x8003) | function | 532790 |  | func(rcx=&UI E9BE70, edx=level 0..6, r8b=bool) -> void | high |
| SelectedSpeedLevel (speed level to resume to, 1..6) | global | F396E4 |  | byte | high |
| SpeedRateSlices table (prefs.speedrateslices) | global | F3C16C | Prefs (F3AF70)+0x11FC | int32[7] slices/sec per speed level (filled at runtime from prefs) | medium |
| UI paused flag word | global | 1788578 |  | uint32 flags (bit 0x2000 = paused, bit 0x4000 = pause requested by tog | medium |
| Speedlocked flag (scenario) | global | 22D79F0 | ScenarioSettings (22D79D0)+0x20 | uint32 bitfield, bit 0x2000000 = speedlocked | high |
| Scenario gamespeed: (locked speed level) | global | 22D79E4 | ScenarioSettings (22D79D0)+0x14 | byte | high |
| CheatFlags (prefs+0x10) | global | F3AF80 | Prefs (F3AF70)+0x10 | uint32 bitfield (bit 3 = 'cheat endday': skip DayProcess; bit 4 used i | high |
| Autosave countdown / interval | global | 2288BB8 |  | int32 countdown (turns); interval autosaveturns at F3C108 (prefs+0x119 | high |
| World::WriteSave (all saves funnel here) | function | BDEBA0 |  | func(rcx=&World, rdx=const char* path, r8=-1, r9d=0) -> HRESULT | high |
| World::SaveGame (named/MP save) and SaveGameByName wrapper | function | BE8A20 |  | func(rcx=&World, rdx=name, r8b=bool) -> HRESULT; wrapper func_5227C0(r | high |
| Map-editor AUTOSAVE (10-minute timer) | function | 530BD0 |  | func(rcx=&UI, dl=bool force/reset) -> void | medium |
| LoadGameFile (wrapper) / World::LoadFile | function | 522340 |  | func(rcx=?, rdx=const char* path, r8d=flags, r9b=bool) -> HRESULT; inn | high |
| CommandExecute / CommandSubmit / CommandCreate (order-command system) | function | 4C5020 |  | Execute: func(rcx=Cmd*, dl=isScheduledPass); Submit func_4C4DB0(rcx=Cm | medium |
| Queued command list head (due-by-slice queue) | global | 1F27E08 |  | Node* head (node 0x20 bytes: +0 vtbl, +8 next, +0x10 prev, +0x18 Cmd*) | high |
| Scenario/prefs descriptor layout (func_4400 tables) | struct_size |  | FieldDescriptor+0x20 | {+0 char* name; +8 int type; +0x10 int64 offset_from_base; +0x18 uint3 | high |

Open questions:
- Is the day number (18494C4) exactly a Julian Day Number? The default 0x2584E1 = 2458849 is one less than the JDN of 2020-01-01. Scenario files store startymd as text 'Y, M, D' (type-6 descriptor), and no standard JDN-conversion constants were found in code. Confirm at runtime against the on-screen date.
- Runtime values of speedrateslices (F3C16C[0..6]) and of D001F8/D001FC/D00200 (ack interval and wait-loop tuning in DayProcess) are zero in static .data. Dump them at runtime.
- Meaning of F396EC bit0, which together with fastturn disables the per-slice Sleep. It is also tested at 86BFF4, 882503, B55F7E, B75B0B.
- clock+0x494 (copied from scenario 22D79E0) ==1 enables a mode where +0x52C counts down per slice and then auto-pauses (set up by command handler func_4CCE50, which also saves via World::SaveGame). It looks like a turn-based/PBEM clock; verify with a scenario that uses it.
- The meaning of 230F59C (values 0/1/3/6) is still unclear. Use E9BE70 mode==2 for in-game.
- Speed changes in MP apply immediately on each client that executes the 0x8003 command in its immediate pass (submitter and receivers, via the bit 0x8000 rule). Pause applies at the scheduled slice. Whether 'onlyhostspeed' (22D79EC bit) filters who may submit was not traced (MP area).
- func_76DA40 duplicates the sim-thread turn body (calls AdvanceDays at 76DBA7) but has no static callers. It may be dead code or reached through a pointer built at runtime.
- Input polling: GetAsyncKeyState/GetKeyState call sites were not mapped. A WndProc subclass on HWND [230F6E8] should be enough for ImGui.

## units

This covers SupremeRuler2030.exe v1348 (x64), from static analysis only. ADVERSARIAL VERIFICATION PASS: I re-scanned all 52 signatures from the original findings plus the ones I added. Each matches exactly once in .text, and every rip-relative resolution gives the claimed RVA. I re-read the disassembly for each semantic claim. No finding was refuted outright. The corrections are listed below.

CORRECTIONS
(a) New unit IDs. CreateUnit (6ECC20), when called with unitId=0 and bNew=1, does id = ++[.data_1849584], then 'bts edi,31'. So units created at runtime (spawned or built) have bit 31 set (id | 0x80000000). The OOB loader (6908D2) also increments the same counter.
(b) Global unit list order. It is sorted DESCENDING by unsigned ID starting from the head .data_1F17CD8, walked via +0x10. Insertion goes before the first node whose id <= new id. .data_1F17CD0 is the tail (smallest ID), walked backward via +0x08, and most game loops use it. Many loops (for example 72E2B0) walk the list WITHOUT the critical section .data_22D77F0, while FindUnitById and CreateUnit take it.
(c) "cheat stranded" is a toggle. If fuel (+0x80) is 0 it refills to strength * Design.FuelCap(+0x78) * upgrade multipliers; otherwise it sets fuel to 0. Supply (+0x84) works the same way with Design.SupplyCap(+0x80), minus cargo, clamped at 0 or above.
(d) "cheat e=mc2". For techs in the player's research list it marks the node done (func_721440(node,1,0x08000000,1)) and sets the known bit. For every OTHER tech it writes Tech+0x30 = 1.0. That write goes to the global tech table, so it affects every country, which matters for MP sync.
(e) Research node "done" flag. The completion flag is bit 0x08000000 of the u32 at node+0x24 (flag word index 1). func_6E3210 writes qword [node+0x24]=0x08000000 and dword [node+0x20]=0x08000000. func_721440(node, idx, mask, set) is a generic set/clear on dword node+0x20+idx*4.
(f) SpawnUnits (793CA0) does place units on the map. After CreateUnit it calls RemoveUnitFromHex(unit->loc, unit) and then MoveUnitToHex(unit, unit+0x48, 0, 0) (site 7975FB). It also sets days-left (+0x98) = 0, so units arrive instantly. When its 6th argument (u8, callee [rsp0+0x30]) is non-zero it writes efficiency 1.2, +0xA0 = 5.0, morale 1.0 and +0xB4 = 1.0. That conflicts with the "experience is 0..1" reading, so experience is downgraded to medium.
(g) MoveUnitToHex (7F6D60) is high confidence. It writes unit+0x48 = packed xy, rebuilds locator half 0 from [.data_17C9020], recursively moves carried units, and calls PlaceUnitInHex. It does NOT unlink the unit from the old hex: the caller must call RemoveUnitFromHex first, as beammeup and SpawnUnits do.
(h) RemoveUnitFromHex (72E100) is high confidence. It unlinks the unit via +0x150 from map+0x10[loc.idx] under the lock .data_22D7840 and clears cell+7 &= 0xE0 when the hex becomes empty. Both hex functions use [.data_1849020] when loc.map is null.
(i) Missed globals added: the unit-ID counter .data_1849584 and the column-descriptor table base .data_D06CE0, with a code signature.
(j) Signatures improved. The position signature now directly contains the +0x48/+0x4A displacements. The tech-bitset signature now contains 'add r14,0x50'.

ARCHITECTURE (verified)
DATA TABLES. One generic CSV parser uses descriptor table .data_D06CE0; section i is at +i*0x4000, with 0x20-byte entries {char* name, int type, u64 offset, int mask, int count}. func_4400 fills it. Types: 1 int32, 2 uint32, 3 float, 4 char*, 5 byte, 6/7 int16, 8 bit flag. Sections: UNITS 2, TERRAIN 3, OOB 7, OOF 8, TTR 39. Spot-checked against the DEFAULT.UNIT header order: col24 = +0x54 = IGCost and col25 = +0x50 = URCost, matching the header order "Cost, IGCost, URCost".

UNIT DESIGNS. [.data_1849610] + id*0x168, id 1..0x55EF; the record is valid when name+0 is non-null. The loader memsets each record at 69065B. Field list is in the findings. Note that func_6E3210 checks FOUR int16 tech requirements at +0x34..+0x3A, which overlaps the first two unituptech slots (+0x38 int16[8]). Per-country design-known bitset pointer at +0xF8.

TECHS. [.data_1849620] + id*0x88, id < [.data_1849098]. Bitset pointer at +0x50, allocated lazily with new(0x80). The bit index is the country index (Country+4 word, equal to the country-table index; the player's is .data_18494E0). Research list head: [17C9020 + 0x758D40 + (Country+4)*24]; node +0x10 next, +0x18 id, +0x1C kind (1 = tech, 2 = design), +0x20/+0x24 flags. func_6E3210(country,node), called only from the daily research update 7606F0, sets the bits, writes country+0x14D2E (last tech) or +0x14D30 (last design), clears the current target at country+0x1AAE0/+0x1AAE2, and unlocks the RefitTo design when its tech requirements are met.

LIVE UNITS. Each is a 0x260-byte heap object, vtable .rdata_C75028, reused from a free stack (.data_1FFCA18 array, .data_1FFCA20 count). They sit on a doubly-linked global list (head CD8 / tail CD0 / count CE0 / lock 22D77F0) and on per-hex singly-linked lists (map+0x10[idx], link +0x150, lock .data_22D7840). Skip units with +0xF4 bit 15 (dead), bit 30, or design 0. Facilities have Design+0xEC bit0, which gives unit+0xF4 bit13 and unit+0x26 = 6.

UNIT FIELDS (OOB descriptors + ORBAT export + UI strings)
- +0x18 id; +0x1C design; +0x1E owner (country-table index); +0x2A class; +0x48/+0x4A x/y; +0x50 facing (radians; the ORBAT files hold values like 4.75).
- +0x80 fuel; +0x84 supply; +0x90 strength; +0x94 max strength; +0x98 days left.
- +0x9C efficiency (UI max 1.2); +0xA0 experience (UI shows x*5 against 5; ORBAT prints x*100); +0xA4 morale (UI max 1.0); +0xAC quantity; +0xB0 panic toggle.
- +0xD4 special; +0xD6 entrenchment (0..100); +0xD7 group; +0xF4/+0xF8 flags; +0x104 status.
- +0x130/+0x138 carried/carrier; +0x148 locator ptr; +0x150 next in hex; +0x164 battalion number; +0x194 spawn xy; +0x224/+0x225 bytes from design +0xD/+0x12; +0x228 battalion name; +0x230 design ptr.

HEX MAP. The map object is 0x1D0 bytes, created in BFF1BC and stored into both .data_17C9020 (primary, first qword of the world block) and .data_1849020 (active). Fields: +0 cells (16 bytes each), +8 extra (8 bytes each), +0x10 unit heads, +0x80 width, +0x84 height, +0x88 count, +0xD8 bit1 horizontal wrap (confirmed: when set, only y is bounds-checked). Cell: +0 owner; +6 & 0x1F terrain (-> [.data_1849618] + t*0x308); +7 unit-presence bits (maintained only when [.data_E9BE70] != 0).

CHEATS. 'cheat spawnunit' -> SpawnUnits([.data_18495F8], id, 1, [.data_1784338], 0...). 'cheat beammeup' -> RemoveUnitFromHex, then MoveUnitToHex. 'cheat annex' -> SetHexOwner(stack locator, [.data_18494E0], 0,0,0,0) for every hex whose owner country's +8 word equals the target's. 'cheat damage N' -> strength -= N (N=0 means 1.0). 'cheat shielded' -> +0xF8 ^= 0x10. 'cheat panic' toggles +0xB0 between 0 and 1. 'cheat allunit' and 'cheat onedaybuild' toggle bits 0x2 and 0x4 of .data_F3AF80. 'cheat unitdesign [id]' sets the Design+0xF8 bit for the player, defaulting to the design ID at .data_1787628 when no argument is given.

MP NOTES. Prefer the game's own functions (SpawnUnits, CompleteResearch, SetHexOwner, Remove+MoveUnitToHex). Unit IDs come from one shared counter, so they match across machines only if every machine creates units in the same order. Runtime-created IDs carry bit 31. Editing the tech table (e=mc2-style) is a global change, not a per-country one.

| name | kind | rva | struct+off | type | conf |
|---|---|---|---|---|---|
| g_UnitDesignTable | global | 1849610 |  | ptr -> UnitDesign[ ] (stride 0x168, index = SR5ID 1..0x55EF) | high |
| UnitDesign_size | struct_size |  | UnitDesign+0x168 | int | high |
| g_FieldDescriptorTable (CSV column descriptors) | global | D06CE0 |  | FieldDesc[sections][0x200] (0x20-byte entries {char* name, int type, u | medium |
| UnitDesign fields (UNIT CSV columns) | field_offset |  | UnitDesign+0x0 | +0 char* Name; +8 u8 ClassNum; +9 market; +0xA YearAvail-1900; +0xB Ou | high |
| UnitDesign.knownByCountry bitset | field_offset |  | UnitDesign+0xF8 | ptr -> u64[16] (1024-bit bitset, bit = country index); allocated lazil | high |
| g_TechTable | global | 1849620 |  | ptr -> Tech[ ] (stride 0x88, index = tech ID) | high |
| g_TechCount | global | 1849098 |  | int32 (number of tech slots; valid id < this) | high |
| Tech fields (TTRX CSV columns) | field_offset |  | Tech+0x0 | +0 u8 Category (must be >0 for RefitTo tech checks); +1 u8 TechLevel;  | high |
| Tech.knownByCountry bitset | field_offset |  | Tech+0x50 | ptr -> u64[16]; known = bit(country index = Country+4 word); alloc 0x8 | high |
| CompleteResearch(country,node) | function | 6E3210 |  | func(rcx=Country*, rdx=ResearchNode* {+0x10 next,+0x18 id,+0x1C u8 kin | high |
| ResearchNode_SetFlag | function | 721440 |  | func(rcx=ResearchNode*, dl=flagWordIndex, r8d=mask, r9b=set(1)/clear(0 | high |
| ResearchNode_GetLevel | function | 7213F0 |  | func(rcx=ResearchNode*) -> u8 (kind1: Tech+1 level; kind2: Design+0xA  | high |
| Country research list heads | global | 1F21D60 |  | struct{ResearchNode* head; u8 pad[16]}[ ] stride 24 (=17C9020+0x758D40 | medium |
| g_PlayerCountryIndex | global | 18494E0 |  | int32 (local player country-table index; also the bit index in known-b | high |
| g_PlayerCountryPtr | global | 18495F8 |  | Country* (local player) | high |
| SpawnUnits(country, designId, count, hexXY, ...) | function | 793CA0 |  | func(rcx=Country*, edx=designId, r8d=quantity, r9d=packed hex (int16 x | high |
| SpawnUnits hex placement site | hook_site | 7975FB |  | code: unit+0x8C = int; RemoveUnitFromHex(unit->loc, unit); MoveUnitToH | high |
| CreateUnit (allocate + init + link) | function | 6ECC20 |  | func(rcx=Country* owner, dl=bNew, r8d=unitId (0 + bNew => new id = ++[ | high |
| g_UnitIdCounter | global | 1849584 |  | int32 (last assigned unit id; CreateUnit uses ++counter / 0x80000000 f | high |
| Unit_size | struct_size |  | Unit+0x260 | int | high |
| Unit_vtable | constant | C75028 |  | vtable ptr (identifies Unit objects) | high |
| g_UnitListHead (largest id first, walk via +0x10) | global | 1F17CD8 |  | Unit* head of the global doubly-linked list, sorted DESCENDING by unsi | high |
| g_UnitListTail (smallest id, walk via +0x08) | global | 1F17CD0 |  | Unit* tail; iterate with unit = unit+0x08 (ascending id) | high |
| g_UnitCount | global | 1F17CE0 |  | int32 | high |
| g_UnitListLock | global | 22D77F0 |  | CRITICAL_SECTION | high |
| FindUnitById | function | BFBF00 |  | func(rcx=unused, edx=unitId) -> Unit* (NULL if id==0, not found, or +0 | high |
| Unit.id / designId / designPtr / class | field_offset |  | Unit+0x18 | +0x18 u32 unitId (bit31 = created at runtime); +0x1C u16 designId; +0x | high |
| Unit.owner / facility kind | field_offset |  | Unit+0x1E | +0x1E u16 owner country index (= Country+4; index into .data_1F19D40); | high |
| Unit.position (hex x/y) | field_offset |  | Unit+0x48 | int16 x at +0x48, int16 y at +0x4A (packed dword x / y<<16); +0x50 flo | high |
| Unit.strength / maxStrength / daysLeft | field_offset |  | Unit+0x90 | float strength (current) +0x90; float maxStrength +0x94; float daysLef | high |
| Unit.fuel | field_offset |  | Unit+0x80 | float (absolute; max = strength * Design.FuelCap(+0x78) * upgrade mult | high |
| Unit.supply | field_offset |  | Unit+0x84 | float (absolute; max = strength * Design.SupplyCap(+0x80) * multiplier | medium |
| Unit.efficiency | field_offset |  | Unit+0x9C | float (UI max 1.2; SpawnUnits veteran = 1.2; CreateUnit defaults 1.0 o | high |
| Unit.experience | field_offset |  | Unit+0xA0 | float (UI prints value*5.0 against 5.0; ORBAT export prints value*100; | medium |
| Unit.morale | field_offset |  | Unit+0xA4 | float (UI max 1.0) | high |
| Unit.entrenchment | field_offset |  | Unit+0xD6 | u8 0..100 | high |
| Unit.misc (OOB/OOF columns) | field_offset |  | Unit+0xAC | +0xAC f quantity; +0xB0 f panic (cheat panic toggles 0/1); +0xB4 f (ve | medium |
| Unit.flags (+0xF4/+0xF8) | field_offset |  | Unit+0xF4 | +0xF4 u32: 0x20 special design, bit11 0x800 missile (Design.EC bit1),  | medium |
| Unit.hexLocator | field_offset |  | Unit+0x148 | ptr -> HexLoc[2] (0x50 bytes): {+0 Map*, +8 Cell*, +0x10 &mapExtra[idx | high |
| Unit.nextInHex | field_offset |  | Unit+0x150 | Unit* (per-hex singly-linked list, sorted by id, head = Map+0x10[idx], | high |
| PlaceUnitInHex | function | 72DEE0 |  | func(rcx=HexLoc*, rdx=Unit*, r8b=noPresenceUpdate) -> void | high |
| RemoveUnitFromHex | function | 72E100 |  | func(rcx=HexLoc* (unit+0x148), rdx=Unit*) -> bool | high |
| MoveUnitToHex (relocate/teleport) | function | 7F6D60 |  | func(rcx=Unit*, edx=packed hex xy, r8b=flag (1 when recursing for carg | high |
| Unit destructor (non-deleting) | function | 7A2B00 |  | func(rcx=Unit*) -> void (frees owned buffers; caller frees 0x260) | medium |
| g_UnitNodeList (selected units) | global | 17897F0 |  | ListNode* (node vtbl[1]() -> Unit*, node+8 = next) | medium |
| g_SelectedHexXY | global | 1784338 |  | int32 packed hex (int16 x / int16 y<<16) | medium |
| g_ActiveMap | global | 1849020 |  | Map* (active map; size 0x1D0) | high |
| g_PrimaryMap (first qword of world block .data_17C9020) | global | 17C9020 |  | Map*; 17C9020 is also the base of the world struct (country table +0x7 | high |
| Map fields | field_offset |  | Map+0x80 | +0x00 Cell* (16 B/hex); +0x08 HexExtra* (8 B/hex: +2 u16 of 2-bit fiel | high |
| HexCell layout | field_offset |  | HexCell+0x0 | 16 bytes: +0 u16 owner country index (-> .data_1F19D40); +2 u16 (secon | medium |
| SetHexOwner | function | 736FB0 |  | func(rcx=HexLoc* {map,cell*,&extra,&units,xy,idx}, edx=newOwnerCountry | high |
| g_TerrainTable | global | 1849618 |  | ptr -> Terrain[ ] stride 0x308 (count .data_1849094 = rows loaded); +0 | medium |
| g_CheatFlags (allunit / onedaybuild) | global | F3AF80 |  | u32 flags: 0x2 = 'cheat allunit' toggle, 0x4 = 'cheat onedaybuild' (ne | high |
| Cheat console chunk (stranded/damage/shielded/beammeup/panic/spawnunit/unitdesign) | hook_site | 52626D |  | code chunk of the cheat parser (rbx = command string) | medium |

Open questions:
- Experience scale. The UI prints +0xA0 * 5 against a max of 5 (which suggests 0..1), but the veteran path of SpawnUnits (6th arg != 0) writes 5.0. A runtime check is needed.
- Hex loyalty, population and resources are still not found in the 16-byte cell or the 8-byte extra record. Candidates are the zone objects at 17C9020+0x74AC90 / +0x74AB90.
- HexCell +2, +4, +9, +0xD and the extra-record +2 2-bit fields (visibility per player?) are unconfirmed.
- The meaning of unit +0xF4 bit 30 (cleared on create, skipped by iterators) and +0xF8 bit 0x40 (selects the upgrade-multiplier path for fuel/supply max).
- CreateUnit arg7 flag bits (bit0 -> +0x1C0 |= 0x04000000, bit1 -> +0x1C0 |= 0x08000000, bit2 -> +0x1C4 |= 0x2000) and SpawnUnits args 5 and 8-10 are not semantically identified. All zeros (as the cheat passes) is known-good.
- Whether the research-head list holds only the active queue or every researched item (completed nodes keep flag 0x08000000 in node+0x24).
- .data_184909C as the highest loaded design ID is unconfirmed. .data_1787628 is the cheat unitdesign fallback, probably the currently selected design in the UI.
- Which map to use in planet/space play: .data_1849020 (active; used by annex and the hex-list functions as a default) or [.data_17C9020] (used by CreateUnit/MoveUnitToHex to build locators).
- Many unit-list iterations (for example 72E2B0) do not take 22D77F0. A trainer thread walking the list should still take it, but the game thread may mutate the list without it.
