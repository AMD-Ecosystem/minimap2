#!/bin/bash

#SBATCH -p MI250
#SBATCH -N 1
#SBATCH --exclusive
#SBATCH --nodelist=TheraC60

module load python
module load rocm
module load gcc/11

WORKSPACE=${HOME}/ksw2_workspace/ksw2-dev
ROOFLINE_FOLDER=${WORKSPACE}/roofline-data

cd ${WORKSPACE}
make

cd ${ROOFLINE_FOLDER}

TARGET=${WORKSPACE}/CEleg_3390_t.fa  # /mnt/thera/data/incoming/ksw2/CElegans_t.fasta
QUERY=${WORKSPACE}/CEleg_3390_q.fa # /mnt/thera/data/incoming/ksw2/CElegans_q.fasta

rm roof-counters-gfx90a.csv results.csv

# # profile with heuristics 
# rocprof -i ${ROOFLINE_FOLDER}/roof-counters-gfx90a.txt ${WORKSPACE}/ksw2-test -w 128 -z 128 -t extd2_gpu_multialign ${TARGET} ${QUERY}
# rocprof --stats ${WORKSPACE}/ksw2-test -w 128 -z 128 -t extd2_gpu_multialign ${TARGET} ${QUERY}
# python3 rooflineExtractor.py -c roof-counters-gfx90a.csv -r results.csv > data-bw-zdrop.txt
# 
# rm roof-counters-gfx90a.csv results.csv
# 
# # profile with bandwidth only 
# rocprof -i ${ROOFLINE_FOLDER}/roof-counters-gfx90a.txt ${WORKSPACE}/ksw2-test -w 128 -t extd2_gpu_multialign ${TARGET} ${QUERY}
# rocprof --stats ${WORKSPACE}/ksw2-test -w 128 -t extd2_gpu_multialign ${TARGET} ${QUERY}
# python3 rooflineExtractor.py -c roof-counters-gfx90a.csv -r results.csv > data-bw.txt
# 
# rm roof-counters-gfx90a.csv results.csv


# # profile with zdrop only 
# rocprof -i ${ROOFLINE_FOLDER}/roof-counters-gfx90a.txt ${WORKSPACE}/ksw2-test -z 128 -t extd2_gpu_multialign ${TARGET} ${QUERY}
# rocprof --stats ${WORKSPACE}/ksw2-test -z 128 -t extd2_gpu_multialign ${TARGET} ${QUERY}
# python3 rooflineExtractor.py -c roof-counters-gfx90a.csv -r results.csv > data-zdrop.txt
# 
# rm roof-counters-gfx90a.csv results.csv
# 
# profile full version
# rocprof -i ${ROOFLINE_FOLDER}/roof-counters-gfx90a.txt ${WORKSPACE}/ksw2-test -t extd2_gpu_multialign ${TARGET} ${QUERY}
# rocprof --stats ${WORKSPACE}/ksw2-test -t extd2_gpu_multialign ${TARGET} ${QUERY}
# python3 rooflineExtractor.py -c roof-counters-gfx90a.csv -r results.csv > data-full.txt
# 
# rm roof-counters-gfx90a.csv results.csv

# profile full version MI300x
rocprof -i ${ROOFLINE_FOLDER}/roof-counters-gfx942.txt ${WORKSPACE}/ksw2-test -t extd2_gpu_multialign ${TARGET} ${QUERY}
rocprof --stats ${WORKSPACE}/ksw2-test -t extd2_gpu_multialign ${TARGET} ${QUERY}
python3 rooflineExtractor.py -c roof-counters-gfx942.csv -r results.csv > data-full.txt

