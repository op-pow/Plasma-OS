/* PlasmaOS - hand-written EFI base types (no SDK, no libc).
 * 64-bit only: UINTN/NativeInt are 64-bit. */
#ifndef PLASMA_EFI_TYPES_H
#define PLASMA_EFI_TYPES_H

typedef unsigned char      UINT8;
typedef unsigned short     UINT16;
typedef unsigned int       UINT32;
typedef unsigned long long UINT64;
typedef signed char        INT8;
typedef signed short       INT16;
typedef signed int         INT32;
typedef signed long long   INT64;
/* Native-width types. On the EFI target LLP64 makes "long long" the natural
 * 64-bit type; on the Linux host we use "long" so that our memcpy/memset
 * signatures match the libc ones the compiler already knows. */
#ifdef PLASMA_HOST
typedef unsigned long      UINTN;
typedef signed long        INTN;
#else
typedef unsigned long long UINTN;
typedef signed long long   INTN;
#endif
typedef char               CHAR8;
typedef unsigned short     CHAR16;
typedef unsigned char      BOOLEAN;

typedef UINTN  EFI_STATUS;
typedef void  *EFI_HANDLE;
typedef void  *EFI_EVENT;
typedef UINT64 EFI_PHYSICAL_ADDRESS;
typedef UINT64 EFI_VIRTUAL_ADDRESS;
typedef UINTN  EFI_TPL;

#define IN
#define OUT
#define OPTIONAL

#ifndef TRUE
#define TRUE  1
#define FALSE 0
#endif

#ifndef NULL
#define NULL ((void *)0)
#endif

#define EFI_SUCCESS 0ULL
#define EFI_ERR     0x8000000000000000ULL
#define EFI_ERROR(s) (((INT64)(s)) < 0)

#define EFI_LOAD_ERROR          (EFI_ERR | 1)
#define EFI_INVALID_PARAMETER   (EFI_ERR | 2)
#define EFI_UNSUPPORTED         (EFI_ERR | 3)
#define EFI_BAD_BUFFER_SIZE     (EFI_ERR | 4)
#define EFI_BUFFER_TOO_SMALL    (EFI_ERR | 5)
#define EFI_NOT_READY           (EFI_ERR | 6)
#define EFI_DEVICE_ERROR        (EFI_ERR | 7)
#define EFI_WRITE_PROTECTED     (EFI_ERR | 8)
#define EFI_OUT_OF_RESOURCES    (EFI_ERR | 9)
#define EFI_VOLUME_CORRUPTED    (EFI_ERR | 10)
#define EFI_VOLUME_FULL         (EFI_ERR | 11)
#define EFI_NO_MEDIA            (EFI_ERR | 12)
#define EFI_MEDIA_CHANGED       (EFI_ERR | 13)
#define EFI_NOT_FOUND           (EFI_ERR | 14)
#define EFI_ACCESS_DENIED       (EFI_ERR | 15)
#define EFI_NO_RESPONSE         (EFI_ERR | 16)
#define EFI_NO_MAPPING          (EFI_ERR | 17)
#define EFI_TIMEOUT             (EFI_ERR | 18)
#define EFI_NOT_STARTED         (EFI_ERR | 19)
#define EFI_ALREADY_STARTED     (EFI_ERR | 20)
#define EFI_ABORTED             (EFI_ERR | 21)
#define EFI_SECURITY_VIOLATION  (EFI_ERR | 26)

typedef struct {
    UINT32 Data1;
    UINT16 Data2;
    UINT16 Data3;
    UINT8  Data4[8];
} EFI_GUID;

typedef struct {
    UINT16 Year;
    UINT8  Month;
    UINT8  Day;
    UINT8  Hour;
    UINT8  Minute;
    UINT8  Second;
    UINT8  Pad1;
    UINT32 Nanosecond;
    INT16  TimeZone;
    UINT8  Daylight;
    UINT8  Pad2;
} EFI_TIME;

typedef struct {
    UINT64 Signature;
    UINT32 Revision;
    UINT32 HeaderSize;
    UINT32 CRC32;
    UINT32 Reserved;
} EFI_TABLE_HEADER;

typedef struct {
    UINT16 ScanCode;
    CHAR16 UnicodeChar;
} EFI_INPUT_KEY;

typedef enum {
    EfiReservedMemoryType,
    EfiLoaderCode,
    EfiLoaderData,
    EfiBootServicesCode,
    EfiBootServicesData,
    EfiRuntimeServicesCode,
    EfiRuntimeServicesData,
    EfiConventionalMemory,
    EfiUnusableMemory,
    EfiACPIReclaimMemory,
    EfiACPIMemoryNVS,
    EfiMemoryMappedIO,
    EfiMemoryMappedIOPortSpace,
    EfiPalCode,
    EfiPersistentMemory,
    EfiMaxMemoryType
} EFI_MEMORY_TYPE;

/* EFI_ALLOCATE_TYPE for AllocatePages */
typedef enum {
    AllocateAnyPages,
    AllocateMaxAddress,
    AllocateAddress,
    MaxAllocateType
} EFI_ALLOCATE_TYPE;

typedef struct {
    UINT32 Type;
    UINT32 Pad;
    EFI_PHYSICAL_ADDRESS PhysicalStart;
    EFI_VIRTUAL_ADDRESS  VirtualStart;
    UINT64 NumberOfPages;
    UINT64 Attribute;
} EFI_MEMORY_DESCRIPTOR;

/* Console colors (foreground) */
enum {
    EFI_BLACK, EFI_BLUE, EFI_GREEN, EFI_CYAN,
    EFI_RED, EFI_MAGENTA, EFI_BROWN, EFI_LIGHTGRAY,
    EFI_DARKGRAY, EFI_LIGHTBLUE, EFI_LIGHTGREEN, EFI_LIGHTCYAN,
    EFI_LIGHTRED, EFI_LIGHTMAGENTA, EFI_YELLOW, EFI_WHITE
};

/* Reset types */
enum { EfiResetCold, EfiResetWarm, EfiResetShutdown, EfiResetPlatformSpecific };

/* File open modes / attributes */
#define EFI_FILE_MODE_READ   0x0000000000000001ULL
#define EFI_FILE_MODE_WRITE  0x0000000000000002ULL
#define EFI_FILE_MODE_CREATE 0x8000000000000000ULL

#define EFI_FILE_READ_ONLY  0x0001ULL
#define EFI_FILE_HIDDEN     0x0002ULL
#define EFI_FILE_SYSTEM     0x0004ULL
#define EFI_FILE_DIRECTORY  0x0010ULL
#define EFI_FILE_ARCHIVE    0x0020ULL

/* LocateHandle search types */
#define AllHandles           0
#define ByRegisterNotify     1
#define ByProtocol           2

#endif /* PLASMA_EFI_TYPES_H */
