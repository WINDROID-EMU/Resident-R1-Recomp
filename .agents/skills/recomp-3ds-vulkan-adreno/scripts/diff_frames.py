#!/usr/bin/env python3
"""Compara PNGs de referência com a saída do renderizador. Sai com 1 se reprovar.
Requer Pillow e numpy."""
import argparse, glob, os, sys
import numpy as np
from PIL import Image

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("ref"); ap.add_argument("out")
    ap.add_argument("--tol", type=int, default=1, help="diferença aceita por canal (0-255)")
    ap.add_argument("--max-pct", type=float, default=0.0, help="%% de pixels acima da tolerância")
    ap.add_argument("--diff-dir", default="diff")
    a = ap.parse_args()
    if os.path.realpath(a.ref) == os.path.realpath(a.out):
        sys.exit("referência e saída são a mesma pasta: comparação inválida")
    refs = sorted(glob.glob(os.path.join(a.ref, "*.png")))
    if not refs:
        sys.exit("nenhuma referência .png")
    failed = 0
    for r in refs:
        name = os.path.basename(r); o = os.path.join(a.out, name)
        if not os.path.exists(o):
            print("FALHA", name, "saída ausente"); failed += 1; continue
        x = np.asarray(Image.open(r).convert("RGBA"), np.int16)
        y = np.asarray(Image.open(o).convert("RGBA"), np.int16)
        if x.shape != y.shape:
            print("FALHA", name, "tamanho", x.shape, y.shape); failed += 1; continue
        d = np.abs(x - y).max(axis=2)
        pct = 100.0 * (d > a.tol).mean()
        ok = pct <= a.max_pct
        print("OK   " if ok else "FALHA", name, f"max={d.max()} acima_tol={pct:.4f}%")
        if not ok:
            failed += 1
            os.makedirs(a.diff_dir, exist_ok=True)
            Image.fromarray(np.where(d > a.tol, 255, 0).astype(np.uint8)).save(os.path.join(a.diff_dir, name))
    print(f"{len(refs) - failed}/{len(refs)} aprovados")
    sys.exit(1 if failed else 0)

if __name__ == "__main__":
    main()
