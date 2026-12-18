# Post-script do PlatformIO: acrescenta ao firmware.bin os nomes de funcoes e variaveis do firmware.elf,
# para a pagina do depurador mostrar nomes sem precisar carregar o .elf.
#
#   extra_scripts = post:scripts/webdbg_symbols.py
#
# Os dados vao DEPOIS do fim da imagem (o bootloader le so ate o fim descrito no cabecalho e ignora o
# resto), entao o .elf e os enderecos nao mudam. Formato: "WDBGSYM1" + tamanho (u32) + crc32 (u32) +
# JSON compactado com gzip: {"v":1,"sha":<sha256 do .elf>,"arch":..,"f":[[nome,end,tam]],
# "o":[[nome,end,tam,static,secao]]}. O ESP32 serve isso em /symbols.json.
import gzip
import hashlib
import json
import os
import struct
import zlib

Import("env")  # noqa: F821  (injetado pelo PlatformIO)

MAGIC = b"WDBGSYM1"


def elf_symbols(data):
    if data[:4] != b"\x7fELF" or data[4] != 1:
        raise ValueError("nao e um ELF de 32 bits")
    e = "<" if data[5] == 1 else ">"
    machine, = struct.unpack_from(e + "H", data, 18)
    shoff, = struct.unpack_from(e + "I", data, 0x20)
    shentsize, shnum, shstrndx = struct.unpack_from(e + "HHH", data, 0x2E)
    # (nome, tipo, flags, endereco, offset, tamanho, link, info, alinhamento, entsize)
    sh = [struct.unpack_from(e + "10I", data, shoff + i * shentsize) for i in range(shnum)]

    def cstr(off):
        return data[off:data.index(b"\0", off)].decode("latin1")

    secname = [cstr(sh[shstrndx][4] + s[0]) for s in sh]
    symtab = next(s for s in sh if s[1] == 2)
    strtab = sh[symtab[6]]
    funcs, objs = [], []
    for off in range(symtab[4], symtab[4] + symtab[5], 16):
        name, value, size, info, _other, shndx = struct.unpack_from(e + "IIIBBH", data, off)
        typ, bind = info & 15, info >> 4
        if not size or not name or shndx == 0 or shndx >= 0xFF00 or typ not in (1, 2):
            continue
        n = cstr(strtab[4] + name)
        if typ == 2:
            funcs.append([n, value, size])
        else:
            objs.append([n, value, size, 1 if bind == 0 else 0, secname[shndx]])
    arch = {94: "xtensa", 243: "riscv"}.get(machine, "m%d" % machine)
    return arch, funcs, objs


def image_len(b):
    """Tamanho da imagem do ESP32 pelo cabecalho: segmentos + checksum (alinhado a 16) + SHA opcional."""
    if b[0] != 0xE9:
        raise ValueError("firmware.bin sem o cabecalho de imagem do ESP32")
    pos = 24
    for _ in range(b[1]):
        _addr, ln = struct.unpack_from("<II", b, pos)
        pos += 8 + ln
    pos = (pos + 1 + 15) & ~15
    return pos + (32 if b[23] else 0)


def append_symbols(source, target, env):
    bin_path = str(target[0])
    elf_path = os.path.splitext(bin_path)[0] + ".elf"
    elf = open(elf_path, "rb").read()
    arch, funcs, objs = elf_symbols(elf)
    doc = {"v": 1, "sha": hashlib.sha256(elf).hexdigest(), "arch": arch, "f": funcs, "o": objs}
    gz = gzip.compress(json.dumps(doc, separators=(",", ":")).encode(), 9)

    img = open(bin_path, "rb").read()
    img = img[:image_len(img)]   # tira simbolos de uma execucao anterior, se houver
    with open(bin_path, "wb") as f:
        f.write(img + MAGIC + struct.pack("<II", len(gz), zlib.crc32(gz) & 0xFFFFFFFF) + gz)
    print("webdbg_symbols: %d funcoes e %d variaveis acrescentadas ao firmware.bin (%d bytes)"
          % (len(funcs), len(objs), len(gz) + 16))


env.AddPostAction("$BUILD_DIR/${PROGNAME}.bin", append_symbols)  # noqa: F821
