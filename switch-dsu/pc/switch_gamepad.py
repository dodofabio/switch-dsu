# Switch GamePad v2 - programme compagnon pour Windows.
#
# - Trouve la Switch tout seul sur le reseau (ou utilise l'IP donnee en argument).
# - Capture l'ecran du GamePad ou l'ecran TV de Cemu et l'envoie en H.264 (ou JPEG).
# - Envoie le son du GamePad (capture sur le cable audio virtuel VB-Cable).
# - Transmet les vibrations : une manette Xbox virtuelle (ViGEmBus) recoit les vibrations de Cemu.
# - Transforme le tactile de la Switch en clics dans la fenetre du GamePad.
# - Reste dans la barre des taches, et peut se lancer avec Windows.
#
# Installation (version Python) :
#   pip install av numpy pillow sounddevice pystray vgamepad
# Utilisation :
#   python switch_gamepad.py               (cherche la Switch, icone dans la barre des taches)
#   python switch_gamepad.py 192.168.1.15  (IP de la Switch donnee a la main)
#   python switch_gamepad.py --console     (sans icone, messages dans la console)

import argparse
import ctypes
import ctypes.wintypes as wt
import io
import json
import logging
import os
import queue
import socket
import struct
import sys
import threading
import time
from fractions import Fraction

import numpy as np
from PIL import Image, ImageDraw

APP_NAME = "Switch GamePad"
APP_VERSION = "2.0.0"

# --- Protocole : memes valeurs que source/protocol.h ---
PROTOCOL_VERSION = 2
STREAM_PORT = 26761
DISCOVERY_PORT = 26762
DISCOVERY_MAGIC = b"SWGP"

PKT_HELLO = 0x01
PKT_VIDEO_JPEG = 0x10
PKT_VIDEO_H264 = 0x11
PKT_AUDIO_PCM = 0x20
PKT_RUMBLE = 0x30
PKT_PING = 0x40
PKT_STATUS = 0x41
PKT_TOUCH = 0x50
PKT_VIEW = 0x51
PKT_SETTINGS = 0x52
PKT_KEYFRAME = 0x53
PKT_PONG = 0x54

CODEC_H264 = 0
CODEC_JPEG = 1
FEATURE_OFF = 0
FEATURE_ON = 1
FEATURE_MISSING = 2
VIEW_GAMEPAD = 0
VIEW_TV = 1
VIEW_NAMES = {VIEW_GAMEPAD: "GamePad", VIEW_TV: "TV"}

SCREEN_W, SCREEN_H = 1280, 720
HEADER = struct.Struct("<B3xI")		# type, 3 octets libres, longueur

AUDIO_RATE = 48000
AUDIO_BLOCK = 480			# 10 ms de son par message

# --- Dossier de l'application (reglages et journal) ---
APP_DIR = os.path.join(os.environ.get("APPDATA", os.path.expanduser("~")), "SwitchGamePad")
os.makedirs(APP_DIR, exist_ok=True)
CONFIG_PATH = os.path.join(APP_DIR, "config.json")
LOG_PATH = os.path.join(APP_DIR, "compagnon.log")

log = logging.getLogger("switch_gamepad")


def setup_logging(console):
	log.setLevel(logging.INFO)
	fmt = logging.Formatter("%(asctime)s  %(message)s", "%H:%M:%S")
	fh = logging.FileHandler(LOG_PATH, encoding="utf-8", mode="w")
	fh.setFormatter(fmt)
	log.addHandler(fh)
	if console and sys.stdout:
		sh = logging.StreamHandler(sys.stdout)
		sh.setFormatter(fmt)
		log.addHandler(sh)


def load_config():
	"""Reglages du PC (modifiables a la main dans config.json)."""
	config = {
		"switch_ip": "",		# vide = recherche automatique
		"audio_device": "CABLE Output",	# debut du nom du peripherique d'enregistrement a capturer
		"video_encoder": "auto",	# auto, h264_nvenc, h264_amf, h264_qsv, libx264, h264_mf
	}
	try:
		with open(CONFIG_PATH, encoding="utf-8") as f:
			config.update(json.load(f))
	except (OSError, ValueError):
		pass
	try:
		with open(CONFIG_PATH, "w", encoding="utf-8") as f:
			json.dump(config, f, indent=2, ensure_ascii=False)
	except OSError:
		pass
	return config


# ======================================================================
# Fenetres de Cemu : recherche et capture (API Windows)
# ======================================================================

user32 = ctypes.windll.user32
gdi32 = ctypes.windll.gdi32
kernel32 = ctypes.windll.kernel32

# Coordonnees en vrais pixels, meme avec la mise a l'echelle de Windows (125 %, 150 %...).
try:
	ctypes.windll.shcore.SetProcessDpiAwareness(2)
except Exception:
	user32.SetProcessDPIAware()

# Les handles Windows font 64 bits : sans ces declarations, ctypes les couperait en 32 bits.
user32.GetDC.restype = wt.HDC
user32.GetDC.argtypes = [wt.HWND]
user32.ReleaseDC.argtypes = [wt.HWND, wt.HDC]
user32.PrintWindow.argtypes = [wt.HWND, wt.HDC, wt.UINT]
user32.IsWindow.argtypes = [wt.HWND]
gdi32.CreateCompatibleDC.restype = wt.HDC
gdi32.CreateCompatibleDC.argtypes = [wt.HDC]
gdi32.CreateCompatibleBitmap.restype = wt.HBITMAP
gdi32.CreateCompatibleBitmap.argtypes = [wt.HDC, ctypes.c_int, ctypes.c_int]
gdi32.SelectObject.restype = wt.HGDIOBJ
gdi32.SelectObject.argtypes = [wt.HDC, wt.HGDIOBJ]
gdi32.DeleteObject.argtypes = [wt.HGDIOBJ]
gdi32.DeleteDC.argtypes = [wt.HDC]
gdi32.GetDIBits.argtypes = [wt.HDC, wt.HBITMAP, wt.UINT, wt.UINT, ctypes.c_void_p, ctypes.c_void_p, wt.UINT]
kernel32.OpenProcess.restype = wt.HANDLE
kernel32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
kernel32.QueryFullProcessImageNameW.argtypes = [wt.HANDLE, wt.DWORD, wt.LPWSTR, ctypes.POINTER(wt.DWORD)]
kernel32.CloseHandle.argtypes = [wt.HANDLE]

PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
PW_CLIENTONLY = 0x1
PW_RENDERFULLCONTENT = 0x2	# capture aussi les fenetres dessinees par la carte graphique
MOUSEEVENTF_LEFTDOWN = 0x0002
MOUSEEVENTF_LEFTUP = 0x0004


class BITMAPINFOHEADER(ctypes.Structure):
	_fields_ = [
		("biSize", wt.DWORD), ("biWidth", wt.LONG), ("biHeight", wt.LONG),
		("biPlanes", wt.WORD), ("biBitCount", wt.WORD), ("biCompression", wt.DWORD),
		("biSizeImage", wt.DWORD), ("biXPelsPerMeter", wt.LONG), ("biYPelsPerMeter", wt.LONG),
		("biClrUsed", wt.DWORD), ("biClrImportant", wt.DWORD),
	]


def window_title(hwnd):
	length = user32.GetWindowTextLengthW(hwnd)
	buf = ctypes.create_unicode_buffer(length + 1)
	user32.GetWindowTextW(hwnd, buf, length + 1)
	return buf.value


def process_name(hwnd):
	"""Nom de l'executable qui possede la fenetre (ex. 'cemu.exe'), en minuscules."""
	pid = wt.DWORD()
	user32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
	handle = kernel32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, pid.value)
	if not handle:
		return ""
	size = wt.DWORD(1024)
	buf = ctypes.create_unicode_buffer(size.value)
	ok = kernel32.QueryFullProcessImageNameW(handle, 0, buf, ctypes.byref(size))
	kernel32.CloseHandle(handle)
	return buf.value.rsplit("\\", 1)[-1].lower() if ok else ""


def cemu_windows():
	"""Liste (handle, titre, visible) des fenetres qui appartiennent a Cemu."""
	found = []

	@ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
	def callback(hwnd, lparam):
		if process_name(hwnd).startswith("cemu"):
			found.append((hwnd, window_title(hwnd), bool(user32.IsWindowVisible(hwnd))))
		return True

	user32.EnumWindows(callback, 0)
	return found


def client_size(hwnd):
	rect = wt.RECT()
	user32.GetClientRect(hwnd, ctypes.byref(rect))
	return rect.right - rect.left, rect.bottom - rect.top


def find_gamepad_window():
	"""Fenetre 'Vue du GamePad' de Cemu (le titre peut changer : on cherche 'gamepad')."""
	for hwnd, title, visible in cemu_windows():
		if visible and "gamepad" in title.lower():
			return hwnd
	return None


def find_tv_window():
	"""Fenetre principale de Cemu (ecran TV) : titre commencant par 'Cemu', la plus grande."""
	best, best_area = None, 0
	for hwnd, title, visible in cemu_windows():
		low = title.lower()
		if not visible or "gamepad" in low or not low.startswith("cemu"):
			continue
		w, h = client_size(hwnd)
		if w * h > best_area:
			best, best_area = hwnd, w * h
	return best


FINDERS = {VIEW_GAMEPAD: find_gamepad_window, VIEW_TV: find_tv_window}


def client_rect_on_screen(hwnd):
	"""Zone d'affichage de la fenetre (sans bordure ni barre de titre), en coordonnees ecran."""
	w, h = client_size(hwnd)
	origin = wt.POINT(0, 0)
	user32.ClientToScreen(hwnd, ctypes.byref(origin))
	return origin.x, origin.y, w, h


class WindowCapture:
	"""Capture le contenu d'une fenetre avec PrintWindow, meme si elle est cachee par une autre."""

	def __init__(self):
		self.size = (0, 0)
		self.screen_dc = None
		self.mem_dc = None
		self.bitmap = None
		self.old = None
		self.buffer = None

	def _release(self):
		if self.mem_dc:
			gdi32.SelectObject(self.mem_dc, self.old)
			gdi32.DeleteObject(self.bitmap)
			gdi32.DeleteDC(self.mem_dc)
			user32.ReleaseDC(None, self.screen_dc)
		self.mem_dc = None

	def _prepare(self, width, height):
		if (width, height) == self.size and self.mem_dc:
			return
		self._release()
		self.screen_dc = user32.GetDC(None)
		self.mem_dc = gdi32.CreateCompatibleDC(self.screen_dc)
		self.bitmap = gdi32.CreateCompatibleBitmap(self.screen_dc, width, height)
		self.old = gdi32.SelectObject(self.mem_dc, self.bitmap)
		self.buffer = ctypes.create_string_buffer(width * height * 4)
		self.size = (width, height)

	def grab(self, hwnd):
		"""Renvoie l'image de la fenetre en tableau numpy (hauteur, largeur, 4) au format BGRA, ou None."""
		width, height = client_size(hwnd)
		if width <= 0 or height <= 0:
			return None
		self._prepare(width, height)
		if not user32.PrintWindow(hwnd, self.mem_dc, PW_CLIENTONLY | PW_RENDERFULLCONTENT):
			return None
		info = BITMAPINFOHEADER()
		info.biSize = ctypes.sizeof(BITMAPINFOHEADER)
		info.biWidth = width
		info.biHeight = -height		# negatif : lignes de haut en bas
		info.biPlanes = 1
		info.biBitCount = 32
		info.biCompression = 0		# BI_RGB
		if not gdi32.GetDIBits(self.mem_dc, self.bitmap, 0, height, self.buffer, ctypes.byref(info), 0):
			return None
		return np.frombuffer(self.buffer, dtype=np.uint8).reshape(height, width, 4)

	def close(self):
		self._release()


# ======================================================================
# Encodage video
# ======================================================================

try:
	import av
except ImportError:
	av = None

# Encodeurs H.264 essayes dans l'ordre : cartes graphiques NVIDIA, AMD, Intel, puis processeur.
ENCODERS = [
	("h264_nvenc", "nv12", {"preset": "p1", "tune": "ull", "zerolatency": "1", "rc": "cbr", "forced-idr": "1", "delay": "0"}),
	("h264_amf", "nv12", {"usage": "ultralowlatency", "quality": "speed", "rc": "cbr"}),
	("h264_qsv", "nv12", {"preset": "veryfast", "low_power": "1"}),
	("libx264", "yuv420p", {"preset": "ultrafast", "tune": "zerolatency", "profile": "baseline"}),
	("h264_mf", "nv12", {"rate_control": "cbr", "scenario": "display_remoting"}),
]


def set_keyframe(frame):
	"""Force une image complete (la syntaxe depend de la version de PyAV)."""
	try:
		frame.pict_type = av.video.frame.PictureType.I
	except AttributeError:
		frame.pict_type = "I"


class H264Encoder:
	"""Encodeur H.264 a faible latence, choisi automatiquement parmi ceux qui marchent sur ce PC."""

	def __init__(self, fps, bitrate_kbps, preferred="auto"):
		if av is None:
			raise RuntimeError("PyAV n'est pas installe (pip install av)")
		self.fps = fps
		self.bitrate_kbps = bitrate_kbps
		self.pts = 0
		candidates = ENCODERS
		if preferred and preferred != "auto":
			candidates = [e for e in ENCODERS if e[0] == preferred] + [e for e in ENCODERS if e[0] != preferred]
		errors = []
		for name, pix_fmt, options in candidates:
			try:
				self.ctx = self._open(name, pix_fmt, options)
				self.name = name
				self.pix_fmt = pix_fmt
				return
			except Exception as e:
				errors.append(f"{name}: {e}")
		raise RuntimeError("aucun encodeur H.264 utilisable (" + " | ".join(errors) + ")")

	def _open(self, name, pix_fmt, options):
		ctx = av.CodecContext.create(name, "w")
		ctx.width = SCREEN_W
		ctx.height = SCREEN_H
		ctx.pix_fmt = pix_fmt
		ctx.time_base = Fraction(1, self.fps)
		ctx.framerate = Fraction(self.fps, 1)
		ctx.bit_rate = self.bitrate_kbps * 1000
		ctx.gop_size = self.fps * 2		# une image complete toutes les 2 s : la video se repare vite
		ctx.max_b_frames = 0			# pas d'images B : elles ajoutent de la latence
		ctx.options = dict(options)
		ctx.open()
		# Essai sur une image noire : certains encodeurs ne refusent qu'a ce moment-la.
		black = np.zeros((SCREEN_H, SCREEN_W, 4), dtype=np.uint8)
		test = av.VideoFrame.from_ndarray(black, format="bgra").reformat(format=pix_fmt)
		test.pts = self.pts
		self.pts += 1
		ctx.encode(test)
		return ctx

	def encode(self, bgra, keyframe=False):
		"""Encode une image BGRA (numpy) et renvoie les octets H.264 (Annex B), eventuellement vides."""
		frame = av.VideoFrame.from_ndarray(bgra, format="bgra")
		frame = frame.reformat(width=SCREEN_W, height=SCREEN_H, format=self.pix_fmt)
		frame.pts = self.pts
		self.pts += 1
		if keyframe:
			set_keyframe(frame)
		return b"".join(bytes(p) for p in self.ctx.encode(frame))

	def close(self):
		try:
			self.ctx.close()
		except Exception:
			pass


def encode_jpeg(bgra, quality):
	image = Image.frombuffer("RGB", (bgra.shape[1], bgra.shape[0]), bgra.tobytes(), "raw", "BGRX", 0, 1)
	if image.size != (SCREEN_W, SCREEN_H):
		image = image.resize((SCREEN_W, SCREEN_H), Image.BILINEAR)
	out = io.BytesIO()
	image.save(out, format="JPEG", quality=quality)
	return out.getvalue()


# ======================================================================
# Son (VB-Cable) et vibrations (manette Xbox virtuelle)
# ======================================================================

try:
	import sounddevice as sd
except Exception:		# module absent ou PortAudio introuvable
	sd = None


def find_audio_device(name_start):
	"""Index du peripherique d'enregistrement dont le nom commence par name_start, ou None."""
	if sd is None:
		return None
	wanted = name_start.lower()
	matches = []
	for index, dev in enumerate(sd.query_devices()):
		if dev["max_input_channels"] >= 2 and dev["name"].lower().startswith(wanted):
			matches.append(index)
	return matches


class RumbleBridge:
	"""Manette Xbox 360 virtuelle : Cemu la fait vibrer, on renvoie les moteurs a la Switch."""

	def __init__(self, on_rumble):
		self.on_rumble = on_rumble
		self.pad = None
		self.error = ""
		try:
			import vgamepad
			self.pad = vgamepad.VX360Gamepad()
			self.pad.register_notification(callback_function=self._callback)
			log.info("Manette Xbox virtuelle creee (pour les vibrations).")
		except Exception as e:
			self.error = str(e)
			log.info(f"Vibrations indisponibles : {e}")
			log.info("Installe le pilote ViGEmBus : https://github.com/nefarius/ViGEmBus/releases")

	@property
	def available(self):
		return self.pad is not None

	def _callback(self, client, target, large_motor, small_motor, led_number, user_data):
		self.on_rumble(large_motor, small_motor)


# ======================================================================
# Liaison avec la Switch
# ======================================================================

def discover_switch(stop_event, timeout=None):
	"""Attend une annonce de la Switch sur le reseau local et renvoie son IP."""
	sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
	sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
	sock.bind(("", DISCOVERY_PORT))
	sock.settimeout(0.5)
	start = time.monotonic()
	try:
		while not stop_event.is_set():
			if timeout and time.monotonic() - start > timeout:
				return None
			try:
				data, addr = sock.recvfrom(64)
			except socket.timeout:
				continue
			if len(data) >= 8 and data[:4] == DISCOVERY_MAGIC:
				version, port = struct.unpack("<HH", data[4:8])
				if version != PROTOCOL_VERSION:
					log.info(f"Switch trouvee en {addr[0]} mais version {version} (attendue {PROTOCOL_VERSION}) : mets a jour les deux cotes.")
					continue
				return addr[0]
	finally:
		sock.close()
	return None


class SwitchSettings:
	"""Reglages recus de la Switch (menu 3 doigts)."""

	def __init__(self):
		self.codec = CODEC_H264
		self.fps = 30
		self.bitrate_kbps = 6000
		self.jpeg_quality = 70
		self.audio_on = True
		self.rumble_on = True
		self.view = VIEW_GAMEPAD

	def update(self, payload):
		codec, fps, bitrate, jpeg_q, audio, rumble, view = struct.unpack("<BBHBBBB", payload[:8])
		self.codec = codec
		self.fps = fps if fps in (30, 60) else 30
		self.bitrate_kbps = max(500, bitrate)
		self.jpeg_quality = max(10, min(95, jpeg_q))
		self.audio_on = bool(audio)
		self.rumble_on = bool(rumble)
		self.view = view if view in FINDERS else VIEW_GAMEPAD


class Session:
	"""Une connexion a la Switch, de l'ouverture a la fermeture."""

	def __init__(self, app, ip):
		self.app = app
		self.ip = ip
		self.settings = SwitchSettings()
		self.settings_received = threading.Event()
		self.alive = True
		self.send_lock = threading.Lock()
		self.keyframe_needed = threading.Event()
		self.keyframe_needed.set()
		self.hwnd = None			# fenetre envoyee en ce moment (pour placer les clics)
		self.rtt_ms = 0
		self.encoder_name = ""
		self.codec_in_use = CODEC_H264
		self.audio_queue = queue.Queue(maxsize=50)
		self.sock = socket.create_connection((ip, STREAM_PORT), timeout=5)
		self.sock.settimeout(None)
		self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
		self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 1 << 20)

	# --- envoi ---

	def send(self, ptype, payload=b""):
		if not self.alive:
			return
		try:
			with self.send_lock:
				self.sock.sendall(HEADER.pack(ptype, len(payload)) + payload)
		except OSError:
			self.alive = False

	def send_status(self):
		"""Annonce a la Switch le codec utilise et l'etat du son et des vibrations (pour ses performances)."""
		audio = FEATURE_MISSING if not self.app.audio_stream else (FEATURE_ON if self.settings.audio_on else FEATURE_OFF)
		rumble = FEATURE_MISSING if not self.app.rumble.available else (FEATURE_ON if self.settings.rumble_on else FEATURE_OFF)
		name = self.encoder_name.encode("utf-8")[:27]
		payload = struct.pack("<BBBB", self.codec_in_use, audio, rumble, 0) + name.ljust(28, b"\0")
		self.send(PKT_STATUS, payload)

	# --- reception ---

	def receive_loop(self):
		buffer = b""
		was_down = False
		while self.alive:
			try:
				data = self.sock.recv(65536)
			except OSError:
				break
			if not data:
				break
			buffer += data
			while len(buffer) >= HEADER.size:
				ptype, length = HEADER.unpack(buffer[:HEADER.size])
				if len(buffer) < HEADER.size + length:
					break
				payload = buffer[HEADER.size:HEADER.size + length]
				buffer = buffer[HEADER.size + length:]
				was_down = self.handle(ptype, payload, was_down)
		if was_down:
			user32.mouse_event(MOUSEEVENTF_LEFTUP, 0, 0, 0, 0)
		self.alive = False

	def handle(self, ptype, payload, was_down):
		if ptype == PKT_TOUCH and len(payload) >= 6:
			down, x, y = struct.unpack("<BxHH", payload[:6])
			hwnd = self.hwnd
			if hwnd is None or self.settings.view != VIEW_GAMEPAD:
				return was_down
			left, top, width, height = client_rect_on_screen(hwnd)
			if width <= 0 or height <= 0:
				return was_down
			# L'ecran de la Switch (1280x720) est etire sur toute la fenetre du GamePad.
			user32.SetCursorPos(left + int(x * width / SCREEN_W), top + int(y * height / SCREEN_H))
			if down and not was_down:
				user32.mouse_event(MOUSEEVENTF_LEFTDOWN, 0, 0, 0, 0)
			elif not down and was_down:
				user32.mouse_event(MOUSEEVENTF_LEFTUP, 0, 0, 0, 0)
			return bool(down)
		if ptype == PKT_VIEW and len(payload) >= 1:
			self.settings.view = payload[0] if payload[0] in FINDERS else VIEW_GAMEPAD
			self.keyframe_needed.set()
			log.info(f"Vue demandee par la Switch : {VIEW_NAMES[self.settings.view]}")
			self.app.refresh_tray()
		elif ptype == PKT_SETTINGS and len(payload) >= 8:
			self.settings.update(payload)
			self.settings_received.set()
			self.keyframe_needed.set()
			self.send_status()
			s = self.settings
			log.info(f"Reglages de la Switch : {'H.264' if s.codec == CODEC_H264 else 'JPEG'}, {s.fps} i/s, "
				f"{s.bitrate_kbps} kbit/s, son {'oui' if s.audio_on else 'non'}, vibrations {'oui' if s.rumble_on else 'non'}")
			self.app.refresh_tray()
		elif ptype == PKT_KEYFRAME:
			self.keyframe_needed.set()
		elif ptype == PKT_PONG and len(payload) >= 8:
			sent = struct.unpack("<Q", payload[:8])[0]
			self.rtt_ms = max(0, min(65535, (time.perf_counter_ns() - sent) // 1_000_000))
		elif ptype == PKT_HELLO and len(payload) >= 4:
			version = struct.unpack("<I", payload[:4])[0]
			if version != PROTOCOL_VERSION:
				log.info(f"Attention : la Switch utilise le protocole {version}, ce programme le {PROTOCOL_VERSION}.")
		return was_down

	# --- fils d'envoi ---

	def ping_loop(self):
		while self.alive:
			self.send(PKT_PING, struct.pack("<QH", time.perf_counter_ns(), self.rtt_ms))
			time.sleep(1.0)

	def audio_loop(self):
		while self.alive:
			try:
				chunk = self.audio_queue.get(timeout=0.2)
			except queue.Empty:
				continue
			if self.settings.audio_on:
				self.send(PKT_AUDIO_PCM, chunk)

	def video_loop(self):
		config = self.app.config
		capture = WindowCapture()
		encoder = None
		encoder_key = None
		hwnds = {VIEW_GAMEPAD: None, VIEW_TV: None}	# fenetre trouvee pour chaque vue
		warned_view = None
		stat_start = time.perf_counter()
		stat_frames = 0
		stat_bytes = 0
		self.settings_received.wait(2.0)	# les reglages arrivent juste apres la connexion

		while self.alive:
			s = self.settings
			frame_time = 1.0 / s.fps
			start = time.perf_counter()

			# (Re)creation de l'encodeur si le codec, les images/s ou le debit ont change.
			want_h264 = s.codec == CODEC_H264
			key = (want_h264, s.fps, s.bitrate_kbps)
			if key != encoder_key:
				if encoder:
					encoder.close()
				encoder = None
				if want_h264:
					try:
						encoder = H264Encoder(s.fps, s.bitrate_kbps, config.get("video_encoder", "auto"))
						log.info(f"Encodeur video : {encoder.name} ({s.fps} i/s, {s.bitrate_kbps} kbit/s)")
					except Exception as e:
						log.info(f"H.264 impossible, passage en JPEG : {e}")
				self.codec_in_use = CODEC_H264 if encoder else CODEC_JPEG
				self.encoder_name = encoder.name if encoder else "JPEG (Pillow)"
				self.send_status()
				self.app.refresh_tray()
				encoder_key = key
				self.keyframe_needed.set()

			# Fenetre a capturer : on garde la meme tant qu'elle existe, meme si son titre change.
			view = s.view
			hwnd = hwnds[view]
			if hwnd is None or not user32.IsWindow(hwnd):
				hwnd = FINDERS[view]()
				hwnds[view] = hwnd
			self.hwnd = hwnd if view == VIEW_GAMEPAD else None
			if hwnd is None:
				if warned_view != view:
					if view == VIEW_GAMEPAD:
						log.info("Fenetre du GamePad introuvable : dans Cemu, active Affichage > Vue GamePad separee.")
					else:
						log.info("Fenetre principale de Cemu introuvable : lance un jeu dans Cemu.")
					warned_view = view
				time.sleep(0.5)
				continue
			warned_view = None

			image = capture.grab(hwnd)
			if image is None:
				time.sleep(0.05)
				continue

			try:
				if encoder:
					data = encoder.encode(image, keyframe=self.keyframe_needed.is_set())
					self.keyframe_needed.clear()
					if data:
						self.send(PKT_VIDEO_H264, data)
				else:
					data = encode_jpeg(image, s.jpeg_quality)
					self.send(PKT_VIDEO_JPEG, data)
				stat_frames += 1
				stat_bytes += len(data)
			except Exception as e:
				log.info(f"Erreur d'encodage ({e}) : passage en JPEG.")
				if encoder:
					encoder.close()
				encoder = None
				self.codec_in_use = CODEC_JPEG
				self.encoder_name = "JPEG (Pillow)"
				self.send_status()

			now = time.perf_counter()
			if now - stat_start >= 5.0:
				fps = stat_frames / (now - stat_start)
				mbps = stat_bytes * 8 / (now - stat_start) / 1e6
				log.info(f"Video : {fps:.0f} i/s, {mbps:.1f} Mb/s, aller-retour {self.rtt_ms} ms, vue {VIEW_NAMES[view]}")
				stat_start, stat_frames, stat_bytes = now, 0, 0

			elapsed = time.perf_counter() - start
			if elapsed < frame_time:
				time.sleep(frame_time - elapsed)

		if encoder:
			encoder.close()
		capture.close()

	def run(self):
		threads = [
			threading.Thread(target=self.receive_loop, daemon=True),
			threading.Thread(target=self.ping_loop, daemon=True),
			threading.Thread(target=self.audio_loop, daemon=True),
		]
		for t in threads:
			t.start()
		try:
			self.video_loop()
		finally:
			self.alive = False
			try:
				self.sock.shutdown(socket.SHUT_RDWR)
			except OSError:
				pass
			self.sock.close()


class App:
	"""Boucle principale : trouve la Switch, s'y connecte, recommence si la connexion tombe."""

	def __init__(self, config, ip_arg):
		self.config = config
		self.fixed_ip = ip_arg or config.get("switch_ip", "")
		self.stop_event = threading.Event()
		self.session = None
		self.status = "Demarrage..."
		self.tray = None
		self.audio_stream = None
		self.audio_error = ""
		self.rumble = RumbleBridge(self._on_rumble)
		self._start_audio()

	# --- son : un seul flux pour toute la duree du programme ---

	def _start_audio(self):
		if sd is None:
			self.audio_error = "module sounddevice absent"
			log.info("Son indisponible : pip install sounddevice")
			return
		name = self.config.get("audio_device", "CABLE Output")
		devices = find_audio_device(name)
		if not devices:
			self.audio_error = f"peripherique '{name}' introuvable"
			log.info(f"Son indisponible : aucun peripherique d'enregistrement nomme '{name}'.")
			log.info("Installe VB-Cable (https://vb-audio.com/Cable/) et choisis 'CABLE Input' comme sortie GamePad dans Cemu.")
			return
		for index in devices:
			try:
				self.audio_stream = sd.InputStream(device=index, samplerate=AUDIO_RATE, channels=2, dtype="int16",
					blocksize=AUDIO_BLOCK, latency="low", callback=self._on_audio)
				self.audio_stream.start()
				log.info(f"Son capture sur : {sd.query_devices(index)['name']}")
				self.audio_error = ""
				return
			except Exception as e:
				self.audio_stream = None
				self.audio_error = str(e)
		log.info(f"Son indisponible : {self.audio_error}")

	def _on_audio(self, indata, frames, time_info, status):
		session = self.session
		if session and session.alive:
			try:
				session.audio_queue.put_nowait(indata.tobytes())
			except queue.Full:
				pass

	def _on_rumble(self, large, small):
		session = self.session
		if session and session.alive and session.settings.rumble_on:
			session.send(PKT_RUMBLE, bytes((large, small)))

	# --- etat affiche dans la barre des taches ---

	def set_status(self, text):
		self.status = text
		log.info(text)
		self.refresh_tray()

	def refresh_tray(self):
		if self.tray:
			try:
				self.tray.update_menu()
			except Exception:
				pass

	def run(self):
		while not self.stop_event.is_set():
			ip = self.fixed_ip
			if not ip:
				self.set_status("Recherche de la Switch sur le reseau...")
				ip = discover_switch(self.stop_event)
				if not ip:
					break
			self.set_status(f"Connexion a la Switch {ip}...")
			try:
				session = Session(self, ip)
			except OSError as e:
				self.set_status(f"Switch {ip} injoignable ({e}). Nouvel essai dans 3 s.")
				self.stop_event.wait(3)
				continue
			self.session = session
			self.set_status(f"Connecte a la Switch {ip}")
			session.run()
			self.session = None
			if self.stop_event.is_set():
				break
			self.set_status("Connexion perdue. Nouvel essai dans 2 s.")
			self.stop_event.wait(2)

	def stop(self):
		self.stop_event.set()
		session = self.session
		if session:
			session.alive = False
			try:
				session.sock.shutdown(socket.SHUT_RDWR)
			except OSError:
				pass
		if self.audio_stream:
			try:
				self.audio_stream.stop()
				self.audio_stream.close()
			except Exception:
				pass


# ======================================================================
# Lancement avec Windows et icone de la barre des taches
# ======================================================================

RUN_KEY = r"Software\Microsoft\Windows\CurrentVersion\Run"
RUN_VALUE = "SwitchGamePad"


def autostart_command():
	if getattr(sys, "frozen", False):
		return f'"{sys.executable}"'
	pythonw = os.path.join(os.path.dirname(sys.executable), "pythonw.exe")
	return f'"{pythonw}" "{os.path.abspath(__file__)}"'


def autostart_enabled():
	import winreg
	try:
		with winreg.OpenKey(winreg.HKEY_CURRENT_USER, RUN_KEY) as key:
			winreg.QueryValueEx(key, RUN_VALUE)
			return True
	except OSError:
		return False


def set_autostart(enabled):
	import winreg
	with winreg.OpenKey(winreg.HKEY_CURRENT_USER, RUN_KEY, 0, winreg.KEY_SET_VALUE) as key:
		if enabled:
			winreg.SetValueEx(key, RUN_VALUE, 0, winreg.REG_SZ, autostart_command())
		else:
			try:
				winreg.DeleteValue(key, RUN_VALUE)
			except OSError:
				pass


def make_icon():
	"""Petite icone de manette dessinee a la volee."""
	img = Image.new("RGBA", (64, 64), (0, 0, 0, 0))
	d = ImageDraw.Draw(img)
	d.rounded_rectangle((4, 14, 60, 50), radius=12, fill=(0, 150, 220, 255))
	d.rounded_rectangle((20, 20, 44, 40), radius=3, fill=(20, 24, 34, 255))
	d.ellipse((8, 26, 16, 34), fill=(255, 255, 255, 255))
	d.ellipse((48, 26, 56, 34), fill=(255, 255, 255, 255))
	return img


def run_tray(app):
	import pystray

	def status_text(item):
		return app.status

	def view_text(item):
		session = app.session
		if not session:
			return "Vue : -"
		return f"Vue : {VIEW_NAMES[session.settings.view]}  |  Video : {session.encoder_name or '-'}"

	def features_text(item):
		son = "actif" if app.audio_stream else "indisponible"
		vib = "pretes" if app.rumble.available else "indisponibles (ViGEmBus)"
		return f"Son : {son}  |  Vibrations : {vib}"

	def toggle_autostart(icon, item):
		set_autostart(not autostart_enabled())

	def open_log(icon, item):
		os.startfile(LOG_PATH)

	def open_folder(icon, item):
		os.startfile(APP_DIR)

	def quit_app(icon, item):
		app.stop()
		icon.stop()

	menu = pystray.Menu(
		pystray.MenuItem(status_text, None, enabled=False),
		pystray.MenuItem(view_text, None, enabled=False),
		pystray.MenuItem(features_text, None, enabled=False),
		pystray.Menu.SEPARATOR,
		pystray.MenuItem("Demarrer avec Windows", toggle_autostart, checked=lambda item: autostart_enabled()),
		pystray.MenuItem("Ouvrir le journal", open_log),
		pystray.MenuItem("Ouvrir le dossier des reglages", open_folder),
		pystray.Menu.SEPARATOR,
		pystray.MenuItem("Quitter", quit_app),
	)
	icon = pystray.Icon("SwitchGamePad", make_icon(), f"{APP_NAME} {APP_VERSION}", menu)
	app.tray = icon
	worker = threading.Thread(target=app.run, daemon=True)
	worker.start()
	icon.run()
	app.stop()


def main():
	parser = argparse.ArgumentParser(description=f"{APP_NAME} {APP_VERSION} - compagnon PC")
	parser.add_argument("ip", nargs="?", default="", help="IP de la Switch (sinon recherche automatique)")
	parser.add_argument("--console", action="store_true", help="sans icone, messages dans la console")
	args = parser.parse_args()

	setup_logging(console=args.console or sys.stdout is not None)
	log.info(f"{APP_NAME} {APP_VERSION} - journal : {LOG_PATH}")
	if av is None:
		log.info("PyAV absent : la video sera envoyee en JPEG (pip install av pour le H.264).")
	config = load_config()
	app = App(config, args.ip)

	use_tray = not args.console
	if use_tray:
		try:
			import pystray	# noqa: F401
		except ImportError:
			log.info("pystray absent : pas d'icone dans la barre des taches (pip install pystray).")
			use_tray = False
	try:
		if use_tray:
			run_tray(app)
		else:
			log.info("Ctrl+C pour arreter.")
			app.run()
	except KeyboardInterrupt:
		pass
	finally:
		app.stop()


if __name__ == "__main__":
	main()
