/*
 * demo.js: ESP32 simulado para a demonstracao da pagina no GitHub Pages.
 *
 * Carregado ANTES do script da pagina (demo/build_site.py injeta), define window.WEBDBG_DEMO: a pagina
 * passa a conversar com este simulador em vez do websocket do ESP32. Os nomes, o codigo e os enderecos
 * sao os reais da demonstracao (symbols.json gerado do firmware.elf da demo); o comportamento das
 * tarefas e das variaveis e imitado aqui: contador, sensor, trabalho, loop do Arduino, ponto de parada
 * DBG_POINT no sensor, pontos de parada por linha, passo a passo, pausar e executar ate aqui, variaveis locais,
 * pontos de log, cobertura (linhas que rodaram), caminho ate a falha, parar no inicio, travamento (g_demo_modo = 1) e falha (= 2).
 */
(function () {
  'use strict';
  const RESET_STR = { 1: 'energia ligada', 3: 'reset por software', 4: 'panic (excecao ou abort)', 6: 'watchdog de tarefa' };
  const H = {
    loopTask: 0x3ffb8a00, contador: 0x3ffb9c40, sensor: 0x3ffbae80, trabalho: 0x3ffbc0c0, IDLE0: 0x3ffbd300, IDLE1: 0x3ffbe540,
    httpd: 0x3ffbf780, webdbg_bb: 0x3ffc09c0, webdbg_dns: 0x3ffc1c00, tiT: 0x3ffc2e40, ipc0: 0x3ffc4080, ipc1: 0x3ffc52c0
  };
  let doc = null;
  const F = {}, O = {}, mem = {};
  let boot = Date.now(), resetReason = 1, bb = null, coredump = null;
  let seq = [0, 0], lastT = [0, 0];
  let stuckSince = -1;
  let fbp = [], stops = [], nextHit = {}, walking = [], stopSeq = 0;
  let lps = [], lpLast = {}, logRecs = [], logSeq = 0;   /* pontos de log e os registros (circular, 128) */
  let covOn = false, covAcc = {}, covT = 0;                /* cobertura: passagens (fracionarias) por endereco */
  let trailLast = null;                                    /* caminho de antes do ultimo reset: [nucleo0, nucleo1] */
  let bootstop = 0;                                        /* 0 nao para, 1 sempre, 2 so no proximo boot */
  const SITEINFO = new Map(), LINESITE = new Map(), FNLINES = {}, FNTXT = {};   /* endereco <-> funcao e linha */
  const point = { p: 0x3ffc8000, name: 'sensor: depois da leitura', file: 'demo.c', path: 'src/demo.c', line: 64, hits: 0, en: false, paused: null, lastT: 0 };
  const lines = {};
  const C = {};   /* enderecos de retorno das chamadas feitas por tarefa_trabalho (a linha certa na pilha) */
  const SITES = new Map();   /* endereco de parada -> regra de quando a tarefa passa por ali */

  const up = () => Date.now() - boot;
  const fa = (n, off) => (F[n] ? F[n].a + (off || 0) : 0);
  const rnd = n => Math.floor(Math.random() * n);
  const inFn = n => (F[n] ? F[n].a + 4 * rnd(Math.max(1, Math.min(F[n].s >> 2, 24))) : 0);

  /* ---- memoria das variaveis ------------------------------------------------------------------- */
  const VARS = ['g_contador', 'g_temperatura', 'g_setpoint', 'g_led', 'g_demo_modo', 'g_acel', 'g_historico', 'g_giros', 'g_mensagem', 's_ciclos_sensor'];
  const dv = n => new DataView(mem[n].b.buffer);
  const modo = () => (mem.g_demo_modo ? mem.g_demo_modo.b[0] : 0);
  function initMem() {
    for (const n of VARS) if (O[n]) mem[n] = { a: O[n].a, s: O[n].s, b: new Uint8Array(O[n].s) };
    if (mem.g_setpoint) dv('g_setpoint').setInt32(0, 100, true);
    if (mem.g_mensagem) [...'ola do ESP32'].forEach((c, i) => { mem.g_mensagem.b[i] = c.charCodeAt(0); });
  }
  function updateVars() {
    const t = up(), cont = Math.floor(t / 100), ts = Math.floor(t / 50) * 0.05;
    const sp = mem.g_setpoint ? dv('g_setpoint').getInt32(0, true) : 100;
    if (mem.g_contador) dv('g_contador').setUint32(0, cont, true);
    if (mem.g_led) mem.g_led.b[0] = cont & 1;
    if (mem.g_temperatura && !point.paused) dv('g_temperatura').setFloat32(0, 25 + 5 * Math.sin(ts) + (sp - 100) / 10, true);
    if (mem.g_acel && !point.paused) { const v = dv('g_acel'); v.setInt16(0, Math.round(1000 * Math.sin(ts)), true); v.setInt16(2, Math.round(1000 * Math.cos(ts)), true); v.setInt16(4, 980, true); }
    if (mem.g_historico) { const v = dv('g_historico'); v.setUint32(4 * (cont % 8), cont, true); v.setUint32(0, 0x5d3a1c40 + (cont % 997) * 7919 >>> 0, true); v.setUint32(4, mem.g_mensagem ? mem.g_mensagem.b[0] : 0, true); }
    if (mem.g_giros && stuckSince >= 0) dv('g_giros').setUint32(0, Math.floor((t - stuckSince) * 41231) >>> 0, true);
    if (mem.s_ciclos_sensor) dv('s_ciclos_sensor').setUint32(0, Math.floor(t / 50), true);
  }
  function objAt(addr, len) {
    for (const n in mem) { const m = mem[n]; if (addr >= m.a && addr + len <= m.a + m.s) return m; }
    return null;
  }
  const hex = b => Array.from(b, x => x.toString(16).padStart(2, '0')).join('');
  function readHex(addr, len) {
    const m = objAt(addr, len);
    if (m) return hex(m.b.subarray(addr - m.a, addr - m.a + len));
    const b = new Uint8Array(len);
    for (let k = 0; k < len; k++) b[k] = stackMem.get(addr + k) || 0;   /* pilha das tarefas paradas */
    return hex(b);
  }

  /* ---- variaveis locais: registradores e pilha de mentira, coerentes com o DWARF da demo ---------- */
  const stackMem = new Map();   /* endereco -> byte */
  const STACK = { contador: 0x3ffb4000, sensor: 0x3ffb5000, trabalho: 0x3ffb6000, loopTask: 0x3ffb7000 };
  function plausible(name, t) {
    const size = Core.typeSize(doc.ty, t) || 4, out = new Uint8Array(Math.max(size, 4)), dv = new DataView(out.buffer);
    const e = doc.ty[Core.tyStrip(doc.ty, t)];
    if (e && e[0] === 'b' && e[3] === 4) { dv.setFloat32(0, name === 't' ? (up() / 50 * 0.05) % 1000 : Math.random() * 100, true); return out; }
    const v = { i: rnd(20000), acc: rnd(0x7fffffff), n: 20000 }[name];
    dv.setUint32(0, v !== undefined ? v : e && e[0] === 'p' ? 0 : rnd(100), true);
    return out;
  }
  function fakeFrame(site, task) {
    const regs = [0, 0, 0, 0, 0, 0, 0, 0], fsp = (STACK[task] || 0x3ffb8000) + 0x200;
    regs[1] = fsp;   /* a1 = ponteiro de pilha da funcao parada */
    const pc = site - 1, fn = (doc.lv || []).find(f => f[0] <= pc && pc < f[1]);
    if (!fn || typeof Core === 'undefined') return { regs, fsp };
    const reg = n => (n < 8 ? regs[n] : undefined), cfa = Core.cfaAt(fn[3], pc, reg);
    for (const [name, t, , scope, loc] of fn[4]) {
      if (!loc || !Core.inScope(scope, pc)) continue;
      const hx = loc[0] === 'x' ? loc[1] : loc[0] === 'l' ? (loc[1].find(r => r[0] <= pc && pc < r[1]) || [])[2] : null;
      if (!hx) continue;
      const op = parseInt(hx.slice(0, 2), 16), val = plausible(name, t);
      if (hx.length === 2 && op >= 0x50 && op <= 0x57 && op !== 0x51) regs[op - 0x50] = new DataView(val.buffer).getUint32(0, true);
      else if (op === 0x91 || (op >= 0x70 && op <= 0x77)) {
        const r = Core.evalExpr(hx, { reg, cfa, fb: cfa });
        if (r.mem !== undefined) val.forEach((x, k) => stackMem.set(r.mem + k, x));
      }
    }
    return { regs, fsp };
  }

  /* ---- reinicio simulado (watchdog, falha ou "Reiniciar ESP32") --------------------------------- */
  /* ---- caminho ate a falha: os ultimos blocos de cada nucleo, seguindo o fluxo do demo.c ---------- */
  function trailSeq(reason, stopFor) {
    const tt = 'tarefa_trabalho', ca = 'calcula_algo', tv = 'funcao_que_trava', qb = 'funcao_que_quebra';
    const E = (fn, l, task, n) => { const a = l && LINESITE.get(fn + ':' + l); return a ? [a, H[task], n || 1] : null; };
    const last = fn => (FNLINES[fn] || [])[(FNLINES[fn] || []).length - 1], first = fn => (FNLINES[fn] || [])[0];
    const volta = () => [E(tt, lnOf(tt, 'esp_task_wdt_reset'), 'trabalho'), E(tt, lnOf(tt, '== 2'), 'trabalho'), E(tt, lnOf(tt, 'calcula_algo'), 'trabalho'),
      E(ca, lnOf(ca, 'acc +='), 'trabalho', 20000), E(ca, last(ca), 'trabalho')];
    let c1 = [];
    for (let k = 0; k < 6; k++) c1 = c1.concat(volta());
    if (reason === 6) {   /* g_demo_modo = 1: entra em funcao_que_trava e fica no laco ate o watchdog */
      c1.push(E(tt, lnOf(tt, 'esp_task_wdt_reset'), 'trabalho'), E(tt, lnOf(tt, 'funcao_que_trava'), 'trabalho'), E(tv, first(tv), 'trabalho'));
      for (let k = 0; k < 40; k++) c1.push(E(tv, lnOf(tv, 'while'), 'trabalho'), E(tv, lnOf(tv, 'g_giros'), 'trabalho'));
    } else if (reason === 4) {   /* g_demo_modo = 2: escreve no ponteiro nulo */
      c1.push(E(tt, lnOf(tt, 'esp_task_wdt_reset'), 'trabalho'), E(tt, lnOf(tt, '== 2'), 'trabalho'), E(tt, lnOf(tt, 'funcao_que_quebra'), 'trabalho'), E(qb, first(qb), 'trabalho'));
    }
    let c0 = [];
    for (let k = 0; k < 20; k++) c0.push(E('tarefa_sensor', first('tarefa_sensor'), 'sensor'), E('tarefa_sensor', lnOf('tarefa_sensor', 'DBG_POINT'), 'sensor'), ...(k % 2 ? [] : [E('tarefa_contador', first('tarefa_contador'), 'contador')]));
    /* tarefa parada: a ultima entrada dela e a linha onde parou */
    for (const st of stopFor || []) (st.task === 'trabalho' || st.task === 'loopTask' ? c1 : c0).push([st.fn, st.h, 1]);
    return [c0, c1].map(c => c.filter(Boolean).slice(-128).flat());
  }

  function reboot(reason, lastFn) {
    const before = up();
    trailLast = trailSeq(reason);
    const s1 = [], s0 = [], h32 = v => hex([v & 255, (v >>> 8) & 255, (v >>> 16) & 255, v >>> 24]);
    for (let k = 0; k < 64; k++) {
      s0.push(h32(inFn('esp_vApplicationIdleHook') || inFn('prvIdleTask')) + h32(fa('prvIdleTask', 20)) + h32(H.IDLE0));
      s1.push(lastFn ? h32(inFn(lastFn)) + h32(C.trava) + h32(H.trabalho) : h32(inFn('prvIdleTask')) + h32(0) + h32(H.IDLE1));
    }
    bb = { valid: true, reason, reason_str: RESET_STR[reason], uptime_ms: before,
      cores: [{ seq: before, n: 64, hex: s0.join('') }, { seq: before, n: 64, hex: s1.join('') }],
      names: Object.entries(H).map(([n, h]) => [h, n]) };
    resetReason = reason;
    boot = Date.now();
    seq = [0, 0]; lastT = [0, 0];
    stuckSince = -1; fbp = []; stops = []; nextHit = {}; walking = []; lps = []; logRecs = []; logSeq = 0; covOn = false; covAcc = {};
    point.hits = 0; point.paused = null; point.lastT = 0;
    initMem();
    if (bootstop) {   /* parado no inicio: a loopTask para no comeco do setup() */
      if (bootstop === 2) bootstop = 0;
      const a = LINESITE.get('_Z5setupv:' + (FNLINES._Z5setupv || [])[0]);
      if (a) makeStop(a, 'loopTask', [a, fa('_Z8loopTaskPv', 23)], 6);
    }
  }

  /* ---- simulacao: avanca ate "agora" -------------------------------------------------------------- */
  const paused = h => stops.some(s => s.h === h) || (point.paused && h === H.sensor);
  function makeStop(site, task, bt, step) {
    let i = 0; while (stops.some(s => s.i === i)) i++;
    if (!step) walking = walking.filter(w => w.h !== H[task]);   /* caiu num ponto antes de chegar: fica so a parada */
    const fr = fakeFrame(site, task);
    stops.push({ i, h: H[task], task, fn: site, caller: 0, since: up(), bt, step: step || 0, n: ++stopSeq, regs: fr.regs, fsp: fr.fsp });
  }

  /* ---- passo a passo ----------------------------------------------------------------------------- */
  /* Onde a tarefa para depois de um passo, seguindo o fluxo do demo.c: { fn, l, wait (ms), cond (modo) }
   * ou null (nunca chega: a funcao nao volta, ou voltaria para codigo fora do projeto). */
  const lnOf = (fn, text) => { const T = FNTXT[fn] || {}; return (FNLINES[fn] || []).find(l => (T[l] || '').includes(text)); };
  /* "Pausar": a proxima linha com bloco que a tarefa vai executar (null = so roda fora do projeto) */
  function pauseTarget(task) {
    const m = modo(), first = fn => (FNLINES[fn] || [])[0];
    const T = (fn, l, wait) => (l ? { fn, l, wait } : null);
    if (task === 'contador') return T('tarefa_contador', first('tarefa_contador'), rnd(100));
    if (task === 'sensor') return T('tarefa_sensor', first('tarefa_sensor'), rnd(50));
    if (task === 'loopTask') return T('_Z4loopv', first('_Z4loopv'), rnd(1000));
    if (task === 'trabalho') return m === 1 ? T('funcao_que_trava', lnOf('funcao_que_trava', 'g_giros'), 0)
      : T('tarefa_trabalho', lnOf('tarefa_trabalho', 'esp_task_wdt_reset'), rnd(20));
    return null;
  }
  /* "Executar ate aqui": chega quando a tarefa passar pela linha (regra de tempo da linha) */
  function runToTarget(task, to) {
    const site = (to || []).find(a => SITES.get(a) && SITES.get(a).task === task);
    const r = site && SITES.get(site), inf = site && SITEINFO.get(site);
    return r && inf ? { fn: inf.fn, l: inf.l, wait: r.every, cond: mm => r.when(mm, up()) } : null;
  }
  function stepTarget(fn, l, mode) {
    const m = modo(), tt = 'tarefa_trabalho', L = FNLINES[fn] || [];
    const T = (f, line, wait, cond) => (line ? { fn: f, l: line, wait: wait || 0, cond } : null);
    const back = {   /* continuacao em quem chamou, quando a funcao retorna */
      calcula_algo: () => T(tt, lnOf(tt, 'esp_task_wdt_reset'), 20),
      funcao_que_trava: () => T(tt, lnOf(tt, 'calcula_algo'), 0, mm => mm !== 1)
    };
    if (mode === 3) return back[fn] ? back[fn]() : null;
    if (fn === tt) {
      const callee = l === lnOf(tt, 'funcao_que_trava') ? 'funcao_que_trava' : l === lnOf(tt, 'calcula_algo') ? 'calcula_algo' : null;
      if (mode === 1 && callee) return T(callee, (FNLINES[callee] || [])[0]);
      if (l === lnOf(tt, 'esp_task_wdt_add')) return T(fn, lnOf(tt, 'esp_task_wdt_reset'));
      if (l === lnOf(tt, 'esp_task_wdt_reset')) return T(fn, m === 1 ? lnOf(tt, 'funcao_que_trava') : lnOf(tt, '== 2'));
      if (l === lnOf(tt, 'funcao_que_trava')) return back.funcao_que_trava();
      if (l === lnOf(tt, '== 2')) return T(fn, m === 2 ? lnOf(tt, 'funcao_que_quebra') : lnOf(tt, 'calcula_algo'));
      if (l === lnOf(tt, 'calcula_algo')) return T(fn, lnOf(tt, 'esp_task_wdt_reset'), 20);
      return null;   /* funcao_que_quebra: a demo cai antes */
    }
    if (fn === 'calcula_algo') return l === L[L.length - 1] ? back.calcula_algo() : T(fn, l);   /* o laco roda 20000 vezes */
    if (fn === 'funcao_que_trava') {
      const cond = lnOf(fn, 'while'), body = lnOf(fn, 'g_giros'), last = L[L.length - 1];
      if (l === cond) return m === 1 ? T(fn, body) : last > body ? T(fn, last) : back[fn]();
      if (l === body) return T(fn, cond);
      if (l === last && l > body) return back[fn]();
      return T(fn, cond);   /* entrada */
    }
    /* setup(): Entrar vai para demo_start; o resto termina o setup e cai no loop() (mesma pilha) */
    if (fn === '_Z5setupv') return mode === 1 ? T('demo_start', (FNLINES.demo_start || [])[0]) : mode === 2 ? T('_Z4loopv', (FNLINES._Z4loopv || [])[0]) : null;
    if (fn === 'demo_start') return T('_Z4loopv', (FNLINES._Z4loopv || [])[0]);
    if (fn === 'tarefa_contador') return T(fn, l, 100);
    if (fn === '_Z4loopv') return T(fn, l, 1000);   /* loop() volta ao loopTask, que o chama de novo */
    if (fn === 'tarefa_sensor') { const i = L.indexOf(l); return i + 1 < L.length ? T(fn, L[i + 1]) : T(fn, L[0], 50); }
    return null;
  }
  function tick() {
    const t = up(), m = modo();
    if (m === 1 && stuckSince < 0) stuckSince = t;
    if (m !== 1) stuckSince = -1;
    if (m === 1 && t - stuckSince > 5000 && !paused(H.trabalho)) return reboot(6, 'funcao_que_trava');
    if (m === 2) {
      coredump = { present: true, size: 9876, valid: true, task: 'trabalho', pc: fa('funcao_que_quebra', 14), elf_sha256: doc.sha,
        cause: 29, vaddr: 0, corrupted: false, bt: [fa('funcao_que_quebra', 14), C.quebra, fa('vPortTaskWrapper', 8)].filter(Boolean) };
      return reboot(4, 'funcao_que_quebra');
    }
    /* DBG_POINT no sensor: passa a cada 50 ms */
    if (!point.paused) {
      const n = Math.floor(t / 50) - Math.floor(point.lastT / 50);
      if (n > 0) { point.hits += point.en ? 1 : n; if (point.en) point.paused = 'sensor'; }
      point.lastT = t;
    }
    /* tarefas andando um passo: chegaram? */
    for (const w of walking.slice()) {
      const tg = w.target;
      if (!tg || t < w.at || (tg.cond && !tg.cond(m)) || paused(w.h)) continue;
      walking = walking.filter(x => x !== w);
      const site = LINESITE.get(tg.fn + ':' + tg.l);
      if (site) makeStop(site, w.task, [site, ...(SITES.get(site) ? SITES.get(site).bt : [])], w.mode);
    }
    /* cobertura: cada linha soma as passagens no ritmo da sua regra (o laco de calcula_algo, 20000 por volta) */
    if (covOn) {
      const dt = t - covT, laco = lnOf('calcula_algo', 'acc +=');
      covT = t;
      for (const [a, r] of SITES) {
        if (paused(H[r.task]) || !r.when(m, t)) continue;
        const inf = SITEINFO.get(a), mult = inf && inf.fn === 'calcula_algo' && inf.l === laco ? 20000 : 1;
        covAcc[a] = (covAcc[a] || 0) + mult * dt / r.every;
      }
    }
    /* pontos de log: cada passagem da tarefa pela linha vira um registro, sem parar */
    for (const lp of lps) {
      const r = SITES.get(lp.a);
      if (!r || paused(H[r.task]) || !r.when(m, t)) { lpLast[lp.a] = t; continue; }
      if (lpLast[lp.a] === undefined) lpLast[lp.a] = t;
      const last = lpLast[lp.a], n = Math.min(20, Math.floor((t - last) / r.every));
      if (n <= 0) continue;
      lpLast[lp.a] = last + n * r.every;
      for (let k = n - 1; k >= 0; k--) {
        logRecs.push([logSeq++, lp.a, H[r.task], Math.round(t - k * r.every), lp.v.map(([ad, sz]) => readHex(ad, sz)).join('')]);
      }
      if (logRecs.length > 128) logRecs.splice(0, logRecs.length - 128);
    }
    /* pontos de parada por linha: cada endereco ligado tem uma regra (tarefa, de quanto em quanto tempo) */
    for (const a of fbp) {
      const r = SITES.get(a);
      if (!r || stops.some(s => s.fn === a) || t < (nextHit[a] || 0) || paused(H[r.task]) || !r.when(m, t)) continue;
      /* a tarefa esta andando um passo ate esta linha: no ESP o passo e conferido antes do ponto */
      if (walking.some(w => w.h === H[r.task] && w.target && LINESITE.get(w.target.fn + ':' + w.target.l) === a)) continue;
      makeStop(a, r.task, [a, ...r.bt]);
    }
    stops = stops.filter(s => s.step || fbp.includes(s.fn));   /* ponto desligado: a tarefa segue */
    updateVars();
  }

  /* ---- respostas aos comandos da pagina -------------------------------------------------------- */
  function tasks() {
    const t = up(), m = modo(), stuck = m === 1 && !paused(H.trabalho);
    const T = (name, prio, aff, on, state, stack, pc, ra, trace) => Object.assign({ h: H[name], name, state, prio, aff, on, stack, pc, ra }, trace || {});
    const pz = h => paused(h) ? { pc: fa('__sanitizer_cov_trace_pc', 6) || fa('__cyg_profile_func_enter', 6), state: 2 } : null;
    const tr = (line, every) => ({ tf: 'demo.c', tl: line, ta: t % every });
    const list = [
      T('loopTask', 1, 1, -1, 2, 6120, fa('vTaskDelay', 30), fa('_Z4loopv', 20)),
      T('contador', 3, -1, -1, 2, 2280, fa('vTaskDelay', 30), fa('tarefa_contador', 40), tr(lines.contador, 100)),
      T('sensor', 4, -1, -1, 2, 1820, fa('vTaskDelay', 30), fa('tarefa_sensor', 90), point.paused ? { tf: 'demo.c', tl: point.line, ta: 0 } : tr(lines.sensor, 50)),
      T('trabalho', 5, 1, stuck ? 1 : -1, stuck ? 0 : 2, 2410, stuck ? inFn('funcao_que_trava') : fa('vTaskDelay', 30), stuck ? C.trava : C.espera,
        stuck ? { tf: 'demo.c', tl: lines.trava, ta: t - stuckSince } : tr(lines.trabalho, 20)),
      T('IDLE0', 0, 0, 0, 0, 900, inFn('prvIdleTask'), 0),
      T('IDLE1', 0, 1, stuck ? -1 : 1, stuck ? 1 : 0, 900, inFn('prvIdleTask'), 0),
      T('httpd', 5, 0, -1, 2, 5300, fa('xQueueReceive', 40), fa('httpd_thread', 30)),
      T('webdbg_bb', 1, 0, -1, 2, 2100, fa('vTaskDelay', 30), fa('blackbox_task', 20)),
      T('webdbg_dns', 1, 0, -1, 2, 2400, fa('vTaskDelay', 30), 0),
      T('tiT', 18, -1, -1, 2, 2600, fa('xQueueReceive', 40), fa('tcpip_thread', 30)),
      T('ipc0', 24, 0, -1, 3, 600, fa('ipc_task', 20), 0),
      T('ipc1', 24, 1, -1, 3, 600, fa('ipc_task', 20), 0)
    ];
    for (const k of list) { const p = pz(k.h); if (p) Object.assign(k, p, { on: -1 }); }
    return { tick: t, tasks: list };
  }
  function samples() {
    const t = up(), m = modo(), out = [];
    const h32 = v => hex([v & 255, (v >>> 8) & 255, (v >>> 16) & 255, v >>> 24]);
    for (let c = 0; c < 2; c++) {
      const n = Math.max(0, Math.min(512, Math.round(t - lastT[c])));
      lastT[c] = t;
      let s = '';
      for (let k = 0; k < n; k++) {
        const r = Math.random();
        let pc, ra, h;
        if (c === 0) {
          if (r < 0.12 && !paused(H.sensor)) { pc = inFn('sinf') || inFn('tarefa_sensor'); ra = fa('tarefa_sensor', 50); h = H.sensor; }
          else if (r < 0.15) { pc = inFn('tarefa_contador'); ra = fa('vPortTaskWrapper', 8); h = H.contador; }
          else if (r < 0.19) { pc = inFn('httpd_thread'); ra = 0; h = H.httpd; }
          else if (r < 0.22) { pc = inFn('tcpip_thread'); ra = 0; h = H.tiT; }
          else { pc = inFn('esp_vApplicationIdleHook') || inFn('prvIdleTask'); ra = fa('prvIdleTask', 20); h = H.IDLE0; }
        } else {
          const trab = !paused(H.trabalho);
          if (m === 1 && trab) { pc = inFn('funcao_que_trava'); ra = C.trava; h = H.trabalho; }
          else if (r < 0.35 && trab) { pc = inFn('calcula_algo'); ra = C.calcula; h = H.trabalho; }
          else if (r < 0.36) { pc = inFn('_Z4loopv'); ra = fa('_Z8loopTaskPv', 23); h = H.loopTask; }
          else { pc = inFn('prvIdleTask'); ra = 0; h = H.IDLE1; }
        }
        s += h32(pc) + h32(ra) + h32(h);
      }
      out.push({ first: seq[c], n, hex: s });
      seq[c] += n;
    }
    return { cores: out };
  }
  function handle(cmd, a) {
    tick();
    switch (cmd) {
      case 'info': return { chip: 'esp32 (simulado)', cores: 2, rev: 3, arch: 'xtensa', idf: 'v4.4.7', app: 'Demonstracao', ver: '',
        built: '', elf_sha256: doc.sha, reset: resetReason, reset_str: RESET_STR[resetReason], uptime_ms: up(), tick_hz: 1000,
        heap_free: 214532 - rnd(2000), heap_min: 198012, heap_largest: 110580, net: 'demonstracao no navegador (ESP32 simulado)',
        write: true, samples_cap: 512, bb: !!bb, fbp: true, step: true, bootstop };
      case 'tasks': return tasks();
      case 'samples': return samples();
      case 'read': return { addr: a.addr, hex: readHex(a.addr, a.len) };
      case 'readm': return { vals: (a.items || []).map(([ad, l]) => readHex(ad, l)) };
      case 'write': {
        const len = a.hex.length / 2, m = objAt(a.addr, len);
        if (!m) throw new Error('so e permitido escrever nas variaveis da demonstracao');
        for (let i = 0; i < len; i++) m.b[a.addr - m.a + i] = parseInt(a.hex.substr(2 * i, 2), 16);
        tick();
        return {};
      }
      case 'points':
        return { points: [{ p: point.p, name: point.name, file: point.file, path: point.path, line: point.line, hits: point.hits, en: point.en, paused: point.paused }],
          fbp, stops: stops.map(s => ({ i: s.i, h: s.h, task: s.task, fn: s.fn, caller: s.caller, ms: up() - s.since, step: s.step, canstep: true, n: s.n, bt: s.bt, regs: s.regs, fsp: s.fsp })),
          steps: walking.map(w => ({ h: w.h, task: w.task, mode: w.mode, ms: up() - w.since })) };
      case 'point': point.en = !!a.en; if (!point.en) point.paused = null; return {};
      case 'go': point.paused = null; point.lastT = up(); return {};
      case 'fbp': fbp = (a.set || []).slice(0, 32); stops = stops.filter(s => s.step || fbp.includes(s.fn)); return { n: fbp.length, max: 32 };
      case 'fgo': {
        const done = a.i < 0 ? stops : stops.filter(s => s.i === a.i);
        for (const s of done) nextHit[s.fn] = up() + (SITES.get(s.fn) ? SITES.get(s.fn).every : 20);
        stops = stops.filter(s => !done.includes(s));
        return {};
      }
      case 'fstep': {
        const st = stops.find(x => x.i === a.i), inf = st && SITEINFO.get(st.fn);
        if (!st || !(a.mode >= 1 && a.mode <= 5) || a.mode === 4 || (a.mode === 5 && !(a.to || []).length)) throw new Error('essa parada nao aceita passo');
        const tg = a.mode === 5 ? runToTarget(st.task, a.to) : inf ? stepTarget(inf.fn, inf.l, a.mode) : null;
        nextHit[st.fn] = up() + (SITES.get(st.fn) ? SITES.get(st.fn).every : 20);
        stops = stops.filter(x => x !== st);
        walking.push({ h: st.h, task: st.task, mode: a.mode, since: up(), target: tg, at: up() + (tg ? tg.wait : 0) });
        return {};
      }
      case 'fstepx': walking = walking.filter(w => a.h && w.h !== a.h); return {};
      case 'lp': {
        const set = (a.set || []).slice(0, 16);
        for (const x of set) for (const [ad, sz] of x.v || []) if (!objAt(ad, sz) || sz > 8) throw new Error('variavel fora da RAM interna ou grande demais (ate 8 bytes, 32 no total)');
        lps = set; lpLast = {};
        return { n: lps.length, max: 16 };
      }
      case 'cov':
        if (a.on && !covOn) covT = up();
        covOn = !!a.on;
        if (a.reset) covAcc = {};
        return { on: covOn, size: 512, full: false };
      case 'covget': {
        const h32 = v => hex([v & 255, (v >>> 8) & 255, (v >>> 16) & 255, v >>> 24]);
        let hx = '';
        for (const a2 in covAcc) if (covAcc[a2] >= 1) hx += h32(+a2) + h32(Math.floor(covAcc[a2]));
        return { on: covOn, full: false, next: -1, hex: hx };
      }
      case 'bootstop': bootstop = a.mode | 0; return { bootstop };
      case 'trail':
        if (a.last) return { on: true, cores: trailLast || [null, null] };
        return { on: true, cores: trailSeq(0, stops) };
      case 'lplog': {
        const first = logSeq - logRecs.length;
        let since = a.since || 0;
        if (since > logSeq) since = first;
        const lost = since < first ? first - since : 0;
        const recs = logRecs.filter(r => r[0] >= since).slice(0, 48);
        return { n: lps.length, next: recs.length ? recs[recs.length - 1][0] + 1 : Math.max(since, first), lost, now: up(), recs };
      }
      case 'fpause': {
        const task = Object.keys(H).find(n => H[n] === a.h);
        if (!task || paused(a.h) || walking.some(w => w.h === a.h)) throw new Error('a tarefa ja esta parada ou andando');
        const tg = pauseTarget(task);
        walking.push({ h: a.h, task, mode: 4, since: up(), target: tg, at: up() + (tg ? tg.wait : 0) });
        return {};
      }
      case 'blackbox': return bb || { valid: false };
      case 'coredump': return coredump || { present: false, why: 'ESP_ERR_NOT_FOUND' };
      case 'coredump_erase': coredump = null; return {};
      case 'restart': reboot(3, null); return {};
      default: throw new Error('comando desconhecido');
    }
  }

  /* Regras da simulacao para cada linha com ponto de parada (d.bp: endereco, arquivo, linha). Imitam o
   * firmware da demo: quem passa pela linha, de quanto em quanto tempo e em qual g_demo_modo. */
  function buildSites(d) {
    const byAddr = d.f.filter(f => f[2] > 0).sort((x, y) => x[1] - y[1]);
    const fnAt = a => { for (const [n, fa0, sz] of byAddr) if (a >= fa0 && a < fa0 + sz) return n.split(/[.$]/)[0]; return ''; };
    const bp = d.bp || [];
    for (let i = 0; i + 2 < bp.length; i += 3) {
      const a = bp[i], txt = (d.src[bp[i + 1]] || '').split(/\r?\n/)[bp[i + 2] - 1] || '', fn = fnAt(a - 1);
      SITEINFO.set(a, { fn, l: bp[i + 2] });
      if (!LINESITE.has(fn + ':' + bp[i + 2])) LINESITE.set(fn + ':' + bp[i + 2], a);
      (FNLINES[fn] = FNLINES[fn] || []).push(bp[i + 2]);
      (FNTXT[fn] = FNTXT[fn] || {})[bp[i + 2]] = txt;
      const R = (task, every, when, bt) => SITES.set(a, { task, every, when, bt });
      const always = () => true, normal = m => m === 0;
      if (fn === 'tarefa_contador') R('contador', 100, always, [fa('vPortTaskWrapper', 8)]);
      else if (fn === 'tarefa_sensor') R('sensor', 50, always, [fa('vPortTaskWrapper', 8)]);
      else if (fn === 'calcula_algo') R('trabalho', 20, normal, [C.calcula, fa('vPortTaskWrapper', 8)]);
      else if (fn === 'funcao_que_trava') {
        /* o laco roda sem parar; o resto so uma vez, na entrada */
        const laco = /while|g_giros/.test(txt);
        R('trabalho', 20, laco ? m => m === 1 : (m, t) => m === 1 && t - stuckSince < 300, [C.trava, fa('vPortTaskWrapper', 8)]);
      } else if (fn === 'tarefa_trabalho') {
        if (/esp_task_wdt_add|funcao_que_quebra/.test(txt)) continue;   /* so no inicio / derrubaria a demo */
        R('trabalho', 20, /funcao_que_trava/.test(txt) ? (m, t) => m === 1 && t - stuckSince < 300 : normal, [fa('vPortTaskWrapper', 8)]);
      } else if (fn === '_Z4loopv') R('loopTask', 1000, always, [fa('_Z8loopTaskPv', 23)]);
      /* setup, demo_start, funcao_que_quebra: so rodam uma vez (ou derrubam a demo) */
    }
    for (const fn in FNLINES) FNLINES[fn] = [...new Set(FNLINES[fn])].sort((x, y) => x - y);
  }

  const ready = fetch('symbols.json').then(r => r.json()).then(d => {
    doc = d;
    for (const [n, a, s] of d.f) {
      if (!(n in F)) F[n] = { a, s };
      const b = n.split(/[.$]/)[0];   /* calcula_algo.constprop.0 tambem responde por calcula_algo */
      if (!(b in F)) F[b] = { a, s };
    }
    for (const [n, a, s] of d.o) if (!(n in O)) O[n] = { a, s };
    const L = d.src[d.files.indexOf('src/demo.c')].split(/\r?\n/);
    const after = (start, text) => { const i0 = L.findIndex(l => l.includes(start)); return L.findIndex((l, i) => i > i0 && l.includes(text)) + 1; };
    lines.contador = after('void tarefa_contador', 'DBG_TRACE');
    lines.sensor = after('void tarefa_sensor', 'DBG_TRACE');
    lines.trava = after('void funcao_que_trava', 'DBG_TRACE');
    lines.trabalho = after('void tarefa_trabalho', 'DBG_TRACE');
    point.line = after('void tarefa_sensor', 'DBG_POINT');
    /* um endereco dentro da linha de tarefa_trabalho que tem o texto: a pagina mostra essa linha na pilha */
    const tt = F.tarefa_trabalho, iDemo = d.files.indexOf('src/demo.c');
    const callAt = text => {
      for (let i = 0; i + 2 < d.rows.length; i += 3) {
        const a = d.rows[i];
        if (tt && a >= tt.a && a < tt.a + tt.s && d.rows[i + 1] === iDemo && (L[d.rows[i + 2] - 1] || '').includes(text)) return a + 1;
      }
      return tt ? tt.a + 8 : 0;
    };
    C.calcula = callAt('calcula_algo('); C.trava = callAt('funcao_que_trava('); C.quebra = callAt('funcao_que_quebra('); C.espera = callAt('vTaskDelay(');
    buildSites(d);
    initMem();
    return d;
  });

  window.WEBDBG_DEMO = {
    symbolsUrl: 'symbols.json',
    rq: (cmd, args) => ready.then(() => Object.assign({ ok: true }, handle(cmd, args || {})))
  };

  /* aviso de demonstracao e o que nao faz sentido sem placa */
  document.addEventListener('DOMContentLoaded', () => {
    const main = document.querySelector('main');
    const note = document.createElement('div');
    note.className = 'alert';
    note.style.cssText = 'background:var(--accbg);border-color:var(--acc)';
    note.innerHTML = '<b>Demonstração</b> com um ESP32 simulado no navegador (nomes, código e endereços reais da demo). ' +
      'Experimente: na aba <b>Código</b>, <b>⟲ Reiniciar parado no início</b> e depois ⤼/↘/▶ na barra; na aba <b>Tarefas</b>, pause a <code>trabalho</code> no ⏸; na aba <b>Código</b>, clique no ○ de qualquer linha e, com a tarefa parada, ande com <b>Próxima linha</b> (F10), <b>Entrar</b> (F11) e <b>Sair</b> (Shift+F11), ou clique com o botão direito numa linha: <b>Executar até aqui</b> ou <b>Ponto de log</b> (registra sem parar; experimente na linha do <code>g_contador++</code> com <code>g_contador</code>); ligue <b>linhas que rodaram</b> para ver o que já executou; na aba <b>Variáveis</b>, procure ' +
      '<code>g_demo_modo</code> e mude para <b>1</b> (a tarefa trava e, 5 s depois, o "watchdog" reinicia) ou <b>2</b> (falha com core dump). ' +
      'Para usar de verdade, ponha a biblioteca no seu projeto: <a href="https://github.com/iuriplima/ESP32_WebDebugger#como-colocar-no-seu-projeto">como fazer</a>.';
    main.insertBefore(note, main.firstChild);
    for (const id of ['cddown']) { const e = document.getElementById(id); if (e) e.style.display = 'none'; }
    const elf = document.getElementById('elfin'); if (elf && elf.parentElement) elf.parentElement.style.display = 'none';
  });
})();
