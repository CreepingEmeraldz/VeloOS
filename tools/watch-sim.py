#!/usr/bin/env python3
"""The CMF Watch Pro 2 in a window on this computer, with every app and game it can have: its built-in ones, and the
store's WebAssembly modules installed. A phone with IDK Companion on it is played too (weather, music, camera, store,
Gemini), and a wrist (heart rate, steps).

    python tools/watch-sim.py              (Windows: double-click tools/watch-sim.cmd)
    python tools/watch-sim.py tiles        straight into one app, by its id
    python tools/watch-sim.py --headless   no window: driven with bin/figos dev

The mouse is the finger; Up is the crown's press and Down the other button (hold: the same as on the watch); [ and ] or
the wheel turn the crown; Esc quits. What you change is kept for the next time, in ~/.figos/sim/watch.
"""
import glob
import importlib.machinery
import importlib.util
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
loader = importlib.machinery.SourceFileLoader('figos_cli', os.path.join(ROOT, 'bin', 'figos'))
figos = importlib.util.module_from_spec(importlib.util.spec_from_loader('figos_cli', loader))
sys.dont_write_bytecode = True
loader.exec_module(figos)

LEAVE_OUT = {'_template', 'crash'}      # a sample, and an app that is broken on purpose
PHONE = """companion weather 24 1 Cairo
companion store 6
companion playing Midnight City|M83 63 244
companion queue 4
companion gemini What is the weather like?|It is 24 degrees and clear. A light jacket is enough for tonight.
companion on
console watch hr 72
console watch health 412 600 58 131 6240 8000 26 30 7 12
battery 82
"""


def main():
    args = [a for a in sys.argv[1:] if a != '--headless']
    out = os.path.join(figos.HOST, 'build', 'wp2', 'live')
    home = os.path.join(figos.SIMHOME, 'watch')
    os.makedirs(out, exist_ok=True)
    os.makedirs(home, exist_ok=True)
    print('Building the watch (a few minutes the first time, seconds after that)…', flush=True)
    r = subprocess.run(figos.make_cmd('-C', figos.mk(figos.HOST), f'-j{os.cpu_count() or 4}', 'wp2'), env=figos.tool_env(),
                       capture_output=True, text=True, encoding='utf-8', errors='replace')
    if r.returncode:
        sys.exit('\n'.join((r.stdout + r.stderr).splitlines()[-25:]) + '\nThe watch did not build.')
    modules = [m for m in sorted(glob.glob(os.path.join(ROOT, 'wasm-apps', '*', '*.wasm')))
               if os.path.basename(os.path.dirname(m)) not in LEAVE_OUT]
    boot = os.path.join(out, 'boot.scn')
    with open(boot, 'w', encoding='utf-8', newline='\n') as f:
        f.write('wait 0.3\n' + PHONE)
        for m in modules: f.write(f'console app file {figos.mk(m)}\nframes 3\n')
        if args: f.write(f'open {args[0]}\n')
    print(f'{len(modules)} store apps and games are installed. Shots: bin\\figos dev shot NAME, into {out}', flush=True)
    cmd = [os.path.join(figos.HOST, 'build', 'wp2', 'figos-host' + figos.EXE), 'sim', boot, '--out', out,
           '--profile', os.path.join(ROOT, 'tools', 'figos', 'profiles', 'cmf-watch-pro-2.json'),
           '--settings', os.path.join(home, 'nvs.txt'), '--sim-opt', f'socket={figos.SOCK}']
    if '--headless' in sys.argv: cmd += ['--sim-opt', 'headless']
    figos.exec_program(cmd[0], cmd, {**figos.tool_env(), 'FIGOS_SIM_OUT': out})


if __name__ == '__main__':
    main()
