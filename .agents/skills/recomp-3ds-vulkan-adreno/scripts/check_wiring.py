#!/usr/bin/env python3
"""Aponta módulos que o produto não usa e 'validações' sem nenhuma chamada de GPU.
É heurística por #include e texto: confirme cada aviso no build (link map)."""
import argparse, os, re, sys

EXT = (".c", ".cc", ".cpp", ".h", ".hpp")

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("repo")
    ap.add_argument("--modules", required=True, help="pasta de headers a auditar (relativa ao repo)")
    a = ap.parse_args()
    files = {}
    for root, dirs, names in os.walk(a.repo):
        dirs[:] = [d for d in dirs if d not in (".git", "build", "external", "thirdparty")]
        for n in names:
            if n.endswith(EXT):
                p = os.path.relpath(os.path.join(root, n), a.repo).replace(os.sep, "/")
                with open(os.path.join(root, n), errors="replace") as f:
                    files[p] = f.read()
    mod = a.modules.strip("/")
    headers = [p for p in files if p.startswith(mod + "/") and p.endswith((".h", ".hpp"))]
    if not headers:
        sys.exit("nenhum header encontrado em " + mod)
    stems = {os.path.splitext(os.path.basename(h))[0] for h in headers}

    def internal(p):
        return (p.startswith(mod + "/") or os.path.splitext(os.path.basename(p))[0] in stems
                or re.search(r"(^|/)(tests?|tools)/|_tests?\.", p))

    bad = []
    for h in sorted(headers):
        inc = re.compile(r'#\s*include\s*[<"](?:[^">]*/)?' + re.escape(os.path.basename(h)) + r'[">]')
        if not any(inc.search(t) for p, t in files.items() if not internal(p)):
            bad.append(h)
    gpu = re.compile(r"\bvk[A-Z]\w+\s*\(|\bvkCmd\w+|\bnri\b|\bNRI\w*\.|\bCmd(Draw|Dispatch)\w*")
    fake = [p for p, t in files.items()
            if re.search(r"valid|golden|matrix", os.path.basename(p), re.I)
            and p.endswith((".c", ".cc", ".cpp")) and re.search(r"golden", t, re.I) and not gpu.search(t)]
    print(f"headers auditados: {len(headers)}")
    print(f"sem uso fora de testes/ferramentas: {len(bad)}")
    for h in bad:
        print("  NÃO LIGADO ", h)
    for p in sorted(fake):
        print("  SUSPEITO (golden sem chamada de GPU) ", p)
    sys.exit(1 if bad or fake else 0)

if __name__ == "__main__":
    main()
