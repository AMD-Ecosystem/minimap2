"""CPU tests for the mappy Python bindings.

Covers the module-level helpers (version, revcomp, fastx_read, verbose), the
Aligner index/sequence accessors, single/paired ``map()`` with cs/ds/MD tags,
``map_batch()`` and index dumping. GPU modes live in ``test_mappy_gpu.py``.

Set ``MAPPY_SO`` to the built ``mappy*.so`` to test a specific build.
"""

import importlib.util
import os
import sys

import pytest

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), os.pardir, os.pardir))
REF = os.path.join(REPO_ROOT, "test", "MT-human.fa")
QRY = os.path.join(REPO_ROOT, "test", "MT-orang.fa")
MM_F_WEAK_PAIRING = 0x4000000000


def _load_mappy():
    so = os.environ.get("MAPPY_SO")
    if so:
        spec = importlib.util.spec_from_file_location("mappy", so)
        mod = importlib.util.module_from_spec(spec)
        sys.modules["mappy"] = mod
        spec.loader.exec_module(mod)
        return mod
    return __import__("mappy")


mappy = _load_mappy()


@pytest.fixture(scope="module")
def ref():
    (name, seq, _qual), = list(mappy.fastx_read(REF))
    return name, seq


@pytest.fixture(scope="module")
def orang():
    (name, seq, _qual), = list(mappy.fastx_read(QRY))
    return name, seq


@pytest.fixture(scope="module")
def aligner():
    a = mappy.Aligner(REF, preset="map-ont", n_threads=2)
    assert a
    return a


def test_version_helpers():
    vi = mappy.version_info()
    assert mappy.version().startswith(f"{vi['major']}.{vi['minor']}.{vi['patch']}")
    assert mappy.__version__ == mappy.version()
    assert isinstance(mappy.git_version(), str) and mappy.git_version()
    assert isinstance(vi["git_dirty"], bool)


def test_verbose_roundtrip():
    old = mappy.verbose()
    assert mappy.verbose(0) == 0
    assert mappy.verbose() == 0
    assert mappy.verbose(old) == old


@pytest.mark.parametrize("seq,expected", [
    ("ACGTN", "NACGT"),
    ("AACG", "CGTT"),
    (b"GATTACA", "TGTAATC"),
    ("acgt", "acgt"),
    ("", ""),
])
def test_revcomp(seq, expected):
    assert mappy.revcomp(seq) == expected


def test_fastx_read(tmp_path):
    fq = tmp_path / "r.fq"
    fq.write_text("@r1 c1\nACGT\n+\nIIII\n@r2\nGGCC\n+\nJJJJ\n")
    assert list(mappy.fastx_read(str(fq))) == [("r1", "ACGT", "IIII"), ("r2", "GGCC", "JJJJ")]
    assert list(mappy.fastx_read(str(fq), read_comment=True)) == [
        ("r1", "ACGT", "IIII", "c1"), ("r2", "GGCC", "JJJJ", None)]
    assert list(mappy.fastx_read(str(tmp_path / "missing.fa"))) == []


def test_index_accessors(aligner, ref):
    name, seq = ref
    assert aligner.n_seq == 1
    assert aligner.seq_names == [name]
    assert aligner.k == 15 and aligner.w == 10
    assert aligner.seq(name) == seq.upper()
    assert aligner.seq(name, 100, 200) == seq[100:200].upper()
    assert aligner.seq(name, len(seq) - 10, len(seq) + 100) == seq[-10:].upper()
    assert aligner.seq("no_such_contig") is None
    assert aligner.seq(name, len(seq), len(seq) + 5) is None
    assert aligner.seq(name, 50, 50) is None


def test_missing_index_is_falsy(tmp_path):
    a = mappy.Aligner(str(tmp_path / "missing.fa"))
    assert not a
    assert list(a.map("ACGT" * 50)) == []
    assert a.seq("x") is None
    assert a.seq_names is None
    assert a.map_batch(["ACGT" * 50]) == []


def test_unbuildable_index_is_falsy(ref):
    _name, seq = ref
    for a in (mappy.Aligner(REF, k=29), mappy.Aligner(REF, w=300), mappy.Aligner(seq=seq[:5000], k=29)):
        assert not a
        assert list(a.map(seq[100:1100])) == []


def test_long_query_name(aligner, ref):
    _name, seq = ref
    name = "q" * 1000
    hits = list(aligner.map(seq[2000:6000], name=name))
    assert hits and hits[0].r_st == 2000
    assert len(aligner.map_batch([seq[2000:6000]], names=[name])[0]) == len(hits)


def test_map_tags(aligner, orang):
    name, seq = orang
    hits = list(aligner.map(seq[2000:6000], name=name, cs=True, ds=True, MD=True))
    assert hits
    h = hits[0]
    assert h.is_primary and h.read_num == 1
    assert h.ctg == aligner.seq_names[0] and h.ctg_len == len(aligner.seq(h.ctg))
    assert h.cs.startswith(":") and "*" in h.cs
    assert h.ds and h.MD and h.MD[0].isdigit()
    assert h.NM > 0 and 0 < h.mlen <= h.blen
    assert h.cigar_str == "".join(f"{n}{'MIDNSHP=XB'[op]}" for n, op in h.cigar)
    fields = str(h).split("\t")
    assert fields[2] in "+-" and fields[10] == "tp:A:P" and fields[11] == "ts:A:."
    assert any(f.startswith("cg:Z:") for f in fields)
    assert any(f.startswith("cs:Z:") for f in fields)
    assert any(f.startswith("ds:Z:") for f in fields)
    assert any(f.startswith("MD:Z:") for f in fields)

    plain = list(aligner.map(seq[2000:6000].encode(), buf=mappy.ThreadBuffer()))
    assert [(x.r_st, x.r_en, x.cigar_str) for x in plain] == [(x.r_st, x.r_en, x.cigar_str) for x in hits]
    assert plain[0].cs == "" and plain[0].MD == ""


@pytest.mark.parametrize("extra_flags", [None, MM_F_WEAK_PAIRING])
def test_map_paired(ref, extra_flags):
    _name, seq = ref
    a = mappy.Aligner(seq=seq, preset="sr", n_threads=1)
    assert a and a.seq_names == ["N/A"]
    r1 = seq[1000:1150]
    r2 = mappy.revcomp(seq[1300:1450])
    hits = list(a.map(r1, r2, name="pair", cs=True, MD=True, max_frag_len=1000, extra_flags=extra_flags))
    pri = sorted((h.read_num, h.r_st, h.strand, h.cs, h.MD) for h in hits if h.is_primary)
    assert pri == [(1, 1000, 1, ":150", "150"), (2, 1300, -1, ":150", "150")]

    single = list(a.map(r1))
    assert single and single[0].r_st == 1000


def test_map_batch(aligner, orang):
    _name, seq = orang
    chunks = [seq[i:i + 3000] for i in range(0, 12000, 3000)]
    names = [f"q{i}" for i in range(len(chunks))]
    batch = aligner.map_batch(chunks, names=names, n_threads=2, cs=True, ds=True, MD=True)
    assert len(batch) == len(chunks)
    for chunk, hits in zip(chunks, batch):
        single = list(aligner.map(chunk, cs=True, ds=True, MD=True))
        assert [(h.r_st, h.r_en, h.cs, h.ds, h.MD) for h in hits] == [(h.r_st, h.r_en, h.cs, h.ds, h.MD) for h in single]
    assert aligner.map_batch([]) == []
    assert [len(h) for h in aligner.map_batch([b"ACGT" * 5, chunks[0]])][1] > 0


def test_index_dump_and_options(tmp_path, orang):
    mmi = tmp_path / "ref.mmi"
    a = mappy.Aligner(REF, preset="map-ont", fn_idx_out=str(mmi), k=17, w=11)
    assert a and mmi.stat().st_size > 0
    b = mappy.Aligner(str(mmi), min_cnt=2, min_chain_score=20, min_dp_score=30, bw=200, bw_long=5000,
                      best_n=3, max_frag_len=800, extra_flags=0, scoring=[2, 4, 4, 2, 24, 1, 1], sc_ambi=1,
                      max_chain_skip=10)
    assert b and (b.k, b.w) == (17, 11)
    _name, seq = orang
    assert list(b.map(seq[5000:9000]))
    c = mappy.Aligner(REF, scoring=[2, 4, 4, 2])
    assert list(c.map(seq[5000:9000]))
