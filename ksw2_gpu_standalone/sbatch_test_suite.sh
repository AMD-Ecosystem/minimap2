#!/bin/bash

#SBATCH -p MI250
#SBATCH -N 1
#SBATCH --exclusive

module load rocm

bash test_scripts/run_test_suite.sh test_suite -r -t extd2_gpu_single 

bash test_scripts/run_test_suite.sh test_suite -r -t extd2_sse 
