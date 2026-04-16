// ... 此文件主要集中对 AnalyzePoolSets 的补充桩点及实现 ...
#pragma once

#include "disk/physical_drive.h"
#include "zfs/pool_scanner.h"
#include "zfs/block_reader.h"
#include "zfs/dnode_reader.h"
#include "zfs/zap.h"

#include <vector>
#include <map>
#include <memory>
#include <string>
#include <atomic>
#include <mutex>

namespace zcarve {
namespace gui {

// 表示在界面上展示的文件系统/对象集树节点
struct UI_FileNode {
    std::string name;
    uint64_t    object_id;
    bool        is_directory = true;
    bool        is_scanned = false; // 是否已经抓取过下属分支
    uint64_t    size = 0;           // (NEW) ZNODE 中的文件大小
    std::vector<UI_FileNode> children;
};

class App {
public:
    App();
    ~App();

    void Init();
    void Shutdown();
    void Render();

private:
    void RefreshDisks();
    void RenderDiskSelection();
    void RenderScanProgress();
    void RenderPoolResults();
    void StartPoolScan();

    // 挂载分析事件
    void AnalyzePoolSets(size_t pool_index, const std::string& custom_offset_sectors);
    void AnalyzePoolSetsWorker(size_t pool_index, std::string custom_offset_sectors);
    void PerformDeepScanAnchor(const zfs::PoolReconstruction& pool, std::vector<uint64_t>& dynamic_base_candidates, std::vector<std::map<uint32_t, uint64_t>>& independent_offset_profiles, const std::vector<zfs::UberblockInfo>& candidate_uberblocks, const std::string& custom_offset_sectors);
    void RenderFileSystemTree(UI_FileNode& node);
    void ScanDirectoryNode(UI_FileNode& node);
    void ExtractDatasetFile(const UI_FileNode& node);

    // 状态数据
    std::vector<disk::DriveInfo> available_disks_;
    std::vector<bool> disk_selection_;
    int partition_alignment_mode_ = 0; // 0=Independent, 1=All identical
    int scan_depth_mode_ = 1;          // 0=Quick, 1=Balanced, 2=Exhaustive

    std::unique_ptr<zfs::PoolScanner> pool_scanner_;
    zfs::ScanProgress current_progress_{};
    bool is_scanning_ = false;
    bool scan_completed_ = false;
    std::atomic<bool> is_analyzing_{false};
    std::mutex analysis_mutex_;

    // GUI 挂载资源与解析数据
    std::vector<std::unique_ptr<disk::PhysicalDrive>> active_persistent_drives_;
    std::unique_ptr<zfs::BlockReader> current_block_reader_;
    std::optional<zfs::ObjSetPhys>    current_objset_; // 当前挂载的根或者数据集 ObjSet

    std::map<uint64_t, std::vector<UI_FileNode>> discovered_datasets_; // Key: Pool GUID
    uint64_t active_pool_gui_ = 0;
    std::string analysis_log_;
};

} // namespace gui
} // namespace zcarve
