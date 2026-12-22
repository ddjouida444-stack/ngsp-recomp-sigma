"""Para cada .gxp que o tradutor recusa: qual instrução (índice, fase) e os campos dela.

    python -P tools/usse_motivo.py <pasta de .gxp> [filtro de texto do motivo]
"""
import collections, glob, os, sys

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "vitarecomp"))
from vitarecomp.usse import translate as T  # noqa: E402
from vitarecomp.usse.decode import Program  # noqa: E402

_instr = T.Translator.instr if hasattr(T, "Translator") else None


def main():
    pasta, filtro = sys.argv[1], sys.argv[2] if len(sys.argv) > 2 else ""
    cls = next(v for v in vars(T).values() if isinstance(v, type) and hasattr(v, "instr") and hasattr(v, "smp"))
    orig = cls.instr
    ultimo = {}

    def espiao(self, ins, second):
        ultimo["ins"], ultimo["second"] = ins, second
        return orig(self, ins, second)
    cls.instr = espiao
    vistos = collections.Counter()
    for path in sorted(glob.glob(os.path.join(pasta, "*.gxp"))):
        blob = open(path, "rb").read()
        ultimo.clear()
        try:
            T.translate(Program.parse(blob))
            continue
        except T.Unsupported as e:
            motivo = str(e)
        except Exception as e:  # noqa
            motivo = "EXC " + repr(e)
        if filtro not in motivo:
            continue
        ins = ultimo.get("ins")
        chave = (motivo, ins.op if ins else "?")
        vistos[chave] += 1
        if vistos[chave] <= 2:
            print("%s: %s" % (os.path.basename(path), motivo))
            if ins is not None:
                print("   %s (%s) %s" % (ins.op, "sec" if ultimo["second"] else "pri",
                                         " ".join("%s=%s" % kv for kv in sorted(ins.f.items()))))


if __name__ == "__main__":
    main()
