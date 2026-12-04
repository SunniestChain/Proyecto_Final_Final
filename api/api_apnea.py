from flask import Flask, jsonify, request, send_from_directory
import sqlite3
import os
from datetime import datetime, timedelta, timezone

app = Flask(__name__)

DB_PATH = os.path.join(os.path.dirname(os.path.abspath(__file__)), "apnea.db")

WEB_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "web")

TIPOS_EVENTO = ("pausa", "hipopnea")

# Si un dispositivo pasa más de este tiempo sin mandar lecturas, lo siguiente es otra noche
HUECO_NOCHE = timedelta(minutes=30)
MAX_LOTE = 5000  # registros por POST cuando se manda una lista


def get_db_connection():
    conn = sqlite3.connect(DB_PATH)
    conn.row_factory = sqlite3.Row
    return conn


def init_db():
    conn = get_db_connection()
    # WAL: la página puede leer mientras el sensor escribe, sin bloquearse
    conn.execute("PRAGMA journal_mode=WAL")
    # Un registro por segundo: resumen de las 10 muestras del sensor de presión
    conn.execute("""
        CREATE TABLE IF NOT EXISTS lecturas (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            dispositivo TEXT NOT NULL,
            presion INTEGER NOT NULL,
            presion_min INTEGER NOT NULL,
            presion_max INTEGER NOT NULL,
            timestamp TEXT NOT NULL,
            id_noche INTEGER NOT NULL
        )
    """)
    # Un registro por cada pausa o hipopnea detectada
    conn.execute("""
        CREATE TABLE IF NOT EXISTS eventos (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            dispositivo TEXT NOT NULL,
            tipo TEXT NOT NULL CHECK (tipo IN ('pausa', 'hipopnea')),
            duracion_s REAL NOT NULL,
            con_movimiento INTEGER NOT NULL DEFAULT 0,
            timestamp TEXT NOT NULL,
            id_noche INTEGER NOT NULL
        )
    """)
    # Bases creadas antes de que existiera id_noche: se agrega la columna
    for tabla in ("lecturas", "eventos"):
        columnas = [c["name"] for c in conn.execute(f"PRAGMA table_info({tabla})")]
        if "id_noche" not in columnas:
            conn.execute(f"ALTER TABLE {tabla} ADD COLUMN id_noche INTEGER NOT NULL DEFAULT 1")
        conn.execute(f"CREATE INDEX IF NOT EXISTS {tabla}_noche ON {tabla} (id_noche)")
        conn.execute(f"CREATE INDEX IF NOT EXISTS {tabla}_fecha ON {tabla} (timestamp)")
    conn.commit()
    conn.close()


# ---------- validación ----------

def es_texto(valor):
    return isinstance(valor, str) and valor.strip() != ""


def es_lectura_sensor(valor):
    # El HX710B entrega números de 24 bits con signo (bool no cuenta como número)
    return type(valor) is int and -8388608 <= valor <= 8388607


def es_duracion(valor):
    return type(valor) in (int, float) and 0 < valor <= 86400


def es_booleano(valor):
    return type(valor) in (bool, int) and valor in (0, 1)


def es_fecha(valor):
    try:
        datetime.fromisoformat(valor)
        return True
    except (TypeError, ValueError):
        return False


def es_id(valor):
    return type(valor) is int and 0 < valor < 2**31


def a_utc(valor):
    """Todas las fechas se guardan en UTC con el mismo formato, así se pueden comparar como texto.
    Una fecha sin zona horaria se toma como UTC."""
    fecha = datetime.fromisoformat(valor)
    if fecha.tzinfo is None:
        fecha = fecha.replace(tzinfo=timezone.utc)
    return fecha.astimezone(timezone.utc).isoformat(timespec="milliseconds")


CAMPOS_LECTURA = {
    "dispositivo": es_texto,
    "presion": es_lectura_sensor,
    "presion_min": es_lectura_sensor,
    "presion_max": es_lectura_sensor,
    "timestamp": es_fecha,
    "id_noche": es_id,
}

CAMPOS_EVENTO = {
    "dispositivo": es_texto,
    "tipo": lambda valor: valor in TIPOS_EVENTO,
    "duracion_s": es_duracion,
    "con_movimiento": es_booleano,
    "timestamp": es_fecha,
    "id_noche": es_id,
}


def validar(cuerpo, campos):
    """Devuelve (datos, None) o (None, mensaje de error)."""
    if not isinstance(cuerpo, dict):
        return None, {"mensaje": "El cuerpo debe ser un objeto JSON"}

    datos = {c: cuerpo[c] for c in campos if cuerpo.get(c) is not None}
    invalidos = [c for c, valor in datos.items() if not campos[c](valor)]
    if invalidos:
        return None, {"mensaje": "Datos inválidos", "campos": invalidos}

    if "timestamp" in datos:
        datos["timestamp"] = a_utc(datos["timestamp"])
    return datos, None


def leer_datos(campos):
    """Devuelve (datos, None) o (None, respuesta de error)."""
    datos, error = validar(request.get_json(silent=True), campos)
    if error:
        return None, (jsonify(error), 400)
    return datos, None


# ---------- operaciones sobre la base de datos ----------
# El nombre de la tabla y de las columnas sale de este archivo, nunca de la petición.

def genero(nombre):
    return "a" if nombre == "Lectura" else "o"


def asignar_noche(conn, dispositivo, timestamp):
    """Sigue la noche de la última lectura del dispositivo si llegó hace menos de HUECO_NOCHE;
    si no, empieza una noche nueva."""
    ultima = conn.execute(
        "SELECT id_noche, timestamp FROM lecturas WHERE dispositivo = ? ORDER BY id DESC LIMIT 1",
        (dispositivo,)
    ).fetchone()
    if ultima and abs(datetime.fromisoformat(timestamp) - datetime.fromisoformat(ultima["timestamp"])) <= HUECO_NOCHE:
        return ultima["id_noche"]
    return conn.execute("""
        SELECT COALESCE(MAX(n), 0) + 1 FROM (
            SELECT MAX(id_noche) AS n FROM lecturas UNION ALL SELECT MAX(id_noche) FROM eventos
        )
    """).fetchone()[0]


def crear(tabla, nombre, campos, obligatorios):
    """POST con un objeto o con una lista de objetos (para mandar muchos registros de una vez)."""
    cuerpo = request.get_json(silent=True)
    es_lista = isinstance(cuerpo, list)
    if es_lista and not 0 < len(cuerpo) <= MAX_LOTE:
        return jsonify({"mensaje": f"La lista debe tener entre 1 y {MAX_LOTE} registros"}), 400

    filas = []
    for i, item in enumerate(cuerpo if es_lista else [cuerpo]):
        datos, error = validar(item, campos)
        if not error:
            faltan = [c for c in obligatorios if c not in datos]
            if faltan:
                error = {"mensaje": "Faltan datos", "campos": faltan}
        if error:
            if es_lista:
                error["registro"] = i
            return jsonify(error), 400
        datos.setdefault("timestamp", ahora())
        filas.append(datos)

    conn = get_db_connection()
    conn.execute("BEGIN IMMEDIATE")  # uno a la vez: dos peticiones no se reparten mal las noches
    ids = []
    for datos in filas:
        if "id_noche" not in datos:
            datos["id_noche"] = asignar_noche(conn, datos["dispositivo"], datos["timestamp"])
        columnas = ", ".join(datos)
        marcas = ", ".join("?" for _ in datos)
        cursor = conn.execute(f"INSERT INTO {tabla} ({columnas}) VALUES ({marcas})", tuple(datos.values()))
        ids.append(cursor.lastrowid)
    conn.commit()
    conn.close()

    if es_lista:
        return jsonify({"mensaje": f"{len(ids)} registros creados con éxito",
                        "primer_id": ids[0], "ultimo_id": ids[-1]}), 201
    return jsonify({"mensaje": f"{nombre} cread{genero(nombre)} con éxito",
                    "id": ids[0], "id_noche": filas[0]["id_noche"]}), 201


def listar(tabla):
    """Filtros opcionales: ?noche=N, ?desde=fecha, ?hasta=fecha y ?limite=N (los N más nuevos)."""
    condiciones, valores = [], []
    noche = request.args.get("noche", type=int)
    if noche is not None:
        condiciones.append("id_noche = ?")
        valores.append(noche)
    for parametro, operador in (("desde", ">="), ("hasta", "<=")):
        valor = request.args.get(parametro)
        if valor is not None:
            if not es_fecha(valor):
                return jsonify({"mensaje": f"Fecha inválida en '{parametro}'"}), 400
            condiciones.append(f"timestamp {operador} ?")
            valores.append(a_utc(valor))

    limite = request.args.get("limite", type=int)
    if limite is None or not 0 < limite <= 1000000:
        limite = -1  # en SQLite, -1 es sin límite
    donde = " WHERE " + " AND ".join(condiciones) if condiciones else ""
    conn = get_db_connection()
    filas = conn.execute(f"SELECT * FROM {tabla}{donde} ORDER BY id DESC LIMIT ?", (*valores, limite)).fetchall()
    conn.close()
    return jsonify([dict(fila) for fila in filas]), 200


def obtener(tabla, nombre, id):
    conn = get_db_connection()
    fila = conn.execute(f"SELECT * FROM {tabla} WHERE id = ?", (id,)).fetchone()
    conn.close()

    if fila is None:
        return jsonify({"mensaje": f"{nombre} no encontrad{genero(nombre)}"}), 404
    return jsonify(dict(fila)), 200


def actualizar(tabla, nombre, campos, id):
    datos, error = leer_datos(campos)
    if error:
        return error
    if not datos:
        return jsonify({"mensaje": "No hay campos para actualizar"}), 400

    cambios = ", ".join(f"{columna} = ?" for columna in datos)
    conn = get_db_connection()
    cursor = conn.execute(
        f"UPDATE {tabla} SET {cambios} WHERE id = ?",
        (*datos.values(), id)
    )
    conn.commit()
    conn.close()

    if cursor.rowcount == 0:
        return jsonify({"mensaje": f"{nombre} no encontrad{genero(nombre)}"}), 404
    return jsonify({"mensaje": f"{nombre} actualizad{genero(nombre)} con éxito"}), 200


def eliminar(tabla, nombre, id):
    conn = get_db_connection()
    cursor = conn.execute(f"DELETE FROM {tabla} WHERE id = ?", (id,))
    conn.commit()
    conn.close()

    if cursor.rowcount == 0:
        return jsonify({"mensaje": f"{nombre} no encontrad{genero(nombre)}"}), 404
    return jsonify({"mensaje": f"{nombre} eliminad{genero(nombre)} con éxito"}), 200


def ahora():
    return datetime.now(timezone.utc).isoformat()


# ---------- página web ----------
# La sirve el mismo API para no tener que abrir permisos entre orígenes (CORS)

@app.route("/", methods=["GET"])
def pagina():
    return send_from_directory(WEB_DIR, "index.html")


# ---------- lecturas del sensor ----------

@app.route("/lecturas", methods=["POST"])
def crear_lectura():
    return crear("lecturas", "Lectura", CAMPOS_LECTURA, ("dispositivo", "presion", "presion_min", "presion_max"))


@app.route("/lecturas", methods=["GET"])
def obtener_lecturas():
    return listar("lecturas")


@app.route("/lecturas/<int:id>", methods=["GET"])
def obtener_lectura(id):
    return obtener("lecturas", "Lectura", id)


@app.route("/lecturas/<int:id>", methods=["PUT"])
def actualizar_lectura(id):
    return actualizar("lecturas", "Lectura", CAMPOS_LECTURA, id)


@app.route("/lecturas/<int:id>", methods=["DELETE"])
def eliminar_lectura(id):
    return eliminar("lecturas", "Lectura", id)


# ---------- eventos (pausas e hipopneas) ----------

@app.route("/eventos", methods=["POST"])
def crear_evento():
    return crear("eventos", "Evento", CAMPOS_EVENTO, ("dispositivo", "tipo", "duracion_s"))


@app.route("/eventos", methods=["GET"])
def obtener_eventos():
    return listar("eventos")


@app.route("/eventos/<int:id>", methods=["GET"])
def obtener_evento(id):
    return obtener("eventos", "Evento", id)


@app.route("/eventos/<int:id>", methods=["PUT"])
def actualizar_evento(id):
    return actualizar("eventos", "Evento", CAMPOS_EVENTO, id)


@app.route("/eventos/<int:id>", methods=["DELETE"])
def eliminar_evento(id):
    return eliminar("eventos", "Evento", id)


# ---------- noches (solo lectura: se arman a partir de id_noche) ----------

@app.route("/noches", methods=["GET"])
def obtener_noches():
    conn = get_db_connection()
    filas = conn.execute("""
        SELECT l.id_noche, MIN(l.dispositivo) AS dispositivo,
               MIN(l.timestamp) AS inicio, MAX(l.timestamp) AS fin, COUNT(*) AS lecturas,
               (SELECT COUNT(*) FROM eventos e WHERE e.id_noche = l.id_noche) AS eventos,
               (SELECT COUNT(*) FROM eventos e WHERE e.id_noche = l.id_noche AND e.tipo = 'pausa') AS pausas
        FROM lecturas l
        GROUP BY l.id_noche
        ORDER BY l.id_noche DESC
    """).fetchall()
    conn.close()
    return jsonify([dict(fila) for fila in filas]), 200


# Se crea la base de datos al arrancar, con "python api_apnea.py" o con "flask run"
init_db()

if __name__ == "__main__":
    # Sin debug=True: con host 0.0.0.0 el depurador quedaría expuesto en la red
    app.run(host="0.0.0.0", port=5003)
