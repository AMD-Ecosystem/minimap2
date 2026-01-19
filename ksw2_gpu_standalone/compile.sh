#!/bin/bash

#SBATCH -p  MI250
#SBATCH -N 1
#SBATCH --exclusive

module load rocm

make 
