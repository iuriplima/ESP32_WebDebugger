# Pre-script do PlatformIO: transforma lib/webdbg/web/index.html num arquivo C com a pagina
# (lib/webdbg/src/webdbg_index_html.c). So regrava quando o HTML mudou.
import os

Import("env")  # noqa: F821  (injetado pelo PlatformIO)

proj = env.subst("$PROJECT_DIR")  # noqa: F821
src = os.path.join(proj, "lib", "webdbg", "web", "index.html")
dst = os.path.join(proj, "lib", "webdbg", "src", "webdbg_index_html.c")

if not os.path.exists(dst) or os.path.getmtime(dst) < os.path.getmtime(src):
    data = open(src, "rb").read()
    lines = []
    for i in range(0, len(data), 24):
        lines.append("    " + ",".join("0x%02x" % b for b in data[i:i + 24]) + ",")
    with open(dst, "w", newline="\n") as f:
        f.write("/* GERADO por scripts/embed_web.py a partir de lib/webdbg/web/index.html; nao editar. */\n")
        f.write("#include <stddef.h>\n\n")
        f.write("const char webdbg_index_html[] = {\n")
        f.write("\n".join(lines))
        f.write("\n    0x00\n};\n")
        f.write("const size_t webdbg_index_html_len = %d;\n" % len(data))
    print("embed_web: pagina embutida (%d bytes)" % len(data))
