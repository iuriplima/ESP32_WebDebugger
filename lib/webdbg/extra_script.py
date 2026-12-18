# Script da biblioteca webdbg (library.json -> build.extraScript). O PlatformIO roda este arquivo para
# toda biblioteca que encontra nas pastas, esteja ela em uso ou nao; por isso o depurador so e ligado
# quando "webdbg" aparece no lib_deps do ambiente. Comentar essa linha desliga tudo:
#
#   [env:meu_esp]
#   lib_deps = webdbg
#
# Ligado, este script:
#   - embute a pagina (web/index.html -> src/webdbg_index_html.c);
#   - compila a biblioteca com WEBDBG_AUTO=1 e faz o linker embrulhar initArduino() (o depurador sobe
#     sozinho, sem nada no codigo do projeto) e WebServer::begin() (portal cativo no servidor do projeto);
#   - compila os fontes do projeto e as bibliotecas de dentro dele com -fsanitize-coverage=trace-pc
#     (pontos de parada clicando na linha);
#   - acrescenta ao firmware.bin os nomes, os fontes e o mapa endereco -> linha (tools/webdbg_symbols.py).
import os
import sys

Import("env", "pio_lib_builder")  # noqa: F821  (injetados pelo PlatformIO)

LIB_DIR = pio_lib_builder.path  # noqa: F821


def embed_page():
    """web/index.html -> src/webdbg_index_html.c (so regrava quando o HTML mudou)."""
    src = os.path.join(LIB_DIR, "web", "index.html")
    dst = os.path.join(LIB_DIR, "src", "webdbg_index_html.c")
    if os.path.exists(dst) and os.path.getmtime(dst) >= os.path.getmtime(src):
        return
    data = open(src, "rb").read()
    lines = ["    " + ",".join("0x%02x" % b for b in data[i:i + 24]) + "," for i in range(0, len(data), 24)]
    with open(dst, "w", newline="\n") as f:
        f.write("/* GERADO pelo extra_script.py a partir de web/index.html; nao editar. */\n")
        f.write("#include <stddef.h>\n\nconst char webdbg_index_html[] = {\n")
        f.write("\n".join(lines))
        f.write("\n    0x00\n};\nconst size_t webdbg_index_html_len = %d;\n" % len(data))
    print("webdbg: pagina embutida (%d bytes)" % len(data))


def enabled():
    deps = env.GetProjectOption("lib_deps", [])  # noqa: F821
    return any("webdbg" in str(d) for d in deps)


embed_page()   # sempre: a biblioteca pode entrar no build so por um #include "webdbg.h"

if enabled():
    glob_env = DefaultEnvironment()  # noqa: F821
    env.Append(CPPDEFINES=[("WEBDBG_AUTO", 1)])  # noqa: F821
    glob_env.Append(LINKFLAGS=[
        "-Wl,--wrap=initArduino",
        "-Wl,--wrap=_ZN9WebServer5beginEv",   # WebServer::begin()
        "-Wl,--wrap=_ZN9WebServer5beginEt",   # WebServer::begin(uint16_t)
    ])

    try:
        Import("projenv")  # noqa: F821
        projenv.Append(CCFLAGS=["-fsanitize-coverage=trace-pc"])  # noqa: F821
    except Exception:
        print("webdbg: aviso: nao consegui ligar os pontos de parada nos fontes do projeto")

    # As bibliotecas do proprio projeto (pastas dentro dele, como lib/) tambem ganham os ganchos. Cada
    # biblioteca compila com o ambiente dela, e algumas sao criadas depois desta: o sinal entra na hora
    # de compilar cada uma. Ficam de fora esta biblioteca (o gancho nao pode chamar a si mesmo), as
    # baixadas (.pio/libdeps) e as do framework.
    proj = os.path.normcase(os.path.abspath(env.subst("$PROJECT_DIR")))  # noqa: F821
    this = os.path.normcase(os.path.abspath(LIB_DIR))

    def own_lib(lb):
        p = os.path.normcase(os.path.abspath(lb.path))
        return p.startswith(proj + os.sep) and os.sep + ".pio" + os.sep not in p and p != this

    base = next((c for c in type(pio_lib_builder).__mro__ if c.__name__ == "LibBuilderBase"), None)  # noqa: F821
    if base is not None and not getattr(base, "_webdbg", False):
        orig_build = base.build

        def build(self):
            if not self.is_built and own_lib(self):
                self.env.Append(CCFLAGS=["-fsanitize-coverage=trace-pc"])
            return orig_build(self)
        base.build = build
        base._webdbg = True
    elif base is None:
        print("webdbg: aviso: as bibliotecas de lib/ ficam sem pontos de parada")

    sys.dont_write_bytecode = True   # nao deixa __pycache__ dentro da biblioteca
    sys.path.insert(0, os.path.join(LIB_DIR, "tools"))
    import webdbg_symbols  # noqa: E402

    def _append(target, source, env):
        bin_path = str(target[0])
        webdbg_symbols.append_symbols(bin_path, os.path.splitext(bin_path)[0] + ".elf", env.subst("$PROJECT_DIR"))

    # Os dados entram no PROPRIO comando que gera o firmware.bin (ElfToBin do espressif32), e nao num
    # AddPostAction: com o AddPostAction o PlatformIO via o .bin mudado depois de gerado, refazia o .bin
    # no build seguinte sem rodar a acao, e o firmware.bin (e o Upload) ficava sem os dados.
    elf2bin = glob_env["BUILDERS"].get("ElfToBin")
    if elf2bin is not None and not getattr(elf2bin, "_webdbg", False):
        elf2bin.action = glob_env.Action([elf2bin.action, glob_env.VerboseAction(
            _append, "webdbg: acrescentando nomes e codigo ao $TARGET")])
        elf2bin._webdbg = True
    elif elf2bin is None:
        print("webdbg: aviso: nao achei o ElfToBin; o firmware.bin vai sem nomes e codigo")
    print("webdbg: depurador web LIGADO neste ambiente (para tirar, comente 'lib_deps = webdbg')")
