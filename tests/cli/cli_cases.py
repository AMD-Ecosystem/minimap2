#!/usr/bin/env python3

# MIT License
#
# Copyright (c) 2026 Advanced Micro Devices, Inc. All rights reserved.
#
# Permission is hereby granted, free of charge, to any person obtaining a copy
# of this software and associated documentation files (the "Software"), to deal
# in the Software without restriction, including without limitation the rights
# to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
# copies of the Software, and to permit persons to whom the Software is
# furnished to do so, subject to the following conditions:
#
# The above copyright notice and this permission notice shall be included in all
# copies or substantial portions of the Software.
#
# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
# IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
# FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
# AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
# LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
# OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
# SOFTWARE.

"""End-to-end command-line tests for the minimap2 binary.

Each case runs the real executable with one option set and checks the output
for structural and behavioral invariants. Registered with CTest one case per
test by tests/cli/CMakeLists.txt (`--list` prints the case names).

Usage:
  cli_cases.py --list
  cli_cases.py --mm2 BIN --src REPO_ROOT --workdir DIR --case NAME [--gpu]
"""

import argparse
import gzip
import json
import os
import random
import shutil
import subprocess
import sys

SKIP = 77
CASES = {}


def case(fn):
    CASES[fn.__name__] = fn
    return fn


class Failure(Exception):
    pass


class Env:
    def __init__(self, mm2, src, workdir, gpu):
        self.mm2 = mm2
        self.src = src
        self.work = workdir
        self.gpu = gpu
        self.test = os.path.join(src, "test")
        self.ref = os.path.join(self.test, "MT-human.fa")
        self.qry = os.path.join(self.test, "MT-orang.fa")

    def path(self, *parts):
        return os.path.join(self.work, *parts)

    def data(self, name):
        return os.path.join(self.test, name)

    def run(self, *args, rc=0, stdin=None):
        cmd = [self.mm2, *map(str, args)]
        env = dict(os.environ, MM_LOG_LEVEL="warn")
        p = subprocess.run(cmd, input=stdin, capture_output=True, text=True,
                           env=env, timeout=240)
        ok = p.returncode == rc if rc is not None else p.returncode != 0
        if not ok:
            raise Failure(f"exit {p.returncode} (expected {'non-zero' if rc is None else rc}): "
                          f"{' '.join(cmd)}\n{p.stderr[-2000:]}")
        return p.stdout, p.stderr


def expect(cond, msg):
    if not cond:
        raise Failure(msg)


def records(text):
    return [l.split("\t") for l in text.splitlines() if l and not l.startswith("@")]


def check_paf(text, min_lines=1, tags=()):
    rows = records(text)
    expect(len(rows) >= min_lines, f"expected >= {min_lines} PAF lines, got {len(rows)}")
    for r in rows:
        expect(len(r) >= 12, f"PAF line has {len(r)} columns: {r[:6]}")
        expect(r[4] in "+-*", f"bad strand column: {r[4]}")
    for t in tags:
        expect(any(t in "\t".join(r) for r in rows), f"no PAF line carries {t}")
    return rows


def check_sam(text, min_records=1, tags=(), header=("@SQ", "@PG")):
    for h in header:
        expect(any(l.startswith(h) for l in text.splitlines()), f"SAM header lacks {h}")
    rows = records(text)
    expect(len(rows) >= min_records, f"expected >= {min_records} SAM records, got {len(rows)}")
    for r in rows:
        expect(len(r) >= 11, f"SAM record has {len(r)} columns: {r[:6]}")
        int(r[1]), int(r[3]), int(r[4])
    for t in tags:
        expect(any(t in "\t".join(r) for r in rows), f"no SAM record carries {t}")
    return rows


def mapped(rows):
    return [r for r in rows if not int(r[1]) & 4]


# ---------------------------------------------------------------------------
# Deterministic read simulation from MT-human.fa
# ---------------------------------------------------------------------------

_COMP = str.maketrans("ACGTN", "TGCAN")


def revcomp(s):
    return s.translate(_COMP)[::-1]


def read_fasta(fn):
    name, seq, out = None, [], []
    with open(fn) as f:
        for line in f:
            line = line.strip()
            if line.startswith(">"):
                if name:
                    out.append((name, "".join(seq)))
                name, seq = line[1:].split()[0], []
            elif line:
                seq.append(line.upper())
    if name:
        out.append((name, "".join(seq)))
    return out


def mutate(rng, s, sub, indel):
    out = []
    for c in s:
        x = rng.random()
        if x < sub:
            out.append(rng.choice("ACGT".replace(c, "") or "A"))
        elif x < sub + indel / 2:
            continue
        elif x < sub + indel:
            out.append(c)
            out.append(rng.choice("ACGT"))
        else:
            out.append(c)
    return "".join(out)


def write_fastq(fn, reads):
    opener = gzip.open if fn.endswith(".gz") else open
    with opener(fn, "wt") as f:
        for name, seq, comment in reads:
            f.write(f"@{name}{' ' + comment if comment else ''}\n{seq}\n+\n{'I' * len(seq)}\n")


def simulate(env):
    rng = random.Random(20261112)
    ref = read_fasta(env.ref)[0][1]
    n = len(ref)
    r1, r2, inter = [], [], []
    for i in range(150):
        ins = rng.randint(300, 420)
        s = rng.randint(0, n - ins)
        a, b = mutate(rng, ref[s:s + 150], 0.01, 0), mutate(rng, revcomp(ref[s + ins - 150:s + ins]), 0.01, 0)
        r1.append((f"p{i}/1", a, None))
        r2.append((f"p{i}/2", b, None))
        inter += [(f"p{i}", a, None), (f"p{i}", b, None)]
    write_fastq(env.path("r1.fq"), r1)
    write_fastq(env.path("r2.fq"), r2)
    write_fastq(env.path("inter.fq"), inter)

    long_reads = []
    for i in range(24):
        ln = rng.randint(1500, 6000)
        s = rng.randint(0, n - ln)
        seq = mutate(rng, ref[s:s + ln], 0.03, 0.04)
        long_reads.append((f"lr{i}", revcomp(seq) if i % 2 else seq, f"BC:Z:bc{i}\tRG:Z:g1"))
    long_reads.append(("junk", "".join(rng.choice("ACGT") for _ in range(2000)), None))
    long_reads.append(("short", "ACGTACG", None))
    long_reads.append(("allN", "N" * 500, None))
    write_fastq(env.path("lr.fq"), long_reads)
    write_fastq(env.path("lr.fq.gz"), long_reads)

    phage = gzip.open(env.data("t2.fa.gz"), "rt").read()
    with open(env.path("cat.fa"), "w") as f:
        f.write(open(env.ref).read())
        f.write(phage)
        f.write(open(env.qry).read())


# ---------------------------------------------------------------------------
# Presets
# ---------------------------------------------------------------------------

def _preset(env, preset, ref, *queries, sam=False):
    out, _ = env.run("-t", 2, "-x", preset, "-a" if sam else "-c", ref, *queries)
    rows = check_sam(out) if sam else check_paf(out)
    return rows


@case
def preset_map_ont(env):
    _preset(env, "map-ont", env.ref, env.path("lr.fq"))


@case
def preset_map_pb(env):
    _preset(env, "map-pb", env.ref, env.path("lr.fq"), sam=True)


@case
def preset_map_hifi(env):
    _preset(env, "map-hifi", env.ref, env.path("lr.fq"))


@case
def preset_map_iclr(env):
    _preset(env, "map-iclr", env.ref, env.path("lr.fq"))


@case
def preset_lr_hq(env):
    _preset(env, "lr:hq", env.ref, env.path("lr.fq"), sam=True)


@case
def preset_asm(env):
    for p in ("asm5", "asm10"):
        rows = _preset(env, p, env.ref, env.ref)
        expect(rows[0][0] == rows[0][5] == "MT_human", f"{p}: self mapping not found")
    rows = _preset(env, "asm20", env.ref, env.qry)
    expect(rows[0][5] == "MT_human", f"asm20: unexpected target {rows[0][5]}")


@case
def preset_ava(env):
    for p in ("ava-ont", "ava-pb"):
        out, _ = env.run("-t", 2, "-x", p, env.path("lr.fq"), env.path("lr.fq"))
        rows = check_paf(out)
        expect(all(r[0] != r[5] for r in rows), f"{p}: self mappings were not skipped")


@case
def preset_sr_paired(env):
    out, _ = env.run("-t", 2, "-x", "sr", "-a", env.ref, env.path("r1.fq"), env.path("r2.fq"))
    rows = mapped(check_sam(out, min_records=200))
    paired = [r for r in rows if int(r[1]) & 0x1]
    proper = [r for r in rows if int(r[1]) & 0x2]
    expect(len(paired) == len(rows), "paired-end records missing the 0x1 flag")
    expect(len(proper) > 0.9 * len(rows), f"only {len(proper)}/{len(rows)} reads properly paired")


@case
def preset_sr_frag_interleaved(env):
    out, _ = env.run("-t", 2, "-x", "sr", "--frag=yes", "-a", env.ref, env.path("inter.fq"))
    rows = mapped(check_sam(out, min_records=200))
    expect(any(int(r[1]) & 0x40 for r in rows), "interleaved input not treated as pairs")
    out, _ = env.run("-t", 2, "-x", "sr", "--no-pairing", "-c", env.ref, env.path("r1.fq"), env.path("r2.fq"))
    check_paf(out, min_lines=200)
    out, _ = env.run("-t", 2, "-x", "sr", "--pairing=no", "-F", 300, "-c", env.ref, env.path("inter.fq"))
    check_paf(out)


# ---------------------------------------------------------------------------
# Spliced alignment
# ---------------------------------------------------------------------------

def _x3s(env):
    return env.data("x3s-ref.fa"), env.data("x3s-qry.fa")


@case
def splice_presets(env):
    ref, qry = _x3s(env)
    for p in ("splice", "splice:hq"):
        rows = _preset(env, p, ref, qry, sam=True)
        expect(any("N" in r[5] for r in rows), f"{p}: no intron in CIGAR")
    out, _ = env.run("-x", "splice", "-u", "b", "-J", 0, "-G", "1k", "--splice-flank=no",
                     "--cost-non-gt-ag", 5, "-a", ref, qry)
    check_sam(out)
    out, _ = env.run("-x", "splice", "--splice=yes", "--for-only", "-c", ref, qry)
    check_paf(out, min_lines=0)


@case
def splice_junctions(env):
    ref, qry = _x3s(env)
    bed = env.path("junc.bed")
    out, _ = env.run("-x", "splice", "--write-junc", ref, qry)
    expect(len(out.splitlines()) >= 1, "--write-junc produced no junctions")
    with open(bed, "w") as f:
        f.write(out)
    out, _ = env.run("-x", "splice:sr", "-j", bed, "--jump-min-match", 2, "-a", ref, qry)
    check_sam(out)
    out, _ = env.run("-x", "splice", "--junc-bed", bed, "--junc-bonus", 9, "--junc-pen", 5,
                     "--pass1", bed, "-c", ref, qry)
    check_paf(out)
    with open(env.path("bed12.bed"), "w") as f:
        f.write("ref\t50\t300\ttx1\t0\t+\t50\t300\t0\t2\t80,100,\t0,150,\n")
    out, _ = env.run("-x", "splice", "--junc-bed", env.path("bed12.bed"), "-c", ref, qry)
    check_paf(out)
    _, err = env.run("-x", "splice", "--junc-bed", env.path("missing.bed"), "-c", ref, qry)
    expect("WARNING" in err, "missing junction BED was not reported")
    for opt in ("-j", "--pass1"):
        _, err = env.run("-x", "splice:sr", opt, env.path("missing.bed"), "-c", ref, qry)
        expect("WARNING" in err, f"missing {opt} BED was not reported")


@case
def splice_score_file(env):
    ref, qry = _x3s(env)
    spsc = env.path("spsc.tsv")
    with open(spsc, "w") as f:
        for pos in range(60, 300, 7):
            f.write(f"ref\t{pos}\t+\tD\t{(pos % 11) - 5}\n")
            f.write(f"ref\t{pos + 3}\t-\tA\t{(pos % 7) - 3}\n")
        f.write("bogus_ctg\t10\t+\tD\t3\nshort\tline\n")
    out, _ = env.run("-x", "splice", "--spsc", spsc, "--spsc-scale", 0.5, "-a", ref, qry)
    check_sam(out)
    out, _ = env.run("-x", "splice:sr", "--spsc", spsc, "--spsc0", 3, "-c", ref, qry)
    check_paf(out, min_lines=0)


# ---------------------------------------------------------------------------
# Output formats
# ---------------------------------------------------------------------------

@case
def sam_all_tags(env):
    out, _ = env.run("-t", 2, "-a", "--MD", "--cs=long", "--ds", "--eqx", "-Y", "-L", "-y",
                     "-R", r"@RG\tID:g1\tSM:s1", "--secondary=yes", "--secondary-seq", "-N", 10,
                     env.ref, env.path("lr.fq"))
    rows = check_sam(out, tags=("MD:Z:", "RG:Z:g1", "BC:Z:"), header=("@SQ", "@PG", "@RG"))
    expect(any("=" in r[5] for r in mapped(rows)), "--eqx did not emit = operators")
    expect(any(int(r[1]) & 4 for r in rows), "unmapped reads missing from SAM")
    out, _ = env.run("-t", 2, "-a", "--cs=long", "--ds", env.ref, env.path("lr.fq"))
    check_sam(out, tags=("ds:Z:=",))
    out, _ = env.run("-t", 2, "-a", "--cs", env.ref, env.path("lr.fq"))
    check_sam(out, tags=("cs:Z::",))


@case
def sam_hit_only_and_long_cigar(env):
    out, _ = env.run("-t", 2, "-a", "--sam-hit-only", env.ref, env.path("lr.fq"))
    rows = check_sam(out)
    expect(not any(int(r[1]) & 4 for r in rows), "--sam-hit-only emitted unmapped records")
    out, _ = env.run("-a", "--no-hash-name", "-Y", "--print-qname", env.ref, env.qry)
    check_sam(out)
    out, _ = env.run("-c", "--qstrand", env.ref, env.path("lr.fq"))
    check_paf(out)
    env.run("-a", "--qstrand", env.ref, env.qry, rc=None)


@case
def paf_cs_variants(env):
    out, _ = env.run("-t", 2, "-c", "--cs", env.ref, env.path("lr.fq"))
    check_paf(out, tags=("cg:Z:", "cs:Z:"))
    out, _ = env.run("-t", 2, "-c", "--cs=long", "--eqx", env.ref, env.qry)
    check_paf(out, tags=("cs:Z:=",))
    out, _ = env.run("-t", 2, "-c", "--cs", "--MD", env.ref, env.qry)
    check_paf(out, tags=("MD:Z:",))
    out, _ = env.run("-t", 2, "-c", "--ds", env.ref, env.qry)
    check_paf(out, tags=("ds:Z:",))
    out, _ = env.run("-t", 2, "--cs=none", "--paf-no-hit", env.ref, env.path("lr.fq"))
    rows = check_paf(out)
    expect(any(r[4] == "*" for r in rows), "--paf-no-hit did not report unmapped reads")
    out, err = env.run("-c", "--cs=bogus", env.ref, env.qry)
    check_paf(out, tags=("cs:Z::",))
    expect("WARNING" in err, "invalid --cs value was not reported")


@case
def output_to_file_and_gz_input(env):
    out_fn = env.path("out.sam")
    env.run("-t", 2, "-a", "-o", out_fn, env.ref, env.path("lr.fq.gz"))
    check_sam(open(out_fn).read())
    out, _ = env.run("-t", 2, env.data("t2.fa.gz"), env.data("q2.fa.gz"))
    check_paf(out)
    out, _ = env.run("-t", 2, "-c", env.ref, "-", stdin=open(env.qry).read())
    check_paf(out)


@case
def inversions(env):
    out, _ = env.run("-c", "--cs", env.data("t-inv.fa"), env.data("q-inv.fa"))
    rows = check_paf(out)
    expect({r[4] for r in rows} == {"+", "-"}, "inversion not reported on both strands")
    out, _ = env.run("-a", "-z", "200,50", env.data("t-inv.fa"), env.data("q-inv.fa"))
    check_sam(out)


# ---------------------------------------------------------------------------
# Indexing
# ---------------------------------------------------------------------------

@case
def index_dump_and_reload(env):
    idx = env.path("ref.mmi")
    out, _ = env.run("-t", 2, "-d", idx, env.ref)
    expect(os.path.getsize(idx) > 0, "index file is empty")
    direct, _ = env.run("-t", 2, "-c", env.ref, env.qry)
    via_idx, _ = env.run("-t", 2, "-c", idx, env.qry)
    expect(direct == via_idx, "mapping through a dumped index differs from direct mapping")
    noseq = env.path("noseq.mmi")
    env.run("-t", 2, "--idx-no-seq", "-d", noseq, env.ref)
    out, _ = env.run("-t", 2, noseq, env.qry)
    check_paf(out)
    out, _ = env.run("-t", 2, "-d", env.path("hpc.mmi"), "-H", "-k", 19, "-w", 19, env.ref, env.qry)
    check_paf(out)


@case
def index_multipart(env):
    cat = env.path("cat.fa")
    single, _ = env.run("-t", 2, "-c", cat, env.path("lr.fq"))
    out, _ = env.run("-t", 2, "-c", "-I", "20k", cat, env.path("lr.fq"))
    check_paf(out)
    out, _ = env.run("-t", 2, "-a", "-I", "20k", "--split-prefix", env.path("split"), cat, env.path("lr.fq"))
    check_sam(out)
    expect(not [f for f in os.listdir(env.work) if f.startswith("split.")], "split temp files were not removed")
    idx = env.path("multi.mmi")
    env.run("-t", 2, "-I", "20k", "-d", idx, cat)
    out, _ = env.run("-t", 2, "-c", idx, env.path("lr.fq"))
    check_paf(out)
    out, _ = env.run("-t", 2, "-c", "--split-prefix", env.path("sp2"), idx, env.path("lr.fq"))
    expect(len(records(out)) == len(records(single)), "split-prefix merge changed the hit count")


@case
def index_alt_contigs(env):
    cat = env.path("cat.fa")
    alt = env.path("alt.txt")
    with open(alt, "w") as f:
        f.write("MT_orang\n")
    out, _ = env.run("-t", 2, "-a", "--alt", alt, "--alt-drop", 0.5, cat, env.qry)
    check_sam(out)
    out, _ = env.run("-t", 2, "-c", "--alt", env.path("missing.txt"), cat, env.qry)
    check_paf(out)


# ---------------------------------------------------------------------------
# Option coverage
# ---------------------------------------------------------------------------

@case
def options_seeding_and_chaining(env):
    lr = env.path("lr.fq")
    for extra in (
        ("-k", 17, "-w", 11, "-f", 0.001, "--min-occ-floor", 20, "--q-occ-frac", 0.05, "--seed", 7),
        ("-g", 2000, "-r", "300,10000", "-n", 2, "-m", 30, "--max-chain-skip", 10,
         "--max-chain-iter", 1000, "--chain-gap-scale", 0.8, "--chain-skip-scale", 0.5),
        ("--rmq=yes", "--rmq-inner", 500, "--no-long-join", "--lj-min-ratio", 0.6),
        ("--heap-sort=yes", "--all-chain", "--dual=no", "-X", "--mask-level", 0.6, "--mask-len", 50,
         "--hard-mask-level", "-p", 0.5, "--max-clip-ratio", 0.5),
        ("--for-only",), ("--rev-only",), ("-f", 50, "-U", "10,1000"),
    ):
        out, _ = env.run("-t", 2, "-c", *extra, env.ref, lr)
        check_paf(out, min_lines=0)
    env.run("-x", "sr", "--rmq=no", "-c", env.ref, env.path("r1.fq"))


@case
def options_alignment(env):
    for extra in (
        ("-A", 2, "-B", 3, "-O", "5,30", "-E", "2,1", "-z", "300,100", "-s", 50, "--end-bonus", 5),
        ("-O", 6, "-E", 3, "--min-dp-len", 100, "--end-seed-pen", 10, "--max-qlen", 100000),
        ("--cap-sw-mem", "1m", "--cap-kalloc", "1m", "--cap-kalloc-largest", "1m", "-K", "5k"),
        ("--no-end-flt", "-r", 50, "-b", 2),
        ("--bucket-bits", 10, "--mb-size", "10k", "-M", 0.3, "-S", "-2", "-P"),
    ):
        out, _ = env.run("-t", 2, "-a", *extra, env.ref, env.path("lr.fq"))
        check_sam(out)


@case
def options_threads_deterministic(env):
    a, _ = env.run("-t", 1, "-c", env.ref, env.path("lr.fq"))
    b, _ = env.run("-t", 4, "-K", "10k", "-c", env.ref, env.path("lr.fq"))
    expect(sorted(a.splitlines()) == sorted(b.splitlines()), "output depends on thread count")
    out, _ = env.run("--no-kalloc", "-t", 1, "-c", env.ref, env.qry)
    check_paf(out)


@case
def options_debug_output(env):
    log = env.path("debug.log")
    _, err = env.run("-t", 1, "-c", "--print-seeds", "--print-chains", "--print-aln-seq",
                     "--dbg-seed-occ", "-v", 4, "--debug-log", log, env.ref, env.qry)
    expect(os.path.exists(log), "--debug-log file not created")
    env.run("-v", 0, "-c", env.ref, env.qry)


@case
def version_and_help(env):
    out, _ = env.run("--version")
    expect(out.strip() and out.strip()[0].isdigit(), f"unexpected --version output: {out!r}")
    env.run("--help")
    out, err = env.run(rc=None)
    expect("Usage" in out + err, "usage not printed without arguments")


@case
def error_handling(env):
    for args in (
        ("--bogus", env.ref, env.qry),
        ("-x", "nopreset", env.ref, env.qry),
        (env.path("nonexistent.fa"), env.qry),
        ("--dump-intermediates=BAD", env.ref, env.qry),
    ):
        _, err = env.run(*args, rc=None)
    out, err = env.run("-c", env.ref, env.path("nonexistent.fq"), rc=None)


@case
def gpu_chain_rmq_falls_back(env):
    _need_gpu(env)
    cpu, _ = env.run("-x", "asm20", "-c", env.ref, env.qry)
    gpu, _ = env.run("-x", "asm20", "--gpu-chain", "-c", env.ref, env.qry)
    expect(cpu == gpu, "--gpu-chain with RMQ chaining should fall back to CPU output")


# ---------------------------------------------------------------------------
# Intermediate dumps
# ---------------------------------------------------------------------------

@case
def dump_intermediates_json(env):
    d = env.path("json_out")
    out, _ = env.run("-t", 2, "-c", "--extra-out-dir", d, "--dump-intermediates=JSON",
                     env.ref, env.qry)
    check_paf(out)
    for sub in ("seeds", "chains", "alignments"):
        files = os.listdir(os.path.join(d, sub))
        expect(files, f"no {sub} JSON written")
        json.load(open(os.path.join(d, sub, files[0])))
    out, _ = env.run("-t", 2, "-a", "--extra-out-dir", env.path("json_sr"), "--dump-intermediates=JSON",
                     "-x", "sr", env.ref, env.path("r1.fq"), env.path("r2.fq"))
    check_sam(out)


@case
def dump_intermediates_flatbuf(env):
    d = env.path("fb_out")
    out, _ = env.run("-t", 2, "-a", "--extra-out-dir", d, "--dump-intermediates",
                     "--dump-chained-seeds", env.ref, env.path("lr.fq"))
    check_sam(out)
    bins = [f for f in os.listdir(d) if f.endswith(".bin")]
    expect(bins and all(os.path.getsize(os.path.join(d, b)) > 0 for b in bins), "no FLATBUF dump written")
    out, _ = env.run("-t", 2, "-c", "--extra-out-dir", env.path("fb2"), "--dump-intermediates=FLATBUF",
                     env.ref, env.qry)
    check_paf(out)


# ---------------------------------------------------------------------------
# GPU paths (skipped unless built with GPU support and a device is present)
# ---------------------------------------------------------------------------

def _need_gpu(env):
    if not env.gpu or not os.path.exists("/dev/kfd"):
        raise SystemExit(SKIP)


@case
def gpu_chain_modes(env):
    _need_gpu(env)
    cfg = os.path.join(env.src, "configs", "gpu_config.json")
    cpu, _ = env.run("-t", 2, "-c", env.ref, env.path("lr.fq"))
    exact, _ = env.run("-t", 2, "-c", "--gpu-chain-exact", env.ref, env.path("lr.fq"))
    expect(sorted(cpu.splitlines()) == sorted(exact.splitlines()), "--gpu-chain-exact differs from CPU")
    out, _ = env.run("-t", 2, "-c", "--gpu-chain", "--gpu-cfg", cfg, "--gpu-chain-workers", 1,
                     env.ref, env.path("lr.fq"))
    check_paf(out)
    out, _ = env.run("-t", 2, "-a", "-x", "sr", "--gpu-chain", env.ref, env.path("r1.fq"), env.path("r2.fq"))
    check_sam(out)


@case
def gpu_align_modes(env):
    _need_gpu(env)
    cpu, _ = env.run("-t", 2, "-a", env.ref, env.path("lr.fq"))
    gpu, _ = env.run("-t", 2, "-a", "--gpu-align", env.ref, env.path("lr.fq"))
    strip = lambda t: sorted(l for l in t.splitlines() if not l.startswith("@PG"))
    expect(strip(cpu) == strip(gpu), "--gpu-align SAM differs from CPU")
    out, _ = env.run("-t", 2, "-a", "--gpu-align", "--gpu-flush-threshold", 2, "--gpu-batch-max-align", 3,
                     "--gpu-accum-pool-size", 1, "--gpu-batch-max-mem", "64m",
                     "--gpu-batch-max-mem-cap", "128m", env.ref, env.path("lr.fq"))
    expect(strip(cpu) == strip(out), "small GPU align batches changed the output")
    out, _ = env.run("-t", 2, "-a", "-x", "splice", "--gpu-align", *_x3s(env))
    check_sam(out)
    out, _ = env.run("-t", 2, "-a", "-x", "sr", "--gpu-align", env.ref, env.path("r1.fq"), env.path("r2.fq"))
    check_sam(out)


@case
def gpu_both_and_device_selection(env):
    _need_gpu(env)
    out, _ = env.run("-t", 3, "-a", "--gpu-chain", "--gpu-align", "--multi-gpu=0", env.ref, env.path("lr.fq"))
    check_sam(out)
    out, _ = env.run("-t", 2, "-c", "--gpu-chain", "--gpu-align", "--multi-gpu", "-I", "20k",
                     env.path("cat.fa"), env.path("lr.fq"))
    check_paf(out)
    env.run("--gpu-chain", "--multi-gpu=999", "-c", env.ref, env.qry, rc=None)


@case
def gpu_align_multipart_index(env):
    _need_gpu(env)
    args = ("-t", 3, "-a", "-I", "20k", env.path("cat.fa"), env.path("lr.fq"))
    cpu, _ = env.run(*args)
    gpu, _ = env.run("--gpu-align", *args)
    strip = lambda t: sorted(l for l in t.splitlines() if not l.startswith("@PG"))
    expect(strip(cpu) == strip(gpu), "--gpu-align output differs from CPU on a multi-part index")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--list", action="store_true")
    ap.add_argument("--mm2")
    ap.add_argument("--src")
    ap.add_argument("--workdir")
    ap.add_argument("--case")
    ap.add_argument("--gpu", action="store_true")
    a = ap.parse_args()
    if a.list:
        print("\n".join(CASES))
        return 0
    if a.case not in CASES:
        print(f"unknown case {a.case}", file=sys.stderr)
        return 2
    shutil.rmtree(a.workdir, ignore_errors=True)
    os.makedirs(a.workdir)
    env = Env(os.path.abspath(a.mm2), os.path.abspath(a.src), os.path.abspath(a.workdir), a.gpu)
    simulate(env)
    try:
        CASES[a.case](env)
    except Failure as e:
        print(f"FAIL {a.case}: {e}", file=sys.stderr)
        return 1
    print(f"PASS {a.case}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
