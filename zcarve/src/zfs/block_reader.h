#pragma once
/**
 * @file block_reader.h
 * @brief ZFS 数据块解析与读取器
 *
 * 功能：
 *   接收一个 BlockPointer，解析其内部的 DVA（设备虚拟地址），
 *   定位到对应的 Vdev（物理磁盘），穿透扇区读取真实数据，
 *   并执行校验和验证及解压缩，还原出真实的明文块数据。
 */

#include "../disk/physical_drive.h"
#include "types.h"
#include <map>
#include <memory>
#include <vector>

namespace zcarve {
namespace zfs {

class BlockReader {
public:
  /**
   * @brief 绑定一份可供查询的物理磁盘字典
   * @param drives key 为 Vdev ID (即盘在阵列中的逻辑编号)，value
   * 为物理磁盘对象指针
   * @param is_raidz1 是否为 RAIDZ1 架构
   */
  void SetVdevMap(const std::map<uint32_t, const disk::PhysicalDrive *> &drives,
                  uint32_t raidz_parity = 0, uint32_t ashift = 9);
  void SetBaseOffsetCandidates(const std::vector<uint64_t> &offsets);
  void SetPerDiskOffsets(const std::map<uint32_t, uint64_t> &per_disk_offsets);
  void SetProbeMode(bool enabled);
  void SetReferenceTxg(uint64_t txg);

  /**
   * @brief 根据块指针读取并解析数据（自动去重、查验、解压）
   *
   * @param bp ZFS 块指针
   * @return 成功返回明文物理数据，失败返回 DriveError
   */
  disk::Result<std::vector<uint8_t>, disk::DriveError>
  ReadBlock(const BlockPointer &bp) const;

private:
  std::map<uint32_t, const disk::PhysicalDrive *> vdev_map_;
  uint32_t raidz_parity_ = 0;
  uint32_t ashift_ = 9;
  std::vector<uint64_t> base_offset_candidates_;
  std::map<uint32_t, uint64_t> per_disk_offsets_;
  bool probe_mode_ = false;
  uint64_t reference_txg_ = 0;

  // 从特定的 DVA 读取原始数据 (已含 RAIDZ1 破损盘 XOR 自愈逻辑)
  disk::Result<std::vector<uint8_t>, disk::DriveError>
  ReadRawDVA(const Dva &dva, int force_invalid_vdev = -1) const;
};

} // namespace zfs
} // namespace zcarve
