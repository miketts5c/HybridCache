#pragma once

#ifdef _KERNEL_MODE
#include <ntddk.h>
#else
#include <windows.h>
#include <winioctl.h>
#include <stdint.h>
#endif

#define DEVICE_NAME      L"\\Device\\HybridCacheDrv"
#define SYMLINK_NAME     L"\\DosDevices\\HybridCacheDrv"
#define USER_DEVICE_PATH L"\\\\.\\HybridCacheDrv"

// IOCTL коды управления
#define IOCTL_CACHE_SET_CONFIG    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_CACHE_GET_TELEMETRY CTL_CODE(FILE_DEVICE_UNKNOWN, 0x802, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_CACHE_FLUSH_ALL     CTL_CODE(FILE_DEVICE_UNKNOWN, 0x803, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define MAX_STRIPE_DRIVES 4

typedef enum _CACHE_MODE {
    MODE_DISABLED = 0,
    MODE_RAM_TO_NVME = 1,      // Режим 1: Расширение RAM за счет M.2 (LZ4 сжатие)
    MODE_MULTI_STRIPE = 2      // Режим 2: Параллельное чтение с 2-4 дисков
} CACHE_MODE;

#pragma pack(push, 1)
typedef struct _DRIVE_TARGET {
    uint32_t DiskNumber;       // Физический номер диска (0, 1, 2...)
    uint64_t PartitionOffset;  // Смещение в байтах (выровнено по 4096)
    uint64_t AllocatedSize;    // Выделенный объем кэша на этом диске
    uint8_t  IsNvme;           // 1 = M.2 NVMe, 0 = SATA/HDD (для балансировщика)
} DRIVE_TARGET;

typedef struct _CACHE_CONFIG {
    uint32_t     Mode;                 // CACHE_MODE
    uint32_t     RamPoolSizeMB;        // Размер горячего RAM-буфера (МБ)
    uint32_t     ChunkSizeKB;          // Размер блока стрипинга (64, 128, 256 КБ)
    uint32_t     ActiveDriveCount;     // Кол-во дисков в пуле (1..4)
    uint8_t      EnableLz4Compression; // Сжимать страницы перед сбросом на M.2
    DRIVE_TARGET Drives[MAX_STRIPE_DRIVES];
} CACHE_CONFIG;

typedef struct _CACHE_TELEMETRY {
    uint64_t TotalBytesRead;
    uint64_t TotalBytesWritten;
    uint64_t CacheHits;
    uint64_t CacheMisses;
    uint64_t CompressedBytesSaved;
    uint32_t CurrentRamUsedMB;
    uint32_t AvgLatencyMicroseconds;
    uint32_t PerDriveLoadPercent[MAX_STRIPE_DRIVES];
    uint32_t PerDriveLatencyUs[MAX_STRIPE_DRIVES];
    uint8_t  DriverActive;
} CACHE_TELEMETRY;
#pragma pack(pop)
