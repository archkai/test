/**
 * @file pool_scanner.cpp
 * @brief ZFS 多盘存储池扫描器实现
 *
 * 核心扫描流程 (参考 Klennet ZFS Recovery):
 *   1. 并行扫描所有磁盘的 Vdev Label
 *   2. 从 Label 中提取 Pool GUID / Vdev GUID / 盘序
 *   3. 按 Pool GUID 分组，重建存储池拓扑
 */

#include "pool_scanner.h"
#include "dnode.h"
#include <algorithm>
#include <sstream>

namespace zcarve {
namespace zfs {

PoolScanner::PoolScanner() = default;
PoolScanner::~PoolScanner() = default;

// ============================================================
// 磁盘管理
// ============================================================

bool PoolScanner::AddDisk(uint32_t drive_index) {
  std::lock_guard<std::mutex> lock(mutex_);
  // 检查是否已添加
  for (auto idx : disk_indices_) {
    if (idx == drive_index)
      return false;
  }
  disk_indices_.push_back(drive_index);
  return true;
}

void PoolScanner::AddDisks(const std::vector<uint32_t> &drive_indices) {
  for (auto idx : drive_indices) {
    AddDisk(idx);
  }
}

void PoolScanner::RemoveDisk(uint32_t drive_index) {
  std::lock_guard<std::mutex> lock(mutex_);
  disk_indices_.erase(
      std::remove(disk_indices_.begin(), disk_indices_.end(), drive_index),
      disk_indices_.end());
}

void PoolScanner::ClearDisks() {
  std::lock_guard<std::mutex> lock(mutex_);
  disk_indices_.clear();
}

void PoolScanner::SetProgressCallback(ProgressCallback callback) {
  progress_callback_ = std::move(callback);
}

void PoolScanner::SetScanDepthPreset(ScanDepthPreset preset) {
  scan_depth_preset_ = preset;
  switch (scan_depth_preset_) {
  case ScanDepthPreset::kQuick:
    deep_scan_chunk_bytes_ = 4ULL * 1024 * 1024;
    deep_scan_head_limit_bytes_ = 16ULL * 1024 * 1024 * 1024;
    deep_scan_sparse_stride_bytes_ = 1024ULL * 1024 * 1024;
    break;
  case ScanDepthPreset::kExhaustive:
    deep_scan_chunk_bytes_ = 8ULL * 1024 * 1024;
    deep_scan_head_limit_bytes_ = 256ULL * 1024 * 1024 * 1024;
    deep_scan_sparse_stride_bytes_ = 64ULL * 1024 * 1024;
    break;
  case ScanDepthPreset::kBalanced:
  default:
    deep_scan_chunk_bytes_ = 8ULL * 1024 * 1024;
    deep_scan_head_limit_bytes_ = 64ULL * 1024 * 1024 * 1024;
    deep_scan_sparse_stride_bytes_ = 256ULL * 1024 * 1024;
    break;
  }
}

void PoolScanner::CancelScan() { cancel_requested_.store(true); }

ScanProgress PoolScanner::GetProgress() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return current_progress_;
}

void PoolScanner::UpdateProgress(ScanPhase phase, const std::string &msg,
                                 uint32_t current, uint32_t total,
                                 double percent) {
  std::lock_guard<std::mutex> lock(mutex_);
  current_progress_.phase = phase;
  current_progress_.message = msg;
  current_progress_.current_disk = current;
  current_progress_.total_disks = total;
  current_progress_.percent = percent;

  if (progress_callback_) {
    progress_callback_(current_progress_);
  }
}

// ============================================================
// 扫描单块磁盘
// ============================================================

DiskScanResult PoolScanner::ScanSingleDisk(uint32_t drive_index) {
  DiskScanResult result{};
  result.drive_index = drive_index;

  // 尝试打开磁盘
  auto drive_result = disk::PhysicalDrive::Open(drive_index);
  if (!drive_result.has_value()) {
    return result;
  }

  auto &drive = drive_result.value();
  result.drive_info = drive.GetInfo();

  // 创建 Label 扫描器
  VdevLabelScanner label_scanner(drive);

  // 扫描所有 Uberblock
  result.uberblocks = label_scanner.ScanUberblocks();
  if (!result.uberblocks.empty()) {
    result.has_zfs = true;
    result.best_uberblock = result.uberblocks.front();
  }

  // 尝试读取存储池信息
  result.pool_info = label_scanner.ReadPoolInfo();

  return result;
}

// ============================================================
// 启动多盘并行扫描
// ============================================================

bool PoolScanner::StartScan() {
  cancel_requested_.store(false);
  disk_results_.clear();
  pools_.clear();

  std::vector<uint32_t> indices;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    indices = disk_indices_;
  }

  if (indices.empty()) {
    UpdateProgress(ScanPhase::kError, "No disks selected");
    return false;
  }

  uint32_t total = static_cast<uint32_t>(indices.size());

  // ============================================
  // 阶段 1: 并行扫描所有磁盘的 Vdev Label
  // ============================================
  UpdateProgress(ScanPhase::kLabelScan,
                 "Phase 1/2: Scanning Vdev Labels on all disks...", 0, total,
                 0.0);

  // 为每块磁盘创建扫描线程
  std::vector<DiskScanResult> results(indices.size());
  std::vector<std::thread> threads;
  std::atomic<uint32_t> completed{0};

  for (size_t i = 0; i < indices.size(); ++i) {
    threads.emplace_back([this, &results, &indices, &completed, i, total]() {
      if (cancel_requested_.load())
        return;

      results[i] = ScanSingleDisk(indices[i]);

      uint32_t done = completed.fetch_add(1) + 1;
      double pct = static_cast<double>(done) / total * 50.0;

      std::ostringstream oss;
      oss << "Phase 1/2: Disk " << done << "/" << total;
      if (results[i].has_zfs) {
        oss << " [ZFS detected]";
        if (results[i].pool_info.has_value()) {
          oss << " Pool: " << results[i].pool_info->pool_name;
        }
      } else {
        oss << " [No ZFS]";
      }
      UpdateProgress(ScanPhase::kLabelScan, oss.str(), done, total, pct);
    });
  }

  // 等待所有线程完成
  for (auto &t : threads) {
    if (t.joinable())
      t.join();
  }

  if (cancel_requested_.load()) {
    UpdateProgress(ScanPhase::kError, "Scan cancelled by user");
    return false;
  }

  disk_results_ = std::move(results);

  std::map<uint64_t, int> pool_guid_counts;
  for (const auto &dr : disk_results_) {
    if (dr.pool_info.has_value() && dr.pool_info->pool_guid != 0) {
      pool_guid_counts[dr.pool_info->pool_guid]++;
    }
  }
  uint64_t dominant_pool_guid = 0;
  int dominant_pool_votes = 0;
  for (const auto &it : pool_guid_counts) {
    if (it.second > dominant_pool_votes) {
      dominant_pool_votes = it.second;
      dominant_pool_guid = it.first;
    }
  }

  std::map<uint64_t, int> ub_guid_sum_counts;
  for (const auto &dr : disk_results_) {
    if (!dr.best_uberblock.has_value())
      continue;
    if (dominant_pool_guid != 0 && dr.pool_info.has_value() &&
        dr.pool_info->pool_guid != dominant_pool_guid)
      continue;
    ub_guid_sum_counts[dr.best_uberblock->uberblock.ub_guid_sum]++;
  }
  uint64_t dominant_ub_guid_sum = 0;
  int dominant_ub_votes = 0;
  for (const auto &it : ub_guid_sum_counts) {
    if (it.second > dominant_ub_votes) {
      dominant_ub_votes = it.second;
      dominant_ub_guid_sum = it.first;
    }
  }

  std::vector<size_t> suspect_indices;
  suspect_indices.reserve(disk_results_.size());
  for (size_t i = 0; i < disk_results_.size(); ++i) {
    const auto &dr = disk_results_[i];
    bool suspect = false;
    if (!dr.pool_info.has_value()) {
      suspect = true;
    } else if (dominant_pool_guid != 0 &&
               dr.pool_info->pool_guid != dominant_pool_guid) {
      suspect = true;
    } else if (!dr.has_zfs) {
      suspect = true;
    }
    if (suspect) {
      suspect_indices.push_back(i);
    }
  }

  uint64_t reference_max_txg = 0;
  for (const auto &dr : disk_results_) {
    if (dr.pool_info.has_value() && dominant_pool_guid != 0 &&
        dr.pool_info->pool_guid != dominant_pool_guid)
      continue;
    if (!dr.best_uberblock.has_value())
      continue;
    reference_max_txg = std::max<uint64_t>(reference_max_txg,
                                           dr.best_uberblock->uberblock.ub_txg);
  }

  bool incomplete_pool =
      (dominant_pool_guid == 0) ||
      (dominant_pool_votes < static_cast<int>(disk_results_.size()));
  const uint64_t kChunk = deep_scan_chunk_bytes_;
  const uint64_t kDenseHeadLimit = deep_scan_head_limit_bytes_;
  const uint64_t kSparseStride = deep_scan_sparse_stride_bytes_;
  uint64_t deep_scan_total = 0;
  if (incomplete_pool || !suspect_indices.empty()) {
    for (size_t idx : suspect_indices) {
      uint64_t cap = disk_results_[idx].drive_info.total_bytes;
      uint64_t dense_limit = std::min<uint64_t>(cap, kDenseHeadLimit);
      deep_scan_total += dense_limit;
      uint64_t sparse_windows = (cap + kSparseStride - 1) / kSparseStride;
      deep_scan_total += sparse_windows * kChunk;
    }
  }

  if (deep_scan_total > 0) {
    UpdateProgress(
        ScanPhase::kDeepScan,
        "Phase 2/3: Deep scanning suspect disks to rebuild incomplete pool...",
        0, total, 50.0);

    std::atomic<uint64_t> deep_scan_done{0};
    std::vector<std::thread> deep_scan_threads;

    for (size_t suspect_idx = 0; suspect_idx < suspect_indices.size();
         ++suspect_idx) {
      deep_scan_threads.emplace_back(
          [this, suspect_idx, &suspect_indices, &deep_scan_done,
           deep_scan_total, kDenseHeadLimit, kChunk, kSparseStride,
           dominant_ub_guid_sum, reference_max_txg]() {
            if (cancel_requested_.load())
              return;
            auto &dr = disk_results_[suspect_indices[suspect_idx]];

            auto drive_result = disk::PhysicalDrive::Open(dr.drive_index);
            if (!drive_result.has_value()) {
              return;
            }

            auto &drive = drive_result.value();
            uint64_t cap = dr.drive_info.total_bytes;
            uint64_t dense_limit = std::min<uint64_t>(cap, kDenseHeadLimit);
            uint64_t ub_hits = 0;
            uint64_t dnode_hits = 0;
            uint64_t ub_match_hits = 0;
            uint64_t ub_txg_close_hits = 0;

            auto scan_window = [&](uint64_t off, uint64_t req) -> bool {
              if (cancel_requested_.load())
                return false;
              auto buf = drive.ReadAt(off, static_cast<uint32_t>(req));

              uint64_t current_done = deep_scan_done.fetch_add(req) + req;
              dr.deep_scan_quality.bytes_scanned += req;

              if (buf.has_value()) {
                const auto &bytes = buf.value();
                for (size_t i = 0; i + sizeof(Uberblock) <= bytes.size();
                     i += 1024) {
                  const auto *ub =
                      reinterpret_cast<const Uberblock *>(bytes.data() + i);
                  if (ub->ub_magic != kUbMagic || ub->ub_txg == 0)
                    continue;
                  ub_hits++;
                  if (dominant_ub_guid_sum != 0 &&
                      ub->ub_guid_sum == dominant_ub_guid_sum) {
                    ub_match_hits++;
                  }
                  if (reference_max_txg != 0) {
                    uint64_t txg_delta = (ub->ub_txg > reference_max_txg)
                                             ? (ub->ub_txg - reference_max_txg)
                                             : (reference_max_txg - ub->ub_txg);
                    if (txg_delta <= (1ULL << 20)) {
                      ub_txg_close_hits++;
                    }
                  }
                }
                for (size_t i = 0; i + sizeof(ObjSetPhys) <= bytes.size();
                     i += 512) {
                  const auto *os =
                      reinterpret_cast<const ObjSetPhys *>(bytes.data() + i);
                  // 验证 DNode 物理结构特征 (不是简单的 4096 步长)
                  if ((os->os_meta_dnode.dn_type ==
                           static_cast<uint8_t>(ObjectType::kObjSet) ||
                       os->os_meta_dnode.dn_type ==
                           static_cast<uint8_t>(ObjectType::kDNode)) &&
                      os->os_meta_dnode.dn_nlevels > 0 &&
                      os->os_meta_dnode.dn_nlevels <= 6 &&
                      os->os_meta_dnode.dn_nblkptr > 0 &&
                      os->os_meta_dnode.dn_nblkptr <= 3) {
                    dnode_hits++;
                  }
                }
              }

              double phase_pct =
                  50.0 +
                  (static_cast<double>(current_done) / deep_scan_total) * 30.0;
              if (phase_pct > 80.0)
                phase_pct = 80.0;
              std::ostringstream oss;
              oss << "Phase 2/3: Deep scanning disk " << dr.drive_index << " ("
                  << (current_done / (1024 * 1024)) << " MB / "
                  << (deep_scan_total / (1024 * 1024)) << " MB)"
                  << " UB:" << ub_hits << " DN:" << dnode_hits
                  << " MatchUB:" << ub_match_hits
                  << " TXG~:" << ub_txg_close_hits;
              UpdateProgress(ScanPhase::kDeepScan, oss.str(),
                             static_cast<uint32_t>(suspect_idx + 1),
                             static_cast<uint32_t>(suspect_indices.size()),
                             phase_pct);
              return true;
            };

            for (uint64_t off = 0; off < dense_limit; off += kChunk) {
              uint64_t req = std::min<uint64_t>(kChunk, dense_limit - off);
              if (!scan_window(off, req))
                break;
            }

            for (uint64_t off = 0; off < cap; off += kSparseStride) {
              if (off < dense_limit)
                continue;
              uint64_t req = std::min<uint64_t>(kChunk, cap - off);
              if (!scan_window(off, req))
                break;
            }

            if (ub_match_hits > 0 || ub_txg_close_hits > 0 || dnode_hits > 0) {
              dr.has_zfs = true;
            }
            dr.deep_scan_quality.ub_hits = ub_hits;
            dr.deep_scan_quality.ub_match_hits = ub_match_hits;
            dr.deep_scan_quality.txg_close_hits = ub_txg_close_hits;
            dr.deep_scan_quality.dnode_hits = dnode_hits;
          });
    }

    for (auto &t : deep_scan_threads) {
      if (t.joinable())
        t.join();
    }
  }

  UpdateProgress(ScanPhase::kDiskOrderAnalysis,
                 "Phase 3/3: Analyzing disk order and pool topology...", 0,
                 total, deep_scan_total > 0 ? 80.0 : 50.0);

  AnalyzePoolTopology();

  UpdateProgress(ScanPhase::kDone, "Scan complete", total, total, 100.0);

  return !pools_.empty();
}

// ============================================================
// 存储池拓扑分析
// ============================================================

// ============================================================
// 存储池拓扑分析与奇偶校验验证 (重构版)
// ============================================================

void PoolScanner::AnalyzePoolTopology() {
  if (disk_results_.empty())
    return;

  // 1. 收集所有可能的基础偏移候选项
  std::vector<uint64_t> offset_candidates = {0, 1024 * 1024, 2147483648ULL};
  for (const auto &dr : disk_results_) {
    VdevLabelScanner scanner(disk::PhysicalDrive::Open(dr.drive_index).value());
    auto probed = scanner.ProbeLabelOffsets();
    offset_candidates.insert(offset_candidates.end(), probed.begin(),
                             probed.end());
  }
  std::sort(offset_candidates.begin(), offset_candidates.end());
  offset_candidates.erase(
      std::unique(offset_candidates.begin(), offset_candidates.end()),
      offset_candidates.end());

  PoolReconstruction best_pool;
  double best_total_score = -1.0;
  uint64_t best_base_offset = 0;

  // 2. 准备成员列表
  std::vector<VdevMember> base_members;
  for (const auto &dr : disk_results_) {
    VdevMember member{};
    member.drive_index = dr.drive_index;
    member.vdev_id = dr.pool_info.has_value() ? dr.pool_info->vdev_id : 0xFFFF;
    member.is_active = true;
    base_members.push_back(member);
  }

  // 3. 这里的组合爆炸风险在于 候选偏移 * 磁盘排列
  // 我们只针对最有希望的偏移量进行深入排列验证
  for (uint64_t base_offset : offset_candidates) {
    UpdateProgress(ScanPhase::kDiskOrderAnalysis,
                   "Testing base offset: " + std::to_string(base_offset), 0, 0,
                   90.0);

    std::vector<uint32_t> unknown_pos;
    std::vector<uint32_t> available_ids;
    std::vector<uint32_t> used_ids;
    for (size_t i = 0; i < base_members.size(); ++i) {
      if (base_members[i].vdev_id == 0xFFFF)
        unknown_pos.push_back(static_cast<uint32_t>(i));
      else
        used_ids.push_back(base_members[i].vdev_id);
    }
    for (uint32_t i = 0; i < base_members.size(); ++i) {
      if (std::find(used_ids.begin(), used_ids.end(), i) == used_ids.end())
        available_ids.push_back(i);
    }

    if (available_ids.size() > 8)
      available_ids.resize(8); // 限制

    std::sort(available_ids.begin(), available_ids.end());
    do {
      auto current_members = base_members;
      for (size_t i = 0; i < unknown_pos.size(); ++i) {
        current_members[unknown_pos[i]].vdev_id = available_ids[i];
      }
      std::sort(current_members.begin(), current_members.end(),
                [](const VdevMember &a, const VdevMember &b) {
                  return a.vdev_id < b.vdev_id;
                });

      // 验证得分
      double score = VerifyRaidZ1Order(current_members,
                                       base_offset + 32ULL * 1024 * 1024, 32);
      if (score > best_total_score) {
        best_total_score = score;
        best_base_offset = base_offset;

        PoolReconstruction p;
        p.members = current_members;
        p.pool_name = "reconstructed";
        p.best_txg = 0;
        best_pool = std::move(p);
      }
    } while (std::next_permutation(available_ids.begin(), available_ids.end()));

    if (best_total_score > 0.8)
      break; // 找到高可信度组合，提前终止
  }

  // 补全元数据
  for (const auto &dr : disk_results_) {
    if (dr.pool_info.has_value() && dr.pool_info->txg > best_pool.best_txg) {
      best_pool.pool_name = dr.pool_info->pool_name;
      best_pool.pool_guid = dr.pool_info->pool_guid;
      best_pool.raidz_parity = dr.pool_info->nparity;
      best_pool.ashift = dr.pool_info->ashift;
      best_pool.best_txg = dr.pool_info->txg;
    }
  }

  if (best_total_score >= 0) {
    best_pool.expected_disks = static_cast<uint32_t>(best_pool.members.size());
    pools_.push_back(std::move(best_pool));
  }
}

double PoolScanner::VerifyRaidZ1Order(const std::vector<VdevMember> &members,
                                      uint64_t offset, uint32_t count) {
  if (members.size() < 2)
    return 0.0;

  std::vector<std::unique_ptr<disk::PhysicalDrive>> drives;
  for (const auto &m : members) {
    auto res = disk::PhysicalDrive::Open(m.drive_index);
    if (!res.has_value())
      return 0.0;
    drives.push_back(
        std::make_unique<disk::PhysicalDrive>(std::move(res.value())));
  }

  uint32_t passed = 0;
  uint32_t non_zero_blocks = 0;
  const uint32_t sec_size = 512;

  // 尝试在 offset 附近进行极小范围的对齐抖动搜索 (+/- 1 扇区)
  auto check_offset = [&](uint64_t target_off) -> double {
    uint32_t sub_passed = 0;
    uint32_t sub_non_zero = 0;
    for (uint32_t i = 0; i < count; ++i) {
      uint64_t cur = target_off + i * 16384; // 16KB 采样步长
      std::vector<std::vector<uint8_t>> sectors;
      bool has_content = false;
      bool read_ok = true;

      for (auto &d : drives) {
        auto data = d->ReadAt(cur, sec_size);
        if (!data.has_value()) {
          read_ok = false;
          break;
        }
        sectors.push_back(data.value());
        if (!has_content) {
          for (uint8_t b : data.value())
            if (b != 0) {
              has_content = true;
              break;
            }
        }
      }
      if (!read_ok || !has_content)
        continue;

      sub_non_zero++;
      std::vector<uint8_t> xor_sum(sec_size, 0);
      for (const auto &s : sectors) {
        for (size_t j = 0; j < sec_size; ++j)
          xor_sum[j] ^= s[j];
      }
      bool is_zero = true;
      for (size_t j = 0; j < sec_size; ++j)
        if (xor_sum[j] != 0) {
          is_zero = false;
          break;
        }
      if (is_zero)
        sub_passed++;
    }
    return sub_non_zero > 0 ? (double)sub_passed / sub_non_zero : 0.0;
  };

  // 自动尝试对齐微调 (0, +1, -1 扇区)
  double best_sub = check_offset(offset);
  best_sub = std::max(best_sub, check_offset(offset + 512));
  best_sub = std::max(best_sub, check_offset(offset - 512));

  return best_sub;
}

} // namespace zfs
} // namespace zcarve
