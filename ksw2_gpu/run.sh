#!/bin/bash

#SBATCH -p MI250
#SBATCH -N 1
#SBATCH --exclusive

# module load python
module load rocm/6.4.0
module load gcc/11

# python3 plot_length_cc.py

rm out_gpu1 out_gpu2 out_sse1 out_sse2 out_long_gpu out_long_sse

make

echo $(hostname)

echo "-------------------------------"
echo "First benchmark"

./ksw2-test -t extd2_gpu_packed -C mm2_dump_seqs/MT-human-vs-orang-target.fa mm2_dump_seqs/MT-human-vs-orang-query.fa > out_gpu1_cigar
./ksw2-test -t extd2_sse -C mm2_dump_seqs/MT-human-vs-orang-target.fa mm2_dump_seqs/MT-human-vs-orang-query.fa > out_sse1_cigar

diff out_gpu1_cigar out_sse1_cigar

echo "-------------------------------"
echo "Second benchmark"

./ksw2-test -t extd2_gpu_packed -C mm2_dump_seqs/t-inv-vs-q-inv-target.fa mm2_dump_seqs/t-inv-vs-q-inv-query.fa > out_gpu2_cigar
./ksw2-test -t extd2_sse -C mm2_dump_seqs/t-inv-vs-q-inv-target.fa mm2_dump_seqs/t-inv-vs-q-inv-query.fa > out_sse2_cigar

diff out_gpu2_cigar out_sse2_cigar

echo "-------------------------------"
echo "Long-read benchmark"

./ksw2-test -t extd2_gpu_packed -C mm2_dump_seqs/target.fa mm2_dump_seqs/query.fa > out_long_gpu_cigar
./ksw2-test -t extd2_sse -C mm2_dump_seqs/target.fa mm2_dump_seqs/query.fa > out_long_sse_cigar

diff out_long_gpu_cigar out_long_sse_cigar

echo "-------------------------------"

# echo "----------- all heuristics ---------------"
# ./ksw2-test -t extd2_gpu_multialign -w 128 -z 128 /mnt/thera/data/incoming/ksw2/CElegans_t.fasta /mnt/thera/data/incoming/ksw2/CElegans_q.fasta > out_allheur20
# echo "------------- zdrop only -----------------"
# ./ksw2-test -t extd2_gpu_multialign -z 128 /mnt/thera/data/incoming/ksw2/CElegans_t.fasta /mnt/thera/data/incoming/ksw2/CElegans_q.fasta > out_zdrop20
# echo "------------- bandw only -----------------"
# ./ksw2-test -t extd2_gpu_multialign -w 128 /mnt/thera/data/incoming/ksw2/CElegans_t.fasta /mnt/thera/data/incoming/ksw2/CElegans_q.fasta > out_bw20
# echo "----------- full alignment --_------------"
# ./ksw2-test -t extd2_gpu_multialign /mnt/thera/data/incoming/ksw2/CElegans_t.fasta /mnt/thera/data/incoming/ksw2/CElegans_q.fasta > out_full220
