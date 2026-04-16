#pragma once
/**
 * @file pool_scanner.h
 * @brief ZFS 多盘存储池扫描器
 *
 * 参考 Klennet ZFS Recovery 的扫描流程:
 *   1. 选择多块源磁盘 (同一个 Pool 的所有成员盘)
 *   2. 并行扫描所有磁盘的 Vdev Label / Uberblock
 *   3. 分析磁盘顺序 (盘序) 和 RAID 级别
 *   4. 合并扫描结果，构建统一的池视图
 *
 * 工作模式:
 *   - 快速扫描 (Quick Scan): 只读取 4 个 Vdev Label 区域
 *   - 深度扫描 (Deep Scan): 全盘逐扇区搜索 ZFS 元数据 (阶段四实现)
 */

#include <atomic>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <variant>
#include <vector>

#include "../disk/physical_drive.h"
#include "types.h"
#include "vdev_label.h"

namespace zcarve {
namespace zfs {

// ============================================================
// 扫描进度回调
// ============================================================

/// 扫描阶段枚举
enum class ScanPhase {
  kIdle = 0,          // 空闲
  kLabelScan,         // 阶段1: Label 扫描
  kDiskOrderAnalysis, // 阶段2: 磁盘顺序分析
  kDeepScan,          // 阶段3: 深度扫描 (后续阶段)
  kDone,              // 完成
  kError,             // 错误
};

/// 扫描进度信息
struct ScanProgress {
  ScanPhase phase;        // 当前阶段
  uint32_t current_disk;  // 当前正在扫描的磁盘编号
  uint32_t total_disks;   // 总磁盘数
  uint64_t bytes_scanned; // 已扫描字节数
  uint64_t total_bytes;   // 总字节数
  double percent;         // 进度百分比 (0.0 ~ 100.0)
  std::string message;    // 状态消息
};

struct DeepScanQuality {
  uint64_t bytes_scanned = 0;
  uint64_t ub_hits = 0;
  uint64_t ub_match_hits = 0;
  uint64_t txg_close_hits = 0;
  uint64_t dnode_hits = 0;
};

/// 进度回调函数类型
using ProgressCallback = std::function<void(const ScanProgress &)>;

enum class ScanDepthPreset : uint8_t {
  kQuick = 0,
  kBalanced = 1,
  kExhaustive = 2,
};

// ============================================================
// 单块磁盘扫描结果
// ============================================================

/// 单块磁盘的 ZFS 扫描结果
struct DiskScanResult {
  uint32_t drive_index;                        // 物理磁盘编号
  disk::DriveInfo drive_info;                  // 磁盘硬件信息
  bool has_zfs = false;                        // 是否检测到 ZFS
  std::optional<PoolInfo> pool_info;           // 存储池信息
  std::vector<UberblockInfo> uberblocks;       // 找到的所有 Uberblock
  std::optional<UberblockInfo> best_uberblock; // 最新的 Uberblock
  DeepScanQuality deep_scan_quality;           // 第二步深扫质量指标

  // 从 Label 中解析出的 Vdev 配置
  uint64_t pool_guid = 0; // 存储池 GUID
  uint64_t vdev_guid = 0; // 此磁盘的 Vdev GUID
  uint64_t top_guid = 0;  // 顶层 Vdev GUID
  uint32_t vdev_id = 0;   // 此磁盘在阵列中的位置编号
  std::string vdev_type;  // Vdev 类型
};

// ============================================================
// 存储池重建结果
// ============================================================

/// 发现的 Vdev 成员磁盘
struct VdevMember {
  uint32_t drive_index;    // 物理磁盘编号
  uint32_t vdev_id;        // 在阵列中的逻辑位置
  uint64_t vdev_guid;      // Vdev GUID
  bool label_intact;       // Label 是否完整
  bool is_active;          // 是否为活跃成员
  uint64_t dnode_hits = 0; // 深度扫描发现的 DNode 数量
  uint64_t ub_hits = 0;    // 深度扫描发现的 Uberblock 数量
};

/// 重建的存储池信息
struct PoolReconstruction {
  std::string pool_name;       // 池名称
  uint64_t pool_guid = 0;      // 池 GUID
  std::string vdev_type;       // 顶层 Vdev 类型 (raidz1, mirror, stripe 等)
  uint32_t raidz_parity = 0;   // RAIDZ 校验盘数 (0=非RAIDZ, 1=RAIDZ1, 2=RAIDZ2)
  uint32_t expected_disks = 0; // 预期磁盘数量
  uint32_t ashift = 9;         // 扇区对齐位移 (9=512, 12=4K)
  uint64_t best_txg = 0;       // 最新事务组号
  uint64_t best_timestamp = 0; // 最新时间戳
  std::vector<VdevMember> members; // 成员磁盘列表
  uint32_t healthy_count = 0;      // 健康盘数
  uint32_t damaged_count = 0;      // 损坏/格式化的盘数
  uint32_t missing_count = 0;      // 缺失的盘数
};

// ============================================================
// PoolScanner: 多盘存储池扫描器
// ============================================================

/**
 * @class PoolScanner
 * @brief 管理多块物理磁盘的协调扫描与存储池重建
 *
 * 使用流程 (类似 Klennet ZFS Recovery):
 *   1. PoolScanner scanner;
 *   2. scanner.AddDisk(0);   // 添加 PhysicalDrive0
 *      scanner.AddDisk(1);   // 添加 PhysicalDrive1
 *      scanner.AddDisk(2);   // ...
 *      scanner.AddDisk(3);
 *   3. scanner.SetProgressCallback([](auto& p){ ... });
 *   4. scanner.StartScan();  // 启动并行扫描
 *   5. auto pools = scanner.GetDiscoveredPools();
 */
class PoolScanner {
public:
  PoolScanner();
  ~PoolScanner();

  // 禁止拷贝
  PoolScanner(const PoolScanner &) = delete;
  PoolScanner &operator=(const PoolScanner &) = delete;

  /**
   * @brief 添加一块待扫描的物理磁盘
   * @param drive_index 物理磁盘编号
   * @return 是否添加成功
   */
  bool AddDisk(uint32_t drive_index);

  /**
   * @brief 批量添加多块磁盘
   * @param drive_indices 磁盘编号列表
   */
  void AddDisks(const std::vector<uint32_t> &drive_indices);

  /**
   * @brief 移除指定磁盘
   */
  void RemoveDisk(uint32_t drive_index);

  /**
   * @brief 清除所有已添加的磁盘
   */
  void ClearDisks();

  /**
   * @brief 获取已添加的磁盘列表
   */
  const std::vector<uint32_t> &GetDiskList() const { return disk_indices_; }

  /**
   * @brief 设置进度回调
   */
  void SetProgressCallback(ProgressCallback callback);
  void SetScanDepthPreset(ScanDepthPreset preset);

  /**
   * @brief 启动扫描 (同步阻塞, 内部多线程并行)
   * @return 是否扫描成功
   *
   * 此方法会:
   *   1. 并行打开所有磁盘
   *   2. 并行扫描每块磁盘的 4 个 Vdev Label
   *   3. 收集所有 Uberblock 和 Pool 信息
   *   4. 分析磁盘顺序，重建存储池拓扑
   */
  bool StartScan();

  /**
   * @brief 请求取消正在进行的扫描
   */
  void CancelScan();

  /**
   * @brief 获取所有单盘扫描结果
   */
  const std::vector<DiskScanResult> &GetDiskResults() const {
    return disk_results_;
  }

  /**
   * @brief 获取发现的存储池列表
   * @return 重建的存储池信息 (通常只有一个, 但理论上可能有多个)
   */
  const std::vector<PoolReconstruction> &GetDiscoveredPools() const {
    return pools_;
  }

  /**
   * @brief 获取当前扫描进度
   */
  ScanProgress GetProgress() const;

private:
  // 添加的磁盘编号列表
  std::vector<uint32_t> disk_indices_;

  // 单盘扫描结果
  std::vector<DiskScanResult> disk_results_;

  // 重建的存储池
  std::vector<PoolReconstruction> pools_;

  // 进度回调
  ProgressCallback progress_callback_;

  // 线程安全
  mutable std::mutex mutex_;
  std::atomic<bool> cancel_requested_{false};
  ScanProgress current_progress_{};
  ScanDepthPreset scan_depth_preset_{ScanDepthPreset::kBalanced};
  uint64_t deep_scan_chunk_bytes_{8ULL * 1024 * 1024};
  uint64_t deep_scan_head_limit_bytes_{64ULL * 1024 * 1024 * 1024};
  uint64_t deep_scan_sparse_stride_bytes_{256ULL * 1024 * 1024};

  // ---- 内部方法 ----

  /// 扫描单块磁盘 (在工作线程中执行)
  DiskScanResult ScanSingleDisk(uint32_t drive_index);

  /// 对所有扫描结果执行存储池拓扑分析
  void AnalyzePoolTopology();

  /// 更新并通知进度
  void UpdateProgress(ScanPhase phase, const std::string &msg,
                      uint32_t current = 0, uint32_t total = 0,
                      double percent = 0.0);

  /**
   * @brief 验证给定磁盘顺序的 RAIDZ1 奇偶校验
   * @param members 候选成员列表 (已排序)
   * @param offset 验证起始偏移 (字节)
   * @param count 验证的条带数量
   * @return 校验通过率 (0.0 ~ 1.0)
   */
  double VerifyRaidZ1Order(const std::vector<VdevMember> &members,
                           uint64_t offset, uint32_t count);
};

} // namespace zfs
} // namespace zcarve
