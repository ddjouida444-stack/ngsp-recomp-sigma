"""Compila runtime/vitart/present/present.vert|frag com o glslc do NDK e gera runtime/vitart/present_shaders.h.

    python tools/gera_present_shaders.py
"""
import glob
import os
import struct
import subprocess
import sys

AQUI = os.path.dirname(os.path.abspath(__file__))
RAIZ = os.path.dirname(AQUI)
PASTA = os.path.join(RAIZ, "runtime", "vitart", "present")


def glslc():
    ndk = os.environ.get("ANDROID_NDK", "")
    lin = os.path.join(ndk, "shader-tools", "linux-x86_64", "glslc")
    if ndk and os.path.exists(lin): return lin
    sdk = os.path.join(os.environ.get("LOCALAPPDATA", ""), "Android", "Sdk", "ndk")
    achados = sorted(glob.glob(os.path.join(sdk, "*", "shader-tools", "windows-x86_64", "glslc.exe")))
    if not achados:
        sys.exit("glslc do NDK não encontrado em " + sdk)
    return achados[-1]


def palavras(spv):
    dados = open(spv, "rb").read()
    return struct.unpack("<%dI" % (len(dados) // 4), dados)


def main():
    g = glslc()
    saida = ["// Gerado de runtime/vitart/present/*.vert|frag por tools/gera_present_shaders.py (glslc do NDK). Não edite.",
             "#pragma once", "#include <cstdint>", ""]
    for nome, var in (("present.vert", "kPresentVert"), ("present.frag", "kPresentFrag")):
        src = os.path.join(PASTA, nome)
        spv = os.path.join(PASTA, nome.replace(".", "_") + ".spv")
        subprocess.check_call([g, "-O", "--target-env=vulkan1.0", src, "-o", spv])
        w = palavras(spv)
        saida.append("static const uint32_t %s[%d] = {" % (var, len(w)))
        for i in range(0, len(w), 8):
            saida.append("    " + ", ".join("0x%08x" % x for x in w[i:i + 8]) + ",")
        saida.append("};")
        saida.append("")
    open(os.path.join(RAIZ, "runtime", "vitart", "present_shaders.h"), "w", encoding="utf-8", newline="\n").write("\n".join(saida))
    print("present_shaders.h gerado")


if __name__ == "__main__":
    main()
