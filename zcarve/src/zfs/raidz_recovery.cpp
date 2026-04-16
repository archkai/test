#include "raidz_recovery.h"
#include "checksum.h"
#include "raidz_map.h"
#include <algorithm>
#include <cstring>
#include <iostream>
#include <mutex>
#include <thread>

namespace zcarve {
namespace zfs {

namespace {

constexpr uint32_t kScanChunkSize = 8 * 1024 * 1024;
constexpr uint32_t kBlockPointerSize = 128;
constexpr uint32_t kMinBlockSize = 512;
constexpr uint32_t kMaxBlockSize = 1024 * 1024 * 1024;

bool IsAllZeros(const uint8_t *data, size_t size) {
  for (size_t i = 0; i < size; ++i) {
    if (data[i] != 0)
      return false;
  }
  return true;
}

bool IsValidDva(const Dva &dva) {
  if (dva.word[0] == 0 && dva.word[1] == 0)
    return false;
  uint32_t vdev = dva.GetVdev();
  uint32_t asize = dva.GetAsize();
  if (vdev > 255)
    return false;
  if (asize == 0 || asize > 0xFFFFFF)
    return false;
  return true;
}

} // anonymous namespace

RaidZRecoveryScanner::RaidZRecoveryScanner() = default;
RaidZRecoveryScanner::~RaidZRecoveryScanner() = default;

void RaidZRecoveryScanner::AddDisk(const disk::PhysicalDrive &drive) {
  disks_.push_back({static_cast<uint32_t>(disks_.size()), &drive});
}

void RaidZRecoveryScanner::ClearDisks() { disks_.clear(); }

void RaidZRecoveryScanner::SetProgressCallback(ProgressCallback callback) {
  progress_callback_ = std::move(callback);
}

bool RaidZRecoveryScanner::IsValidBlockPointer(const BlockPointer *bp,
                                               size_t data_size) const {
  if (!bp)
    return false;

  if (bp->prop == 0 && bp->phys_birth == 0 && bp->birth == 0 && bp->fill == 0) {
    return false;
  }

  uint32_t lsize = bp->GetLsize();
  uint32_t psize = bp->GetPsize();

  if (lsize == 0 || psize == 0)
    return false;
  if (lsize > kMaxBlockSize || psize > kMaxBlockSize)
    return false;
  if (lsize < kMinBlockSize || psize < kMinBlockSize)
    return false;

  uint8_t level = bp->GetLevel();
  if (level > 10)
    return false;

  uint8_t compression = bp->GetCompression();
  if (compression > 16)
    return false;

  uint8_t checksum_type = bp->GetChecksumType();
  if (checksum_type > 14)
    return false;

  int valid_dvas = 0;
  if (IsValidDva(bp->dva[0]))
    valid_dvas++;
  if (IsValidDva(bp->dva[1]))
    valid_dvas++;
  if (IsValidDva(bp->dva[2]))
    valid_dvas++;

  if (valid_dvas == 0)
    return false;

  return true;
}

bool RaidZRecoveryScanner::VerifyBlockChecksum(const BlockPointer &bp,
                                               const uint8_t *data,
                                               size_t size) const {
  ZfsChecksumType ck_type = static_cast<ZfsChecksumType>(bp.GetChecksumType());

  switch (ck_type) {
  case ZfsChecksumType::kFletcher2:
  case ZfsChecksumType::kFletcher4:
  case ZfsChecksumType::kSha256:
  case ZfsChecksumType::kBlake3:
  case ZfsChecksumType::kOff:
  case ZfsChecksumType::kNoparity:
  case ZfsChecksumType::kLabel:
  case ZfsChecksumType::kGangHeader:
  case ZfsChecksumType::kZilog:
  case ZfsChecksumType::kZilog2:
  case ZfsChecksumType::kInherit:
  case ZfsChecksumType::kOn:
    return VerifyChecksum(data, size, bp.cksum, ck_type);
  default:
    return true;
  }
}

std::vector<RecoveredBlock> RaidZRecoveryScanner::ScanSingleDisk(
    uint32_t disk_index, const disk::PhysicalDrive &drive,
    uint64_t start_offset, uint64_t end_offset, uint64_t &blocks_found) {
  std::vector<RecoveredBlock> results;
  blocks_found = 0;

  uint64_t total_scan = end_offset - start_offset;
  uint64_t current = 0;

  for (uint64_t offset = start_offset; offset + kBlockPointerSize < end_offset;
       offset += kBlockPointerSize) {
    if (current % (256 * 1024 * 1024) == 0 && current > 0) {
      double pct = static_cast<double>(current) / total_scan * 100.0;
      if (progress_callback_) {
        progress_callback_("Scanning disk " + std::to_string(disk_index) +
                               " at offset " + std::to_string(offset) +
                               " (found " + std::to_string(blocks_found) +
                               " blocks)",
                           pct);
      }
    }
    current += kBlockPointerSize;

    auto read_res = drive.ReadAt(offset, kBlockPointerSize);
    if (!read_res.has_value())
      continue;

    const auto &buf = read_res.value();
    if (IsAllZeros(buf.data(), kBlockPointerSize))
      continue;

    const BlockPointer *bp = reinterpret_cast<const BlockPointer *>(buf.data());
    if (!IsValidBlockPointer(bp, kBlockPointerSize))
      continue;

    uint32_t psize = bp->GetPsize();
    uint32_t lsize = bp->GetLsize();

    auto data_res = drive.ReadAt(offset, psize);
    if (!data_res.has_value())
      continue;

    const auto &block_data = data_res.value();
    if (block_data.size() < psize)
      continue;

    bool cksum_valid =
        VerifyBlockChecksum(*bp, block_data.data(), block_data.size());

    RecoveredBlock rb;
    rb.disk_offset = offset;
    rb.disk_index = disk_index;
    rb.bp = *bp;
    rb.data = block_data;
    rb.checksum_valid = cksum_valid;
    rb.logical_offset = bp->dva[0].GetOffset() << 9;
    rb.logical_size = lsize;

    results.push_back(rb);
    blocks_found++;
  }

  return results;
}

std::vector<RecoveredBlock> RaidZRecoveryScanner::ScanAllDisks() {
  std::vector<RecoveredBlock> all_blocks;
  std::mutex mutex;

  std::vector<std::thread> threads;

  for (const auto &disk_info : disks_) {
    threads.emplace_back([this, &all_blocks, &mutex, disk_info]() {
      uint64_t disk_size = disk_info.second->GetTotalBytes();
      uint64_t blocks_found = 0;

      std::vector<RecoveredBlock> disk_blocks;

      uint64_t regions[][2] = {
          {0, std::min<uint64_t>(256 * 1024 * 1024, disk_size)},
          {disk_size / 4, disk_size / 4 + 256 * 1024 * 1024},
          {disk_size / 2, disk_size / 2 + 256 * 1024 * 1024},
          {disk_size - std::min<uint64_t>(256 * 1024 * 1024, disk_size),
           disk_size}};

      for (auto &region : regions) {
        if (region[0] >= region[1] || region[0] >= disk_size)
          continue;

        auto blocks = ScanSingleDisk(disk_info.first, *disk_info.second,
                                     region[0], region[1], blocks_found);

        disk_blocks.insert(disk_blocks.end(), blocks.begin(), blocks.end());
      }

      std::lock_guard<std::mutex> lock(mutex);
      all_blocks.insert(all_blocks.end(), disk_blocks.begin(),
                        disk_blocks.end());

      if (progress_callback_) {
        progress_callback_("Disk " + std::to_string(disk_info.first) +
                               ": found " + std::to_string(blocks_found) +
                               " candidate blocks",
                           0.0);
      }
    });
  }

  for (auto &t : threads) {
    if (t.joinable())
      t.join();
  }

  std::sort(all_blocks.begin(), all_blocks.end(),
            [](const RecoveredBlock &a, const RecoveredBlock &b) {
              return a.disk_offset < b.disk_offset;
            });

  std::vector<RecoveredBlock> deduped;
  for (const auto &block : all_blocks) {
    bool exists = false;
    for (const auto &existing : deduped) {
      if (existing.disk_offset == block.disk_offset &&
          existing.disk_index == block.disk_index) {
        exists = true;
        break;
      }
    }
    if (!exists) {
      deduped.push_back(block);
    }
  }

  return deduped;
}

std::optional<std::pair<uint32_t, uint32_t>>
RaidZRecoveryScanner::DetectAshiftAndNcols(
    const std::vector<RecoveredBlock> &blocks) {
  if (blocks.size() < 4)
    return std::nullopt;

  std::map<uint64_t, int> offset_deltas;
  std::map<uint32_t, int> size_counts;

  for (size_t i = 1; i < std::min<size_t>(blocks.size(), 1000); ++i) {
    uint64_t delta = blocks[i].disk_offset - blocks[i - 1].disk_offset;
    if (delta > 0 && delta < 1024 * 1024 * 1024) {
      offset_deltas[delta]++;
    }
    uint32_t psize = blocks[i].bp.GetPsize();
    size_counts[psize]++;
  }

  uint32_t most_common_size = 0;
  int max_count = 0;
  for (const auto &p : size_counts) {
    if (p.second > max_count) {
      max_count = p.second;
      most_common_size = p.first;
    }
  }

  std::vector<uint32_t> ashift_candidates = {9, 12, 13, 16};
  uint32_t best_ashift = 12;
  uint32_t best_ncols = 4;

  int best_score = 0;
  for (uint32_t ashift : ashift_candidates) {
    uint64_t sector_size = 1ULL << ashift;
    if (most_common_size > 0 && most_common_size % sector_size != 0)
      continue;

    for (uint32_t ncols = 3; ncols <= 16; ++ncols) {
      uint64_t stripe_size = sector_size * ncols;
      int score = 0;

      for (const auto &delta : offset_deltas) {
        uint64_t d = delta.first;
        if (d % stripe_size == 0 || stripe_size % d == 0) {
          score += delta.second;
        }
        if (d == stripe_size) {
          score += delta.second * 10;
        }
      }

      if (score > best_score) {
        best_score = score;
        best_ashift = ashift;
        best_ncols = ncols;
      }
    }
  }

  return std::make_pair(best_ashift, best_ncols);
}

bool RaidZRecoveryScanner::AnalyzeStripeCandidate(
    const RecoveredBlock &block, const std::vector<RecoveredBlock> &all_blocks,
    const std::map<uint32_t, uint64_t> &disk_sizes, StripeInfo &out_stripe) {
  out_stripe.columns.clear();
  out_stripe.stripe_offset = block.disk_offset;
  out_stripe.has_parity = false;
  out_stripe.parity_column = 0xFFFFFFFF;

  uint32_t psize = block.bp.GetPsize();
  std::map<uint32_t, std::vector<const RecoveredBlock *>> disk_to_blocks;

  for (const auto &b : all_blocks) {
    if (b.disk_index == block.disk_index)
      continue;

    uint64_t this_offset = b.disk_offset;
    uint64_t block_end = block.disk_offset + psize;

    if (this_offset >= block.disk_offset && this_offset < block_end) {
      disk_to_blocks[b.disk_index].push_back(&b);
    }
  }

  out_stripe.ncols = static_cast<uint32_t>(disk_to_blocks.size() + 1);

  RecoveredBlock first_block = block;
  first_block.disk_index = block.disk_index;
  out_stripe.columns.push_back(first_block);

  for (const auto &pair : disk_to_blocks) {
    for (const auto *b : pair.second) {
      RecoveredBlock copy = *b;
      out_stripe.columns.push_back(copy);
      break;
    }
  }

  if (out_stripe.columns.size() < 2)
    return false;

  std::sort(out_stripe.columns.begin(), out_stripe.columns.end(),
            [](const RecoveredBlock &a, const RecoveredBlock &b) {
              return a.disk_offset < b.disk_offset;
            });

  return true;
}

std::optional<RaidZPhysicalLayout> RaidZRecoveryScanner::AnalyzeStripeMapping(
    const std::vector<RecoveredBlock> &blocks) {
  if (disks_.empty() || blocks.empty()) {
    return std::nullopt;
  }

  RaidZPhysicalLayout layout;
  layout.ndisks = static_cast<uint32_t>(disks_.size());
  layout.nparity = 1;
  layout.total_blocks_found = blocks.size();
  layout.verified_blocks = 0;

  auto params = DetectAshiftAndNcols(blocks);
  if (!params) {
    layout.ashift = 12;
    layout.ncols = 4;
  } else {
    layout.ashift = params->first;
    layout.ncols = params->second;
  }

  for (const auto &disk_info : disks_) {
    layout.disk_offsets[disk_info.first] = 0;
  }

  for (const auto &block : blocks) {
    if (block.checksum_valid) {
      layout.verified_blocks++;
    }
  }

  std::map<uint64_t, std::vector<const RecoveredBlock *>> offset_groups;
  for (const auto &block : blocks) {
    uint64_t aligned_offset =
        (block.disk_offset / (1ULL << layout.ashift)) * (1ULL << layout.ashift);
    offset_groups[aligned_offset].push_back(&block);
  }

  for (const auto &pair : offset_groups) {
    if (pair.second.size() < 2)
      continue;

    StripeInfo stripe;
    stripe.stripe_offset = pair.first;
    stripe.ncols = static_cast<uint32_t>(pair.second.size());
    stripe.ashift = layout.ashift;
    stripe.has_parity = false;

    for (const auto *b : pair.second) {
      stripe.columns.push_back(*b);
    }

    std::sort(stripe.columns.begin(), stripe.columns.end(),
              [](const RecoveredBlock &a, const RecoveredBlock &b) {
                return a.disk_offset < b.disk_offset;
              });

    layout.stripes.push_back(stripe);
  }

  return layout;
}

bool RaidZRecoveryScanner::TryPOnlyRecovery(const StripeInfo &stripe,
                                            const RaidZPhysicalLayout &layout,
                                            std::vector<uint8_t> &out_data) {
  if (stripe.columns.empty())
    return false;

  size_t stripe_size = 0;
  int parity_idx = -1;

  for (size_t i = 0; i < stripe.columns.size(); ++i) {
    if (stripe.columns[i].bp.GetPsize() > stripe_size) {
      stripe_size = stripe.columns[i].bp.GetPsize();
    }
  }

  if (stripe_size == 0)
    return false;

  std::vector<std::vector<uint8_t>> col_data(stripe.columns.size());
  std::vector<bool> col_valid(stripe.columns.size(), false);

  for (size_t i = 0; i < stripe.columns.size(); ++i) {
    const auto &col = stripe.columns[i];
    if (col.checksum_valid) {
      col_data[i] = col.data;
      col_valid[i] = true;
    } else {
      if (col.data.size() >= stripe_size) {
        col_data[i] = std::vector<uint8_t>(col.data.begin(),
                                           col.data.begin() + stripe_size);
        col_valid[i] = true;
      }
    }
  }

  int failed_count = 0;
  for (bool v : col_valid)
    if (!v)
      failed_count++;

  if (failed_count == 0) {
    out_data.clear();
    for (size_t i = 0; i < stripe.columns.size(); ++i) {
      if (!stripe.columns[i].bp.IsHole()) {
        out_data.insert(out_data.end(), col_data[i].begin(), col_data[i].end());
      }
    }
    return true;
  }

  if (failed_count == 1) {
    std::vector<uint8_t> parity_copy;
    int parity_col = -1;
    int data_col = -1;

    for (size_t i = 0; i < stripe.columns.size(); ++i) {
      if (stripe.columns[i].bp.GetLevel() == 0 &&
          !stripe.columns[i].bp.IsHole()) {
        parity_col = i;
        parity_copy = col_data[i];
        break;
      }
    }

    if (parity_col < 0 || parity_copy.empty())
      return false;

    for (size_t i = 0; i < stripe.columns.size(); ++i) {
      if (!col_valid[i] && stripe.columns[i].bp.GetLevel() > 0) {
        data_col = static_cast<int>(i);
        break;
      }
    }

    if (data_col < 0) {
      for (size_t i = 0; i < stripe.columns.size(); ++i) {
        if (!col_valid[i]) {
          data_col = static_cast<int>(i);
          break;
        }
      }
    }

    if (data_col < 0)
      return false;

    for (size_t i = 0; i < stripe.columns.size(); ++i) {
      if (i != static_cast<size_t>(data_col) && col_valid[i]) {
        for (size_t b = 0; b < std::min(col_data[i].size(), parity_copy.size());
             ++b) {
          parity_copy[b] ^= col_data[i][b];
        }
      }
    }

    out_data = parity_copy;
    return true;
  }

  return false;
}

bool RaidZRecoveryScanner::TryPQRecovery(const StripeInfo &stripe,
                                         const RaidZPhysicalLayout &layout,
                                         std::vector<uint8_t> &out_data) {
  if (stripe.columns.size() < 3)
    return false;

  int parity_p = -1, parity_q = -1;
  for (size_t i = 0; i < stripe.columns.size(); ++i) {
    if (stripe.columns[i].bp.GetLevel() == 0 &&
        !stripe.columns[i].bp.IsHole()) {
      if (parity_p < 0)
        parity_p = static_cast<int>(i);
      else if (parity_q < 0) {
        parity_q = static_cast<int>(i);
        break;
      }
    }
  }

  if (parity_p < 0)
    return false;

  size_t stripe_size = 0;
  for (const auto &col : stripe.columns) {
    uint32_t psize = col.bp.GetPsize();
    if (psize > stripe_size)
      stripe_size = psize;
  }

  if (stripe_size == 0)
    return false;

  std::vector<std::vector<uint8_t>> col_data(stripe.columns.size());
  std::vector<bool> col_valid(stripe.columns.size(), false);

  for (size_t i = 0; i < stripe.columns.size(); ++i) {
    if (stripe.columns[i].checksum_valid) {
      col_data[i] = stripe.columns[i].data;
      col_valid[i] = true;
    }
  }

  int failed_count = 0;
  for (bool v : col_valid)
    if (!v)
      failed_count++;

  if (failed_count == 0) {
    out_data.clear();
    for (size_t i = 0; i < stripe.columns.size(); ++i) {
      if (!stripe.columns[i].bp.IsHole() &&
          stripe.columns[i].bp.GetLevel() > 0) {
        out_data.insert(out_data.end(), col_data[i].begin(), col_data[i].end());
      }
    }
    return true;
  }

  if (failed_count == 2 && parity_p >= 0 && parity_q >= 0) {
    RaidZChunk p_chunk;
    p_chunk.dev_idx = static_cast<uint32_t>(parity_p);
    p_chunk.is_parity = true;
    p_chunk.parity_idx = 0;
    p_chunk.size_bytes = static_cast<uint64_t>(stripe_size);

    RaidZChunk q_chunk;
    q_chunk.dev_idx = static_cast<uint32_t>(parity_q);
    q_chunk.is_parity = true;
    q_chunk.parity_idx = 1;
    q_chunk.size_bytes = static_cast<uint64_t>(stripe_size);

    std::vector<RaidZChunk> chunks;
    for (size_t i = 0; i < stripe.columns.size(); ++i) {
      RaidZChunk ch;
      ch.dev_idx = static_cast<uint32_t>(i);
      ch.is_parity = (i == static_cast<size_t>(parity_p) ||
                      i == static_cast<size_t>(parity_q));
      ch.parity_idx = (i == static_cast<size_t>(parity_p))   ? 0
                      : (i == static_cast<size_t>(parity_q)) ? 1
                                                             : 0;
      ch.size_bytes = static_cast<uint64_t>(stripe_size);
      chunks.push_back(ch);
    }

    RaidZMap::RaidZRecover(chunks, col_data, col_valid, out_data);
    return !out_data.empty();
  }

  return false;
}

std::vector<std::vector<uint8_t>>
RaidZRecoveryScanner::TryRecoverStripe(const StripeInfo &stripe,
                                       const RaidZPhysicalLayout &layout) {
  std::vector<std::vector<uint8_t>> results;

  std::vector<uint8_t> p_only_result;
  if (TryPOnlyRecovery(stripe, layout, p_only_result)) {
    results.push_back(p_only_result);
  }

  std::vector<uint8_t> pq_result;
  if (TryPQRecovery(stripe, layout, pq_result)) {
    results.push_back(pq_result);
  }

  return results;
}

bool RaidZRecoveryScanner::RebuildAndVerify(
    const RaidZPhysicalLayout &layout,
    std::vector<RecoveredBlock> &out_blocks) {
  out_blocks.clear();

  std::map<uint64_t, std::vector<const RecoveredBlock *>> offset_map;

  for (const auto &block : layout.stripes) {
    uint64_t key = block.stripe_offset;
    for (const auto &col : block.columns) {
      offset_map[key].push_back(&col);
    }
  }

  int recovered_count = 0;
  int verified_count = 0;

  for (const auto &pair : offset_map) {
    StripeInfo stripe;
    stripe.stripe_offset = pair.first;
    stripe.columns.clear();
    stripe.has_parity = false;

    for (const auto *b : pair.second) {
      RecoveredBlock copy = *b;
      stripe.columns.push_back(copy);
    }

    std::sort(stripe.columns.begin(), stripe.columns.end(),
              [](const RecoveredBlock &a, const RecoveredBlock &b) {
                return a.disk_offset < b.disk_offset;
              });

    stripe.ncols = static_cast<uint32_t>(stripe.columns.size());
    stripe.ashift = layout.ashift;

    auto recovered = TryRecoverStripe(stripe, layout);
    for (auto &data : recovered) {
      if (!data.empty()) {
        RecoveredBlock rb;
        rb.disk_offset = pair.first;
        rb.disk_index = 0xFFFFFFFF;
        rb.data = data;
        rb.checksum_valid = true;
        rb.logical_size = static_cast<uint64_t>(data.size());
        out_blocks.push_back(rb);
        recovered_count++;
      }
    }

    for (const auto &col : stripe.columns) {
      if (col.checksum_valid)
        verified_count++;
    }
  }

  if (progress_callback_) {
    progress_callback_("Recovery complete: " + std::to_string(recovered_count) +
                           " stripes recovered, " +
                           std::to_string(verified_count) + " blocks verified",
                       100.0);
  }

  return recovered_count > 0 || verified_count > 0;
}

} // namespace zfs
} // namespace zcarve