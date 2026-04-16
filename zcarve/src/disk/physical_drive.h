#pragma once
/**
 * @file physical_drive.h
 * @brief Windows 物理磁盘裸数据读取模块
 *
 * 通过 Win32 API (CreateFileW / ReadFile / DeviceIoControl)
 * 绕过文件系统层，直接访问 \\.\PhysicalDriveX 的原始扇区数据。
 */

#include <cstdint>
#include <string>
#include <vector>
#include <memory>
#include <optional>
#include <variant>

namespace zcarve {
namespace disk {

/// 轻量级 Result 类型 (兼容 MSVC 2019, 替代 C++23 std::expected)
template<typename T, typename E>
class Result {
public:
    Result(T val) : data_(std::move(val)) {}
    Result(E err, bool) : data_(std::move(err)) {}
    bool has_value() const { return std::holds_alternative<T>(data_); }
    T& value() { return std::get<T>(data_); }
    const T& value() const { return std::get<T>(data_); }
    E error() const { return std::get<E>(data_); }
    static Result Ok(T val) { return Result(std::move(val)); }
    static Result Err(E err) { return Result(std::move(err), true); }
private:
    std::variant<T, E> data_;
};

/// 磁盘基本信息
struct DriveInfo {
    uint32_t    drive_index;      // 物理磁盘编号 (0, 1, 2, ...)
    std::wstring model_name;      // 磁盘型号
    std::wstring serial_number;   // 序列号
    uint64_t    total_bytes;      // 磁盘总字节数
    uint32_t    sector_size;      // 物理扇区大小 (通常 512 或 4096)
};

/// 错误类型枚举
enum class DriveError {
    kSuccess = 0,
    kAccessDenied,         // 权限不足 (需要管理员)
    kDriveNotFound,        // 磁盘不存在
    kReadFailed,           // 读取失败
    kInvalidParameter,     // 参数错误
    kUnknown,              // 未知错误
};

/// 将 DriveError 转换为可读字符串
const char* DriveErrorToString(DriveError err);

/**
 * @class PhysicalDrive
 * @brief 封装 Windows 物理磁盘的底层只读访问
 *
 * 使用示例:
 *   auto drive = PhysicalDrive::Open(0);   // 打开 \\.\PhysicalDrive0
 *   if (drive) {
 *       auto data = drive->ReadSectors(0, 1);  // 读取第0扇区
 *   }
 */
class PhysicalDrive {
public:
    ~PhysicalDrive();

    // 禁止拷贝，允许移动
    PhysicalDrive(const PhysicalDrive&) = delete;
    PhysicalDrive& operator=(const PhysicalDrive&) = delete;
    PhysicalDrive(PhysicalDrive&& other) noexcept;
    PhysicalDrive& operator=(PhysicalDrive&& other) noexcept;

    /**
     * @brief 打开指定编号的物理磁盘 (只读模式)
     * @param drive_index 磁盘编号 (对应 \\.\PhysicalDriveX)
     * @return 成功返回 PhysicalDrive 实例，失败返回 DriveError
     * @note 必须以管理员权限运行
     */
    static Result<PhysicalDrive, DriveError> Open(uint32_t drive_index);

    /**
     * @brief 枚举系统中所有物理磁盘
     * @return 磁盘信息列表
     */
    static std::vector<DriveInfo> EnumerateAll();

    /**
     * @brief 从指定字节偏移处读取数据
     * @param offset  起始字节偏移 (必须是扇区大小的整数倍)
     * @param length  读取字节数 (必须是扇区大小的整数倍)
     * @return 成功返回数据缓冲区，失败返回 DriveError
     */
    Result<std::vector<uint8_t>, DriveError> ReadAt(uint64_t offset, uint32_t length) const;

    /**
     * @brief 从指定扇区号读取若干扇区
     * @param start_sector  起始扇区号 (从 0 开始)
     * @param sector_count  要读取的扇区数
     * @return 成功返回数据缓冲区，失败返回 DriveError
     */
    Result<std::vector<uint8_t>, DriveError> ReadSectors(
        uint64_t start_sector, uint32_t sector_count) const;

    /// 获取磁盘信息
    const DriveInfo& GetInfo() const { return info_; }

    /// 获取扇区大小
    uint32_t GetSectorSize() const { return info_.sector_size; }

    /// 获取磁盘总大小
    uint64_t GetTotalBytes() const { return info_.total_bytes; }

private:
    PhysicalDrive() = default;

    void*       handle_ = nullptr;     // HANDLE, 使用 void* 避免头文件引入 windows.h
    DriveInfo   info_{};
};

} // namespace disk
} // namespace zcarve
