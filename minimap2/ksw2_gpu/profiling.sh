#!/bin/bash

#SBATCH -p MI250
#SBATCH -N 1
#SBATCH --exclusive

module load rocm/6.4.0
module load python

FOLDER=$HOME/ksw2_workspace/ksw2
TARGET=$FOLDER/target-celegans-1060.fasta
QUERY=$FOLDER/query-celegans-1060.fasta

# # cd $HOME/ksw2_workspace/ksw2/
# # FOLDER=mm2_dump_seqs/
# # TARGET=query-celegans-1060.fasta # FOLDER/MT-human-vs-orang-target.fa
# # QUERY=target-celegans-1060.fasta # $FOLDER/MT-human-vs-orang-query.fa

set -e

make

# echo "-------------------------------------------------------------------"
# echo "KERNEL TRACE"
# rocprofv3 --kernel-trace -T -d latest/kernel-trace -- ./ksw2-test -t extd2_gpu_multialign $TARGET $QUERY 
# 
# echo "-------------------------------------------------------------------"
# echo "GPU HOTSPOTS"
# rocprofv3 --runtime-trace --stats -d latest/gpu-hotspots -- ./ksw2-test -t extd2_gpu_multialign $TARGET $QUERY 
# 
# echo "-------------------------------------------------------------------"
# echo "TIMELINE TRACE OF DEVICE"
# rocprofv3 --runtime-trace --output-format pftrace -d latest/device-timeline-trace -- ./ksw2-test -t extd2_gpu_multialign $TARGET $QUERY
# 
# echo "-------------------------------------------------------------------"
# echo "REGISTER USAGE AT RUNTIME"
# echo "pmc: SQ_WAVES" >> prof.txt
# rocprofv3 -i prof.txt -d latest/runtime-reg-usage -- ./ksw2-test -t extd2_gpu_multialign $TARGET $QUERY
# 
# echo "-------------------------------------------------------------------"
# echo "TIMELINE TRACE OF HOST AND DEVICE"
# # rocprof-sys-avail -G ~/.rocprof-sys.cfg
# export ROCPROFSYS_CONFIG_FILE=~/.rocprof-sys.cfg
# rocprof-sys-run -o latest/host-device-timeline-trace -- ./ksw2-test -t extd2_gpu_multialign $TARGET $QUERY
# 
# echo "-------------------------------------------------------------------"
# echo "ROOFLINE"
# rocprof-compute profile -p 2buffering_benchmark/roofline1060/ksw2_extd2_gpu_multialign/MI200 -n ksw2_extd2_gpu_multialign --roof-only --kernel-names --device 0 -- ./ksw2-test -t extd2_gpu_multialign $TARGET $QUERY
 
echo "-------------------------------------------------------------------"
echo "KERNEL PERFORMANCE METRICS"
# rocprof-compute analyze --list-stats -p workloads/ksw2_extd2_gpu_multialign/MI200
rocprof-compute profile -p benchmark/kernel-perf-metrics1k/ksw2_extd2_gpu_multialign/MI200 -n ksw2_extd2_gpu_multialign --no-roof -- ./ksw2-test -t extd2_gpu_multialign $TARGET $QUERY 
rocprof-compute analyze --dispatch 8 -p benchmark/kernel-perf-metrics1k/ksw2_extd2_gpu_multialign/MI200 >& benchmark/latest-report1k.txt
