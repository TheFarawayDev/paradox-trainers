"""Static checks of capture signatures (kind = capture in sigs.ini) against the exe on disk.

A capture signature names a code site. The Paradox engine moves the first 'steal' bytes of the site
into a code cave, stores a register there every time the site runs and puts a 5-byte jump in their
place (docs/platform/CHEAT_FILE.md, "Capture signatures"). That is only safe when the stolen bytes
are whole instructions that work at another address, and when nothing jumps into the middle of
them. sigsfile.capture_problems() checks what the sigs.ini text alone shows; this module decodes
the bytes with capstone:

    errors, warnings, listing = check_site(image, site_rva, spec)

    - the bytes at the site are the ones the pattern spells
    - they decode to whole instructions that total exactly 'steal' bytes
    - none of them is a branch, call, return, interrupt or uses a rip-relative operand
    - no direct branch of the function that holds the site lands inside the stolen bytes
      (the function is decoded from its start, found in the exe's function table; a 32-bit exe has
      none, so its functions are found from their callers)
    - the register exists in a program of this kind (rax or eax)

and patch_overlaps() finds patch cheats whose bytes share an address with a capture site.
"""
from __future__ import annotations

from .util import ParadoxError, fmt_hex


class CaptureError(ParadoxError):
    pass


def _decoder(bits: int = 64):
    try:
        import capstone
    except ImportError as e:  # pragma: no cover - capstone is a hard requirement of the tool
        raise CaptureError("checking a capture site needs capstone (pip install capstone)") from e
    md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64 if bits == 64 else capstone.CS_MODE_32)
    md.detail = True
    return capstone, md


def _text(ins) -> str:
    return ("%s %s" % (ins.mnemonic, ins.op_str)).strip()


def _why_not_movable(capstone, ins) -> str | None:
    """Why an instruction cannot run at another address (None = it can)."""
    from capstone import x86
    groups = set(ins.groups)
    if groups & {capstone.CS_GRP_JUMP, capstone.CS_GRP_CALL, capstone.CS_GRP_RET, capstone.CS_GRP_IRET,
                 capstone.CS_GRP_INT, x86.X86_GRP_BRANCH_RELATIVE}:
        return "is a branch, call, return or interrupt"
    if ins.mnemonic.startswith(("loop", "j", "call", "ret", "int", "syscall", "sysenter", "ud", "hlt", "xbegin")):
        return "is a branch, call, return or interrupt"
    for op in ins.operands:
        if op.type == x86.X86_OP_MEM and op.mem.base == x86.X86_REG_RIP:
            return "has a rip-relative operand"
    return None


def check_site(image, site_rva: int, spec, movable: bool = True) -> tuple[list[str], list[str], list[str]]:
    """Check the stolen bytes of a capture at 'site_rva' of a pe.PEImage. 'spec' is the entry's
    sigsfile.CaptureSpec (or anything with .steal and .original). With movable=False (a patch with a
    code cave, which writes its own code instead of moving the stolen bytes) the instructions need
    not be position independent. Returns (errors, warnings, listing): the listing is one text line per
    stolen instruction ("+0  sub rsp, 0x48")."""
    capstone, md = _decoder(image.bits)
    errors: list[str] = []
    warnings: list[str] = []
    listing: list[str] = []
    register = getattr(spec, "register", "")
    if register and (image.bits == 32) != register.startswith("e"):
        errors.append("a %d-bit game has no register %s" % (image.bits, register))
    n = spec.steal
    if not image.in_image(site_rva, n + 16):
        return ["the site at RVA %s is outside the module" % fmt_hex(site_rva)], warnings, listing
    code = image.read(site_rva, n + 16)
    if code[:n] != spec.original:
        errors.append("the bytes at RVA %s are %s, not the %s the pattern spells"
                      % (fmt_hex(site_rva), code[:n].hex(" ").upper(), spec.original.hex(" ").upper()))
        return errors, warnings, listing
    total = 0
    ends = []
    for ins in md.disasm(code, site_rva):
        if total >= n:
            break
        listing.append("+%-2d %s" % (total, _text(ins)))
        why = _why_not_movable(capstone, ins) if movable else None
        if why:
            errors.append("the instruction at +%d (%s) %s; it cannot be moved into the cave" % (total, _text(ins), why))
        total += ins.size
        ends.append(total)
    if total < n:
        errors.append("the bytes at the site do not decode as instructions after +%d" % total)
    elif total != n:
        before = [e for e in ends if e < n and e >= 5]
        choices = " or ".join(str(e) for e in ([before[-1]] if before else []) + [total])
        errors.append("steal = %d ends inside an instruction (whole instructions end at %s); use steal = %s"
                      % (n, ", ".join(str(e) for e in ends), choices))
    # branches of the same function into the stolen bytes
    func = image.function_of(site_rva)
    if func is None and image.bits == 32:
        from .sigmaker_index import index
        func = index(image).function_bounds(site_rva)
    if func is None:
        warnings.append("the site is in no function of the exe's function table; branches into the stolen "
                        "bytes were not checked")
    else:
        begin, end = func
        body = image.read(begin, end - begin)
        boundary = site_rva == begin
        at = begin
        from capstone import x86
        for ins in md.disasm(body, begin):
            at = ins.address + ins.size
            if ins.address == site_rva:
                boundary = True
            if capstone.CS_GRP_JUMP in ins.groups or x86.X86_GRP_BRANCH_RELATIVE in ins.groups:
                for op in ins.operands:
                    if op.type == x86.X86_OP_IMM and site_rva < op.imm < site_rva + n:
                        errors.append("the branch at RVA %s (%s) lands inside the stolen bytes (+%d); "
                                      "pick a site no branch targets" % (fmt_hex(ins.address), _text(ins), op.imm - site_rva))
        if at < end:
            warnings.append("the function at RVA %s did not decode past RVA %s; branches into the stolen bytes "
                            "were only checked up to there" % (fmt_hex(begin), fmt_hex(at)))
        elif not boundary:
            warnings.append("decoding the function from RVA %s does not reach the site as an instruction start; "
                            "check the site by hand" % fmt_hex(begin))
    return errors, warnings, listing


def patch_overlaps(captures: list[tuple[str, int, int]], patches: list[tuple[str, int, int]]) -> list[tuple[str, str]]:
    """(capture name, cheat id) pairs whose byte ranges intersect. Both lists hold
    (name, rva, length)."""
    out = []
    for cname, crva, clen in captures:
        for pid, prva, plen in patches:
            if crva < prva + plen and prva < crva + clen:
                out.append((cname, pid))
    return out


__all__ = ["CaptureError", "check_site", "patch_overlaps"]
