#!/usr/bin/env python3
"""
Reconstrói arquivos .gmd a partir dos arquivos .json traduzidos em traducao_ptbr/json/
e dos .gmd originais em traducao_ptbr/gmd_originais/.
Uso:
  python3 traducao_ptbr/repack_gmd.py
Gera os .gmd traduzidos em traducao_ptbr/gmd_traduzidos/.
"""
import json
import os
import struct


def repack_file(orig_gmd_path: str, json_path: str, out_gmd_path: str) -> int:
    with open(orig_gmd_path, "rb") as f:
        raw = f.read()

    magic, ver, lang, unk1, unk2, num_labels, num_msgs, label_size, msg_size, name_len = struct.unpack_from("<4s9I", raw, 0)
    if magic != b"GMD\x00":
        raise ValueError(f"Cabeçalho GMD inválido em {orig_gmd_path}")

    header_end = 0x28 + name_len + 1 + num_labels * 8 + label_size
    prefix_bytes = raw[:header_end]

    with open(json_path, "r", encoding="utf-8") as jf:
        data = json.load(jf)

    strings = data["strings"]
    if len(strings) != num_msgs:
        raise ValueError(f"Contagem de strings divergente em {json_path}: {len(strings)} != {num_msgs}")

    encoded_msgs = []
    changed = 0
    for item in strings:
        tr = item.get("translation", "")
        orig = item.get("original", "")
        text = tr if tr else orig
        if tr and tr != orig:
            changed += 1
        encoded_msgs.append(text.encode("utf-8") + b"\x00")

    new_msg_blob = b"".join(encoded_msgs)
    new_msg_size = len(new_msg_blob)

    # Atualiza apenas msg_size no offset 0x20 (8º uint32 após magic)
    out_bytes = bytearray(prefix_bytes) + new_msg_blob
    struct.pack_into("<I", out_bytes, 0x20, new_msg_size)

    os.makedirs(os.path.dirname(out_gmd_path), exist_ok=True)
    with open(out_gmd_path, "wb") as out_f:
        out_f.write(out_bytes)

    return changed


def main():
    base_dir = os.path.dirname(os.path.abspath(__file__))
    orig_dir = os.path.join(base_dir, "gmd_originais")
    json_dir = os.path.join(base_dir, "json")
    out_dir = os.path.join(base_dir, "gmd_traduzidos")

    total_files = 0
    total_changed = 0
    for fname in sorted(os.listdir(orig_dir)):
        if not fname.endswith(".gmd"):
            continue
        json_name = fname[:-4] + ".json"
        changed = repack_file(
            os.path.join(orig_dir, fname),
            os.path.join(json_dir, json_name),
            os.path.join(out_dir, fname),
        )
        total_files += 1
        total_changed += changed

    print(f"Reempacotados {total_files} arquivos .gmd em {out_dir} ({total_changed} falas traduzidas).")


if __name__ == "__main__":
    main()
