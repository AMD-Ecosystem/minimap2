% SPDX-FileCopyrightText: Copyright (C) 2022-2026 Advanced Micro Devices, Inc. All rights reserved.
% SPDX-License-Identifier: Apache-2.0

# License

The `minimap2` package is an AMD port of [minimap2](https://github.com/lh3/minimap2),
developed by Heng Li. The package uses the MIT License.
```{include} ../LICENSE.txt
```

## Third-party components

GPU chaining is derived from mm2-gb (Dong et al., 2024). The source tree includes simde (MIT),
cJSON (MIT), and spdlog (MIT), and, for tests and profiling builds only, googletest (BSD-3-Clause)
and ittapi (BSD-3-Clause / GPL-2.0). FlatBuffers (Apache-2.0) is linked statically into
`libminimap2.so`. The packages depend on the ROCm runtime, which is installed separately under
its own licenses.
