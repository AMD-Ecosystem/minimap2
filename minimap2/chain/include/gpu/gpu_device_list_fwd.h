#ifndef GPU_DEVICE_LIST_FWD_H
#define GPU_DEVICE_LIST_FWD_H

#include <memory>
#include <vector>

struct GPU_device;
using gpu_device_list_t = std::vector<std::shared_ptr<GPU_device>>;

#endif // GPU_DEVICE_LIST_FWD_H
