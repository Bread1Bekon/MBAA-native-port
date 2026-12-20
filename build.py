#!/usr/bin/env python3
"""Build the Switch port in one step.

    python build.py "C:\\path\\to\\MELTY BLOOD Actress Again Current Code"
    python build.py                       (looks for the game in your Steam libraries)
    python build.py --sd E:\\              (writes straight to the SD card instead of ./out)

What it does:
  1. checks the game folder (read only, nothing in it is ever changed),
  2. translates MBAA.exe to C            (needs the Python package "capstone"; installed into build/venv if missing),
  3. compiles everything for the Switch   (needs Docker; uses the official devkitpro/devkita64 image),
  4. puts mbaacc.nro and the game's data files into <out>/switch/mbaacc/.

Copy the resulting "switch" folder to the root of your SD card. The result contains code and data from your copy of
the game: it is for your own use only, do not pass it on.

Works the same on Windows, Linux and macOS. Needs Python 3.8 or newer and nothing outside the standard library.
"""
import argparse, hashlib, os, re, shutil, subprocess, sys, time
from pathlib import Path

ROOT = Path(__file__).resolve().parent
GAME_NAME = 'MELTY BLOOD Actress Again Current Code'
# The port contains addresses inside this exact executable (menu state, key table, pause flag) and hand-translated
# versions of the shaders in its archives. Another build of the game will not work without changes to the port.
KNOWN_EXE = {'11270cf2da851054aa6c1bff309d50b042429abd936dca5df833bcd1de5e6c46'}
ARCHIVES = ['%04d.p' % i for i in range(9)]
DATA_DIRS = ['dat', 'Movie']                      # read-only game data
SAVE_DIRS = ['System', 'ReplayVS', 'RepDummy']    # the game writes here: never overwrite what is already on the card
IMAGE = 'devkitpro/devkita64'
CAPSTONE = 'capstone==5.0.9'                      # the version the translator was developed with


class Fail(Exception):
    pass


def say(msg=''):
    print(msg, flush=True)


def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for block in iter(lambda: f.read(1 << 20), b''):
            h.update(block)
    return h.hexdigest()


# ---- 1. the game ------------------------------------------------------------------------------------------------
def steam_roots():
    roots = []
    if os.name == 'nt':
        try:
            import winreg
            for hive, key, val in ((winreg.HKEY_CURRENT_USER, r'Software\Valve\Steam', 'SteamPath'),
                                   (winreg.HKEY_LOCAL_MACHINE, r'SOFTWARE\WOW6432Node\Valve\Steam', 'InstallPath')):
                try:
                    with winreg.OpenKey(hive, key) as k:
                        roots.append(Path(winreg.QueryValueEx(k, val)[0]))
                except OSError:
                    pass
        except ImportError:
            pass
        for env in ('ProgramFiles(x86)', 'ProgramFiles'):
            if os.environ.get(env):
                roots.append(Path(os.environ[env]) / 'Steam')
    else:
        home = Path.home()
        roots += [home / '.steam/steam', home / '.local/share/Steam', home / '.steam/debian-installation',
                  home / '.var/app/com.valvesoftware.Steam/.local/share/Steam',
                  home / 'Library/Application Support/Steam']
    return roots


def find_game():
    """Every Steam library on this machine that has the game."""
    found = []
    for root in steam_roots():
        libs = [root]
        try:
            text = (root / 'steamapps' / 'libraryfolders.vdf').read_text(encoding='utf-8', errors='replace')
            libs += [Path(p.replace('\\\\', '\\')) for p in re.findall(r'"path"\s+"([^"]+)"', text)]
        except OSError:
            pass
        for lib in libs:
            game = lib / 'steamapps' / 'common' / GAME_NAME
            try:
                if (game / 'MBAA.exe').is_file() and game.resolve() not in [g.resolve() for g in found]:
                    found.append(game)
            except OSError:
                pass
    return found


def check_game(game, force):
    if not (game / 'MBAA.exe').is_file():
        raise Fail(f'No MBAA.exe in "{game}".\nGive the folder that contains MBAA.exe and 0000.p ... 0008.p.')
    missing = [n for n in ARCHIVES if not (game / n).is_file()] + [d for d in DATA_DIRS if not (game / d).is_dir()]
    if missing:
        raise Fail(f'"{game}" is missing: {", ".join(missing)}.\n'
                   'Let Steam verify the game files (Properties > Installed Files) and try again.')
    digest = sha256(game / 'MBAA.exe')
    if digest not in KNOWN_EXE:
        msg = (f'MBAA.exe in "{game}" is not the build this port was made for.\n'
               f'  its SHA-256: {digest}\n'
               '  The port relies on addresses inside the executable, so a different build will most likely crash.')
        if not force:
            raise Fail(msg + '\n  Use --force to try anyway.')
        say('WARNING: ' + msg + '\n  Continuing because of --force.')
    return digest


# ---- 2. MBAA.exe -> C --------------------------------------------------------------------------------------------
def has_capstone(py):
    try:
        return subprocess.run([str(py), '-c', 'import capstone'], stdout=subprocess.DEVNULL,
                              stderr=subprocess.DEVNULL).returncode == 0
    except OSError:
        return False


def python_with_capstone():
    sub = ('Scripts', 'python.exe') if os.name == 'nt' else ('bin', 'python')
    own = ROOT / 'build' / 'venv' / sub[0] / sub[1]
    for py in (Path(sys.executable), ROOT / 'tools' / 'venv' / sub[0] / sub[1], own):
        if py.is_file() and has_capstone(py):
            return py
    say('   installing the "capstone" disassembler into build/venv (one time, needs the internet) ...')
    try:
        if not own.is_file():
            import venv
            venv.EnvBuilder(with_pip=True).create(str(ROOT / 'build' / 'venv'))
        subprocess.run([str(own), '-m', 'pip', 'install', '--quiet', '--disable-pip-version-check', CAPSTONE], check=True)
    except Exception as e:
        raise Fail(f'Could not install capstone automatically ({e}).\n'
                   f'Install it yourself and run this again:   "{sys.executable}" -m pip install {CAPSTONE}\n'
                   '(On Debian/Ubuntu the venv module is a separate package: python3-venv.)')
    if not has_capstone(own):
        raise Fail('capstone was installed into build/venv but cannot be imported there.')
    return own


def generate(game, digest):
    """Translate the executable. Unchanged output files keep their timestamps, so nothing is recompiled for nothing."""
    build, gen = ROOT / 'build', ROOT / 'gen'
    build.mkdir(exist_ok=True)
    scripts = [ROOT / 'tools' / 'recomp' / n for n in ('analyze.py', 'emit.py')]
    stamp_file = build / 'gen.stamp'
    stamp = '\n'.join([digest] + [sha256(s) for s in scripts])
    if stamp_file.is_file() and stamp_file.read_text() == stamp and (gen / 'ftable.c').is_file():
        say('   already up to date')
        return
    py = python_with_capstone()
    say('   finding the code in MBAA.exe ...')
    t = time.time()
    with open(build / 'analysis.txt', 'w') as log:
        r = subprocess.run([str(py), str(scripts[0]), str(game / 'MBAA.exe'), str(build / 'analysis.pkl')],
                           cwd=str(ROOT), stdout=log, stderr=subprocess.PIPE, text=True)
    if r.returncode:
        raise Fail('analyze.py failed:\n' + r.stderr[-2000:])
    say(f'   translating it to C ... (analysis took {time.time() - t:.0f} s)')
    t = time.time()
    tmp = build / 'gen.new'
    shutil.rmtree(tmp, ignore_errors=True)
    tmp.mkdir()
    r = subprocess.run([str(py), str(scripts[1]), str(build / 'analysis.pkl'), str(tmp)], cwd=str(ROOT),
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    (build / 'emit.txt').write_text(r.stdout)
    if r.returncode:
        raise Fail('emit.py failed:\n' + r.stdout[-2000:])
    gen.mkdir(exist_ok=True)
    new = {p.name for p in tmp.iterdir()}
    changed = 0
    for old in gen.iterdir():
        if old.name not in new:
            old.unlink()
    for name in sorted(new):
        src, dst = tmp / name, gen / name
        if not dst.is_file() or src.read_bytes() != dst.read_bytes():
            shutil.copyfile(src, dst)
            changed += 1
    shutil.rmtree(tmp, ignore_errors=True)
    stamp_file.write_text(stamp)
    say(f'   {len(new)} files in gen/, {changed} new or changed (took {time.time() - t:.0f} s)')


# ---- 3. compile ----------------------------------------------------------------------------------------------------
def docker_ready():
    exe = shutil.which('docker')
    if not exe:
        raise Fail('Docker was not found.\n'
                   '  Windows / macOS: install Docker Desktop (https://www.docker.com/products/docker-desktop/) and start it.\n'
                   '  Linux: install your distribution\'s docker package and add yourself to the "docker" group.\n'
                   'If you have devkitPro installed instead, see "Building without Docker" in the README.')
    r = subprocess.run([exe, 'version', '--format', '{{.Server.Version}}'], stdout=subprocess.PIPE,
                       stderr=subprocess.PIPE, text=True)
    if r.returncode:
        raise Fail('Docker is installed but not running (or you may not use it):\n  ' +
                   (r.stderr.strip().splitlines() or ['no answer from the Docker engine'])[-1] +
                   '\nStart Docker Desktop / the docker service and run this again.')
    return exe


def compile_switch(jobs):
    docker = docker_ready()
    have = subprocess.run([docker, 'image', 'inspect', IMAGE], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    if have.returncode:
        say(f'   downloading the {IMAGE} toolchain image (one time, about 1 GB) ...')
        if subprocess.run([docker, 'pull', IMAGE]).returncode:
            raise Fail(f'Could not download the Docker image {IMAGE}.')
    cmd = [docker, 'run', '--rm']
    if os.name != 'nt' and hasattr(os, 'getuid'):
        cmd += ['-u', f'{os.getuid()}:{os.getgid()}']        # so the files it writes belong to you
    cmd += ['-v', f'{ROOT}:/src', '-w', '/src', IMAGE, 'make', '-f', 'Makefile.switch', f'-j{jobs}']
    total = len(list((ROOT / 'gen').glob('*.c'))) + len(list((ROOT / 'runtime').glob('*.c'))) + 3
    log_path = ROOT / 'build' / 'switch_build.log'
    done, tail, t = 0, [], time.time()
    with open(log_path, 'w', encoding='utf-8', errors='replace') as log:
        p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace')
        for line in p.stdout:
            log.write(line)
            tail = (tail + [line.rstrip()])[-25:]
            m = re.search(r' -c (\S+) -o ', line)
            if m:
                done += 1
                say(f'   [{done}/{total}] {Path(m.group(1)).name}')
            elif re.search(r'\b(error|warning):', line):
                say('   ' + line.rstrip()[:300])
        p.wait()
    if p.returncode:
        raise Fail('The Switch build failed. Last lines (full log: build/switch_build.log):\n  ' + '\n  '.join(tail[-12:]))
    nro = ROOT / 'mbaa.nro'
    if not nro.is_file():
        raise Fail('The build finished but mbaa.nro is missing; see build/switch_build.log.')
    say(f'   mbaa.nro: {nro.stat().st_size / 1e6:.1f} MB' + (f', {done} files compiled in {time.time() - t:.0f} s' if done else ' (nothing needed recompiling)'))
    return nro


# ---- 4. the folder for the SD card -----------------------------------------------------------------------------------
def tree(src):
    return sorted(p for p in src.rglob('*') if p.is_file())


def package(game, nro, dest_root, with_data):
    dest = dest_root / 'switch' / 'mbaacc'
    plan = [(nro, dest / 'mbaacc.nro', True)]                       # (from, to, replace if different)
    if with_data:
        plan += [(game / n, dest / n, True) for n in ['MBAA.exe'] + ARCHIVES]
        for d in DATA_DIRS:
            plan += [(f, dest / d / f.relative_to(game / d), True) for f in tree(game / d)]
        for d in SAVE_DIRS:
            if (game / d).is_dir():
                plan += [(f, dest / d / f.relative_to(game / d), False) for f in tree(game / d)]
    todo = []
    for src, dst, replace in plan:
        if not dst.exists():
            todo.append((src, dst))
        elif replace and (dst.stat().st_size != src.stat().st_size or (src is nro and sha256(dst) != sha256(src))):
            todo.append((src, dst))
    need = sum(s.stat().st_size for s, _ in todo)
    dest.mkdir(parents=True, exist_ok=True)
    free = shutil.disk_usage(str(dest)).free
    if need > free:
        raise Fail(f'Not enough space in "{dest_root}": {need / 1e9:.2f} GB to copy, {free / 1e9:.2f} GB free.')
    say(f'   {len(todo)} of {len(plan)} files to copy ({need / 1e9:.2f} GB) into {dest}')
    copied, last = 0, time.time()
    for src, dst in todo:
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(src, dst)
        copied += src.stat().st_size
        if time.time() - last > 5:
            last = time.time()
            say(f'   ... {copied / 1e9:.2f} of {need / 1e9:.2f} GB')
    for d in SAVE_DIRS if with_data else []:
        (dest / d).mkdir(exist_ok=True)                              # the game expects these folders to exist
    return dest


def main():
    ap = argparse.ArgumentParser(description='Build the MBAACC Switch port from your own copy of the game.')
    ap.add_argument('game', nargs='?', help='folder of the Steam game (the one with MBAA.exe); found automatically if left out')
    ap.add_argument('--out', default=str(ROOT / 'out'), help='where to put the "switch" folder (default: ./out)')
    ap.add_argument('--sd', help='root of the SD card, e.g. E:\\ or /media/you/SWITCH: write there instead of --out')
    ap.add_argument('--nro-only', action='store_true', help='only (re)build and copy mbaacc.nro, leave the game data alone')
    ap.add_argument('--skip-compile', action='store_true', help='do not run Docker; package the mbaa.nro that is already there')
    ap.add_argument('--jobs', type=int, default=max(1, min(4, os.cpu_count() or 2)), help='parallel compiler jobs (default: up to 4; each needs about 1 GB of memory)')
    ap.add_argument('--force', action='store_true', help='continue with an MBAA.exe the port was not made for')
    a = ap.parse_args()
    t0 = time.time()
    try:
        say('[1/4] game files')
        if a.game:
            game = Path(a.game).expanduser()
        else:
            found = find_game()
            if not found:
                raise Fail('Could not find the game in a Steam library on this computer.\n'
                           f'Run:  python build.py "path to the {GAME_NAME} folder"')
            game = found[0]
        digest = check_game(game, a.force)
        say(f'   {game}')
        dest_root = Path(a.sd or a.out).expanduser()
        if a.sd and not dest_root.is_dir():
            raise Fail(f'--sd "{dest_root}" is not a folder. Give the root of the mounted SD card.')
        if game.resolve() in [dest_root.resolve()] + list(dest_root.resolve().parents):
            raise Fail('The output folder is inside the game folder. Choose another --out.')

        say('[2/4] translating MBAA.exe to C')
        generate(game, digest)

        say('[3/4] compiling for Switch')
        if a.skip_compile:
            nro = ROOT / 'mbaa.nro'
            if not nro.is_file():
                raise Fail('--skip-compile was given but there is no mbaa.nro yet.')
            say('   skipped; using the existing mbaa.nro')
        else:
            nro = compile_switch(a.jobs)

        say('[4/4] putting the SD card folder together')
        dest = package(game, nro, dest_root, not a.nro_only)
    except Fail as e:
        say('\nSTOPPED: ' + str(e))
        return 1
    except KeyboardInterrupt:
        say('\ninterrupted')
        return 130
    say(f'\nDone in {(time.time() - t0) / 60:.1f} min.')
    if a.sd:
        say(f'The port is on the card in {dest}.')
    else:
        say(f'Copy the folder  {dest_root / "switch"}  to the root of your SD card (merge it with the "switch" folder there).')
    say('On the console: open the homebrew menu THROUGH A GAME (hold R while starting any game), then start MBAACC.\n'
        'Controls can be changed in switch/mbaacc/controls.txt after the first start; the log is port_log.txt there.\n'
        'The files contain code and data from your copy of the game: keep them to yourself.')
    return 0


if __name__ == '__main__':
    sys.exit(main())
