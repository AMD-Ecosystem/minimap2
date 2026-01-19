#!/bin/bash

#SBATCH -p MI250
#SBATCH -N 1
#SBATCH --exclusive
#SBATCH --nodelist=TheraC60

module load gcc/11
module load rocm
# 
# make clean
make 

echo "extd2"

# FOLDER=$HOME/ksw2_workspace/ksw2
# TARGET=$FOLDER/target-celegans-1060.fasta
# QUERY=$FOLDER/query-celegans-1060.fasta
# ./ksw2-test -t extd2_gpu_multialign $TARGET $QUERY > cc_benchmark.txt

# for i in {1..2}
# do
#    ./ksw2-test -t extd2_gpu_multialign -w 128 -z 128 /mnt/thera/data/incoming/ksw2/CElegans_t.fasta /mnt/thera/data/incoming/ksw2/CElegans_q.fasta > benchmark-extd2-bw-zdrop2.txt
# done
# 
# for i in {1..2}
# do
#    ./ksw2-test -t extd2_gpu_multialign -z 128 /mnt/thera/data/incoming/ksw2/CElegans_t.fasta /mnt/thera/data/incoming/ksw2/CElegans_q.fasta > benchmark-extd2-zdrop2.txt
# done
# 
# for i in {1..2}
# do
#    ./ksw2-test -t extd2_gpu_multialign -w 128 /mnt/thera/data/incoming/ksw2/CElegans_t.fasta /mnt/thera/data/incoming/ksw2/CElegans_q.fasta > benchmark-extd2-bw2.txt
# done
# 
# for i in {1..2}
# do
    ./ksw2-test -t extd2_gpu_multialign /mnt/thera/data/incoming/ksw2/CElegans_t.fasta /mnt/thera/data/incoming/ksw2/CElegans_q.fasta > benchmark-extd2-full2.txt
# done

