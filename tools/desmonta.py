"""desmonta Thumb de um módulo do dump: dis.py <elf> <base> <ini> <fim>, marcando chamadas a imports"""
import sys, json, capstone
import vitarecomp.module as mm
el, base, a, b = sys.argv[1], int(sys.argv[2], 16), int(sys.argv[3], 16), int(sys.argv[4], 16)
m = mm.load(open(el, 'rb').read(), 'x')
from vitarecomp import nids
db = nids.load_db()
stubs = {i.stub_addr: f"{i.library}:{nids.name_of(i.library_nid, i.nid, db) or hex(i.nid)}" for i in m.imports}
md = capstone.Cs(capstone.CS_ARCH_ARM, capstone.CS_MODE_THUMB)
code = bytes(m.read(a & ~1, b - a))
for i in md.disasm(code, a & ~1):
    extra = ""
    if i.mnemonic.startswith("bl"):
        try:
            t = int(i.op_str.lstrip("#"), 16); extra = "   ; " + stubs.get(t, "")
        except ValueError: pass
    print(f"{i.address:08x}: {i.mnemonic:8s} {i.op_str}{extra}")
