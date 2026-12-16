#!/usr/bin/env python3
"""
MRL Pad's Studio - Localhost Live 1920x1080 UI Previewer Server
Detects real PC-connected controllers (via Windows HID / XInput) and optional live PS4 FTP status,
renders exact C++ framebuffer frames from OneFamily/app/src/ui.cpp via ui_preview_host.exe,
and serves an interactive Studio UI on http://127.0.0.1:8765.
"""

import argparse
import ctypes
import ctypes.wintypes as wt
import ftplib
import hashlib
import io
import json
import os
import subprocess
import tempfile
import threading
import time
import urllib.parse
from collections import OrderedDict
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

HERE = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.abspath(os.path.join(HERE, "..", "..", ".."))
EXE_PATH = os.path.join(HERE, "ui_preview_host.exe")
CACHE_DIR = os.path.join(tempfile.gettempdir(), "morylepad_ui_preview_cache")
os.makedirs(CACHE_DIR, exist_ok=True)

ALLOWED_KEYS = {
    "demo", "dev", "tab", "wizard", "ctrl_row", "editor", "editor_sec",
    "card", "ds_card", "color_card", "remap_row", "remap_test",
    "mode", "sec", "per_ctrl", "preset", "hue", "sat", "r", "g", "b", "bri", "spd",
    "edge", "bt_mode", "usb_mode", "trig", "trig_tgt", "pleds", "mute", "spk",
    "dz", "tr", "swap", "rumble", "sw_layout", "notif", "back", "combo", "qmb",
    "overflow", "ps4", "ps5", "xbox", "buzz", "sw", "ps3", "hid", "ext", "batt",
    "chg", "pending", "test_mode", "buzz_view", "buzz_mask_0", "buzz_mask_1", "buzz_mask_2", "buzz_mask_3",
    "rumble_phase", "toast", "type",
    "lx", "ly", "rx", "ry", "l2", "r2",
}

FRAME_CACHE = OrderedDict()
CACHE_LOCK = threading.Lock()
MAX_CACHE_ITEMS = 64


# =========================================================================
# Real Windows PC Hardware Scanner (HIDClass + XInput, zero fake entries)
# =========================================================================
class _GUID(ctypes.Structure):
    _fields_ = [("Data1", wt.DWORD), ("Data2", wt.WORD), ("Data3", wt.WORD), ("Data4", wt.BYTE * 8)]


class _SP_DEVINFO_DATA(ctypes.Structure):
    _fields_ = [("cbSize", wt.DWORD), ("ClassGuid", _GUID), ("DevInst", wt.DWORD), ("Reserved", ctypes.c_void_p)]


class _SP_DEVICE_INTERFACE_DATA(ctypes.Structure):
    _fields_ = [("cbSize", wt.DWORD), ("InterfaceClassGuid", _GUID), ("Flags", wt.DWORD), ("Reserved", ctypes.c_void_p)]


class _HIDD_ATTRIBUTES(ctypes.Structure):
    _fields_ = [("Size", wt.ULONG), ("VendorID", wt.USHORT), ("ProductID", wt.USHORT), ("VersionNumber", wt.USHORT)]


class _HIDP_CAPS(ctypes.Structure):
    _fields_ = [
        ("Usage", wt.USHORT), ("UsagePage", wt.USHORT),
        ("InputReportByteLength", wt.USHORT), ("OutputReportByteLength", wt.USHORT),
        ("FeatureReportByteLength", wt.USHORT), ("Reserved", wt.USHORT * 17),
        ("NumberLinkCollectionNodes", wt.USHORT), ("NumberInputButtonCaps", wt.USHORT),
        ("NumberInputValueCaps", wt.USHORT), ("NumberInputDataIndices", wt.USHORT),
        ("NumberOutputButtonCaps", wt.USHORT), ("NumberOutputValueCaps", wt.USHORT),
        ("NumberOutputDataIndices", wt.USHORT), ("NumberFeatureButtonCaps", wt.USHORT),
        ("NumberFeatureValueCaps", wt.USHORT), ("NumberFeatureDataIndices", wt.USHORT),
    ]


class _XINPUT_GAMEPAD(ctypes.Structure):
    _fields_ = [
        ("wButtons", wt.WORD), ("bLeftTrigger", wt.BYTE), ("bRightTrigger", wt.BYTE),
        ("sThumbLX", wt.SHORT), ("sThumbLY", wt.SHORT), ("sThumbRX", wt.SHORT), ("sThumbRY", wt.SHORT),
    ]


class _XINPUT_STATE(ctypes.Structure):
    _fields_ = [("dwPacketNumber", wt.DWORD), ("Gamepad", _XINPUT_GAMEPAD)]


def _classify_hid(vid: int, pid: int, prod_str: str, path: str):
    is_bt = ("bthenum" in path.lower()) or ("00001124" in path.lower())
    conn = "Bluetooth" if is_bt else "USB"
    if vid == 0x054C and pid in (0x0002, 0x1000):
        return "buzz", "Sony Buzz! Buzzer", "USB Hub"
    if vid == 0x054C and pid in (0x0CE6, 0x0DF2):
        name = "DualSense Edge" if pid == 0x0DF2 else ("DualSense Wireless" if is_bt else "DualSense USB")
        return ("dualsense_bt" if is_bt else "dualsense_usb"), name, conn
    if vid == 0x054C and pid in (0x05C4, 0x09CC, 0x0BA0):
        return "ds4", "DualShock 4", conn
    if vid == 0x054C and pid == 0x0268:
        return "ds3", "DualShock 3", conn
    if vid == 0x045E:
        return "xboxone", prod_str or "Xbox Wireless Controller", conn
    if vid == 0x057E and pid in (0x2009, 0x2006, 0x2007):
        return "switch_pro", prod_str or "Nintendo Switch Pro", conn
    return "generic_hid", (prod_str or f"HID Gamepad ({vid:04X}:{pid:04X})").strip(), conn


def scan_real_pc_controllers():
    devices = []
    counts = {"ps4": 0, "ps5": 0, "xbox": 0, "buzz": 0, "sw": 0, "ps3": 0, "hid": 0}
    seen_inst = set()
    slot_cursor = 1

    try:
        hid = ctypes.windll.hid
        setupapi = ctypes.windll.setupapi
        kernel32 = ctypes.windll.kernel32
        setupapi.SetupDiGetClassDevsW.restype = ctypes.c_void_p
        setupapi.SetupDiGetDeviceInterfaceDetailW.argtypes = [
            ctypes.c_void_p, ctypes.POINTER(_SP_DEVICE_INTERFACE_DATA),
            ctypes.c_void_p, wt.DWORD, ctypes.POINTER(wt.DWORD), ctypes.POINTER(_SP_DEVINFO_DATA),
        ]
        kernel32.CreateFileW.restype = ctypes.c_void_p
        kernel32.CloseHandle.argtypes = [ctypes.c_void_p]

        g = _GUID()
        hid.HidD_GetHidGuid(ctypes.byref(g))
        hdev = setupapi.SetupDiGetClassDevsW(ctypes.byref(g), None, None, 0x12)
        if hdev and hdev != ctypes.c_void_p(-1).value:
            idx = 0
            did = _SP_DEVICE_INTERFACE_DATA()
            did.cbSize = ctypes.sizeof(did)
            while setupapi.SetupDiEnumDeviceInterfaces(ctypes.c_void_p(hdev), None, ctypes.byref(g), idx, ctypes.byref(did)):
                idx += 1
                req = wt.DWORD(0)
                setupapi.SetupDiGetDeviceInterfaceDetailW(ctypes.c_void_p(hdev), ctypes.byref(did), None, 0, ctypes.byref(req), None)
                if req.value <= 4:
                    continue
                buf = ctypes.create_string_buffer(req.value)
                ctypes.cast(buf, ctypes.POINTER(wt.DWORD))[0] = 8 if ctypes.sizeof(ctypes.c_void_p) == 8 else 6
                if not setupapi.SetupDiGetDeviceInterfaceDetailW(ctypes.c_void_p(hdev), ctypes.byref(did), buf, req.value, None, None):
                    continue
                path = ctypes.wstring_at(ctypes.addressof(buf) + 4)
                h = kernel32.CreateFileW(path, 0, 3, None, 3, 0, None)
                if not h or h == ctypes.c_void_p(-1).value:
                    continue
                attr = _HIDD_ATTRIBUTES()
                attr.Size = ctypes.sizeof(attr)
                ok = hid.HidD_GetAttributes(ctypes.c_void_p(h), ctypes.byref(attr))
                pp = ctypes.c_void_p()
                caps = _HIDP_CAPS()
                if hid.HidD_GetPreparsedData(ctypes.c_void_p(h), ctypes.byref(pp)):
                    hid.HidP_GetCaps(pp, ctypes.byref(caps))
                    hid.HidD_FreePreparsedData(pp)
                pstr = ctypes.create_unicode_buffer(128)
                hid.HidD_GetProductString(ctypes.c_void_p(h), pstr, 256)
                kernel32.CloseHandle(ctypes.c_void_p(h))
                if not ok:
                    continue

                is_gamepad = (caps.UsagePage == 1 and caps.Usage in (4, 5))
                is_sony_ctrl = (attr.VendorID == 0x054C and attr.ProductID in (0x0002, 0x1000, 0x0CE6, 0x0DF2, 0x05C4, 0x09CC, 0x0BA0, 0x0268))
                if not (is_gamepad or is_sony_ctrl):
                    continue

                dedup_key = f"{attr.VendorID:04X}:{attr.ProductID:04X}:{path.split('#')[2] if len(path.split('#')) > 2 else path}"
                if dedup_key in seen_inst:
                    continue
                seen_inst.add(dedup_key)

                kind, name, conn = _classify_hid(attr.VendorID, attr.ProductID, pstr.value, path)
                if kind == "buzz":
                    for b in range(4):
                        ps = ((slot_cursor - 1) % 4) + 1
                        devices.append({
                            "slot": ps, "kind": "buzz", "name": f"Sony Buzz! Buzzer {b + 1}",
                            "conn": "USB Hub (PC)", "user": f"Buzzer {b + 1}",
                            "batt": -1, "chg": 0, "conf": 1, "cop": 0, "ext": 1,
                            "mac": f"{attr.VendorID:04X}_{attr.ProductID:04X}",
                        })
                        slot_cursor += 1
                    counts["buzz"] += 4
                else:
                    ps = ((slot_cursor - 1) % 4) + 1
                    devices.append({
                        "slot": ps, "kind": kind, "name": name,
                        "conn": f"{conn} (PC)", "user": f"Player {ps}",
                        "batt": -1, "chg": 0, "conf": 1, "cop": 0, "ext": 1,
                        "mac": f"{attr.VendorID:04X}:{attr.ProductID:04X}",
                    })
                    slot_cursor += 1
                    if kind.startswith("dualsense"):
                        counts["ps5"] += 1
                    elif kind == "ds4":
                        counts["ps4"] += 1
                    elif kind == "xboxone":
                        counts["xbox"] += 1
                    elif kind == "switch_pro":
                        counts["sw"] += 1
                    elif kind == "ds3":
                        counts["ps3"] += 1
                    else:
                        counts["hid"] += 1
            setupapi.SetupDiDestroyDeviceInfoList(ctypes.c_void_p(hdev))
    except Exception:
        pass

    # Fallback XInput scan for any XInput-only Xbox pads not exposed as Usage 4/5
    if counts["xbox"] == 0:
        for dll in ("xinput1_4.dll", "xinput9_1_0.dll"):
            try:
                xi = ctypes.windll.LoadLibrary(dll)
                st = _XINPUT_STATE()
                for xslot in range(4):
                    if xi.XInputGetState(xslot, ctypes.byref(st)) == 0:
                        ps = ((slot_cursor - 1) % 4) + 1
                        devices.append({
                            "slot": ps, "kind": "xboxone", "name": f"Xbox Controller #{xslot + 1}",
                            "conn": "XInput (PC)", "user": f"Player {ps}",
                            "batt": -1, "chg": 0, "conf": 1, "cop": 0, "ext": 1, "mac": "XINPUT",
                        })
                        slot_cursor += 1
                        counts["xbox"] += 1
                break
            except Exception:
                continue

    return {"source": "pc", "devices": devices, "counts": counts}


def fetch_ps4_status_ftp(ip: str, port: int):
    buf = io.BytesIO()
    with ftplib.FTP() as ftp:
        ftp.connect(ip.strip(), int(port), timeout=1.8)
        ftp.login("anonymous", "")
        ftp.retrbinary("RETR /data/morylepad/morylepad.status", buf.write)
    text = buf.getvalue().decode("utf-8", errors="replace")
    kv = {}
    devs = {}
    for line in text.splitlines():
        line = line.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        k, v = [p.strip() for p in line.split("=", 1)]
        kv[k] = v
        if k.startswith("dev_"):
            parts = k.split("_", 2)
            if len(parts) == 3 and parts[1].isdigit():
                devs.setdefault(int(parts[1]), {})[parts[2]] = v

    devices = []
    for idx in sorted(devs.keys()):
        d = devs[idx]
        devices.append({
            "slot": int(d.get("slot", d.get("player_slot", "1"))),
            "kind": d.get("kind", "dualsense_bt"),
            "name": d.get("name", "DualSense Wireless"),
            "conn": d.get("conn", "Bluetooth"),
            "user": d.get("user", d.get("user_name", "Selecting Profile...")),
            "batt": int(d.get("battery", "-1")),
            "chg": int(d.get("charging", "0")),
            "conf": int(d.get("confirmed", "0")),
            "cop": int(d.get("copilot", "0")),
            "ext": int(d.get("extended", "1")),
            "mac": d.get("mac", ""),
        })

    counts = {
        "ps4": int(kv.get("ps4_usb_count", "0")),
        "ps5": int(kv.get("ps5_count", "0")),
        "xbox": int(kv.get("xbox_count", "0")),
        "buzz": int(kv.get("buzz_count", "0")),
        "sw": int(kv.get("switch_count", "0")),
        "ps3": int(kv.get("ps3_count", "0")),
        "hid": int(kv.get("hid_count", "0")),
    }
    buzz_masks = [int(kv.get(f"buzz_{b}_mask", "0")) for b in range(4)]
    return {"source": "ps4", "devices": devices, "counts": counts, "buzz_masks": buzz_masks}


def find_gxx():
    candidates = [os.path.join(os.path.expanduser("~"), ".tools", "w64devkit", "bin", "g++.exe"), "g++"]
    for c in candidates:
        if c == "g++" or os.path.exists(c):
            return c
    return "g++"


def compile_host_renderer():
    app_src = os.path.join(REPO_ROOT, "OneFamily", "app", "src")
    inc_dir = os.path.join(REPO_ROOT, "OneFamily", "include")
    host_inc = os.path.join(HERE, "host_inc")
    cmd = [
        find_gxx(), "-O2", "-std=c++14", "-DGRAPHICS_USES_FONT", "-DMORYLE_HOST_PREVIEW",
        "-include", os.path.join(host_inc, "host_compat.h"),
        f"-I{host_inc}", f"-I{app_src}", f"-I{os.path.join(app_src, 'common')}", f"-I{inc_dir}",
        os.path.join(HERE, "ui_preview_host.cpp"),
        os.path.join(app_src, "ui.cpp"),
        os.path.join(app_src, "config_manager.cpp"),
        os.path.join(app_src, "common", "png.cpp"),
        "-o", EXE_PATH, "-lm",
    ]
    proc = subprocess.run(cmd, cwd=REPO_ROOT, capture_output=True, text=True, timeout=60)
    with CACHE_LOCK:
        FRAME_CACHE.clear()
    return proc.returncode == 0, (proc.stdout + "\n" + proc.stderr).strip()


def encode_dev_arg(d: dict) -> str:
    fields = [
        str(d.get("slot", 1)),
        str(d.get("kind", "generic_hid")).replace("~", "-"),
        str(d.get("name", "Controller")).replace("~", "-"),
        str(d.get("conn", "USB")).replace("~", "-"),
        str(d.get("user", "Player 1")).replace("~", "-"),
        str(d.get("batt", -1)),
        str(d.get("chg", 0)),
        str(d.get("conf", 1)),
        str(d.get("cop", 0)),
        str(d.get("ext", 1)),
        str(d.get("mac", "")).replace("~", "-"),
    ]
    return "~".join(fields)


def render_frame_bytes(params: dict):
    source = str((params.get("source") or ["pc"])[0])
    is_demo = str((params.get("demo") or ["0"])[0]) == "1"

    live_data = None
    if not is_demo:
        if source == "ps4":
            ip = str((params.get("ps4_ip") or ["192.168.1.100"])[0])
            port = int(str((params.get("ps4_port") or ["2121"])[0]))
            try:
                live_data = fetch_ps4_status_ftp(ip, port)
            except Exception:
                live_data = {"devices": [], "counts": {"ps4": 0, "ps5": 0, "xbox": 0, "buzz": 0, "sw": 0, "ps3": 0, "hid": 0}}
        else:
            live_data = scan_real_pc_controllers()

    args = []
    for k in sorted(params.keys()):
        if k not in ALLOWED_KEYS:
            continue
        vals = params[k] if isinstance(params[k], list) else [params[k]]
        for raw_v in vals:
            v = str(raw_v)
            if k == "toast":
                v = v[:80]
            args.append(f"{k}={v}")

    if live_data is not None and not is_demo and "dev" not in params:
        for d in live_data["devices"]:
            args.append("dev=" + encode_dev_arg(d))
        for ck, cv in live_data["counts"].items():
            args.append(f"{ck}={cv}")
        for bi, bm in enumerate(live_data.get("buzz_masks", [])):
            if f"buzz_mask_{bi}" not in params:
                args.append(f"buzz_mask_{bi}={bm}")

    sig = hashlib.sha1(("|".join(args)).encode("utf-8")).hexdigest()[:16]
    with CACHE_LOCK:
        if sig in FRAME_CACHE:
            FRAME_CACHE.move_to_end(sig)
            return FRAME_CACHE[sig], 0.0, True

    out_png = os.path.join(CACHE_DIR, f"frame_{sig}.png")
    t0 = time.perf_counter()
    proc = subprocess.run(
        [EXE_PATH, "--render", out_png] + args,
        cwd=REPO_ROOT,
        capture_output=True,
        text=True,
        timeout=15,
    )
    elapsed_ms = (time.perf_counter() - t0) * 1000.0
    if proc.returncode != 0 or not os.path.exists(out_png):
        raise RuntimeError(f"Render failed rc={proc.returncode}: {proc.stderr}")

    with open(out_png, "rb") as f:
        png_bytes = f.read()

    with CACHE_LOCK:
        FRAME_CACHE[sig] = png_bytes
        if len(FRAME_CACHE) > MAX_CACHE_ITEMS:
            FRAME_CACHE.popitem(last=False)

    return png_bytes, elapsed_ms, False


HTML_PAGE = r"""<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8" />
<meta name="viewport" content="width=device-width, initial-scale=1" />
<title>MRL Pad's Studio - Live UI Preview</title>
<style>
  :root {
    --bg: #0b101b; --panel: #131b2b; --card: #182338;
    --border: #25334d; --text: #f1f5f9; --muted: #94a3b8;
    --accent: #0a84ff; --good: #10b981;
  }
  * { box-sizing: border-box; }
  html, body {
    margin: 0; padding: 0; height: 100%;
    background: var(--bg); color: var(--text);
    font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", Inter, Roboto, sans-serif;
    font-size: 13px; -webkit-font-smoothing: antialiased;
  }
  .layout { display: grid; grid-template-columns: 344px 1fr; height: 100vh; overflow: hidden; }
  .sidebar { background: var(--panel); border-right: 1px solid var(--border); display: flex; flex-direction: column; overflow: hidden; }
  .sidebar-head {
    padding: 14px 16px; border-bottom: 1px solid var(--border);
    display: flex; align-items: center; justify-content: space-between; gap: 10px;
  }
  .brand h1 { margin: 0; font-size: 15px; font-weight: 700; }
  .brand span { font-size: 11px; color: var(--muted); }
  .pill {
    display: inline-flex; align-items: center; gap: 6px; padding: 4px 9px; border-radius: 999px;
    font-size: 11px; font-weight: 600; background: rgba(16, 185, 129, 0.14); color: #34d399;
    border: 1px solid rgba(16, 185, 129, 0.28); font-variant-numeric: tabular-nums;
  }
  .dot { width: 7px; height: 7px; border-radius: 50%; background: var(--good); }
  .sidebar-scroll { flex: 1; overflow-y: auto; padding: 14px 16px 24px; display: flex; flex-direction: column; gap: 14px; }
  .section { background: var(--card); border: 1px solid var(--border); border-radius: 10px; padding: 12px; display: flex; flex-direction: column; gap: 9px; }
  .section-title { font-size: 11px; font-weight: 700; letter-spacing: 0.08em; text-transform: uppercase; color: var(--muted); display: flex; justify-content: space-between; }
  .tab-grid { display: grid; grid-template-columns: repeat(2, 1fr); gap: 6px; }
  button, select, input[type="text"] {
    font-family: inherit; font-size: 12px; border-radius: 7px; border: 1px solid var(--border);
    background: #0e1524; color: var(--text); padding: 7px 10px; cursor: pointer;
  }
  button:hover { border-color: #3b4f75; background: #142038; }
  button.active { background: rgba(10, 132, 255, 0.20); border-color: var(--accent); color: #fff; font-weight: 600; }
  button.primary { background: var(--accent); border-color: var(--accent); color: #fff; font-weight: 600; }
  .live-list { display: flex; flex-direction: column; gap: 4px; font-size: 11px; color: #cbd5e1; }
  .live-chip { background: #0e1524; border: 1px solid var(--border); border-radius: 6px; padding: 5px 8px; display: flex; justify-content: space-between; }
  .ctrl-row { display: flex; flex-direction: column; gap: 4px; }
  .ctrl-head { display: flex; justify-content: space-between; font-size: 12px; color: #cbd5e1; }
  .ctrl-head span.val { color: #60a5fa; font-weight: 600; font-family: ui-monospace, monospace; }
  input[type="range"] { width: 100%; accent-color: var(--accent); }
  .stage { display: flex; flex-direction: column; height: 100vh; overflow: hidden; background: radial-gradient(circle at 50% 0%, #16223a 0%, #090d16 70%); }
  .toolbar { padding: 10px 18px; border-bottom: 1px solid var(--border); background: rgba(19, 27, 43, 0.85); display: flex; align-items: center; justify-content: space-between; gap: 12px; }
  .toolbar-group { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; }
  .viewport { flex: 1; display: flex; align-items: center; justify-content: center; padding: 18px; overflow: auto; }
  .frame-wrap {
    position: relative; display: inline-block; border-radius: 10px; overflow: hidden;
    box-shadow: 0 24px 64px rgba(0, 0, 0, 0.65), 0 0 0 1px rgba(255, 255, 255, 0.08);
    max-width: 100%; max-height: 100%; aspect-ratio: 16 / 9; background: #070b12;
  }
  .frame-wrap.actual-size { max-width: none; max-height: none; width: 1920px; height: 1080px; }
  .frame-wrap img { display: block; width: 100%; height: 100%; object-fit: contain; }
  .safe-overlay { position: absolute; inset: 0; pointer-events: none; display: none; }
  .safe-overlay.visible { display: block; }
  .safe-box { position: absolute; left: 3.958%; right: 3.958%; top: 4.352%; bottom: 5.556%; border: 2px dashed rgba(52, 211, 153, 0.85); }
  .safe-tag { position: absolute; top: -22px; left: 0; background: #065f46; color: #a7f3d0; font-size: 11px; font-weight: 700; padding: 2px 8px; border-radius: 4px; }
</style>
</head>
<body>
<div class="layout">
  <aside class="sidebar">
    <div class="sidebar-head">
      <div class="brand">
        <h1>MRL Pad's Studio</h1>
        <span>Real Hardware + PS4 Framebuffer</span>
      </div>
      <div class="pill"><span class="dot"></span><span id="renderMs">0 ms</span></div>
    </div>

    <div class="sidebar-scroll">
      <div class="section">
        <div class="section-title">Controller Source <span id="srcCount">Scanning...</span></div>
        <div class="tab-grid" id="srcBtns">
          <button data-src="pc" class="active">Live PC Hardware</button>
          <button data-src="ps4">PS4 Live FTP</button>
          <button data-src="demo" style="grid-column: span 2;">Mockup Demo (6 Pads)</button>
        </div>
        <div id="ftpRow" style="display:none; gap:6px;">
          <input type="text" id="ps4Ip" value="192.168.1.100" style="flex:1;" placeholder="PS4 IP" />
          <input type="text" id="ps4Port" value="2121" style="width:64px;" placeholder="Port" />
          <button onclick="pollLive(true)">Sync</button>
        </div>
        <div class="live-list" id="liveList"></div>
      </div>

      <div class="section">
        <div class="section-title">PS4 Screen / Tab</div>
        <div class="tab-grid" id="tabBtns">
          <button data-tab="0" class="active">Controllers Hub</button>
          <button data-tab="editor">Controller Editor</button>
          <button data-tab="1">Color Studio</button>
          <button data-tab="2">DualSense Pro</button>
          <button data-tab="3">Settings</button>
          <button data-tab="4">Tester</button>
          <button data-tab="5">HID Remap</button>
          <button data-tab="6">System Info</button>
          <button data-tab="wizard" style="grid-column: span 2;">First-Launch Setup Wizard</button>
        </div>
        <div class="ctrl-row">
          <div class="ctrl-head"><span>Editor Section</span><span class="val" id="vEdSec">0</span></div>
          <select id="inEdSec" onchange="setEditorSection(this.value)">
            <option value="0">0 - Lightbar & LEDs</option>
            <option value="1">1 - DualSense Pro</option>
            <option value="2">2 - Axis & Settings</option>
            <option value="3">3 - Button Mapping</option>
            <option value="4">4 - Live Readings</option>
          </select>
        </div>
      </div>

      <div class="section">
        <div class="section-title">Lightbar & Selection</div>
        <div class="ctrl-row">
          <div class="ctrl-head"><span>Lighting Mode</span><span class="val" id="vMode">1</span></div>
          <select id="inMode" onchange="setParam('mode', this.value)">
            <option value="0">0 - Game Sync</option>
            <option value="1" selected>1 - Custom Color</option>
            <option value="2">2 - Rainbow Cycle</option>
            <option value="3">3 - Breathing Pulse</option>
            <option value="4">4 - Dual Color Shift</option>
            <option value="5">5 - Battery Gradient</option>
            <option value="6">6 - Trigger Reactive</option>
            <option value="7">7 - Police Strobe</option>
            <option value="8">8 - Stealth Off</option>
          </select>
        </div>
        <div class="ctrl-row">
          <div class="ctrl-head"><span>Hue Spectrum</span><span class="val" id="vHue">224°</span></div>
          <input type="range" min="0" max="359" value="224" id="inHue" oninput="setParam('hue', this.value, '°')" />
        </div>
        <div class="ctrl-row">
          <div class="ctrl-head"><span>Lightbar Brightness</span><span class="val" id="vBri">80%</span></div>
          <input type="range" min="5" max="100" value="80" id="inBri" oninput="setParam('bri', this.value, '%')" />
        </div>
        <div class="ctrl-row">
          <div class="ctrl-head"><span>Selected Row</span><span class="val" id="vRow">0</span></div>
          <input type="range" min="0" max="10" value="0" id="inRow" oninput="setActiveCard(this.value)" />
        </div>
        <input type="text" id="inToast" value="" placeholder="Optional toast alert..." onchange="setParam('toast', this.value)" />
      </div>
    </div>
  </aside>

  <main class="stage">
    <div class="toolbar">
      <div class="toolbar-group">
        <button id="btnSafe" onclick="toggleSafe()">PS4 92% Safe-Area Guide</button>
        <button id="btnBuzz" onclick="toggleBuzzView()">4-Unit Buzz! Tester</button>
        <button id="btnZoom" onclick="toggleZoom()">1:1 Pixel Scale (1920x1080)</button>
        <button class="primary" id="btnRebuild" onclick="rebuildUi()">Recompile C++ UI</button>
      </div>
      <span style="color:var(--muted); font-size:11px;">Live PC USB/BT polling active (2s)</span>
    </div>
    <div class="viewport">
      <div class="frame-wrap" id="frameWrap">
        <img id="ps4Frame" src="/frame.png?source=pc&tab=0&editor=0" alt="MRL Pad's Rendered UI" />
        <div class="safe-overlay" id="safeOverlay">
          <div class="safe-box"><span class="safe-tag">PS4 Overscan Safe Zone (1768x972 / 92%)</span></div>
        </div>
      </div>
    </div>
  </main>
</div>

<script>
  const state = {
    source: "pc", demo: 0, ps4_ip: "192.168.1.100", ps4_port: "2121",
    tab: 0, wizard: 0, ctrl_row: 0, editor: 0, editor_sec: 0,
    card: 0, ds_card: 0, color_card: 0, remap_row: 0,
    buzz_view: 0,
    mode: 1, hue: 224, sat: 100, bri: 80, toast: ""
  };

  let timer = null;
  let lastLiveSig = "";

  function refreshFrame(immediate) {
    const go = () => {
      const q = new URLSearchParams();
      for (const [k, v] of Object.entries(state)) {
        if (v !== "" && v !== null && v !== undefined) q.set(k, v);
      }
      q.set("_t", String(Date.now()));
      const url = "/frame.png?" + q.toString();
      const t0 = performance.now();
      const img = document.getElementById("ps4Frame");
      img.onload = () => {
        document.getElementById("renderMs").textContent = Math.round(performance.now() - t0) + " ms";
      };
      img.src = url;
    };
    if (immediate) { clearTimeout(timer); go(); return; }
    clearTimeout(timer);
    timer = setTimeout(go, 45);
  }

  async function pollLive(forceRefresh) {
    if (state.source === "demo") {
      document.getElementById("srcCount").textContent = "6 Demo";
      document.getElementById("liveList").innerHTML = '<div class="live-chip"><span>Demo Mockup Active</span><span>6 pads</span></div>';
      if (forceRefresh) refreshFrame(true);
      return;
    }
    try {
      const q = new URLSearchParams({ source: state.source, ip: state.ps4_ip, port: state.ps4_port });
      const r = await fetch("/api/live?" + q.toString());
      const data = await r.json();
      const devs = data.devices || [];
      document.getElementById("srcCount").textContent = devs.length + " Connected";
      const listEl = document.getElementById("liveList");
      if (devs.length === 0) {
        listEl.innerHTML = '<div class="live-chip"><span>No controllers detected</span><span>Idle</span></div>';
      } else {
        listEl.innerHTML = devs.map(d => `<div class="live-chip"><span>P${d.slot} ${d.name}</span><span>${d.conn}</span></div>`).join("");
      }
      const sig = JSON.stringify(devs);
      if (forceRefresh || sig !== lastLiveSig) {
        lastLiveSig = sig;
        refreshFrame(true);
      }
    } catch (e) {}
  }

  document.querySelectorAll("#srcBtns button").forEach(btn => {
    btn.addEventListener("click", () => {
      document.querySelectorAll("#srcBtns button").forEach(b => b.classList.remove("active"));
      btn.classList.add("active");
      const src = btn.getAttribute("data-src");
      state.source = src;
      state.demo = (src === "demo") ? 1 : 0;
      state.ps4_ip = document.getElementById("ps4Ip").value;
      state.ps4_port = document.getElementById("ps4Port").value;
      document.getElementById("ftpRow").style.display = (src === "ps4") ? "flex" : "none";
      pollLive(true);
    });
  });

  function setParam(k, val, suffix = "") {
    state[k] = val;
    if (k === "mode") document.getElementById("vMode").textContent = val;
    if (k === "hue") document.getElementById("vHue").textContent = val + suffix;
    if (k === "bri") document.getElementById("vBri").textContent = val + suffix;
    refreshFrame(false);
  }

  function setActiveCard(val) {
    const iv = parseInt(val, 10) || 0;
    state.ctrl_row = iv;
    state.color_card = iv;
    state.ds_card = Math.min(8, iv);
    state.card = Math.min(9, iv);
    state.remap_row = Math.min(13, iv);
    document.getElementById("vRow").textContent = iv;
    refreshFrame(false);
  }

  function setEditorSection(val) {
    state.wizard = 0; state.tab = 0; state.editor = 1;
    state.editor_sec = parseInt(val, 10) || 0;
    document.getElementById("vEdSec").textContent = state.editor_sec;
    syncTabButtons();
    refreshFrame(true);
  }

  function syncTabButtons() {
    const activeVal = state.wizard ? "wizard" : (state.tab === 0 && state.editor ? "editor" : String(state.tab));
    document.querySelectorAll("#tabBtns button").forEach(b => {
      b.classList.toggle("active", b.getAttribute("data-tab") === activeVal);
    });
  }

  document.querySelectorAll("#tabBtns button").forEach(btn => {
    btn.addEventListener("click", () => {
      const t = btn.getAttribute("data-tab");
      if (t === "wizard") { state.wizard = 1; state.editor = 0; }
      else if (t === "editor") { state.wizard = 0; state.tab = 0; state.editor = 1; }
      else { state.wizard = 0; state.editor = 0; state.tab = parseInt(t, 10); }
      syncTabButtons();
      refreshFrame(true);
    });
  });

  function toggleSafe() {
    document.getElementById("safeOverlay").classList.toggle("visible");
    document.getElementById("btnSafe").classList.toggle("active");
  }
  function toggleBuzzView() {
    state.wizard = 0; state.editor = 0; state.tab = 4;
    state.buzz_view = state.buzz_view ? 0 : 1;
    document.getElementById("btnBuzz").classList.toggle("active", state.buzz_view === 1);
    syncTabButtons();
    refreshFrame(true);
  }
  function toggleZoom() {
    document.getElementById("frameWrap").classList.toggle("actual-size");
    document.getElementById("btnZoom").classList.toggle("active");
  }
  async function rebuildUi() {
    const btn = document.getElementById("btnRebuild");
    btn.textContent = "Compiling..."; btn.disabled = true;
    try {
      const r = await fetch("/rebuild", { method: "POST" });
      const data = await r.json();
      btn.textContent = data.ok ? "Compiled OK!" : "Compile Failed!";
      refreshFrame(true);
      setTimeout(() => { btn.textContent = "Recompile C++ UI"; btn.disabled = false; }, 1400);
    } catch (e) { btn.textContent = "Error"; btn.disabled = false; }
  }

  pollLive(false);
  setInterval(() => { if (state.source === "pc") pollLive(false); }, 2000);
</script>
</body>
</html>
"""


class PreviewHandler(BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass

    def do_GET(self):
        parsed = urllib.parse.urlparse(self.path)
        if parsed.path in ("/", "/index.html"):
            body = HTML_PAGE.encode("utf-8")
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return

        if parsed.path == "/api/live":
            params = urllib.parse.parse_qs(parsed.query)
            src = str((params.get("source") or ["pc"])[0])
            if src == "ps4":
                ip = str((params.get("ip") or ["192.168.1.100"])[0])
                port = int(str((params.get("port") or ["2121"])[0]))
                try:
                    data = fetch_ps4_status_ftp(ip, port)
                except Exception as ex:
                    data = {"source": "ps4", "devices": [], "counts": {}, "error": str(ex)}
            else:
                data = scan_real_pc_controllers()
            body = json.dumps(data).encode("utf-8")
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)
            return

        if parsed.path == "/frame.png":
            params = urllib.parse.parse_qs(parsed.query)
            try:
                png_bytes, ms, cached = render_frame_bytes(params)
                self.send_response(200)
                self.send_header("Content-Type", "image/png")
                self.send_header("Content-Length", str(len(png_bytes)))
                self.send_header("X-Render-Ms", f"{ms:.1f}")
                self.send_header("X-Cache-Hit", "1" if cached else "0")
                self.send_header("Cache-Control", "no-store")
                self.end_headers()
                self.wfile.write(png_bytes)
            except Exception as ex:
                msg = str(ex).encode("utf-8")
                self.send_response(500)
                self.send_header("Content-Type", "text/plain; charset=utf-8")
                self.send_header("Content-Length", str(len(msg)))
                self.end_headers()
                self.wfile.write(msg)
            return

        self.send_response(404)
        self.end_headers()

    def do_POST(self):
        if self.path == "/rebuild":
            ok, out = compile_host_renderer()
            payload = json.dumps({"ok": ok, "output": out}).encode("utf-8")
            self.send_response(200 if ok else 500)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)
            return
        self.send_response(404)
        self.end_headers()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=8765)
    args = ap.parse_args()
    if not os.path.exists(EXE_PATH):
        ok, out = compile_host_renderer()
        if not ok:
            print("Failed initial build:", out)
            raise SystemExit(1)
    srv = ThreadingHTTPServer((args.host, args.port), PreviewHandler)
    print(f"MRL Pad's Studio UI Preview listening at http://{args.host}:{args.port}")
    srv.serve_forever()


if __name__ == "__main__":
    main()
