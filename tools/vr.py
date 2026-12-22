"""vitarecomp do vita-recomp-lab (só lido) com dois ajustes para executáveis EXEC (o eboot do SFxT):
1. módulo EXEC no próprio endereço de link passa como está (o GoW só tinha módulos relocáveis);
2. sem relocações não há ponteiros de código como semente. Sementes extras: o início de cada função do
   .ARM.exidx e as palavras ímpares dos segmentos de dados que apontam para código (vtables, callbacks)."""
import sys, os, runpy, struct
import vitarecomp.module as mm
import vitarecomp.arm.image as im

_load = mm.load
def load(data, name, load_base=None, *a, **k):
    try:
        return _load(data, name, load_base=load_base, *a, **k)
    except mm.ModuleError as e:
        if "relocáveis" not in str(e): raise
        m = _load(data, name, None, *a, **k)
        if min(s.vaddr for s in m.segments) != load_base:
            raise mm.ModuleError(f"{name}: EXEC fora do endereço de link (0x{load_base:08x})")
        return m
mm.load = load

def _prel31(w, at):
    v = w & 0x7FFFFFFF
    if v & 0x40000000: v -= 0x80000000
    return (at + v) & 0xFFFFFFFF

_from = im.from_vita_module
def from_vita_module(mod):
    img = _from(mod)
    if mod.elf_type == mm.ET_SCE_RELEXEC:
        return img
    n0 = len(img.code_ptrs)
    ex = 0
    rng = mod.exidx
    if not rng and mod.info_addr:
        f = struct.unpack_from("<15I", mod.read(mod.info_addr, 0x5C), 0x20)
        base = mod.segments[0].vaddr
        if f[12] > f[11]: rng = (base + f[11], base + f[12])
    if rng:
        a, end = rng
        while a + 8 <= end:
            fn = _prel31(img.u32(a), a)
            if img.is_code(fn):
                w = img.u32(fn)
                arm = (w & 0xFFFF0000) == 0xE92D0000 or (w & 0x0FFF0000) == 0x052D0000
                img.code_ptrs.add(fn if arm else fn | 1)
                ex += 1
            a += 8
    dp = 0
    for s in img.segments:
        if s.exec: continue
        for k in range(0, len(s.data) - 3, 4):
            v = struct.unpack_from("<I", s.data, k)[0]
            if v & 1 and img.is_code(v):
                img.code_ptrs.add(v); dp += 1
    print(f"vr: sementes EXEC: {ex} do exidx, {dp} ponteiros em dados, {len(img.code_ptrs) - n0} novas",
          file=sys.stderr)
    return img
im.from_vita_module = from_vita_module

# 3. memória: o Decoder guardava o CsInsn (detail=True, alguns KB cada) de todas as instruções; com os ~13 MB de
#    Thumb do eboot isso passou de 18 GB e matou a sessão. Aqui cada instrução guarda só bytes e campos leves, e o
#    CsInsn volta sob demanda (cache LRU). Dentro de bloco IT redecodifica o bloco inteiro, como o original faz.
import collections
import vitarecomp.arm.analysis as an

_LRU_MAX = int(os.environ.get("VR_CS_CACHE", "300000"))
_lru = collections.OrderedDict()

class LazyInsn:
    __slots__ = ("addr", "size", "thumb", "name", "raw", "uf", "_it", "_dec")
    def __init__(self, c, thumb, it, dec):
        name = c.insn_name() or c.mnemonic
        if name.endswith("s") and name[:-1] in an._FLAG_SETTING:
            name = name[:-1]
        raw = bytes(c.bytes)
        self.addr, self.size, self.thumb, self.name, self.raw = c.address, c.size, thumb, name, raw
        self.uf = an._s_bit(name, raw, thumb, c.update_flags)
        self._it, self._dec = it, dec
        _put((self.addr, thumb), c)
    @property
    def next(self):
        return self.addr + self.size
    @property
    def cs(self):
        k = (self.addr, self.thumb)
        c = _lru.get(k)
        if c is not None:
            _lru.move_to_end(k)
            return c
        md = self._dec.md[self.thumb]
        if self._it is None:
            c = next(md.disasm(self.raw, self.addr, 1))
        else:
            it_addr, count = self._it
            block = self._dec.img.read(it_addr, 2 + 4 * count)
            for x in list(md.disasm(block, it_addr, count + 1))[1:]:
                _put((x.address, self.thumb), x)
                if x.address == self.addr:
                    c = x
        _put(k, c)
        return c

def _put(k, c):
    _lru[k] = c
    _lru.move_to_end(k)
    while len(_lru) > _LRU_MAX:
        _lru.popitem(last=False)

def _at(self, addr, thumb):
    key = (addr, thumb)
    if key in self.cache:
        return self.cache[key]
    ins = None
    try:
        raw = self.img.read(addr, 4)
    except ValueError:
        raw = b""
    for c in self.md[thumb].disasm(raw, addr, 1):
        ins = LazyInsn(c, thumb, None, self)
    self.cache[key] = ins
    if ins is not None and ins.name == "it":
        count = len(ins.cs.mnemonic.split(".")[0]) - 1
        block = self.img.read(addr, 2 + 4 * count)
        for c in list(self.md[thumb].disasm(block, addr, count + 1))[1:]:
            self.cache[(c.address, thumb)] = LazyInsn(c, thumb, (addr, count), self)
    return ins
an.Decoder.at = _at

sys.argv[0] = "vitarecomp"
runpy.run_module("vitarecomp", run_name="__main__")
