// Prueba el análisis con noches simuladas. Correr en la compu:  node prueba_analisis.js
// Usa el mismo código que manda el ESP32 (lo saca de monitor_apnea.ino).
const fs = require('fs'), path = require('path'), assert = require('assert');
const h = fs.readFileSync(path.join(__dirname, 'monitor_apnea.ino'), 'utf8');
const m = { exports: {} };
new Function('module', h.split('R"JS(')[1].split(')JS"')[0])(m);
const { analizar, decodificar } = m.exports;

const FS = 10;
let semilla = 7;
const azar = () => (semilla = (semilla * 16807) % 2147483647) / 2147483647;
const gauss = () => Math.sqrt(-2 * Math.log(azar() + 1e-12)) * Math.cos(2 * Math.PI * azar());

// Arma una noche respiración por respiración. pausas: [[desde, hasta]], amp(t): tamaño,
// movs: [[desde, hasta, cambioDeNivel]]. Devuelve la señal y dónde quedaron de verdad las pausas.
function noche({ duracion, pausas = [], amp = () => 1, movs = [], A = 10000, rpm = 14 }) {
  const n = duracion * FS, y = new Float64Array(n), verdad = [];
  let t = 0;
  while (t < duracion) {
    const p = pausas.find(([a, b]) => t >= a && t < b);
    if (p) { verdad.push([t, p[1]]); t = p[1]; continue; }
    const T = (60 / rpm) * (0.9 + 0.2 * azar()), a = A * amp(t) * (0.85 + 0.3 * azar());
    for (let i = Math.round(t * FS); i < Math.min(n, Math.round((t + T) * FS)); i++)
      y[i] = (a / 2) * (1 - Math.cos((2 * Math.PI * (i / FS - t)) / T));
    t += T;
  }
  let nivel = 300000;
  for (let i = 0; i < n; i++) {
    const s = i / FS;
    for (const [a, b, salto] of movs) {
      if (s >= a && s < b) y[i] += 8 * A * Math.sin(Math.PI * (s - a) / (b - a)) * Math.sin(3 * s) + A * gauss();
      if (Math.abs(s - b) < 0.5 / FS) nivel += salto;
    }
    y[i] += nivel + 20000 * s / 3600 + 0.06 * A * Math.sin(2 * Math.PI * 1.1 * s) + 0.02 * A * gauss();
  }
  return { y, verdad };
}

// Igual que guardarMuestra() del .ino, para probar que el decodificador lee lo mismo
function codificar(datos) {
  const out = [0x41, 0x50, 0x4e, 0x31, 0, 0, 0, 0, 100, 0, 0, 0, 0, 0, 0, 0];
  let ant = 0;
  for (let v of datos) {
    v = Math.round(v);
    const d = v - ant;
    if (v !== -8388608 && d > -32768 && d <= 32767) { out.push(d & 255, (d >> 8) & 255); ant = v; }
    else { out.push(0x00, 0x80, v & 255, (v >> 8) & 255, (v >> 16) & 255); if (v !== -8388608) ant = v; }
  }
  return Uint8Array.from(out);
}

function compara(nombre, eventos, esperados) {
  const libres = eventos.slice();
  for (const [ini, dur, tipo] of esperados) {
    const k = libres.findIndex(e => e.tipo === tipo && Math.abs(e.inicio - ini) <= 3 && Math.abs(e.duracion - dur) <= 4);
    assert(k >= 0, `${nombre}: no encontró ${tipo} en ${ini.toFixed(1)} s de ${dur.toFixed(1)} s. Encontró: ${JSON.stringify(eventos)}`);
    libres.splice(k, 1);
  }
  assert.strictEqual(libres.length, 0, `${nombre}: eventos de más: ${JSON.stringify(libres)}`);
}

// --- Noche 1: un poco de todo ---
{
  const movs = [[915, 918, 0], [1800, 1804, 50000], [2700, 2704, -80000], [3000, 3004, 30000]];
  const amp = t => (t >= 1200 && t < 1220) ? 0.4      // hipopnea
    : (t >= 1220 && t < 1232) ? 1.3                   // respiro de recuperación
    : (t >= 1500 && t < 1530) ? 0.85                  // bajón de 15%: no cuenta
    : (t >= 1804 && t < 2700) ? 0.35                  // se volteó: la onda sale chica
    : (t >= 2700 && t < 3004) ? 0 : 1;                // se paró al baño
  const { y, verdad } = noche({ duracion: 3600, pausas: [[300, 320], [600, 606], [900, 915], [2100, 2118]], amp, movs });
  for (let i = 3300 * FS; i < 3330 * FS; i++) y[i] = -8388608;  // se zafó el cable
  for (let i = 3330 * FS; i < 3335 * FS; i++) y[i] = 8388607;   // topado
  for (let k = 0; k < 20; k++) y[Math.floor((3400 + azar() * 190) * FS)] += 1e6;  // bits mal leídos

  const archivo = decodificar(codificar(y));
  assert.strictEqual(archivo.datos.length, y.length);
  for (let i = 0; i < y.length; i++) assert(y[i] === -8388608 ? isNaN(archivo.datos[i]) : archivo.datos[i] === Math.round(y[i]), 'decodificar ' + i);

  const r = analizar(archivo.datos, archivo.fs);
  const p = verdad.filter(([a, b]) => b - a >= 10);  // la de 6 s no cuenta
  compara('noche 1', r.eventos, [
    ...p.map(([a, b]) => [a, b - a, 'pausa']),
    [1202, 18, 'hipopnea'],  // empieza en la primera respiración después de 1200 s
  ]);
  assert(r.eventos.find(e => Math.abs(e.inicio - 900) < 3).conMovimiento, 'la pausa de 900 s acaba en movimiento');
  assert(Math.abs(r.resumen.horasSinDatos * 3600 - 35) < 5, 'sin datos ' + r.resumen.horasSinDatos * 3600);
  assert(Math.abs(r.resumen.horasSinSenal * 3600 - 300) < 60, 'sin señal ' + r.resumen.horasSinSenal * 3600);
  assert(Math.abs(r.resumen.respPorMinuto - 14) < 1.5, 'rpm ' + r.resumen.respPorMinuto);
  console.log('noche 1 ok:', JSON.stringify(r.resumen));
}

// --- Noche 2: apnea severa, una pausa de 25 s cada minuto con respiros grandes al salir ---
{
  const pausas = [], esperadas = [];
  for (let t = 300; t < 1800; t += 60) pausas.push([t, t + 25]);
  const amp = t => { const f = (t - 300) % 60; return t >= 300 && t < 1800 && f >= 25 && f < 35 ? 1.8 : 1; };
  const { y, verdad } = noche({ duracion: 2100, pausas, amp });
  const r = analizar(y, FS);
  compara('noche 2', r.eventos, verdad.map(([a, b]) => [a, b - a, 'pausa']));
  console.log('noche 2 ok:', r.eventos.length, 'pausas, índice', r.resumen.indice.toFixed(1));
}

// --- Noche 3: cama vacía toda la noche ---
{
  const { y } = noche({ duracion: 1800, amp: () => 0 });
  const r = analizar(y, FS);
  assert.strictEqual(r.eventos.length, 0, 'cama vacía sin eventos');
  assert(r.resumen.horasValidas < 0.01, 'cama vacía sin horas válidas');
  console.log('noche 3 ok: cama vacía, 0 eventos');
}

// --- Noche 4: respiración normal larga con deriva, lenta y rápida ---
{
  const { y } = noche({ duracion: 3600, rpm: 8 });
  const r1 = analizar(y, FS);
  assert.strictEqual(r1.eventos.length, 0, 'normal lenta: ' + JSON.stringify(r1.eventos));
  const { y: y2 } = noche({ duracion: 3600, rpm: 24, A: 3000 });
  const r2 = analizar(y2, FS);
  assert.strictEqual(r2.eventos.length, 0, 'normal rápida: ' + JSON.stringify(r2.eventos));
  assert(Math.abs(r1.resumen.respPorMinuto - 8) < 1 && Math.abs(r2.resumen.respPorMinuto - 24) < 2, 'rpm');
  console.log('noche 4 ok: 8 y 24 resp/min sin falsas alarmas');
}
// --- Noche 5: se levanta y queda una onda diminuta con huecos (pasó en la noche real) ---
{
  const { y } = noche({ duracion: 2400, movs: [[1200, 1204, -40000]], amp: t => t < 1204 ? 1 : 0.08,
    pausas: [[1500, 1530], [1700, 1760], [1900, 1915]] });
  const r = analizar(y, FS);
  assert.strictEqual(r.eventos.length, 0, 'onda diminuta: ' + JSON.stringify(r.eventos));
  assert(Math.abs(r.resumen.horasSinSenal * 3600 - 1200) < 60, 'sin señal ' + r.resumen.horasSinSenal * 3600);
  console.log('noche 5 ok: se levantó, 0 eventos falsos');
}
// --- Noche 6: se acomoda despacio en la almohada mientras respira (pasó en la noche real) ---
{
  const { y } = noche({ duracion: 1500 });
  for (let i = 600 * FS; i < y.length; i++) y[i] += 120000 * Math.min(1, (i / FS - 600) / 12);  // 12 respiraciones en 12 s
  const r = analizar(y, FS);
  assert.strictEqual(r.eventos.length, 0, 'acomodarse no es pausa: ' + JSON.stringify(r.eventos));
  const sinRegla = analizar(y, FS, Object.assign({}, m.exports.CONFIG, { pausaOnda: 1e9, pausaDeriva: 1e9 }));
  assert(sinRegla.eventos.length > 0, 'la prueba sí reproduce el problema');
  console.log('noche 6 ok: acomodarse despacio no cuenta como pausa');
}
console.log('TODO BIEN');
