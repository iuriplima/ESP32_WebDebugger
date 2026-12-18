# Leitura do DWARF (v2-v4) dos arquivos do projeto, para a pagina mostrar valores com o tipo certo:
#   - tipos (inteiros, float, ponteiros, structs, vetores, enums...);
#   - variaveis globais e static, com endereco e tipo;
#   - parametros e variaveis locais de cada funcao, com onde ficam (registrador, pilha ou lista de
#     locais por faixa de endereco, como o gcc gera com -Os) e em que trecho da funcao valem;
#   - a regra do CFA de cada funcao (.debug_frame): com ela e o ponteiro de pilha, a pagina acha o
#     endereco das variaveis que estao na pilha.
# As expressoes de local ficam em hex: quem avalia e a pagina, com os registradores lidos na parada.
import struct

# tags
T_ARRAY, T_CLASS, T_ENUM, T_PARAM, T_BLOCK, T_MEMBER, T_PTR, T_REF, T_CU = 0x01, 0x02, 0x04, 0x05, 0x0B, 0x0D, 0x0F, 0x10, 0x11
T_STRUCT, T_SUBR, T_TYPEDEF, T_UNION, T_INLINED, T_SUBRANGE, T_BASE, T_CONST = 0x13, 0x15, 0x16, 0x17, 0x1D, 0x21, 0x24, 0x26
T_ENUMERATOR, T_SUBPROGRAM, T_VAR, T_VOLATILE, T_RESTRICT, T_RVREF = 0x28, 0x2E, 0x34, 0x35, 0x37, 0x42
# atributos
A_LOCATION, A_NAME, A_BYTE_SIZE, A_LOW_PC, A_HIGH_PC, A_CONST_VALUE = 0x02, 0x03, 0x0B, 0x11, 0x12, 0x1C
A_UPPER, A_ABSTRACT, A_COUNT, A_MEMBER_LOC, A_DECL, A_ENCODING = 0x2F, 0x31, 0x37, 0x38, 0x3C, 0x3E
A_FRAME_BASE, A_SPEC, A_TYPE, A_RANGES, A_BIT_SIZE, A_BIT_OFFSET, A_DATA_BIT_OFFSET = 0x40, 0x47, 0x49, 0x55, 0x0D, 0x0C, 0x6B
A_COMP_DIR = 0x1B
A_STMT_LIST, A_CALL_FILE, A_CALL_LINE = 0x10, 0x58, 0x59


def _uleb(b, p):
    r = s = 0
    while True:
        x = b[p]
        p += 1
        r |= (x & 0x7F) << s
        s += 7
        if x < 0x80:
            return r, p


def _sleb(b, p):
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


class Die:
    __slots__ = ("off", "tag", "at", "kids", "parent")

    def __init__(self, off, tag, parent):
        self.off, self.tag, self.at, self.kids, self.parent = off, tag, {}, [], parent


class Dwarf:
    def __init__(self, elf):
        self.elf = elf
        self.d, self.E = elf.d, elf.e
        sec = elf.section
        self.info, self.abbrev, self.strs = sec(".debug_info"), sec(".debug_abbrev"), sec(".debug_str")
        self.loc, self.ranges, self.frame = sec(".debug_loc"), sec(".debug_ranges"), sec(".debug_frame")
        self._abbr = {}
        self.dies = {}   # offset -> Die (so das unidades lidas)

    # ---- .debug_abbrev ----
    def abbrevs(self, off):
        if off in self._abbr:
            return self._abbr[off]
        d, a, tab = self.d, self.abbrev[4] + off, {}
        while True:
            code, a = _uleb(d, a)
            if code == 0:
                break
            tag, a = _uleb(d, a)
            kids = d[a]
            a += 1
            lst = []
            while True:
                at, a = _uleb(d, a)
                fm, a = _uleb(d, a)
                if at == 0 and fm == 0:
                    break
                lst.append((at, fm))
            tab[code] = (tag, kids, lst)
        self._abbr[off] = tab
        return tab

    # ---- .debug_info: unidades ----
    def units(self):
        """(offset, versao, tam. de endereco, abreviacoes, offset do 1o DIE, fim)"""
        if not self.info or not self.abbrev:
            return
        d, E = self.d, self.E
        p, end = self.info[4], self.info[4] + self.info[5]
        while p + 11 <= end:
            ln, = struct.unpack_from(E + "I", d, p)
            if ln >= 0xFFFFFFF0:
                return
            uend = p + 4 + ln
            ver, aoff = struct.unpack_from(E + "HI", d, p + 4)
            if ver in (2, 3, 4):
                yield p, ver, d[p + 10], aoff, p + 11, uend
            p = uend

    def _form(self, fm, q, cu, ver, asz):
        d, E = self.d, self.E
        if fm == 0x01:
            return struct.unpack_from(E + "I", d, q)[0], q + asz
        if fm in (0x0B, 0x11):   # data1, ref1
            v = d[q]
            return (v + cu if fm == 0x11 else v), q + 1
        if fm in (0x05, 0x12):   # data2, ref2
            v, = struct.unpack_from(E + "H", d, q)
            return (v + cu if fm == 0x12 else v), q + 2
        if fm in (0x06, 0x13, 0x17):   # data4, ref4, sec_offset
            v, = struct.unpack_from(E + "I", d, q)
            return (v + cu if fm == 0x13 else v), q + 4
        if fm in (0x07, 0x14, 0x20):   # data8, ref8, ref_sig8
            v, = struct.unpack_from(E + "Q", d, q)
            return (v + cu if fm == 0x14 else v), q + 8
        if fm == 0x0D:   # sdata
            return _sleb(d, q)
        if fm in (0x0F, 0x15):   # udata, ref_udata
            v, q = _uleb(d, q)
            return (v + cu if fm == 0x15 else v), q
        if fm == 0x08:   # string
            e = d.index(b"\0", q)
            return d[q:e].decode("latin1"), e + 1
        if fm == 0x0E:   # strp
            v, = struct.unpack_from(E + "I", d, q)
            return (self.elf.cstr(self.strs[4] + v) if self.strs else ""), q + 4
        if fm in (0x09, 0x18):   # block, exprloc
            n, q = _uleb(d, q)
            return bytes(d[q:q + n]), q + n
        if fm == 0x0A:   # block1
            n = d[q]
            return bytes(d[q + 1:q + 1 + n]), q + 1 + n
        if fm == 0x03:
            n, = struct.unpack_from(E + "H", d, q)
            return bytes(d[q + 2:q + 2 + n]), q + 2 + n
        if fm == 0x04:
            n, = struct.unpack_from(E + "I", d, q)
            return bytes(d[q + 4:q + 4 + n]), q + 4 + n
        if fm == 0x0C:   # flag
            return d[q] != 0, q + 1
        if fm == 0x19:   # flag_present
            return True, q
        if fm == 0x10:   # ref_addr (absoluto em .debug_info)
            n = asz if ver == 2 else 4
            v = struct.unpack_from(E + ("I" if n == 4 else "Q"), d, q)[0]
            return v, q + n
        raise ValueError("forma DWARF desconhecida 0x%x" % fm)

    def root(self, unit):
        """So o DIE raiz da unidade (rapido: decide se a unidade e do projeto)."""
        cu, ver, asz, aoff, q, _end = unit
        tab = self.abbrevs(aoff)
        code, q = _uleb(self.d, q)
        tag, _kids, lst = tab[code]
        die = Die(q, tag, None)
        for at, fm in lst:
            v, q = self._form(fm, q, cu - self.info[4], ver, asz)
            die.at[at] = (fm, v)
        return die

    def read_unit(self, unit):
        """Todos os DIEs da unidade, em arvore. Referencias viram offsets absolutos em .debug_info."""
        cu, ver, asz, aoff, q, end = unit
        tab, d, base = self.abbrevs(aoff), self.d, self.info[4]
        rel = cu - base
        stack, first = [], None
        while q < end:
            off = q - base
            code, q = _uleb(d, q)
            if code == 0:
                if stack:
                    stack.pop()
                continue
            tag, kids, lst = tab[code]
            die = Die(off, tag, stack[-1] if stack else None)
            for at, fm in lst:
                v, q = self._form(fm, q, rel, ver, asz)
                die.at[at] = (fm, v)
            self.dies[off] = die
            if stack:
                stack[-1].kids.append(die)
            else:
                first = die
            if kids:
                stack.append(die)
        return first

    # ---- utilitarios de atributo ----
    @staticmethod
    def val(die, at, default=None):
        x = die.at.get(at)
        return x[1] if x else default

    def ref(self, die, at):
        v = self.val(die, at)
        return self.dies.get(v) if v is not None else None

    def name(self, die):
        while die is not None:
            n = self.val(die, A_NAME)
            if n:
                return n
            die = self.ref(die, A_ABSTRACT) or self.ref(die, A_SPEC)
        return ""

    def attr_follow(self, die, at):
        while die is not None:
            if at in die.at:
                return die.at[at]
            die = self.ref(die, A_ABSTRACT) or self.ref(die, A_SPEC)
        return None

    def pc_range(self, die):
        lo = self.val(die, A_LOW_PC)
        hi = die.at.get(A_HIGH_PC)
        if lo is None or hi is None:
            return None
        return lo, (hi[1] if hi[0] == 0x01 else lo + hi[1])

    def ranges_list(self, off, base):
        out = []
        if not self.ranges:
            return out
        d, E, p = self.d, self.E, self.ranges[4] + off
        while p + 8 <= self.ranges[4] + self.ranges[5]:
            a, b = struct.unpack_from(E + "II", d, p)
            p += 8
            if a == 0 and b == 0:
                break
            if a == 0xFFFFFFFF:
                base = b
                continue
            out.append([a + base, b + base])
        return out

    def loclist(self, off, base):
        out = []
        if not self.loc:
            return out
        d, E, p = self.d, self.E, self.loc[4] + off
        while p + 8 <= self.loc[4] + self.loc[5]:
            a, b = struct.unpack_from(E + "II", d, p)
            p += 8
            if a == 0 and b == 0:
                break
            if a == 0xFFFFFFFF:
                base = b
                continue
            n, = struct.unpack_from(E + "H", d, p)
            out.append([a + base, b + base, bytes(d[p + 2:p + 2 + n]).hex()])
            p += 2 + n
        return out

    # ---- .debug_frame: regra do CFA por endereco ----
    def cfa_table(self):
        """{inicio da funcao: [[pc, registrador, deslocamento], ...]}"""
        out = {}
        if not self.frame:
            return out
        d, E = self.d, self.E
        s0, end = self.frame[4], self.frame[4] + self.frame[5]
        cies = {}
        p = s0
        while p + 8 <= end:
            ln, cid = struct.unpack_from(E + "II", d, p)
            if ln == 0 or ln >= 0xFFFFFFF0:
                break
            body, nxt = p + 8, p + 4 + ln
            if cid == 0xFFFFFFFF:   # CIE
                ver = d[body]
                q = d.index(b"\0", body + 1) + 1
                if d[body + 1] != 0:   # aumentacao desconhecida
                    p = nxt
                    continue
                if ver >= 4:
                    q += 2
                caf, q = _uleb(d, q)
                daf, q = _sleb(d, q)
                if ver == 1:
                    q += 1
                else:
                    _, q = _uleb(d, q)
                cies[p - s0] = (caf, daf, q, nxt)
            else:
                cie = cies.get(cid)
                if cie:
                    loc, rng = struct.unpack_from(E + "II", d, body)
                    out[loc] = self._cfa_rows(cie, loc, body + 8, nxt)
            p = nxt
        return out

    def _cfa_rows(self, cie, loc, q, end):
        caf, daf, iq, iend = cie
        d, E = self.d, self.E
        rows = []
        state = [0, 0]   # registrador, deslocamento
        saved = []

        def run(q, end, pc):
            while q < end:
                op = d[q]
                q += 1
                hi, lo6 = op & 0xC0, op & 0x3F
                if hi == 0x40:     # advance_loc
                    pc += lo6 * caf
                    rows.append([pc, state[0], state[1]])
                    continue
                if hi == 0x80:     # offset
                    _, q = _uleb(d, q)
                    continue
                if hi == 0xC0:     # restore
                    continue
                if op == 0x00:
                    pass
                elif op == 0x01:
                    pc, = struct.unpack_from(E + "I", d, q)
                    q += 4
                    rows.append([pc, state[0], state[1]])
                elif op in (0x02, 0x03, 0x04):
                    n = {0x02: 1, 0x03: 2, 0x04: 4}[op]
                    pc += {1: d[q], 2: struct.unpack_from(E + "H", d, q)[0],
                           4: struct.unpack_from(E + "I", d, q)[0]}[n] * caf
                    q += n
                    rows.append([pc, state[0], state[1]])
                elif op in (0x05, 0x14):              # offset_extended, val_offset
                    _, q = _uleb(d, q)
                    _, q = _uleb(d, q)
                elif op in (0x06, 0x07, 0x08):        # restore_ext, undefined, same_value
                    _, q = _uleb(d, q)
                elif op == 0x09:                      # register
                    _, q = _uleb(d, q)
                    _, q = _uleb(d, q)
                elif op == 0x0A:
                    saved.append(list(state))
                elif op == 0x0B:
                    if saved:
                        state[:] = saved.pop()
                        rows.append([pc, state[0], state[1]])
                elif op == 0x0C:                      # def_cfa
                    state[0], q = _uleb(d, q)
                    state[1], q = _uleb(d, q)
                    rows.append([pc, state[0], state[1]])
                elif op == 0x0D:
                    state[0], q = _uleb(d, q)
                    rows.append([pc, state[0], state[1]])
                elif op == 0x0E:
                    state[1], q = _uleb(d, q)
                    rows.append([pc, state[0], state[1]])
                elif op in (0x0F,):                   # def_cfa_expression: nao suportado
                    n, q = _uleb(d, q)
                    q += n
                    state[0] = -1
                    rows.append([pc, -1, 0])
                elif op in (0x10, 0x16):              # expression, val_expression
                    _, q = _uleb(d, q)
                    n, q = _uleb(d, q)
                    q += n
                elif op in (0x11, 0x15):              # offset_extended_sf, val_offset_sf
                    _, q = _uleb(d, q)
                    _, q = _sleb(d, q)
                elif op == 0x12:                      # def_cfa_sf
                    state[0], q = _uleb(d, q)
                    v, q = _sleb(d, q)
                    state[1] = v * daf
                    rows.append([pc, state[0], state[1]])
                elif op == 0x13:                      # def_cfa_offset_sf
                    v, q = _sleb(d, q)
                    state[1] = v * daf
                    rows.append([pc, state[0], state[1]])
                elif op == 0x2E:                      # GNU_args_size
                    _, q = _uleb(d, q)
                elif op == 0x2F:
                    _, q = _uleb(d, q)
                    _, q = _uleb(d, q)
                else:                                 # 0x2D GNU_window_save e desconhecidos: ignora
                    pass
            return pc

        run(iq, iend, loc)
        rows.clear()
        rows.append([loc, state[0], state[1]])
        run(q, end, loc)
        # uma linha por endereco: vale a ultima regra definida nele
        out = []
        for r in rows:
            if out and out[-1][0] == r[0]:
                out[-1] = r
            else:
                out.append(r)
        return out


def collect(elf, in_project, file_index, stmt_files=None):
    """Tipos, globais e locais das unidades do projeto. in_project(caminho) decide; file_index(caminho)
    da o indice do arquivo na lista "files" (ou -1); stmt_files: tabela de linhas -> arquivos, para achar
    de onde cada trecho inline foi chamado ("inl": [inicio, fim, arquivo, linha, profundidade])."""
    import os
    dw = Dwarf(elf)
    types, type_of = [], {}
    gv, lv, inl = [], [], []
    if not dw.info:
        return {"ty": types, "gv": gv, "lv": lv, "inl": []}
    cfa = dw.cfa_table()

    def tidx(die):
        if die is None:
            return -1
        if die.off in type_of:
            return type_of[die.off]
        i = len(types)
        type_of[die.off] = i
        types.append(None)
        t, nm, size = die.tag, dw.val(die, A_NAME, ""), dw.val(die, A_BYTE_SIZE, 0)
        tgt = lambda: tidx(dw.ref(die, A_TYPE))
        if t == T_BASE:
            e = ["b", nm, size, dw.val(die, A_ENCODING, 0)]
        elif t in (T_PTR, T_REF, T_RVREF):
            e = ["p", tgt(), size or 4]
        elif t in (T_CONST, T_VOLATILE, T_RESTRICT):
            e = ["q", {T_CONST: "const", T_VOLATILE: "volatile", T_RESTRICT: "restrict"}[t], tgt()]
        elif t == T_TYPEDEF:
            e = ["t", nm, tgt()]
        elif t in (T_STRUCT, T_CLASS, T_UNION):
            mem = []
            if not dw.val(die, A_DECL):
                for k in die.kids:
                    if k.tag != T_MEMBER:
                        continue
                    ml = dw.val(k, A_MEMBER_LOC)
                    if isinstance(ml, (bytes, bytearray)):   # DW_OP_plus_uconst n
                        ml = _uleb(ml, 1)[0] if ml and ml[0] == 0x23 else None
                    if ml is None and t != T_UNION:
                        continue                              # membro static
                    m = [dw.val(k, A_NAME, ""), ml or 0, tidx(dw.ref(k, A_TYPE))]
                    bs = dw.val(k, A_BIT_SIZE)
                    if bs:   # campo de bits: [nome, 0, tipo, bits, bit inicial contado do inicio da struct]
                        bo = dw.val(k, A_DATA_BIT_OFFSET)
                        if bo is None:   # DWARF 2-4: bit_offset conta do bit mais alto da unidade
                            bsz = dw.val(k, A_BYTE_SIZE, 0) or 4
                            bo = (ml or 0) * 8 + bsz * 8 - (dw.val(k, A_BIT_OFFSET) or 0) - bs
                        m = [m[0], 0, m[2], bs, bo]
                    mem.append(m)
            e = ["u" if t == T_UNION else "s", nm, size, mem]
        elif t == T_ARRAY:
            dims = []
            for k in die.kids:
                if k.tag == T_SUBRANGE:
                    c = dw.val(k, A_COUNT)
                    if c is None:
                        ub = dw.val(k, A_UPPER)
                        c = ub + 1 if isinstance(ub, int) and ub < 0x7FFFFFFF else 0
                    dims.append(c if isinstance(c, int) else 0)
            e = ["a", tgt(), dims or [0]]
        elif t == T_ENUM:
            vals = []
            for k in die.kids:
                if k.tag == T_ENUMERATOR:
                    v = dw.val(k, A_CONST_VALUE, 0)
                    if isinstance(v, (bytes, bytearray)):
                        v = int.from_bytes(v, "little")
                    vals.append([dw.val(k, A_NAME, ""), v])
            e = ["e", nm, size, vals]
        elif t == T_SUBR:
            e = ["f"]
        else:
            e = ["?", nm, size]
        types[i] = e
        return i

    def loc_of(die, base):
        x = dw.attr_follow(die, A_LOCATION)
        if x is None:
            cv = dw.attr_follow(die, A_CONST_VALUE)
            if cv is None:
                return None
            v = cv[1]
            return ["k", v.hex() if isinstance(v, (bytes, bytearray)) else v]
        fm, v = x
        if isinstance(v, (bytes, bytearray)):
            return ["x", v.hex()]
        return ["l", dw.loclist(v, base)]   # sec_offset (ou data4 no DWARF 2/3)

    def scope_of(die, base):
        r = dw.pc_range(die)
        if r:
            return [list(r)]
        rg = dw.val(die, A_RANGES)
        return dw.ranges_list(rg, base) if rg is not None else None

    for unit in dw.units():
        root = dw.root(unit)
        name = dw.val(root, A_NAME, "")
        cdir = dw.val(root, A_COMP_DIR, "")
        path = os.path.normpath(os.path.join(cdir, name)) if name and cdir and not os.path.isabs(name) else name
        if not name or not in_project(path):
            continue
        cu = dw.read_unit(unit)
        if cu is None:
            continue
        base = dw.val(cu, A_LOW_PC, 0) or 0
        fidx = file_index(path)
        cu_files = (stmt_files or {}).get(dw.val(cu, A_STMT_LIST), [])

        def inlines(node, depth):
            for k in node.kids:
                if k.tag == T_INLINED:
                    cf, cl = dw.val(k, A_CALL_FILE), dw.val(k, A_CALL_LINE)
                    if isinstance(cf, int) and 0 < cf <= len(cu_files) and cl:
                        fi = file_index(cu_files[cf - 1])
                        for lo, hi in scope_of(k, base) or []:
                            inl.append([lo, hi, fi, cl, depth])
                    inlines(k, depth + 1)
                elif k.kids:
                    inlines(k, depth)
        for die in cu.kids:
            if die.tag == T_VAR:
                loc = dw.val(die, A_LOCATION)
                if isinstance(loc, (bytes, bytearray)) and len(loc) == 5 and loc[0] == 0x03:   # DW_OP_addr
                    addr = struct.unpack_from(dw.E + "I", loc, 1)[0]
                    spec = dw.ref(die, A_SPEC) or die
                    gv.append([dw.name(die), addr, tidx(dw.ref(die, A_TYPE) or dw.ref(spec, A_TYPE)), fidx])
            elif die.tag == T_SUBPROGRAM:
                r = dw.pc_range(die)
                if not r:
                    continue
                fb = dw.attr_follow(die, A_FRAME_BASE)
                fbx = fb[1].hex() if fb and isinstance(fb[1], (bytes, bytearray)) else None
                vars_ = []

                def walk(node, scope):
                    for k in node.kids:
                        if k.tag in (T_PARAM, T_VAR):
                            if dw.val(k, A_DECL):
                                continue
                            nm = dw.name(k)
                            ty = dw.ref(k, A_TYPE)
                            if ty is None:
                                org = dw.ref(k, A_ABSTRACT)
                                ty = dw.ref(org, A_TYPE) if org is not None else None
                            if not nm:
                                continue
                            vars_.append([nm, tidx(ty), 0 if k.tag == T_PARAM else 1, scope, loc_of(k, base)])
                        elif k.tag == T_BLOCK:
                            walk(k, scope_of(k, base) or scope)
                walk(die, None)
                inlines(die, 1)
                lv.append([r[0], r[1], fbx, cfa.get(r[0], []), vars_])
    return {"ty": types, "gv": gv, "lv": lv, "inl": inl}
