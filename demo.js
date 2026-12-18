/*
 * demo.js: ESP32 simulado para a demonstracao da pagina no GitHub Pages.
 *
 * Carregado ANTES do script da pagina (demo/build_site.py injeta), define window.WEBDBG_DEMO: a pagina
 * passa a conversar com este simulador em vez do websocket do ESP32. Os nomes, o codigo e os enderecos
 * sao os reais da demonstracao (symbols.json gerado do firmware.elf da demo); o comportamento das
 * tarefas e das variaveis e imitado aqui: contador, sensor, trabalho, loop do Arduino, ponto de parada
 * DBG_POINT no sensor, pontos de parada de funcao, travamento (g_demo_modo = 1) e falha (= 2).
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
  let fbp = [], stops = [], nextHit = {};
  const point = { p: 0x3ffc8000, name: 'sensor: depois da leitura', file: 'demo.c', path: 'src/demo.c', line: 64, hits: 0, en: false, paused: null, lastT: 0 };
  const lines = {};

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
    return m ? hex(m.b.subarray(addr - m.a, addr - m.a + len)) : hex(new Uint8Array(len));
  }

  /* ---- reinicio simulado (watchdog, falha ou "Reiniciar ESP32") --------------------------------- */
  function reboot(reason, lastFn) {
    const before = up();
    const s1 = [], s0 = [], h32 = v => hex([v & 255, (v >>> 8) & 255, (v >>> 16) & 255, v >>> 24]);
    for (let k = 0; k < 64; k++) {
      s0.push(h32(inFn('esp_vApplicationIdleHook') || inFn('prvIdleTask')) + h32(fa('prvIdleTask', 20)) + h32(H.IDLE0));
      s1.push(lastFn ? h32(inFn(lastFn)) + h32(fa('tarefa_trabalho', 30)) + h32(H.trabalho) : h32(inFn('prvIdleTask')) + h32(0) + h32(H.IDLE1));
    }
    bb = { valid: true, reason, reason_str: RESET_STR[reason], uptime_ms: before,
      cores: [{ seq: before, n: 64, hex: s0.join('') }, { seq: before, n: 64, hex: s1.join('') }],
      names: Object.entries(H).map(([n, h]) => [h, n]) };
    resetReason = reason;
    boot = Date.now();
    seq = [0, 0]; lastT = [0, 0];
    stuckSince = -1; fbp = []; stops = []; nextHit = {};
    point.hits = 0; point.paused = null; point.lastT = 0;
    initMem();
  }

  /* ---- simulacao: avanca ate "agora" -------------------------------------------------------------- */
  const paused = h => stops.some(s => s.h === h) || (point.paused && h === H.sensor);
  function makeStop(fn, task, caller, bt) {
    let i = 0; while (stops.some(s => s.i === i)) i++;
    stops.push({ i, h: H[task], task, fn: fa(fn), caller, since: up(), bt });
  }
  function tick() {
    const t = up(), m = modo();
    if (m === 1 && stuckSince < 0) stuckSince = t;
    if (m !== 1) stuckSince = -1;
    if (m === 1 && t - stuckSince > 5000 && !paused(H.trabalho)) return reboot(6, 'funcao_que_trava');
    if (m === 2) {
      coredump = { present: true, size: 9876, valid: true, task: 'trabalho', pc: fa('funcao_que_quebra', 14), elf_sha256: doc.sha,
        cause: 29, vaddr: 0, corrupted: false, bt: [fa('funcao_que_quebra', 14), fa('tarefa_trabalho', 52), fa('vPortTaskWrapper', 8)].filter(Boolean) };
      return reboot(4, 'funcao_que_quebra');
    }
    /* DBG_POINT no sensor: passa a cada 50 ms */
    if (!point.paused) {
      const n = Math.floor(t / 50) - Math.floor(point.lastT / 50);
      if (n > 0) { point.hits += point.en ? 1 : n; if (point.en) point.paused = 'sensor'; }
      point.lastT = t;
    }
    /* pontos de parada de funcao: quem chama cada funcao e de quanto em quanto tempo */
    const on = a => fbp.includes(a) && !stops.some(s => s.fn === a) && t >= (nextHit[a] || 0);
    if (m === 0 && !paused(H.trabalho) && on(fa('calcula_algo')))
      makeStop('calcula_algo', 'trabalho', fa('tarefa_trabalho', 43), [fa('calcula_algo', 9), fa('tarefa_trabalho', 43)]);
    if (m === 1 && !paused(H.trabalho) && on(fa('funcao_que_trava')) && t - stuckSince < 300)
      makeStop('funcao_que_trava', 'trabalho', fa('tarefa_trabalho', 31), [fa('funcao_que_trava', 9), fa('tarefa_trabalho', 31)]);
    if (!paused(H.loopTask) && on(fa('_Z4loopv')))
      makeStop('_Z4loopv', 'loopTask', fa('_Z8loopTaskPv', 23), [fa('_Z4loopv', 9), fa('_Z8loopTaskPv', 23)]);
    stops = stops.filter(s => fbp.includes(s.fn));   /* ponto desligado: a tarefa segue */
    updateVars();
  }

  /* ---- respostas aos comandos da pagina -------------------------------------------------------- */
  function tasks() {
    const t = up(), m = modo(), stuck = m === 1 && !paused(H.trabalho);
    const T = (name, prio, aff, on, state, stack, pc, ra, trace) => Object.assign({ h: H[name], name, state, prio, aff, on, stack, pc, ra }, trace || {});
    const pz = h => paused(h) ? { pc: fa('__cyg_profile_func_enter', 6), state: 2 } : null;
    const tr = (line, every) => ({ tf: 'demo.c', tl: line, ta: t % every });
    const list = [
      T('loopTask', 1, 1, -1, 2, 6120, fa('vTaskDelay', 30), fa('_Z4loopv', 20)),
      T('contador', 3, -1, -1, 2, 2280, fa('vTaskDelay', 30), fa('tarefa_contador', 40), tr(lines.contador, 100)),
      T('sensor', 4, -1, -1, 2, 1820, fa('vTaskDelay', 30), fa('tarefa_sensor', 90), point.paused ? { tf: 'demo.c', tl: point.line, ta: 0 } : tr(lines.sensor, 50)),
      T('trabalho', 5, 1, stuck ? 1 : -1, stuck ? 0 : 2, 2410, stuck ? inFn('funcao_que_trava') : fa('vTaskDelay', 30), stuck ? fa('tarefa_trabalho', 31) : fa('tarefa_trabalho', 60),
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
          if (m === 1 && trab) { pc = inFn('funcao_que_trava'); ra = fa('tarefa_trabalho', 31); h = H.trabalho; }
          else if (r < 0.35 && trab) { pc = inFn('calcula_algo'); ra = fa('tarefa_trabalho', 43); h = H.trabalho; }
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
        write: true, samples_cap: 512, bb: !!bb, fbp: true };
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
          fbp, stops: stops.map(s => ({ i: s.i, h: s.h, task: s.task, fn: s.fn, caller: s.caller, ms: up() - s.since, bt: s.bt })) };
      case 'point': point.en = !!a.en; if (!point.en) point.paused = null; return {};
      case 'go': point.paused = null; point.lastT = up(); return {};
      case 'fbp': fbp = (a.set || []).slice(0, 16); stops = stops.filter(s => fbp.includes(s.fn)); return { n: fbp.length, max: 16 };
      case 'fgo': {
        const done = a.i < 0 ? stops : stops.filter(s => s.i === a.i);
        for (const s of done) nextHit[s.fn] = up() + (s.task === 'loopTask' ? 1000 : 20);
        stops = stops.filter(s => !done.includes(s));
        return {};
      }
      case 'blackbox': return bb || { valid: false };
      case 'coredump': return coredump || { present: false, why: 'ESP_ERR_NOT_FOUND' };
      case 'coredump_erase': coredump = null; return {};
      case 'restart': reboot(3, null); return {};
      default: throw new Error('comando desconhecido');
    }
  }

  const ready = fetch('symbols.json').then(r => r.json()).then(d => {
    doc = d;
    for (const [n, a, s] of d.f) if (!(n in F)) F[n] = { a, s };
    for (const [n, a, s] of d.o) if (!(n in O)) O[n] = { a, s };
    const L = d.src[d.files.indexOf('src/demo.c')].split(/\r?\n/);
    const after = (start, text) => { const i0 = L.findIndex(l => l.includes(start)); return L.findIndex((l, i) => i > i0 && l.includes(text)) + 1; };
    lines.contador = after('void tarefa_contador', 'DBG_TRACE');
    lines.sensor = after('void tarefa_sensor', 'DBG_TRACE');
    lines.trava = after('void funcao_que_trava', 'DBG_TRACE');
    lines.trabalho = after('void tarefa_trabalho', 'DBG_TRACE');
    point.line = after('void tarefa_sensor', 'DBG_POINT');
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
      'Experimente: na aba <b>Código</b>, clique no ○ de <code>calcula_algo</code> ou de <code>loop</code>; na aba <b>Variáveis</b>, procure ' +
      '<code>g_demo_modo</code> e mude para <b>1</b> (a tarefa trava e, 5 s depois, o "watchdog" reinicia) ou <b>2</b> (falha com core dump). ' +
      'Para usar de verdade, ponha a biblioteca no seu projeto: <a href="https://github.com/iuriplima/ESP32_WebDebugger#como-colocar-no-seu-projeto">como fazer</a>.';
    main.insertBefore(note, main.firstChild);
    for (const id of ['cddown']) { const e = document.getElementById(id); if (e) e.style.display = 'none'; }
    const elf = document.getElementById('elfin'); if (elf && elf.parentElement) elf.parentElement.style.display = 'none';
  });
})();
