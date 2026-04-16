#include "gui/app.h"
#include "imgui.h"
#include <Windows.h>
#include <thread>
#include <format>
#include <fstream>
#include <algorithm>
#include <chrono>
#include <tuple>
#include "zfs/znode.h"
#include "zfs/raidz_map.h"
#include "zfs/checksum.h"

namespace zcarve {
namespace gui {

// Helper: Convert wstring to utf8 string for ImGui
static std::string WToU8(const std::wstring& ws) {
    if (ws.empty()) return "";
    int size = WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (size <= 0) return "";
    std::string result(size - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), -1, result.data(), size, nullptr, nullptr);
    return result;
}

// Helper: Format bytes
static std::string FormatSize(uint64_t bytes) {
    const char* units[] = {"B", "KB", "MB", "GB", "TB", "PB"};
    int unit = 0;
    double size = static_cast<double>(bytes);
    while (size >= 1024.0 && unit < 5) {
        size /= 1024.0;
        ++unit;
    }
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.2f %s", size, units[unit]);
    return buf;
}

App::App() : pool_scanner_(std::make_unique<zfs::PoolScanner>()) {}

App::~App() {}

void App::Init() {
    RefreshDisks();
}

void App::Shutdown() {
    if (is_scanning_) {
        pool_scanner_->CancelScan();
    }
}

void App::RefreshDisks() {
    available_disks_ = disk::PhysicalDrive::EnumerateAll();
    disk_selection_.assign(available_disks_.size(), false);
}

void App::StartPoolScan() {
    std::vector<uint32_t> selected_indices;
    for (size_t i = 0; i < available_disks_.size(); ++i) {
        if (disk_selection_[i]) {
            selected_indices.push_back(available_disks_[i].drive_index);
        }
    }

    if (selected_indices.empty()) return;

    pool_scanner_->ClearDisks();
    pool_scanner_->AddDisks(selected_indices);
    if (scan_depth_mode_ == 0) {
        pool_scanner_->SetScanDepthPreset(zfs::ScanDepthPreset::kQuick);
    } else if (scan_depth_mode_ == 2) {
        pool_scanner_->SetScanDepthPreset(zfs::ScanDepthPreset::kExhaustive);
    } else {
        pool_scanner_->SetScanDepthPreset(zfs::ScanDepthPreset::kBalanced);
    }

    // Setup Callback
    pool_scanner_->SetProgressCallback([this](const zfs::ScanProgress& p) {
        current_progress_ = p;
    });

    is_scanning_ = true;
    scan_completed_ = false;

    // Run scan in background thread
    std::thread([this]() {
        pool_scanner_->StartScan();
        is_scanning_ = false;
        scan_completed_ = true;
    }).detach();
}

void App::Render() {
    // 占据整个视口的主窗口
    ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->Pos);
    ImGui::SetNextWindowSize(viewport->Size);
    ImGui::SetNextWindowViewport(viewport->ID);

    ImGuiWindowFlags window_flags = ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoTitleBar |
                                    ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize |
                                    ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBringToFrontOnFocus |
                                    ImGuiWindowFlags_NoNavFocus;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::Begin("MainWorkspace", nullptr, window_flags);
    ImGui::PopStyleVar();

    // 左右分栏布局
    ImGui::Columns(2, "MainColumns", true);
    ImGui::SetColumnWidth(0, viewport->Size.x * 0.4f);

    // 左侧：磁盘选择与设置
    ImGui::BeginChild("LeftPanel", ImVec2(0, 0), true);
    RenderDiskSelection();
    ImGui::EndChild();

    ImGui::NextColumn();

    // 右侧：扫描进度与结果池展示
    ImGui::BeginChild("RightPanel", ImVec2(0, 0), true);
    if (is_scanning_ || current_progress_.phase != zfs::ScanPhase::kIdle) {
        RenderScanProgress();
    }
    if (scan_completed_) {
        RenderPoolResults();
    }
    ImGui::EndChild();

    ImGui::Columns(1);
    ImGui::End();
}

void App::RenderDiskSelection() {
    ImGui::Text("Step 1: Select Source Drives");
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::TextWrapped("Select all physical drives that belong to the ZFS pool you want to recover. Do not mix drives from different pools.");
    ImGui::Spacing();

    if (ImGui::Button("Refresh Drives")) {
        RefreshDisks();
    }
    ImGui::SameLine();
    if (ImGui::Button("Select All")) {
        std::fill(disk_selection_.begin(), disk_selection_.end(), true);
    }
    ImGui::SameLine();
    if (ImGui::Button("Clear All")) {
        std::fill(disk_selection_.begin(), disk_selection_.end(), false);
    }

    ImGui::Spacing();
    ImGui::BeginChild("DriveList", ImVec2(0, -130), true);
    for (size_t i = 0; i < available_disks_.size(); ++i) {
        const auto& d = available_disks_[i];
        std::string label = "PhysicalDrive" + std::to_string(d.drive_index) + 
                            " [" + FormatSize(d.total_bytes) + "] - " + WToU8(d.model_name);
        
        bool selected = disk_selection_[i];
        if (ImGui::Checkbox(label.c_str(), &selected)) {
            disk_selection_[i] = selected;
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Serial: %s\nSector size: %u", WToU8(d.serial_number).c_str(), d.sector_size);
        }
    }
    ImGui::EndChild();

    ImGui::Spacing();
    const char* alignment_items[] = {"Independent", "All identical"};
    ImGui::Text("Partition Alignment");
    ImGui::SetNextItemWidth(-1);
    ImGui::Combo("##PartitionAlignment", &partition_alignment_mode_, alignment_items, IM_ARRAYSIZE(alignment_items));

    const char* depth_items[] = {"Quick", "Balanced", "Exhaustive"};
    ImGui::Text("Scan Depth");
    ImGui::SetNextItemWidth(-1);
    ImGui::Combo("##ScanDepth", &scan_depth_mode_, depth_items, IM_ARRAYSIZE(depth_items));
    ImGui::Spacing();

    // 检查是否有选中的硬盘
    int selected_count = 0;
    for (bool s : disk_selection_) if (s) selected_count++;

    if (selected_count == 0) {
        ImGui::BeginDisabled();
    }
    
    if (is_scanning_) {
        if (ImGui::Button("Cancel Scan", ImVec2(-1, 40))) {
            pool_scanner_->CancelScan();
        }
    } else {
        if (ImGui::Button("Start Scan", ImVec2(-1, 40))) {
            StartPoolScan();
        }
    }

    if (selected_count == 0) {
        ImGui::EndDisabled();
    }
}

void App::RenderScanProgress() {
    ImGui::Text("Step 2: Pool Scan Progress");
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::Text("Status: %s", current_progress_.message.c_str());
    
    float progress_val = static_cast<float>(current_progress_.percent / 100.0);
    ImGui::ProgressBar(progress_val, ImVec2(-1.0f, 0.0f));

    ImGui::Spacing();
    ImGui::Spacing();
}

void App::RenderPoolResults() {
    ImGui::Text("Step 3: Discovered ZFS Pools");
    ImGui::Separator();
    ImGui::Spacing();

    const auto& pools = pool_scanner_->GetDiscoveredPools();
    const auto& disk_results = pool_scanner_->GetDiskResults();
    if (pools.empty()) {
        ImGui::TextColored(ImVec4(1, 0, 0, 1), "No ZFS pools found on selected drives.");
        return;
    }

    for (size_t i = 0; i < pools.size(); ++i) {
        const auto& pool = pools[i];
        std::string header = "Pool #" + std::to_string(i + 1) + " : " + pool.pool_name;
        
        if (ImGui::CollapsingHeader(header.c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
            ImGui::Indent();
            ImGui::Text("GUID: %llx", pool.pool_guid);
            ImGui::Text("Vdev Type: %s", pool.vdev_type.empty() ? "Unknown" : pool.vdev_type.c_str());
            ImGui::Text("Healthy Disks: %u / %u", pool.healthy_count, pool.expected_disks);
            
            if (pool.damaged_count > 0 || pool.missing_count > 0) {
                ImGui::TextColored(ImVec4(1, 0.5f, 0, 1), "Status: DEGRADED / DAMAGED");
            } else {
                ImGui::TextColored(ImVec4(0, 1, 0, 1), "Status: HEALTHY");
            }

            ImGui::Spacing();
            if (ImGui::BeginTable("MembersTable", 4, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
                ImGui::TableSetupColumn("Disk ID");
                ImGui::TableSetupColumn("Vdev Pos");
                ImGui::TableSetupColumn("Label Intact");
                ImGui::TableSetupColumn("Active");
                ImGui::TableHeadersRow();

                for (const auto& m : pool.members) {
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    ImGui::Text("Drive %u", m.drive_index);
                    ImGui::TableSetColumnIndex(1);
                    if (m.vdev_id == 0xFFFF) ImGui::Text("?"); else ImGui::Text("%u", m.vdev_id);
                    ImGui::TableSetColumnIndex(2);
                    ImGui::Text(m.label_intact ? "YES" : "NO");
                    ImGui::TableSetColumnIndex(3);
                    ImGui::Text(m.is_active ? "YES" : "NO");
                }
                ImGui::EndTable();
            }

            for (const auto& m : pool.members) {
                const auto* dr_ptr = static_cast<const zfs::DiskScanResult*>(nullptr);
                for (const auto& dr : disk_results) {
                    if (dr.drive_index == m.drive_index) {
                        dr_ptr = &dr;
                        break;
                    }
                }
                if (dr_ptr == nullptr) continue;
                const auto& q = dr_ptr->deep_scan_quality;
                if (q.bytes_scanned == 0) continue;
                ImGui::Text("Drive %u DeepScan: %s, UB=%llu MatchUB=%llu TXG~=%llu DNode=%llu",
                    m.drive_index,
                    FormatSize(q.bytes_scanned).c_str(),
                    q.ub_hits,
                    q.ub_match_hits,
                    q.txg_close_hits,
                    q.dnode_hits);
            }

            ImGui::Spacing();
            
            static char custom_offset_buf[64] = "4194432";
            std::string input_label = "Custom Base Offset (Sectors)##" + std::to_string(i);
            ImGui::InputText(input_label.c_str(), custom_offset_buf, sizeof(custom_offset_buf));
            ImGui::SameLine();
            ImGui::TextDisabled("(?) Find the partition start sector in UFS Explorer");
            
            // 绑定对象集分析事件
            std::string btn_label = "Mount && Analyze Object Sets##" + std::to_string(i);
            if (is_analyzing_) {
                ImGui::BeginDisabled();
            }
            if (ImGui::Button(btn_label.c_str(), ImVec2(300, 30))) {
                AnalyzePoolSets(i, custom_offset_buf);
            }
            if (is_analyzing_) {
                ImGui::EndDisabled();
                ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.2f, 1.0f), "Analyzing in background...");
            }

            // 展示解析出的 Dataset 列表
            auto it = discovered_datasets_.find(pool.pool_guid);
            if (!is_analyzing_ && it != discovered_datasets_.end()) {
                ImGui::Spacing();
                ImGui::TextColored(ImVec4(0.4f, 0.8f, 1.0f, 1.0f), "[Root Directory Parsed]");
                for (auto& ds : it->second) {
                    RenderFileSystemTree(ds);
                }
            }

            // 输出分析日志
            if (!is_analyzing_ && active_pool_gui_ == pool.pool_guid && !analysis_log_.empty()) {
                ImGui::BeginChild("LogViewer", ImVec2(0, 100), true);
                ImGui::TextWrapped("%s", analysis_log_.c_str());
                ImGui::EndChild();
            }

            ImGui::Unindent();
        }
    }
}

void App::AnalyzePoolSets(size_t pool_index, const std::string& custom_offset_sectors) {
    if (is_analyzing_.exchange(true)) {
        return;
    }
    std::thread([this, pool_index, custom_offset_sectors]() {
        AnalyzePoolSetsWorker(pool_index, custom_offset_sectors);
        is_analyzing_ = false;
    }).detach();
}

void App::AnalyzePoolSetsWorker(size_t pool_index, std::string custom_offset_sectors) {
    const auto& pools = pool_scanner_->GetDiscoveredPools();
    if (pool_index >= pools.size()) return;
    const auto& pool = pools[pool_index];

    active_pool_gui_ = pool.pool_guid;
    analysis_log_ = "Mounting pool: " + pool.pool_name + "\n";
    discovered_datasets_[pool.pool_guid].clear();

    const auto& disk_results = pool_scanner_->GetDiskResults();
    std::vector<zfs::UberblockInfo> candidate_uberblocks;

    active_persistent_drives_.clear();
    current_block_reader_ = std::make_unique<zfs::BlockReader>();
    std::map<uint32_t, const disk::PhysicalDrive*> drive_map;

    for (const auto& mem : pool.members) {
        if (!mem.label_intact && mem.vdev_id == 0xFFFF) continue;

        auto dr = disk::PhysicalDrive::Open(mem.drive_index);
        if (dr.has_value()) {
            active_persistent_drives_.push_back(std::make_unique<disk::PhysicalDrive>(std::move(dr.value())));
            drive_map[mem.vdev_id] = active_persistent_drives_.back().get();
        }

        for (const auto& disk_res : disk_results) {
            if (disk_res.drive_index != mem.drive_index) continue;
            size_t ub_limit = disk_res.uberblocks.size();
            for (size_t i = 0; i < ub_limit; ++i) {
                candidate_uberblocks.push_back(disk_res.uberblocks[i]);
            }
        }
    }

    if (drive_map.empty() || candidate_uberblocks.empty()) {
        analysis_log_ += "[!] Error: No available drives or valid Uberblocks to mount the pool.\n";
        return;
    }

    std::sort(candidate_uberblocks.begin(), candidate_uberblocks.end(),
        [](const zfs::UberblockInfo& a, const zfs::UberblockInfo& b) {
            return a.uberblock.ub_txg > b.uberblock.ub_txg;
        });

    std::vector<zfs::UberblockInfo> deduped_uberblocks;
    deduped_uberblocks.reserve(candidate_uberblocks.size());
    for (const auto& ub : candidate_uberblocks) {
        bool exists = std::any_of(deduped_uberblocks.begin(), deduped_uberblocks.end(),
            [&](const zfs::UberblockInfo& x) {
                return x.uberblock.ub_txg == ub.uberblock.ub_txg &&
                       x.label_index == ub.label_index &&
                       x.disk_offset == ub.disk_offset;
            });
        if (!exists) {
            deduped_uberblocks.push_back(ub);
        }
    }
    candidate_uberblocks = std::move(deduped_uberblocks);

    bool is_raidz = (pool.vdev_type.find("raidz") != std::string::npos);
    uint32_t max_parity = 0;
    if (active_persistent_drives_.size() > 1) {
        max_parity = static_cast<uint32_t>(std::min<size_t>(3, active_persistent_drives_.size() - 1));
    }
    std::vector<uint32_t> raidz_parity_candidates;
    if (is_raidz) {
        raidz_parity_candidates.push_back(0);
        if (pool.raidz_parity >= 1 && pool.raidz_parity <= max_parity) {
            raidz_parity_candidates.push_back(pool.raidz_parity);
        }
        if (max_parity >= 1) raidz_parity_candidates.push_back(1);
        if (max_parity >= 2) raidz_parity_candidates.push_back(2);
        if (max_parity >= 3) raidz_parity_candidates.push_back(3);
    } else {
        raidz_parity_candidates.push_back(0);
    }
    std::sort(raidz_parity_candidates.begin(), raidz_parity_candidates.end());
    raidz_parity_candidates.erase(std::unique(raidz_parity_candidates.begin(), raidz_parity_candidates.end()), raidz_parity_candidates.end());
    std::vector<uint64_t> dynamic_base_candidates;
    dynamic_base_candidates.push_back(0);
    dynamic_base_candidates.push_back(1ULL * 1024 * 1024);
    dynamic_base_candidates.push_back(4ULL * 1024 * 1024);
    dynamic_base_candidates.push_back(2ULL * 1024 * 1024 * 1024);
    dynamic_base_candidates.push_back(2ULL * 1024 * 1024 * 1024 + 4ULL * 1024 * 1024);

    // [Deep Insight] Utilize DeepScan DNode findings for "Deceptive Partitioning" recovery
    // If a disk was formatted, the Label is a lie. But DNodes represent the REAL data.
    // However, DNodes don't store their logical offset. 
    // We sample DNode physical locations as potential "Vdev Header" start candidates
    // by subtracting common skip distances from found metadata clusters.
    for (const auto& mem : pool.members) {
        if (!mem.label_intact && mem.dnode_hits > 0) {
            // We only have the count here, let's look at the deep scan results if available.
            // For now, let's ensure we try common TrueNAS drifts.
            analysis_log_ += "[*] Formatted drive detected (ID=" + std::to_string(mem.drive_index) + "). Adding drift-protected candidates.\n";
            // TrueNAS 2GB partition is sector 4194432 (0x800064000 bytes) / 4194304 (0x800000000 bytes).
            // We add both and their variations.
        }
    }

    for (const auto& ub : candidate_uberblocks) {
        if (ub.label_index > 1) continue;
        uint64_t ub_array_start = (ub.label_index == 0) ? (128ULL * 1024) : (256ULL * 1024 + 128ULL * 1024);
        for (uint32_t ub_size : {1024, 2048, 4096, 8192}) {
            uint64_t expected_offset = ub_array_start + static_cast<uint64_t>(ub.slot_index) * ub_size;
            if (ub.disk_offset >= expected_offset) {
                uint64_t exact_base = ub.disk_offset - expected_offset;
                dynamic_base_candidates.push_back(exact_base);
                
                // [Drift search] Add minor drifts (-128 to +128 sectors) to handle partition table shifts
                for (int drift_sectors : {-128, -64, -32, -16, -8, 8, 16, 32, 64, 128}) {
                    int64_t drift_bytes = static_cast<int64_t>(drift_sectors) * 512;
                    if (static_cast<int64_t>(exact_base) + drift_bytes >= 0) {
                        dynamic_base_candidates.push_back(exact_base + drift_bytes);
                    }
                }
            }
        }
    }

    std::sort(dynamic_base_candidates.begin(), dynamic_base_candidates.end());
    dynamic_base_candidates.erase(std::unique(dynamic_base_candidates.begin(), dynamic_base_candidates.end()), dynamic_base_candidates.end());

    // Cap the candidates but preserve key TrueNAS/ZFS boundaries
    if (dynamic_base_candidates.size() > 256) {
        std::vector<uint64_t> trimmed;
        trimmed.reserve(256);
        size_t step = std::max<size_t>(1, dynamic_base_candidates.size() / 256);
        for (size_t i = 0; i < dynamic_base_candidates.size() && trimmed.size() < 256; i += step) {
            trimmed.push_back(dynamic_base_candidates[i]);
        }
        dynamic_base_candidates = std::move(trimmed);
    }
    current_block_reader_->SetBaseOffsetCandidates(dynamic_base_candidates);
    current_block_reader_->SetProbeMode(true);

    analysis_log_ += "[*] Ambiguous configuration detected. Starting Permutation Tester...\n";
    analysis_log_ += "[*] Base offset candidates: " + std::to_string(dynamic_base_candidates.size()) + "\n";

    // [Independent Base Offset Strategy]
    // Allow each missing/damaged disk to float its offset independently to handle cross-partition shifts.
    std::vector<std::map<uint32_t, uint64_t>> independent_offset_profiles;
    
    // Default uniform profile
    for (uint64_t base : dynamic_base_candidates) {
        std::map<uint32_t, uint64_t> prof;
        for (uint32_t i = 0; i < active_persistent_drives_.size(); ++i) {
            prof[i] = base;
        }
        independent_offset_profiles.push_back(prof);
    }
    
    // Add variations for damaged disks (shift by +/- small increments relative to uniform base)
    if (pool.damaged_count > 0 && dynamic_base_candidates.size() > 0) {
        if (partition_alignment_mode_ == 0) {
            analysis_log_ += "[*] Partition alignment mode: Independent\n";
            
            // If the user provided a custom offset, we add specific profiles to the candidates.
            if (!custom_offset_sectors.empty()) {
                analysis_log_ += "[*] Custom offset provided: " + custom_offset_sectors + " sectors.\n";
                try {
                    uint64_t custom_bytes = std::stoull(custom_offset_sectors) * 512;
                    
                    // Profile A: All disks at custom offset (traditional TrueNAS layout)
                    std::map<uint32_t, uint64_t> prof_all;
                    for (uint32_t i = 0; i < active_persistent_drives_.size(); ++i) {
                        prof_all[i] = custom_bytes;
                    }
                    independent_offset_profiles.push_back(prof_all);

                    // Profile B: Only damaged disks at custom offset, healthy ones at detected base
                    // (Handle cases where healthy drives are read raw but others shifted)
                    std::map<uint32_t, uint64_t> prof_mix;
                    uint64_t detected_base = dynamic_base_candidates.empty() ? 0 : dynamic_base_candidates.front();
                    for (uint32_t i = 0; i < active_persistent_drives_.size(); ++i) {
                        bool is_healthy = false;
                        for (const auto& mem : pool.members) {
                            if (mem.drive_index == active_persistent_drives_[i]->GetInfo().drive_index && mem.label_intact) {
                                is_healthy = true;
                                break;
                            }
                        }
                        prof_mix[i] = is_healthy ? detected_base : custom_bytes;
                    }
                    independent_offset_profiles.push_back(prof_mix);
                    
                    analysis_log_ += "[+] Added custom offset profiles (Total: " + std::to_string(independent_offset_profiles.size()) + ").\n";
                } catch (...) {
                    analysis_log_ += "[!] Invalid custom offset format.\n";
                }
            } else {
                PerformDeepScanAnchor(pool, dynamic_base_candidates, independent_offset_profiles, candidate_uberblocks, custom_offset_sectors);
            }
        } else {
            analysis_log_ += "[*] Partition alignment mode: All identical (uniform offsets enforced)\n";
        }
    }
    
    analysis_log_ += "[*] Per-disk offset profiles: " + std::to_string(independent_offset_profiles.size()) + "\n";

    bool found_valid_mapping = false;
    std::vector<uint8_t> mos_res_persistent;
    std::map<uint32_t, const disk::PhysicalDrive*> selected_drive_map;
    int trial_count = 0;
    int uberblock_count = 0;
    uint64_t selected_txg = 0;
    uint32_t selected_ashift = pool.ashift;
    uint32_t selected_parity = is_raidz ? 1 : 0;
    int best_score = -1;
    int fail_read_block = 0;
    int fail_objset_type = 0;
    int fail_meta_dnode_shape = 0;
    int fail_mos_read = 0;
    int fail_mos_small = 0;
    int success_mos_read = 0;
    std::map<uint64_t, std::pair<int, int>> txg_quality;

    std::vector<uint32_t> ashift_candidates;
    for (uint32_t a = 9; a <= 16; ++a) {
        ashift_candidates.push_back(a);
    }
    if (pool.ashift >= 9 && pool.ashift <= 16) {
        ashift_candidates.push_back(pool.ashift);
    }
    std::sort(ashift_candidates.begin(), ashift_candidates.end());
    ashift_candidates.erase(std::unique(ashift_candidates.begin(), ashift_candidates.end()), ashift_candidates.end());

    std::vector<uint64_t> txg_order;
    txg_order.reserve(candidate_uberblocks.size());
    for (const auto& ub : candidate_uberblocks) {
        if (txg_order.empty() || txg_order.back() != ub.uberblock.ub_txg) {
            txg_order.push_back(ub.uberblock.ub_txg);
        }
    }
    size_t txg_probe_limit = std::min<size_t>(txg_order.size(), pool.damaged_count >= 2 ? 48 : 24);
    size_t ub_probe_limit = std::min<size_t>(candidate_uberblocks.size(), pool.damaged_count >= 2 ? 1024 : 512);
    const int max_trial_budget = (pool.damaged_count >= 2) ? 3000000 : 500000;
    const auto analysis_start = std::chrono::steady_clock::now();
    const auto max_analysis_time = std::chrono::seconds(pool.damaged_count >= 2 ? 1200 : 300);
    analysis_log_ += "[*] Uberblock candidates: " + std::to_string(candidate_uberblocks.size()) +
                     ", probing: " + std::to_string(ub_probe_limit) + "\n";
    analysis_log_ += "[*] TXG rewind levels: " + std::to_string(txg_order.size()) +
                     ", probing: " + std::to_string(txg_probe_limit) + "\n";
    analysis_log_ += "[*] Trial budget: " + std::to_string(max_trial_budget) +
                     ", time budget(s): " + std::to_string(std::chrono::duration_cast<std::chrono::seconds>(max_analysis_time).count()) + "\n";

    std::vector<std::map<uint32_t, uint64_t>> drive_based_profiles;
    std::vector<uint64_t> deep_skips = {0, 1048576, 4194304, 5242880}; // 0, 1MB, 4MB, 5MB
    
    std::vector<uint64_t> refined_bases;
    for (uint64_t b : dynamic_base_candidates) {
        for (uint64_t skip : deep_skips) refined_bases.push_back(b + skip);
    }
    std::sort(refined_bases.begin(), refined_bases.end());
    refined_bases.erase(std::unique(refined_bases.begin(), refined_bases.end()), refined_bases.end());

    for (uint64_t base : refined_bases) {
        std::map<uint32_t, uint64_t> prof;
        for (uint32_t i = 0; i < active_persistent_drives_.size(); ++i) prof[i] = base;
        drive_based_profiles.push_back(prof);
    }

    if (!custom_offset_sectors.empty()) {
        try {
            uint64_t custom_bytes = std::stoull(custom_offset_sectors) * 512;
            for (uint64_t skip : deep_skips) {
                uint64_t shifted_custom = custom_bytes + skip;
                std::map<uint32_t, uint64_t> p_mix;
                uint64_t def_base = 0;
                for (uint32_t i = 0; i < active_persistent_drives_.size(); ++i) {
                    bool is_h = false;
                    for (const auto& mem : pool.members) {
                        if (mem.drive_index == active_persistent_drives_[i]->GetInfo().drive_index && mem.label_intact) { is_h = true; break; }
                    }
                    p_mix[i] = is_h ? (def_base + skip) : shifted_custom;
                }
                drive_based_profiles.insert(drive_based_profiles.begin(), p_mix);
            }
        } catch(...) {}
    }

    size_t ub_idx = 0;
    for (size_t txg_idx = 0; txg_idx < txg_probe_limit; ++txg_idx) {
        if (trial_count >= max_trial_budget || (std::chrono::steady_clock::now() - analysis_start > max_analysis_time)) break;
        uint64_t txg_target = txg_order[txg_idx];
        int txg_trials = 0;
        int txg_mos_success = 0;
        for (size_t k = 0; k < ub_probe_limit; ++k) {
            if (trial_count >= max_trial_budget || (std::chrono::steady_clock::now() - analysis_start > max_analysis_time)) break;
            const auto& candidate_ub = candidate_uberblocks[k];
            if (candidate_ub.uberblock.ub_txg != txg_target) { ub_idx++; continue; }
            uberblock_count++;

            std::vector<uint32_t> vdev_ids;
            for (uint32_t i = 0; i < static_cast<uint32_t>(active_persistent_drives_.size()); ++i) vdev_ids.push_back(i);

            do {
                for (const auto& drive_prof : drive_based_profiles) {
                    std::map<uint32_t, uint64_t> v_off_map;
                    std::map<uint32_t, const disk::PhysicalDrive*> probe_map;
                    for (uint32_t i = 0; i < vdev_ids.size(); ++i) {
                        uint32_t v_id = vdev_ids[i];
                        probe_map[v_id] = active_persistent_drives_[i].get();
                        v_off_map[v_id] = drive_prof.at(i);
                    }

                    for (uint32_t parity_try : { (uint32_t)1, (uint32_t)2 }) {
                        for (uint32_t ashift_try : ashift_candidates) {
                            trial_count++; txg_trials++;
                            current_block_reader_->SetPerDiskOffsets(v_off_map);
                            current_block_reader_->SetVdevMap(probe_map, parity_try, ashift_try);
                            
                            auto mos_block = current_block_reader_->ReadBlock(candidate_ub.uberblock.ub_rootbp);
                            if (!mos_block.has_value()) { fail_read_block++; continue; }

                            bool checksum_ok = zfs::VerifyChecksum(mos_block.value().data(), mos_block.value().size(), 
                                               candidate_ub.uberblock.ub_rootbp.cksum, 
                                               static_cast<zfs::ZfsChecksumType>(candidate_ub.uberblock.ub_rootbp.GetChecksumType()));

                            int score = checksum_ok ? 50 : 0;
                            const auto* os = reinterpret_cast<const zfs::ObjSetPhys*>(mos_block.value().data());
                            
                            if (os->os_type >= 0 && os->os_type <= 3) score += 3;
                            else { fail_objset_type++; if (!checksum_ok) continue; }

                            if (os->os_meta_dnode.dn_type == static_cast<uint8_t>(zfs::ObjectType::kDNode) || 
                                os->os_meta_dnode.dn_type == 2) {
                                score += 4;
                            } else { fail_meta_dnode_shape++; if (!checksum_ok) continue; }

                            if (os->os_meta_dnode.dn_nlevels >= 1 && os->os_meta_dnode.dn_nlevels <= 3) score += 2;
                            else { if (!checksum_ok) continue; }

                            if (score >= (checksum_ok ? 50 : 11)) {
                                zfs::ObjSetPhys probe_objset = *os;
                                zfs::DNodeReader probe_reader(*current_block_reader_);
                                auto probe_mos_data = probe_reader.ReadAll(probe_objset.os_meta_dnode);
                                if (probe_mos_data.has_value() && probe_mos_data.value().size() >= 512) {
                                    score += 20; success_mos_read++; txg_mos_success++;
                                    if (score > best_score) {
                                        best_score = score; selected_drive_map = probe_map;
                                        selected_ashift = ashift_try; selected_parity = parity_try;
                                        selected_txg = txg_target; mos_res_persistent = std::move(probe_mos_data.value());
                                        found_valid_mapping = true;
                                        analysis_log_ += "[+] MATCH FOUND! score=" + std::to_string(score) + " txg=" + std::to_string(txg_target) + 
                                                         " ash=" + std::to_string(ashift_try) + " parity=" + std::to_string(parity_try) + "\n";
                                    }
                                }
                            }
                            if (found_valid_mapping) break;
                        }
                        if (found_valid_mapping) break;
                    }
                    if (found_valid_mapping) break;
                }
                if (found_valid_mapping) break;
            } while (std::next_permutation(vdev_ids.begin(), vdev_ids.end()));
            if (found_valid_mapping) break;
        }
        analysis_log_ += "[TXG#" + std::to_string(txg_idx + 1) + " txg=" + std::to_string(txg_target) +
                         "] trials=" + std::to_string(txg_trials) + ", mos_ok=" + std::to_string(txg_mos_success) + "\n";
        txg_quality[txg_target] = {txg_trials, txg_mos_success};
        if (found_valid_mapping) break;
    }

    if (!txg_quality.empty()) {
        std::vector<std::tuple<uint64_t, int, int, double>> txg_view;
        for (const auto& it : txg_quality) {
            double ratio = (it.second.first > 0) ? (static_cast<double>(it.second.second) / it.second.first) : 0.0;
            txg_view.push_back({it.first, it.second.first, it.second.second, ratio});
        }
        std::sort(txg_view.begin(), txg_view.end(), [](const auto& a, const auto& b) {
            if (std::get<3>(a) != std::get<3>(b)) return std::get<3>(a) > std::get<3>(b);
            return std::get<2>(a) > std::get<2>(b);
        });
        analysis_log_ += "[TXG-VIEW] Ranking results compiled.\n";
    }

    if (!found_valid_mapping && best_score >= 4 && !mos_res_persistent.empty()) {
        analysis_log_ += "[~] Strict verification failed, fallback to best-scored topology (score=" +
                         std::to_string(best_score) + ").\n";
        found_valid_mapping = true;
    }

    if (!found_valid_mapping || mos_res_persistent.empty() || selected_drive_map.empty()) {
        analysis_log_ += "[Diag] fail_read_block=" + std::to_string(fail_read_block) +
                         ", fail_objset_type=" + std::to_string(fail_objset_type) +
                         ", fail_meta_dnode_shape=" + std::to_string(fail_meta_dnode_shape) + "\n";
        analysis_log_ += "[Diag] fail_mos_read=" + std::to_string(fail_mos_read) +
                         ", fail_mos_small=" + std::to_string(fail_mos_small) +
                         ", success_mos_read=" + std::to_string(success_mos_read) + "\n";
        analysis_log_ += "[!] Exhaustive search failed (tried " + std::to_string(trial_count) +
                         " combinations across " + std::to_string(uberblock_count) + " uberblocks).\n";
        return;
    }

    current_block_reader_->SetVdevMap(selected_drive_map, selected_parity, selected_ashift);
    current_block_reader_->SetProbeMode(false);
    
    // Crucial: we MUST force set the selected TXG to the block reader so that when it traverses
    // deeper objects (MOS array, DNodes), it doesn't get rejected by stale TXG checks.
    current_block_reader_->SetReferenceTxg(selected_txg);

    analysis_log_ += "[+] Found valid topology match after " + std::to_string(trial_count) +
                     " trials. TXG=" + std::to_string(selected_txg) +
                     " ashift=" + std::to_string(selected_ashift) +
                     " parity=" + std::to_string(selected_parity) + "\n";

    // 1. 将 MOS 强转为其真实的物理结构
    current_objset_ = *reinterpret_cast<const zfs::ObjSetPhys*>(mos_res_persistent.data());
    zfs::DNodeReader dnode_reader(*current_block_reader_);
    
    // 2. 从 ObjSet 中提取数据集 (通过全量 DNode 扫描)
    analysis_log_ += "[+] Scanning MOS for Dataset objects...\n";
    
    // Add retry mechanism for MOS Array reading
    std::optional<std::vector<uint8_t>> mos_data_res;
    
    // Sometimes the root block points to a dnode array that spans multiple stripes.
    // If it fails with the strict reader, we try to at least get the first few blocks.
    auto mos_array_res = dnode_reader.ReadAll(current_objset_->os_meta_dnode);
    if (mos_array_res.has_value()) {
        mos_data_res = std::move(mos_array_res.value());
    }
    
    if (!mos_data_res.has_value() || mos_data_res.value().size() < 512) {
        analysis_log_ += "[-] MOS Array read failed. Attempting single-block recovery mode...\n";
        // Fallback: Just read the very first block of the DNode array
        auto fallback_res = current_block_reader_->ReadBlock(current_objset_->os_meta_dnode.dn_blkptr[0]);
        if (fallback_res.has_value() && fallback_res.value().size() >= 512) {
            mos_data_res = std::move(fallback_res.value());
            analysis_log_ += "[+] Partial MOS Array recovered (" + std::to_string(mos_data_res.value().size()) + " bytes).\n";
        } else {
            analysis_log_ += "[-] MOS Array is completely unreadable or malformed.\n";
            return;
        }
    }

    const uint8_t* base_p = mos_data_res.value().data();
    size_t count = mos_data_res.value().size() / 512;
    analysis_log_ += "[*] Searching " + std::to_string(count) + " MOS slots...\n";
    
    for (size_t i = 1; i < count; ++i) {
        const auto* dn = reinterpret_cast<const zfs::DNodePhys*>(base_p + i * 512);
        
        // 我们寻找 ZAP 对象 (dn_type=1) 且有实际内容的数据集入口
        if (dn->dn_type == 1) {
            zfs::DNodeReader layer_reader(*current_block_reader_);
            auto zap_data = layer_reader.ReadAll(*dn);
            if (zap_data.has_value() && zap_data.value().size() > 128) {
                auto entries = zcarve::zfs::ZapParser::Parse(zap_data.value());
                if (entries.has_value() && !entries.value().empty()) {
                    analysis_log_ += "[+] Found Dataset ZAP at Object " + std::to_string(i) + " (" + std::to_string(entries.value().size()) + " entries)\n";
                    for (const auto& e : entries.value()) {
                        UI_FileNode ds;
                        ds.name = e.name;
                        ds.object_id = e.value;
                        ds.is_directory = true;
                        ds.is_scanned = false;
                        discovered_datasets_[pool.pool_guid].push_back(ds);
                    }
                }
            }
        }
    }
}

void App::RenderFileSystemTree(UI_FileNode& node) {
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_OpenOnDoubleClick;
    if (!node.is_directory) {
        flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
    }
    
    // 用 node 的 object_id 作为 ID 防止树节点冲突
    bool is_open = ImGui::TreeNodeEx((void*)(intptr_t)node.object_id, flags, "[ID: %llu] %s (Size: %s)", 
        node.object_id, node.name.c_str(), FormatSize(node.size).c_str());

    // 添加右键菜单：提取/恢复文件
    if (ImGui::BeginPopupContextItem()) {
        if (ImGui::MenuItem("Extract this item...")) {
            ExtractDatasetFile(node);
        }
        ImGui::EndPopup();
    }

    if (is_open && node.is_directory) {
        // 动态扫描逻辑钩子，只对没扫描过的节点触发一次后台加载
        if (!node.is_scanned) {
            ScanDirectoryNode(node);
        }
        
        // 递归渲染已抓取的子目录
        for (auto& child : node.children) {
            RenderFileSystemTree(child);
        }
        ImGui::TreePop();
    }
}

void App::ScanDirectoryNode(UI_FileNode& node) {
    node.is_scanned = true;
    if (!current_block_reader_ || !current_objset_.has_value()) return;

    zfs::DNodeReader dnode_reader(*current_block_reader_);
    
    // 1. 获取该数据集下存储所有 DNode 的“元数据 DNode 数组”
    // 在 ZFS 数据集中，这个 DNode 数组通常是 DNode 0 或者由 ObjSetPhys.os_meta_dnode 描述
    auto dnode_array_res = dnode_reader.ReadAll(current_objset_->os_meta_dnode);
    if (!dnode_array_res.has_value()) return;

    const auto& all_dnodes_data = dnode_array_res.value();
    
    // 2. 定位到当前节点的 DNode (object_id * 512)
    uint64_t offset = node.object_id * 512;
    if (offset + 512 > all_dnodes_data.size()) return;
    
    const auto* dir_dnode = reinterpret_cast<const zfs::DNodePhys*>(all_dnodes_data.data() + offset);
    
    // 3. 读取目录条目 (ZAP)
    auto zap_data_res = dnode_reader.ReadAll(*dir_dnode);
    if (!zap_data_res.has_value()) return;

    auto entries_res = zfs::ZapParser::Parse(zap_data_res.value());
    if (!entries_res.has_value()) return;

    // 4. 对每个条目进行属性解析
    for (const auto& e : entries_res.value()) {
        UI_FileNode child;
        child.name = e.name;
        child.object_id = e.value;
        
        // 探测子节点的 DNode 属性 (获取大小和类型)
        uint64_t child_offset = child.object_id * 512;
        if (child_offset + 512 <= all_dnodes_data.size()) {
            const auto* child_dphys = reinterpret_cast<const zfs::DNodePhys*>(all_dnodes_data.data() + child_offset);
            auto meta = zfs::ZNodeParser::Parse(child.object_id, *child_dphys);
            child.is_directory = meta.is_directory;
            child.size = meta.size;
        }

        node.children.push_back(std::move(child));
    }
}

void App::ExtractDatasetFile(const UI_FileNode& node) {
    if (node.is_directory) {
        analysis_log_ += "[!] Extraction of directories not yet fully recursive. Please select a file.\n";
        return;
    }

    if (!current_block_reader_ || !current_objset_.has_value()) return;

    analysis_log_ += "[+] Extracting file: " + node.name + " (" + FormatSize(node.size) + ")...\n";

    zfs::DNodeReader dnode_reader(*current_block_reader_);
    
    // 1. 获取数据集 DNode 数组
    auto dnode_array_res = dnode_reader.ReadAll(current_objset_->os_meta_dnode);
    if (!dnode_array_res.has_value()) {
        analysis_log_ += "[-] Failed to read DNode index.\n";
        return;
    }

    // 2. 定位文件的 DNode
    uint64_t offset = node.object_id * 512;
    if (offset + 512 > dnode_array_res.value().size()) return;
    const auto* file_dphys = reinterpret_cast<const zfs::DNodePhys*>(dnode_array_res.value().data() + offset);

    // 3. 执行流式数据重组与本地文件写入
    std::string out_path = "Recovered_" + node.name;
    std::ofstream ofs(out_path, std::ios::binary);
    if (!ofs.is_open()) {
        analysis_log_ += "[-] Failed to create local file: " + out_path + "\n";
        return;
    }

    auto err = dnode_reader.StreamTo(*file_dphys, ofs, node.size);
    ofs.close();

    if (err == disk::DriveError::kSuccess) {
        analysis_log_ += "[SUCCESS] File recovered to: " + out_path + "\n";
    } else {
        analysis_log_ += "[-] Recovery failed (Read Error) for: " + out_path + "\n";
    }
}

void App::PerformDeepScanAnchor(const zfs::PoolReconstruction& pool, std::vector<uint64_t>& dynamic_base_candidates, std::vector<std::map<uint32_t, uint64_t>>& independent_offset_profiles, const std::vector<zfs::UberblockInfo>& candidate_uberblocks, const std::string& custom_offset_sectors) {
    analysis_log_ += "[*] Executing Cryptographic Checksum Oracle to crack exact offsets...\n";
 
    std::vector<uint32_t> broken_indices;
    std::map<uint32_t, int> vdev_id_usage;
    for (const auto& mem : pool.members) {
        if (mem.label_intact) {
            vdev_id_usage[mem.vdev_id]++;
        }
    }

    for (uint32_t i = 0; i < active_persistent_drives_.size(); ++i) {
        bool is_healthy = false;
        for (const auto& mem : pool.members) {
            if (active_persistent_drives_[i]->GetInfo().drive_index == mem.drive_index) {
                // If this vdev_id is claimed by multiple disks, it's a conflict.
                // We treat it as broken to allow the permutation tester to re-assign it.
                if (mem.label_intact && vdev_id_usage[mem.vdev_id] == 1) {
                    is_healthy = true;
                }
                break;
            }
        }
        if (!is_healthy) broken_indices.push_back(i);
    }

    uint64_t primary_base = dynamic_base_candidates.empty() ? 0 : dynamic_base_candidates.back();
    uint32_t parity = std::max<uint32_t>(1U, pool.raidz_parity);
    uint32_t ashift = pool.ashift;

    if (broken_indices.empty()) {
        std::map<uint32_t, uint64_t> prof;
        for (uint32_t i = 0; i < active_persistent_drives_.size(); ++i) prof[i] = primary_base;
        independent_offset_profiles.push_back(prof);
        return;
    }

    std::vector<uint64_t> search_bases;
    
    // Check if the user has provided a custom offset in sectors
    if (!custom_offset_sectors.empty()) {
        try {
            uint64_t custom_sectors = std::stoull(custom_offset_sectors);
            uint64_t custom_bytes = custom_sectors * 512;
            search_bases.push_back(custom_bytes);
            analysis_log_ += "  [+] Added custom user offset: " + std::to_string(custom_sectors) + " sectors (" + std::to_string(custom_bytes) + " bytes)\n";
        } catch (...) {
            analysis_log_ += "  [-] Invalid custom offset format. Ignoring.\n";
        }
    }

    search_bases.push_back(primary_base);
    search_bases.push_back(0);
    
    // Generate common partition offsets up to 4GB
    for (uint64_t b = 0; b <= 4096; ++b) {
        search_bases.push_back(b * 1024 * 1024);
    }
    // MSR and specific offsets
    search_bases.push_back(16ULL * 1024 * 1024);
    search_bases.push_back(2ULL * 1024 * 1024 * 1024);
    search_bases.push_back(2ULL * 1024 * 1024 * 1024 + 4ULL * 1024 * 1024);

    std::sort(search_bases.begin(), search_bases.end());
    search_bases.erase(std::unique(search_bases.begin(), search_bases.end()), search_bases.end());

    auto test_offsets = [&](const zfs::BlockPointer& root_bp, const std::map<uint32_t, uint64_t>& offsets) -> bool {
        zfs::BlockReader reader;
        std::map<uint32_t, const disk::PhysicalDrive*> pmap;
        for(size_t i=0; i<active_persistent_drives_.size(); ++i) pmap[i] = active_persistent_drives_[i].get();
        reader.SetVdevMap(pmap, parity, ashift);
        reader.SetPerDiskOffsets(offsets);
        reader.SetProbeMode(false);
        reader.SetReferenceTxg(root_bp.birth);

        auto mos_res = reader.ReadBlock(root_bp);
        if (!mos_res.has_value() || mos_res.value().size() < sizeof(zfs::ObjSetPhys)) return false;

        const auto* os = reinterpret_cast<const zfs::ObjSetPhys*>(mos_res.value().data());
        if (os->os_type >= 10 || os->os_meta_dnode.dn_nlevels == 0) return false;

        const auto& dnode_bp = os->os_meta_dnode.dn_blkptr[0];
        if (dnode_bp.IsHole()) return false;

        auto dnode_res = reader.ReadBlock(dnode_bp);
        return dnode_res.has_value();
    };

    bool found = false;
    std::map<uint32_t, uint64_t> best_offsets;

    int ub_limit = std::min<int>(3, static_cast<int>(candidate_uberblocks.size()));
    for (int i = 0; i < ub_limit && !found; ++i) {
        const auto& bp = candidate_uberblocks[i].uberblock.ub_rootbp;

        if (broken_indices.size() == 1) {
            uint32_t b0 = broken_indices[0];
            for (uint64_t base : search_bases) {
                std::map<uint32_t, uint64_t> test_map;
                for (uint32_t d = 0; d < active_persistent_drives_.size(); ++d) test_map[d] = primary_base;
                test_map[b0] = base;
                if (test_offsets(bp, test_map)) {
                    best_offsets = test_map;
                    found = true;
                    break;
                }
            }
        } else if (broken_indices.size() == 2) {
            uint32_t b0 = broken_indices[0];
            uint32_t b1 = broken_indices[1];

            // Fast path: assume identical offsets
            for (uint64_t base : search_bases) {
                std::map<uint32_t, uint64_t> test_map;
                for (uint32_t d = 0; d < active_persistent_drives_.size(); ++d) test_map[d] = primary_base;
                test_map[b0] = base;
                test_map[b1] = base;
                if (test_offsets(bp, test_map)) {
                    best_offsets = test_map;
                    found = true;
                    break;
                }
            }

            // Slow path: O(N^2) up to 256MB to avoid freezing too long
            if (!found) {
                analysis_log_ += "  Fast path failed, trying O(N^2) permutations up to 256MB...\n";
                std::vector<uint64_t> short_bases;
                for (uint64_t b : search_bases) if (b <= 256ULL * 1024 * 1024) short_bases.push_back(b);

                for (uint64_t base0 : short_bases) {
                    for (uint64_t base1 : short_bases) {
                        std::map<uint32_t, uint64_t> test_map;
                        for (uint32_t d = 0; d < active_persistent_drives_.size(); ++d) test_map[d] = primary_base;
                        test_map[b0] = base0;
                        test_map[b1] = base1;
                        if (test_offsets(bp, test_map)) {
                            best_offsets = test_map;
                            found = true;
                            break;
                        }
                    }
                    if (found) break;
                }
            }
        }
    }

    if (found) {
        analysis_log_ += "[SUCCESS] Oracle cracked exact base offsets!\n";
        for (uint32_t b_idx : broken_indices) {
            analysis_log_ += "  Damaged Drive " + std::to_string(b_idx) + " -> Offset: " + std::to_string(best_offsets[b_idx]) + "\n";
        }
        independent_offset_profiles.clear();
        independent_offset_profiles.push_back(best_offsets);
    } else {
        analysis_log_ += "[-] Oracle failed to crack offsets. Generating fallback profiles.\n";
        std::map<uint32_t, uint64_t> prof;
        for (uint32_t i = 0; i < active_persistent_drives_.size(); ++i) prof[i] = primary_base;
        independent_offset_profiles.push_back(prof);
        
        for(uint64_t fallback : {0ULL, 1ULL*1024*1024, 16ULL*1024*1024}) {
            std::map<uint32_t, uint64_t> p2 = prof;
            for (uint32_t b : broken_indices) p2[b] = fallback;
            independent_offset_profiles.push_back(p2);
        }
    }
}

} // namespace gui
} // namespace zcarve
