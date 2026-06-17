#!/usr/bin/env python3
"""Acquire the extra ground-truth datasets for minimap2 correctness verification.

This complements ``download_preset_data.py`` (real preset reads + reference) by
fetching/generating the ground-truth and feature-flag inputs:

  anno   GENCODE GRCh38 annotation (GTF -> BED12 via paftools.js gff2bed).
         Unblocks --junc-bed/-j/--jump-pass1, derived .spsc, and junceval.
  giab   GIAB HG002 v4.2.1 benchmark VCF + high-confidence BED (variant-calling
         concordance ground truth for the genomic presets).
  sim    Simulated reads generated from ref.fa for paftools.js mapeval
         (absolute-truth floor): ONT/HiFi/CLR via pbsim3, Illumina via dwgsim.

Real per-preset input reads (including the splice RNA sets: SG-NEx ONT cDNA /
direct-RNA and ENCODE short-read RNA-seq) are downloaded by
``download_preset_data.py`` instead — this script only fetches ground-truth and
feature-flag inputs.

Any other accession can be fetched with --url/--into instead of guessing a path.

Everything is idempotent: existing/extracted outputs are skipped. Steps whose
required tool is missing are skipped with an actionable message rather than
failing the whole run.
"""

import argparse
import gzip
import os
import shutil
import subprocess
import sys
from dataclasses import dataclass, field
from pathlib import Path

try:
    import requests
except ImportError:  # pragma: no cover - clearer message than a raw traceback
    sys.stderr.write("error: the 'requests' package is required (pip install requests)\n")
    raise

BOLD = "\033[1m"
DIM = "\033[2m"
GREEN = "\033[32m"
YELLOW = "\033[33m"
CYAN = "\033[36m"
RED = "\033[31m"
RESET = "\033[0m"
NO_COLOR = os.environ.get("NO_COLOR") is not None
CHUNK_SIZE = 8 * 1024 * 1024
SEP = "━" * 72

DEFAULT_DEST = "/scratch/users/rocm-ls/minimap2/input/preset_data"
REPO_ROOT = Path(__file__).resolve().parent.parent
PAFTOOLS = REPO_ROOT / "misc" / "paftools.js"


def _c(code: str, text: str) -> str:
    return text if NO_COLOR else f"{code}{text}{RESET}"


def human_size(nbytes: int) -> str:
    n = float(nbytes)
    for unit in ("B", "KB", "MB", "GB", "TB"):
        if n < 1024:
            return f"{n:.1f} {unit}"
        n /= 1024
    return f"{n:.1f} PB"


def have(tool: str) -> bool:
    return shutil.which(tool) is not None


# ── Dataset registry ─────────────────────────────────────────────────────────


@dataclass
class Item:
    component: str           # anno | giab
    label: str
    subdir: str
    filename: str            # downloaded artifact (under dest/subdir)
    url: str
    size_hint: str = ""
    decompress_to: str | None = None  # gunzip target (under dest/subdir)


# GENCODE: comprehensive annotation on the primary assembly (EBI mirror is the
# canonical GENCODE FTP). Release pinned for reproducibility; bump deliberately.
GENCODE_RELEASE = "46"
GENCODE_BASE = (
    f"https://ftp.ebi.ac.uk/pub/databases/gencode/Gencode_human/release_{GENCODE_RELEASE}"
)

# GIAB HG002 (NA24385/son) v4.2.1 small-variant benchmark on GRCh38.
GIAB_BASE = (
    "https://ftp-trace.ncbi.nlm.nih.gov/ReferenceSamples/giab/release/"
    "AshkenazimTrio/HG002_NA24385_son/NISTv4.2.1/GRCh38"
)

ITEMS: list[Item] = [
    Item(
        component="anno",
        label=f"GENCODE v{GENCODE_RELEASE} GRCh38 comprehensive annotation (GTF)",
        subdir="anno",
        filename=f"gencode.v{GENCODE_RELEASE}.annotation.gtf.gz",
        url=f"{GENCODE_BASE}/gencode.v{GENCODE_RELEASE}.annotation.gtf.gz",
        size_hint="~50 MB",
        decompress_to=f"gencode.v{GENCODE_RELEASE}.annotation.gtf",
    ),
    Item(
        component="giab",
        label="GIAB HG002 v4.2.1 benchmark VCF (GRCh38)",
        subdir="giab",
        filename="HG002_GRCh38_1_22_v4.2.1_benchmark.vcf.gz",
        url=f"{GIAB_BASE}/HG002_GRCh38_1_22_v4.2.1_benchmark.vcf.gz",
        size_hint="~60 MB",
    ),
    Item(
        component="giab",
        label="GIAB HG002 v4.2.1 high-confidence regions (BED)",
        subdir="giab",
        filename="HG002_GRCh38_1_22_v4.2.1_benchmark_noinconsistent.bed",
        url=f"{GIAB_BASE}/HG002_GRCh38_1_22_v4.2.1_benchmark_noinconsistent.bed",
        size_hint="~6 MB",
    ),
    Item(
        component="giab",
        label="GIAB HG002 v4.2.1 benchmark VCF index (tbi)",
        subdir="giab",
        filename="HG002_GRCh38_1_22_v4.2.1_benchmark.vcf.gz.tbi",
        url=f"{GIAB_BASE}/HG002_GRCh38_1_22_v4.2.1_benchmark.vcf.gz.tbi",
        size_hint="~2 MB",
    ),
]


# ── Download / post-process helpers ──────────────────────────────────────────


def download_file(url: str, dest: Path, dry_run: bool = False) -> bool:
    if dry_run:
        print(f"    {_c(DIM, 'dry-run:')} {url}")
        return True
    tmp = dest.with_suffix(dest.suffix + ".part")
    try:
        with requests.get(url, stream=True, timeout=(15, 120)) as resp:
            resp.raise_for_status()
            total = int(resp.headers.get("content-length", 0))
            done = 0
            with open(tmp, "wb") as f:
                for chunk in resp.iter_content(chunk_size=CHUNK_SIZE):
                    f.write(chunk)
                    done += len(chunk)
                    if total and not NO_COLOR:
                        pct = 100 * done / total
                        print(f"\r    {dest.name}: {pct:5.1f}% "
                              f"({human_size(done)}/{human_size(total)})", end="", flush=True)
            if total and not NO_COLOR:
                print()
        tmp.rename(dest)
        print(f"    {_c(GREEN, '✓ downloaded')} ({human_size(dest.stat().st_size)})")
        return True
    except (requests.RequestException, OSError) as exc:
        print(f"    {_c(RED, 'ERROR:')} {exc}")
        tmp.unlink(missing_ok=True)
        return False


def decompress_gz(src: Path, dst: Path) -> bool:
    tmp = dst.with_suffix(dst.suffix + ".tmp")
    try:
        print(f"    decompressing → {dst.name} ...", end=" ", flush=True)
        with gzip.open(src, "rb") as gz, open(tmp, "wb") as out:
            shutil.copyfileobj(gz, out, CHUNK_SIZE)
        tmp.rename(dst)
        print(_c(GREEN, f"OK ({human_size(dst.stat().st_size)})"))
        return True
    except (OSError, gzip.BadGzipFile) as exc:
        print(_c(RED, f"FAILED: {exc}"))
        tmp.unlink(missing_ok=True)
        return False


def run_gff2bed(gtf: Path, bed12: Path, dry_run: bool) -> bool:
    """GTF → BED12 via `k8 paftools.js gff2bed` (splice junction truth)."""
    if bed12.exists():
        print(f"    {_c(GREEN, '✓ already converted')} ({bed12.name})")
        return True
    if not have("k8"):
        print(f"    {_c(YELLOW, 'skip gff2bed:')} 'k8' not found "
              f"(install k8 to run paftools.js, then re-run --components anno)")
        return True
    if not PAFTOOLS.exists():
        print(f"    {_c(YELLOW, 'skip gff2bed:')} {PAFTOOLS} missing")
        return True
    if dry_run:
        print(f"    {_c(DIM, 'dry-run:')} k8 {PAFTOOLS} gff2bed {gtf.name} > {bed12.name}")
        return True
    tmp = bed12.with_suffix(".tmp")
    try:
        print(f"    gff2bed → {bed12.name} ...", end=" ", flush=True)
        with open(tmp, "wb") as out:
            subprocess.run(["k8", str(PAFTOOLS), "gff2bed", str(gtf)],
                           stdout=out, check=True)
        tmp.rename(bed12)
        print(_c(GREEN, f"OK ({human_size(bed12.stat().st_size)})"))
        return True
    except (subprocess.CalledProcessError, OSError) as exc:
        print(_c(RED, f"FAILED: {exc}"))
        tmp.unlink(missing_ok=True)
        return False


# ── Read simulation (mapeval ground truth) ───────────────────────────────────


@dataclass
class SimSpec:
    name: str          # output basename
    preset: str        # minimap2 preset the reads target
    tool: str          # required simulator binary
    note: str = ""


SIMS: list[SimSpec] = [
    SimSpec("sim.map-ont", "map-ont", "pbsim3", "ONT R10 error model"),
    SimSpec("sim.map-hifi", "map-hifi", "pbsim3", "HiFi/CCS error model"),
    SimSpec("sim.map-pb", "map-pb", "pbsim3", "CLR error model"),
    SimSpec("sim.sr", "sr", "dwgsim", "Illumina paired-end"),
]


def simulate(spec: SimSpec, ref: Path, out_dir: Path, depth: float, dry_run: bool) -> bool:
    """Generate simulated reads from ``ref`` for one preset.

    Only emits the simulator command when the tool is available; otherwise
    prints actionable guidance. mapeval consumes the simulator's truth coords
    embedded in the read names (pbsim3 maf / dwgsim).
    """
    out_dir.mkdir(parents=True, exist_ok=True)
    sentinel = out_dir / f"{spec.name}.fastq"
    if sentinel.exists() or (out_dir / f"{spec.name}.bwa.read1.fastq.gz").exists():
        print(f"    {_c(GREEN, '✓ already simulated')} ({spec.name})")
        return True
    if not have(spec.tool):
        print(f"    {_c(YELLOW, f'skip {spec.name}:')} '{spec.tool}' not found "
              f"({spec.note}); install it, then re-run --components sim")
        return True
    if dry_run:
        print(f"    {_c(DIM, 'dry-run:')} simulate {spec.name} with {spec.tool} "
              f"(depth {depth}×) from {ref.name}")
        return True

    try:
        if spec.tool == "pbsim3":
            # pbsim3 writes <prefix>_*.fastq + .maf (truth). Caller picks the
            # error model that matches the preset via PBSIM_MODEL if set.
            model = os.environ.get("PBSIM_MODEL", "")
            cmd = ["pbsim", "--strategy", "wgs", "--method", "errhmm",
                   "--depth", str(depth), "--genome", str(ref),
                   "--prefix", str(out_dir / spec.name)]
            if model:
                cmd += ["--errhmm", model]
            print(f"    simulating {spec.name} (pbsim3, depth {depth}×) ...", flush=True)
            subprocess.run(cmd, check=True)
        elif spec.tool == "dwgsim":
            print(f"    simulating {spec.name} (dwgsim) ...", flush=True)
            subprocess.run(["dwgsim", "-C", str(depth), str(ref),
                            str(out_dir / spec.name)], check=True)
        print(f"    {_c(GREEN, '✓ simulated')} ({spec.name})")
        return True
    except (subprocess.CalledProcessError, OSError) as exc:
        print(f"    {_c(RED, 'FAILED:')} {exc}")
        return False


# ── Main ─────────────────────────────────────────────────────────────────────

COMPONENTS = ("anno", "giab", "sim")


def run(args: argparse.Namespace) -> int:
    dest = Path(args.dest)
    selected = (
        set(COMPONENTS) if args.components == "all"
        else {c.strip() for c in args.components.split(",")}
    )
    unknown = selected - set(COMPONENTS)
    if unknown:
        print(f"{_c(RED, 'unknown components:')} {', '.join(sorted(unknown))}")
        print(f"  valid: {', '.join(COMPONENTS)}")
        return 2

    print()
    print(_c(DIM, SEP))
    print(f"  {_c(BOLD, 'v2.31 verification data acquisition')}")
    print(f"  Destination: {_c(CYAN, str(dest))}")
    print(f"  Components:  {_c(CYAN, ', '.join(sorted(selected)))}")
    if args.dry_run:
        print(f"  Mode:        {_c(YELLOW, 'DRY RUN')}")
    print(_c(DIM, SEP))

    failed = 0

    # Download-based components (anno, giab)
    dl_items = [it for it in ITEMS if it.component in selected]
    for i, it in enumerate(dl_items, 1):
        target = dest / it.subdir / it.filename
        extracted = dest / it.subdir / it.decompress_to if it.decompress_to else None
        target.parent.mkdir(parents=True, exist_ok=True)

        print()
        print(f"  {_c(BOLD, f'[{it.component}]')} {it.label}")
        print(f"    file: {_c(DIM, it.filename)}  ({it.size_hint})")

        if extracted and extracted.exists():
            print(f"    {_c(GREEN, '✓ already extracted')} ({extracted.name})")
        elif target.exists():
            print(f"    {_c(GREEN, '✓ already downloaded')} ({human_size(target.stat().st_size)})")
            if extracted and not args.dry_run and not decompress_gz(target, extracted):
                failed += 1
        else:
            if download_file(it.url, target, dry_run=args.dry_run):
                if extracted and not args.dry_run and not decompress_gz(target, extracted):
                    failed += 1
            else:
                failed += 1

    # GENCODE GTF → BED12 (after the GTF is in place)
    if "anno" in selected:
        gtf = dest / "anno" / f"gencode.v{GENCODE_RELEASE}.annotation.gtf"
        bed12 = dest / "anno" / "gencode.bed12"
        if gtf.exists() or args.dry_run:
            print()
            print(f"  {_c(BOLD, '[anno]')} GTF → BED12 (paftools.js gff2bed)")
            if not run_gff2bed(gtf, bed12, args.dry_run):
                failed += 1

    # Simulation component
    if "sim" in selected:
        ref = Path(args.ref) if args.ref else dest / "ref.fa"
        print()
        print(f"  {_c(BOLD, '[sim]')} simulated reads for mapeval (ref: {ref.name})")
        if not ref.exists() and not args.dry_run:
            print(f"    {_c(YELLOW, 'skip sim:')} reference {ref} not found "
                  f"(run download_preset_data.py --presets ref, or pass --ref)")
        else:
            for spec in SIMS:
                if not simulate(spec, ref, dest / "sim", args.sim_depth, args.dry_run):
                    failed += 1

    print()
    print(_c(DIM, SEP))
    if failed:
        print(f"  {_c(RED, f'{failed} step(s) failed')}")
    else:
        print(f"  {_c(GREEN, 'done')}")
    # Pointer for any additional accession-specific pulls.
    if not args.quiet:
        print()
        print(f"  {_c(BOLD, 'Need a different accession?')} fetch one explicitly, e.g.:")
        print(f"        {_c(DIM, '$')} {sys.argv[0]} --url <FASTQ_URL> "
              f"--into splice-sr/extra_R1.fastq.gz --decompress")
    print(_c(DIM, SEP))
    return 1 if failed else 0


def fetch_url(args: argparse.Namespace) -> int:
    """--url mode: fetch one explicit file into dest/<--into>."""
    dest = Path(args.dest)
    rel = args.into or Path(args.url).name
    target = dest / rel
    target.parent.mkdir(parents=True, exist_ok=True)
    print(f"  fetch {_c(CYAN, args.url)}")
    print(f"     → {_c(CYAN, str(target))}")
    if target.exists():
        print(f"    {_c(GREEN, '✓ already present')} ({human_size(target.stat().st_size)})")
        return 0
    ok = download_file(args.url, target, dry_run=args.dry_run)
    if ok and not args.dry_run and target.suffix == ".gz" and args.decompress:
        decompress_gz(target, target.with_suffix(""))
    return 0 if ok else 1


def main() -> None:
    p = argparse.ArgumentParser(
        description="Acquire ground-truth verification datasets (annotation, GIAB, simulated reads).",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog=(
            "components: anno (GENCODE→BED12), giab (HG002 v4.2.1), sim (simulated reads)\n"
            "examples:\n"
            "  %(prog)s --components anno,giab\n"
            "  %(prog)s --components sim --ref /path/ref.fa --sim-depth 1\n"
            "  %(prog)s --url <FASTQ_URL> --into splice-sr/encode_R1.fastq.gz\n"
            "  %(prog)s --dry-run"
        ),
    )
    p.add_argument("--dest", default=DEFAULT_DEST,
                   help="destination preset_data root (default: %(default)s)")
    p.add_argument("--components", default="all",
                   help="comma-separated: anno,giab,sim or 'all' (default: all)")
    p.add_argument("--ref", default=None,
                   help="reference FASTA for simulation (default: <dest>/ref.fa)")
    p.add_argument("--sim-depth", type=float, default=1.0,
                   help="simulated read depth (default: %(default)s×)")
    p.add_argument("--url", default=None,
                   help="fetch a single explicit URL (for SG-NEx/ENCODE accessions)")
    p.add_argument("--into", default=None,
                   help="with --url: destination path relative to --dest")
    p.add_argument("--decompress", action="store_true",
                   help="with --url: gunzip a .gz after download")
    p.add_argument("--dry-run", action="store_true",
                   help="show actions without downloading/generating")
    p.add_argument("--list", action="store_true",
                   help="list registered items and exit")
    p.add_argument("--quiet", "-q", action="store_true",
                   help="suppress the manual-items hint")
    args = p.parse_args()

    if args.list:
        print("components:", ", ".join(COMPONENTS))
        for it in ITEMS:
            print(f"  [{it.component}] {it.subdir}/{it.filename}  ({it.size_hint})")
        for s in SIMS:
            print(f"  [sim] {s.name}  preset={s.preset} tool={s.tool}")
        sys.exit(0)

    if args.url:
        sys.exit(fetch_url(args))

    sys.exit(run(args))


if __name__ == "__main__":
    main()
