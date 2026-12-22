"""Conta, nos .gxp de uma pasta, as instruções que o tradutor ainda recusa, com os campos que importam.

    python -P tools/usse_falhas.py <pasta com .gxp>
"""
import collections, glob, os, sys

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "vitarecomp"))
from vitarecomp.usse.decode import Program  # noqa: E402
from vitarecomp.usse.disasm import lower  # noqa: E402

FMT = {0: "u8", 1: "s8", 2: "o8", 3: "u16", 4: "s16", 5: "f16", 6: "f32", 7: "c10"}


def main():
    cont = collections.Counter()
    exemplo = {}
    for path in sorted(glob.glob(os.path.join(sys.argv[1], "*.gxp"))):
        p = Program.parse(open(path, "rb").read())
        for second in (False, True):
            for ins in (p.secondary if second else p.primary) or []:
                f = ins.f
                if ins.op == "vpck":
                    try:
                        ok = lower(ins, second) is not None
                    except Exception:
                        ok = False
                    k = "vpck %s->%s scale=%d rep=%d%s" % (FMT.get(f["src_fmt"]), FMT.get(f["dest_fmt"]), f["scale"],
                                                       f["repeat_count"], "" if ok else "  (RECUSADO)")
                elif ins.op == "smp":
                    k = "smp lod=%d dim=%d sb=%d fconv=%d" % (f["lod_mode"], f["dim"], f["sb_mode"], f["fconv_type"])
                elif ins.op == "vcomp":
                    k = "vcomp " + " ".join("%s=%s" % (a, f[a]) for a in sorted(f) if a in ("op", "src_type", "dest_type", "repeat_count", "write_mask"))
                elif ins.op in ("vldst", "vmov", "sop2m", "sop2", "sop3"):
                    try:
                        ok = lower(ins, second) is not None
                    except Exception:
                        ok = False
                    if ok:
                        continue
                    keys = {"vldst": ("op1", "data_type", "src1_bank", "moe_expand", "mask_count"),
                            "vmov": ("move_data_type", "move_type", "test_type", "dest_bank_sel"),
                            }.get(ins.op, tuple(sorted(f)))
                    k = ins.op + " " + " ".join("%s=%s" % (a, f.get(a)) for a in keys if a in f) + "  (RECUSADO)"
                else:
                    continue
                cont[k] += 1
                exemplo.setdefault(k, os.path.basename(path))
    for k, n in cont.most_common():
        print("%5d  %-55s ex. %s" % (n, k, exemplo[k]))


if __name__ == "__main__":
    main()
