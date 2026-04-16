#pragma once
/**
 * @file vdev_label.h
 * @brief ZFS Vdev Label 与 Uberblock 扫描器
 */

#include "../disk/physical_drive.h"
#include "types.h"
#include <optional>
#include <string>
#include <vector>


namespace zcarve {
namespace zfs {

struct UberblockInfo {
  Uberblock uberblock;
  uint32_t label_index;
  uint32_t slot_index;
  uint64_t disk_offset;
};

struct PoolInfo {
  std::string pool_name;
  uint64_t pool_guid = 0;
  uint64_t vdev_guid = 0;
  uint64_t top_guid = 0;
  uint64_t txg = 0;
  uint64_t version = 0;
  uint32_t ashift = 0;
  uint32_t vdev_id = 0;
  uint32_t nparity = 0;
  std::string vdev_type;
};

class VdevLabelScanner {
public:
  explicit VdevLabelScanner(const disk::PhysicalDrive &drive);
  std::vector<UberblockInfo> ScanUberblocks();
  std::optional<UberblockInfo> FindBestUberblock();
  std::optional<PoolInfo> ReadPoolInfo();
  std::vector<uint64_t> ProbeLabelOffsets() const;

private:
  const disk::PhysicalDrive &drive_;
  uint64_t GetLabelOffset(uint32_t label_index) const;
  bool ValidateUberblock(const uint8_t *data) const;
};

} // namespace zfs
} // namespace zcarve
