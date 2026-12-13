#!/usr/bin/env python3
"""Genere catalog.json a partir du dossier apps/.

Chaque sous-dossier de apps/ est une appli :
  apps/<id>/*            -> installe dans sdmc:/switch/<id>/
  apps/<id>/sd/...       -> installe a la racine de la SD (meme chemin relatif)
  apps/<id>/info.json    -> (optionnel) {"name", "author", "version", "description", "category"}
  apps/<id>/icon.jpg|png -> (optionnel) icone affichee dans NolekStore ; sinon celle du .nro

Le nom, l'auteur et la version sont lus automatiquement dans le .nro (NACP)
quand info.json ne les donne pas.
"""
import hashlib
import json
import os
import struct
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
APPS = os.path.join(ROOT, "apps")
SKIP = {"info.json", ".DS_Store", ".gitkeep", "icon.jpg", "icon.png"}
ICONS = os.path.join(ROOT, "icons")


def git_ref():
    if os.environ.get("GITHUB_SHA"):
        return os.environ["GITHUB_SHA"]
    try:
        return subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=ROOT, text=True).strip()
    except Exception:
        return "main"


def repo_slug():
    if os.environ.get("GITHUB_REPOSITORY"):
        return os.environ["GITHUB_REPOSITORY"]
    return "Nolek0/NolekStore"


def read_assets(path):
    """Renvoie (octets de l'icone JPEG, octets de la NACP) d'un .nro."""
    with open(path, "rb") as f:
        data = f.read()
    if data[0x10:0x14] != b"NRO0":
        return None, None
    size = struct.unpack_from("<I", data, 0x18)[0]
    if data[size:size + 4] != b"ASET":
        return None, None
    icon_off, icon_size, nacp_off, nacp_size = struct.unpack_from("<QQQQ", data, size + 0x8)
    icon = data[size + icon_off: size + icon_off + icon_size] if icon_size else None
    nacp = data[size + nacp_off: size + nacp_off + nacp_size] if nacp_size >= 0x4000 else None
    return icon, nacp


def read_nacp(path):
    """Renvoie (nom, auteur, version) depuis la NACP d'un .nro, ou None."""
    try:
        nacp = read_assets(path)[1]
        if nacp is None:
            return None
        cstr = lambda b: b.split(b"\0", 1)[0].decode("utf-8", "replace").strip()
        name = author = ""
        for i in range(16):  # premiere langue non vide
            entry = nacp[i * 0x300:(i + 1) * 0x300]
            if cstr(entry[:0x200]):
                name, author = cstr(entry[:0x200]), cstr(entry[0x200:0x300])
                break
        return name, author, cstr(nacp[0x3060:0x3070])
    except Exception:
        return None


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def build():
    ref, slug = git_ref(), repo_slug()
    apps = []
    for app_id in sorted(os.listdir(APPS), key=str.lower):
        app_dir = os.path.join(APPS, app_id)
        if not os.path.isdir(app_dir) or app_id.startswith("."):
            continue

        info = {}
        info_path = os.path.join(app_dir, "info.json")
        if os.path.exists(info_path):
            with open(info_path, encoding="utf-8") as f:
                info = json.load(f)

        files, nacp, total, first_nro = [], None, 0, None
        for dirpath, dirnames, filenames in os.walk(app_dir):
            dirnames[:] = sorted(d for d in dirnames if not d.startswith("."))
            for fn in sorted(filenames):
                if fn in SKIP or fn.startswith("."):
                    continue
                full = os.path.join(dirpath, fn)
                rel = os.path.relpath(full, app_dir).replace(os.sep, "/")
                if rel.startswith("sd/"):
                    dest = "/" + rel[3:]
                else:
                    dest = f"/switch/{app_id}/{rel}"
                size = os.path.getsize(full)
                total += size
                repo_path = os.path.relpath(full, ROOT).replace(os.sep, "/")
                files.append({
                    "url": f"https://raw.githubusercontent.com/{slug}/{ref}/{repo_path}",
                    "path": dest,
                    "size": size,
                    "sha256": sha256(full),
                })
                if fn.lower().endswith(".nro") and first_nro is None:
                    first_nro = full
                    nacp = read_nacp(full)

        if not files:
            continue
        n_name, n_author, n_version = nacp or ("", "", "")
        app_hash = hashlib.sha256("".join(f["sha256"] + f["path"] for f in files).encode()).hexdigest()
        icon = None
        for name in ("icon.jpg", "icon.png"):
            p = os.path.join(app_dir, name)
            if os.path.exists(p):
                repo_path = os.path.relpath(p, ROOT).replace(os.sep, "/")
                icon = {"url": f"https://raw.githubusercontent.com/{slug}/{ref}/{repo_path}", "sha256": sha256(p)}
                break
        if icon is None and first_nro:
            data = read_assets(first_nro)[0]
            if data:
                os.makedirs(ICONS, exist_ok=True)
                p = os.path.join(ICONS, f"{app_id}.jpg")
                with open(p, "wb") as f:
                    f.write(data)
                h = sha256(p)
                # extraite par le workflow : servie depuis main, ?v= evite le cache
                icon = {"url": f"https://raw.githubusercontent.com/{slug}/main/icons/{app_id}.jpg?v={h[:12]}", "sha256": h}

        apps.append({
            "id": app_id,
            "name": info.get("name") or n_name or app_id,
            "author": info.get("author") or n_author or "?",
            "version": info.get("version") or n_version or "?",
            "category": info.get("category", "Homebrew"),
            "description": info.get("description", ""),
            "size": total,
            "icon": icon,
            "hash": app_hash,
            "files": files,
        })

    catalog = {"repo": slug, "apps": apps}
    with open(os.path.join(ROOT, "catalog.json"), "w", encoding="utf-8") as f:
        json.dump(catalog, f, ensure_ascii=False, indent=2)
        f.write("\n")
    print(f"catalog.json : {len(apps)} appli(s), ref {ref[:7]}")


if __name__ == "__main__":
    sys.exit(build())
