# Monitor de apnea del sueño con almohada de aire (IoT)

Una almohada de aire medio inflada va debajo del colchón, a la altura del pecho. Al respirar, su presión sube y baja. Un sensor de presión conectado a un ESP32 la mide 10 veces por segundo, la guarda toda la noche en la memoria de la placa y manda un resumen por segundo por WiFi a un servicio web (Flask + SQLite). Una página web muestra la señal en vivo, tres indicadores, los datos crudos y las noches guardadas.

> Es un estimado para comparar noches y llevarle datos al médico. **No es un diagnóstico.** La almohada mide el movimiento del pecho, no el aire ni el oxígeno.


## Estructura

| Carpeta o archivo | Qué es |
|---|---|
| `datos/monitor-apnea/monitor-apnea/monitor_apnea/monitor_apnea.ino` | Código del ESP32 (grabación, envío en vivo, página propia y análisis) |
| `datos/monitor-apnea/monitor-apnea/monitor_apnea/prueba_analisis.js` | Pruebas del análisis con 6 noches simuladas (`node prueba_analisis.js` dentro de `monitor_apnea`) |
| `datos/monitor-apnea/monitor-apnea/monitor_apnea/noche_recuperada/` | La primera noche real (10 h) recuperada del ESP32: `noche_completa.bin` (crudo), `senal.csv` (10 datos por segundo, 14 MB), `eventos.csv` (pausas e hipopneas) y `prueba_corta.bin` (13 min de prueba). En los CSV la hora es el tiempo desde que se prendió el ESP32 |
| `api/api_apnea.py` | Servicio web REST con CRUD sobre SQLite |
| `web/index.html` | Aplicación cliente y tablero (la sirve el mismo API) |
| `carga_init.py` | Carga en el API las noches que ya están grabadas en la carpeta de datos |
| `simulador.py` | Respaldo para la demo: hace de sensor con una noche grabada |
| [Presentación](https://claude.ai/artifact/C993nbyE9Ve3nTciRYig56) | 9 diapositivas: problema, decisiones técnicas y resultados (se descarga como PowerPoint o PDF) |

```
ESP32 + sensor ──POST /lecturas (1 por segundo, WiFi)──► API Flask ──► SQLite (apnea.db)
                                                            │
             página web (gráfica, indicadores, datos) ◄─GET─┘
```

El ESP32, `carga_init.py` y `simulador.py` solo usan HTTP (GET y POST). Ninguno abre la base de datos: todas las altas y cambios pasan por el API.

## Cómo correrlo

Requisitos: Python 3.10 o más nuevo y, para la placa, Arduino IDE con el paquete ESP32 (probado con la versión 4.0.0).

1. Instala Flask (una vez):

   ```powershell
   pip install -r requirements.txt
   ```

2. Arranca el API desde esta carpeta. La base `api/apnea.db` se crea sola:

   ```powershell
   python api\api_apnea.py
   ```

3. En otra terminal, carga las noches ya grabadas (tarda unos segundos):

   ```powershell
   python carga_init.py
   ```

4. Abre `http://localhost:5003/`. Arriba a la derecha eliges **En vivo** o una noche guardada.

5. Para recibir datos en vivo del ESP32, sigue [Envío en vivo al API](#envío-en-vivo-al-api) más abajo.

**Simulador**, este comando hace de sensor con la noche grabada, una lectura por segundo:

```powershell
python simulador.py
```

Si Windows pregunta por el firewall al arrancar el API, permite el acceso en redes privadas: el ESP32 tiene que poder llegar a la compu.

## ESP32 y sensor

### Material

- ESP32 (DevKit)
- Sensor de presión MPS20N0040D con chip HX710B
- Almohada inflable, manguera y conector en T con válvula
- Cargador de celular de pared (mejor que pila: muchas pilas se apagan solas si el aparato gasta poco)

### Conexión

| Sensor | ESP32 |
|---|---|
| VCC | 3V3 |
| GND | GND |
| SCK | D19 |
| OUT | D18 |

### Subir el código

1. Abre `datos/monitor-apnea/monitor-apnea/monitor_apnea/monitor_apnea.ino` en Arduino IDE (Archivo → Abrir). Es un solo archivo: grabación, envío, página propia y análisis.
2. Placa: **ESP32 Dev Module**.
3. En Herramientas revisa:
   - **Partition Scheme:** Default 4MB with spiffs
   - **Erase All Flash Before Sketch Upload:** Disabled (si está en Enabled, borra las noches cada vez que subes el código)
4. Súbelo.

### Envío en vivo al API

Mientras graba, el ESP32 manda un resumen por segundo (promedio, mínimo y máximo de la presión) con `POST /lecturas`. La noche se sigue guardando completa en su memoria.

El WiFi de tu casa y la dirección del API se configuran desde la página del propio ESP32 y se guardan en la placa. No hay que editar el código ni volver a subirlo.

1. Arranca el API en la compu (`python api\api_apnea.py`). Si Windows pregunta por el firewall, permite el acceso en redes privadas. Anota la línea `Running on http://...:5003` que **no** dice 127.0.0.1: esa es la dirección del API.
2. Aprieta **BOOT**, conéctate a la red **MonitorApnea** (clave `respira123`) y abre **http://192.168.4.1**.
3. Abre la sección **Envío en vivo a la compu** y toca **Buscar redes**. Elige tu WiFi (2.4 GHz), escribe su clave y la dirección del API, y toca **Guardar**.
4. Toca **Probar conexión**. Debe decir "Todo bien: se conectó a … y el API respondió".
5. Toca **Grabar otra noche**. En el Monitor Serie debe salir `ENVIO: conectado al API (201)`.
6. En la compu abre `http://localhost:5003/` y deja el selector en **En vivo**.

- La clave del WiFi se guarda solo en la placa; la página nunca la vuelve a mostrar. Para cambiar de red, repite los pasos; **Desactivar envío** la borra.
- Sin red configurada no hay envío y el WiFi queda apagado mientras graba.
- Si se cae el WiFi o el API, guarda hasta 10 minutos de lecturas y las manda después. Lo pendiente se pierde si apagas el ESP32 o aprietas BOOT.
- Sin internet no hay hora de reloj: cada lectura queda con la hora en que la recibió el API.
- **Revisa el ruido:** el WiFi puede ensuciar la señal. Graba unos minutos con y sin envío, en la misma postura, y compara las gráficas.

### Uso sin computadora

**En la noche**
1. Conéctalo al cargador de pared, **no a la compu** (la compu lo puede reiniciar y cortar la noche).
2. Parpadea 3 veces: ya está grabando. Luego el LED se apaga para no molestar.
3. Si el LED parpadea rápido, algo anda mal: cable suelto o memoria llena.

**En la mañana**
1. Aprieta el botón **BOOT**.
2. Conéctate a la red WiFi **MonitorApnea** (clave `respira123`).
3. Abre **http://192.168.4.1**. Si el celular dice "sin internet", dile que te quedas conectado o apaga los datos móviles.
4. Ahí ves cada noche: eventos por hora, la gráfica completa y cada pausa de cerca. También puedes bajar los CSV y el archivo crudo (`.bin`), que `carga_init.py --carpeta <carpeta>` puede cargar al API.
5. Para grabar otra noche: botón **Grabar otra noche** o BOOT otra vez.

**Memoria:** caben unas 2 noches. El ESP32 **nunca borra nada solo**: si se llena, deja de grabar y parpadea. Descarga y borra las noches viejas desde su página.

**Para acomodar la almohada:** con el ESP32 conectado a la compu, abre Herramientas → Serial Plotter a 115200. Mete o saca aire hasta que la onda se vea grande. Si dice TOPADO, sácale aire.

### Cómo decide qué es una pausa

- **Pausa (apnea):** la onda baja a menos de 20% de lo normal **y la línea se queda quieta** por 10 s o más.
- **Hipopnea:** la respiración baja 30% o más por 10 s o más, y termina con un respiro grande o un movimiento.
- **Lo normal** se mide con las respiraciones de los 2 minutos anteriores, en la misma postura.
- **No cuenta como pausa:** moverse o voltearse, acomodarse despacio en la almohada, levantarse (más de 2 min sin señal) ni cuando el sensor no responde.
- **Eventos por hora:** se divide solo entre las horas con señal. Como referencia: menos de 5 normal, 5–15 leve, 15–30 moderado, 30 o más severo.

Los ajustes están en `CONFIG`, dentro de `monitor_apnea.ino`. Si los cambias, corre las pruebas (`node prueba_analisis.js`).

### Resultado de la primera noche

- 10 h grabadas, 7.8 h con señal. La persona se levantó cerca de la hora 9.
- Señal muy limpia: la respiración es 50 a 300 veces más grande que el ruido. Unas 12 respiraciones por minuto.
- 10 pausas y 32 hipopneas: **unos 5.4 eventos por hora**. (El tablero muestra 4.2 porque divide entre las 10 h con datos, no solo entre las horas respirando.)

## Servicio web

| Método | Ruta | Qué hace |
|---|---|---|
| POST | `/lecturas` | Crea una lectura, o varias si el cuerpo es una lista (máximo 5000) |
| GET | `/lecturas` | Lista, la más nueva primero. Filtros: `?noche=1`, `?desde=…&hasta=…` (ISO 8601), `?limite=100` |
| GET | `/lecturas/<id>` | Muestra un registro |
| PUT | `/lecturas/<id>` | Actualiza solo los campos enviados |
| DELETE | `/lecturas/<id>` | Elimina un registro |
| — | `/eventos…` | Las mismas cinco rutas para pausas e hipopneas |
| GET | `/noches` | Resumen de cada noche: inicio, fin, número de lecturas y de eventos |
| GET | `/` | La página web |

Errores: 400 con `{"mensaje": …, "campos": […]}` si faltan datos o son inválidos, y 404 si el id no existe. Una fecha sin zona horaria se toma como UTC.

### Ejemplos para Postman (Body → raw → JSON)

`POST http://localhost:5003/lecturas`

```json
{ "dispositivo": "esp32-1", "presion": 4043445, "presion_min": 4041425, "presion_max": 4051877 }
```

`POST http://localhost:5003/eventos`

```json
{ "dispositivo": "esp32-1", "tipo": "pausa", "duracion_s": 13.0, "con_movimiento": false }
```

`PUT http://localhost:5003/eventos/1`

```json
{ "duracion_s": 15.1 }
```

`GET http://localhost:5003/lecturas/1` muestra un registro y `DELETE http://localhost:5003/lecturas/1` lo borra. Desde otro equipo de la misma red, cambia `localhost` por la IP de la compu.

## Modelo de la base de datos

```mermaid
erDiagram
    LECTURAS {
        INTEGER id PK
        TEXT dispositivo
        INTEGER presion
        INTEGER presion_min
        INTEGER presion_max
        TEXT timestamp
        INTEGER id_noche
    }
    EVENTOS {
        INTEGER id PK
        TEXT dispositivo
        TEXT tipo
        REAL duracion_s
        INTEGER con_movimiento
        TEXT timestamp
        INTEGER id_noche
    }
    LECTURAS }o..o{ EVENTOS : "misma id_noche"
```

**lecturas**: una por cada segundo de señal. Las llena el ESP32 automáticamente.

| Columna | Tipo | Descripción |
|---|---|---|
| id | INTEGER, llave primaria | Autoincremental |
| dispositivo | TEXT | Qué placa la mandó (`esp32-1`) |
| presion | INTEGER | Promedio de las 10 muestras del segundo, en cuentas crudas del HX710B (24 bits con signo) |
| presion_min | INTEGER | Mínimo del segundo |
| presion_max | INTEGER | Máximo del segundo |
| timestamp | TEXT | Fecha y hora en ISO 8601, UTC. Si no se manda, la pone el servidor |
| id_noche | INTEGER | Noche a la que pertenece (ver abajo) |

**eventos**: una fila por cada pausa (apnea) o hipopnea.

| Columna | Tipo | Descripción |
|---|---|---|
| id | INTEGER, llave primaria | Autoincremental |
| dispositivo | TEXT | Qué placa o fuente lo registró |
| tipo | TEXT | `pausa` o `hipopnea` (restricción CHECK) |
| duracion_s | REAL | Duración en segundos |
| con_movimiento | INTEGER | 0 o 1: terminó con un movimiento |
| timestamp | TEXT | Inicio del evento, ISO 8601 UTC |
| id_noche | INTEGER | Noche a la que pertenece |

**Cómo se asigna `id_noche`:** si no viene en la petición, el API la calcula. Una lectura sigue la noche de la lectura anterior del mismo dispositivo si llegó menos de 30 minutos después; si no, empieza una noche nueva. `carga_init.py` la manda explícitamente, una por archivo. Las dos tablas tienen índices sobre `id_noche` y `timestamp`, porque la página filtra por esos campos.

Se guarda un resumen por segundo y no las 10 muestras crudas para que la tabla no crezca a 360,000 filas por noche. Las muestras completas siguen en la memoria del ESP32 (archivos `.bin`), de donde se pueden recuperar.

## Tablero e indicadores

**En vivo**, de lo más reciente:
1. **Respiraciones por minuto** del último minuto.
2. **Tamaño de la onda**: amplitud de los últimos 30 s contra los 2 minutos anteriores. Menos de 70% sugiere respiración reducida, y más de 300% indica movimiento.
3. **Tiempo con señal**: porcentaje de segundos recibidos en los últimos 5 minutos. Detecta si el sensor o el WiFi fallan.

**Por noche:** eventos por hora (con el nivel de referencia: menos de 5 normal, 5–15 leve, 15–30 moderado, 30 o más severo), movimientos por hora y horas con datos.

La gráfica permite elegir la ventana (1 min a 1 h) o un rango con inicio y fin, y marca en naranja los posibles movimientos y en rojo las pausas e hipopneas.

## Limitaciones conocidas

- El ESP32 todavía no manda pausas ni hipopneas a `/eventos`, porque ese análisis lo hace la página propia del ESP32 en la mañana. Los eventos de la noche grabada vienen de ese análisis, cargados con `carga_init.py`.
- Los indicadores en vivo y la detección de movimiento usan 1 dato por segundo, así que son aproximados. En la noche real, el 95% de lo marcado como movimiento coincide con el análisis completo, pero se detecta cerca de la mitad.
- La detección no está validada contra un estudio de sueño ni contra el CPAP. Falta comparar varias noches con los datos del CPAP (tarjeta SD, se lee con OSCAR).
- No se ha probado con un gato en la cama ni con dos personas.

