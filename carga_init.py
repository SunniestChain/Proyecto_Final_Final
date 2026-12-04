"""Carga en el API las noches ya grabadas que están en la carpeta de datos.

Cada archivo .bin (el formato crudo que guarda el ESP32) es una noche. Se juntan las 10
muestras de cada segundo en una lectura, igual que hace el ESP32 al mandar en vivo.
eventos.csv trae las pausas e hipopneas de noche_completa.bin.

Solo usa HTTP (GET y POST, como Postman): nunca abre la base de datos.
Uso, con el API corriendo:  python carga_init.py
"""
import argparse
import csv
import glob
import http.client
import json
import os
import struct
import sys
from datetime import datetime, time, timedelta, timezone
from urllib.parse import urlsplit

CARPETA = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                       "datos", "monitor-apnea", "monitor-apnea", "monitor_apnea", "noche_recuperada")
EVENTOS = {"noche_completa.bin": "eventos.csv"}  # de qué noche son los eventos de cada CSV
DISPOSITIVO = "carga-inicial"
LOTE = 2000          # registros por POST
INVALIDO = -8388608  # el sensor no contestó


def decodificar(ruta):
    """Lee un .bin del ESP32 (mismo formato que decodificar() en monitor_apnea.ino).
    Devuelve (epoch, periodo_ms, muestras); una muestra None es que el sensor no contestó."""
    with open(ruta, "rb") as archivo:
        b = archivo.read()
    if len(b) < 16 or b[:4] != b"APN1":
        raise ValueError(f"{ruta} no es un archivo de noche")
    epoch, periodo = struct.unpack_from("<IH", b, 4)
    muestras, anterior, i = [], 0, 16
    while i + 2 <= len(b):
        d = struct.unpack_from("<h", b, i)[0]
        i += 2
        if d != -32768:  # diferencia con la muestra anterior
            anterior += d
            muestras.append(anterior)
            continue
        if i + 3 > len(b):  # se cortó a media escritura
            break
        v = int.from_bytes(b[i:i + 3], "little", signed=True)  # valor completo
        i += 3
        if v == INVALIDO:
            muestras.append(None)
        else:
            anterior = v
            muestras.append(v)
    return epoch, periodo, muestras


def lecturas_por_segundo(muestras, periodo):
    """[(segundo_final, resumen)] con promedio, mínimo y máximo de cada segundo."""
    por_segundo = max(1, round(1000 / periodo))
    r = []
    for s in range(0, len(muestras), por_segundo):
        v = [m for m in muestras[s:s + por_segundo] if m is not None]
        if v:  # si no contestó en todo el segundo no hay lectura, como en el ESP32
            r.append((s // por_segundo + 1, {"presion": sum(v) // len(v), "presion_min": min(v), "presion_max": max(v)}))
    return r


def leer_eventos(ruta):
    with open(ruta, encoding="utf-8-sig") as archivo:
        return [(float(f["inicio_s"]), {"tipo": f["tipo"], "duracion_s": float(f["duracion_s"]),
                                        "con_movimiento": f["con_movimiento"] == "si"})
                for f in csv.DictReader(archivo)]


class Api:
    def __init__(self, url):
        partes = urlsplit(url)
        self.url = url
        self.conexion = http.client.HTTPConnection(partes.hostname, partes.port or 80, timeout=120)

    def pedir(self, metodo, ruta, cuerpo=None):
        try:
            self.conexion.request(metodo, ruta, None if cuerpo is None else json.dumps(cuerpo),
                                  {"Content-Type": "application/json"})
            respuesta = self.conexion.getresponse()
            texto = respuesta.read().decode()
        except OSError as error:
            sys.exit(f"No pude conectar con el API en {self.url} ({error}). Córrelo primero: python api\\api_apnea.py")
        if respuesta.status not in (200, 201):
            sys.exit(f"El API respondió {respuesta.status} en {metodo} {ruta}: {texto}")
        return json.loads(texto)

    def mandar(self, ruta, filas):
        for i in range(0, len(filas), LOTE):
            self.pedir("POST", ruta, filas[i:i + LOTE])


def main():
    opciones = argparse.ArgumentParser(description="Carga en el API las noches grabadas (.bin)")
    # 127.0.0.1 y no localhost: en Windows, localhost tarda más en cada conexión
    opciones.add_argument("--api", default="http://127.0.0.1:5003")
    opciones.add_argument("--carpeta", default=CARPETA, help="carpeta con los .bin (y eventos.csv)")
    opciones.add_argument("--repetir", action="store_true", help="carga aunque ya estén cargadas")
    args = opciones.parse_args()

    archivos = sorted(glob.glob(os.path.join(args.carpeta, "*.bin")))
    if not archivos:
        sys.exit(f"No hay archivos .bin en {args.carpeta}")

    api = Api(args.api)
    noches = api.pedir("GET", "/noches")
    if any(n["dispositivo"] == DISPOSITIVO for n in noches) and not args.repetir:
        sys.exit(f"Ya hay noches de '{DISPOSITIVO}' en el API. No cargué nada para no duplicar "
                 "(usa --repetir para cargarlas otra vez).")
    siguiente = max([n["id_noche"] for n in noches], default=0) + 1

    # Los .bin sin hora (el ESP32 no la sabía) se acomodan en noches seguidas que
    # empiezan a las 22:00, la última anoche. Si traen hora, se usa la suya.
    anoche = datetime.combine(datetime.now().date() - timedelta(days=1), time(22, 0)).astimezone()
    for k, ruta in enumerate(archivos):
        nombre = os.path.basename(ruta)
        epoch, periodo, muestras = decodificar(ruta)
        if epoch:
            inicio = datetime.fromtimestamp(epoch, timezone.utc)
        else:
            inicio = anoche - timedelta(days=len(archivos) - 1 - k)
        lecturas = lecturas_por_segundo(muestras, periodo)
        eventos = leer_eventos(os.path.join(args.carpeta, EVENTOS[nombre])) \
            if nombre in EVENTOS and os.path.exists(os.path.join(args.carpeta, EVENTOS.get(nombre, ""))) else []

        id_noche = siguiente + k
        for ruta_api, filas in (("/lecturas", lecturas), ("/eventos", eventos)):
            for segundo, datos in filas:
                datos.update(dispositivo=DISPOSITIVO, id_noche=id_noche,
                             timestamp=(inicio + timedelta(seconds=segundo)).isoformat())
            api.mandar(ruta_api, [d for _, d in filas])

        fin = inicio + timedelta(seconds=len(muestras) * periodo / 1000)
        print(f"Noche {id_noche} ({nombre}): {len(lecturas)} lecturas y {len(eventos)} eventos, "
              f"{inicio.astimezone():%Y-%m-%d %H:%M} a {fin.astimezone():%H:%M}")
    print("Listo. Abre http://localhost:5003/ y elige la noche arriba.")


if __name__ == "__main__":
    main()
