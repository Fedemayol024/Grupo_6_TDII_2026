#!/usr/bin/env python3
"""
Datalogger STM32 - aplicacion de PC (Fase H).

Lee por Bluetooth (puerto serie del HC-05) las lineas CSV que manda el datalogger, las muestra en vivo en
una pagina local (http://127.0.0.1:8765), permite enviar comandos (consigna, ventilador, hora) y guarda
una copia en la carpeta "registros/". Tambien abre el archivo DATOS.CSV de la tarjeta SD para verlo.

Uso:
    pip install pyserial
    python datalogger_app.py --port COM5 --baud 115200     (Windows)
    python datalogger_app.py --port /dev/rfcomm0           (Linux)
    python datalogger_app.py --sim                         (demostracion sin hardware)

Protocolo (ver App/Inc/task_bt.h en el firmware):
    datos   : lineas CSV de 16 campos que empiezan con un digito
    comandos: PING | GET | SP=<grados> | FAN=AUTO | FAN=<0..100> | TIME=aaaa-mm-dd hh:mm:ss
    reply   : lineas que empiezan con OK o ERR

Seguridad: el servidor escucha solo en 127.0.0.1, exige una cabecera propia en los POST y valida cada
comando con una lista cerrada; ninguna pagina externa puede mandar ordenes al datalogger.
"""
import argparse
import csv
import io
import json
import math
import os
import random
import re
import sys
import threading
import time
import webbrowser
from collections import deque
from datetime import datetime, timedelta
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

HERE = os.path.dirname(os.path.abspath(__file__))

COLUMNS = ["idx", "fecha_hora", "hora_valida", "ticks_ms", "t_ds18b20", "t_htu21", "t_bmp180", "humedad",
           "presion_hpa", "lux", "ruido_db", "valid_mask", "t_control", "fuente", "consigna", "duty_fan"]
HEADER_LINE = ",".join(COLUMNS)

CMD_RE = re.compile(r"^(PING|GET|SP=\d{1,2}(\.\d)?|FAN=(AUTO|\d{1,3})|TIME=\d{4}-\d{2}-\d{2} \d{2}:\d{2}:\d{2})$")
PING_EVERY_S = 3.0          # mantiene vivo el enlace si el firmware no tiene el pin STATE
RX_SILENCE_S = 10                 # sin recibir nada durante tanto tiempo -> cerrar y reabrir el puerto
MAX_HISTORY = 7200          # muestras en memoria (2 h a 1 s)
FIRST_LOAD = 1800           # muestras que recibe la pagina al abrirse


# --------------------------------------------------------------------------------------------------
# Lineas del firmware
# --------------------------------------------------------------------------------------------------
def _num(s):
    s = s.strip()
    if s == "":
        return None
    try:
        return float(s)
    except ValueError:
        return None


def parse_record(line):
    """Devuelve la lista de 16 campos (str) si la linea es un registro valido, o None."""
    parts = [p.strip() for p in line.strip().split(",")]
    if len(parts) != len(COLUMNS) or not parts[0].isdigit():
        return None
    return parts


def compact(seq, pc_ms, f):
    """Registro para la pagina: solo lo que se grafica."""
    try:
        mask = int(f[11], 16)
    except ValueError:
        mask = 0
    return {"seq": seq, "x": pc_ms, "idx": int(f[0]), "ts": f[1], "hv": f[2] == "1",
            "ds": _num(f[4]), "htu": _num(f[5]), "bmp": _num(f[6]), "hum": _num(f[7]),
            "pres": _num(f[8]), "lux": _num(f[9]), "db": _num(f[10]), "mask": mask,
            "tc": _num(f[12]), "src": f[13], "sp": _num(f[14]), "fan": _num(f[15])}


# --------------------------------------------------------------------------------------------------
# Enlace serie (hilo)
# --------------------------------------------------------------------------------------------------
class Link(threading.Thread):
    def __init__(self, log_dir, log_enabled=True):
        super().__init__(daemon=True)
        self.lock = threading.Lock()
        self.ser = None
        self.port = ""
        self.baud = 115200
        self.want = False            # el usuario quiere estar conectado
        self.error = ""
        self.history = deque(maxlen=MAX_HISTORY)   # (seq, pc_ms, campos)
        self.replies = deque(maxlen=60)
        self.seq = 0
        self.rid = 0
        self.rx_lines = 0
        self.rx_other = 0
        self.last_rx = 0.0
        self._buf = bytearray()
        self._last_ping = 0.0
        self._retry_at = 0.0
        self._opened_at = 0.0
        self.log_dir = log_dir
        self.log_enabled = log_enabled
        self.log_file = None
        self.log_path = ""
        self.stop = False

    # ---- control ----
    def connect(self, port, baud):
        with self.lock:
            self._close_locked()
            self.port, self.baud, self.want, self.error = port, int(baud), True, ""
            self._retry_at = 0.0

    def disconnect(self):
        with self.lock:
            self.want = False
            self._close_locked()

    def _close_locked(self):
        if self.ser is not None:
            try:
                self.ser.close()
            except Exception:
                pass
        self.ser = None
        self._buf.clear()

    def send(self, cmd):
        with self.lock:
            if self.ser is None:
                return False
            try:
                self.ser.write((cmd + "\r\n").encode("ascii"))
                return True
            except Exception as e:
                if e.__class__.__name__ == "SerialTimeoutException":
                    self.error = ("Write timeout: el puerto abrio pero el modulo no esta enlazado "
                                  "(revisar que sea el COM saliente, que el HC-05 este encendido y libre). Reintentando...")
                else:
                    self.error = "Error al enviar: %s" % e
                self._close_locked()                # se cierra para soltar el enlace BT colgado
                self._retry_at = time.time() + 3.0  # y el hilo reabre
                return False

    @property
    def connected(self):
        return self.ser is not None

    # ---- hilo ----
    def _open(self):
        if self.port.upper() == "SIM":
            ser = SimSerial(SIM_SPEED)
        else:
            try:
                import serial
            except ImportError:
                self.error = "Falta pyserial: pip install pyserial"
                self.want = False
                return
            ser = serial.Serial(self.port, self.baud, timeout=0.2, write_timeout=5.0)
        with self.lock:
            self.ser = ser
            self.error = ""
            self._last_ping = 0.0
            self._opened_at = time.time()
        self.send("GET")

    def run(self):
        while not self.stop:
            if self.want and self.ser is None and time.time() >= self._retry_at:
                try:
                    self._open()
                except Exception as e:
                    self.error = "No se pudo abrir %s: %s" % (self.port, e)
                    self._retry_at = time.time() + 2.0
            if self.ser is None:
                time.sleep(0.2)
                continue
            try:
                data = self.ser.read(max(1, getattr(self.ser, "in_waiting", 0)))
            except Exception as e:
                with self.lock:
                    self.error = "Enlace perdido: %s" % e
                    self._close_locked()
                self._retry_at = time.time() + 2.0
                continue
            if data:
                self._feed(data)
            now = time.time()
            # Un COM Bluetooth no da error al perder el modulo: si no llega nada, se reabre.
            if now - max(self.last_rx, self._opened_at) > RX_SILENCE_S and self.port.upper() != "SIM":
                with self.lock:
                    self.error = "Sin datos hace %d s: reabriendo el puerto" % RX_SILENCE_S
                    self._close_locked()
                self._retry_at = now + 1.0
                continue
            if now - self._last_ping >= PING_EVERY_S:
                self._last_ping = now
                self.send("PING")

    def _feed(self, data):
        self._buf.extend(data.replace(b"\r", b"\n"))
        if len(self._buf) > 4096:                       # basura sin saltos de linea
            self._buf.clear()
        while b"\n" in self._buf:
            raw, _, rest = self._buf.partition(b"\n")
            self._buf = bytearray(rest)
            line = raw.decode("ascii", errors="replace").strip()
            if line:
                self._line(line)

    def _line(self, line):
        self.last_rx = time.time()
        if line[0].isdigit():
            f = parse_record(line)
            if f is None:
                self.rx_other += 1
                return
            self.rx_lines += 1
            self.seq += 1
            self.history.append((self.seq, int(self.last_rx * 1000), f))
            self._log(line)
        elif line.startswith("OK") or line.startswith("ERR"):
            if line == "OK PONG":
                return
            self.rid += 1
            self.replies.append({"id": self.rid, "t": int(self.last_rx * 1000), "text": line})
        elif line.startswith("idx,"):
            pass
        else:
            self.rx_other += 1

    def _log(self, line):
        if not self.log_enabled:
            return
        try:
            if self.log_file is None:
                os.makedirs(self.log_dir, exist_ok=True)
                self.log_path = os.path.join(self.log_dir, "datos_pc_%s.csv" % datetime.now().strftime("%Y%m%d_%H%M%S"))
                self.log_file = open(self.log_path, "w", encoding="utf-8", newline="")
                self.log_file.write(HEADER_LINE + ",pc_hora\r\n")
            self.log_file.write("%s,%s\r\n" % (line, datetime.now().strftime("%Y-%m-%d %H:%M:%S")))
            self.log_file.flush()
        except OSError as e:
            self.error = "No se puede escribir el registro: %s" % e
            self.log_enabled = False

    # ---- lectura para la pagina ----
    def state(self, since):
        hist = [compact(s, ms, f) for (s, ms, f) in list(self.history) if s > since]
        if since == 0:
            hist = hist[-FIRST_LOAD:]
        return {"connected": self.connected, "port": self.port, "baud": self.baud, "error": self.error,
                "seq": self.seq, "hist": hist, "replies": list(self.replies)[-20:],
                "rx_lines": self.rx_lines, "rx_other": self.rx_other, "last_rx_ms": int(self.last_rx * 1000),
                "log": os.path.basename(self.log_path), "now_ms": int(time.time() * 1000)}

    def export_csv(self):
        out = io.StringIO()
        w = csv.writer(out, lineterminator="\r\n")
        w.writerow(COLUMNS + ["pc_hora"])
        for (_s, ms, f) in list(self.history):
            w.writerow(f + [datetime.fromtimestamp(ms / 1000).strftime("%Y-%m-%d %H:%M:%S")])
        return out.getvalue()


# --------------------------------------------------------------------------------------------------
# Simulador del firmware (demostracion y pruebas sin hardware). Habla el mismo protocolo.
# --------------------------------------------------------------------------------------------------
SIM_SPEED = 1.0


class SimSerial:
    """Imita lo minimo de pyserial.Serial: read(), in_waiting, write(), close()."""

    def __init__(self, speed=1.0):
        self.speed = max(0.1, float(speed))
        self.out = bytearray()
        self.t_last = time.time()
        self.acc = 0.0
        self.idx = 0
        self.ticks = 0
        self.temp = 24.0
        self.liquid = 23.3
        self.sp = 35.0
        self.auto = True
        self.duty = 0.0
        self.fan_on = False
        self.rtc_offset = timedelta(hours=-17.5)       # RTC atrasada: sirve para probar "Poner hora"
        self.noise = 54.0
        self.open = True

    @property
    def in_waiting(self):
        self._pump()
        return len(self.out)

    def _now_text(self):
        return (datetime.now() + self.rtc_offset).strftime("%Y-%m-%d %H:%M:%S")

    def _control(self):
        tc = self.temp
        if self.auto:
            if tc >= self.sp:
                self.fan_on = True
            elif tc <= self.sp - 1.0:
                self.fan_on = False
            if self.fan_on:
                x = min(1.0, max(0.0, (tc - self.sp) / 10.0))
                self.duty = round(20 + 80 * x, 0)
            else:
                self.duty = 0.0

    def _step(self):
        self._control()
        eq = 46.0 - 0.28 * self.duty                    # temperatura de equilibrio segun el ventilador
        self.temp += (eq - self.temp) * 0.03 + random.uniform(-0.03, 0.03)
        self.liquid += (self.temp - 0.8 - self.liquid) * 0.01
        self.noise += (random.uniform(50, 56) - self.noise) * 0.4
        if random.random() < 0.06:
            self.noise = random.uniform(66, 78)
        self.idx += 1
        self.ticks += 1000
        hum = max(15.0, min(90.0, 61.0 - (self.temp - 24.0) * 1.6 + random.uniform(-0.2, 0.2)))
        pres = 970.5 + 0.8 * math.sin(self.idx / 90.0)
        lux = 51 + 40 * max(0.0, math.sin(self.idx / 60.0))
        line = "%d,%s,1,%d,%.1f,%.1f,%.1f,%.1f,%.1f,%.0f,%.1f,0x3F,%.1f,HTU21,%.1f,%.0f\r\n" % (
            self.idx, self._now_text(), self.ticks, self.liquid, self.temp, self.temp + 0.6, hum, pres, lux,
            self.noise, self.temp, self.sp, self.duty)
        self.out.extend(line.encode())

    def _pump(self):
        now = time.time()
        self.acc += (now - self.t_last) * self.speed
        self.t_last = now
        while self.acc >= 1.0:
            self.acc -= 1.0
            self._step()

    def read(self, n=1):
        t_end = time.time() + 0.1
        while time.time() < t_end:
            self._pump()
            if self.out:
                break
            time.sleep(0.01)
        k = min(len(self.out), max(1, n))
        data = bytes(self.out[:k])
        del self.out[:k]
        return data

    def write(self, data):
        for raw in data.replace(b"\r", b"\n").split(b"\n"):
            cmd = raw.decode("ascii", errors="replace").strip()
            if cmd:
                self._cmd(cmd)

    def _reply(self, ok, msg=""):
        self.out.extend((("OK" if ok else "ERR") + ((" " + msg) if msg else "") + "\r\n").encode())

    def _cmd(self, cmd):
        up = cmd.upper()
        if up.startswith("PING"):
            self._reply(True, "PONG")
        elif up.startswith("GET"):
            self._reply(True, "%s tc=%.1f fuente=HTU21 sp=%.0f fan=%.0f modo=%s ruido=%.0f" % (
                self._now_text(), self.temp, self.sp, self.duty, "auto" if self.auto else "manual", self.noise))
        elif up.startswith("SP="):
            try:
                v = float(cmd[3:])
                self.sp = min(60.0, max(25.0, v))
                self._reply(True, "SP=%d" % round(self.sp))
            except ValueError:
                self._reply(False, "SP=<grados>")
        elif up.startswith("FAN="):
            a = cmd[4:]
            if a.upper().startswith("AUTO"):
                self.auto = True
                self._reply(True, "FAN=AUTO")
            elif a.isdigit() and 0 <= int(a) <= 100:
                self.auto, self.duty = False, float(int(a))
                self._reply(True, "FAN=%d" % int(a))
            else:
                self._reply(False, "FAN=AUTO|0..100")
        elif up.startswith("TIME="):
            try:
                t = datetime.strptime(cmd[5:], "%Y-%m-%d %H:%M:%S")
                self.rtc_offset = t - datetime.now()
                self._reply(True, "TIME")
            except ValueError:
                self._reply(False, "TIME=aaaa-mm-dd hh:mm:ss")
        else:
            self._reply(False, "comando: PING GET SP= FAN= TIME=")

    def close(self):
        self.open = False


# --------------------------------------------------------------------------------------------------
# Servidor HTTP local
# --------------------------------------------------------------------------------------------------
LINK = None
ALLOWED_HOSTS = ("127.0.0.1", "localhost")


def list_ports():
    ports = []
    try:
        from serial.tools import list_ports as lp
        ports = [p.device for p in lp.comports()]
    except Exception:
        pass
    return ports + ["SIM"]


class Handler(BaseHTTPRequestHandler):
    server_version = "DataloggerApp/1.0"

    def log_message(self, fmt, *args):      # silencio: la consola es del usuario
        pass

    def _host_ok(self):
        host = (self.headers.get("Host") or "").split(":")[0]
        return host in ALLOWED_HOSTS

    def _send(self, code, body, ctype="application/json; charset=utf-8", extra=None):
        data = body if isinstance(body, bytes) else body.encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        for k, v in (extra or {}).items():
            self.send_header(k, v)
        self.end_headers()
        self.wfile.write(data)

    def _json(self, obj, code=200):
        self._send(code, json.dumps(obj, separators=(",", ":")))

    def do_GET(self):
        if not self._host_ok():
            return self._send(403, "host no permitido", "text/plain")
        u = urlparse(self.path)
        if u.path in ("/", "/index.html"):
            with open(os.path.join(HERE, "index.html"), "rb") as fh:
                return self._send(200, fh.read(), "text/html; charset=utf-8")
        if u.path == "/api/state":
            try:
                since = int(parse_qs(u.query).get("since", ["0"])[0])
            except ValueError:
                since = 0
            return self._json(LINK.state(since))
        if u.path == "/api/ports":
            return self._json({"ports": list_ports(), "port": LINK.port, "baud": LINK.baud})
        if u.path == "/api/export.csv":
            name = "datalogger_%s.csv" % datetime.now().strftime("%Y%m%d_%H%M%S")
            return self._send(200, LINK.export_csv(), "text/csv; charset=utf-8",
                              {"Content-Disposition": 'attachment; filename="%s"' % name})
        return self._send(404, "no existe", "text/plain")

    def do_POST(self):
        if not self._host_ok():
            return self._send(403, "host no permitido", "text/plain")
        if self.headers.get("X-Requested-With") != "datalogger":
            return self._send(403, "falta la cabecera de la aplicacion", "text/plain")
        try:
            n = int(self.headers.get("Content-Length") or 0)
            body = json.loads(self.rfile.read(min(n, 4096)) or b"{}")
        except (ValueError, json.JSONDecodeError):
            return self._json({"ok": False, "error": "JSON invalido"}, 400)

        path = urlparse(self.path).path
        if path == "/api/connect":
            port = str(body.get("port", "")).strip()
            if port not in list_ports():
                return self._json({"ok": False, "error": "puerto desconocido"}, 400)
            try:
                baud = int(body.get("baud", 115200))
            except (TypeError, ValueError):
                baud = 115200
            if baud not in (9600, 19200, 38400, 57600, 115200):
                return self._json({"ok": False, "error": "velocidad no permitida"}, 400)
            LINK.connect(port, baud)
            return self._json({"ok": True})
        if path == "/api/disconnect":
            LINK.disconnect()
            return self._json({"ok": True})
        if path == "/api/cmd":
            cmd = str(body.get("cmd", "")).strip()
            if not CMD_RE.match(cmd):
                return self._json({"ok": False, "error": "comando no permitido"}, 400)
            if cmd.startswith("FAN=") and cmd[4:].isdigit() and int(cmd[4:]) > 100:
                return self._json({"ok": False, "error": "FAN=0..100"}, 400)
            return self._json({"ok": LINK.send(cmd)})
        if path == "/api/synctime":
            cmd = "TIME=" + datetime.now().strftime("%Y-%m-%d %H:%M:%S")
            return self._json({"ok": LINK.send(cmd), "cmd": cmd})
        return self._send(404, "no existe", "text/plain")


def main():
    global LINK, SIM_SPEED
    ap = argparse.ArgumentParser(description="Datalogger STM32 - aplicacion de PC")
    ap.add_argument("--port", default="", help="puerto serie del HC-05 (COM5, /dev/rfcomm0) o SIM")
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--http", type=int, default=8765, help="puerto de la pagina local")
    ap.add_argument("--sim", action="store_true", help="demostracion con un datalogger simulado")
    ap.add_argument("--sim-speed", type=float, default=1.0, help=argparse.SUPPRESS)
    ap.add_argument("--no-browser", action="store_true")
    ap.add_argument("--no-log", action="store_true", help="no guardar copia en registros/")
    a = ap.parse_args()

    SIM_SPEED = a.sim_speed
    LINK = Link(os.path.join(HERE, "registros"), not a.no_log)
    LINK.start()
    if a.sim:
        LINK.connect("SIM", a.baud)
    elif a.port:
        LINK.connect(a.port, a.baud)

    ThreadingHTTPServer.daemon_threads = True      # las conexiones del navegador no impiden salir
    try:
        srv = ThreadingHTTPServer(("127.0.0.1", a.http), Handler)
    except OSError as e:
        print("\nNo se pudo abrir la pagina en el puerto %d (%s)." % (a.http, e))
        print("Casi seguro hay otra copia de la app corriendo (y ocupando el COM).")
        print("Windows: taskkill /F /IM python.exe     Linux/Mac: pkill -f datalogger_app")
        os._exit(1)
    url = "http://127.0.0.1:%d/" % a.http
    print("Datalogger STM32 - pagina en %s  (Ctrl+C para salir)" % url)
    if not a.no_browser:
        threading.Timer(0.6, lambda: webbrowser.open(url)).start()
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        print("Cerrando...")
        LINK.stop = True
        def _cerrar():                              # cerrar un COM Bluetooth puede colgarse en Windows
            try:
                LINK.disconnect()
                if LINK.log_file:
                    LINK.log_file.close()
            except Exception:
                pass
        t = threading.Thread(target=_cerrar, daemon=True)
        t.start()
        t.join(2.0)
        os._exit(0)                                 # salida inmediata, sin esperar hilos


if __name__ == "__main__":
    main()