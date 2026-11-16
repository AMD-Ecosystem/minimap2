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

    def run(self, *args, rc=0, stdin=None, extra_env=None):
        cmd = [self.mm2, *map(str, args)]
        env = dict(os.environ, MM_LOG_LEVEL="warn", **(extra_env or {}))
        # Python 3.6 (SLES 15) has neither capture_output nor text.
        p = subprocess.run(cmd, input=stdin, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                           universal_newlines=True, env=env, timeout=240)
        ok = rc == "any" or (p.returncode == rc if rc is not None else p.returncode != 0)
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

    rs = lambda k: "".join(rng.choice("ACGT") for _ in range(k))
    gene = rs(1000) + rs(400) + "GT" + rs(996) + "AG" + rs(400) + rs(1500)
    e1, e2 = gene[1000:1400], gene[2400:2800]
    with open(env.path("gene.fa"), "w") as f:
        f.write(f">gene\n{gene}\n")
    jreads = []
    for k in range(6, 16):
        for tag, s in (("R", e1[-(100 - k):] + e2[:k]), ("L", e1[-k:] + e2[:100 - k])):
            jreads += [(f"{tag}{k}", s, None), (f"r{tag}{k}", revcomp(s), None)]
    write_fastq(env.path("jump.fq"), jreads)
    with open(env.path("anno.bed"), "w") as f:
        f.write("gene\t1000\t2800\ttx1\t0\t+\t1000\t2800\t0\t2\t400,400,\t0,1400,\n")

    unit = rs(800)
    rep = rs(4000) + "".join(mutate(rng, unit, 0.005, 0) for _ in range(12)) + rs(4000)
    with open(env.path("repeat.fa"), "w") as f:
        f.write(f">rep\n{rep}\n")
    p1, p2 = [], []
    for i in range(120):
        s = rng.randint(3400, 3900) if i % 2 else rng.randint(4000, 4000 + 12 * 800 - 500)
        a, b = rep[s:s + 150], revcomp(rep[s + 250:s + 400])
        p1.append((f"q{i}/1", a, None))
        p2.append((f"q{i}/2", b, None))
    write_fastq(env.path("rep1.fq"), p1)
    write_fastq(env.path("rep2.fq"), p2)

    # Own generator so the inputs above (and tests/cli/upstream) stay unchanged.
    rrng = random.Random(42)
    rep_lr = []
    for i in range(40):
        ln = rrng.randint(3000, 9000)
        s = rrng.randint(0, len(rep) - ln)
        seq = mutate(rrng, rep[s:s + ln], 0.03, 0.04)
        rep_lr.append((f"rr{i}", revcomp(seq) if i % 2 else seq, None))
    write_fastq(env.path("rep_lr.fq"), rep_lr)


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


@case
def frag_three_segments(env):
    rng = random.Random(3)
    junk = [(f"p{i}/3", "".join(rng.choice("ACGT") for _ in range(150)), None) for i in range(150)]
    write_fastq(env.path("r3.fq"), junk)
    out, _ = env.run("-t", 2, "--frag=yes", "-a", env.ref, env.path("r1.fq"), env.path("r2.fq"), env.path("r3.fq"))
    rows = check_sam(out, min_records=450)
    seg3 = [r for r in rows if "FI:i:2" in r]
    expect(len(seg3) >= 150 and all(int(r[1]) & 0x80 for r in seg3), "third segment not flagged as last")
    expect(any(int(r[1]) & 0x4 and r[2] != "*" for r in seg3), "unmapped segment did not inherit a mate position")
    expect(all(r[0].startswith("p") and "/" not in r[0] for r in rows), "segment suffix not trimmed")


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
def splice_jump_annotation(env):
    gene, reads, bed = env.path("gene.fa"), env.path("jump.fq"), env.path("anno.bed")
    plain, _ = env.run("-x", "splice:sr", "-a", gene, reads)
    expect(not any("N" in r[5] for r in mapped(records(plain))), "overhang reads spliced without -j")
    out, _ = env.run("-x", "splice:sr", "-j", bed, "-a", gene, reads)
    rows = mapped(check_sam(out, min_records=40))
    expect(all(r[5].count("1000N") == 1 for r in rows), "-j did not splice every junction overhang read")
    expect({int(r[3]) for r in rows if r[0].startswith(("L", "rL"))} <= set(range(1386, 1396)),
           "left-overhang reads not moved onto the upstream exon")
    out, _ = env.run("-x", "splice:sr", "-j", bed, "--jump-min-match", 50, "-a", gene, reads)
    expect(not any("N" in r[5] for r in mapped(records(out))), "--jump-min-match did not suppress short jumps")
    out, _ = env.run("-x", "splice:sr", "--pass1", bed, "-c", gene, reads)
    check_paf(out)
    out, _ = env.run("-x", "splice:sr", "-j", bed, "--eqx", "-a", gene, reads)
    check_sam(out)


@case
def splice_short_terminal_exons(env):
    rng = random.Random(5)
    rs = lambda k: "".join(rng.choice("ACGT") for _ in range(k))
    ex = [rs(40), rs(400), rs(40)]
    gene = rs(500) + ex[0] + "GT" + rs(11996) + "AG" + ex[1] + "GT" + rs(11996) + "AG" + ex[2] + rs(500)
    with open(env.path("long_intron.fa"), "w") as f:
        f.write(f">lg\n{gene}\n")
    tx = "".join(ex)
    write_fastq(env.path("tx.fq"), [("tx", tx, None), ("tx_rc", revcomp(tx), None)])
    out, _ = env.run("-x", "splice", "-k", 12, "-a", env.path("long_intron.fa"), env.path("tx.fq"))
    rows = mapped(check_sam(out))
    expect({r[0] for r in rows} == {"tx", "tx_rc"}, "transcript did not map")
    out, _ = env.run("-x", "splice", "-k", 12, "--end-seed-pen", 30, "-a", env.path("long_intron.fa"), env.path("tx.fq"))
    check_sam(out)


@case
def sr_repeats_rechain_and_pairing(env):
    ref, r1, r2 = env.path("repeat.fa"), env.path("rep1.fq"), env.path("rep2.fq")
    for extra in ((), ("-U", "2,5", "--q-occ-frac", 0), ("-f", "3,1000"), ("-f", "3,1000", "--heap-sort=yes"),
                  ("--pairing=weak",), ("--heap-sort=yes", "-N", 3)):
        out, _ = env.run("-t", 2, "-x", "sr", "-a", *extra, ref, r1, r2)
        rows = check_sam(out, min_records=240)
        flag = 0x1 if "--pairing=weak" in extra else 0x2
        expect(any(int(r[1]) & flag for r in rows), f"pair flag {flag:#x} missing with {extra}")
    out, _ = env.run("-t", 2, "-x", "sr", "-c", "--secondary=yes", "-p", 0.5, ref, r1, r2)
    check_paf(out)


@case
def long_reads_in_repeats(env):
    rep = read_fasta(env.path("repeat.fa"))[0][1]
    rng = random.Random(11)
    src = {f"u{i}": s for i, s in enumerate(range(4050, 4000 + 11 * 800, 800))}
    reads = [(n, rep[s:s + 700], None) for n, s in src.items()]
    reads += [(f"j{i}", mutate(rng, rep[s:s + 3000], 0.01, 0), None) for i, s in enumerate((2500, 11000))]
    write_fastq(env.path("rep_lr.fq"), reads)
    out, _ = env.run("-t", 2, "-f", 3, "-c", env.path("repeat.fa"), env.path("rep_lr.fq"))
    rows = check_paf(out, min_lines=0)
    expect({r[0] for r in rows} >= {"j0", "j1"}, "reads spanning unique flanks lost with -f 3")
    out, _ = env.run("-t", 2, "-f", 100, "-N", 5, "-c", env.path("repeat.fa"), env.path("rep_lr.fq"))
    rows = check_paf(out)
    multi = [n for n in {r[0] for r in rows if r[0].startswith("u")} if sum(r[0] == n for r in rows) > 1]
    expect(len(multi) >= 5, "repeat-unit reads did not report secondary placements")
    expect(all(int(r[7]) == src[r[0]] for r in rows if r[0] in src and "tp:A:P" in r),
           "repeat-unit reads not placed on their source copy")


@case
def options_rejected(env):
    for args in (
        ("-r", "1000,500"), ("-x", "sr", "--rmq=yes"), ("--split-prefix", env.path("sp"), "--cs"),
        ("-k", 0), ("-N", -1), ("-p", 1.5), ("--for-only", "--rev-only"), ("-O", 0),
        ("-O", "4,24", "-E", "1,2"), ("-O", "60,60", "-E", "10,10"), ("-z", "100,200"),
        ("--secondary=no", "-P"), ("-u", "x"), ("-k", 29), ("-w", 256), ("-w", 300),
    ):
        _, err = env.run(*args, "-c", env.ref, env.qry, rc=None)
        expect("ERROR" in err, f"{args}: rejected without an [ERROR] message")


@case
def options_accepted_variants(env):
    for args in (("--sr=rna",), ("--sr=no",), ("--sr=bogus",), ("--pairing=strong",), ("--pairing=bogus",),
                 ("-f", "5,100"), ("-f", "0.001,500"), ("-u", "r"), ("-u", "f"), ("-N", 0), ("--lj-min-ratio", 0.5)):
        out, _ = env.run("-t", 2, "-c", *args, env.ref, env.qry)
        check_paf(out, min_lines=0)


@case
def main_error_paths(env):
    _, err = env.run(env.ref, rc=None)
    expect("missing input" in err, "missing query file was not reported")
    _, err = env.run("--dump-intermediates", "-c", env.ref, env.qry, rc=None)
    expect("--extra-out-dir" in err, "--dump-intermediates without --extra-out-dir was not reported")
    noseq = env.path("noseq.mmi")
    env.run("--idx-no-seq", "-d", noseq, env.ref)
    _, err = env.run("-c", noseq, env.qry, rc="any")
    expect("doesn't contain sequences" in err, "CIGAR request on a sequence-less index was not reported")
    _, err = env.run("-a", "-I", "20k", env.path("cat.fa"), env.qry)
    expect("multi-part index" in err, "missing @SQ warning for multi-part index")


@case
def corrupt_index_and_output_failures(env):
    good = env.path("ref.mmi")
    env.run("-d", good, env.ref)
    data = open(good, "rb").read()
    for name, blob, msg in (("trunc.mmi", data[:len(data) // 2], "truncated or corrupt"),
                            ("magic.mmi", data[:4], "failed to load or build an index"),
                            ("garbage.mmi", data[:4] + b"\xff" * 64, "corrupt index header")):
        with open(env.path(name), "wb") as f:
            f.write(blob)
        out, err = env.run("-c", env.path(name), env.qry, rc=None)
        expect(msg in err and not out, f"{name}: corrupt index not reported")
    if os.path.exists("/dev/full"):
        _, err = env.run("-c", "-o", "/dev/full", env.ref, env.qry, rc=None)
        expect("failed to write the results" in err, "output write failure not reported")
        _, err = env.run("-d", "/dev/full", env.ref, rc=None)
        expect("failed to write the index" in err, "index write failure not reported")


@case
def long_read_names(env):
    name = "r" + "x" * 600
    seq = read_fasta(env.ref)[0][1]
    write_fastq(env.path("long1.fq"), [(name + "/1", seq[1000:1150], None)])
    write_fastq(env.path("long2.fq"), [(name + "/2", revcomp(seq[1300:1450]), None)])
    write_fastq(env.path("long_lr.fq"), [(name, seq[2000:6000], None)])
    gpu = ("--gpu-chain", "--gpu-align") if env.gpu and os.path.exists("/dev/kfd") else ()
    for extra in ((), gpu):
        rows = mapped(check_sam(env.run(*extra, "-a", env.ref, env.path("long_lr.fq"))[0]))
        expect([r[0] for r in rows] == [name], f"long read name mangled {extra}")
        rows = check_paf(env.run(*extra, "-c", env.ref, env.path("long_lr.fq"))[0])
        expect(rows[0][0] == name, f"long read name mangled in PAF {extra}")
    rows = mapped(check_sam(env.run("-x", "sr", "-a", env.ref, env.path("long1.fq"), env.path("long2.fq"))[0]))
    expect(len(rows) == 2 and all(r[0] == name for r in rows), "long paired read name mangled")


@case
def fragment_chunking_and_bad_input(env):
    out, _ = env.run("-t", 2, "-x", "sr", "--frag=yes", "-K", 2000, "-a", env.ref, env.path("inter.fq"))
    rows = mapped(check_sam(out, min_records=200))
    expect(sum(1 for r in rows if int(r[1]) & 0x2) > 0.9 * len(rows), "pairs split across -K chunks")
    bad = env.path("bad.fq")
    with open(bad, "w") as f:
        f.write("@ok\nACGTACGTACGTACGTACGTACGTACGT\n+\nIIIIIIIIIIIIIIIIIIIIIIIIIIII\n@bad\nACGT\n+\nII\n")
    _, err = env.run("-c", env.ref, bad, rc="any")
    expect("failed to parse" in err, "malformed FASTQ was not reported")
    with open(bad, "w") as f:
        f.write("@bad\nACGT\n+\nII\n")
    _, err = env.run("-c", env.ref, bad, rc="any")
    expect("first FASTA/FASTQ record" in err, "malformed first record was not reported")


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


@case
def sam_mates_across_contigs_and_unmapped(env):
    rng = random.Random(17)
    human = read_fasta(env.ref)[0][1]
    phage = [s for n, s in read_fasta(env.path("cat.fa")) if n not in ("MT_human", "MT_orang")][0]
    rs = lambda k: "".join(rng.choice("ACGT") for _ in range(k))
    m1, m2 = [], []
    for i in range(20):
        a, b = rng.randint(0, len(human) - 200), rng.randint(0, len(phage) - 200)
        m1.append((f"x{i}/1", human[a:a + 150], None))
        m2.append((f"x{i}/2", revcomp(phage[b:b + 150]), None))
        m1.append((f"u{i}/1", rs(150), None))
        m2.append((f"u{i}/2", rs(150), None))
    write_fastq(env.path("xm1.fq"), m1)
    write_fastq(env.path("xm2.fq"), m2)
    rows = check_sam(env.run("-x", "sr", "-a", env.path("cat.fa"), env.path("xm1.fq"), env.path("xm2.fq"))[0])
    expect(any(r[0].startswith("x") and r[6] not in ("=", "*") for r in rows), "mate on another contig not written")
    expect(any(r[0].startswith("u") and r[6] == "*" and r[7] == "0" for r in rows), "unmapped pair lost its */0 mate fields")


@case
def splice_paired_strand_and_junction_motifs(env):
    rng = random.Random(23)
    rs = lambda k: "".join(rng.choice("ACGT") for _ in range(k))
    exons = [rs(300) for _ in range(4)]
    gene = rs(500) + exons[0] + "GT" + rs(796) + "AG" + exons[1] + "GC" + rs(796) + "AG" + exons[2] + "AT" + rs(796) + "AC" + exons[3] + rs(500)
    with open(env.path("motif.fa"), "w") as f:
        f.write(f">mg\n{gene}\n")
    tx = "".join(exons)
    write_fastq(env.path("motif_tx.fq"), [("tx", tx, None), ("tx_rc", revcomp(tx), None)])
    out, _ = env.run("-x", "splice", "--write-junc", env.path("motif.fa"), env.path("motif_tx.fq"))
    expect(len(out.splitlines()) >= 3, "non-canonical junctions not written")
    p1, p2 = [], []
    for i in range(20):
        k = rng.randint(40, 110)
        p1.append((f"s{i}/1", exons[0][-k:] + exons[1][:150 - k], None))
        p2.append((f"s{i}/2", revcomp(exons[1][150:300]), None))
    write_fastq(env.path("sp1.fq"), p1)
    write_fastq(env.path("sp2.fq"), p2)
    for extra in ((), ("--no-pairing",)):
        rows = mapped(check_sam(env.run("-x", "splice:sr", "-a", *extra, env.path("motif.fa"), env.path("sp1.fq"), env.path("sp2.fq"))[0]))
        expect(any("N" in r[5] for r in rows), f"paired spliced reads not spliced {extra}")
        expect(all("ts:A:" in "\t".join(r) for r in rows if "N" in r[5]), f"spliced mates missing ts:A {extra}")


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
def options_rare_flags_and_warnings(env):
    lr, ref, qry = env.path("lr.fq"), env.ref, env.qry
    gpu_only = (("--gpu-offload-threads", 2),) if env.gpu else ()
    for extra in (("-D", "-Q", "-T", 30, "-e", 2000, "-I", "1G"), ("-x", "splice", "-J", 1), ("-x", "splice", "-u", "n"),
                  ("--score-N", 2), ("--rmq",), ("--heap-sort=maybe",), ("--dual=maybe",), *gpu_only):
        out, _ = env.run("-c", *extra, ref, lr)
        check_paf(out, min_lines=0)
    for args, msg in ((("--score-N", 50), "--score-N should be within"), (("-x", "asm7"), "unknown preset"),
                      (("-x", "sr", env.path("r1.fq")), "no more than two query files"),
                      (("-o", env.path("no_such_dir", "out.paf")), "failed to write the output")):
        _, err = env.run("-c", *args, ref, qry, qry, rc=None) if "sr" in args else env.run("-c", *args, ref, qry, rc=None)
        expect(msg in err, f"{args}: expected '{msg}'")
    for rg, msg in (("ID:x", "not started with @RG"), ("@RG\tID:x", "literal <tab>"), (r"@RG\tSM:x", "no ID"),
                    (r"@RG\tID:" + "x" * 300, "longer than 255")):
        _, err = env.run("-a", "-R", rg, ref, qry, rc=None)
        expect(msg in err, f"bad read group {rg[:12]!r}: expected '{msg}'")
    d = env.path("env_dump")
    env.run("-c", "--dump-intermediates=JSON", ref, qry, extra_env={"MM2_EXTRA_OUT_DIR": d})
    expect(os.path.isdir(os.path.join(d, "chains")), "MM2_EXTRA_OUT_DIR was not used as the dump directory")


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

    bad = env.path("json_bad")
    os.makedirs(os.path.join(bad, "seeds", "MT_orang.json"))
    os.makedirs(os.path.join(bad, "chains"))
    os.symlink("/dev/full", os.path.join(bad, "chains", "MT_orang.json"))
    out, err = env.run("-c", "--extra-out-dir", bad, "--dump-intermediates=JSON", env.ref, env.qry)
    check_paf(out)
    expect("Failed to open file for writing" in err, "unwritable seeds dump not reported")
    expect("Failed to write JSON" in err or "Failed to flush/close" in err, "full-device chains dump not reported")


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
    for every_n in (1, 3):
        out, err = env.run("-t", 2, "-K", "20k", "-c", "--gpu-chain-exact", env.ref, env.path("lr.fq"),
                           extra_env={"MM_GPU_CHAIN_SIMULATE_FAIL": str(every_n)})
        expect("simulated batch failure" in err and "chaining on CPU" in err,
               f"MM_GPU_CHAIN_SIMULATE_FAIL={every_n}: fault not injected or fallback not logged")
        expect(sorted(cpu.splitlines()) == sorted(out.splitlines()),
               f"MM_GPU_CHAIN_SIMULATE_FAIL={every_n}: output differs from CPU")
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


@case
def gpu_align_flush_failure_falls_back(env):
    _need_gpu(env)
    strip = lambda t: sorted(l for l in t.splitlines() if not l.startswith("@PG"))
    for args in (("-t", 2, "-a", env.ref, env.path("lr.fq")), ("-t", 2, "-a", "-x", "splice", *_x3s(env))):
        cpu, _ = env.run(*args)
        for every_n in (1, 3):
            gpu, err = env.run("--gpu-align", *args, extra_env={"MM_GPU_SIMULATE_OOM": str(every_n)})
            expect("simulated flush failure" in err and "falling back to CPU" in err,
                   f"MM_GPU_SIMULATE_OOM={every_n}: fault not injected or fallback not logged")
            expect(strip(cpu) == strip(gpu), f"MM_GPU_SIMULATE_OOM={every_n} {args[3:5]}: output differs from CPU")


def _stress_data(env):
    rng = random.Random(7)
    ref = "".join(rng.choice("ACGT") for _ in range(160000))
    reads = [("long", mutate(rng, ref[20000:130000], 0.02, 0.02), None)]
    for i in range(6):
        s = 2000 + i * 3000
        ins = "".join(rng.choice("ACGT") for _ in range(700))
        reads.append((f"ins{i}", mutate(rng, ref[s:s + 1200], 0.01, 0) + ins + mutate(rng, ref[s + 1200:s + 2400], 0.01, 0), None))
        reads.append((f"inv{i}", ref[s:s + 1500] + revcomp(ref[s + 1500:s + 2300]) + ref[s + 2300:s + 3800], None))
        t = 60000 + i * 8000
        reads.append((f"rext{i}", ref[t:t + 2000] + mutate(rng, ref[t + 2000:t + 5000], 0.15, 0.05), None))
        reads.append((f"lext{i}", mutate(rng, ref[t - 3000:t], 0.15, 0.05) + ref[t:t + 2000], None))
    for i in range(300):
        s = rng.randint(0, len(ref) - 1000)
        reads.append((f"s{i}", mutate(rng, ref[s:s + 1000], 0.02, 0.01), None))
    with open(env.path("stress_ref.fa"), "w") as f:
        f.write(f">stress\n{ref}\n")
    write_fastq(env.path("stress.fq"), reads)
    return env.path("stress_ref.fa"), env.path("stress.fq")


def _primary(sam):
    return sorted((r[0], r[1], r[3]) for r in mapped(check_sam(sam)) if not int(r[1]) & 0x900)


@case
def gpu_align_accumulator_fallbacks(env):
    _need_gpu(env)
    args = ("-t", 1, "-a", *_stress_data(env))
    cpu, _ = env.run(*args)
    for extra in (("--gpu-flush-threshold", 1000000), ("--gpu-flush-threshold", 1),
                  ("--gpu-batch-max-mem", "2m", "--gpu-offload-cells", -1)):
        gpu, _ = env.run("--gpu-align", *extra, *args)
        expect(_primary(cpu) == _primary(gpu), f"--gpu-align {extra}: primary placements differ from CPU")
    expect(len([r for r in records(gpu) if r[0].startswith("inv") and int(r[1]) & 0x800]) > 0,
           "inverted segments produced no supplementary alignment")
    cpu, _ = env.run("--cap-sw-mem", "50m", *args)
    gpu, _ = env.run("--gpu-align", "--cap-sw-mem", "50m", *args)
    expect(_primary(cpu) == _primary(gpu), "--cap-sw-mem: GPU primary placements differ from CPU")


@case
def gpu_align_options_match_cpu(env):
    _need_gpu(env)
    rng = random.Random(29)
    ref, stress = _stress_data(env)
    seq = read_fasta(ref)[0][1]
    write_fastq(env.path("del.fq"), [(f"del{i}", mutate(rng, seq[s:s + 1500], 0.01, 0) + mutate(rng, seq[s + 16500:s + 18000], 0.01, 0), None)
                                     for i, s in enumerate(range(10000, 100000, 15000))])
    with open(env.path("alt_gpu.txt"), "w") as f:
        f.write("MT_orang\n")
    x3s_ref, x3s_qry = _x3s(env)
    with open(env.path("spsc_gpu.tsv"), "w") as f:
        for pos in range(60, 300, 7):
            f.write(f"ref\t{pos}\t+\tD\t{(pos % 11) - 5}\nref\t{pos + 3}\t-\tA\t{(pos % 7) - 3}\n")
    strip = lambda t: sorted(l for l in t.splitlines() if not l.startswith("@PG"))
    lr = env.path("lr.fq")
    for args in (
        ("-c", "--qstrand", env.ref, lr),
        ("-a", "--no-end-flt", "-P", ref, env.path("del.fq")),
        ("-a", "--cap-sw-mem", "1k", "--cap-kalloc", "1m", "--cap-kalloc-largest", "64k", ref, stress),
        ("-a", "--alt", env.path("alt_gpu.txt"), env.path("cat.fa"), env.qry),
        ("-a", "-x", "splice", "-u", "b", x3s_ref, x3s_qry),
        ("-a", "-x", "splice", "--spsc", env.path("spsc_gpu.tsv"), x3s_ref, x3s_qry),
        ("-a", "-x", "map-iclr", env.ref, lr),
        ("-c", "-D", env.path("repeat.fa"), env.path("repeat.fa")),
        # Aggressive z-drop forces the gap-fill CPU redo and second pass after the GPU kernel.
        ("-c", "-x", "map-ont", "-z", "20,10", env.ref, lr),
        ("-c", "-x", "map-ont", "-z", "20,10", env.path("repeat.fa"), env.path("rep_lr.fq")),
        ("-c", "-x", "map-pb", "-z", "15,10", env.data("t-inv.fa"), env.data("q-inv.fa")),
        ("-c", "-x", "splice", "-z", "20,10", env.path("gene.fa"), env.path("jump.fq")),
    ):
        cpu, _ = env.run("-t", 2, *args)
        gpu, _ = env.run("-t", 2, "--gpu-align", *args, extra_env={"MM_GPU_FLUSH_STATS": "1"})
        expect(strip(cpu) == strip(gpu), f"--gpu-align {args[:-2]}: output differs from CPU")


@case
def gpu_chain_config_and_post_chain(env):
    _need_gpu(env)
    args = ("-t", 2, "-a", *_stress_data(env))
    cpu = _primary(env.run(*args)[0])

    def cfg(name, body):
        with open(env.path(name), "w") as f:
            f.write(body if isinstance(body, str) else json.dumps(body))
        return env.path(name)

    for name, body, warning in (
        ("mid128", {"min_n": 16, "score_kernel": {"mid_blockdim": 128}}, None),
        ("mid256", {"min_n": 16, "score_kernel": {"mid_blockdim": 256}}, None),
        ("mid1024", {"min_n": 16, "score_kernel": {"mid_blockdim": 1024}}, None),
        ("mid_bad", {"min_n": 16, "score_kernel": {"mid_blockdim": 100}}, "Unsupported mid_blockdim"),
        ("uneven", {"min_n": 16, "range_kernel": {"blockdim": 512, "anchor_per_block": 1000}}, "not evenly divisible"),
        ("neg_mb", {"min_n": 16, "score_kernel": {"micro_batch": -1}}, "defaulting to 1"),
        ("tiny", {"min_n": 16, "max_total_n": 900, "max_read": 4, "long_seg_buffer_size": 5000,
                  "score_kernel": {"micro_batch": 2, "long_seg_cutoff": 2, "mid_seg_cutoff": 1}},
         "too small"),
    ):
        out, err = env.run("--gpu-chain", "--gpu-cfg", cfg(name + ".json", body), *args)
        expect(_primary(out) == cpu, f"{name}: GPU-chain primary placements differ from CPU")
        expect(warning is None or warning in err, f"{name}: expected '{warning}' in stderr")

    for name, body, error in (
        ("bad_json", '{"min_n": 5,', "cJSON error"),
        ("neg_block", {"range_kernel": {"blockdim": -1}}, "blockdim must be positive"),
        ("neg_apb", {"range_kernel": {"anchor_per_block": -4}}, "anchor_per_block must be positive"),
        ("big_mb", {"score_kernel": {"micro_batch": 999}}, "micro_batch should be less than"),
    ):
        _, err = env.run("--gpu-chain", "--gpu-cfg", cfg(name + ".json", body), *args, rc=None)
        expect(error in err, f"{name}: expected '{error}' in stderr")
    _, err = env.run("--gpu-chain", "-c", env.ref, env.qry, rc=None, extra_env={"HIP_VISIBLE_DEVICES": "-1"})
    expect("no AMD GPU detected" in err, "missing GPU not reported")
    out, err = env.run("--gpu-chain", "--gpu-cfg", env.path("missing.json"), "-c", env.ref, env.qry)
    expect("cannot open --gpu-cfg" in err and check_paf(out), "missing --gpu-cfg not reported")

    min16 = cfg("min16.json", {"min_n": 16})
    out, _ = env.run("-t", 2, "-x", "sr", "-f", "3,1000", "-a", "--gpu-chain", "--gpu-cfg", min16,
                     env.path("repeat.fa"), env.path("rep1.fq"), env.path("rep2.fq"))
    check_sam(out, min_records=240)
    out, _ = env.run("-t", 2, "-c", "--gpu-chain", "--gpu-cfg", min16, env.ref, env.path("lr.fq"))
    check_paf(out)


# ---------------------------------------------------------------------------
# Byte-for-byte equivalence with upstream minimap2 (tests/cli/upstream)
# ---------------------------------------------------------------------------

def _compare_with_upstream(env, *extra):
    up = os.path.join(env.src, "tests", "cli", "upstream")
    with open(os.path.join(up, "manifest.json")) as f:
        cases = json.load(f)["cases"]
    diffs = []
    for c in cases:
        args = [a.replace("{src}", env.src).replace("{work}", env.work) for a in c["args"]]
        out, _ = env.run("-t", 1, *extra, *args)
        got = "".join(l for l in out.splitlines(keepends=True) if not l.startswith("@PG"))
        with gzip.open(os.path.join(up, c["name"] + ".out.gz"), "rt") as f:
            want = f.read()
        if got != want:
            g, w = got.splitlines(), want.splitlines()
            i = next((k for k in range(min(len(g), len(w))) if g[k] != w[k]), min(len(g), len(w)))
            diffs.append(f"{c['name']}: {len(g)} vs {len(w)} lines, first difference at line {i + 1}:\n"
                         f"  got:  {g[i][:200] if i < len(g) else '<end>'}\n"
                         f"  want: {w[i][:200] if i < len(w) else '<end>'}")
    expect(not diffs, "output differs from upstream minimap2:\n" + "\n".join(diffs))


@case
def upstream_cpu_output_identical(env):
    _compare_with_upstream(env)


@case
def gpu_exact_output_matches_upstream(env):
    if not env.gpu or not os.path.exists("/dev/kfd"):
        raise SystemExit(SKIP)
    _compare_with_upstream(env, "--gpu-chain-exact", "--gpu-align")


@case
def gpu_chain_max_occ_rechain(env):
    """Reads inside the 12-copy repeat only map via the post-chain re-chain with a higher max_occ."""
    if not env.gpu or not os.path.exists("/dev/kfd"):
        raise SystemExit(SKIP)
    cfg = env.path("rechain_min16.json")
    with open(cfg, "w") as f:
        json.dump({"min_n": 16}, f)
    args = ("-t", 2, "-c", env.path("repeat.fa"), env.path("rep1.fq"))
    names = lambda text: {r[0] for r in records(text)}
    without, _ = env.run("-f", "5,5", *args)
    cpu, _ = env.run("-f", "5,4000", *args)
    expect(len(names(cpu)) > len(names(without)), "re-chain maps no extra reads; the case no longer exercises it")
    gpu, _ = env.run("-f", "5,4000", "--gpu-chain-exact", "--gpu-cfg", cfg, *args)
    expect(sorted(gpu.splitlines()) == sorted(cpu.splitlines()), "GPU re-chain differs from CPU")


@case
def gpu_chain_push_divergence_is_bounded(env):
    """Default --gpu-chain (push kernel) may break window-boundary ties differently from the CPU; keep it bounded."""
    if not env.gpu or not os.path.exists("/dev/kfd"):
        raise SystemExit(SKIP)
    total = moved = 0
    for preset in ("map-ont", "map-hifi", "map-pb"):
        for cap in (5000, 30):  # 30 makes the max_chain_iter window bind on these repeat reads
            args = ("-t", 2, "-x", preset, "-c", "--max-chain-iter", cap, env.path("repeat.fa"), env.path("rep_lr.fq"))
            gpu, _ = env.run("--gpu-chain", *args)
            cpu, _ = env.run("--max-chain-skip", 2147483647, *args)
            if cap == 5000:
                expect(sorted(gpu.splitlines()) == sorted(cpu.splitlines()),
                       f"{preset}: --gpu-chain differs from CPU although the window cap does not bind")
                continue
            core = lambda text: {"\t".join(l.split("\t")[:12]) for l in text.splitlines()}
            total, moved = total + len(core(cpu)), moved + len(core(cpu) - core(gpu))
            prim = lambda rows: {r[0]: r for r in rows if "tp:A:P" in r}
            gp, cp = prim(check_paf(gpu)), prim(check_paf(cpu))
            for name, cr in cp.items():
                gr = gp.get(name)
                expect(gr is not None, f"{preset} cap={cap}: {name} lost its primary alignment on GPU")
                same_locus = gr[5] == cr[5] and gr[4] == cr[4] and int(gr[7]) < int(cr[8]) and int(cr[7]) < int(gr[8])
                expect(same_locus, f"{preset} cap={cap}: {name} primary moved ({cr[5]}:{cr[7]} -> {gr[5]}:{gr[7]})")
                tag = lambda r: int(next(t for t in r if t.startswith("AS:i:"))[5:])
                expect(abs(tag(gr) - tag(cr)) <= 0.02 * abs(tag(cr)),
                       f"{preset} cap={cap}: {name} AS {tag(cr)} -> {tag(gr)} (>2%)")
    expect(moved <= 0.02 * total, f"{moved} of {total} records change coordinates or MAPQ under --gpu-chain (>2%)")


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
