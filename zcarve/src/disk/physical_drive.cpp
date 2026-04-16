/**
 * @file physical_drive.cpp
 * @brief Windows 物理磁盘裸数据读取的具体实现
 */

#include "disk/physical_drive.h"

#include <Windows.h>
#include <winioctl.h>
#include <ntddscsi.h>
#include <iostream>
#include <cstdio>

namespace zcarve {
namespace disk {

// ============================================================
// 错误码转字符串
// ============================================================
const char* DriveErrorToString(DriveError err) {
    switch (err) {
    case DriveError::kSuccess:          return "Success";
    case DriveError::kAccessDenied:     return "Access Denied - Run as Administrator";
    case DriveError::kDriveNotFound:    return "Drive Not Found";
    case DriveError::kReadFailed:       return "Read Failed";
    case DriveError::kInvalidParameter: return "Invalid Parameter";
    case DriveError::kUnknown:          return "Unknown Error";
    default:                            return "Undefined Error";
    }
}

// ============================================================
// 析构与移动语义
// ============================================================
PhysicalDrive::~PhysicalDrive() {
    if (handle_ && handle_ != INVALID_HANDLE_VALUE) {
        ::CloseHandle(static_cast<HANDLE>(handle_));
        handle_ = nullptr;
    }
}

PhysicalDrive::PhysicalDrive(PhysicalDrive&& other) noexcept
    : handle_(other.handle_), info_(std::move(other.info_)) {
    other.handle_ = nullptr;
}

PhysicalDrive& PhysicalDrive::operator=(PhysicalDrive&& other) noexcept {
    if (this != &other) {
        if (handle_ && handle_ != INVALID_HANDLE_VALUE) {
            ::CloseHandle(static_cast<HANDLE>(handle_));
        }
        handle_ = other.handle_;
        info_ = std::move(other.info_);
        other.handle_ = nullptr;
    }
    return *this;
}

// ============================================================
// 打开物理磁盘 (只读)
// ============================================================
Result<PhysicalDrive, DriveError> PhysicalDrive::Open(uint32_t drive_index) {
    // 构造设备路径: \\.\PhysicalDriveX
    wchar_t path[64];
    swprintf_s(path, L"\\\\.\\PhysicalDrive%u", drive_index);

    // 以只读、共享读写、无缓冲模式打开
    HANDLE h = ::CreateFileW(
        path,
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_RANDOM_ACCESS,
        nullptr
    );

    if (h == INVALID_HANDLE_VALUE) {
        DWORD err = ::GetLastError();
        if (err == ERROR_ACCESS_DENIED) {
            return Result<PhysicalDrive, DriveError>::Err(DriveError::kAccessDenied);
        }
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
            return Result<PhysicalDrive, DriveError>::Err(DriveError::kDriveNotFound);
        }
        return Result<PhysicalDrive, DriveError>::Err(DriveError::kUnknown);
    }

    PhysicalDrive drive;
    drive.handle_ = static_cast<void*>(h);
    drive.info_.drive_index = drive_index;

    // ----------------------------------------------------------
    // 获取磁盘几何信息 (总大小、扇区大小)
    // ----------------------------------------------------------
    DISK_GEOMETRY_EX geo{};
    DWORD bytes_returned = 0;
    if (::DeviceIoControl(h, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX,
        nullptr, 0, &geo, sizeof(geo), &bytes_returned, nullptr)) {
        drive.info_.total_bytes = static_cast<uint64_t>(geo.DiskSize.QuadPart);
        drive.info_.sector_size = geo.Geometry.BytesPerSector;
    } else {
        // 备选方案：使用基础几何
        DISK_GEOMETRY basic_geo{};
        if (::DeviceIoControl(h, IOCTL_DISK_GET_DRIVE_GEOMETRY,
            nullptr, 0, &basic_geo, sizeof(basic_geo), &bytes_returned, nullptr)) {
            drive.info_.sector_size = basic_geo.BytesPerSector;
            drive.info_.total_bytes =
                static_cast<uint64_t>(basic_geo.Cylinders.QuadPart) *
                basic_geo.TracksPerCylinder *
                basic_geo.SectorsPerTrack *
                basic_geo.BytesPerSector;
        } else {
            // 默认值
            drive.info_.sector_size = 512;
            drive.info_.total_bytes = 0;
        }
    }

    // ----------------------------------------------------------
    // 获取磁盘型号和序列号 (通过 STORAGE_PROPERTY_QUERY)
    // ----------------------------------------------------------
    STORAGE_PROPERTY_QUERY query{};
    query.PropertyId = StorageDeviceProperty;
    query.QueryType = PropertyStandardQuery;

    // 先用足够大的缓冲区接收
    uint8_t buffer[4096]{};
    if (::DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY,
        &query, sizeof(query), buffer, sizeof(buffer), &bytes_returned, nullptr)) {
        
        auto* desc = reinterpret_cast<STORAGE_DEVICE_DESCRIPTOR*>(buffer);

        // 提取型号
        if (desc->ProductIdOffset != 0) {
            const char* model = reinterpret_cast<const char*>(buffer + desc->ProductIdOffset);
            // 将 ANSI 转 wstring
            int len = ::MultiByteToWideChar(CP_ACP, 0, model, -1, nullptr, 0);
            if (len > 0) {
                drive.info_.model_name.resize(len - 1);
                ::MultiByteToWideChar(CP_ACP, 0, model, -1, drive.info_.model_name.data(), len);
            }
        }

        // 提取序列号
        if (desc->SerialNumberOffset != 0) {
            const char* serial = reinterpret_cast<const char*>(buffer + desc->SerialNumberOffset);
            int len = ::MultiByteToWideChar(CP_ACP, 0, serial, -1, nullptr, 0);
            if (len > 0) {
                drive.info_.serial_number.resize(len - 1);
                ::MultiByteToWideChar(CP_ACP, 0, serial, -1, drive.info_.serial_number.data(), len);
            }
        }
    }

    return drive;
}

// ============================================================
// 枚举系统中所有物理磁盘
// ============================================================
std::vector<DriveInfo> PhysicalDrive::EnumerateAll() {
    std::vector<DriveInfo> result;

    // 尝试打开 PhysicalDrive0 到 PhysicalDrive31
    for (uint32_t i = 0; i < 32; ++i) {
        auto drive = Open(i);
        if (drive.has_value()) {
            result.push_back(drive.value().GetInfo());
        }
    }

    return result;
}

// ============================================================
// 从指定字节偏移读取数据
// ============================================================
Result<std::vector<uint8_t>, DriveError> PhysicalDrive::ReadAt(
    uint64_t offset, uint32_t length) const {
    using Ret = Result<std::vector<uint8_t>, DriveError>;

    if (!handle_ || handle_ == INVALID_HANDLE_VALUE) {
        return Ret::Err(DriveError::kInvalidParameter);
    }

    // 校验对齐
    if (offset % info_.sector_size != 0 || length % info_.sector_size != 0) {
        return Ret::Err(DriveError::kInvalidParameter);
    }

    // 设置文件指针到目标偏移
    LARGE_INTEGER li;
    li.QuadPart = static_cast<LONGLONG>(offset);
    if (!::SetFilePointerEx(static_cast<HANDLE>(handle_), li, nullptr, FILE_BEGIN)) {
        return Ret::Err(DriveError::kReadFailed);
    }

    std::vector<uint8_t> result(length);
    if (result.empty()) {
        return Ret::Err(DriveError::kUnknown);
    }

    DWORD bytes_read = 0;
    BOOL success = ::ReadFile(static_cast<HANDLE>(handle_), result.data(), length, &bytes_read, nullptr);
    
    if (!success || bytes_read != length) {
        return Ret::Err(DriveError::kReadFailed);
    }
    return result;
}

// ============================================================
// 从指定扇区号读取若干扇区
// ============================================================
Result<std::vector<uint8_t>, DriveError> PhysicalDrive::ReadSectors(
    uint64_t start_sector, uint32_t sector_count) const {

    uint64_t offset = start_sector * info_.sector_size;
    uint32_t length = sector_count * info_.sector_size;
    return ReadAt(offset, length);
}

} // namespace disk
} // namespace zcarve
