// Monitor de apnea: graba toda la noche la presión de la almohada en la memoria del ESP32.
//
// En la noche: conéctalo a un cargador de celular (no a la compu) y ya está grabando.
// En la mañana: aprieta el botón BOOT, conéctate a la red WiFi "MonitorApnea"
// (clave: respira123) y abre http://192.168.4.1 en el celular o la compu.
// Para grabar otra noche: botón "Grabar otra noche" en la página, o BOOT otra vez.
//
// Conexión: VCC->3V3, GND->GND, SCK->D19, OUT->D18.
// Serial Plotter a 115200 para ver la onda mientras acomodas la almohada.
//
// Envío en vivo (opcional): en la página de la mañana, sección "Envío en vivo a la compu",
// eliges tu WiFi y pones la dirección del API. Se guarda en la placa. Mientras graba manda
// un resumen por segundo con POST /lecturas.

#include <WiFi.h>
#include <WebServer.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <LittleFS.h>
#include <sys/time.h>
#include <vector>
#include <algorithm>
#include <time.h>

// Configuración del envío en vivo. Se guarda en la memoria de ajustes (NVS), aparte de las
// noches: subir el código no la borra. Sin red guardada no hay envío y el WiFi queda apagado.
Preferences prefs;
String cfgRed, cfgClave, cfgApi, cfgDisp = "esp32-1", ultimaPrueba;

const int PIN_OUT = 18;
const int PIN_SCK = 19;
const int PIN_BOTON = 0;  // botón BOOT
const int PIN_LED = 2;    // LED azul (si tu placa no tiene, no pasa nada)

const char *WIFI_NOMBRE = "MonitorApnea";
const char *WIFI_CLAVE = "respira123";  // mínimo 8 letras; son datos de salud, no la quites

const uint32_t PERIODO_MS = 100;                    // 10 muestras por segundo
const size_t ESPACIO_NOCHE = 10UL * 36000 * 2;      // 10 h a ~2 bytes por muestra
const size_t ESPACIO_MINIMO = 36000UL * 2;          // con menos de 1 h libre ni empieza
const int32_t INVALIDO = -8388608;                  // 0x800000: el sensor no contestó

WebServer servidor(80);
File archivo;
bool grabando = false, modoWifi = false, error = false;
uint32_t inicioMs = 0, proximaMs = 0, ultimoDatoMs = 0, ultimoGuardadoMs = 0;
int32_t ultimoDato = INVALIDO, anterior = 0;
int nocheActual = 0;
uint8_t buf[1400];  // ~60 s de datos
size_t usados = 0;

struct Lectura {  // resumen de 1 segundo de señal
  uint32_t ms;
  int32_t promedio, minimo, maximo;
};
const int COLA_LECTURAS = 600;  // aguanta 10 min sin conexión; después tira las más viejas
QueueHandle_t cola = nullptr;
volatile bool enviando = false, tareaViva = false;

// ---------- página web (va completa aquí: en la red del ESP32 no hay internet) ----------

// Página que el ESP32 muestra en http://192.168.4.1 (todo va aquí: no hay internet en esa red)
const char PAGINA[] PROGMEM = R"HTML(<!doctype html>
<html lang="es"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Monitor de apnea</title>
<style>
:root{--fondo:#f6f7f9;--carta:#fff;--texto:#1b1f24;--suave:#5f6b7a;--borde:#dde1e6;--valido:#4caf7a;--sinsenal:#c9ced6;--sindatos:#8a929c;--mov:#e3a33b;--evento:#d9443b;--onda:#2f6fd6}
@media (prefers-color-scheme:dark){:root{--fondo:#121417;--carta:#1c1f24;--texto:#e8eaed;--suave:#9aa4b1;--borde:#2c3138;--sinsenal:#3a4049;--sindatos:#5b636d;--onda:#6ea0ff}}
*{box-sizing:border-box}body{margin:0;background:var(--fondo);color:var(--texto);font:16px/1.45 system-ui,sans-serif}
main{max-width:900px;margin:0 auto;padding:16px}h1{font-size:22px;margin:4px 0 2px}h2{font-size:18px;margin:24px 0 8px}
.suave{color:var(--suave);font-size:14px}.carta{background:var(--carta);border:1px solid var(--borde);border-radius:10px;padding:12px;margin:8px 0}
.fila{display:flex;flex-wrap:wrap;gap:8px;align-items:center}.fila .info{flex:1;min-width:180px}
button,a.boton{font:inherit;font-size:14px;padding:7px 12px;border-radius:8px;border:1px solid var(--borde);background:var(--carta);color:var(--texto);text-decoration:none;cursor:pointer}
button.principal{background:var(--onda);border-color:var(--onda);color:#fff}
.tarjetas{display:grid;grid-template-columns:repeat(auto-fit,minmax(140px,1fr));gap:8px}
.tarjetas div{background:var(--carta);border:1px solid var(--borde);border-radius:10px;padding:10px}.tarjetas b{display:block;font-size:22px}
canvas{width:100%;display:block;background:var(--carta);border:1px solid var(--borde);border-radius:8px;cursor:pointer}
.leyenda span{display:inline-flex;align-items:center;gap:4px;margin-right:12px;font-size:13px}.leyenda i{width:12px;height:12px;border-radius:3px;display:inline-block}
table{width:100%;border-collapse:collapse;font-size:14px}td,th{padding:6px;border-bottom:1px solid var(--borde);text-align:left}tbody tr{cursor:pointer}
.formulario{display:grid;gap:8px;margin:8px 0}.formulario label{display:flex;flex-direction:column;gap:4px;font-size:14px}
input,select{font:inherit;font-size:15px;padding:7px;border:1px solid var(--borde);border-radius:8px;background:var(--carta);color:var(--texto)}summary{cursor:pointer}
.aviso{border-left:4px solid var(--mov);padding:8px 12px;background:var(--carta);font-size:14px}
</style></head><body><main>
<h1>Monitor de apnea</h1>
<div class="suave" id="memoria">Cargando…</div>
<div id="lista"></div>
<div class="fila" style="margin-top:8px"><button class="principal" onclick="grabar()">Grabar otra noche</button></div>
<details class="carta"><summary><b>Envío en vivo a la compu</b> <span class="suave" id="envioEstado"></span></summary>
<p class="suave">Mientras graba, el ESP32 manda un resumen por segundo al API de la compu. La noche se guarda igual en su memoria.</p>
<div class="formulario">
<label>Red WiFi (solo 2.4 GHz)<select id="cfgLista"><option value="">Toca «Buscar redes»</option></select></label>
<div class="fila"><button onclick="buscarRedes()">Buscar redes</button></div>
<label>Nombre de la red<input id="cfgRed" maxlength="32" autocomplete="off"></label>
<label>Clave<input id="cfgClave" type="password" maxlength="63" autocomplete="new-password"></label>
<label>Dirección del API<input id="cfgApi" maxlength="100" placeholder="http://192.168.1.100:5003" autocomplete="off"></label>
<label>Nombre de este ESP32<input id="cfgDisp" maxlength="32" autocomplete="off"></label>
</div>
<div class="fila"><button class="principal" onclick="guardarEnvio()">Guardar</button><button onclick="probarEnvio()">Probar conexión</button><button onclick="desactivarEnvio()">Desactivar envío</button></div>
<p id="envioMsg"></p>
<p class="suave">La dirección del API la muestra la compu al correr python api\api_apnea.py: es la línea «Running on http://…:5003» que no dice 127.0.0.1.</p>
</details>

<section id="vista" hidden>
<h2 id="titulo"></h2>
<div class="tarjetas" id="resumen"></div>
<p class="aviso">Es un estimado para comparar noches y llevarle datos al médico, <b>no es un diagnóstico</b>. La almohada mide el movimiento del pecho, no el aire ni el oxígeno.</p>
<h2>Toda la noche</h2>
<canvas id="franja" style="height:60px"></canvas>
<div class="leyenda suave"><span><i style="background:var(--valido)"></i>respirando</span><span><i style="background:var(--evento)"></i>pausa o hipopnea</span><span><i style="background:var(--mov)"></i>movimiento</span><span><i style="background:var(--sinsenal)"></i>sin señal (fuera de la almohada)</span><span><i style="background:var(--sindatos)"></i>sensor sin datos</span></div>
<h2>De cerca <span class="suave" id="ventanaHora"></span></h2>
<canvas id="zoom" style="height:240px"></canvas>
<div class="fila" style="margin-top:6px"><button onclick="mover(-1)">◀ 2 min antes</button><button onclick="mover(1)">2 min después ▶</button><span class="suave">Toca la barra de arriba o un evento para verlo.</span></div>
<h2>Eventos</h2>
<table><thead><tr><th>Hora</th><th>Tipo</th><th>Duración</th></tr></thead><tbody id="eventos"></tbody></table>
<h2>Pasar a la compu</h2>
<div class="fila"><button onclick="csvSenal()">Señal completa (CSV)</button><button onclick="csvEventos()">Eventos (CSV)</button><a class="boton" id="crudo">Archivo crudo (.bin)</a></div>
<p class="suave">El CSV se abre en Excel. El .bin guarda todo lo que midió el sensor y se puede volver a analizar.</p>
</section>
</main>
<script src="/analisis.js"></script>
<script>
var datos, res, epoch = 0, centro = 0, nombre = '', VENTANA = 120;
var $ = function (id) { return document.getElementById(id); };
function color(v) { return getComputedStyle(document.documentElement).getPropertyValue('--' + v).trim(); }
function dos(n) { return String(n).padStart(2, '0'); }
function hora(s) {
  if (epoch) { var d = new Date((epoch + s) * 1000); return dos(d.getHours()) + ':' + dos(d.getMinutes()) + ':' + dos(d.getSeconds()); }
  return '+' + Math.floor(s / 3600) + ':' + dos(Math.floor(s % 3600 / 60)) + ':' + dos(Math.floor(s % 60));
}
function horas(h) { return Math.floor(h) + ' h ' + Math.round(h % 1 * 60) + ' min'; }
function descargar(texto, archivo) {
  var a = document.createElement('a');
  a.href = URL.createObjectURL(new Blob([texto], { type: 'text/csv' }));
  a.download = archivo; a.click();
}

async function cargarLista() {
  var r = await (await fetch('/api/noches')).json();
  $('memoria').textContent = 'Memoria: ' + Math.round(r.usado / 1024) + ' de ' + Math.round(r.total / 1024) + ' KB usados (cabe ~' + ((r.total - r.usado) / 72000).toFixed(1) + ' h más)' +
    (r.total - r.usado < 720000 ? '. ⚠️ No cabe una noche completa: descarga y borra noches viejas. El ESP32 nunca borra nada solo.' : '');
  $('lista').innerHTML = r.noches.slice().reverse().map(function (n) {
    var fecha = n.hora ? new Date(n.hora * 1000).toLocaleString('es-MX', { weekday: 'short', day: 'numeric', month: 'short', hour: '2-digit', minute: '2-digit' }) : 'hora desconocida';
    return '<div class="carta fila"><div class="info"><b>Noche ' + n.n + '</b><br><span class="suave">' + fecha + ' · ' + horas((n.bytes - 16) / 72000) + '</span></div>' +
      '<button class="principal" onclick="ver(' + n.n + ',' + n.hora + ')">Ver</button>' +
      '<button onclick="borrar(' + n.n + ')">Borrar</button></div>';
  }).join('') || '<p class="carta">Todavía no hay noches grabadas.</p>';
}

async function ver(n, h) {
  $('vista').hidden = false; $('titulo').textContent = 'Noche ' + n + ': analizando…';
  var buf = await (await fetch('/noche?n=' + n)).arrayBuffer();
  datos = decodificar(buf); epoch = datos.epoch || h; nombre = 'noche' + n;
  res = analizar(datos.datos, datos.fs);
  $('crudo').href = '/noche?n=' + n;
  var r = res.resumen, i = r.indice;
  var nivel = !(r.horasValidas >= 1) ? 'pocas horas con señal' : i < 5 ? 'normal (menos de 5)' : i < 15 ? 'leve (5 a 15)' : i < 30 ? 'moderado (15 a 30)' : 'severo (30 o más)';
  $('titulo').textContent = 'Noche ' + n + (epoch ? ' · ' + new Date(epoch * 1000).toLocaleDateString('es-MX', { weekday: 'long', day: 'numeric', month: 'long' }) : '');
  var t = [
    ['Eventos por hora', isNaN(i) ? '—' : i.toFixed(1), nivel],
    ['Pausas (apneas)', r.pausas, 'la más larga: ' + Math.round(r.pausaMasLarga) + ' s'],
    ['Hipopneas', r.hipopneas, 'respiración reducida 30% o más'],
    ['Horas con señal', horas(r.horasValidas), 'de ' + horas(r.horasTotales) + ' grabadas'],
    ['Respiraciones/min', isNaN(r.respPorMinuto) ? '—' : r.respPorMinuto.toFixed(0), 'mediana de la noche'],
    ['Movimientos/hora', isNaN(r.movimientosPorHora) ? '—' : r.movimientosPorHora.toFixed(1), 'se volteó o se movió']
  ];
  $('resumen').innerHTML = t.map(function (c) { return '<div><span class="suave">' + c[0] + '</span><b>' + c[1] + '</b><span class="suave">' + c[2] + '</span></div>'; }).join('');
  $('eventos').innerHTML = res.eventos.map(function (e) {
    return '<tr onclick="irA(' + (e.inicio + e.duracion / 2) + ')"><td>' + hora(e.inicio) + '</td><td>' + (e.tipo === 'pausa' ? 'Pausa' : 'Hipopnea') + (e.conMovimiento ? ' + se movió' : '') + '</td><td>' + Math.round(e.duracion) + ' s</td></tr>';
  }).join('') || '<tr><td colspan="3">Sin eventos.</td></tr>';
  dibujarFranja();
  irA(res.eventos.length ? res.eventos[0].inicio : 0);
  $('vista').scrollIntoView({ behavior: 'smooth' });
}

function lienzo(c) {
  var w = Math.round(c.clientWidth * devicePixelRatio), h = Math.round(c.clientHeight * devicePixelRatio);
  c.width = w; c.height = h;
  var x = c.getContext('2d'); x.clearRect(0, 0, w, h); return x;
}
var NOMBRES = ['sindatos', 'mov', 'sinsenal', 'valido'];
function dibujarFranja() {
  var c = $('franja'), x = lienzo(c), W = c.width, H = c.height, n = res.estado.length;
  for (var p = 0; p < W; p++) {
    var a = Math.floor(p * n / W), b = Math.floor((p + 1) * n / W), cuenta = [0, 0, 0, 0];
    for (var i = a; i < b; i++) cuenta[res.estado[i]]++;
    x.fillStyle = color(NOMBRES[cuenta.indexOf(Math.max.apply(null, cuenta))]);
    x.fillRect(p, 0, 1, H);
  }
  x.fillStyle = color('evento');
  res.eventos.forEach(function (e) { x.fillRect(Math.floor(e.inicio * res.fs * W / n), 0, Math.max(2, e.duracion * res.fs * W / n), H); });
  var t0 = centro - VENTANA / 2;
  x.strokeStyle = color('texto'); x.lineWidth = 2 * devicePixelRatio;
  x.strokeRect(t0 * res.fs * W / n, 1, VENTANA * res.fs * W / n, H - 2);
}
$('franja').onclick = function (ev) { var r = this.getBoundingClientRect(); irA((ev.clientX - r.left) / r.width * res.estado.length / res.fs); };
function mover(d) { irA(centro + d * VENTANA); }
function irA(s) { centro = Math.max(VENTANA / 2, Math.min(res.estado.length / res.fs - VENTANA / 2, s)); dibujarFranja(); dibujarZoom(); }

function dibujarZoom() {
  var c = $('zoom'), x = lienzo(c), W = c.width, H = c.height, fs = res.fs;
  var a = Math.max(0, Math.floor((centro - VENTANA / 2) * fs)), b = Math.min(res.senal.length, a + VENTANA * fs);
  $('ventanaHora').textContent = hora(a / fs) + ' a ' + hora(b / fs);
  var px = function (i) { return (i - a) / (b - a) * W; };
  for (var i = a; i < b; i++) {
    var e = res.estado[i];
    if (e === 3) continue;
    x.fillStyle = color(NOMBRES[e]); x.globalAlpha = 0.35; x.fillRect(px(i), 0, W / (b - a) + 1, H);
  }
  x.fillStyle = color('evento'); x.globalAlpha = 0.25;
  res.eventos.forEach(function (e) { x.fillRect(px(e.inicio * fs), 0, e.duracion * fs / (b - a) * W, H); });
  x.globalAlpha = 1;
  var vals = [];
  for (i = a; i < b; i++) if (!isNaN(res.senal[i])) vals.push(Math.abs(res.senal[i]));
  vals.sort(function (p, q) { return p - q; });
  var escala = (vals.length ? vals[Math.floor(vals.length * 0.98)] : 1) * 1.2 || 1;
  var y = function (v) { return H / 2 - v / escala * H / 2; };
  x.strokeStyle = color('onda'); x.lineWidth = 1.5 * devicePixelRatio; x.beginPath();
  var pluma = false;
  for (i = a; i < b; i++) {
    var v = res.senal[i];
    if (isNaN(v)) { pluma = false; continue; }
    v = Math.max(-escala, Math.min(escala, v));
    if (pluma) x.lineTo(px(i), y(v)); else x.moveTo(px(i), y(v));
    pluma = true;
  }
  x.stroke();
  res.respiraciones.forEach(function (r) {
    if (r.pico < a || r.pico >= b) return;
    x.fillStyle = r.buena ? color('valido') : color('suave');
    x.beginPath(); x.arc(px(r.pico), y(Math.min(escala, res.senal[r.pico])), 3 * devicePixelRatio, 0, 7); x.fill();
  });
}

function csvSenal() {
  var fs = res.fs, partes = ['segundo,hora,crudo,respiracion,estado\n'], est = ['sin datos', 'movimiento', 'sin senal', 'respirando'];
  for (var i = 0; i < res.estado.length; i++) {
    var c = datos.datos[i], s = res.senal[i];
    partes.push((i / fs).toFixed(1) + ',' + hora(i / fs) + ',' + (isNaN(c) ? '' : c) + ',' + (isNaN(s) ? '' : Math.round(s)) + ',' + est[res.estado[i]] + '\n');
  }
  descargar(partes.join(''), nombre + '_senal.csv');
}
function csvEventos() {
  descargar('inicio_s,hora,tipo,duracion_s,con_movimiento\n' + res.eventos.map(function (e) {
    return e.inicio.toFixed(1) + ',' + hora(e.inicio) + ',' + e.tipo + ',' + e.duracion.toFixed(1) + ',' + (e.conMovimiento ? 'si' : 'no');
  }).join('\n'), nombre + '_eventos.csv');
}
async function borrar(n) {
  if (!confirm('¿Borrar la noche ' + n + '? No se puede deshacer.')) return;
  await fetch('/api/borrar?n=' + n, { method: 'POST' });
  if (nombre === 'noche' + n) $('vista').hidden = true;
  cargarLista();
}
async function grabar() {
  if (!confirm('El ESP32 se reinicia y empieza a grabar. Esta página deja de funcionar hasta que vuelvas a apretar BOOT.')) return;
  await fetch('/api/grabar', { method: 'POST' }).catch(function () {});
  document.body.innerHTML = '<main><h1>Grabando</h1><p>Ya puedes cerrar esta página.</p></main>';
}
addEventListener('resize', function () { if (res) { dibujarFranja(); dibujarZoom(); } });
fetch('/api/hora?t=' + Math.floor(Date.now() / 1000)).finally(cargarLista);

// ---- envío en vivo: todo lo que viene de la placa se pone como texto, nunca como HTML ----
async function cargarEnvio() {
  var c = await (await fetch('/api/config')).json();
  $('cfgRed').value = c.red; $('cfgApi').value = c.api; $('cfgDisp').value = c.dispositivo; $('cfgClave').value = '';
  $('cfgClave').placeholder = c.conClave ? 'guardada (déjala vacía para no cambiarla)' : '';
  $('envioEstado').textContent = c.red ? '· activo en ' + c.red : '· apagado';
  $('envioMsg').textContent = c.prueba ? 'Última prueba: ' + c.prueba : '';
}
async function buscarRedes() {
  var l = $('cfgLista');
  l.replaceChildren(new Option('Buscando…', ''));
  try {
    var r = await (await fetch('/api/redes')).json();
    r.sort(function (a, b) { return b.senal - a.senal; });
    l.replaceChildren(new Option(r.length ? 'Elige una red' : 'No encontré redes', ''));
    r.forEach(function (x) {
      var s = x.senal > -67 ? 'buena señal' : x.senal > -80 ? 'señal media' : 'señal débil';
      l.add(new Option(x.red + ' · ' + s + (x.abierta ? ' · sin clave' : ''), x.red));
    });
  } catch (e) { l.replaceChildren(new Option('No se pudo buscar', '')); }
}
$('cfgLista').onchange = function () { if (this.value) { $('cfgRed').value = this.value; $('cfgClave').focus(); } };
async function mandarEnvio(datos) {
  try {
    var r = await fetch('/api/config', { method: 'POST', body: new URLSearchParams(datos) });
    var t = await r.text();
    if (r.ok) await cargarEnvio();
    $('envioMsg').textContent = t;
  } catch (e) { $('envioMsg').textContent = 'No se pudo guardar. Revisa que sigas conectado a MonitorApnea.'; }
}
function guardarEnvio() {
  if (!$('cfgRed').value.trim()) { $('envioMsg').textContent = 'Elige o escribe una red.'; return; }
  mandarEnvio({ red: $('cfgRed').value, clave: $('cfgClave').value, api: $('cfgApi').value, dispositivo: $('cfgDisp').value });
}
function desactivarEnvio() {
  if (confirm('¿Desactivar el envío en vivo? Se borra la red guardada.')) mandarEnvio({ red: '', clave: '', api: '', dispositivo: $('cfgDisp').value || 'esp32-1' });
}
async function probarEnvio() {
  $('envioMsg').textContent = 'Probando, tarda hasta 20 s. Si el celular se desconecta de MonitorApnea, vuelve a conectarte y recarga la página: el resultado sale aquí.';
  try { $('envioMsg').textContent = await (await fetch('/api/probar', { method: 'POST' })).text(); } catch (e) {}
}
cargarEnvio();
</script></body></html>)HTML";

// Análisis de una noche. Lo corre el navegador del celular o la compu, no el ESP32,
// así se puede ver la noche completa (antes y después de cada pausa) y cambiar los
// ajustes de CONFIG sin volver a subir el código: los datos crudos quedan guardados.
// prueba_analisis.js corre este mismo código en la compu con noches simuladas.
const char ANALISIS_JS[] PROGMEM = R"JS(
var CONFIG = {
  pasaBajosHz: 0.7,      // quita latido, ronquido, CPAP y ruido; deja pasar hasta 42 respiraciones/min
  tendenciaS: 60,        // solo para dibujar: quita la deriva lenta (temperatura, fugas de la almohada)
  ruidoVeces: 3,         // una respiración tiene que ser 3 veces más grande que el ruido
  histeresis: 0.15,      // y más grande que 15% de la respiración normal
  movVentanaS: 2,
  movVeces: 3,           // un brinco 3 veces más grande que lo normal en 2 s = movimiento
  movMargenS: 1,
  normalVentanaS: 120,   // "lo normal" = las respiraciones de los 2 min anteriores (regla AASM)
  normalPercentil: 0.5,  // la mediana: ni los respiros grandes ni los eventos la mueven mucho
  movPercentil: 0.8,
  normalMinResp: 6,
  pausaFraccion: 0.2,    // menos de 20% de lo normal = no respira (caída de 80% o más)
  pausaOnda: 0.6,        // en una pausa la onda que queda es menor a 60% de una respiración
  pausaDeriva: 2,        // y la línea no se va más de 2 respiraciones (si no, se estaba acomodando)
  hipopneaFraccion: 0.7, // menos de 70% = respiración reducida (caída de 30% o más)
  recuperacion: 1.0,     // una hipopnea cuenta solo si termina en un respiro grande o un movimiento
  minEventoS: 10,
  maxPausaS: 120,        // más de 2 min sin respirar = se paró o se salió de la almohada
  maxRespS: 12,
  posturaCambio: 2,      // tras moverse, si la respiración cambió más de 2 veces es otra postura
  minDeLaNoche: 0.2,     // postura con onda menor a 20% de la de toda la noche = se levantó o quedó fuera de la almohada
  huecoMaxS: 1,          // huecos de datos de hasta 1 s se rellenan
  pegadoS: 3             // el mismo número exacto 3 s seguidos = sensor trabado
};

var SIN_DATOS = 0, MOVIMIENTO = 1, SIN_SENAL = 2, VALIDO = 3;

function decodificar(buffer) {
  var b = new Uint8Array(buffer);
  if (b.length < 16 || String.fromCharCode(b[0], b[1], b[2], b[3]) !== 'APN1') throw new Error('No es un archivo de noche');
  var dv = new DataView(b.buffer, b.byteOffset, b.byteLength);
  var epoch = dv.getUint32(4, true), periodoMs = dv.getUint16(8, true);
  var datos = new Float64Array(Math.floor((b.length - 16) / 2)), n = 0, prev = 0, i = 16;
  while (i + 2 <= b.length) {
    var d = dv.getInt16(i, true);
    i += 2;
    if (d !== -32768) { prev += d; datos[n++] = prev; continue; }
    if (i + 3 > b.length) break;  // cola cortada: se fue la luz a media escritura
    var v = b[i] | (b[i + 1] << 8) | (b[i + 2] << 16);
    i += 3;
    if (v & 0x800000) v -= 0x1000000;
    if (v === -8388608) datos[n++] = NaN;  // el sensor no respondió
    else { prev = v; datos[n++] = v; }
  }
  return { epoch: epoch, fs: 1000 / periodoMs, datos: datos.subarray(0, n) };
}

function percentil(valores, p) {
  if (!valores.length) return NaN;
  var s = Float64Array.from(valores).sort();
  return s[Math.round(p * (s.length - 1))];
}

// Butterworth de 2.º orden, de ida y de vuelta para que no retrase la señal
function pasaBajos(x, fs, fc) {
  var w = 2 * Math.PI * fc / fs, c = Math.cos(w), al = Math.sin(w) / Math.SQRT2, a0 = 1 + al;
  var b0 = (1 - c) / 2 / a0, b1 = (1 - c) / a0, a1 = -2 * c / a0, a2 = (1 - al) / a0;
  function pasada(s) {
    var y = new Float64Array(s.length), x1 = s[0], x2 = s[0], y1 = s[0], y2 = s[0];
    for (var i = 0; i < s.length; i++) {
      var v = b0 * s[i] + b1 * x1 + b0 * x2 - a1 * y1 - a2 * y2;
      x2 = x1; x1 = s[i]; y2 = y1; y1 = v; y[i] = v;
    }
    return y;
  }
  return pasada(pasada(x).reverse()).reverse();
}

// tramos [ini, fin) donde ok(i) es verdadero
function tramos(n, ok) {
  var r = [], ini = -1;
  for (var i = 0; i <= n; i++) {
    if (i < n && ok(i)) { if (ini < 0) ini = i; }
    else if (ini >= 0) { r.push([ini, i]); ini = -1; }
  }
  return r;
}

// picos y valles; un cambio cuenta solo si supera umbral(i)
function extremos(x, a, b, umbral) {
  var ext = [], modo = 0, iMax = a, iMin = a;
  for (var i = a; i < b; i++) {
    if (x[i] > x[iMax]) iMax = i;
    if (x[i] < x[iMin]) iMin = i;
    if (modo >= 0 && x[iMax] - x[i] > umbral(iMax)) { ext.push({ i: iMax, pico: true }); modo = -1; iMin = i; }
    else if (modo <= 0 && x[i] - x[iMin] > umbral(iMin)) { ext.push({ i: iMin, pico: false }); modo = 1; iMax = i; }
  }
  if (modo === -1) ext.push({ i: iMin, pico: false });  // el tramo acabó en plano: la última respiración sí terminó
  return ext;
}

function respiraciones(x, ext, fs, cfg) {
  var r = [];
  for (var k = 1; k + 1 < ext.length; k++) {
    if (!ext[k].pico) continue;
    var v1 = ext[k - 1].i, p = ext[k].i, v2 = ext[k + 1].i;
    // el valle más bajo puede caer en cualquier lado de una pausa plana; la respiración
    // empieza donde la onda despega del valle y termina donde vuelve a llegar a él
    var ini = p, fin = p;
    while (ini > v1 && x[ini - 1] > x[v1] + 0.1 * (x[p] - x[v1])) ini--;
    while (fin < v2 && x[fin + 1] > x[v2] + 0.1 * (x[p] - x[v2])) fin++;
    if ((fin - ini) / fs > cfg.maxRespS) continue;
    r.push({ ini: ini, pico: p, fin: fin, amp: x[p] - (x[v1] + x[v2]) / 2 });
  }
  return r;
}

function analizar(crudo, fs, cfg) {
  cfg = cfg || CONFIG;
  var n = crudo.length, i, j, k;
  var v = new Float64Array(n);

  // 1. datos malos: sin respuesta, topado o trabado en el mismo número
  for (i = 0; i < n; i++) v[i] = (crudo[i] >= 8388607 || crudo[i] <= -8388608) ? NaN : crudo[i];
  var pegado = Math.round(cfg.pegadoS * fs);
  for (i = 0; i < n; ) {
    for (j = i + 1; j < n && v[j] === v[i]; j++);
    if (j - i >= pegado) for (k = i; k < j; k++) v[k] = NaN;
    i = j;
  }
  // 2. picos sueltos (un bit mal leído): mediana de 3
  var m = Float64Array.from(v);
  for (i = 1; i + 1 < n; i++) {
    if (isNaN(v[i - 1]) || isNaN(v[i]) || isNaN(v[i + 1])) continue;
    m[i] = Math.max(Math.min(v[i - 1], v[i]), Math.min(Math.max(v[i - 1], v[i]), v[i + 1]));
  }
  // 3. huecos cortos se rellenan con una línea recta
  var hueco = Math.round(cfg.huecoMaxS * fs);
  tramos(n, function (i) { return isNaN(m[i]); }).forEach(function (t) {
    if (t[0] === 0 || t[1] === n || t[1] - t[0] > hueco) return;
    var a = m[t[0] - 1], b = m[t[1]], L = t[1] - t[0] + 1;
    for (var i = t[0]; i < t[1]; i++) m[i] = a + (b - a) * (i - t[0] + 1) / L;
  });

  var estado = new Uint8Array(n);  // SIN_DATOS por defecto
  var lp = new Float64Array(n).fill(NaN);
  var segs = tramos(n, function (i) { return !isNaN(m[i]); });
  var ruidos = [];
  segs.forEach(function (s) {
    var f = pasaBajos(m.subarray(s[0], s[1]), fs, cfg.pasaBajosHz);
    lp.set(f, s[0]);
    for (var i = s[0]; i < s[1]; i += 3) ruidos.push(Math.abs(m[i] - lp[i]));
  });
  var ruido = 1.4826 * percentil(ruidos, 0.5) || 1;

  // 4. movimiento: un brinco mucho más grande que lo que se mueve normalmente
  var mov = new Uint8Array(n), vent = Math.round(cfg.movVentanaS * fs), margen = Math.round(cfg.movMargenS * fs);
  segs.forEach(function (s) {
    var p2p = [], inicios = [];
    for (var a = s[0]; a + vent <= s[1]; a += Math.round(fs)) {
      var lo = Infinity, hi = -Infinity;
      for (var i = a; i < a + vent; i++) { if (lp[i] < lo) lo = lp[i]; if (lp[i] > hi) hi = lp[i]; }
      p2p.push(hi - lo); inicios.push(a);
    }
    var medio = 150, ref = 0;  // ±150 ventanas de 1 s = ±2.5 min
    for (var w = 0; w < p2p.length; w++) {
      if (w % 10 === 0) ref = percentil(p2p.slice(Math.max(0, w - medio), w + medio), cfg.movPercentil);
      if (p2p[w] > cfg.movVeces * ref && p2p[w] > 2 * cfg.ruidoVeces * ruido)
        for (var i = Math.max(s[0], inicios[w] - margen); i < Math.min(s[1], inicios[w] + vent + margen); i++) mov[i] = 1;
    }
  });
  for (i = 0; i < n; i++) if (!isNaN(m[i])) estado[i] = mov[i] ? MOVIMIENTO : SIN_SENAL;

  // 5. por cada tramo quieto: quitar la deriva y buscar respiraciones
  var x = new Float64Array(n).fill(NaN), mitad = Math.round(cfg.tendenciaS * fs / 2);
  var quietos = tramos(n, function (i) { return estado[i] === SIN_SENAL; });
  var resp = [];
  quietos.forEach(function (q, iq) {
    var a = q[0], b = q[1], suma = new Float64Array(b - a + 1);
    for (var i = a; i < b; i++) suma[i - a + 1] = suma[i - a] + lp[i];
    for (i = a; i < b; i++) {
      var lo = Math.max(a, i - mitad), hi = Math.min(b, i + mitad + 1);
      x[i] = lp[i] - (suma[hi - a] - suma[lo - a]) / (hi - lo);
    }
    // Las respiraciones se buscan en lp, no en x: quitar la deriva con un promedio
    // inventa una subida falsa dentro de cada pausa. Picos y valles no sufren con la deriva.
    var piso = cfg.ruidoVeces * ruido;
    // 1.ª pasada con umbral bajo para saber qué tamaño es lo normal; 2.ª con el umbral bueno
    var r1 = respiraciones(lp, extremos(lp, a, b, function () { return piso; }), fs, cfg);
    var umb = new Float64Array(b - a).fill(piso), ventana = cfg.normalVentanaS * fs;
    for (var k = 0, lo2 = 0, hi2 = 0; k < r1.length; k++) {
      while (r1[lo2].pico < r1[k].pico - ventana) lo2++;
      while (hi2 < r1.length && r1[hi2].pico <= r1[k].pico + ventana) hi2++;
      var ref = percentil(r1.slice(lo2, hi2).map(function (r) { return r.amp; }), cfg.normalPercentil);
      var desde = k === 0 ? a : r1[k].ini, hasta = k + 1 < r1.length ? r1[k + 1].ini : b;
      for (i = desde; i < hasta; i++) umb[i - a] = Math.max(piso, cfg.histeresis * ref);
    }
    respiraciones(lp, extremos(lp, a, b, function (i) { return umb[i - a]; }), fs, cfg)
      .forEach(function (r) { r.tramo = iq; resp.push(r); });
  });

  // 6. posturas: después de moverse, si la respiración cambió mucho de tamaño es otra postura
  function medianaAmp(lista) { return percentil(lista.map(function (r) { return r.amp; }), 0.5); }
  var postura = 0, porTramo = quietos.map(function () { return []; });
  resp.forEach(function (r) { porTramo[r.tramo].push(r); });
  var posturaDe = [];
  for (k = 0; k < quietos.length; k++) {
    if (k > 0) {
      var antes = porTramo[k - 1].slice(-6), despues = porTramo[k].slice(0, 6);
      var ra = medianaAmp(antes), rd = medianaAmp(despues), cociente = ra / rd;
      if (!(antes.length >= 3 && despues.length >= 3 && cociente < cfg.posturaCambio && cociente > 1 / cfg.posturaCambio)) postura++;
    }
    posturaDe.push(postura);
  }
  resp.forEach(function (r) { r.postura = posturaDe[r.tramo]; });

  // 7. lo normal de cada respiración: los 2 min anteriores de la misma postura (o los 2 siguientes)
  var ventana = cfg.normalVentanaS * fs;
  for (k = 0; k < resp.length; k++) {
    var previas = [], siguientes = [];
    for (j = k - 1; j >= 0 && resp[j].postura === resp[k].postura && resp[j].pico >= resp[k].pico - ventana; j--) previas.push(resp[j].amp);
    for (j = k + 1; j < resp.length && resp[j].postura === resp[k].postura && resp[j].pico <= resp[k].pico + ventana; j++) siguientes.push(resp[j].amp);
    var lista = previas.length >= cfg.normalMinResp ? previas : siguientes.length >= cfg.normalMinResp ? siguientes : [];
    resp[k].normal = percentil(lista, cfg.normalPercentil);
    resp[k].buena = resp[k].amp >= cfg.pausaFraccion * resp[k].normal;  // NaN -> false
  }

  // 7b. una postura con onda diminuta comparada con la noche no es la persona respirando
  var deLaNoche = medianaAmp(resp);
  var porPostura = {};
  resp.forEach(function (r) { (porPostura[r.postura] = porPostura[r.postura] || []).push(r); });
  Object.keys(porPostura).forEach(function (p) {
    if (medianaAmp(porPostura[p]) < cfg.minDeLaNoche * deLaNoche) porPostura[p].forEach(function (r) { r.buena = false; });
  });

  // 8. eventos
  var eventos = [], lentos = [], minEv = cfg.minEventoS * fs, maxPausa = cfg.maxPausaS * fs;
  // Una pausa de verdad es una línea quieta. Si se movió mucho (acomodarse despacio en la
  // almohada tapa las respiraciones) es un movimiento lento, no una apnea. Lo vimos en la noche real.
  function quieta(i0, i1, ref) {
    var w = Math.round(4 * fs), lo = Infinity, hi = -Infinity, blo = Infinity, bhi = -Infinity;
    for (var i = i0 + 2 * fs; i < i1 - 2 * fs; i++) {
      var s = 0, c = 0;
      for (var j = Math.max(0, i - w); j <= Math.min(n - 1, i + w); j++) if (!isNaN(lp[j])) { s += lp[j]; c++; }
      var b = lp[i] - s / c;
      if (lp[i] < lo) lo = lp[i]; if (lp[i] > hi) hi = lp[i];
      if (b < blo) blo = b; if (b > bhi) bhi = b;
    }
    return bhi - blo < cfg.pausaOnda * ref && hi - lo < cfg.pausaDeriva * ref;
  }
  function pausa(i0, i1, ref, mov) {
    if (quieta(i0, i1, ref)) eventos.push({ ini: i0, fin: i1, tipo: 'pausa', mov: mov });
    else lentos.push([i0, i1]);
  }
  quietos.forEach(function (q, iq) {
    var g = porTramo[iq].filter(function (r) { return r.buena; });
    if (!g.length) return;
    var terminaEnMov = q[1] < n && estado[q[1]] === MOVIMIENTO;
    var finValido = g[g.length - 1].fin;
    if (terminaEnMov && q[1] - finValido >= minEv && q[1] - finValido <= maxPausa) {
      pausa(finValido, q[1], g[g.length - 1].normal, true);  // pausa que acaba en sobresalto
      finValido = q[1];
    }
    for (var i = g[0].ini; i < finValido; i++) estado[i] = VALIDO;
    for (var k = 0; k + 1 < g.length; k++) {
      var hueco = g[k + 1].ini - g[k].fin;
      if (hueco > maxPausa) for (i = g[k].fin; i < g[k + 1].ini; i++) estado[i] = SIN_SENAL;
      else if (hueco >= minEv) pausa(g[k].fin, g[k + 1].ini, g[k].normal, false);
    }
    // hipopneas: respiraciones seguidas reducidas por 10 s o más
    for (k = 0; k < g.length; ) {
      var ref = g[k].normal;
      for (j = k; j < g.length && g[j].amp < cfg.hipopneaFraccion * ref && (j === k || g[j].ini - g[j - 1].fin < minEv); j++);
      if (j > k && g[j - 1].fin - g[k].ini >= minEv && g[j - 1].fin - g[k].ini <= maxPausa) {  // más de 2 min bajita = cambió cómo apoya, no es hipopnea
        var sig = g[j], finRun = g[j - 1].fin;
        var siguePausa = sig && sig.ini - finRun >= minEv;
        var recupera = sig && !siguePausa && sig.amp >= cfg.recuperacion * ref;
        var sobresalto = !sig && terminaEnMov && q[1] - finRun <= 5 * fs;
        if (!siguePausa && (recupera || sobresalto)) eventos.push({ ini: g[k].ini, fin: finRun, tipo: 'hipopnea', mov: sobresalto });
      }
      k = Math.max(j, k + 1);
    }
  });
  eventos.sort(function (a, b) { return a.ini - b.ini; });
  lentos.forEach(function (t) { for (var i = t[0]; i < t[1]; i++) estado[i] = MOVIMIENTO; });

  // 9. resumen
  var cuenta = [0, 0, 0, 0];
  for (i = 0; i < n; i++) cuenta[estado[i]]++;
  var horasValidas = cuenta[VALIDO] / fs / 3600;
  var pausas = eventos.filter(function (e) { return e.tipo === 'pausa'; }).length;
  var hipopneas = eventos.length - pausas;
  var movimientos = tramos(n, function (i) { return estado[i] === MOVIMIENTO; }).length;
  var rpm = [];
  for (k = 0; k + 1 < resp.length; k++) {
    var r = resp[k], s = resp[k + 1];
    if (r.tramo === s.tramo && r.amp >= cfg.hipopneaFraccion * r.normal && s.buena && s.pico - r.pico < cfg.maxRespS * fs)
      rpm.push(60 * fs / (s.pico - r.pico));
  }
  var duraciones = eventos.map(function (e) { return (e.fin - e.ini) / fs; });
  return {
    fs: fs, estado: estado, senal: x, respiraciones: resp,
    eventos: eventos.map(function (e) { return { inicio: e.ini / fs, duracion: (e.fin - e.ini) / fs, tipo: e.tipo, conMovimiento: e.mov }; }),
    resumen: {
      horasTotales: n / fs / 3600,
      horasValidas: horasValidas,
      horasSinSenal: cuenta[SIN_SENAL] / fs / 3600,
      horasSinDatos: cuenta[SIN_DATOS] / fs / 3600,
      pausas: pausas,
      hipopneas: hipopneas,
      indice: horasValidas > 0 ? eventos.length / horasValidas : NaN,
      movimientosPorHora: horasValidas > 0 ? movimientos / horasValidas : NaN,
      respPorMinuto: percentil(rpm, 0.5),
      pausaMasLarga: duraciones.length ? Math.max.apply(null, duraciones) : 0
    }
  };
}

if (typeof module !== 'undefined') module.exports = { CONFIG: CONFIG, decodificar: decodificar, analizar: analizar };
)JS";

// ---------- sensor HX710B ----------

int32_t leerSensor() {
  int32_t v = 0;
  noInterrupts();  // si SCK se queda arriba más de 60 us el chip se apaga
  for (int i = 0; i < 24; i++) {
    digitalWrite(PIN_SCK, HIGH);
    delayMicroseconds(1);
    v = (v << 1) | digitalRead(PIN_OUT);
    digitalWrite(PIN_SCK, LOW);
    delayMicroseconds(1);
  }
  digitalWrite(PIN_SCK, HIGH);  // pulso 25: siguiente lectura = presión a 10 por segundo
  delayMicroseconds(1);
  digitalWrite(PIN_SCK, LOW);
  interrupts();
  if (v & 0x800000) v |= 0xFF000000;
  return v;
}

// Onda para el Serial Plotter, siempre del mismo tamaño
void mostrar(int32_t v) {
  static float base = 0, tam = 0;
  static uint32_t avisoMs = 0;
  bool avisar = millis() - avisoMs > 2000;
  if (v == INVALIDO) {
    if (avisar) Serial.println("NO RESPONDE: revisa el cable de OUT (D18) y SCK (D19)"), avisoMs = millis();
    return;
  }
  if (v >= 8388607 || v <= -8388607) {
    if (avisar) Serial.println("TOPADO: sacale aire a la almohada"), avisoMs = millis();
    return;
  }
  if (base == 0) base = v;
  base += (v - base) * 0.01f;  // ~10 s: más lento que una respiración
  float r = v - base;
  tam += (fabsf(r) - tam) * 0.005f;
  Serial.printf("arriba:100 abajo:-100 respiracion:%.0f\n", constrain(r * 40.0f / max(tam, 1.0f), -100.0f, 100.0f));
}

// ---------- archivo de la noche ----------
// 16 bytes de encabezado y luego cada muestra como la diferencia con la anterior
// (2 bytes). Si no cabe o el sensor no contestó: 0x8000 y el valor completo (3 bytes).

uint32_t horaActual() {
  time_t t = time(nullptr);
  return t > 1700000000 ? (uint32_t)t : 0;  // 0 = el ESP32 todavía no sabe la hora
}

String rutaNoche(int n) {
  char r[16];
  snprintf(r, sizeof(r), "/n%04d.bin", n);
  return r;
}

// números de noche guardados, de la más vieja a la más nueva
std::vector<int> noches() {
  std::vector<int> r;
  File dir = LittleFS.open("/");
  for (File f = dir.openNextFile(); f; f = dir.openNextFile()) {
    const char *nom = f.name();
    if (nom[0] == 'n' && strstr(nom, ".bin")) r.push_back(atoi(nom + 1));
  }
  std::sort(r.begin(), r.end());
  return r;
}

void escribir() {
  if (!usados) return;
  if (archivo.write(buf, usados) != usados) {  // memoria llena: lo ya grabado queda bien
    Serial.println("MEMORIA LLENA: deje de grabar");
    archivo.close();
    grabando = false;
    error = true;
  } else {
    archivo.flush();  // si se va la luz se pierde como mucho 1 minuto
  }
  usados = 0;
  ultimoGuardadoMs = millis();
}

void guardarMuestra(int32_t v) {
  int32_t d = v - anterior;
  if (v != INVALIDO && d > -32768 && d <= 32767) {
    buf[usados++] = d & 0xFF;
    buf[usados++] = (d >> 8) & 0xFF;
    anterior = v;
  } else {
    buf[usados++] = 0x00;
    buf[usados++] = 0x80;
    buf[usados++] = v & 0xFF;
    buf[usados++] = (v >> 8) & 0xFF;
    buf[usados++] = (v >> 16) & 0xFF;
    if (v != INVALIDO) anterior = v;
  }
  if (usados > sizeof(buf) - 5 || millis() - ultimoGuardadoMs > 60000) escribir();
}

void empezarNoche() {
  // Nunca borra nada solo: las noches se borran únicamente desde la página.
  std::vector<int> lista = noches();
  size_t libre = LittleFS.totalBytes() - LittleFS.usedBytes();
  if (libre < ESPACIO_MINIMO) {
    Serial.println("MEMORIA LLENA: no grabo. Aprieta BOOT, descarga y borra noches viejas en la pagina");
    error = true;
    return;
  }
  if (libre < ESPACIO_NOCHE) Serial.println("AVISO: no caben 10 h; graba hasta que se llene y para");
  nocheActual = lista.empty() ? 1 : lista.back() + 1;
  archivo = LittleFS.open(rutaNoche(nocheActual), "w");
  if (!archivo) {
    Serial.println("ERROR: no pude crear el archivo");
    error = true;
    return;
  }
  uint8_t enc[16] = {'A', 'P', 'N', '1'};
  uint32_t hora = horaActual();
  memcpy(enc + 4, &hora, 4);
  enc[8] = PERIODO_MS & 0xFF;
  enc[9] = PERIODO_MS >> 8;
  archivo.write(enc, sizeof(enc));
  archivo.flush();
  grabando = true;
  inicioMs = proximaMs = ultimoGuardadoMs = millis();
  Serial.printf("Grabando la noche %d. Espacio libre: %u KB (~%.1f h)\n", nocheActual,
                (unsigned)((LittleFS.totalBytes() - LittleFS.usedBytes()) / 1024),
                (LittleFS.totalBytes() - LittleFS.usedBytes()) / 72000.0);
}

void terminarNoche() {
  if (!grabando) return;
  escribir();
  archivo.close();
  grabando = false;
}

// ---------- envío en vivo al API ----------
// El POST puede tardar segundos, así que corre en una tarea aparte (núcleo 0) y no
// atrasa el muestreo. La tarea solo habla por HTTP; la base de datos la maneja el API.

void tareaEnviar(void *) {
  WiFiClient cliente;
  HTTPClient http;
  http.setReuse(true);
  http.setConnectTimeout(3000);
  http.setTimeout(3000);

  String url = cfgApi + "/lecturas";
  Lectura l;
  bool pendiente = false;
  int ultimoCodigo = 0;
  uint32_t conectadoMs = millis();

  while (enviando) {
    if (WiFi.status() != WL_CONNECTED) {
      if (millis() - conectadoMs > 30000) {
        Serial.println("ENVIO: sin WiFi, reintentando");
        WiFi.reconnect();
        conectadoMs = millis();
      }
      vTaskDelay(pdMS_TO_TICKS(500));
      continue;
    }
    conectadoMs = millis();

    if (!pendiente) pendiente = xQueueReceive(cola, &l, pdMS_TO_TICKS(500)) == pdTRUE;
    if (!pendiente) continue;

    String json = String("{\"dispositivo\":\"") + cfgDisp + "\",\"presion\":" + String(l.promedio) +
                  ",\"presion_min\":" + String(l.minimo) + ",\"presion_max\":" + String(l.maximo);
    // Con la hora de internet cada lectura lleva cuándo se midió, aunque se envíe tarde.
    // Sin ella no se manda timestamp y el API pone la hora en que la recibió.
    time_t t = time(nullptr);
    if (t > 1700000000) {
      t -= (millis() - l.ms) / 1000;
      struct tm utc;
      gmtime_r(&t, &utc);
      char fecha[32];
      strftime(fecha, sizeof(fecha), "%Y-%m-%dT%H:%M:%S+00:00", &utc);
      json += String(",\"timestamp\":\"") + fecha + "\"";
    }
    json += "}";

    int codigo = -1;
    if (http.begin(cliente, url)) {
      http.addHeader("Content-Type", "application/json");
      codigo = http.POST(json);
      http.end();
    }
    if (codigo != ultimoCodigo) {
      Serial.printf(codigo == 201 ? "ENVIO: conectado al API (%d)\n" : "ENVIO: fallo (%d), revisa la direccion del API en la pagina del ESP32 y que el API este corriendo\n", codigo);
      ultimoCodigo = codigo;
    }
    // 400 = el API rechaza el dato: reintentarlo atoraría la cola
    if (codigo == 201 || codigo == 400) pendiente = false;
    else vTaskDelay(pdMS_TO_TICKS(2000));
  }
  tareaViva = false;
  vTaskDelete(nullptr);
}

void empezarEnvio() {
  if (!cfgRed.length()) return;
  cola = xQueueCreate(COLA_LECTURAS, sizeof(Lectura));
  if (!cola) return;
  WiFi.mode(WIFI_STA);
  WiFi.begin(cfgRed.c_str(), cfgClave.c_str());
  configTime(0, 0, "pool.ntp.org");  // hora en UTC, igual que el API
  enviando = true;
  tareaViva = true;
  if (xTaskCreatePinnedToCore(tareaEnviar, "envio", 8192, nullptr, 1, nullptr, 0) != pdPASS) {
    enviando = false;
    tareaViva = false;
  }
}

void terminarEnvio() {
  if (!cola) return;
  enviando = false;
  while (tareaViva) delay(50);  // espera a que termine el POST en curso
  WiFi.disconnect(true);
}

void cargarConfig() {
  if (!prefs.begin("envio", true)) return;  // primera vez: todavía no hay nada guardado
  cfgRed = prefs.getString("red", "");
  cfgClave = prefs.getString("clave", "");
  cfgApi = prefs.getString("api", "");
  cfgDisp = prefs.getString("disp", "esp32-1");
  prefs.end();
}

// Texto como cadena JSON (un nombre de red puede traer comillas o cualquier cosa)
String jsonTexto(const String &s) {
  String r = "\"";
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '"' || c == '\\') {
      r += '\\';
      r += c;
    } else if ((uint8_t)c < 0x20) {
      char u[8];
      snprintf(u, sizeof(u), "\\u%04x", c);
      r += u;
    } else {
      r += c;
    }
  }
  return r + "\"";
}

// "192.168.1.5:5003/lecturas/" -> "http://192.168.1.5:5003"
String baseApi(String api) {
  api.trim();
  if (api.length() && !api.startsWith("http://") && !api.startsWith("https://")) api = "http://" + api;
  while (api.endsWith("/")) api.remove(api.length() - 1);
  if (api.endsWith("/lecturas")) api.remove(api.length() - 9);
  return api;
}

String validarConfig(const String &red, const String &clave, const String &api, const String &disp) {
  if (red.length() > 32) return "El nombre de la red es muy largo (máximo 32).";
  if (clave.length() && (clave.length() < 8 || clave.length() > 63)) return "La clave debe tener de 8 a 63 caracteres.";
  if (red.length() && !api.startsWith("http://")) return "La dirección del API debe ser como http://192.168.1.100:5003";
  if (api.length() > 100) return "La dirección del API es muy larga.";
  if (!disp.length() || disp.length() > 32) return "Pon un nombre de ESP32 de 1 a 32 caracteres.";
  for (size_t i = 0; i < disp.length(); i++)
    if (!isalnum((unsigned char)disp[i]) && disp[i] != '-' && disp[i] != '_') return "El nombre del ESP32 solo puede tener letras, números, - y _.";
  return "";
}

void enviarConfig() {
  servidor.send(200, "application/json", String("{\"red\":") + jsonTexto(cfgRed) + ",\"api\":" + jsonTexto(cfgApi) +
                ",\"dispositivo\":" + jsonTexto(cfgDisp) + ",\"conClave\":" + (cfgClave.length() ? "true" : "false") +
                ",\"prueba\":" + jsonTexto(ultimaPrueba) + "}");  // la clave nunca sale de la placa
}

void guardarConfig() {
  String red = servidor.arg("red"), clave = servidor.arg("clave"), disp = servidor.arg("dispositivo");
  String api = baseApi(servidor.arg("api"));
  red.trim();
  disp.trim();
  if (red.length() && red == cfgRed && !clave.length()) clave = cfgClave;  // vacía = la misma de antes
  String problema = validarConfig(red, clave, api, disp);
  if (problema.length()) {
    servidor.send(400, "text/plain", problema);
    return;
  }
  if (!red.length()) clave = api = "";
  if (!prefs.begin("envio", false)) {
    servidor.send(500, "text/plain", "No pude guardar en la memoria de la placa.");
    return;
  }
  prefs.putString("red", red);
  prefs.putString("clave", clave);
  prefs.putString("api", api);
  prefs.putString("disp", disp);
  prefs.end();
  cfgRed = red;
  cfgClave = clave;
  cfgApi = api;
  cfgDisp = disp;
  ultimaPrueba = "";
  servidor.send(200, "text/plain", red.length() ? "Guardado. Toca «Probar conexión»; el envío empieza al grabar otra noche."
                                                : "Envío en vivo desactivado.");
}

void enviarRedes() {
  int n = WiFi.scanNetworks();  // 2 a 4 s; el ESP32 solo ve redes de 2.4 GHz
  std::vector<String> vistas;
  String j = "[";
  for (int i = 0; i < n; i++) {
    String s = WiFi.SSID(i);
    if (!s.length() || std::find(vistas.begin(), vistas.end(), s) != vistas.end()) continue;
    j += String(vistas.empty() ? "" : ",") + "{\"red\":" + jsonTexto(s) + ",\"senal\":" + String(WiFi.RSSI(i)) +
         ",\"abierta\":" + (WiFi.encryptionType(i) == WIFI_AUTH_OPEN ? "true" : "false") + "}";
    vistas.push_back(s);
  }
  WiFi.scanDelete();
  servidor.send(200, "application/json", j + "]");
}

// Se conecta a la red guardada y pide GET /noches al API. Al conectarse, la red MonitorApnea
// puede cambiar de canal y desconectar al celular un momento: por eso el resultado se guarda.
void probarConfig() {
  if (!cfgRed.length()) {
    servidor.send(400, "text/plain", "Primero guarda una red.");
    return;
  }
  WiFi.begin(cfgRed.c_str(), cfgClave.c_str());
  uint32_t inicio = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - inicio < 15000) delay(200);
  if (WiFi.status() != WL_CONNECTED) {
    ultimaPrueba = "No se pudo conectar a " + cfgRed + ". Revisa el nombre y la clave, y que sea de 2.4 GHz.";
  } else {
    WiFiClient cliente;
    HTTPClient http;
    http.setConnectTimeout(3000);
    http.setTimeout(3000);
    int codigo = http.begin(cliente, cfgApi + "/noches") ? http.GET() : -1;
    http.end();
    ultimaPrueba = codigo == 200 ? "Todo bien: se conectó a " + cfgRed + " y el API respondió."
                                 : "Se conectó a " + cfgRed + ", pero el API no respondió (" + String(codigo) +
                                       "). Revisa la dirección y que el API esté corriendo con el firewall permitido.";
  }
  WiFi.disconnect(false);  // suelta la red de la casa; MonitorApnea sigue encendida
  Serial.println("PRUEBA: " + ultimaPrueba);
  servidor.send(200, "text/plain", ultimaPrueba);
}

// Junta 10 muestras (1 s) y deja el resumen en la cola
void acumular(int32_t v) {
  static int64_t suma = 0;
  static int32_t minimo = 0, maximo = 0;
  static uint32_t muestras = 0, validas = 0;
  if (!cola) return;
  if (v != INVALIDO) {
    if (!validas || v < minimo) minimo = v;
    if (!validas || v > maximo) maximo = v;
    suma += v;
    validas++;
  }
  if (++muestras < 1000 / PERIODO_MS) return;
  if (validas) {  // si el sensor no contestó en todo el segundo no se manda nada
    Lectura l = {millis(), (int32_t)(suma / validas), minimo, maximo};
    if (!uxQueueSpacesAvailable(cola)) {
      Lectura vieja;
      xQueueReceive(cola, &vieja, 0);
    }
    xQueueSend(cola, &l, 0);
  }
  suma = 0;
  muestras = validas = 0;
}

// ---------- WiFi y página ----------

void enviarLista() {
  String j = "{\"total\":" + String(LittleFS.totalBytes()) + ",\"usado\":" + String(LittleFS.usedBytes()) + ",\"noches\":[";
  bool primera = true;
  for (int n : noches()) {
    File f = LittleFS.open(rutaNoche(n), "r");
    uint32_t hora = 0;
    f.seek(4);
    f.read((uint8_t *)&hora, 4);
    j += String(primera ? "" : ",") + "{\"n\":" + n + ",\"bytes\":" + f.size() + ",\"hora\":" + hora + "}";
    primera = false;
    f.close();
  }
  servidor.send(200, "application/json", j + "]}");
}

// El celular le dice la hora al ESP32. Así la noche que acaba de grabar sabe a qué hora empezó.
void ponerHora() {
  uint32_t t = servidor.arg("t").toInt();
  if (t > 1700000000) {
    if (nocheActual) {
      uint32_t inicio = t - (millis() - inicioMs) / 1000;
      File f = LittleFS.open(rutaNoche(nocheActual), "r+");
      uint32_t guardada = 1;
      if (f && f.seek(4) && f.read((uint8_t *)&guardada, 4) == 4 && guardada == 0 && f.seek(4)) f.write((uint8_t *)&inicio, 4);
      f.close();
    }
    timeval tv = {(time_t)t, 0};
    settimeofday(&tv, nullptr);
  }
  servidor.send(200, "text/plain", "ok");
}

int numeroPedido() {
  int n = servidor.arg("n").toInt();
  if (n > 0 && LittleFS.exists(rutaNoche(n))) return n;
  servidor.send(404, "text/plain", "No existe esa noche");
  return 0;
}

void empezarWifi() {
  terminarNoche();
  terminarEnvio();
  modoWifi = true;
  digitalWrite(PIN_LED, HIGH);
  WiFi.mode(WIFI_AP_STA);  // AP para el celular y STA para buscar redes y probar la conexión
  WiFi.softAP(WIFI_NOMBRE, WIFI_CLAVE);
  servidor.on("/", [] { servidor.send_P(200, "text/html", PAGINA); });
  servidor.on("/api/config", HTTP_GET, enviarConfig);
  servidor.on("/api/config", HTTP_POST, guardarConfig);
  servidor.on("/api/redes", HTTP_GET, enviarRedes);
  servidor.on("/api/probar", HTTP_POST, probarConfig);
  servidor.on("/analisis.js", [] { servidor.send_P(200, "application/javascript", ANALISIS_JS); });
  servidor.on("/api/noches", enviarLista);
  servidor.on("/api/hora", ponerHora);
  servidor.on("/noche", HTTP_GET, [] {
    int n = numeroPedido();
    if (!n) return;
    File f = LittleFS.open(rutaNoche(n), "r");
    servidor.sendHeader("Content-Disposition", "attachment; filename=noche" + String(n) + ".bin");
    servidor.streamFile(f, "application/octet-stream");
    f.close();
  });
  servidor.on("/api/borrar", HTTP_POST, [] {
    int n = numeroPedido();
    if (!n) return;
    LittleFS.remove(rutaNoche(n));
    servidor.send(200, "text/plain", "ok");
  });
  servidor.on("/api/grabar", HTTP_POST, [] {
    servidor.send(200, "text/plain", "ok");
    delay(300);
    ESP.restart();
  });
  servidor.begin();
  Serial.printf("WiFi listo: conectate a \"%s\" (clave %s) y abre http://%s\n", WIFI_NOMBRE, WIFI_CLAVE,
                WiFi.softAPIP().toString().c_str());
}

// ---------- principal ----------

bool botonApretado() {
  static bool antes = false;
  static uint32_t cambioMs = 0;
  bool ahora = digitalRead(PIN_BOTON) == LOW;
  if (ahora != antes && millis() - cambioMs > 50) {
    antes = ahora;
    cambioMs = millis();
    return ahora;
  }
  return false;
}

void setup() {
  Serial.begin(115200);
  pinMode(PIN_OUT, INPUT_PULLUP);  // con el cable suelto se queda arriba = "no responde"
  pinMode(PIN_SCK, OUTPUT);
  digitalWrite(PIN_SCK, LOW);
  pinMode(PIN_BOTON, INPUT_PULLUP);
  pinMode(PIN_LED, OUTPUT);
  WiFi.mode(WIFI_OFF);  // el WiFi mete ruido al sensor: solo se prende si hay envío en vivo

  if (!LittleFS.begin(true)) {  // true: si la memoria nunca se usó, la prepara
    Serial.println("ERROR: no pude abrir la memoria");
    error = true;
  } else {
    empezarNoche();
  }
  for (int i = 0; i < 3; i++) {  // 3 parpadeos = ya está grabando; luego se apaga para no molestar
    digitalWrite(PIN_LED, HIGH);
    delay(150);
    digitalWrite(PIN_LED, LOW);
    delay(150);
  }
  cargarConfig();
  empezarEnvio();
}

void loop() {
  if (modoWifi) {
    servidor.handleClient();
    if (botonApretado()) ESP.restart();
    return;
  }
  if (botonApretado()) {
    empezarWifi();
    return;
  }

  if (digitalRead(PIN_OUT) == LOW) {  // el sensor baja OUT cuando tiene un dato listo
    ultimoDato = leerSensor();
    ultimoDatoMs = millis();
  }
  // Una muestra cada 100 ms medidos con el reloj del ESP32, aunque el sensor vaya un poco
  // más rápido o más lento o la memoria tarde en escribir: así la hora de cada evento es exacta.
  while ((int32_t)(millis() - proximaMs) >= 0) {
    int32_t v = millis() - ultimoDatoMs > 500 ? INVALIDO : ultimoDato;
    if (grabando) guardarMuestra(v);
    acumular(v);
    mostrar(v);
    proximaMs += PERIODO_MS;
  }
  // LED parpadeando rápido = algo anda mal (sensor desconectado o memoria llena)
  bool falla = error || millis() - ultimoDatoMs > 5000;
  digitalWrite(PIN_LED, falla && (millis() / 250) % 2);
}
