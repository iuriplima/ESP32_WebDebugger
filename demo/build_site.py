# Monta o site da demonstracao (GitHub Pages) em demo/_site:
#   index.html   a pagina do depurador, com o demo.js carregado antes do script dela
#   demo.js      o ESP32 simulado
#   symbols.json nomes, codigo e mapa endereco -> linha do firmware da demonstracao
#
# Antes: compilar a demo (pio run -e esp32dev). Depois: publicar demo/_site no branch gh-pages.
#   python demo/build_site.py
import json
import os
import re
import shutil
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "demo", "_site")
ELF = os.path.join(ROOT, ".pio", "build", "esp32dev", "firmware.elf")

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(ROOT, "lib", "webdbg", "tools"))
import webdbg_symbols  # noqa: E402

if not os.path.isfile(ELF):
    sys.exit("falta %s: compile antes com  pio run -e esp32dev" % ELF)

doc = webdbg_symbols.build_doc(open(ELF, "rb").read(), ROOT)
if not doc["files"] or not doc["fe"]:
    sys.exit("o .elf nao trouxe o codigo da demo (compilou com 'lib_deps = webdbg'?)")

shutil.rmtree(OUT, ignore_errors=True)
os.makedirs(OUT)

with open(os.path.join(OUT, "symbols.json"), "w", encoding="utf-8", newline="\n") as f:
    json.dump(doc, f, separators=(",", ":"))

page = open(os.path.join(ROOT, "lib", "webdbg", "web", "index.html"), encoding="utf-8").read()
m = re.search(r"<script>\r?\n'use strict';", page)   # o script principal da pagina
if not m:
    sys.exit("nao achei o script da pagina para injetar o demo.js")
page = page[:m.start()] + '<script src="demo.js"></script>\n' + page[m.start():]
page = page.replace("<title>ESP32 Web Debugger</title>", "<title>ESP32 Web Debugger (demonstracao)</title>", 1)
with open(os.path.join(OUT, "index.html"), "w", encoding="utf-8", newline="\n") as f:
    f.write(page)

shutil.copy(os.path.join(ROOT, "demo", "demo.js"), OUT)
open(os.path.join(OUT, ".nojekyll"), "w").close()   # o GitHub Pages serve os arquivos como estao

print("site em %s: %d arquivos-fonte, %d funcoes, symbols.json com %d kB"
      % (OUT, len(doc["files"]), len(doc["f"]), os.path.getsize(os.path.join(OUT, "symbols.json")) // 1024))
