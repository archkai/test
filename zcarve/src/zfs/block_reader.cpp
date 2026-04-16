#include "block_reader.h"
#include "checksum.h"
#include "compression.h"
#include "raidz_map.h"
#include <algorithm>
#include <iostream>
#include <utility>

namespace zcarve {
namespace zfs {

void BlockReader::SetVdevMap(
    const std::map<uint32_t, const disk::PhysicalDrive *> &drives,
    uint32_t raidz_parity, uint32_t ashift) {
  vdev_map_ = drives;
  raidz_parity_ = raidz_parity;
  ashift_ = ashift;
}

void BlockReader::SetBaseOffsetCandidates(
    const std::vector<uint64_t> &offsets) {
  base_offset_candidates_.clear();
  base_offset_candidates_.reserve(offsets.size());
  for (uint64_t off : offsets) {
    if (std::find(base_offset_candidates_.begin(),
                  base_offset_candidates_.end(),
                  off) == base_offset_candidates_.end()) {
      base_offset_candidates_.push_back(off);
    }
  }
}

void BlockReader::SetPerDiskOffsets(
    const std::map<uint32_t, uint64_t> &per_disk_offsets) {
  per_disk_offsets_ = per_disk_offsets;
}

void BlockReader::SetProbeMode(bool enabled) { probe_mode_ = enabled; }

void BlockReader::SetReferenceTxg(uint64_t txg) { reference_txg_ = txg; }

disk::Result<std::vector<uint8_t>, disk::DriveError>
BlockReader::ReadRawDVA(const Dva &dva, int force_invalid_vdev) const {
  using Ret = disk::Result<std::vector<uint8_t>, disk::DriveError>;

  uint64_t offset_bytes = dva.GetOffset() << 9;
  uint32_t asize_bytes = dva.GetAsize() << 9;

  const std::vector<uint64_t> default_candidates = {4ULL * 1024 * 1024,
                                                    5ULL * 1024 * 1024,
                                                    2ULL * 1024 * 1024 * 1024 +
                                                        4ULL * 1024 * 1024,
                                                    2ULL * 1024 * 1024 * 1024,
                                                    1ULL * 1024 * 1024,
                                                    0ULL};
  const auto &base_candidates = base_offset_candidates_.empty()
                                    ? default_candidates
                                    : base_offset_candidates_;

  if (raidz_parity_ == 0) {
    uint32_t vdev_id = dva.GetVdev();
    auto it = vdev_map_.find(vdev_id);
    if (it == vdev_map_.end() || it->second == nullptr) {
      return Ret::Err(disk::DriveError::kDriveNotFound);
    }

    if (!per_disk_offsets_.empty()) {
      auto offset_it = per_disk_offsets_.find(vdev_id);
      if (offset_it != per_disk_offsets_.end()) {
        auto res =
            it->second->ReadAt(offset_bytes + offset_it->second, asize_bytes);
        if (res.has_value()) {
          return res;
        }
      }
      return Ret::Err(disk::DriveError::kReadFailed);
    }

    for (uint64_t base : base_candidates) {
      auto res = it->second->ReadAt(offset_bytes + base, asize_bytes);
      if (res.has_value()) {
        return res;
      }
    }
    return Ret::Err(disk::DriveError::kReadFailed);
  }

  uint32_t dcols = static_cast<uint32_t>(vdev_map_.size());
  if (dcols == 0)
    return Ret::Err(disk::DriveError::kDriveNotFound);

  auto chunks = RaidZMap::Calculate(offset_bytes, asize_bytes, dcols, ashift_,
                                    raidz_parity_);

  auto read_chunks_with_offsets =
      [&](const std::map<uint32_t, uint64_t> &offsets) -> Ret {
    std::vector<std::vector<uint8_t>> col_data(chunks.size());
    std::vector<bool> col_valid(chunks.size(), false);

    for (size_t i = 0; i < chunks.size(); ++i) {
      const auto &chunk = chunks[i];
      auto it = vdev_map_.find(chunk.dev_idx);
      uint64_t base = 0;
      auto offset_it = offsets.find(chunk.dev_idx);
      if (offset_it != offsets.end()) {
        base = offset_it->second;
      }

      if (it != vdev_map_.end() && it->second != nullptr) {
        auto res =
            it->second->ReadAt(chunk.offset_bytes + base, chunk.size_bytes);
        if (res.has_value()) {
          col_data[i] = std::move(res.value());
          col_valid[i] = true;
          // Force invalid if requested (for combinatorial self-healing)
          if (force_invalid_vdev >= 0 &&
              static_cast<int>(chunk.dev_idx) == force_invalid_vdev) {
            col_valid[i] = false;
          }
        }
      }
    }

    std::vector<uint8_t> recovered;
    RaidZMap::RaidZRecover(chunks, col_data, col_valid, recovered);
    if (!recovered.empty()) {
      return recovered;
    }
    return Ret::Err(disk::DriveError::kReadFailed);
  };

  if (!per_disk_offsets_.empty()) {
    return read_chunks_with_offsets(per_disk_offsets_);
  }

  for (uint64_t base : base_candidates) {
    std::map<uint32_t, uint64_t> offsets;
    for (const auto &pair : vdev_map_) {
      offsets[pair.first] = base;
    }
    auto res = read_chunks_with_offsets(offsets);
    if (res.has_value())
      return res;
  }

  return Ret::Err(disk::DriveError::kReadFailed);
}

disk::Result<std::vector<uint8_t>, disk::DriveError>
BlockReader::ReadBlock(const BlockPointer &bp) const {
  using Ret = disk::Result<std::vector<uint8_t>, disk::DriveError>;

  if (bp.IsHole()) {
    // 全零空块
    return std::vector<uint8_t>(bp.GetLsize(), 0);
  }

  if (bp.IsEmbedded()) {
    // 嵌入式块
    // (数据直接隐藏在指针的校验和等字段里，这在阶段三处理，此处暂时报错)
    std::cerr << "[BlockReader] 嵌入式块分析尚未完全实现.\n";
    return Ret::Err(disk::DriveError::kInvalidParameter);
  }

  // PSIZE 和 LSIZE (单位已在 types.h 转换为字节)
  uint32_t psize = bp.GetPsize();
  uint32_t lsize = bp.GetLsize();

  // 尝试遍历最多 3 个 DVA 副本
  std::vector<uint8_t> compressed_data;
  bool read_success = false;

  for (int i = 0; i < 3; ++i) {
    const auto &dva = bp.dva[i];
    if (dva.word[0] == 0 && dva.word[1] == 0)
      continue; // 空指针

    auto read_res = ReadRawDVA(dva, -1);
    ZfsChecksumType ck_type =
        static_cast<ZfsChecksumType>(bp.GetChecksumType());

    if (read_res.has_value()) {
      compressed_data = std::move(read_res.value());
      if (probe_mode_ ||
          VerifyChecksum(compressed_data.data(), compressed_data.size(),
                         bp.cksum, ck_type)) {
        read_success = true;
        break;
      }
    }

    // If normal read checksum failed (or physical read failed), try
    // combinatorial reconstruction!
    if (!probe_mode_ && raidz_parity_ > 0) {
      bool healed = false;
      for (const auto &pair : vdev_map_) {
        uint32_t suspect_vdev = pair.first;
        auto heal_res = ReadRawDVA(dva, suspect_vdev);
        if (heal_res.has_value()) {
          compressed_data = std::move(heal_res.value());
          if (VerifyChecksum(compressed_data.data(), compressed_data.size(),
                             bp.cksum, ck_type)) {
            read_success = true;
            healed = true;
            break;
          }
        }
      }
      if (healed)
        break;
    }
  }

  if (!read_success) {
    return Ret::Err(disk::DriveError::kReadFailed);
  }

  // 如果解压缩数据不够 PSIZE，截断它；如果不满则说明逻辑有误
  if (compressed_data.size() > psize) {
    // ZFS 的 asize 可能等于 psize 补齐到扇区大小，只提取真实的 psize 数据
    compressed_data.resize(psize);
  }

  // 解压
  CompressAlgo algo = static_cast<CompressAlgo>(bp.GetCompression());
  return Compression::Decompress(algo, compressed_data, lsize);
}

} // namespace zfs
} // namespace zcarve
