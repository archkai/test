/**
 * @file vdev_label.cpp
 * @brief ZFS Vdev Label 与 Uberblock 扫描器实现
 */

#include "vdev_label.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <string_view>

namespace zcarve {
namespace zfs {

VdevLabelScanner::VdevLabelScanner(const disk::PhysicalDrive &drive)
    : drive_(drive) {}

uint64_t VdevLabelScanner::GetLabelOffset(uint32_t label_index) const {
  uint64_t total = drive_.GetTotalBytes();
  // TrueNAS 特有的 2GB 偏移处理
  uint64_t part_start = 0;

  // 我们先探测 1MB 处是否存在 GPT
  auto gpt_res = drive_.ReadAt(512, 512);
  if (gpt_res.has_value() &&
      std::memcmp(gpt_res.value().data(), "EFI PART", 8) == 0) {
    part_start = 1024 * 1024;
  }

  // 后验检查：如果在 2GB 处能读到 ZFS 标志，则强制修正起始位
  // (逻辑: 探测 2GB + 128KB 处是否有 Uberblock Magic)
  uint64_t truenas_probe = 2ULL * 1024 * 1024 * 1024 + 128 * 1024;
  auto probe_res = drive_.ReadAt(truenas_probe, 1024);
  if (probe_res.has_value() &&
      *(uint64_t *)probe_res.value().data() == kUbMagic) {
    part_start = 2ULL * 1024 * 1024 * 1024;
  }

  switch (label_index) {
  case 0:
    return part_start;
  case 1:
    return part_start + kVdevLabelSize;
  case 2:
    return total - 2 * kVdevLabelSize;
  case 3:
    return total - kVdevLabelSize;
  default:
    return part_start;
  }
}

/**
 * @brief 暴力探测 Vdev 标签特征
 *
 * 不再依赖分区表，而是在可能存在标签的区域进行滑动窗口扫描。
 * 搜索 "vdev_tree" 和 "pool_guid" 等核心关键字。
 */
std::vector<uint64_t> VdevLabelScanner::ProbeLabelOffsets() const {
  std::vector<uint64_t> offsets;
  const uint64_t total_bytes = drive_.GetTotalBytes();

  // 探测区域：开头 4GB, 结尾 4GB, 以及常用的 1MB, 2GB 偏移
  std::vector<uint64_t> ranges = {0, 1024 * 1024, 2147483648ULL};

  // 从 GPT 中提取可能的分区起始点
  auto gpt_head = drive_.ReadAt(512, 512);
  if (gpt_head.has_value() &&
      std::memcmp(gpt_head.value().data(), "EFI PART", 8) == 0) {
    auto gpt_entries = drive_.ReadAt(1024, 16384);
    if (gpt_entries.has_value()) {
      const uint8_t *p = gpt_entries.value().data();
      for (int i = 0; i < 128; ++i) {
        uint64_t first_lba = *(uint64_t *)(p + i * 128 + 32);
        if (first_lba > 0 && first_lba * 512 + 1024 * 1024 < total_bytes) {
          ranges.push_back(first_lba * 512);
        }
      }
    }
  }

  std::sort(ranges.begin(), ranges.end());
  ranges.erase(std::unique(ranges.begin(), ranges.end()), ranges.end());

  // 对每个疑似起始点进行小范围特征扫描 (前 256MB)
  for (uint64_t base : ranges) {
    if (base >= total_bytes)
      continue;

    for (uint64_t sub_off = 0;
         sub_off < 256 * 1024 * 1024 && base + sub_off + 4096 <= total_bytes;
         sub_off += 512) {
      auto probe = drive_.ReadAt(base + sub_off, 4096);
      if (!probe.has_value())
        break;

      const char *buf = (const char *)probe.value().data();
      // 匹配 ZFS 标签的核心特征字符串
      if (std::string_view(buf, 4096).find("vdev_tree") !=
              std::string_view::npos &&
          std::string_view(buf, 4096).find("pool_guid") !=
              std::string_view::npos) {
        offsets.push_back(base + sub_off);
        // 找到一个标签后，跳过一个标签的大小
        sub_off += kVdevLabelSize - 512;
      }
    }
  }

  // 检查磁盘末端
  if (total_bytes > 2 * kVdevLabelSize) {
    uint64_t end_probe_start =
        total_bytes - std::min<uint64_t>(total_bytes, 256 * 1024 * 1024);
    for (uint64_t off = end_probe_start; off + 4096 <= total_bytes;
         off += 512) {
      auto probe = drive_.ReadAt(off, 4096);
      if (!probe.has_value())
        continue;
      const char *buf = (const char *)probe.value().data();
      if (std::string_view(buf, 4096).find("vdev_tree") !=
          std::string_view::npos) {
        offsets.push_back(off);
        off += kVdevLabelSize - 512;
      }
    }
  }

  std::sort(offsets.begin(), offsets.end());
  offsets.erase(std::unique(offsets.begin(), offsets.end()), offsets.end());
  return offsets;
}

bool VdevLabelScanner::ValidateUberblock(const uint8_t *data) const {
  auto *ub = reinterpret_cast<const Uberblock *>(data);
  if (!ub->HasValidMagic())
    return false;
  if (ub->ub_txg == 0)
    return false;
  return true;
}

std::vector<UberblockInfo> VdevLabelScanner::ScanUberblocks() {
  std::vector<UberblockInfo> results;
  auto label_offsets = ProbeLabelOffsets();

  const std::array<uint32_t, 4> ub_sizes = {1024, 2048, 4096, 8192};
  const uint64_t total_bytes = drive_.GetTotalBytes();

  auto append_ub = [&](uint64_t abs_off, uint32_t label, uint32_t slot,
                       uint32_t read_size) {
    if (abs_off + read_size > total_bytes)
      return;
    auto data = drive_.ReadAt(abs_off, read_size);
    if (!data.has_value() || data.value().size() < sizeof(Uberblock))
      return;
    const uint8_t *ub_data = data.value().data();
    if (!ValidateUberblock(ub_data))
      return;

    UberblockInfo info{};
    std::memcpy(&info.uberblock, ub_data, sizeof(Uberblock));
    info.label_index = label;
    info.slot_index = slot;
    info.disk_offset = abs_off;
    results.push_back(info);
  };

  for (size_t i = 0; i < label_offsets.size(); ++i) {
    uint64_t label_base = label_offsets[i];
    uint64_t ub_area_offset = label_base + kUberblockOffset;

    // 扫描标准的 Uberblock 槽位
    for (uint32_t ub_size : ub_sizes) {
      uint32_t slots =
          static_cast<uint32_t>((kVdevLabelSize - kUberblockOffset) / ub_size);
      for (uint32_t slot = 0; slot < slots; ++slot) {
        uint64_t abs_off =
            ub_area_offset + static_cast<uint64_t>(slot) * ub_size;
        append_ub(abs_off, static_cast<uint32_t>(i), slot, ub_size);
      }
    }

    // 深度探测非对其的 Uberblock (某些损坏恢复场景)
    for (uint64_t deep_off = 0; deep_off < 128 * 1024; deep_off += 512) {
      append_ub(ub_area_offset + deep_off, static_cast<uint32_t>(i), 0xFFFF,
                1024);
    }
  }

  std::sort(results.begin(), results.end(),
            [](const UberblockInfo &a, const UberblockInfo &b) {
              if (a.uberblock.ub_txg != b.uberblock.ub_txg) {
                return a.uberblock.ub_txg > b.uberblock.ub_txg;
              }
              return a.disk_offset < b.disk_offset;
            });

  std::vector<UberblockInfo> deduped;
  for (const auto &ub : results) {
    bool exists = std::any_of(
        deduped.begin(), deduped.end(), [&](const UberblockInfo &x) {
          return x.uberblock.ub_txg == ub.uberblock.ub_txg &&
                 x.disk_offset == ub.disk_offset;
        });
    if (!exists)
      deduped.push_back(ub);
  }

  return deduped;
}

std::optional<UberblockInfo> VdevLabelScanner::FindBestUberblock() {
  auto all = ScanUberblocks();
  if (all.empty())
    return std::nullopt;
  return all.front();
}

std::optional<PoolInfo> VdevLabelScanner::ReadPoolInfo() {
  const uint64_t total_bytes = drive_.GetTotalBytes();

  // 核心候选点：0, 1MB, 2GB (TrueNAS 常用)
  std::vector<uint64_t> bases = {0, 1024 * 1024, 2147483648ULL};

  for (uint64_t base : bases) {
    if (base >= total_bytes)
      continue;

    // 读取前 128KB，这里包含了 BootHeader 和 NVList
    auto res = drive_.ReadAt(base, 128 * 1024);
    if (!res.has_value())
      continue;
    const auto &buf = res.value();
    std::string_view view((const char *)buf.data(), buf.size());

    PoolInfo info;
    info.ashift = 12;
    info.vdev_id = 0xFFFF;
    bool found_any = false;

    // 1. 暴力搜 "name"
    size_t name_pos = view.find("name");
    if (name_pos != std::string_view::npos && name_pos + 64 < buf.size()) {
      // 在关键字后 128 字节内找 XDR String (Type 9)
      for (size_t p = name_pos; p < name_pos + 128 && p + 12 < buf.size();
           p += 4) {
        uint32_t type = (static_cast<uint32_t>(buf[p]) << 24) |
                        (static_cast<uint32_t>(buf[p + 1]) << 16) |
                        (static_cast<uint32_t>(buf[p + 2]) << 8) |
                        static_cast<uint32_t>(buf[p + 3]);
        if (type == 9) {
          uint32_t len = (static_cast<uint32_t>(buf[p + 8]) << 24) |
                         (static_cast<uint32_t>(buf[p + 9]) << 16) |
                         (static_cast<uint32_t>(buf[p + 10]) << 8) |
                         static_cast<uint32_t>(buf[p + 11]);
          if (len > 0 && len < 256 && p + 12 + len <= buf.size()) {
            info.pool_name = std::string((const char *)&buf[p + 12], len);
            found_any = true;
            break;
          }
        }
      }
    }

    // 2. 暴力搜 "guid"
    size_t guid_pos = view.find("guid");
    if (guid_pos != std::string_view::npos && guid_pos + 64 < buf.size()) {
      for (size_t p = guid_pos; p < guid_pos + 128 && p + 16 < buf.size();
           p += 4) {
        uint32_t type = (static_cast<uint32_t>(buf[p]) << 24) |
                        (static_cast<uint32_t>(buf[p + 1]) << 16) |
                        (static_cast<uint32_t>(buf[p + 2]) << 8) |
                        static_cast<uint32_t>(buf[p + 3]);
        if (type == 7 || type == 8) { // UINT64
          uint64_t val = 0;
          for (int k = 0; k < 8; ++k)
            val = (val << 8) | buf[p + 8 + k];
          info.pool_guid = val;
          found_any = true;
          break;
        }
      }
    }

    // 3. 提取 vdev 的 "guid" (用于区分磁盘身份)
    // 注意：ZFS 标签里通常有两个 guid，一个是 pool_guid，一个是本盘的 guid。
    // 我们再次搜索并跳过第一个命中点，或者找关键字附近。

    // 如果找到了任何核心特征，认为此基础偏移有效
    if (found_any) {
      // 尝试提取 vdev_id
      size_t id_pos = view.find("id");
      if (id_pos != std::string_view::npos) {
        for (size_t p = id_pos; p < id_pos + 64 && p + 16 < buf.size();
             p += 4) {
          uint32_t type = (static_cast<uint32_t>(buf[p]) << 24) |
                          (static_cast<uint32_t>(buf[p + 1]) << 16) |
                          (static_cast<uint32_t>(buf[p + 2]) << 8) |
                          static_cast<uint32_t>(buf[p + 3]);
          if (type == 7 || type == 8) {
            uint64_t val = 0;
            for (int k = 0; k < 8; ++k)
              val = (val << 8) | buf[p + 8 + k];
            info.vdev_id = (uint32_t)val;
            break;
          }
        }
      }
      return info;
    }
  }

  return std::nullopt;
}

} // namespace zfs
} // namespace zcarve
