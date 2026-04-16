#pragma once
#include "../disk/physical_drive.h"
#include "dnode.h"
#include "types.h"
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <vector>

namespace zcarve {
namespace zfs {

struct RecoveredBlock {
  uint64_t disk_offset;
  uint32_t disk_index;
  BlockPointer bp;
  std::vector<uint8_t> data;
  bool checksum_valid;
  uint64_t logical_offset;
  uint64_t logical_size;
};

struct StripeInfo {
  uint64_t stripe_offset;
  uint32_t ncols;
  uint32_t ashift;
  std::vector<RecoveredBlock> columns;
  bool has_parity;
  uint32_t parity_column;
};

struct RaidZPhysicalLayout {
  uint32_t ndisks;
  uint32_t nparity;
  uint32_t ncols;
  uint32_t ashift;
  uint64_t column_size;
  std::map<uint32_t, uint64_t> disk_offsets;
  std::vector<StripeInfo> stripes;
  uint64_t total_blocks_found;
  uint64_t verified_blocks;
};

class RaidZRecoveryScanner {
public:
  using ProgressCallback =
      std::function<void(const std::string &msg, double percent)>;

  RaidZRecoveryScanner();
  ~RaidZRecoveryScanner();

  void AddDisk(const disk::PhysicalDrive &drive);
  void ClearDisks();

  void SetProgressCallback(ProgressCallback callback);

  std::vector<RecoveredBlock> ScanAllDisks();

  std::optional<RaidZPhysicalLayout>
  AnalyzeStripeMapping(const std::vector<RecoveredBlock> &blocks);

  std::vector<std::vector<uint8_t>>
  TryRecoverStripe(const StripeInfo &stripe, const RaidZPhysicalLayout &layout);

  bool RebuildAndVerify(const RaidZPhysicalLayout &layout,
                        std::vector<RecoveredBlock> &out_blocks);

private:
  std::vector<std::pair<uint32_t, const disk::PhysicalDrive *>> disks_;

  ProgressCallback progress_callback_;

  bool IsValidBlockPointer(const BlockPointer *bp, size_t data_size) const;
  bool VerifyBlockChecksum(const BlockPointer &bp, const uint8_t *data,
                           size_t size) const;

  std::vector<RecoveredBlock> ScanSingleDisk(uint32_t disk_index,
                                             const disk::PhysicalDrive &drive,
                                             uint64_t start_offset,
                                             uint64_t end_offset,
                                             uint64_t &blocks_found);

  bool AnalyzeStripeCandidate(const RecoveredBlock &block,
                              const std::vector<RecoveredBlock> &all_blocks,
                              const std::map<uint32_t, uint64_t> &disk_sizes,
                              StripeInfo &out_stripe);

  std::optional<std::pair<uint32_t, uint32_t>>
  DetectAshiftAndNcols(const std::vector<RecoveredBlock> &blocks);

  bool TryPOnlyRecovery(const StripeInfo &stripe,
                        const RaidZPhysicalLayout &layout,
                        std::vector<uint8_t> &out_data);

  bool TryPQRecovery(const StripeInfo &stripe,
                     const RaidZPhysicalLayout &layout,
                     std::vector<uint8_t> &out_data);
};

} // namespace zfs
} // namespace zcarve