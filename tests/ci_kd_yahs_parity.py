#!/usr/bin/env python3
"""Differential parity and diagnostics verification suite for kd-yahs (SalukiHiC)."""

from __future__ import annotations

import argparse
import gzip
import math
import os
import random
import struct
import subprocess
import tempfile
import zlib
from pathlib import Path


def _bgzf_block(data: bytes) -> bytes:
    comp = zlib.compressobj(level=6, method=zlib.DEFLATED, wbits=-15)
    cdata = comp.compress(data) + comp.flush()
    bsize = 18 + len(cdata) + 8 - 1
    header = (
        struct.pack("<BBBBIBB", 0x1F, 0x8B, 8, 4, 0, 0, 255)
        + struct.pack("<H", 6)
        + struct.pack("<BBHH", ord("B"), ord("C"), 2, bsize)
    )
    crc = zlib.crc32(data) & 0xFFFFFFFF
    trailer = struct.pack("<II", crc, len(data) & 0xFFFFFFFF)
    return header + cdata + trailer


def to_bgzf(raw: bytes, block_size: int = 32768) -> bytes:
    blocks = [_bgzf_block(raw[i : i + block_size]) for i in range(0, len(raw), block_size)]
    blocks.append(_bgzf_block(b""))
    return b"".join(blocks)


def encode_bam_record(
    qname: str,
    flag: int,
    tid: int,
    pos: int,
    mapq: int,
    mtid: int,
    mpos: int,
    tlen: int,
    read_len: int = 150,
) -> bytes:
    qname_b = qname.encode("ascii") + b"\x00"
    l_qname = len(qname_b)
    cigar = struct.pack("<I", (read_len << 4) | 0)  # 150M
    seq_packed = bytes([0x11] * ((read_len + 1) // 2))  # A...A
    qual = bytes([30] * read_len)
    bin_val = 4680
    bin_mq_nl = (bin_val << 16) | ((mapq & 0xFF) << 8) | (l_qname & 0xFF)
    flag_nc = ((flag & 0xFFFF) << 16) | 1  # n_cigar_op = 1
    core = struct.pack(
        "<iiIIiiii",
        tid,
        pos,
        bin_mq_nl,
        flag_nc,
        read_len,
        mtid,
        mpos,
        tlen,
    )
    body = core + qname_b + cigar + seq_packed + qual
    return struct.pack("<I", len(body)) + body


def generate_hic_fixture(
    out_dir: Path,
    n_chroms: int = 2,
    contigs_per_chrom: int = 4,
    contig_len: int = 400_000,
    n_pairs: int = 60_000,
    seed: int = 2026,
) -> tuple[Path, Path, Path, Path]:
    """Generate a realistic multi-contig draft FASTA + .fai + Hi-C BAM + Hi-C BED.gz."""
    rng = random.Random(seed)
    bases = "ACGT"
    # Build contigs with known true order/orientation, then shuffle them for scaffolding
    true_contigs: list[dict] = []
    idx = 0
    for c in range(n_chroms):
        for k in range(contigs_per_chrom):
            # Deterministic pseudo-random sequence
            seq_block = "".join(rng.choice(bases) for _ in range(1000))
            seq = (seq_block * (contig_len // 1000))[:contig_len]
            true_contigs.append({
                "chrom": c,
                "order": k,
                "rev": (idx % 2 == 1),
                "len": contig_len,
                "seq": seq,
                "chrom_offset": k * contig_len,
            })
            idx += 1

    # Shuffle contig order so yahs must reconstruct ordering and orientation
    perm = list(range(len(true_contigs)))
    rng.shuffle(perm)
    contigs: list[dict] = []
    chrom_map: dict[tuple[int, int], tuple[int, bool]] = {}
    for tid, orig_i in enumerate(perm):
        item = dict(true_contigs[orig_i])
        item["tid"] = tid
        item["name"] = f"ctg_{tid:02d}"
        contigs.append(item)
        chrom_map[(item["chrom"], item["order"])] = (tid, item["rev"])

    # Write FASTA and exact .fai index
    fa_path = out_dir / "draft_contigs.fa"
    fai_path = out_dir / "draft_contigs.fa.fai"
    line_width = 60
    fai_lines: list[str] = []
    with open(fa_path, "wb") as f_fa:
        for ctg in contigs:
            hdr = f">{ctg['name']}\n".encode("ascii")
            f_fa.write(hdr)
            offset = f_fa.tell()
            seq_b = ctg["seq"].encode("ascii")
            for pos in range(0, len(seq_b), line_width):
                f_fa.write(seq_b[pos : pos + line_width] + b"\n")
            fai_lines.append(f"{ctg['name']}\t{ctg['len']}\t{offset}\t{line_width}\t{line_width + 1}\n")
    fai_path.write_text("".join(fai_lines), encoding="utf-8")

    # Build BAM header (queryname sorted)
    hd_lines = ["@HD\tVN:1.6\tSO:queryname\n"]
    for ctg in contigs:
        hd_lines.append(f"@SQ\tSN:{ctg['name']}\tLN:{ctg['len']}\n")
    hd_text = "".join(hd_lines).encode("ascii")
    bam_parts: list[bytes] = [
        b"BAM\x01",
        struct.pack("<I", len(hd_text)),
        hd_text,
        struct.pack("<I", len(contigs)),
    ]
    for ctg in contigs:
        nb = ctg["name"].encode("ascii") + b"\x00"
        bam_parts.append(struct.pack("<I", len(nb)) + nb + struct.pack("<I", ctg["len"]))

    bed_lines: list[str] = []
    chrom_len = contigs_per_chrom * contig_len
    read_len = 150

    def map_to_contig(chrom: int, gpos: int) -> tuple[int, int, bool]:
        k = min(contigs_per_chrom - 1, max(0, gpos // contig_len))
        local = gpos - k * contig_len
        tid, rev = chrom_map[(chrom, k)]
        if rev:
            pos = max(0, contig_len - read_len - local)
        else:
            pos = min(contig_len - read_len, local)
        return tid, pos, rev

    for i in range(n_pairs):
        qname = f"hic_{i:07d}"
        if rng.random() < 0.96:
            # Cis Hi-C pair with realistic log-uniform / power-law distance decay
            chrom = rng.randrange(n_chroms)
            # Mix short-range (for norm decay) and mid-range (spanning contig boundaries)
            dist = int(math.exp(rng.uniform(math.log(500), math.log(350_000))))
            p1 = rng.randrange(0, max(1, chrom_len - dist - read_len))
            p2 = p1 + dist
            tid1, pos1, rev1 = map_to_contig(chrom, p1)
            tid2, pos2, rev2 = map_to_contig(chrom, p2)
        else:
            # Trans background noise
            c1 = rng.randrange(n_chroms)
            c2 = (c1 + 1) % n_chroms
            p1 = rng.randrange(0, chrom_len - read_len)
            p2 = rng.randrange(0, chrom_len - read_len)
            tid1, pos1, rev1 = map_to_contig(c1, p1)
            tid2, pos2, rev2 = map_to_contig(c2, p2)

        mapq = 60
        flag1 = 0x1 | 0x40 | (0x10 if rev1 else 0) | (0x20 if not rev2 else 0)
        flag2 = 0x1 | 0x80 | (0x10 if not rev2 else 0) | (0x20 if rev1 else 0)
        bam_parts.append(encode_bam_record(qname, flag1, tid1, pos1, mapq, tid2, pos2, 0, read_len))
        bam_parts.append(encode_bam_record(qname, flag2, tid2, pos2, mapq, tid1, pos1, 0, read_len))

        s1 = "-" if rev1 else "+"
        s2 = "+" if rev2 else "-"
        bed_lines.append(f"{contigs[tid1]['name']}\t{pos1}\t{pos1 + read_len}\t{qname}/1\t{mapq}\t{s1}\n")
        bed_lines.append(f"{contigs[tid2]['name']}\t{pos2}\t{pos2 + read_len}\t{qname}/2\t{mapq}\t{s2}\n")

    bam_path = out_dir / "hic.bam"
    bam_path.write_bytes(to_bgzf(b"".join(bam_parts)))

    bed_raw = "".join(bed_lines).encode("ascii")
    bed_gz_path = out_dir / "hic.bed.gz"
    bed_gz_path.write_bytes(gzip.compress(bed_raw, compresslevel=4))

    bed_bgzf_path = out_dir / "hic.bgzf.bed.gz"
    bed_bgzf_path.write_bytes(to_bgzf(bed_raw))

    return fa_path, bam_path, bed_gz_path, bed_bgzf_path


def run_cmd(cmd: list[str], env: dict[str, str] | None = None, check: bool = True) -> subprocess.CompletedProcess[str]:
    proc = subprocess.run(cmd, capture_output=True, text=True, env=env)
    if check and proc.returncode != 0:
        raise RuntimeError(f"Command failed (rc={proc.returncode}): {' '.join(cmd)}\nstdout:\n{proc.stdout}\nstderr:\n{proc.stderr}")
    return proc


def check_scaffold_parity(stock_prefix: Path, kd_prefix: Path, label: str) -> tuple[int, int]:
    s_agp = Path(f"{stock_prefix}_scaffolds_final.agp")
    k_agp = Path(f"{kd_prefix}_scaffolds_final.agp")
    s_fa = Path(f"{stock_prefix}_scaffolds_final.fa")
    k_fa = Path(f"{kd_prefix}_scaffolds_final.fa")
    for p in (s_agp, k_agp, s_fa, k_fa):
        if not p.is_file():
            raise AssertionError(f"[{label}] missing expected output {p}")
    if s_agp.read_bytes() != k_agp.read_bytes():
        raise AssertionError(f"[{label}] AGP diff detected between stock and kd-yahs")
    if s_fa.read_bytes() != k_fa.read_bytes():
        raise AssertionError(f"[{label}] FASTA diff detected between stock and kd-yahs")
    agp_lines = [ln for ln in k_agp.read_text(encoding="utf-8").splitlines() if ln and not ln.startswith("#")]
    scaffolds = {ln.split("\t")[0] for ln in agp_lines}
    gaps = sum(1 for ln in agp_lines if ln.split("\t")[4] in ("U", "N"))
    return len(scaffolds), gaps


def main() -> int:
    parser = argparse.ArgumentParser(description="Verify kd-yahs scaffolding parity against stock yahs v1.2.2.")
    parser.add_argument("--stock", type=Path, required=True, help="Path to stock yahs binary")
    parser.add_argument("--kd-yahs", type=Path, required=True, help="Path to kd-yahs binary")
    args = parser.parse_args()

    stock_bin = args.stock.resolve()
    kd_bin = args.kd_yahs.resolve()

    # 1. Verify --version, --doctor, and invalid --memory-budget handling
    ver = run_cmd([str(kd_bin), "--version"])
    assert "1.2.2" in ver.stdout and "kd-yahs" in ver.stdout, f"Unexpected --version: {ver.stdout}"

    doc = run_cmd([str(kd_bin), "--doctor"])
    for key in ("version:", "arch:", "io_backend:", "host_ram_gib:", "available_ram_gib:"):
        assert key in doc.stdout, f"Missing {key} in --doctor:\n{doc.stdout}"

    bad = run_cmd([str(kd_bin), "--memory-budget", "bad_value", "a.fa", "b.bam"], check=False)
    assert bad.returncode != 0, "Expected non-zero exit for invalid --memory-budget"

    with tempfile.TemporaryDirectory(prefix="kd_yahs_ci_") as tmp:
        tmp_path = Path(tmp)
        fa, bam, bed_gz, bed_bgzf = generate_hic_fixture(tmp_path)

        # 2. BAM scaffolding parity (stock vs kd-yahs default, --memory-budget 2G, --memory-budget auto, force-zlib)
        s_bam = tmp_path / "stock_bam"
        k_bam = tmp_path / "kd_bam"
        k_bam_mb = tmp_path / "kd_bam_mb"
        k_bam_zlib = tmp_path / "kd_bam_zlib"

        run_cmd([str(stock_bin), "-o", str(s_bam), str(fa), str(bam)])
        run_cmd([str(kd_bin), "-o", str(k_bam), str(fa), str(bam)])
        n_scaf_bam, n_gaps_bam = check_scaffold_parity(s_bam, k_bam, "bam-default")
        assert n_gaps_bam >= 1, f"Expected real contig joins (gaps >= 1), got {n_gaps_bam} gaps across {n_scaf_bam} scaffolds"

        mb_proc = run_cmd([str(kd_bin), "--memory-budget", "2G", "-o", str(k_bam_mb), str(fa), str(bam)])
        assert "advisory --memory-budget=2G" in mb_proc.stderr, f"Missing advisory log:\n{mb_proc.stderr}"
        check_scaffold_parity(s_bam, k_bam_mb, "bam-memory-budget-2G")

        env_zlib = dict(os.environ, KD_YAHS_FORCE_ZLIB="1")
        run_cmd([str(kd_bin), "-o", str(k_bam_zlib), str(fa), str(bam)], env=env_zlib)
        check_scaffold_parity(s_bam, k_bam_zlib, "bam-force-zlib")

        # 3. BED.gz and BGZF-BED.gz scaffolding parity
        s_bed = tmp_path / "stock_bed"
        k_bed = tmp_path / "kd_bed"
        k_bed_bgzf = tmp_path / "kd_bed_bgzf"

        run_cmd([str(stock_bin), "-o", str(s_bed), str(fa), str(bed_gz)])
        run_cmd([str(kd_bin), "-o", str(k_bed), str(fa), str(bed_gz)])
        n_scaf_bed, n_gaps_bed = check_scaffold_parity(s_bed, k_bed, "bed-gz")
        assert n_gaps_bed >= 1, f"Expected real contig joins in BED mode, got {n_gaps_bed}"

        run_cmd([str(kd_bin), "--memory-budget", "auto", "-o", str(k_bed_bgzf), str(fa), str(bed_bgzf)])
        check_scaffold_parity(s_bed, k_bed_bgzf, "bed-bgzf-auto")

        print(
            f"kd-yahs differential parity PASS: BAM ({n_scaf_bam} scaffolds, {n_gaps_bam} joins), "
            f"BED.gz & BGZF-BED.gz ({n_scaf_bed} scaffolds, {n_gaps_bed} joins), "
            f"--memory-budget 2G/auto, KD_YAHS_FORCE_ZLIB=1, 0 AGP/FASTA diffs."
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
