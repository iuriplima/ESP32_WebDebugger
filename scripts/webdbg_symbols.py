# Post-script do PlatformIO: acrescenta ao firmware.bin o que a pagina do depurador precisa para mostrar
# nomes e codigo sem carregar o .elf:
#   - funcoes e variaveis (tabela de simbolos do .elf);
#   - os arquivos-fonte do projeto e o mapa endereco -> arquivo:linha (tabela de linhas do DWARF).
#
#   extra_scripts = post:scripts/webdbg_symbols.py
#
# Os dados vao DEPOIS do fim da imagem (o bootloader le so ate o fim descrito no cabecalho e ignora o
# resto), entao o .elf e os enderecos nao mudam. Formato: "WDBGSYM1" + tamanho (u32) + crc32 (u32) +
# JSON compactado com gzip, servido pelo ESP32 em /symbols.json:
#   {"v":2, "sha":<sha256 do .elf>, "arch":..,
#    "f":[[nome,end,tam]], "o":[[nome,end,tam,static,secao]],
#    "files":[caminho relativo ao projeto], "src":[texto de cada arquivo],
#    "rows":[end,arquivo,linha, ...]}   (arquivo -1 = fora do projeto, -2 = fim de sequencia)
#
# Teste fora do PlatformIO:  python scripts/webdbg_symbols.py <firmware.elf> <pasta do projeto>
import gzip
import hashlib
import json
import os
import struct
import sys
import zlib

MAGIC = b"WDBGSYM1"
MAX_FILE = 256 * 1024      # arquivo-fonte maior que isso nao vai junto
MAX_SRC_TOTAL = 1536 * 1024


# ---------------------------------------------------------------------------------------------- ELF
class Elf:
    def __init__(self, data):
        if data[:4] != b"\x7fELF" or data[4] != 1:
            raise ValueError("nao e um ELF de 32 bits")
        self.d = data
        self.e = "<" if data[5] == 1 else ">"
        self.machine, = struct.unpack_from(self.e + "H", data, 18)
        shoff, = struct.unpack_from(self.e + "I", data, 0x20)
        shentsize, shnum, shstrndx = struct.unpack_from(self.e + "HHH", data, 0x2E)
        # (nome, tipo, flags, endereco, offset, tamanho, link, info, alinhamento, entsize)
        self.sh = [struct.unpack_from(self.e + "10I", data, shoff + i * shentsize) for i in range(shnum)]
        self.secname = [self.cstr(self.sh[shstrndx][4] + s[0]) for s in self.sh]

    def cstr(self, off):
        return self.d[off:self.d.index(b"\0", off)].decode("latin1")

    def section(self, name):
        for s, n in zip(self.sh, self.secname):
            if n == name:
                return s
        return None

    def symbols(self):
        symtab = next(s for s in self.sh if s[1] == 2)
        strtab = self.sh[symtab[6]]
        funcs, objs = [], []
        for off in range(symtab[4], symtab[4] + symtab[5], 16):
            name, value, size, info, _other, shndx = struct.unpack_from(self.e + "IIIBBH", self.d, off)
            typ, bind = info & 15, info >> 4
            if not size or not name or shndx == 0 or shndx >= 0xFF00 or typ not in (1, 2):
                continue
            n = self.cstr(strtab[4] + name)
            if typ == 2:
                funcs.append([n, value, size])
            else:
                objs.append([n, value, size, 1 if bind == 0 else 0, self.secname[shndx]])
        return funcs, objs


# --------------------------------------------------------------------- DWARF: tabela de linhas (v2-v4)
def uleb(b, p):
    r = s = 0
    while True:
        x = b[p]
        p += 1
        r |= (x & 0x7F) << s
        s += 7
        if x < 0x80:
            return r, p


def sleb(b, p):
    r = s = 0
    while True:
        x = b[p]
        p += 1
        r |= (x & 0x7F) << s
        s += 7
        if x < 0x80:
            if x & 0x40:
                r -= 1 << s
            return r, p


def is_abs(path):
    return path.startswith(("/", "\\")) or (len(path) > 1 and path[1] == ":")


FORM_FIXED = {0x05: 2, 0x06: 4, 0x07: 8, 0x0B: 1, 0x0C: 1, 0x0E: 4, 0x11: 1, 0x12: 2, 0x13: 4, 0x14: 8,
              0x17: 4, 0x19: 0, 0x20: 8}


def cu_info(elf):
    """{offset da tabela de linhas: (comp_dir, producer)} lido do DIE raiz de cada unidade de
    compilacao. O producer traz as opcoes do gcc (-grecord-gcc-switches, padrao do gcc)."""
    info, abbrev, strs = elf.section(".debug_info"), elf.section(".debug_abbrev"), elf.section(".debug_str")
    out = {}
    if not info or not abbrev:
        return out
    d, E = elf.d, elf.e

    def strp(off):
        return elf.cstr(strs[4] + off) if strs else ""

    p, end = info[4], info[4] + info[5]
    while p + 11 <= end:
        unit_len, = struct.unpack_from(E + "I", d, p)
        if unit_len >= 0xFFFFFFF0:
            break
        unit_end = p + 4 + unit_len
        ver, abbr_off = struct.unpack_from(E + "HI", d, p + 4)
        addr_size = d[p + 10]
        if ver not in (2, 3, 4):
            p = unit_end
            continue
        q = p + 11
        code, q = uleb(d, q)
        # acha a abreviacao desse codigo
        a = abbrev[4] + abbr_off
        attrs = None
        while True:
            c, a = uleb(d, a)
            if c == 0:
                break
            _tag, a = uleb(d, a)
            a += 1   # children
            lst = []
            while True:
                at, a = uleb(d, a)
                fm, a = uleb(d, a)
                if at == 0 and fm == 0:
                    break
                lst.append((at, fm))
            if c == code:
                attrs = lst
                break
        comp_dir, producer, stmt = "", "", None
        try:
            for at, fm in attrs or []:
                val = None
                if fm == 0x01:                      # addr
                    q += addr_size
                elif fm == 0x08:                    # string
                    val = d[q:d.index(b"\0", q)].decode("latin1")
                    q += len(val) + 1
                elif fm == 0x0E:                    # strp
                    off, = struct.unpack_from(E + "I", d, q)
                    val = strp(off)
                    q += 4
                elif fm in (0x06, 0x17) and at == 0x10:   # stmt_list
                    stmt, = struct.unpack_from(E + "I", d, q)
                    q += 4
                elif fm in FORM_FIXED:
                    q += FORM_FIXED[fm]
                elif fm == 0x10:                    # ref_addr
                    q += addr_size if ver == 2 else 4
                elif fm in (0x0D, 0x0F, 0x15):      # sdata, udata, ref_udata
                    _, q = uleb(d, q)
                elif fm in (0x09, 0x18):            # block, exprloc
                    n, q = uleb(d, q)
                    q += n
                elif fm == 0x0A:
                    q += 1 + d[q]
                elif fm == 0x03:
                    q += 2 + struct.unpack_from(E + "H", d, q)[0]
                elif fm == 0x04:
                    q += 4 + struct.unpack_from(E + "I", d, q)[0]
                else:
                    break                           # forma desconhecida: para aqui
                if at == 0x1B and val is not None:
                    comp_dir = val
                elif at == 0x25 and val is not None:
                    producer = val
        except (IndexError, ValueError, struct.error):
            pass
        if stmt is not None:
            out[stmt] = (comp_dir, producer)
        p = unit_end
    return out


def line_programs(elf, comp_dir, cus=None):
    """Gera, por unidade de compilacao, (lista de arquivos absolutos, linhas [(end, i_arquivo, linha)]).
    i_arquivo = -2 marca fim de sequencia (o endereco deixa de pertencer a qualquer linha)."""
    sec = elf.section(".debug_line")
    if sec is None:
        return
    d, E = elf.d, elf.e
    p, end = sec[4], sec[4] + sec[5]
    base_dir = comp_dir
    while p + 4 <= end:
        unit_off = p - sec[4]
        cu_dir, producer = (cus or {}).get(unit_off, ("", ""))
        comp_dir = cu_dir or base_dir
        instrumented = "-finstrument-functions" in producer
        unit_len, = struct.unpack_from(E + "I", d, p)
        p += 4
        if unit_len >= 0xFFFFFFF0:
            return   # DWARF de 64 bits: nao suportado
        unit_end = p + unit_len
        ver, = struct.unpack_from(E + "H", d, p)
        if ver not in (2, 3, 4):
            p = unit_end
            continue
        hdr_len, = struct.unpack_from(E + "I", d, p + 2)
        q = p + 6
        prog = q + hdr_len
        min_inst = d[q]
        q += 1
        if ver >= 4:
            q += 1   # maximum_operations_per_instruction
        default_is_stmt = d[q]
        line_base = struct.unpack_from("b", d, q + 1)[0]
        line_range = d[q + 2]
        opcode_base = d[q + 3]
        std_lens = d[q + 4:q + 4 + opcode_base - 1]
        q += 4 + opcode_base - 1
        dirs = []
        while d[q]:
            s = d[q:d.index(b"\0", q)].decode("latin1")
            dirs.append(s)
            q += len(s) + 1
        q += 1
        files = []

        def add_file(name, di):
            if not is_abs(name):
                base = comp_dir if di == 0 or di > len(dirs) else dirs[di - 1]
                if not is_abs(base):
                    base = os.path.join(comp_dir, base)
                name = os.path.join(base, name)
            files.append(os.path.normpath(name))

        while d[q]:
            s = d[q:d.index(b"\0", q)].decode("latin1")
            q += len(s) + 1
            di, q = uleb(d, q)
            _, q = uleb(d, q)
            _, q = uleb(d, q)
            add_file(s, di)

        rows = []
        q = prog
        addr, fidx, line, is_stmt = 0, 1, 1, default_is_stmt
        while q < unit_end:
            op = d[q]
            q += 1
            if op >= opcode_base:
                adj = op - opcode_base
                addr += (adj // line_range) * min_inst
                line += line_base + adj % line_range
                rows.append((addr, fidx - 1, line))
            elif op == 0:   # estendido
                ln, q = uleb(d, q)
                sub = d[q]
                if sub == 1:      # end_sequence
                    rows.append((addr, -2, 0))
                    addr, fidx, line, is_stmt = 0, 1, 1, default_is_stmt
                elif sub == 2:    # set_address
                    addr, = struct.unpack_from(E + "I", d, q + 1)
                elif sub == 3:    # define_file
                    r = q + 1
                    s = d[r:d.index(b"\0", r)].decode("latin1")
                    r += len(s) + 1
                    di, r = uleb(d, r)
                    add_file(s, di)
                q += ln
            elif op == 1:   # copy
                rows.append((addr, fidx - 1, line))
            elif op == 2:   # advance_pc
                v, q = uleb(d, q)
                addr += v * min_inst
            elif op == 3:   # advance_line
                v, q = sleb(d, q)
                line += v
            elif op == 4:   # set_file
                fidx, q = uleb(d, q)
            elif op == 5:   # set_column
                _, q = uleb(d, q)
            elif op == 6:   # negate_stmt
                is_stmt = not is_stmt
            elif op == 8:   # const_add_pc
                addr += ((255 - opcode_base) // line_range) * min_inst
            elif op == 9:   # fixed_advance_pc
                v, = struct.unpack_from(E + "H", d, q)
                addr += v
                q += 2
            elif op in (7, 10, 11):
                pass
            else:           # opcode padrao desconhecido: pula os argumentos
                for _ in range(std_lens[op - 1] if op - 1 < len(std_lens) else 0):
                    _, q = uleb(d, q)
        yield files, rows, instrumented
        p = unit_end


def build_doc(elf_bytes, project_dir):
    elf = Elf(elf_bytes)
    funcs, objs = elf.symbols()
    proj = os.path.normcase(os.path.normpath(project_dir))

    def in_project(path):
        n = os.path.normcase(path)
        return (n.startswith(proj + os.sep) and os.sep + ".pio" + os.sep not in n
                and os.sep + "webdbg" + os.sep not in n and os.path.isfile(path))

    files, findex, all_rows = [], {}, []
    first_at = {}   # endereco -> (arquivo, linha, instrumentada) da 1a linha nesse endereco
    for unit_files, rows, instrumented in line_programs(elf, project_dir, cu_info(elf)):
        local = []
        for f in unit_files:
            if in_project(f):
                if f not in findex:
                    findex[f] = len(files)
                    files.append(f)
                local.append(findex[f])
            else:
                local.append(-1)
        if not any(i >= 0 for i in local):
            continue   # unidade de fora do projeto (framework, bibliotecas pre-compiladas)
        for a, fi, ln in rows:
            gf = -2 if fi == -2 else (local[fi] if 0 <= fi < len(local) else -1)
            all_rows.append((a, gf, ln))
            if gf >= 0 and a not in first_at:
                first_at[a] = (gf, ln, 1 if instrumented else 0)
    all_rows.sort(key=lambda r: r[0])

    src, total = [], 0
    for f in files:
        try:
            text = open(f, "rb").read()
        except OSError:
            text = b""
        if len(text) > MAX_FILE or total + len(text) > MAX_SRC_TOTAL:
            text = b"/* arquivo grande demais para ir junto no firmware */\n"
        total += len(text)
        src.append(text.decode("utf-8", "replace"))

    flat = []
    for a, fi, ln in all_rows:
        flat += (a, fi, ln)
    fe = []   # funcoes do projeto: end, arquivo, linha, instrumentada (aceita ponto de parada)
    for name, addr, _size in funcs:
        if addr in first_at:
            fe += (addr,) + first_at[addr]
    rel = [os.path.relpath(f, project_dir).replace("\\", "/") for f in files]
    arch = {94: "xtensa", 243: "riscv"}.get(elf.machine, "m%d" % elf.machine)
    return {"v": 2, "sha": hashlib.sha256(elf_bytes).hexdigest(), "arch": arch, "f": funcs, "o": objs,
            "files": rel, "src": src, "rows": flat, "fe": fe}


# ------------------------------------------------------------------------------------- firmware.bin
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


def append_symbols(bin_path, elf_path, project_dir):
    doc = build_doc(open(elf_path, "rb").read(), project_dir)
    gz = gzip.compress(json.dumps(doc, separators=(",", ":")).encode(), 9)
    img = open(bin_path, "rb").read()
    img = img[:image_len(img)]   # tira dados de uma execucao anterior, se houver
    with open(bin_path, "wb") as f:
        f.write(img + MAGIC + struct.pack("<II", len(gz), zlib.crc32(gz) & 0xFFFFFFFF) + gz)
    print("webdbg_symbols: %d funcoes, %d variaveis, %d arquivos-fonte, %d linhas -> firmware.bin (+%d bytes)"
          % (len(doc["f"]), len(doc["o"]), len(doc["files"]), len(doc["rows"]) // 3, len(gz) + 16))


try:
    Import("env")  # noqa: F821  (injetado pelo PlatformIO)

    def _post(source, target, env):
        bin_path = str(target[0])
        append_symbols(bin_path, os.path.splitext(bin_path)[0] + ".elf", env.subst("$PROJECT_DIR"))

    env.AddPostAction("$BUILD_DIR/${PROGNAME}.bin", _post)  # noqa: F821
except NameError:
    if __name__ == "__main__" and len(sys.argv) == 3:
        doc = build_doc(open(sys.argv[1], "rb").read(), sys.argv[2])
        print("funcoes:", len(doc["f"]), "variaveis:", len(doc["o"]), "linhas:", len(doc["rows"]) // 3)
        fe = [doc["fe"][i:i + 4] for i in range(0, len(doc["fe"]), 4)]
        print("funcoes do projeto:", len(fe), "| com gancho (aceitam ponto de parada):", sum(x[3] for x in fe))
        for f, s in zip(doc["files"], doc["src"]):
            print("  %-50s %6d bytes" % (f, len(s)))
        gz = gzip.compress(json.dumps(doc, separators=(",", ":")).encode(), 9)
        print("compactado: %d bytes" % len(gz))
