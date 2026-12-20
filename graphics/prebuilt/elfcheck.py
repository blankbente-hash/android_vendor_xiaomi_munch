"""Check the extra vendor ELF files against the ROM and the runtime APEX."""
import functools
from pathlib import Path
import re
import subprocess as sp
import tempfile
import zipfile

STOCK = Path.home()/".cache/munch-caf-build/caf_build"
HERE = Path(__file__).resolve().parent
REF = HERE/"cache/rom"
REF.mkdir(parents=True, exist_ok=True)


def get(image, path):
    data = sp.check_output(["debugfs","-R","cat /"+str(path),image],stderr=sp.DEVNULL)
    if not data:
        raise ValueError(f"missing or empty {path} in {image}")
    return data


@functools.lru_cache(None)
def info(path):
    result = sp.check_output(["readelf","-dW","--dyn-syms",path],text=True)
    needed = re.findall(r"Shared library: \[(.*?)\]", result)
    provides, requires = set(), set()
    for line in result.splitlines():
        parts = line.replace("<OS specific>: 10","IFUNC").split()
        if len(parts) < 8 or not parts[0].endswith(":") or parts[4] not in ("WEAK","GLOBAL"):
            continue
        sym = parts[7].split("@")[0]
        if parts[6] != "UND":
            provides.add(sym)
        elif parts[4] == "GLOBAL":
            requires.add(sym)
    return needed, provides, requires


def runtime():
    apex = REF/"runtime.img"
    if not apex.exists():
        with tempfile.TemporaryDirectory() as d:
            pkg = Path(d)/"runtime.apex"
            pkg.write_bytes(get(STOCK/"system.img","system/apex/com.android.runtime.apex"))
            with zipfile.ZipFile(pkg) as z:
                apex.write_bytes(z.read("apex_payload.img"))
    return apex


def lookup(directory, arch, lib):
    if not re.fullmatch(r"[a-zA-Z0-9_+@.-]+",lib):
        raise ValueError(lib)
    path = directory/arch/lib
    if path.is_file():
        return path
    path = REF/arch/lib
    if not path.exists():
        path.parent.mkdir(exist_ok=True)
        for img, prefix in [(STOCK/"vendor.img",""), (STOCK/"system.img","system/"),
                            (runtime(),"")]:
            try:
                data = get(img, prefix+arch+("/bionic/" if img.name=="runtime.img" else "/")+lib)
            except ValueError:
                continue
            if data.startswith(b"\x7fELF"):
                path.write_bytes(data)
                break
        else:
            return None
    return path


def audit(directory):
    problems = []
    public = set(get(STOCK/"system.img", "system/etc/llndk.libraries.txt").decode().splitlines())
    vendor = {}
    for arch in ("lib", "lib64"):
        listing = sp.check_output(["debugfs", "-R", "ls -p /"+arch, STOCK/"vendor.img"],
                                  stderr=sp.DEVNULL, text=True)
        vendor[arch] = {row.split("/")[5] for row in listing.splitlines() if row.count("/") >= 7}

    def dependency_symbols(path, arch, seen):
        key = path.resolve()
        if key in seen:
            return set()
        seen.add(key)
        needed, provided, _ = info(path)
        result = set(provided)
        for name in needed:
            dep = lookup(directory, arch, name)
            if not dep:
                problems.append(f"{arch}/{path.name} missing {name}")
                continue
            result |= dependency_symbols(dep, arch, seen)
        return result

    for path in sorted(directory.rglob("*")):
        if not path.is_file() or path.relative_to(directory).parts[0] not in ("lib","lib64","bin"):
            continue
        arch = "lib" if path.relative_to(directory).parts[0] == "lib" else "lib64"
        data = path.read_bytes()[:20]
        if data[:4] != b"\x7fELF" or (data[4], data[18]) != ((1,40) if arch=="lib" else (2,183)):
            problems.append(f"{path.name} unexpected ELF architecture")
            continue
        needed, _, required = info(path)
        supplied = set()
        seen = {path.resolve()}
        for name in needed:
            if (name not in public and name not in vendor[arch]
                    and not (directory/arch/name).is_file()):
                problems.append(f"{arch}/{path.name} cannot access system-only {name}")
                continue
            dep = lookup(directory,arch,name)
            if not dep:
                problems.append(f"{arch}/{path.name} missing {name}")
            else:
                supplied |= dependency_symbols(dep, arch, seen)
        missing = sorted(required-supplied)
        if missing:
            problems.append(f"{arch}/{path.name} {len(missing)} unresolved symbols: {missing[:6]}")
    return problems


if __name__ == "__main__":
    import sys
    issues = audit(Path(sys.argv[1]))
    for issue in issues:
        print(issue)
    raise SystemExit(bool(issues))
