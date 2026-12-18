# Transforma a pagina do depurador (webdbg/web/index.html) num arquivo C (webdbg/src/webdbg_index_html.c).
#
# Como pre-script do PlatformIO:   extra_scripts = pre:scripts/embed_web.py
# Ou na mao, depois de editar a pagina:   python scripts/embed_web.py
#
# Procura a pasta webdbg em lib/ e em qualquer subpasta */lib/ do projeto. So regrava quando o HTML mudou.
import glob
import os

try:
    Import("env")  # noqa: F821  (injetado pelo PlatformIO)
    proj = env.subst("$PROJECT_DIR")  # noqa: F821
except NameError:
    proj = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

sources = glob.glob(os.path.join(proj, "lib", "webdbg", "web", "index.html")) + \
          glob.glob(os.path.join(proj, "*", "lib", "webdbg", "web", "index.html"))

for src in sources:
    dst = os.path.join(os.path.dirname(os.path.dirname(src)), "src", "webdbg_index_html.c")
    if os.path.exists(dst) and os.path.getmtime(dst) >= os.path.getmtime(src):
        continue
    data = open(src, "rb").read()
    lines = []
    for i in range(0, len(data), 24):
        lines.append("    " + ",".join("0x%02x" % b for b in data[i:i + 24]) + ",")
    with open(dst, "w", newline="\n") as f:
        f.write("/* GERADO por scripts/embed_web.py a partir de webdbg/web/index.html; nao editar. */\n")
        f.write("#include <stddef.h>\n\n")
        f.write("const char webdbg_index_html[] = {\n")
        f.write("\n".join(lines))
        f.write("\n    0x00\n};\n")
        f.write("const size_t webdbg_index_html_len = %d;\n" % len(data))
    print("embed_web: pagina embutida em %s (%d bytes)" % (os.path.relpath(dst, proj), len(data)))
