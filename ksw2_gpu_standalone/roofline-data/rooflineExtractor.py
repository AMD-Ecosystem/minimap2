import pandas as pd
from tabulate import tabulate
import numpy as np
import abc
import time
import pdb
import sys
import argparse

from pathlib import Path

import matplotlib.pyplot as plt
import matplotlib.ticker as mtick
from matplotlib.lines import Line2D
from matplotlib.patches import Patch

from scipy.stats import gmean

plt.rcParams.update({'font.size': 12})

sigRuntime = 10  # Default value, can be changed from command line
numCUs = 228  # total compute units on MI300A
peakBandwidth = 3700  # peak bandwidth estimate

# Get filenames from input args
parser = argparse.ArgumentParser()
parser.add_argument('-c', '--counter', required=True, help='Provide roof_counters.csv filename from rocprof -i')
parser.add_argument('-r', '--results', required=True, help='Provide results.csv filename from rocprof --stats')
parser.add_argument('-m', '--hw-metrics', help='Provide hw_metrics.csv filename from rocSTAR')
parser.add_argument('--sig-runtime', required=False, default=10, type=float, help='Provide the percentage of runtime considered "significant" for analysis (kernels under that percentage will be omitted)')
parser.add_argument('-p', '--plot', action='store_true', required=False, help='Generate plots')
parser.add_argument('-d', '--dump', action='store_true', required=False, help='Dump DataFrame to csv')

args = parser.parse_args()




roofCountFilename = ""
statFlename = ""
runtimeFilename = ""
hwFilename = ""


last_dot_index = args.counter.rfind('.')
roofCountFilename = args.counter[:last_dot_index] # everything before .csv
last_dot_index = args.results.rfind('.')
runtimeFilename = args.results.rfind('.')  # everything before .csv
if args.hw_metrics != None:
    last_dot_index = args.hw_metrics.rfind('.')
    hwFilename = args.hw_metrics[:last_dot_index]  # everything before .csv

sigRuntime = args.sig_runtime

# Load roof counters into pandas df
df_roof = pd.read_csv(args.counter)

# Check if empty
if df_roof.empty:
  print('Input roof counters file is empty')
  quit() 

# Clean clutter from kernel names
def cleanKernelNames(df):
    # Clean kernel names to remove text between (), <>, []
    df['KernelName'] = df['KernelName'].str.replace(r"\(.*\)","", regex=True).str.replace(r"\<.*\>","", regex=True).str.replace(r"\[.*\]","", regex=True)
    # Remove more clutter
    df['KernelName'] = df['KernelName'].str.replace("void", "")
    df['KernelName'] = df['KernelName'].str.replace("__amd_rocclr_", "")
    df['KernelName'] = df['KernelName'].str.replace("rocprim::detail::", "").str.strip()

cleanKernelNames(df_roof)

df_roof = df_roof.drop('sig', axis=1)
df_roof = df_roof.drop('obj', axis=1)
# Aggregate all instances of the kernel
df = df_roof.groupby('KernelName', sort=False).mean().reset_index()


# Get runtime stats
df_runtime = pd.read_csv(args.results)
cleanKernelNames(df_runtime)

totalRuntimes = df_runtime.groupby('KernelName')['DurationNs'].sum()
averageRuntimes = df_runtime.groupby('KernelName')['DurationNs'].mean()
percentRuntimes = df_runtime.groupby('KernelName').sum()['DurationNs']/df_runtime['DurationNs'].sum()*100

df = pd.merge(df, totalRuntimes, on='KernelName').rename(columns={"DurationNs":"RuntimeNs"})
df = pd.merge(df, averageRuntimes, on='KernelName').rename(columns={"DurationNs":"AverageNs"})
df = pd.merge(df, percentRuntimes, on='KernelName').rename(columns={"DurationNs":"Percentage"})

insigKernels = len(df[df['Percentage'] < sigRuntime])  # save this value for guided analysis
# Remove kernels with insignificant runtime
df = df[df['Percentage'] >= sigRuntime]


# Compute total flops, AI's
def computeFlops(df):
    # Compute total achieved FLOPs for each datatype (FP16, FP32, FP64)
    ## Scalar Ops
    df['TOTAL_SALU'] = df.apply(lambda row: row.SQ_INSTS_SALU, axis = 1)
    ## Vector Ops
    df['TOTAL_VALU_F16'] = df.apply(lambda row: (64 * (row.SQ_INSTS_VALU_ADD_F16 + row.SQ_INSTS_VALU_MUL_F16 + row.SQ_INSTS_VALU_TRANS_F16 + 2 * row.SQ_INSTS_VALU_FMA_F16)), axis = 1)
    df['TOTAL_VALU_F32'] = df.apply(lambda row: (64 * (row.SQ_INSTS_VALU_ADD_F32 + row.SQ_INSTS_VALU_MUL_F32 + row.SQ_INSTS_VALU_TRANS_F32 + 2 * row.SQ_INSTS_VALU_FMA_F32)), axis = 1)
    df['TOTAL_VALU_F64'] = df.apply(lambda row: (64 * (row.SQ_INSTS_VALU_ADD_F64 + row.SQ_INSTS_VALU_MUL_F64 + row.SQ_INSTS_VALU_TRANS_F64 + 2 * row.SQ_INSTS_VALU_FMA_F64)), axis = 1)
    df['TOTAL_VALU_I32'] = df.apply(lambda row: (64 * row.SQ_INSTS_VALU_INT32), axis = 1)
    df['TOTAL_VALU_I64'] = df.apply(lambda row: (64 * row.SQ_INSTS_VALU_INT64), axis = 1)
    ## Matrix Ops
    df['TOTAL_MOPS_F16'] = df.apply(lambda row: (512 * row.SQ_INSTS_VALU_MFMA_MOPS_F16), axis = 1)
    df['TOTAL_MOPS_BF16'] = df.apply(lambda row: (512 * row.SQ_INSTS_VALU_MFMA_MOPS_BF16), axis = 1)
    df['TOTAL_MOPS_F32'] = df.apply(lambda row: (512 * row.SQ_INSTS_VALU_MFMA_MOPS_F32), axis = 1)
    df['TOTAL_MOPS_F64'] = df.apply(lambda row: (512 * row.SQ_INSTS_VALU_MFMA_MOPS_F64), axis = 1)
    ## Total
    df['TOTAL_OPS'] = df.apply(lambda row: row.TOTAL_SALU + row.TOTAL_VALU_F16 + row.TOTAL_VALU_F32 + row.TOTAL_VALU_F64 + row.TOTAL_VALU_I32 + row.TOTAL_VALU_I64 + row.TOTAL_MOPS_F16 + row.TOTAL_MOPS_BF16 + row.TOTAL_MOPS_F32 + row.TOTAL_MOPS_F64, axis = 1)

    # Compute Bandwidths
    ## LDS
    df['BW_LDS'] = df.apply(lambda row: (32 * 4 * (row.SQ_LDS_IDX_ACTIVE - row.SQ_LDS_BANK_CONFLICT)), axis = 1)
    df['BW_LDS_ATOMICS'] = df.apply(lambda row: 64 * (row.TCP_TCC_ATOMIC_WITH_RET_REQ_sum + row.TCP_TCC_ATOMIC_WITHOUT_RET_REQ_sum), axis = 1)
    ## L2
    df['BW_L2'] = df.apply(lambda row: (64 * row.TCP_TCC_READ_REQ_sum + 64 * row.TCP_TCC_WRITE_REQ_sum + row.BW_LDS_ATOMICS), axis = 1)
    ## vL1D
    df['BW_vL1d'] = df.apply(lambda row: (64 * row.TCP_TOTAL_CACHE_ACCESSES_sum), axis = 1)
    ## HBM

    ### Check Architecture
    if df.keys().str.contains('TCC_BUBBLE').sum() > 0:
        # We have a gfx942 arch counter file
        df['BW_HBM'] = df.apply(lambda row: (128 * row.TCC_BUBBLE_sum + 32 * row.TCC_EA0_RDREQ_32B_sum + 64 * (row.TCC_EA0_RDREQ_sum - row.TCC_BUBBLE_sum - row.TCC_EA0_RDREQ_32B_sum) + 32 * (row.TCC_EA0_WRREQ_sum - row.TCC_EA0_WRREQ_64B_sum) + 64 * row.TCC_EA0_WRREQ_64B_sum), axis = 1)
    else:
        df['BW_HBM'] = df.apply(lambda row: (32 * row.TCC_EA_RDREQ_32B_sum + 64 * (row.TCC_EA_RDREQ_sum - row.TCC_EA_RDREQ_32B_sum) + 32 * (row.TCC_EA_WRREQ_sum - row.TCC_EA_WRREQ_64B_sum) + 64 * row.TCC_EA_WRREQ_64B_sum), axis = 1)

    # Compute AI for each part of memory hierarchy (HBM, L2, L1)
    ## LDS
    df['AI_LDS_TOT'] = df['TOTAL_OPS'].divide(df['BW_LDS']).replace(np.inf, 0).replace(np.nan, 0)
    df['AI_LDS_SALU'] = df['TOTAL_SALU'].divide(df['BW_LDS']).replace(np.inf, 0).replace(np.nan, 0)
    df['AI_LDS_VALU_F16'] = df['TOTAL_VALU_F16'].divide(df['BW_LDS']).replace(np.inf, 0).replace(np.nan, 0)
    df['AI_LDS_VALU_F32'] = df['TOTAL_VALU_F32'].divide(df['BW_LDS']).replace(np.inf, 0).replace(np.nan, 0)
    df['AI_LDS_VALU_F64'] = df['TOTAL_VALU_F64'].divide(df['BW_LDS']).replace(np.inf, 0).replace(np.nan, 0)
    df['AI_LDS_VALU_I32'] = df['TOTAL_VALU_I32'].divide(df['BW_LDS']).replace(np.inf, 0).replace(np.nan, 0)
    df['AI_LDS_VALU_I64'] = df['TOTAL_VALU_I64'].divide(df['BW_LDS']).replace(np.inf, 0).replace(np.nan, 0)
    df['AI_LDS_MOPS_F16'] = df['TOTAL_MOPS_F16'].divide(df['BW_LDS']).replace(np.inf, 0).replace(np.nan, 0)
    df['AI_LDS_MOPS_BF16'] = df['TOTAL_MOPS_BF16'].divide(df['BW_LDS']).replace(np.inf, 0).replace(np.nan, 0)
    df['AI_LDS_MOPS_F32'] = df['TOTAL_MOPS_F32'].divide(df['BW_LDS']).replace(np.inf, 0).replace(np.nan, 0)
    df['AI_LDS_MOPS_F64'] = df['TOTAL_MOPS_F64'].divide(df['BW_LDS']).replace(np.inf, 0).replace(np.nan, 0)
    ## L2
    df['AI_L2_TOT'] = df['TOTAL_OPS'].divide(df['BW_L2']).replace(np.inf, 0).replace(np.nan, 0)
    df['AI_L2_SALU'] = df['TOTAL_SALU'].divide(df['BW_L2']).replace(np.inf, 0).replace(np.nan, 0)
    df['AI_L2_VALU_F16'] = df['TOTAL_VALU_F16'].divide(df['BW_L2']).replace(np.inf, 0).replace(np.nan, 0)
    df['AI_L2_VALU_F32'] = df['TOTAL_VALU_F32'].divide(df['BW_L2']).replace(np.inf, 0).replace(np.nan, 0)
    df['AI_L2_VALU_F64'] = df['TOTAL_VALU_F64'].divide(df['BW_L2']).replace(np.inf, 0).replace(np.nan, 0)
    df['AI_L2_VALU_I32'] = df['TOTAL_VALU_I32'].divide(df['BW_L2']).replace(np.inf, 0).replace(np.nan, 0)
    df['AI_L2_VALU_I64'] = df['TOTAL_VALU_I64'].divide(df['BW_L2']).replace(np.inf, 0).replace(np.nan, 0)
    df['AI_L2_MOPS_F16'] = df['TOTAL_MOPS_F16'].divide(df['BW_L2']).replace(np.inf, 0).replace(np.nan, 0)
    df['AI_L2_MOPS_BF16'] = df['TOTAL_MOPS_BF16'].divide(df['BW_L2']).replace(np.inf, 0).replace(np.nan, 0)
    df['AI_L2_MOPS_F32'] = df['TOTAL_MOPS_F32'].divide(df['BW_L2']).replace(np.inf, 0).replace(np.nan, 0)
    df['AI_L2_MOPS_F64'] = df['TOTAL_MOPS_F64'].divide(df['BW_L2']).replace(np.inf, 0).replace(np.nan, 0)
    ## vL1D
    df['AI_vL1d_TOT'] = df['TOTAL_OPS'].divide(df['BW_vL1d']).replace(np.inf, 0).replace(np.nan, 0)
    df['AI_vL1d_SALU'] = df['TOTAL_SALU'].divide(df['BW_vL1d']).replace(np.inf, 0).replace(np.nan, 0)
    df['AI_vL1d_VALU_F16'] = df['TOTAL_VALU_F16'].divide(df['BW_vL1d']).replace(np.inf, 0).replace(np.nan, 0)
    df['AI_vL1d_VALU_F32'] = df['TOTAL_VALU_F32'].divide(df['BW_vL1d']).replace(np.inf, 0).replace(np.nan, 0)
    df['AI_vL1d_VALU_F64'] = df['TOTAL_VALU_F64'].divide(df['BW_vL1d']).replace(np.inf, 0).replace(np.nan, 0)
    df['AI_vL1d_VALU_I32'] = df['TOTAL_VALU_I32'].divide(df['BW_vL1d']).replace(np.inf, 0).replace(np.nan, 0)
    df['AI_vL1d_VALU_I64'] = df['TOTAL_VALU_I64'].divide(df['BW_vL1d']).replace(np.inf, 0).replace(np.nan, 0)
    df['AI_vL1d_MOPS_F16'] = df['TOTAL_MOPS_F16'].divide(df['BW_vL1d']).replace(np.inf, 0).replace(np.nan, 0)
    df['AI_vL1d_MOPS_BF16'] = df['TOTAL_MOPS_BF16'].divide(df['BW_vL1d']).replace(np.inf, 0).replace(np.nan, 0)
    df['AI_vL1d_MOPS_F32'] = df['TOTAL_MOPS_F32'].divide(df['BW_vL1d']).replace(np.inf, 0).replace(np.nan, 0)
    df['AI_vL1d_MOPS_F64'] = df['TOTAL_MOPS_F64'].divide(df['BW_vL1d']).replace(np.inf, 0).replace(np.nan, 0)
    ## HBM
    df['AI_HBM_TOT'] = df['TOTAL_OPS'].divide(df['BW_HBM']).replace(np.inf, 0).replace(np.nan, 0)
    df['AI_HBM_SALU'] = df['TOTAL_SALU'].divide(df['BW_HBM']).replace(np.inf, 0).replace(np.nan, 0)
    df['AI_HBM_VALU_F16'] = df['TOTAL_VALU_F16'].divide(df['BW_HBM']).replace(np.inf, 0).replace(np.nan, 0)
    df['AI_HBM_VALU_F32'] = df['TOTAL_VALU_F32'].divide(df['BW_HBM']).replace(np.inf, 0).replace(np.nan, 0)
    df['AI_HBM_VALU_F64'] = df['TOTAL_VALU_F64'].divide(df['BW_HBM']).replace(np.inf, 0).replace(np.nan, 0)
    df['AI_HBM_VALU_I32'] = df['TOTAL_VALU_I32'].divide(df['BW_HBM']).replace(np.inf, 0).replace(np.nan, 0)
    df['AI_HBM_VALU_I64'] = df['TOTAL_VALU_I64'].divide(df['BW_HBM']).replace(np.inf, 0).replace(np.nan, 0)
    df['AI_HBM_MOPS_F16'] = df['TOTAL_MOPS_F16'].divide(df['BW_HBM']).replace(np.inf, 0).replace(np.nan, 0)
    df['AI_HBM_MOPS_BF16'] = df['TOTAL_MOPS_BF16'].divide(df['BW_HBM']).replace(np.inf, 0).replace(np.nan, 0)
    df['AI_HBM_MOPS_F32'] = df['TOTAL_MOPS_F32'].divide(df['BW_HBM']).replace(np.inf, 0).replace(np.nan, 0)
    df['AI_HBM_MOPS_F64'] = df['TOTAL_MOPS_F64'].divide(df['BW_HBM']).replace(np.inf, 0).replace(np.nan, 0)

computeFlops(df)  # Compute AI's on the aggregated kernels
computeFlops(df_roof)  # Compute AI's for each kernel instance

# Plot the AIs
if args.plot:
    ## Extract/format the data for clustering
    columns = [c for c in df.columns if c.startswith('AI_')]
    p_df = df.filter(['KernelName'] + columns, axis=1)
    p_df.index = p_df['KernelName']
    p_df.drop('KernelName', axis=1, inplace=True)
    p_df = p_df.transpose()
    ax = p_df.plot(kind="bar")
    fig = ax.get_figure()
    fig.set_size_inches(24,12)
    fig.tight_layout(pad=3, rect=[0,0,0.7,0.98])
    #fig.subplots_adjust(bottom=0.15, left=0.05)
    ax.set_xlabel("<AI_MEM_COMPUTE_DATATYPE>")
    ax.set_ylabel("Arithmetic Intensity (Ops/Byte)")
    ax.set_title(roofCountFilename)
    ax.set_xticklabels(ax.get_xticklabels(), rotation=45, ha='right')
    ax.set_yscale('log')
    ax.legend(loc='upper left', bbox_to_anchor=(1.04,1))
    fig.savefig(roofCountFilename + '_plot.png')




# Get telemetry data
if args.hw_metrics != None:
    df_hw = pd.read_csv(args.hw_metrics)
    if df_hw.empty:
        print('Input hw metrics file is empty')
        quit()

    # Trim whitespace from the ends of column labels
    df_hw = df_hw.rename(columns={col: col.strip() for col in df_hw.columns})
    # Make name consistent with other dataframes
    df_hw.rename(columns={'Label':'KernelName'}, inplace=True)
    df_hw['KernelName'] = df_hw['KernelName'].str.strip()

    # Names of labels from hw_metrics.csv
    maxSocketTemp = 'Max Socket Temp (C)'
    maxVRTemp = 'Max VR Temp (C)'
    maxHBMTemp = 'Max HBM Temp (C)'
    socketPower = 'Socket Power (W)'
    uclk = 'Effective UCLK Frequency (Mhz)'
    gfx2 = 'XCC2 Effective GFXCLK Frequency (MHz)'
    gfx3 = 'XCC3 Effective GFXCLK Frequency (MHz)'
    gfx4 = 'XCC4 Effective GFXCLK Frequency (MHz)'
    gfx5 = 'XCC5 Effective GFXCLK Frequency (MHz)'
    gfx6 = 'XCC6 Effective GFXCLK Frequency (MHz)'
    gfx7 = 'XCC7 Effective GFXCLK Frequency (MHz)'
    cols=[maxSocketTemp, maxVRTemp, maxHBMTemp, socketPower, uclk, gfx2, gfx3, gfx4, gfx5, gfx6, gfx7]

    # Calculate graphics clock mean and max across all chiplets
    df_hw['GFX mean'] = df_hw[[gfx2, gfx3, gfx4, gfx5, gfx6, gfx7]].mean(axis=1)
    df_hw['GFX max'] = df_hw[[gfx2, gfx3, gfx4, gfx5, gfx6, gfx7]].max(axis=1)

    # Gather statistics
    mins = (df_hw.groupby('KernelName')[cols].min())
    mins.columns = [col + ' min' for col in mins.columns]
    mins.reset_index(inplace=True)
    maxes = (df_hw.groupby('KernelName')[cols].max())
    maxes.columns = [col + ' max' for col in maxes.columns]
    maxes.reset_index(inplace=True)
    means = (df_hw.groupby('KernelName')[cols].mean())
    means.columns = [col + ' mean' for col in means.columns]
    means.reset_index(inplace=True)
    stdevs = (df_hw.groupby('KernelName')[cols].std())
    stdevs.columns = [col + ' stdev' for col in stdevs.columns]
    stdevs.reset_index(inplace=True)

    # Merge telemetry statistics into main dataframe (keeping kernels that don't have telemetry data)
    df = pd.merge(df, mins, on='KernelName', how='left')
    df = pd.merge(df, maxes, on='KernelName', how='left')
    df = pd.merge(df, means, on='KernelName', how='left')
    df = pd.merge(df, stdevs, on='KernelName', how='left')

df.set_index('KernelName', inplace=True)
# Output Results to CSV
if args.dump:
    df.to_csv(roofCountFilename + '_EXTRACTED.csv')



# Plot power, temperature, clocks
if args.plot and args.hw_metrics != None:
    ## Convert timestamp column to datetime format
    df_hw['Timestamp'] = pd.to_datetime(df_hw['Timestamp'], unit='ns')

    # Create two subplots stacked vertically, set size
    fig, host = plt.subplots(2, sharex=True, figsize=(21,12))
    fig.suptitle('Achieved/Peak Throughput and Telemetry Data', fontsize=24)  # Set title
    plt.grid(True)  # Turn on gridlines
    fig.subplots_adjust(right=0.75)  # New axes appear on the right

    ## Plot telemetry
    ### Clock axis
    host[1].scatter(df_hw['Timestamp'], df_hw[gfx2], color='blue', label="GFX Clock", s=2, marker='.')  # Create a scatter plot
    host[1].scatter(df_hw['Timestamp'], df_hw[uclk], color='cyan', label="Memory Clock", s=2, marker='.')  # Create a scatter plot
    host[1].set_xlabel('Timestamp')  # Set x-axis label
    host[1].set_ylabel('Clock Frequency (MHz)', color='blue')  # Set y-axis label
    host[1].tick_params(axis='y', colors='blue')

    ### Power axis
    power_axis = host[1].twinx()
    power_axis.scatter(df_hw['Timestamp'], df_hw[socketPower], color='green', label="Power", s=2, marker='.')  # Create a scatter plot
    power_axis.set_xlabel('Timestamp')  # Set x-axis label
    power_axis.set_ylabel('Socket Power (W)', color='green')  # Set y-axis label
    power_axis.tick_params(axis='y', colors='green')
    plt.axhline(550, color='green', linestyle='dashed')

    ### Temperature axis
    temp_axis = host[1].twinx()
    temp_axis.spines["right"].set_position(("axes", 1.04))
    temp_axis.scatter(df_hw['Timestamp'], df_hw[maxSocketTemp], color='red', label="Socket Temp", s=2, marker='.')  # Create a scatter plot
    temp_axis.set_xlabel('Timestamp')  # Set x-axis label
    temp_axis.set_ylabel('Temperature (C)', color='red')  # Set y-axis label
    temp_axis.tick_params(axis='y', colors='red')


    ## Plot achieved vs. peak throughput
    ### Calculate totals of operation types
    df_roof['TOT_ADD'] = df_roof['SQ_INSTS_VALU_ADD_F16'] + df_roof['SQ_INSTS_VALU_ADD_F32'] + df_roof['SQ_INSTS_VALU_ADD_F64']
    df_roof['TOT_MUL'] = df_roof['SQ_INSTS_VALU_MUL_F16'] + df_roof['SQ_INSTS_VALU_MUL_F32'] + df_roof['SQ_INSTS_VALU_MUL_F64']
    df_roof['TOT_TRANS'] = df_roof['SQ_INSTS_VALU_TRANS_F16'] + df_roof['SQ_INSTS_VALU_TRANS_F32'] + df_roof['SQ_INSTS_VALU_TRANS_F64']
    df_roof['TOT_FMA'] = df_roof['SQ_INSTS_VALU_FMA_F16'] + df_roof['SQ_INSTS_VALU_FMA_F32'] + df_roof['SQ_INSTS_VALU_FMA_F64']
    df_roof['TOT_VALU'] = df_roof['TOT_ADD'] + df_roof['TOT_MUL'] + df_roof['TOT_FMA'] + df_roof['TOT_TRANS']
    df_roof['FLOP_FACTOR'] = ((128 * (df_roof['TOT_ADD'] + df_roof['TOT_MUL'] + df_roof['TOT_TRANS'])) + (256 * df_roof['TOT_FMA'])) / df_roof['TOT_VALU']

    ### Get timing info from rocprof
    df_roof = pd.merge(df_roof, df_runtime[['Index', 'DurationNs']], on='Index')

    ### Calculate achieved and peak
    df_roof['ACHIEVED'] = df_roof['TOTAL_OPS'] / df_roof['DurationNs']
    df_roof.rename(columns={'Index': 'Instance Index'}, inplace=True)
    df_roof = pd.merge(df_roof, df_hw.groupby('Instance Index')['GFX max'].max(), on='Instance Index')
    df_roof['PEAK'] = pd.DataFrame({"compute":df_roof['GFX max']/1000*numCUs*df_roof['FLOP_FACTOR'], "memory":peakBandwidth*df_roof['AI_HBM_TOT']}).min(axis=1)
    df_hw = pd.merge(df_hw, df_roof[['Instance Index', 'ACHIEVED']], on='Instance Index')
    df_hw = pd.merge(df_hw, df_roof[['Instance Index', 'PEAK']], on='Instance Index')

    ### Plot
    host[0].scatter(df_hw['Timestamp'], df_hw['PEAK'], label="Peak Achievable Flops", marker='.', color='b')
    host[0].scatter(df_hw['Timestamp'], df_hw['ACHIEVED'], label="Flops Achieved", marker='.', color='orange')
    host[0].set_ylabel('Throughput (GFlops/s)')
    host[0].grid(True)
    host[0].set_ylim(bottom=0)

    ### Add legend
    legend_elements = [Line2D([0], [0], color='b', lw=1, label='GFX Clock'),
                       Line2D([0], [0], color='c', lw=1, label='Memory Clock'),
                       Line2D([0], [0], color='g', lw=1, label='Power'),
                       Line2D([0], [0], color='g', lw=1, linestyle='dashed', label='Power Limit'),
                       Line2D([0], [0], color='r', lw=1, label='Socket Temp')]
    host[1].legend(handles=legend_elements, loc='best')

    legend_elements = [Line2D([0], [0], color='b', lw=2, label='Theoretical Peak Flops'),
                       Line2D([0], [0], color='orange', lw=2, label='Flops Achieved')]
    host[0].legend(handles=legend_elements, loc='best')

    ## Save and close plot
    fig.tight_layout()
    plt.savefig(hwFilename + '_plot.png')
    plt.close()



# Guided analysis
for index, row in df.iterrows():  # loop through each kernel 
    print("\n" + index + ": " + str(round(row['Percentage'], 3)) + "% of total runtime")
    print(f"  Total operations per instance: ", "{:e}".format(row['TOTAL_OPS']), "ops")
    print(f"  Average runtime per instance:  ", "{:e}".format(row['AverageNs']), "ns")

    print(f"\n  Arithmetic intensity (HBM):  ", round(row['AI_HBM_TOT'], 4))
    print(f"  Arithmetic intensity (L2):   ", round(row['AI_L2_TOT'], 4))
    print(f"  Arithmetic intensity (L1):   ", round(row['AI_vL1d_TOT'], 4))
    print(f"  Arithmetic intensity (LDS):  ", round(row['AI_LDS_TOT'], 4))

    totalAdd = row['SQ_INSTS_VALU_ADD_F16'] + row['SQ_INSTS_VALU_ADD_F32'] + row['SQ_INSTS_VALU_ADD_F64']
    totalMul = row['SQ_INSTS_VALU_MUL_F16'] + row['SQ_INSTS_VALU_MUL_F32'] + row['SQ_INSTS_VALU_MUL_F64']
    totalTrans = row['SQ_INSTS_VALU_TRANS_F16'] + row['SQ_INSTS_VALU_TRANS_F32'] + row['SQ_INSTS_VALU_TRANS_F64']
    totalFMA = row['SQ_INSTS_VALU_FMA_F16'] + row['SQ_INSTS_VALU_FMA_F32'] + row['SQ_INSTS_VALU_FMA_F64']
    totalOps = totalAdd + totalMul + totalTrans + totalFMA
    flopFactor = ((128 * (totalAdd + totalMul + totalTrans)) + (256 * totalFMA)) / totalOps

    # Calculate achieved
    achieved = row['TOTAL_OPS']/row['AverageNs']
    print(f"\n  Achieved throughput:                          ", round(achieved, 2), "GFLOPS/s")

    # Calulate peak
    if args.hw_metrics != None:
        if row[gfx2 + ' mean']/1000*numCUs*flopFactor < peakBandwidth*row['AI_HBM_TOT']:  # Compute bound
            print("\n  This kernel is compute bound.")
            peak = row[gfx2 + ' mean']/1000*numCUs*flopFactor
            print(f"  Peak achievable (using mean graphics counter):", round(peak, 2), "GFLOPS/s")
            percentAchieved = achieved / peak * 100
            print(f"  Percent achieved (using mean graphics counter):", round(percentAchieved, 3), "%")
            print(f"  Peak achievable (using max graphics counter): ", round(row[gfx2 + ' max']/1000*numCUs*flopFactor, 2), "GFLOPS/s")
            print(f"  Percent achieved (using max graphics counter):", round(100 * achieved / (row[(gfx2 + " max")]/1000*numCUs*flopFactor), 3), "%")
        else:  # Memory bound
            print("\n  This kernel is memory bound.")
            peak = peakBandwidth*row['AI_HBM_TOT']
            print(f"  Peak achievable:    ", round(peak, 2), "GFLOPS/s")
            percentAchieved = achieved / peak * 100
            print(f"  Percent achieved:   ", round(percentAchieved, 3), "%")

    # Troubleshooting bad kernels
    if args.hw_metrics != None:
        #if percentAchieved < 90:  # 90% threshold
        # Check if graphics clock is being throttled
        print(f"\n  Graphics counter peak:", round(row[gfx2 + ' max'], 2), "MHz")
        print(f"  Graphics counter mean:", round(row[gfx2 + ' mean'], 2), "MHz")
        if (row[gfx2 + " max"] < 2000):
            print("  Graphics counter is not reaching its peak (~2,000 MHz)")

        # Check power first
        print(f"\n  Power max: ", round(row[socketPower + " max"], 2), "W")
        print(f"  Power mean:", round(row[socketPower + " mean"], 2), "W")
        if row[socketPower + " max"] > 549:
            print("  The graphics counter is likely being throttled by power.")
        else:
            print("  Not throttled by power")

        # Check socket temp
        print(f"\n  Socket temp mean:", round(row[maxSocketTemp + " mean"],2), "C")
        print(f"  Socket temp max: ", round(row[maxSocketTemp + " max"],2), "C")

        # Check HBM temp
        print(f"\n  HBM temp mean:", round(row[maxHBMTemp + " mean"], 2), "C")
        print(f"  HBM temp max: ", round(row[maxHBMTemp + " max"], 2), "C")

print("\n" + str(insigKernels) + " kernels omitted for insignificant runtime")
