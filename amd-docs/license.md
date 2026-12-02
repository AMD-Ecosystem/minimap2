% SPDX-FileCopyrightText: Copyright (C) 2022-2026 Advanced Micro Devices, Inc. All rights reserved.
% SPDX-License-Identifier: Apache-2.0

# License

The `minimap2` package is an AMD port of [minimap2](https://github.com/lh3/minimap2),
developed by Heng Li. The package uses the MIT License.
```{include} ../LICENSE.txt
```

## Third-party dependencies

| Package | License | Use |
| --- | --- | --- |
| zlib | zlib | Compressed FASTQ and BAM input |
| HIP runtime | MIT | GPU kernel dispatch on AMD Instinct GPUs |
| mm2-gb | MIT | GPU chaining kernels (basis for `--gpu-chain`) |
