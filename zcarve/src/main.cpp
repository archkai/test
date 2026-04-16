/**
 * @file main.cpp
 * @brief ZCarve CLI - ZFS 多盘存储池扫描与恢复工具
 *
 * 类似 Klennet ZFS Recovery 的工作流:
 *   1. 枚举并展示所有物理磁盘
 *   2. 用户选择多块磁盘 (同一池的所有成员盘)
 *   3. 并行扫描所有磁盘的 ZFS 元数据
 *   4. 分析磁盘顺序并重建存储池拓扑
 *
 * 使用方式 (需要管理员权限):
 *   zcarve_cli.exe                     枚举所有磁盘
 *   zcarve_cli.exe scan <N>            扫描单块磁盘
 *   zcarve_cli.exe pool <N> <N> ...    多盘存储池扫描
 */

#include "disk/physical_drive.h"
#include "zfs/vdev_label.h"
#include "zfs/pool_scanner.h"
#include "zfs/types.h"

#include <Windows.h>
#include <iostream>
#include <iomanip>
#include <string>
#include <ctime>
#include <vector>
#include <sstream>

using namespace zcarve;

// 格式化字节大小为人类可读格式
std::string FormatSize(uint64_t bytes) {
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

// 将 wstring 转为 UTF-8 string
std::string WtoUTF8(const std::wstring& ws) {
    if (ws.empty()) return "";
    int size = WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (size <= 0) return "";
    std::string result(size - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), -1, result.data(), size, nullptr, nullptr);
    return result;
}

// 将 Unix 时间戳转为可读字符串
std::string FormatTimestamp(uint64_t ts) {
    if (ts == 0) return "N/A";
    time_t t = static_cast<time_t>(ts);
    struct tm tm_buf;
    localtime_s(&tm_buf, &t);
    char buf[64];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm_buf);
    return buf;
}

// 打印分隔线
void PrintLine(int width = 90) {
    std::cout << std::string(width, '=') << "\n";
}

void PrintDash(int width = 90) {
    std::cout << std::string(width, '-') << "\n";
}

// ============================================================
// 命令: 枚举所有物理磁盘
// ============================================================
void CmdListDrives() {
    PrintLine();
    std::cout << "  ZCarve v0.2.0 - ZFS Recovery Tool\n";
    std::cout << "  Disk Enumeration\n";
    PrintLine();
    std::cout << "\n";

    auto drives = disk::PhysicalDrive::EnumerateAll();
    if (drives.empty()) {
        std::cout << "[!] No physical drives detected. Run as Administrator.\n";
        return;
    }

    std::cout << std::left
              << std::setw(6) << "ID"
              << std::setw(36) << "Model"
              << std::setw(24) << "Serial"
              << std::setw(12) << "Size"
              << std::setw(8) << "Sector"
              << "\n";
    PrintDash();

    for (const auto& d : drives) {
        std::cout << std::left
                  << std::setw(6) << d.drive_index
                  << std::setw(36) << WtoUTF8(d.model_name)
                  << std::setw(24) << WtoUTF8(d.serial_number)
                  << std::setw(12) << FormatSize(d.total_bytes)
                  << std::setw(8) << d.sector_size
                  << "\n";
    }

    std::cout << "\nTotal: " << drives.size() << " drives.\n\n";
    std::cout << "Commands:\n";
    std::cout << "  zcarve_cli scan <ID>              Scan single disk for ZFS\n";
    std::cout << "  zcarve_cli pool <ID> <ID> ...      Multi-disk pool scan\n";
}

// ============================================================
// 命令: 扫描单块磁盘
// ============================================================
void CmdScanDrive(uint32_t drive_index) {
    PrintLine();
    std::cout << "  ZCarve v0.2.0 - Single Disk ZFS Scan\n";
    PrintLine();
    std::cout << "\n";

    std::cout << "[*] Opening PhysicalDrive" << drive_index << " ...\n";

    auto drive_result = disk::PhysicalDrive::Open(drive_index);
    if (!drive_result.has_value()) {
        std::cout << "[!] Failed: "
                  << disk::DriveErrorToString(drive_result.error()) << "\n";
        return;
    }

    auto& drive = drive_result.value();
    const auto& info = drive.GetInfo();

    std::cout << "[+] Disk opened successfully\n";
    std::cout << "    Model:       " << WtoUTF8(info.model_name) << "\n";
    std::cout << "    Serial:      " << WtoUTF8(info.serial_number) << "\n";
    std::cout << "    Size:        " << FormatSize(info.total_bytes) << "\n";
    std::cout << "    Sector Size: " << info.sector_size << " bytes\n\n";

    std::cout << "[*] Scanning 4 Vdev Labels for Uberblocks ...\n";
    zfs::VdevLabelScanner scanner(drive);

    auto uberblocks = scanner.ScanUberblocks();
    if (uberblocks.empty()) {
        std::cout << "\n[!] No valid ZFS Uberblocks found on this disk.\n";
        std::cout << "    The disk may not be ZFS formatted, or Labels are destroyed.\n";
        return;
    }

    std::cout << "[+] Found " << uberblocks.size() << " valid Uberblocks!\n\n";

    size_t show_count = std::min<size_t>(uberblocks.size(), 5);
    std::cout << "Top " << show_count << " Uberblocks (by TXG):\n";
    PrintDash(80);
    std::cout << std::left
              << std::setw(8)  << "Label"
              << std::setw(8)  << "Slot"
              << std::setw(14) << "TXG"
              << std::setw(22) << "Timestamp"
              << std::setw(10) << "Version"
              << std::setw(18) << "Offset"
              << "\n";
    PrintDash(80);

    for (size_t i = 0; i < show_count; ++i) {
        const auto& ub = uberblocks[i];
        std::cout << std::left
                  << "L" << std::setw(7) << ub.label_index
                  << std::setw(8) << ub.slot_index
                  << std::setw(14) << ub.uberblock.ub_txg
                  << std::setw(22) << FormatTimestamp(ub.uberblock.ub_timestamp)
                  << std::setw(10) << ub.uberblock.ub_version
                  << "0x" << std::hex << ub.disk_offset << std::dec
                  << "\n";
    }

    auto pool = scanner.ReadPoolInfo();
    if (pool.has_value()) {
        std::cout << "\n[+] Pool Name: " << pool->pool_name << "\n";
    } else {
        std::cout << "\n[-] Cannot parse pool name (NVList may be corrupted)\n";
    }

    std::cout << "\n[*] Scan complete.\n";
}

// ============================================================
// 命令: 多盘存储池扫描 (核心功能, 类似 Klennet)
// ============================================================
void CmdPoolScan(const std::vector<uint32_t>& drive_indices) {
    PrintLine();
    std::cout << "  ZCarve v0.2.0 - Multi-Disk Pool Scanner\n";
    std::cout << "  (Similar to Klennet ZFS Recovery)\n";
    PrintLine();
    std::cout << "\n";

    // 1. 显示选中的磁盘
    std::cout << "[*] Selected " << drive_indices.size() << " disks for scanning:\n";
    for (auto idx : drive_indices) {
        std::cout << "    - PhysicalDrive" << idx << "\n";
    }
    std::cout << "\n";

    // 2. 创建扫描器并添加磁盘
    zfs::PoolScanner scanner;
    scanner.AddDisks(drive_indices);

    // 3. 设置进度回调
    scanner.SetProgressCallback([](const zfs::ScanProgress& p) {
        std::cout << "\r[" << static_cast<int>(p.percent) << "%] " << p.message
                  << std::string(20, ' ') << std::flush;
    });

    // 4. 启动扫描
    std::cout << "[*] Starting parallel scan...\n\n";
    auto start_time = std::chrono::steady_clock::now();

    bool found = scanner.StartScan();

    auto elapsed = std::chrono::steady_clock::now() - start_time;
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count();

    std::cout << "\n\n";
    PrintDash();
    std::cout << "Scan completed in " << ms << " ms\n\n";

    // 5. 显示每块磁盘的扫描结果
    std::cout << "=== Per-Disk Results ===\n\n";
    std::cout << std::left
              << std::setw(6)  << "ID"
              << std::setw(36) << "Model"
              << std::setw(12) << "Size"
              << std::setw(8)  << "ZFS?"
              << std::setw(10) << "UBlocks"
              << std::setw(14) << "Best TXG"
              << std::setw(16) << "Pool"
              << "\n";
    PrintDash();

    for (const auto& dr : scanner.GetDiskResults()) {
        std::string zfs_status = dr.has_zfs ? "YES" : "NO";
        std::string pool_name = "-";
        uint64_t best_txg = 0;

        if (dr.pool_info.has_value()) {
            pool_name = dr.pool_info->pool_name;
        }
        if (dr.best_uberblock.has_value()) {
            best_txg = dr.best_uberblock->uberblock.ub_txg;
        }

        std::cout << std::left
                  << std::setw(6) << dr.drive_index
                  << std::setw(36) << WtoUTF8(dr.drive_info.model_name)
                  << std::setw(12) << FormatSize(dr.drive_info.total_bytes)
                  << std::setw(8) << zfs_status
                  << std::setw(10) << dr.uberblocks.size()
                  << std::setw(14) << best_txg
                  << std::setw(16) << pool_name
                  << "\n";
    }

    // 6. 显示重建的存储池信息
    std::cout << "\n=== Discovered Pools ===\n\n";

    const auto& pools = scanner.GetDiscoveredPools();
    if (pools.empty()) {
        std::cout << "[!] No ZFS pools discovered.\n";
        std::cout << "    All disks may have been formatted or are not ZFS.\n";
        return;
    }

    for (size_t pi = 0; pi < pools.size(); ++pi) {
        const auto& pool = pools[pi];
        PrintDash(60);
        std::cout << "Pool #" << (pi + 1) << "\n";
        PrintDash(60);
        std::cout << "  Name:           " << pool.pool_name << "\n";
        if (pool.pool_guid != 0) {
            std::cout << "  Pool GUID:      0x" << std::hex << pool.pool_guid << std::dec << "\n";
        }
        if (!pool.vdev_type.empty()) {
            std::cout << "  Vdev Type:      " << pool.vdev_type << "\n";
        }
        std::cout << "  Best TXG:       " << pool.best_txg << "\n";
        std::cout << "  Best Timestamp: " << FormatTimestamp(pool.best_timestamp) << "\n";
        std::cout << "  Total Members:  " << pool.members.size() << "\n";
        std::cout << "  Healthy Disks:  " << pool.healthy_count << "\n";
        std::cout << "  Damaged Disks:  " << pool.damaged_count << "\n";
        if (pool.missing_count > 0) {
            std::cout << "  Missing Disks:  " << pool.missing_count << "\n";
        }

        std::cout << "\n  Member Disks:\n";
        std::cout << "  " << std::left
                  << std::setw(6) << "ID"
                  << std::setw(10) << "VdevPos"
                  << std::setw(12) << "Label OK?"
                  << std::setw(10) << "Active?"
                  << "\n";
        std::cout << "  " << std::string(38, '-') << "\n";

        for (const auto& m : pool.members) {
            std::cout << "  " << std::left
                      << std::setw(6)  << m.drive_index
                      << std::setw(10) << (m.vdev_id == 0xFFFF ? "?" : std::to_string(m.vdev_id))
                      << std::setw(12) << (m.label_intact ? "YES" : "NO")
                      << std::setw(10) << (m.is_active ? "YES" : "NO")
                      << "\n";
        }

        // 健康状态判断
        std::cout << "\n  Status: ";
        if (pool.damaged_count == 0 && pool.missing_count == 0) {
            std::cout << "[HEALTHY] All disks have valid ZFS Labels.\n";
        } else if (pool.healthy_count > 0) {
            std::cout << "[DEGRADED] " << pool.damaged_count << " disk(s) have damaged/missing Labels.\n";
            std::cout << "           Data recovery may be possible via Label reconstruction.\n";
        } else {
            std::cout << "[CRITICAL] No disks with valid ZFS Labels found.\n";
            std::cout << "           Deep scan (Phase 4) required for recovery attempts.\n";
        }
        std::cout << "\n";
    }
}

// ============================================================
// 主入口
// ============================================================
int main(int argc, char* argv[]) {
    // 设置控制台输出 UTF-8
    SetConsoleOutputCP(65001);

    if (argc < 2) {
        CmdListDrives();
        return 0;
    }

    std::string cmd = argv[1];

    if (cmd == "scan" && argc >= 3) {
        // 单盘扫描
        try {
            uint32_t index = std::stoul(argv[2]);
            CmdScanDrive(index);
        } catch (...) {
            std::cout << "[!] Invalid disk ID: " << argv[2] << "\n";
            return 1;
        }
    } else if (cmd == "pool" && argc >= 3) {
        // 多盘存储池扫描
        std::vector<uint32_t> indices;
        for (int i = 2; i < argc; ++i) {
            try {
                indices.push_back(std::stoul(argv[i]));
            } catch (...) {
                std::cout << "[!] Invalid disk ID: " << argv[i] << "\n";
                return 1;
            }
        }
        CmdPoolScan(indices);
    } else {
        std::cout << "ZCarve v0.2.0 - ZFS Recovery Tool\n\n";
        std::cout << "Usage:\n";
        std::cout << "  zcarve_cli.exe                     List all disks\n";
        std::cout << "  zcarve_cli.exe scan <ID>            Scan single disk\n";
        std::cout << "  zcarve_cli.exe pool <ID> <ID> ...   Multi-disk pool scan\n";
        return 1;
    }

    return 0;
}
