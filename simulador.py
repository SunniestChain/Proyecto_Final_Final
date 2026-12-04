"""Respaldo para la demostración: hace de sensor mandando una noche grabada en tiempo real.

Manda una lectura por segundo con POST /lecturas, igual que el ESP32. Sirve si en la demo
falla el WiFi o la placa. Solo usa HTTP, nunca abre la base de datos.
Uso, con el API corriendo:  python simulador.py --minuto 38
"""
import argparse
import os
import sys
import time
from datetime import datetime, timezone

from carga_init import CARPETA, Api, decodificar, lecturas_por_segundo


def main():
    opciones = argparse.ArgumentParser(description="Simula el sensor con una noche grabada")
    opciones.add_argument("--api", default="http://127.0.0.1:5003")
    opciones.add_argument("--archivo", default=os.path.join(CARPETA, "noche_completa.bin"))
    opciones.add_argument("--minuto", type=float, default=38,
                          help="minuto de la noche desde donde empezar (en el 38 hay pausas)")
    args = opciones.parse_args()

    _, periodo, muestras = decodificar(args.archivo)
    lecturas = [d for s, d in lecturas_por_segundo(muestras, periodo) if s >= args.minuto * 60]
    if not lecturas:
        sys.exit("Ese minuto está después del final de la noche.")

    api = Api(args.api)
    print(f"Mandando {len(lecturas)} lecturas, una por segundo. Ctrl+C para parar.")
    siguiente = time.monotonic()
    try:
        for i, datos in enumerate(lecturas, 1):
            datos.update(dispositivo="simulador", timestamp=datetime.now(timezone.utc).isoformat())
            api.pedir("POST", "/lecturas", datos)
            if i % 60 == 0:
                print(f"  {i // 60} min enviados")
            siguiente += 1
            time.sleep(max(0, siguiente - time.monotonic()))
    except KeyboardInterrupt:
        print("Detenido.")


if __name__ == "__main__":
    main()
