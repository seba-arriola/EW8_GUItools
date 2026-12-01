#!/usr/bin/env python3
"""
offline_pipeline.py — Pipeline sismologico offline sobre SDS o wavestore.

Flujo:
  SDS / wavestore --[t0, t1]--> wave2traces + pick_FP (P)
                            +-> pickml (iquique/eqt/phasenet, S / PS)
                            --> merge/sort picks --> csnloc (asociacion + 1a loc)
                            --> hyp2000_ring / nlloc_ring (refinamiento por evento)
                            --> wave2traces (3C) + csnmags (ML, Mwp, Mb, Ms)
                            --> catalog.jsonl + catalog.csv + resumen
"""
import argparse
import csv
import datetime as dt
import json
import math
import os
import re
import subprocess
import sys
import time
from pathlib import Path


REPO_ROOT = Path(__file__).resolve().parents[1]
EW_HOME = os.environ.get("EW_HOME", str(REPO_ROOT))
EW_VERSION = os.environ.get("EW_VERSION", "ew_8.0")
EW_BIN = Path(EW_HOME) / EW_VERSION / "bin"
EW_PARAMS = Path(os.environ.get("EW_PARAMS", str(REPO_ROOT / "run_working_v8" / "params")))
WAVE2TRACES = Path(__file__).resolve().parent / "wave2traces"

PICKML_CONFIGS = {
    "iquique": "pickml_iquique.d",
    "eqt": "pickml_eqt.d",
    "phasenet": "pickml_phasenetwc.d",
}


def parse_time_utc(s: str) -> float:
    s = s.strip()
    try:
        return float(s)
    except ValueError:
        pass
    for fmt in ("%Y-%m-%dT%H:%M:%S", "%Y-%m-%d %H:%M:%S", "%Y%m%d%H%M%S",
                "%Y-%m-%dT%H:%M:%S.%f", "%Y-%m-%d %H:%M:%S.%f"):
        try:
            return dt.datetime.strptime(s, fmt).replace(tzinfo=dt.timezone.utc).timestamp()
        except ValueError:
            continue
    raise ValueError(f"Formato de fecha invalido: {s}")


def fmt_iso(epoch: float) -> str:
    return dt.datetime.fromtimestamp(epoch, tz=dt.timezone.utc).strftime("%Y-%m-%dT%H:%M:%S.%f")[:-3] + "Z"


def patch_d_file(src: Path, dst: Path, overrides: dict) -> None:
    lines = src.read_text(encoding="utf-8", errors="replace").splitlines()
    done = set()
    out = []
    for line in lines:
        stripped = line.lstrip()
        if not stripped or stripped.startswith("#"):
            out.append(line)
            continue
        key = stripped.split()[0]
        if key in overrides:
            if key not in done:
                out.append(f"{key} {overrides[key]}")
                done.add(key)
        else:
            out.append(line)
    for k, v in overrides.items():
        if k not in done:
            out.append(f"{k} {v}")
    dst.write_text("\n".join(out) + "\n", encoding="utf-8")


def load_station_metadata(sta_file: Path) -> dict:
    """Lee estaciones_107.txt: STA -> {net, chan, loc, lat, lon, elev}."""
    meta = {}
    for ln in sta_file.read_text(encoding="utf-8", errors="replace").splitlines():
        s = ln.strip()
        if not s or s.startswith("#"):
            continue
        toks = s.split()
        if len(toks) < 6:
            continue
        try:
            lat = float(toks[4])
            lon = float(toks[5])
        except ValueError:
            continue
        meta[toks[0]] = {
            "sta": toks[0], "net": toks[1], "chan": toks[2], "loc": toks[3],
            "lat": lat, "lon": lon,
        }
    return meta


def resolve_allowed_stations(args, meta: dict):
    """Devuelve set de nombres de estacion permitidos, o None si no hay filtro."""
    has_list = bool(args.stations or args.stations_file)
    has_bbox = any(v is not None for v in (args.lat_min, args.lat_max, args.lon_min, args.lon_max))
    if not has_list and not has_bbox:
        return None

    allowed = set(meta.keys())
    if has_list:
        explicit = set()
        if args.stations:
            explicit.update(s.strip() for s in args.stations.split(",") if s.strip())
        if args.stations_file:
            for ln in Path(args.stations_file).read_text(encoding="utf-8").splitlines():
                s = ln.strip()
                if s and not s.startswith("#"):
                    explicit.add(s.split()[0])
        allowed &= explicit

    if has_bbox:
        bbox_set = set()
        for sta, info in meta.items():
            if args.lat_min is not None and info["lat"] < args.lat_min:
                continue
            if args.lat_max is not None and info["lat"] > args.lat_max:
                continue
            if args.lon_min is not None and info["lon"] < args.lon_min:
                continue
            if args.lon_max is not None and info["lon"] > args.lon_max:
                continue
            bbox_set.add(sta)
        allowed &= bbox_set

    return allowed


def filter_sta_file(src: Path, dst: Path, allowed: set, sta_col: int) -> int:
    """Filtra pick_FP.sta (sta_col=2) o pickS.sta (sta_col=2) conservando comentarios."""
    kept = 0
    out = []
    for ln in src.read_text(encoding="utf-8", errors="replace").splitlines():
        s = ln.strip()
        if not s or s.startswith("#"):
            out.append(ln)
            continue
        toks = s.split()
        if len(toks) > sta_col and toks[sta_col] in allowed:
            out.append(ln)
            kept += 1
    dst.write_text("\n".join(out) + "\n", encoding="utf-8")
    return kept


def parse_pick_line(line: str):
    toks = line.strip().split()
    if len(toks) < 7 or not toks[0].isdigit():
        return None
    ts = toks[6]
    m = re.match(r"^(\d{4})(\d{2})(\d{2})(\d{2})(\d{2})(\d{2}(?:\.\d+)?)$", ts)
    if not m:
        return None
    y, mo, d, hh, mm = map(int, m.groups()[:5])
    sec = float(m.group(6))
    isec = int(sec)
    frac = sec - isec
    epoch = dt.datetime(y, mo, d, hh, mm, isec, tzinfo=dt.timezone.utc).timestamp() + frac
    scnl = toks[4].split(".")
    sta = scnl[0] if len(scnl) > 0 else ""
    phase = toks[10] if len(toks) > 10 else "P"
    wt_tok = toks[5]
    wt = int(wt_tok[-1]) if wt_tok and wt_tok[-1].isdigit() else 0
    return {"epoch": epoch, "sta": sta, "phase": phase.upper(), "wt": wt, "line": line.strip()}


def build_hyp2000_arc(ev: dict, tau_model: str = "iasp91") -> str:
    """Construye un HYP2000ARC canonico (197+197+114*2+114) desde JSONL de csnloc."""
    t0 = float(ev["t0"])
    tm = dt.datetime.fromtimestamp(int(t0), tz=dt.timezone.utc)
    frac_s = t0 - int(t0)
    s_100 = int(round((tm.second + frac_s) * 100.0))
    if s_100 >= 6000:
        s_100 -= 6000

    lat_g = math.degrees(math.atan(math.tan(math.radians(float(ev["lat"]))) / 0.993277))
    lat_dir = "N" if lat_g >= 0.0 else "S"
    lat_abs = abs(lat_g)
    lat_deg = int(lat_abs)
    lat_min_100 = int(round((lat_abs - lat_deg) * 6000.0))
    if lat_min_100 >= 6000:
        lat_deg += 1
        lat_min_100 -= 6000

    lon_g = float(ev["lon"])
    while lon_g <= -180.0:
        lon_g += 360.0
    while lon_g > 180.0:
        lon_g -= 360.0
    lon_dir = "E" if lon_g >= 0.0 else "W"
    lon_abs = abs(lon_g)
    lon_deg = int(lon_abs)
    lon_min_100 = int(round((lon_abs - lon_deg) * 6000.0))
    if lon_min_100 >= 6000:
        lon_deg += 1
        lon_min_100 -= 6000

    z_100 = int(round(float(ev["depth_km"]) * 100.0))
    nps = int(ev.get("nphases", len(ev.get("phases", []))))
    gap = int(round(float(ev.get("gap_deg", 0.0))))
    dmin = int(round(float(ev.get("dmin_km", 0.0))))
    rms_100 = int(round(float(ev.get("rms_sec", 0.0)) * 100.0))
    qid = int(ev.get("id", ev.get("event", 0))) % 2147000000
    ver = int(ev.get("version", 1))

    l1 = [" "] * 197
    hdr = (
        f"{tm.year:04d}{tm.month:02d}{tm.day:02d}{tm.hour:02d}{tm.minute:02d}{s_100:04d}"
        f"{lat_deg:02d}{lat_dir}{lat_min_100:04d}"
        f"{lon_deg:03d}{lon_dir}{lon_min_100:04d}{z_100:05d}"
    )
    l1[0:len(hdr)] = list(hdr)
    stats = f"{nps:3d}{gap:3d}{dmin:3d}{rms_100:4d}"
    l1[39:52] = list(stats)
    qid_s = f"{qid:010d}"
    l1[136:146] = list(qid_s)
    l1[161] = str(ver % 10)
    l1[174] = "A"
    ver_s = f"{ver:04d}"
    l1[178:182] = list(ver_s)
    vm = tau_model[:13]
    l1[182:182 + len(vm)] = list(vm)

    l2 = [" "] * 197
    l2[0:2] = ["$", "1"]
    out_lines = ["".join(l1), "".join(l2)]

    for ph in ev.get("phases", []):
        sta = ph.get("sta", "")[:5].ljust(5)
        net = ph.get("net", "")[:2].ljust(2)
        chan = ph.get("chan", "HHZ")[:3].ljust(3)
        loc = ph.get("loc", "--")
        if not loc.strip():
            loc = "--"
        loc = loc[:2].ljust(2)
        pchar = ph.get("phase", "P")[0].upper()
        if pchar not in ("P", "S"):
            pchar = "P"
        pt = float(ph["t_epoch"])
        ptm = dt.datetime.fromtimestamp(int(pt), tz=dt.timezone.utc)
        psec = ptm.second + (pt - int(pt))
        ts17 = f"{ptm.year:04d}{ptm.month:02d}{ptm.day:02d}{ptm.hour:02d}{ptm.minute:02d}{psec:05.2f}"

        pl = [" "] * 114
        pl[0:5] = list(sta)
        pl[5:7] = list(net)
        pl[9:12] = list(chan)
        pl[14] = pchar
        pl[16] = "4" if pchar == "S" else "0"
        pl[17:34] = list(ts17)
        if pchar == "S":
            s5 = f"{psec:05.2f}"
            pl[41:46] = list(s5)
            pl[46] = "S"
            pl[49] = "0"
        pl[111:113] = list(loc)
        out_lines.append("".join(pl))

        cl = [" "] * 114
        cl[0:5] = list(sta)
        cl[5:7] = list(net)
        cl[9:12] = list(chan)
        cl[104:106] = ["$", "1"]
        cl[111:113] = list(loc)
        out_lines.append("".join(cl))

    out_lines.append(" " * 114)
    return "\n".join(out_lines) + "\n"


def parse_hyp2000_arc(arc_text: str, fallback_ev: dict) -> dict:
    """Extrae hipocentro y fases P/S del ARC refinado hacia formato mag_io.c."""
    lines = arc_text.splitlines()
    if not lines:
        return fallback_ev
    l1 = lines[0]
    if len(l1) < 52:
        return fallback_ev

    y = int(l1[0:4])
    mo = int(l1[4:6])
    d = int(l1[6:8])
    hh = int(l1[8:10])
    mm = int(l1[10:12])
    s100 = int(l1[12:16])
    t0 = dt.datetime(y, mo, d, hh, mm, 0, tzinfo=dt.timezone.utc).timestamp() + s100 / 100.0

    lat_deg = int(l1[16:18])
    lat_dir = l1[18]
    lat_min = int(l1[19:23]) / 100.0
    lat = lat_deg + lat_min / 60.0
    if lat_dir == "S":
        lat = -lat

    lon_deg = int(l1[23:26])
    lon_dir = l1[26]
    lon_min = int(l1[27:31]) / 100.0
    lon = lon_deg + lon_min / 60.0
    if lon_dir == "W":
        lon = -lon

    depth = int(l1[31:36]) / 100.0
    nph = int(l1[39:42]) if l1[39:42].strip() else fallback_ev.get("nphases", 0)
    gap = float(l1[42:45]) if l1[42:45].strip() else fallback_ev.get("gap_deg", 0.0)
    rms = int(l1[48:52]) / 100.0 if l1[48:52].strip() else fallback_ev.get("rms_sec", 0.0)

    phases = []
    for ln in lines[2:]:
        if len(ln) < 113 or ln[0] == "$" or (len(ln) > 105 and ln[104:106] == "$1"):
            continue
        if not ln[0:5].strip():
            continue
        sta = ln[0:5].strip()
        net = ln[5:7].strip()
        chan = ln[9:12].strip()
        loc = ln[111:113].strip() or "--"
        pchar = ln[14].strip().upper()
        if pchar not in ("P", "S"):
            pchar = "S" if (len(ln) > 46 and ln[46].upper() == "S") else "P"
        try:
            py = int(ln[17:21])
            pm = int(ln[21:23])
            pd = int(ln[23:25])
            ph_h = int(ln[25:27])
            pmn = int(ln[27:29])
            if pchar == "S" and len(ln) > 46 and ln[41:46].strip():
                s_str = ln[41:46].strip()
                psec = float(s_str) if "." in s_str else int(s_str) / 100.0
            else:
                s_str = ln[29:34].strip()
                psec = float(s_str) if "." in s_str else int(s_str) / 100.0
            pt = dt.datetime(py, pm, pd, ph_h, pmn, 0, tzinfo=dt.timezone.utc).timestamp() + psec
        except ValueError:
            continue
        phases.append({
            "sta": sta, "net": net, "chan": chan, "loc": loc,
            "phase": pchar, "t_epoch": round(pt, 3),
        })

    return {
        "event": fallback_ev.get("event", fallback_ev.get("id", 0)),
        "id": fallback_ev.get("id", 0),
        "version": fallback_ev.get("version", 1),
        "t0": round(t0, 3),
        "t0_utc": fmt_iso(t0),
        "lat": round(lat, 4),
        "lon": round(lon, 4),
        "depth_km": round(depth, 2),
        "nphases": nph,
        "rms_sec": round(rms, 3),
        "gap_deg": round(gap, 1),
        "phases": phases,
    }


def extract_arc_from_stdout(txt: str) -> str:
    lines = txt.splitlines()
    for i, ln in enumerate(lines):
        if re.match(r"^\d{16}", ln) and len(ln) >= 136:
            return "\n".join(lines[i:]) + "\n"
    return txt


def run_cmd(cmd, cwd, env, log_path=None):
    t_s = time.time()
    res = subprocess.run(cmd, cwd=str(cwd), env=env, capture_output=True, text=True)
    dt_s = time.time() - t_s
    if log_path:
        Path(log_path).write_text(
            f"CMD: {' '.join(cmd)}\nRC: {res.returncode} ({dt_s:.2f}s)\n"
            f"--- STDERR ---\n{res.stderr}\n",
            encoding="utf-8",
        )
    return res, dt_s


def main():
    ap = argparse.ArgumentParser(description="Pipeline sismologico offline (SDS / wavestore)")
    ap.add_argument("--t0", required=True, help="Inicio UTC (YYYY-MM-DDTHH:MM:SS o epoch)")
    ap.add_argument("--t1", required=True, help="Fin UTC (YYYY-MM-DDTHH:MM:SS o epoch)")
    ap.add_argument("--source", choices=["sds", "store"], default="sds", help="Fuente de ondas")
    ap.add_argument("--root", default=None, help="Ruta raiz SDS o wavestore")
    ap.add_argument("--pickers", default="pick_fp,iquique",
                    help="Lista separada por comas: pick_fp,iquique,eqt,phasenet")
    ap.add_argument("--iquique-phases", choices=["S", "PS"], default="S",
                    help="Fases a tomar de pickml cuando se combina con pick_fp (default: S)")
    ap.add_argument("--dedup-sec", type=float, default=1.0,
                    help="Ventana de deduplicacion por (estacion, fase) en segundos")
    ap.add_argument("--locator", choices=["none", "hyp2000", "nlloc"], default="hyp2000",
                    help="Refinador hipocentral")
    ap.add_argument("--stations", default=None, help="Lista de estaciones separadas por coma (ej. FAR1,LMEL)")
    ap.add_argument("--stations-file", default=None, help="Archivo con nombres de estacion (uno por linea)")
    ap.add_argument("--lat-min", type=float, default=None, help="Latitud minima (grados)")
    ap.add_argument("--lat-max", type=float, default=None, help="Latitud maxima (grados)")
    ap.add_argument("--lon-min", type=float, default=None, help="Longitud minima (grados)")
    ap.add_argument("--lon-max", type=float, default=None, help="Longitud maxima (grados)")
    ap.add_argument("--out-dir", default=None, help="Directorio de salida")
    ap.add_argument("--keep-traces", action="store_true", help="Conservar archivos .traces intermedios")
    args = ap.parse_args()

    t0 = parse_time_utc(args.t0)
    t1 = parse_time_utc(args.t1)
    if t1 <= t0:
        sys.exit("Error: --t1 debe ser mayor que --t0")

    root = args.root or ("/mnt/sds/archive" if args.source == "sds" else str(REPO_ROOT / "run_working_v8" / "wstore"))
    if not os.path.isabs(root):
        root = str((REPO_ROOT / root).resolve())
    pickers = [p.strip().lower() for p in args.pickers.split(",") if p.strip()]
    stamp = dt.datetime.now(dt.timezone.utc).strftime("%Y%m%d_%H%M%S")
    out_dir = (Path(args.out_dir) if args.out_dir else (Path(__file__).resolve().parent / f"run_{stamp}")).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    (out_dir / "params").mkdir(exist_ok=True)
    (out_dir / "log").mkdir(exist_ok=True)
    (out_dir / "arcs").mkdir(exist_ok=True)

    env = os.environ.copy()
    env["EW_HOME"] = EW_HOME
    env["EW_VERSION"] = EW_VERSION
    env["EW_PARAMS"] = str(EW_PARAMS)
    env["EW_LOG"] = str(out_dir / "log")

    sta_meta = load_station_metadata(EW_PARAMS / "estaciones_107.txt")
    allowed = resolve_allowed_stations(args, sta_meta)
    if allowed is not None:
        if not allowed:
            sys.exit("Error: ninguna estacion cumple el filtro especificado.")
        print(f"[0/5] Filtro de estaciones activo: {len(allowed)}/{len(sta_meta)} estaciones "
              f"({', '.join(sorted(allowed)[:10])}{'...' if len(allowed) > 10 else ''})")
        fp_sta_path = out_dir / "params" / "pick_FP_filtered.sta"
        n_fp = filter_sta_file(EW_PARAMS / "pick_FP.sta", fp_sta_path, allowed, sta_col=2)
        fp_d_path = out_dir / "params" / "pick_FP_off.d"
        patch_d_file(EW_PARAMS / "pick_FP.d", fp_d_path, {"StaFile": '"pick_FP_filtered.sta"'})
        fp_cwd = out_dir / "params"
        picks_sta_path = out_dir / "params" / "pickS_filtered.sta"
        n_ps = filter_sta_file(EW_PARAMS / "pickS.sta", picks_sta_path, allowed, sta_col=2)
        print(f"      pick_FP.sta={n_fp} | pickS.sta={n_ps}")
    else:
        fp_sta_path = EW_PARAMS / "pick_FP.sta"
        fp_d_path = EW_PARAMS / "pick_FP.d"
        fp_cwd = EW_PARAMS
        picks_sta_path = EW_PARAMS / "pickS.sta"

    all_picks = []
    src_flag = "--sds" if args.source == "sds" else "--store"

    # 1. pick_FP (P)
    if "pick_fp" in pickers:
        if not WAVE2TRACES.exists():
            sys.exit(f"Falta binario {WAVE2TRACES}; compila con `make -C {WAVE2TRACES.parent}`")
        traces_file = out_dir / "wave_fp.traces"
        print(f"[1/5] Extrayendo ondas ({args.source}: {root}) -> {traces_file.name} ...")
        res, dt_w = run_cmd(
            [str(WAVE2TRACES), src_flag, root, "--sta", str(fp_sta_path),
             "--t0", f"{t0:.3f}", "--t1", f"{t1:.3f}", "--out", str(traces_file), "--chunk", "500"],
            REPO_ROOT, env, out_dir / "log" / "wave2traces.log",
        )
        if res.returncode != 0:
            sys.exit(f"wave2traces fallo ({res.returncode}): {res.stderr}")
        print(f"      {res.stderr.strip()} ({dt_w:.2f}s)")

        print("[2/5] Ejecutando pick_FP offline ...")
        res, dt_fp = run_cmd(
            [str(EW_BIN / "pick_FP"), str(fp_d_path), str(traces_file)],
            fp_cwd, env, out_dir / "log" / "pick_fp_run.log",
        )
        if res.returncode != 0:
            sys.exit(f"pick_FP fallo ({res.returncode}): {res.stderr.strip()}")
        fp_lines = []
        for ln in res.stdout.splitlines():
            pk = parse_pick_line(ln)
            if pk:
                fp_lines.append(pk["line"])
                all_picks.append(pk)
        (out_dir / "picks_fp.txt").write_text("\n".join(fp_lines) + ("\n" if fp_lines else ""), encoding="utf-8")
        print(f"      pick_FP: {len(fp_lines)} picks P ({dt_fp:.2f}s)")
        if not args.keep_traces and traces_file.exists():
            traces_file.unlink()

    # 2. pickml (iquique / eqt / phasenet)
    ml_pickers = [p for p in pickers if p in PICKML_CONFIGS]
    for mp in ml_pickers:
        src_d = EW_PARAMS / PICKML_CONFIGS[mp]
        off_d = out_dir / "params" / f"{mp}_offline.d"
        patch_d_file(src_d, off_d, {"PublishRing": "0", "StaFile": str(picks_sta_path)})
        ml_picks_path = out_dir / f"picks_{mp}.txt"
        ml_jsonl_path = out_dir / f"picks_{mp}.jsonl"
        ml_meta_path = out_dir / f"picks_{mp}.meta.json"
        print(f"[2/5] Ejecutando pickml ({mp}) sobre {args.source} ...")
        res, dt_ml = run_cmd(
            [str(EW_BIN / "pickml"), str(off_d), src_flag, root,
             "--t0", f"{t0:.3f}", "--t1", f"{t1:.3f}",
             "--picks-out", str(ml_picks_path),
             "--out", str(ml_jsonl_path),
             "--meta", str(ml_meta_path), "--stats"],
            EW_PARAMS, env, out_dir / "log" / f"pickml_{mp}_run.log",
        )
        if res.returncode != 0:
            print(f"      AVISO pickml ({mp}) rc={res.returncode}: {res.stderr.strip()}")
            continue
        keep_phases = ("S",) if ("pick_fp" in pickers and mp == "iquique" and args.iquique_phases == "S") else ("P", "S")
        cnt = 0
        if ml_picks_path.exists():
            for ln in ml_picks_path.read_text(encoding="utf-8").splitlines():
                pk = parse_pick_line(ln)
                if pk and pk["phase"] in keep_phases:
                    all_picks.append(pk)
                    cnt += 1
        print(f"      pickml ({mp}): {cnt} picks conservados (fases={','.join(keep_phases)}, {dt_ml:.2f}s)")

    all_picks.sort(key=lambda x: (x["epoch"], x["sta"], x["phase"]))
    merged = []
    last_by_key = {}
    for pk in all_picks:
        k = (pk["sta"], pk["phase"])
        prev = last_by_key.get(k)
        if prev is not None and (pk["epoch"] - prev["epoch"]) < args.dedup_sec:
            continue
        last_by_key[k] = pk
        merged.append(pk)

    merged_path = out_dir / "picks_merged.txt"
    merged_path.write_text("\n".join(p["line"] for p in merged) + ("\n" if merged else ""), encoding="utf-8")
    print(f"[3/5] Picks combinados: {len(merged)} -> {merged_path.name}")
    if not merged:
        print("Sin picks en la ventana; pipeline terminado.")
        return

    # 3. csnloc offline
    print("[3/5] Asociando y localizando con csnloc ...")
    res, dt_loc = run_cmd(
        [str(EW_BIN / "csnloc"), str(EW_PARAMS / "csnloc.d"), str(merged_path)],
        EW_PARAMS, env, out_dir / "log" / "csnloc_run.log",
    )
    if res.returncode != 0:
        sys.exit(f"csnloc fallo ({res.returncode}): {res.stderr}")
    (out_dir / "csnloc.jsonl").write_text(res.stdout, encoding="utf-8")
    events = [json.loads(ln) for ln in res.stdout.splitlines() if ln.strip()]
    print(f"      csnloc: {len(events)} evento(s) ({dt_loc:.2f}s)")
    if not events:
        print("Sin eventos asociados; pipeline terminado.")
        return

    # 4. Refinamiento configurable (hyp2000 / nlloc)
    hypos_for_mags = []
    if args.locator == "none":
        hypos_for_mags = events
    else:
        print(f"[4/5] Refinando {len(events)} evento(s) con {args.locator} ...")
        for idx, ev in enumerate(events):
            ev_id = ev.get("id", idx)
            arc_in = out_dir / "arcs" / f"ev_{ev_id}.arc"
            arc_in.write_text(build_hyp2000_arc(ev), encoding="utf-8")
            if args.locator == "hyp2000":
                loc_bin = EW_BIN / "hyp2000_ring"
                loc_d = EW_PARAMS / "hyp2000_ring.d"
                loc_cwd = REPO_ROOT / "run_working_v8" / "hyp2000_ring"
            else:
                loc_bin = EW_BIN / "nlloc_ring"
                loc_d = EW_PARAMS / "nlloc_ring.d"
                loc_cwd = REPO_ROOT / "run_working_v8" / "nlloc_ring"
            loc_cwd.mkdir(parents=True, exist_ok=True)
            res, _ = run_cmd(
                [str(loc_bin), str(loc_d), str(arc_in)],
                loc_cwd, env, out_dir / "log" / f"refine_{ev_id}.log",
            )
            arc_txt = extract_arc_from_stdout(res.stdout) if res.returncode == 0 else ""
            if res.returncode == 0 and len(arc_txt.splitlines()) >= 3:
                (out_dir / "arcs" / f"ev_{ev_id}.ref.arc").write_text(arc_txt, encoding="utf-8")
                ref_ev = parse_hyp2000_arc(arc_txt, ev)
                ref_ev["refined_by"] = args.locator
                hypos_for_mags.append(ref_ev)
            else:
                ev_fb = dict(ev)
                ev_fb["refined_by"] = "csnloc_fallback"
                hypos_for_mags.append(ev_fb)

    hypos_path = out_dir / "hypos_for_mags.jsonl"
    hypos_path.write_text("\n".join(json.dumps(e) for e in hypos_for_mags) + "\n", encoding="utf-8")

    # 5. Magnitudes con csnmags (usando trazas 3C de wave2traces para evitar bug sds_get)
    print("[5/5] Extrayendo trazas 3C y calculando magnitudes con csnmags ...")
    mag_stas = {}
    for ev in hypos_for_mags:
        for ph in ev.get("phases", []):
            s = ph["sta"]
            if s not in mag_stas:
                info = sta_meta.get(s, {})
                net = ph.get("net") or info.get("net", "")
                loc = ph.get("loc") or info.get("loc", "--")
                ch = info.get("chan") or ph.get("chan", "HHZ")
                pref = ch[:2] if len(ch) >= 2 else "HH"
                mag_stas[s] = (net, loc, pref)

    mag_sta_file = out_dir / "params" / "mag_3c.sta"
    sta_lines = []
    pin = 0
    for s, (net, loc, pref) in sorted(mag_stas.items()):
        for c in ("Z", "N", "E"):
            sta_lines.append(f"1 {pin} {s} {pref}{c} {net} {loc}")
            pin += 1
    mag_sta_file.write_text("\n".join(sta_lines) + "\n", encoding="utf-8")

    mag_t0 = min(ev["t0"] for ev in hypos_for_mags) - 30.0
    mag_t1 = max(ev["t0"] for ev in hypos_for_mags) + 700.0
    mag_traces = out_dir / "mags_3c.traces"
    res, dt_mw = run_cmd(
        [str(WAVE2TRACES), src_flag, root, "--sta", str(mag_sta_file),
         "--t0", f"{mag_t0:.3f}", "--t1", f"{mag_t1:.3f}", "--out", str(mag_traces), "--chunk", "500"],
        REPO_ROOT, env, out_dir / "log" / "wave2traces_mags.log",
    )
    if res.returncode != 0:
        print(f"      AVISO wave2traces (mags) rc={res.returncode}: {res.stderr.strip()}")

    mags_path = out_dir / "mags.jsonl"
    res, dt_mag = run_cmd(
        [str(EW_BIN / "csnmags"), str(EW_PARAMS / "csnmags.d"), str(hypos_path), str(mag_traces), "--out", str(mags_path)],
        EW_PARAMS, env, out_dir / "log" / "csnmags_run.log",
    )
    if res.returncode != 0:
        print(f"      AVISO csnmags rc={res.returncode}: {res.stderr.strip()}")
    if not args.keep_traces and mag_traces.exists():
        mag_traces.unlink()

    mags_by_id = {}
    if mags_path.exists():
        for ln in mags_path.read_text(encoding="utf-8").splitlines():
            if ln.strip():
                m = json.loads(ln)
                mags_by_id[str(m.get("event", ""))] = m

    catalog = []
    for ev in hypos_for_mags:
        eid = str(ev.get("id", ev.get("event", "")))
        m = mags_by_id.get(eid, {})
        catalog.append({
            "event": eid,
            "t0_utc": ev.get("t0_utc", fmt_iso(ev["t0"])),
            "lat": ev["lat"],
            "lon": ev["lon"],
            "depth_km": ev["depth_km"],
            "nphases": ev["nphases"],
            "rms_sec": ev["rms_sec"],
            "gap_deg": ev["gap_deg"],
            "locator": ev.get("refined_by", "csnloc"),
            "ML": m.get("ML"), "nML": m.get("nML", 0),
            "Mwp": m.get("Mwp"), "nMwp": m.get("nMwp", 0),
            "Mb": m.get("Mb"), "nMb": m.get("nMb", 0),
            "Ms": m.get("Ms"), "nMs": m.get("nMs", 0),
        })

    (out_dir / "catalog.jsonl").write_text("\n".join(json.dumps(r) for r in catalog) + "\n", encoding="utf-8")
    with open(out_dir / "catalog.csv", "w", newline="", encoding="utf-8") as f:
        w = csv.DictWriter(f, fieldnames=list(catalog[0].keys()))
        w.writeheader()
        w.writerows(catalog)

    print("\n=== RESULTADOS ===")
    print(f"{'ID':>6} {'T0_UTC':<24} {'LAT':>8} {'LON':>9} {'Z[km]':>6} {'NPH':>4} {'RMS':>5} {'GAP':>5} {'LOC':<10} {'ML':>5} {'Mwp':>5}")
    for r in catalog:
        ml_s = f"{r['ML']:.2f}" if r["ML"] is not None else "-"
        mwp_s = f"{r['Mwp']:.2f}" if r["Mwp"] is not None else "-"
        print(f"{r['event']:>6} {r['t0_utc']:<24} {r['lat']:8.4f} {r['lon']:9.4f} {r['depth_km']:6.1f} "
              f"{r['nphases']:4d} {r['rms_sec']:5.2f} {r['gap_deg']:5.1f} {r['locator']:<10} {ml_s:>5} {mwp_s:>5}")
    print(f"\nSalida completa en: {out_dir}")


if __name__ == "__main__":
    main()
