# Structure of this Branch 

All the datasets used during the internship can be found at /mnt/thera/data/incoming/ksw2

Relevant directories:
* mm2_dum_seqs: contains sequences dumped from minimap2 analyzing the sample dataset
* roofline_data: scripts and counters to build rooflines

Other files:
* .sh scripts have various commands to run ksw2 with different datasets
* ksw2_ext*_single: single thread, single block GPU implementation
* ksw2_ext*_gpu: multi-thread, single block GPU implementation
* ksw2_ext*_multialign: multi-thread, multi block GPU implementation
* ksw2_ext*_packed: multi-thread, multi block GPU implementation leveraging packed math instructions and optimized data fetching

Other documentation available at https://github.com/ROCm/AMD-HPC
