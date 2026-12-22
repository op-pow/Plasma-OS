/* PlasmaOS setup: UEFI-shell-only disk installer.
 *
 * Scans physical disks exposed by EFI_BLOCK_IO_PROTOCOL, shows model + sizes,
 * lets the user pick one, creates a 1 GiB GPT EFI System Partition with FAT32
 * + EFI/BOOT/BOOTX64.EFI, and adds a UEFI BootXXXX entry.
 */
#include "plasma.h"

#define PACKED __attribute__((packed))
#define SETUP_MAX_DISKS 16
#define SETUP_MAX_PARTS 128

typedef UINT64 EFI_LBA;

typedef struct {
    UINT32  MediaId;
    BOOLEAN RemovableMedia;
    BOOLEAN MediaPresent;
    BOOLEAN LogicalPartition;
    BOOLEAN ReadOnly;
    BOOLEAN WriteCaching;
    UINT32  BlockSize;
    UINT32  IoAlign;
    UINT64  LastBlock;
    UINT64  LowestAlignedLba;
    UINT32  LogicalBlocksPerPhysicalBlock;
    UINT32  OptimalTransferLengthGranularity;
} EFI_BLOCK_IO_MEDIA;

typedef struct _SETUP_BLOCK_IO {
    UINT64 Revision;
    EFI_BLOCK_IO_MEDIA *Media;
    EFI_STATUS (*Reset)(struct _SETUP_BLOCK_IO *This, BOOLEAN ExtendedVerification);
    EFI_STATUS (*ReadBlocks)(struct _SETUP_BLOCK_IO *This, UINT32 MediaId, EFI_LBA Lba,
                             UINTN BufferSize, void *Buffer);
    EFI_STATUS (*WriteBlocks)(struct _SETUP_BLOCK_IO *This, UINT32 MediaId, EFI_LBA Lba,
                              UINTN BufferSize, void *Buffer);
    EFI_STATUS (*FlushBlocks)(struct _SETUP_BLOCK_IO *This);
} EFI_BLOCK_IO_PROTOCOL;

typedef struct {
    UINT8  Type;
    UINT8  SubType;
    UINT16 Length;
} PACKED DP_NODE;

typedef struct {
    DP_NODE Header;
    UINT32  PartitionNumber;
    UINT64  PartitionStart;
    UINT64  PartitionSize;
    UINT8   Signature[16];
    UINT8   MBRType;
    UINT8   SignatureType;
} PACKED HD_DP;

typedef struct {
    UINT32 Attributes;
    UINT32 IoAlign;
} EFI_ATA_PASS_THRU_MODE;

typedef struct {
    UINT8 Reserved1[2];
    UINT8 AtaCommand;
    UINT8 AtaFeatures;
    UINT8 AtaSectorNumber;
    UINT8 AtaCylinderLow;
    UINT8 AtaCylinderHigh;
    UINT8 AtaDeviceHead;
    UINT8 AtaSectorNumberExp;
    UINT8 AtaCylinderLowExp;
    UINT8 AtaCylinderHighExp;
    UINT8 AtaFeaturesExp;
    UINT8 AtaSectorCount;
    UINT8 AtaSectorCountExp;
    UINT8 Reserved2[6];
} EFI_ATA_COMMAND_BLOCK;

typedef struct {
    UINT8 Reserved1[2];
    UINT8 AtaStatus;
    UINT8 AtaError;
    UINT8 AtaSectorNumber;
    UINT8 AtaCylinderLow;
    UINT8 AtaCylinderHigh;
    UINT8 AtaDeviceHead;
    UINT8 AtaSectorNumberExp;
    UINT8 AtaCylinderLowExp;
    UINT8 AtaCylinderHighExp;
    UINT8 Reserved2;
    UINT8 AtaSectorCount;
    UINT8 AtaSectorCountExp;
    UINT8 Reserved3[6];
} EFI_ATA_STATUS_BLOCK;

typedef struct {
    EFI_ATA_STATUS_BLOCK *Asb;
    EFI_ATA_COMMAND_BLOCK *Acb;
    UINT64 Timeout;
    void *InDataBuffer;
    void *OutDataBuffer;
    UINT32 InTransferLength;
    UINT32 OutTransferLength;
    UINT8 Protocol;
    UINT8 Length;
} EFI_ATA_PASS_THRU_COMMAND_PACKET;

typedef struct _SETUP_ATA_PASS_THRU EFI_ATA_PASS_THRU_PROTOCOL;
struct _SETUP_ATA_PASS_THRU {
    EFI_ATA_PASS_THRU_MODE *Mode;
    EFI_STATUS (*PassThru)(EFI_ATA_PASS_THRU_PROTOCOL *This, UINT16 Port, UINT16 PortMultiplierPort,
                           EFI_ATA_PASS_THRU_COMMAND_PACKET *Packet, EFI_EVENT Event);
    EFI_STATUS (*GetNextPort)(EFI_ATA_PASS_THRU_PROTOCOL *This, UINT16 *Port);
    EFI_STATUS (*GetNextDevice)(EFI_ATA_PASS_THRU_PROTOCOL *This, UINT16 Port, UINT16 *PortMultiplierPort);
    EFI_STATUS (*BuildDevicePath)(EFI_ATA_PASS_THRU_PROTOCOL *This, UINT16 Port, UINT16 PortMultiplierPort,
                                  DP_NODE **DevicePath);
    EFI_STATUS (*GetDevice)(EFI_ATA_PASS_THRU_PROTOCOL *This, DP_NODE *DevicePath,
                            UINT16 *Port, UINT16 *PortMultiplierPort);
    EFI_STATUS (*ResetPort)(EFI_ATA_PASS_THRU_PROTOCOL *This, UINT16 Port);
    EFI_STATUS (*ResetDevice)(EFI_ATA_PASS_THRU_PROTOCOL *This, UINT16 Port, UINT16 PortMultiplierPort);
};

typedef struct {
    char sig[8];
    UINT32 revision;
    UINT32 header_size;
    UINT32 header_crc;
    UINT32 reserved;
    UINT64 my_lba;
    UINT64 alt_lba;
    UINT64 first_usable;
    UINT64 last_usable;
    EFI_GUID disk_guid;
    UINT64 part_entry_lba;
    UINT32 num_entries;
    UINT32 entry_size;
    UINT32 entries_crc;
} PACKED GPT_HEADER;

typedef struct {
    EFI_GUID type_guid;
    EFI_GUID unique_guid;
    UINT64 start;
    UINT64 end;
    UINT64 attrs;
    CHAR16 name[36];
} PACKED GPT_ENTRY;

typedef struct {
    EFI_HANDLE handle;
    EFI_BLOCK_IO_PROTOCOL *bio;
    DP_NODE *dp;
    UINT64 total;
    UINT64 used;
    UINT64 free_bytes;
    int is_gpt;
    char model[64];
} SETUP_DISK;

typedef struct {
    UINT64 start, end;
} PART_RANGE;

typedef struct {
    UINT32 entry_no;       /* 1-based GPT partition entry index */
    UINT64 start, end;
    EFI_GUID type_guid;
    char name[80];
    char type_name[48];
    char fs[16];
    char label[16];
    int fat32;
} SETUP_PART;

static const EFI_GUID gSetupBlockIoGuid = {
    0x964E5B21, 0x6459, 0x11D2, { 0x8E, 0x39, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B }
};
static const EFI_GUID gSetupDevicePathGuid = {
    0x09576E91, 0x6D3F, 0x11D2, { 0x8E, 0x39, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B }
};
static const EFI_GUID gSetupAtaPassThruGuid = {
    0x1D3DE7F0, 0x0807, 0x424F, { 0xAA, 0x69, 0x11, 0xA5, 0x4E, 0x19, 0xA4, 0x6F }
};
static const EFI_GUID gSetupGlobalVarGuid = {
    0x8BE4DF61, 0x93CA, 0x11D2, { 0xAA, 0x0D, 0x00, 0xE0, 0x98, 0x03, 0x2B, 0x8C }
};
static const EFI_GUID gEspGuid = {
    0xC12A7328, 0xF81F, 0x11D2, { 0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B }
};
static const EFI_GUID gMsBasicGuid = {
    0xEBD0A0A2, 0xB9E5, 0x4433, { 0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7 }
};
static const EFI_GUID gMsReservedGuid = {
    0xE3C9E316, 0x0B5C, 0x4DB8, { 0x81, 0x7D, 0xF9, 0x2D, 0xF0, 0x02, 0x15, 0xAE }
};
static const EFI_GUID gMsRecoveryGuid = {
    0xDE94BBA4, 0x06D1, 0x4D40, { 0xA1, 0x6A, 0xBF, 0xD5, 0x01, 0x79, 0xD6, 0xAC }
};
static const EFI_GUID gLinuxFsGuid = {
    0x0FC63DAF, 0x8483, 0x4772, { 0x8E, 0x79, 0x3D, 0x69, 0xD8, 0x47, 0x7D, 0xE4 }
};
static const EFI_GUID gLinuxSwapGuid = {
    0x0657FD6D, 0xA4AB, 0x43C4, { 0x84, 0xE5, 0x09, 0x33, 0xC8, 0x4B, 0x4F, 0x4F }
};

static UINT8 setup_io[32768] __attribute__((aligned(4096)));
static UINT8 setup_sec[4096] __attribute__((aligned(4096)));
static SETUP_DISK setup_disks[SETUP_MAX_DISKS];

static int mem_is_zero(const void *p, UINTN n)
{
    const UINT8 *b = (const UINT8 *)p;
    for (UINTN i = 0; i < n; i++) if (b[i]) return 0;
    return 1;
}

static UINT64 align_up_u64(UINT64 v, UINT64 a)
{
    return (v + a - 1) / a * a;
}

static UINT16 get16(const UINT8 *p)
{
    return (UINT16)((UINT16)p[0] | ((UINT16)p[1] << 8));
}

static void put16(UINT8 *p, UINT16 v)
{
    p[0] = (UINT8)(v & 0xFF);
    p[1] = (UINT8)(v >> 8);
}

static void put32(UINT8 *p, UINT32 v)
{
    p[0] = (UINT8)(v & 0xFF);
    p[1] = (UINT8)((v >> 8) & 0xFF);
    p[2] = (UINT8)((v >> 16) & 0xFF);
    p[3] = (UINT8)((v >> 24) & 0xFF);
}

static UINT32 get32(const UINT8 *p)
{
    return (UINT32)p[0] | ((UINT32)p[1] << 8) | ((UINT32)p[2] << 16) | ((UINT32)p[3] << 24);
}

static void setup_fmt_size(UINT64 bytes, char *out, UINTN cap)
{
    static const char *units[] = { "B", "KB", "MB", "GB", "TB", "PB" };
    int u = 0;
    UINT64 unit = 1;

    while (u < 5 && bytes >= unit * 1024ULL) { unit *= 1024ULL; u++; }
    UINT64 scaled = unit == 1 ? bytes * 100ULL : (bytes * 100ULL + unit / 2) / unit;
    UINT64 whole = scaled / 100ULL;
    UINT64 frac = scaled % 100ULL;

    if (unit == 1) plasma_snprintf(out, cap, "%llu %s", whole, units[u]);
    else plasma_snprintf(out, cap, "%llu.%02llu %s", whole, frac, units[u]);
}

static int setup_is_boot_disk(SETUP_DISK *d)
{
    DP_NODE *bdp = NULL;
    if (!g.boot_device) return 0;
    if (EFI_ERROR(g.bs->HandleProtocol(g.boot_device, (EFI_GUID *)&gSetupDevicePathGuid,
                                       (void **)&bdp)) || !bdp) return 0;
    /* compare nodes until the disk device path ends */
    DP_NODE *a = d->dp, *b = bdp;
    UINTN offa = 0, offb = 0;
    for (int guard = 0; guard < 64; guard++) {
        DP_NODE *na = (DP_NODE *)((UINT8 *)a + offa);
        if (na->Type == 0x7F && na->SubType == 0xFF) return 1;
        if (na->Length < 4) return 0;
        DP_NODE *nb = (DP_NODE *)((UINT8 *)b + offb);
        if (nb->Type == 0x7F && nb->SubType == 0xFF) return 0;
        if (nb->Length != na->Length ||
            memcmp(na, nb, na->Length) != 0) return 0;
        offa += na->Length;
        offb += nb->Length;
        if (offa > 4096 || offb > 4096) return 0;
    }
    return 0;
}

static int setup_disk_read(EFI_BLOCK_IO_PROTOCOL *bio, UINT64 lba, UINT64 sectors, void *out)
{
    UINT8 *p = (UINT8 *)out;
    while (sectors) {
        UINT64 max_chunk = sizeof setup_io / bio->Media->BlockSize;
        if (!max_chunk) return 0;
        UINT64 chunk = sectors > max_chunk ? max_chunk : sectors;
        EFI_STATUS st = bio->ReadBlocks(bio, bio->Media->MediaId, lba,
                                        (UINTN)(chunk * bio->Media->BlockSize), setup_io);
        if (EFI_ERROR(st)) return 0;
        memcpy(p, setup_io, (UINTN)(chunk * bio->Media->BlockSize));
        p += chunk * bio->Media->BlockSize;
        lba += chunk;
        sectors -= chunk;
    }
    return 1;
}

static int setup_disk_write(EFI_BLOCK_IO_PROTOCOL *bio, UINT64 lba, UINT64 sectors, const void *in)
{
    const UINT8 *p = (const UINT8 *)in;
    while (sectors) {
        UINT64 max_chunk = sizeof setup_io / bio->Media->BlockSize;
        if (!max_chunk) return 0;
        UINT64 chunk = sectors > max_chunk ? max_chunk : sectors;
        UINTN bytes = (UINTN)(chunk * bio->Media->BlockSize);
        if (in) memcpy(setup_io, p, bytes);
        else memset(setup_io, 0, bytes);
        EFI_STATUS st = bio->WriteBlocks(bio, bio->Media->MediaId, lba, bytes, setup_io);
        if (EFI_ERROR(st)) return 0;
        if (in) p += bytes;
        lba += chunk;
        sectors -= chunk;
    }
    return 1;
}

static int setup_disk_write_file(EFI_BLOCK_IO_PROTOCOL *bio, UINT64 lba, const UINT8 *data, UINTN len,
                                 UINTN pad_to)
{
    UINTN off = 0;
    while (off < len) {
        UINTN chunk = len - off;
        if (chunk > sizeof setup_io) chunk = sizeof setup_io;
        UINTN sectors = (chunk + 511) / 512;
        memset(setup_io, 0, sizeof setup_io);
        memcpy(setup_io, data + off, chunk);
        EFI_STATUS st = bio->WriteBlocks(bio, bio->Media->MediaId, lba + off / 512,
                                         sectors * 512, setup_io);
        if (EFI_ERROR(st)) return 0;
        off += chunk;
    }
    (void)pad_to;
    return 1;
}

/* ---------------- model names via ATA IDENTIFY ---------------- */

static void ata_trim_copy(const UINT8 *id_words, char *out, UINTN cap)
{
    int k = 0;
    for (int w = 27; w <= 46 && k + 1 < (int)cap; w++) {
        UINT16 word = (UINT16)id_words[w * 2] | ((UINT16)id_words[w * 2 + 1] << 8);
        char hi = (char)(word >> 8);
        char lo = (char)(word & 0xFF);
        if (hi == 0 && lo == 0) break;
        if (k + 1 < (int)cap) out[k++] = (hi >= 32 && hi < 127) ? hi : ' ';
        if (lo && k + 1 < (int)cap) out[k++] = (lo >= 32 && lo < 127) ? lo : ' ';
    }
    while (k > 0 && out[k - 1] == ' ') k--;
    out[k] = 0;
    /* collapse double spaces lightly */
    int w = 0, prev_space = 0;
    for (int i = 0; i < k; i++) {
        if (out[i] == ' ') {
            if (prev_space) continue;
            prev_space = 1;
        } else prev_space = 0;
        out[w++] = out[i];
    }
    out[w] = 0;
}

static int setup_ata_model(SETUP_DISK *d, char *model, UINTN cap)
{
    EFI_HANDLE *handles = NULL;
    UINTN count = 0;
    EFI_STATUS st = g.bs->LocateHandleBuffer(ByProtocol, (EFI_GUID *)&gSetupAtaPassThruGuid,
                                             NULL, &count, &handles);
    if (EFI_ERROR(st)) return 0;

    int found = 0;
    for (UINTN hi = 0; hi < count && !found; hi++) {
        EFI_ATA_PASS_THRU_PROTOCOL *at = NULL;
        if (EFI_ERROR(g.bs->HandleProtocol(handles[hi], (EFI_GUID *)&gSetupAtaPassThruGuid,
                                           (void **)&at)) || !at) continue;
        UINT16 port = 0, pmp = 0;
        if (!at->GetDevice) continue;
        /* find a node in the disk device path that GetDevice understands */
        UINTN off = 0;
        for (int guard = 0; guard < 64 && !found; guard++) {
            DP_NODE *node = (DP_NODE *)((UINT8 *)d->dp + off);
            if (node->Type == 0x7F && node->SubType == 0xFF) break;
            if (node->Length < 4) break;
            port = 0; pmp = 0;
            if (!EFI_ERROR(at->GetDevice(at, node, &port, &pmp))) {
                EFI_ATA_COMMAND_BLOCK acb;
                EFI_ATA_STATUS_BLOCK asb;
                EFI_ATA_PASS_THRU_COMMAND_PACKET pkt;
                memset(&acb, 0, sizeof acb);
                memset(&asb, 0, sizeof asb);
                memset(&pkt, 0, sizeof pkt);
                memset(setup_sec, 0, 512);
                acb.AtaCommand = 0xEC;          /* IDENTIFY DEVICE */
                acb.AtaDeviceHead = 0;
                pkt.Asb = &asb;
                pkt.Acb = &acb;
                pkt.Timeout = 30000000ULL;
                pkt.InDataBuffer = setup_sec;
                pkt.InTransferLength = 512;
                pkt.Protocol = 0x04;            /* PIO data-in */
                pkt.Length = 0x80;              /* bytes */
                st = at->PassThru(at, port, pmp, &pkt, NULL);
                if (!EFI_ERROR(st) || !mem_is_zero(setup_sec, 512)) {
                    ata_trim_copy(setup_sec, model, cap);
                    if (model[0]) found = 1;
                }
            }
            off += node->Length;
            if (off > 4096) break;
        }
    }
    if (handles) g.bs->FreePool(handles);
    return found;
}

/* ---------------- partition tables ---------------- */

static int gpt_header_valid(const GPT_HEADER *h)
{
    return memcmp(h->sig, "EFI PART", 8) == 0 && h->header_size >= 92 &&
           h->header_size <= 512 && h->num_entries > 0 && h->num_entries <= 4096 &&
           h->entry_size >= 128 && h->entry_size <= 512 &&
           h->part_entry_lba != 0 && h->first_usable <= h->last_usable;
}

static int setup_read_partitions(EFI_BLOCK_IO_PROTOCOL *bio, PART_RANGE *parts, int max_parts,
                                 int *nparts, int *is_gpt, GPT_HEADER *gpt_out)
{
    *nparts = 0;
    *is_gpt = 0;
    if (!setup_disk_read(bio, 1, 1, setup_sec)) return 0;
    GPT_HEADER h;
    memcpy(&h, setup_sec, sizeof h);
    if (gpt_header_valid(&h)) {
        *is_gpt = 1;
        if (gpt_out) *gpt_out = h;
        UINT64 bytes = (UINT64)h.num_entries * h.entry_size;
        UINT64 secs = (bytes + 511) / 512;
        if (secs > 512) return 0;
        UINT8 *ents = NULL;
        if (EFI_ERROR(g.bs->AllocatePool(EfiLoaderData, (UINTN)(secs * 512), (void **)&ents)) || !ents)
            return 0;
        if (!setup_disk_read(bio, h.part_entry_lba, secs, ents)) {
            g.bs->FreePool(ents);
            return 0;
        }
        for (UINT32 i = 0; i < h.num_entries && *nparts < max_parts; i++) {
            GPT_ENTRY *e = (GPT_ENTRY *)(ents + (UINT64)i * h.entry_size);
            if (mem_is_zero(&e->type_guid, sizeof e->type_guid)) continue;
            if (e->end < e->start) continue;
            parts[*nparts].start = e->start;
            parts[*nparts].end = e->end;
            (*nparts)++;
        }
        g.bs->FreePool(ents);
        return 1;
    }
    /* MBR? */
    if (!setup_disk_read(bio, 0, 1, setup_sec)) return 0;
    if (setup_sec[510] != 0x55 || setup_sec[511] != 0xAA) return 1; /* blank */
    for (int i = 0; i < 4 && *nparts < max_parts; i++) {
        UINT8 *e = setup_sec + 446 + i * 16;
        UINT8 type = e[4];
        UINT32 start = get32(e + 8);
        UINT32 count = get32(e + 12);
        if (!type || !count) continue;
        parts[*nparts].start = start;
        parts[*nparts].end = (UINT64)start + count - 1;
        (*nparts)++;
    }
    return 1;
}

static int setup_volume_stats(SETUP_DISK *d, UINT64 *used_out, UINT64 *size_out, UINT64 *free_out)
{
    *used_out = *size_out = *free_out = 0;
    EFI_HANDLE *handles = NULL;
    UINTN count = 0;
    EFI_STATUS st = g.bs->LocateHandleBuffer(ByProtocol, (EFI_GUID *)&gEfiSimpleFileSystemGuid,
                                             NULL, &count, &handles);
    if (EFI_ERROR(st)) return 0;

    for (UINTN i = 0; i < count; i++) {
        DP_NODE *vdp = NULL;
        EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *sfs = NULL;
        EFI_FILE_PROTOCOL *root = NULL;
        if (EFI_ERROR(g.bs->HandleProtocol(handles[i], (EFI_GUID *)&gSetupDevicePathGuid,
                                           (void **)&vdp)) || !vdp) continue;
        /* volume path must start with the disk path nodes */
        DP_NODE *a = d->dp, *b = vdp;
        UINTN offa = 0, offb = 0;
        int match = 1;
        for (int guard = 0; guard < 64; guard++) {
            DP_NODE *na = (DP_NODE *)((UINT8 *)a + offa);
            if (na->Type == 0x7F && na->SubType == 0xFF) break;
            if (na->Length < 4) { match = 0; break; }
            DP_NODE *nb = (DP_NODE *)((UINT8 *)b + offb);
            if (nb->Type == 0x7F && nb->SubType == 0xFF) { match = 0; break; }
            if (nb->Length != na->Length || memcmp(na, nb, na->Length) != 0) {
                match = 0; break;
            }
            offa += na->Length; offb += nb->Length;
            if (offa > 4096 || offb > 4096) { match = 0; break; }
        }
        if (!match) continue;
        if (EFI_ERROR(g.bs->HandleProtocol(handles[i], (EFI_GUID *)&gEfiSimpleFileSystemGuid,
                                           (void **)&sfs)) || !sfs) continue;
        if (EFI_ERROR(sfs->OpenVolume(sfs, &root)) || !root) continue;
        UINT8 buf[1024];
        UINTN sz = sizeof buf;
        EFI_GUID info_id = gEfiFileSystemInfoGuid;
        EFI_FILE_SYSTEM_INFO *fsi = (EFI_FILE_SYSTEM_INFO *)buf;
        memset(buf, 0, sizeof buf);
        if (!EFI_ERROR(root->GetInfo(root, &info_id, &sz, buf))) {
            *size_out += fsi->VolumeSize;
            if (fsi->FreeSpace > fsi->VolumeSize) *free_out += 0;
            else *free_out += fsi->FreeSpace;
        }
        root->Close(root);
    }
    if (handles) g.bs->FreePool(handles);
    if (*size_out >= *free_out) *used_out = *size_out - *free_out;
    return 1;
}

static int setup_scan_disks(int max)
{
    EFI_HANDLE *handles = NULL;
    UINTN count = 0;
    EFI_STATUS st = g.bs->LocateHandleBuffer(ByProtocol, (EFI_GUID *)&gSetupBlockIoGuid,
                                             NULL, &count, &handles);
    if (EFI_ERROR(st)) return -1;

    int n = 0;
    for (UINTN i = 0; i < count && n < max; i++) {
        EFI_BLOCK_IO_PROTOCOL *bio = NULL;
        DP_NODE *dp = NULL;
        if (EFI_ERROR(g.bs->HandleProtocol(handles[i], (EFI_GUID *)&gSetupBlockIoGuid,
                                           (void **)&bio)) || !bio || !bio->Media) continue;
        EFI_BLOCK_IO_MEDIA *m = bio->Media;
        if (!m->MediaPresent || m->LogicalPartition || !m->BlockSize) continue;
        if (EFI_ERROR(g.bs->HandleProtocol(handles[i], (EFI_GUID *)&gSetupDevicePathGuid,
                                           (void **)&dp)) || !dp) continue;

        SETUP_DISK *d = &setup_disks[n];
        memset(d, 0, sizeof *d);
        d->handle = handles[i];
        d->bio = bio;
        d->dp = dp;
        d->total = (m->LastBlock + 1) * m->BlockSize;

        d->model[0] = 0;
        (void)setup_ata_model(d, d->model, sizeof d->model);
        if (!d->model[0]) {
            if (m->RemovableMedia) plasma_snprintf(d->model, sizeof d->model, "Removable disk");
            else plasma_snprintf(d->model, sizeof d->model, "Block storage device");
        }

        PART_RANGE parts[SETUP_MAX_PARTS];
        int np = 0, is_gpt = 0;
        GPT_HEADER gh;
        memset(&gh, 0, sizeof gh);
        if (m->BlockSize == 512 &&
            !setup_read_partitions(bio, parts, SETUP_MAX_PARTS, &np, &is_gpt, &gh)) np = 0;
        d->is_gpt = is_gpt;

        UINT64 fs_used = 0, fs_size = 0, fs_free = 0;
        setup_volume_stats(d, &fs_used, &fs_size, &fs_free);
        if (np > 0) {
            UINT64 part_sum = 0;
            for (int k = 0; k < np; k++)
                part_sum += parts[k].end - parts[k].start + 1;
            part_sum *= m->BlockSize;
            UINT64 nonfs = part_sum > fs_size ? part_sum - fs_size : 0;
            UINT64 used = fs_used + nonfs;
            if (used > d->total) used = d->total;
            d->used = used;
            d->free_bytes = d->total - used;
        } else if (fs_size > 0) {
            if (fs_used > d->total) fs_used = d->total;
            d->used = fs_used;
            d->free_bytes = d->total - d->used;
        } else {
            d->used = 0;
            d->free_bytes = d->total;
        }
        n++;
    }
    if (handles) g.bs->FreePool(handles);
    return n;
}

static void setup_rand_guid(EFI_GUID *outg)
{
    UINT8 *b = (UINT8 *)outg;
    static UINT32 state = 0x9E3779B9u;
    EFI_TIME tm;
    memset(&tm, 0, sizeof tm);
    if (g.rt && !EFI_ERROR(g.rt->GetTime(&tm, NULL))) {
        state ^= (UINT32)tm.Year << 16 | tm.Month << 8 | tm.Day;
        state ^= (UINT32)tm.Hour << 24 | tm.Minute << 16 | tm.Second << 8;
    }
    state ^= (UINT32)(UINTN)outg;
    for (int i = 0; i < 16; i++) {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        b[i] = (UINT8)(state >> 16);
    }
    if (outg->Data1 == 0 && outg->Data2 == 0 && outg->Data3 == 0 && mem_is_zero(outg->Data4, 8))
        outg->Data1 = 0x504C534Du; /* PLSM */
}

static void setup_write_boot_sector(UINT8 *bs, UINT64 part_start, UINT32 total_sectors,
                                    UINT32 fat_sectors, const char *label)
{
    memset(bs, 0, 512);
    bs[0] = 0xEB; bs[1] = 0x58; bs[2] = 0x90;
    memcpy(bs + 3, "MSWIN4.1", 8);
    put16(bs + 11, 512);
    bs[13] = 8;             /* sectors per cluster */
    put16(bs + 14, 32);     /* reserved */
    bs[16] = 2;
    put16(bs + 17, 0);
    put16(bs + 19, 0);
    bs[21] = 0xF8;
    put16(bs + 22, 0);
    put16(bs + 24, 63);
    put16(bs + 26, 255);
    put32(bs + 28, (UINT32)part_start);
    put32(bs + 32, total_sectors);
    put32(bs + 36, fat_sectors);
    put16(bs + 40, 0);
    put16(bs + 42, 0);
    put32(bs + 44, 2);      /* root cluster */
    put16(bs + 48, 1);      /* FSInfo */
    put16(bs + 50, 6);      /* backup boot sector */
    bs[64] = 0x80;
    bs[66] = 0x29;
    put32(bs + 67, 0x504C534Du);
    char lab[12];
    memset(lab, ' ', 11);
    for (int i = 0; label && label[i] && i < 11; i++) lab[i] = label[i];
    memcpy(bs + 71, lab, 11);
    memcpy(bs + 82, "FAT32   ", 8);
    bs[510] = 0x55; bs[511] = 0xAA;
}

static void setup_dirent(UINT8 *p, const char name11[11], UINT8 attr, UINT32 cluster,
                         UINT32 size, UINT16 fdate, UINT16 ftime)
{
    memset(p, 0, 32);
    memcpy(p, name11, 11);
    p[11] = attr;
    put16(p + 14, ftime);
    put16(p + 16, fdate);
    put16(p + 18, fdate);
    put16(p + 20, (UINT16)(cluster >> 16));
    put16(p + 22, ftime);
    put16(p + 24, fdate);
    put16(p + 26, (UINT16)(cluster & 0xFFFF));
    put32(p + 28, size);
}

static int setup_format_fat32(EFI_BLOCK_IO_PROTOCOL *bio, UINT64 part_start,
                              const UINT8 *image, UINTN image_size)
{
    const UINT32 total_sectors = 2097152;      /* 1 GiB / 512 */
    const UINT32 reserved = 32;
    const UINT32 spc = 8;
    const UINT32 bytes_per_cluster = spc * 512;
    UINT32 fat_sectors = 1;

    for (;;) {
        UINT32 data = total_sectors - reserved - 2 * fat_sectors;
        UINT32 clusters = data / spc;
        if (clusters >= 65525 && (UINT64)fat_sectors * 128 >= (UINT64)clusters + 2) break;
        fat_sectors++;
        if (fat_sectors > 65536) return 0;
    }
    UINT32 data_sectors = total_sectors - reserved - 2 * fat_sectors;
    UINT32 clusters = data_sectors / spc;
    UINT32 file_clusters = (UINT32)((image_size + bytes_per_cluster - 1) / bytes_per_cluster);
    if (!file_clusters) file_clusters = 1;
    UINT32 used_clusters = 3 + file_clusters;  /* root/EFI/BOOT + file */
    if (used_clusters > clusters) return 0;

    UINT8 bs[512];
    setup_write_boot_sector(bs, part_start, total_sectors, fat_sectors, "PLASMAOS   ");
    if (!setup_disk_write(bio, part_start, 1, bs)) return 0;

    UINT8 fsinfo[512];
    memset(fsinfo, 0, sizeof fsinfo);
    put32(fsinfo, 0x41615252);
    put32(fsinfo + 484, 0x61417272);
    put32(fsinfo + 488, clusters - used_clusters);
    put32(fsinfo + 492, 5 + file_clusters);
    put32(fsinfo + 508, 0xAA550000);
    if (!setup_disk_write(bio, part_start + 1, 1, fsinfo)) return 0;
    if (!setup_disk_write(bio, part_start + 6, 1, bs)) return 0;
    if (!setup_disk_write(bio, part_start + 7, 1, fsinfo)) return 0;

    UINT32 fat_bytes = fat_sectors * 512;
    UINT8 *fat = NULL;
    if (EFI_ERROR(g.bs->AllocatePool(EfiLoaderData, fat_bytes, (void **)&fat)) || !fat) return 0;
    memset(fat, 0, fat_bytes);
    UINT32 *fe = (UINT32 *)fat;
    fe[0] = 0x0FFFFFF8u;
    fe[1] = 0x0FFFFFFFu;
    fe[2] = 0x0FFFFFFFu;  /* root */
    fe[3] = 0x0FFFFFFFu;  /* EFI */
    fe[4] = 0x0FFFFFFFu;  /* BOOT */
    for (UINT32 k = 0; k < file_clusters; k++)
        fe[5 + k] = (k + 1 < file_clusters) ? (6 + k) : 0x0FFFFFFFu;
    int ok = setup_disk_write(bio, part_start + reserved, fat_sectors, fat);
    if (ok) ok = setup_disk_write(bio, part_start + reserved + fat_sectors, fat_sectors, fat);
    g.bs->FreePool(fat);
    if (!ok) return 0;

    EFI_TIME now;
    memset(&now, 0, sizeof now);
    if (g.rt) g.rt->GetTime(&now, NULL);
    UINT16 fdate = (UINT16)((((now.Year >= 1980 ? now.Year - 1980 : 0) & 0x7f) << 9) |
                            ((now.Month & 0x0f) << 5) | (now.Day & 0x1f));
    UINT16 ftime = (UINT16)(((now.Hour & 0x1f) << 11) | ((now.Minute & 0x3f) << 5) |
                            ((now.Second / 2) & 0x1f));

    UINT64 data_lba = part_start + reserved + 2 * fat_sectors;
    UINT8 *dir = NULL;
    if (EFI_ERROR(g.bs->AllocatePool(EfiLoaderData, bytes_per_cluster, (void **)&dir)) || !dir)
        return 0;

    /* root -> EFI */
    memset(dir, 0, bytes_per_cluster);
    setup_dirent(dir, "EFI        ", 0x10, 3, 0, fdate, ftime);
    ok = setup_disk_write(bio, data_lba, spc, dir);
    /* EFI -> BOOT */
    if (ok) {
        memset(dir, 0, bytes_per_cluster);
        setup_dirent(dir, "BOOT       ", 0x10, 4, 0, fdate, ftime);
        ok = setup_disk_write(bio, data_lba + spc, spc, dir);
    }
    /* BOOT -> BOOTX64.EFI */
    if (ok) {
        memset(dir, 0, bytes_per_cluster);
        setup_dirent(dir, "BOOTX64 EFI", 0x20, 5, (UINT32)image_size, fdate, ftime);
        ok = setup_disk_write(bio, data_lba + 2 * spc, spc, dir);
    }
    g.bs->FreePool(dir);
    if (!ok) return 0;

    UINT64 file_lba = data_lba + 3 * spc;
    UINT64 pad_clusters = file_clusters;
    UINTN padded = (UINTN)(pad_clusters * bytes_per_cluster);
    UINT8 *fbuf = NULL;
    if (EFI_ERROR(g.bs->AllocatePool(EfiLoaderData, padded, (void **)&fbuf)) || !fbuf) return 0;
    memset(fbuf, 0, padded);
    memcpy(fbuf, image, image_size);
    ok = setup_disk_write_file(bio, file_lba, fbuf, (padded > image_size ? padded : image_size), 0);
    g.bs->FreePool(fbuf);
    if (!ok) return 0;
    if (bio->FlushBlocks) bio->FlushBlocks(bio);
    return 1;
}

static EFI_STATUS setup_create_gpt_partition(SETUP_DISK *d, UINT64 need,
                                             UINT64 *out_start, int *out_partno, EFI_GUID *out_guid)
{
    EFI_BLOCK_IO_PROTOCOL *bio = d->bio;
    if (bio->Media->BlockSize != 512) return EFI_UNSUPPORTED;
    if (bio->Media->ReadOnly) return EFI_WRITE_PROTECTED;

    GPT_HEADER h;
    if (!setup_disk_read(bio, 1, 1, setup_sec)) return EFI_DEVICE_ERROR;
    memcpy(&h, setup_sec, sizeof h);
    UINT64 disk_last = bio->Media->LastBlock;

    if (!gpt_header_valid(&h)) {
        /* refuse to trash an existing MBR partition table */
        if (!setup_disk_read(bio, 0, 1, setup_sec)) return EFI_DEVICE_ERROR;
        if (setup_sec[510] == 0x55 && setup_sec[511] == 0xAA) {
            for (int i = 0; i < 4; i++)
                if (setup_sec[446 + i * 16 + 4]) return EFI_UNSUPPORTED;
        }

        /* fresh GPT */
        if (disk_last < 128) return EFI_NOT_FOUND;
        UINT64 first_usable = 34;
        UINT64 last_usable = disk_last - 33;
        UINT64 start = align_up_u64(first_usable, 2048);
        if (start < first_usable) start = first_usable;
        if (start > last_usable || need > last_usable - start + 1) {
            start = first_usable;
            if (need > last_usable - start + 1) return EFI_NOT_FOUND;
        }
        GPT_HEADER nh;
        memset(&nh, 0, sizeof nh);
        memcpy(nh.sig, "EFI PART", 8);
        nh.revision = 0x00010000u;
        nh.header_size = 92;
        nh.my_lba = 1;
        nh.alt_lba = disk_last;
        nh.first_usable = first_usable;
        nh.last_usable = last_usable;
        setup_rand_guid(&nh.disk_guid);
        nh.part_entry_lba = 2;
        nh.num_entries = 128;
        nh.entry_size = 128;

        UINT32 entries_bytes = nh.num_entries * nh.entry_size; /* 16384 */
        UINT8 *ents = NULL;
        if (EFI_ERROR(g.bs->AllocatePool(EfiLoaderData, entries_bytes, (void **)&ents)) || !ents)
            return EFI_OUT_OF_RESOURCES;
        memset(ents, 0, entries_bytes);
        GPT_ENTRY *e0 = (GPT_ENTRY *)ents;
        e0->type_guid = gEspGuid;
        setup_rand_guid(&e0->unique_guid);
        e0->start = start;
        e0->end = start + need - 1;
        e0->attrs = 0;
        const char *nm = "PlasmaOS";
        for (int i = 0; nm[i] && i < 36; i++) e0->name[i] = (CHAR16)(UINT8)nm[i];

        UINT32 crc = 0;
        if (EFI_ERROR(g.bs->CalculateCrc32(ents, entries_bytes, &crc))) {
            g.bs->FreePool(ents); return EFI_DEVICE_ERROR;
        }
        nh.entries_crc = crc;
        nh.header_crc = 0;
        if (EFI_ERROR(g.bs->CalculateCrc32(&nh, 92, &nh.header_crc))) {
            g.bs->FreePool(ents); return EFI_DEVICE_ERROR;
        }

        /* protective MBR */
        UINT8 mbr[512];
        memset(mbr, 0, sizeof mbr);
        mbr[446 + 4] = 0xEE;
        put32(mbr + 446 + 8, 1);
        UINT32 prot = (UINT32)(disk_last > 0xFFFFFFFFu ? 0xFFFFFFFFu : disk_last);
        put32(mbr + 446 + 12, prot);
        mbr[510] = 0x55; mbr[511] = 0xAA;
        int ok = setup_disk_write(bio, 0, 1, mbr);
        if (ok) ok = setup_disk_write(bio, 1, 1, &nh);
        if (ok) ok = setup_disk_write(bio, 2, entries_bytes / 512, ents);

        /* backup entries + header at end */
        UINT64 backup_entries_lba = disk_last - (entries_bytes / 512);
        GPT_HEADER bh = nh;
        bh.my_lba = disk_last;
        bh.alt_lba = 1;
        bh.part_entry_lba = backup_entries_lba;
        bh.header_crc = 0;
        if (ok) {
            UINT32 crc2 = 0;
            if (!EFI_ERROR(g.bs->CalculateCrc32(&bh, 92, &crc2))) bh.header_crc = crc2;
            ok = setup_disk_write(bio, backup_entries_lba, entries_bytes / 512, ents);
            if (ok) ok = setup_disk_write(bio, disk_last, 1, &bh);
        }
        EFI_GUID ug = e0->unique_guid;
        g.bs->FreePool(ents);
        if (!ok) return EFI_DEVICE_ERROR;
        if (bio->FlushBlocks) bio->FlushBlocks(bio);
        *out_start = start;
        *out_partno = 1;
        *out_guid = ug;
        return EFI_SUCCESS;
    }

    /* existing GPT: find free entry + gap */
    UINT64 last_lba = h.alt_lba ? h.alt_lba : disk_last;
    UINT32 entries_bytes = h.num_entries * h.entry_size;
    if (entries_bytes > 65536) return EFI_UNSUPPORTED;
    UINT64 secs = (entries_bytes + 511) / 512;
    UINT8 *ents = NULL;
    if (EFI_ERROR(g.bs->AllocatePool(EfiLoaderData, (UINTN)(secs * 512), (void **)&ents)) || !ents)
        return EFI_OUT_OF_RESOURCES;
    memset(ents, 0, (UINTN)(secs * 512));
    if (!setup_disk_read(bio, h.part_entry_lba, secs, ents)) {
        g.bs->FreePool(ents); return EFI_DEVICE_ERROR;
    }

    PART_RANGE ranges[128];
    int nr = 0, slot = -1;
    for (UINT32 i = 0; i < h.num_entries; i++) {
        GPT_ENTRY *e = (GPT_ENTRY *)(ents + (UINT64)i * h.entry_size);
        if (mem_is_zero(&e->type_guid, sizeof e->type_guid)) {
            if (slot < 0) slot = (int)i;
            continue;
        }
        if (e->end < e->start) continue;
        if (nr < 128) { ranges[nr].start = e->start; ranges[nr].end = e->end; nr++; }
    }
    if (slot < 0) {
        g.bs->FreePool(ents); return EFI_VOLUME_FULL;
    }
    /* sort by start */
    for (int i = 1; i < nr; i++) {
        PART_RANGE key = ranges[i];
        int j = i - 1;
        while (j >= 0 && ranges[j].start > key.start) {
            ranges[j + 1] = ranges[j];
            j--;
        }
        ranges[j + 1] = key;
    }
    UINT64 cand = align_up_u64(h.first_usable, 2048);
    if (cand < h.first_usable) cand = h.first_usable;
    UINT64 start = 0;
    int found = 0;
    for (int i = 0; i <= nr; i++) {
        UINT64 gap_end = (i < nr) ? ranges[i].start - 1 : h.last_usable;
        if (cand <= gap_end && gap_end - cand + 1 >= need) {
            start = cand; found = 1; break;
        }
        if (i < nr && ranges[i].end >= cand) {
            UINT64 nxt = ranges[i].end + 1;
            cand = align_up_u64(nxt, 2048);
            if (cand < nxt) cand = nxt;
        }
    }
    if (!found) {
        g.bs->FreePool(ents); return EFI_NOT_FOUND;
    }

    GPT_ENTRY *ne = (GPT_ENTRY *)(ents + (UINT64)slot * h.entry_size);
    memset(ne, 0, h.entry_size);
    ne->type_guid = gEspGuid;
    setup_rand_guid(&ne->unique_guid);
    ne->start = start;
    ne->end = start + need - 1;
    ne->attrs = 0;
    const char *nm = "PlasmaOS";
    for (int i = 0; nm[i] && i < 36; i++) ne->name[i] = (CHAR16)(UINT8)nm[i];

    UINT32 entries_crc = 0;
    if (EFI_ERROR(g.bs->CalculateCrc32(ents, entries_bytes, &entries_crc))) {
        g.bs->FreePool(ents); return EFI_DEVICE_ERROR;
    }
    h.entries_crc = entries_crc;
    h.header_crc = 0;
    if (EFI_ERROR(g.bs->CalculateCrc32(&h, 92, &h.header_crc))) {
        g.bs->FreePool(ents); return EFI_DEVICE_ERROR;
    }
    int ok = setup_disk_write(bio, h.part_entry_lba, secs, ents);
    UINT64 backup_entries_lba = last_lba - secs;
    GPT_HEADER bh = h;
    bh.my_lba = last_lba;
    bh.alt_lba = 1;
    bh.part_entry_lba = backup_entries_lba;
    bh.header_crc = 0;
    if (ok) {
        UINT32 crc2 = 0;
        if (!EFI_ERROR(g.bs->CalculateCrc32(&bh, 92, &crc2))) bh.header_crc = crc2;
        ok = setup_disk_write(bio, h.my_lba, 1, &h);
        if (ok) ok = setup_disk_write(bio, backup_entries_lba, secs, ents);
        if (ok) ok = setup_disk_write(bio, last_lba, 1, &bh);
    }
    *out_guid = ne->unique_guid;
    g.bs->FreePool(ents);
    if (!ok) return EFI_DEVICE_ERROR;
    if (bio->FlushBlocks) bio->FlushBlocks(bio);
    *out_start = start;
    *out_partno = slot + 1;
    return EFI_SUCCESS;
}

/* ---------------- boot entry ---------------- */

static UINTN dp_total_size(DP_NODE *dp)
{
    UINTN off = 0;
    for (int guard = 0; guard < 64; guard++) {
        DP_NODE *n = (DP_NODE *)((UINT8 *)dp + off);
        if (n->Type == 0x7F && n->SubType == 0xFF) return off + 4;
        if (n->Length < 4) return 0;
        off += n->Length;
        if (off > 8192) return 0;
    }
    return 0;
}

static EFI_STATUS setup_add_boot_entry(SETUP_DISK *d, UINT64 part_start, UINT64 part_sectors,
                                       int part_no, EFI_GUID part_guid, UINT16 *boot_num_out)
{
    UINTN base_len = dp_total_size(d->dp);
    if (!base_len || base_len < 4) return EFI_DEVICE_ERROR;
    const CHAR16 *file = U16("\\EFI\\BOOT\\BOOTX64.EFI");
    UINTN file_chars = wstrlen(file);
    UINTN hd_len = sizeof(HD_DP);
    UINTN file_node_len = 4 + (file_chars + 1) * 2;
    UINTN dp_len = (base_len - 4) + hd_len + file_node_len + 4;

    UINT8 *dpbuf = NULL;
    if (EFI_ERROR(g.bs->AllocatePool(EfiLoaderData, dp_len, (void **)&dpbuf)) || !dpbuf)
        return EFI_OUT_OF_RESOURCES;
    memset(dpbuf, 0, dp_len);
    memcpy(dpbuf, d->dp, base_len - 4);
    UINT8 *p = dpbuf + (base_len - 4);

    HD_DP *hd = (HD_DP *)p;
    hd->Header.Type = 4;          /* media */
    hd->Header.SubType = 1;       /* hard drive */
    hd->Header.Length = (UINT16)hd_len;
    hd->PartitionNumber = (UINT32)part_no;
    hd->PartitionStart = part_start;
    hd->PartitionSize = part_sectors;
    memcpy(hd->Signature, &part_guid, 16);
    hd->MBRType = 0x02;           /* GPT */
    hd->SignatureType = 0x02;     /* GUID */
    p += hd_len;

    DP_NODE *fn = (DP_NODE *)p;
    fn->Type = 4;
    fn->SubType = 4;              /* file path */
    fn->Length = (UINT16)file_node_len;
    memcpy(p + 4, file, (file_chars + 1) * 2);
    p += file_node_len;

    DP_NODE *end = (DP_NODE *)p;
    end->Type = 0x7F;
    end->SubType = 0xFF;
    end->Length = 4;

    /* find a free BootXXXX slot */
    UINT16 bootnum = 0xFFFF;
    CHAR16 name[9];
    name[0] = 'B'; name[1] = 'o'; name[2] = 'o'; name[3] = 't'; name[8] = 0;
    for (UINT32 i = 0; i < 0xFFFE; i++) {
        static const CHAR16 hex[] = U16("0123456789ABCDEF");
        name[4] = hex[(i >> 12) & 0xF];
        name[5] = hex[(i >> 8) & 0xF];
        name[6] = hex[(i >> 4) & 0xF];
        name[7] = hex[i & 0xF];
        UINTN sz = 0;
        EFI_STATUS st = g.rt->GetVariable(name, (EFI_GUID *)&gSetupGlobalVarGuid, NULL, &sz, NULL);
        if (st == EFI_NOT_FOUND) { bootnum = (UINT16)i; break; }
    }
    if (bootnum == 0xFFFF) {
        g.bs->FreePool(dpbuf);
        return EFI_OUT_OF_RESOURCES;
    }

    const CHAR16 *desc = U16("PlasmaOS");
    UINTN desc_bytes = (wstrlen(desc) + 1) * 2;
    UINTN opt_size = 4 + 2 + desc_bytes + dp_len;
    UINT8 *opt = NULL;
    if (EFI_ERROR(g.bs->AllocatePool(EfiLoaderData, opt_size, (void **)&opt)) || !opt) {
        g.bs->FreePool(dpbuf);
        return EFI_OUT_OF_RESOURCES;
    }
    memset(opt, 0, opt_size);
    put32(opt, 0x00000001u);       /* LOAD_OPTION_ACTIVE */
    put16(opt + 4, (UINT16)dp_len);
    memcpy(opt + 6, desc, desc_bytes);
    memcpy(opt + 6 + desc_bytes, dpbuf, dp_len);
    g.bs->FreePool(dpbuf);

    EFI_STATUS st = g.rt->SetVariable(name, (EFI_GUID *)&gSetupGlobalVarGuid,
                                     0x00000007u, opt_size, opt);
    g.bs->FreePool(opt);
    if (EFI_ERROR(st)) return st;

    /* prepend to BootOrder so the new install is tried first */
    UINTN order_size = 0;
    EFI_STATUS gs = g.rt->GetVariable(U16("BootOrder"), (EFI_GUID *)&gSetupGlobalVarGuid,
                                      NULL, &order_size, NULL);
    UINT16 *old = NULL;
    if (gs == EFI_BUFFER_TOO_SMALL && order_size > 0) {
        if (!EFI_ERROR(g.bs->AllocatePool(EfiLoaderData, order_size, (void **)&old)) && old) {
            UINTN tmp = order_size;
            if (EFI_ERROR(g.rt->GetVariable(U16("BootOrder"), (EFI_GUID *)&gSetupGlobalVarGuid,
                                            NULL, &tmp, old))) order_size = 0;
        } else order_size = 0;
    } else if (gs == EFI_SUCCESS) {
        order_size = 0; /* unusual, treat as empty */
    } else {
        order_size = 0;
    }
    UINT16 *order = NULL;
    UINTN new_size = order_size + 2;
    if (EFI_ERROR(g.bs->AllocatePool(EfiLoaderData, new_size, (void **)&order)) || !order) {
        if (old) g.bs->FreePool(old);
        return EFI_OUT_OF_RESOURCES;
    }
    order[0] = bootnum;
    if (old && order_size > 0) memcpy(order + 1, old, order_size);
    if (old) g.bs->FreePool(old);
    st = g.rt->SetVariable(U16("BootOrder"), (EFI_GUID *)&gSetupGlobalVarGuid,
                           0x00000007u, new_size, order);
    g.bs->FreePool(order);
    if (EFI_ERROR(st)) return st;
    *boot_num_out = bootnum;
    return EFI_SUCCESS;
}

static int setup_read_self_image(UINT8 **out, UINTN *out_size)
{
    EFI_FILE_PROTOCOL *f = NULL;
    EFI_STATUS st = fs_open_abs(g.root, U16("EFI/BOOT/BOOTX64.EFI"), EFI_FILE_MODE_READ, 0, &f);
    if (EFI_ERROR(st) || !f) return 0;
    UINT8 info[1024];
    UINTN info_sz = sizeof info;
    EFI_GUID id = gEfiFileInfoGuid;
    if (EFI_ERROR(f->GetInfo(f, &id, &info_sz, info))) {
        f->Close(f); return 0;
    }
    EFI_FILE_INFO *fi = (EFI_FILE_INFO *)info;
    UINTN len = (UINTN)fi->FileSize;
    if (!len || len > 16 * 1024 * 1024) { f->Close(f); return 0; }
    UINT8 *buf = NULL;
    if (EFI_ERROR(g.bs->AllocatePool(EfiLoaderData, len, (void **)&buf)) || !buf) {
        f->Close(f); return 0;
    }
    UINTN got = 0;
    while (got < len) {
        UINTN chunk = len - got;
        if (EFI_ERROR(f->Read(f, &chunk, buf + got)) || chunk == 0) break;
        got += chunk;
    }
    f->Close(f);
    if (got != len) { g.bs->FreePool(buf); return 0; }
    *out = buf;
    *out_size = len;
    return 1;
}

static void setup_trim16(CHAR16 *s)
{
    UINTN n = wstrlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' ||
                     s[n - 1] == '\n')) s[--n] = 0;
    UINTN i = 0;
    while (s[i] == ' ' || s[i] == '\t') i++;
    if (i) {
        UINTN j = 0;
        while (s[i]) s[j++] = s[i++];
        s[j] = 0;
    }
}

static int setup_confirm(const char *prompt);

static int setup_guid_eq(const EFI_GUID *a, const EFI_GUID *b)
{
    return memcmp(a, b, sizeof *a) == 0;
}

static const char *setup_type_name(const EFI_GUID *t)
{
    if (setup_guid_eq(t, &gEspGuid)) return "EFI System Partition";
    if (setup_guid_eq(t, &gMsBasicGuid)) return "Microsoft basic data";
    if (setup_guid_eq(t, &gMsReservedGuid)) return "Microsoft reserved";
    if (setup_guid_eq(t, &gMsRecoveryGuid)) return "Windows recovery";
    if (setup_guid_eq(t, &gLinuxFsGuid)) return "Linux filesystem";
    if (setup_guid_eq(t, &gLinuxSwapGuid)) return "Linux swap";
    if (mem_is_zero(t, sizeof *t)) return "Empty";
    return "Unknown partition";
}

static void setup_utf16_ascii(const CHAR16 *w, UINTN wchars, char *out, UINTN cap)
{
    UINTN k = 0;
    for (UINTN i = 0; i < wchars && k + 1 < cap && w[i]; i++) {
        UINT16 c = (UINT16)w[i];
        out[k++] = (c >= 32 && c < 127) ? (char)c : '?';
    }
    while (k > 0 && out[k - 1] == ' ') k--;
    out[k] = 0;
}

static int setup_fat32_label(const UINT8 *bs, char *label, UINTN cap)
{
    if (get16(bs + 11) != 512) return 0;
    UINT32 total = get16(bs + 19);
    if (!total) total = get32(bs + 32);
    UINT32 fatsz = get16(bs + 22);
    if (!fatsz) fatsz = get32(bs + 36);
    if (!total || !fatsz) return 0;
    if (memcmp(bs + 82, "FAT32", 5) != 0) return 0;
    if (label && cap) {
        UINTN k = 0;
        for (int i = 0; i < 11 && k + 1 < cap; i++) {
            char c = (char)bs[71 + i];
            label[k++] = (c >= 32 && c < 127) ? c : '?';
        }
        while (k > 0 && label[k - 1] == ' ') k--;
        label[k] = 0;
    }
    return 1;
}

/* Load GPT header + full partition-entry array. Caller frees *ents. */
static int setup_gpt_load(EFI_BLOCK_IO_PROTOCOL *bio, GPT_HEADER *h, UINT8 **ents, UINT32 *secs_out)
{
    *ents = NULL;
    if (!setup_disk_read(bio, 1, 1, setup_sec)) return 0;
    memcpy(h, setup_sec, sizeof *h);
    if (!gpt_header_valid(h)) return 0;
    UINT64 bytes = (UINT64)h->num_entries * h->entry_size;
    UINT64 secs = (bytes + 511) / 512;
    if (secs == 0 || secs > 512) return 0;
    UINT8 *buf = NULL;
    if (EFI_ERROR(g.bs->AllocatePool(EfiLoaderData, (UINTN)(secs * 512), (void **)&buf)) || !buf)
        return 0;
    memset(buf, 0, (UINTN)(secs * 512));
    if (!setup_disk_read(bio, h->part_entry_lba, secs, buf)) {
        g.bs->FreePool(buf);
        return 0;
    }
    *ents = buf;
    *secs_out = (UINT32)secs;
    return 1;
}

static int setup_list_partitions(SETUP_DISK *d, SETUP_PART *out, int max)
{
    GPT_HEADER h;
    UINT8 *ents = NULL;
    UINT32 secs = 0;
    if (!setup_gpt_load(d->bio, &h, &ents, &secs)) return 0;
    int n = 0;
    for (UINT32 i = 0; i < h.num_entries && n < max; i++) {
        GPT_ENTRY *e = (GPT_ENTRY *)(ents + (UINT64)i * h.entry_size);
        if (mem_is_zero(&e->type_guid, sizeof e->type_guid)) continue;
        if (e->end < e->start) continue;
        SETUP_PART *p = &out[n++];
        memset(p, 0, sizeof *p);
        p->entry_no = i + 1;
        p->start = e->start;
        p->end = e->end;
        p->type_guid = e->type_guid;
        setup_utf16_ascii(e->name, 36, p->name, sizeof p->name);
        const char *tn = setup_type_name(&e->type_guid);
        plasma_snprintf(p->type_name, sizeof p->type_name, "%s", tn);
        if (!p->name[0]) plasma_snprintf(p->name, sizeof p->name, "%s", tn);
        /* probe partition boot sector for FAT32 label */
        if (d->bio->Media->BlockSize == 512 && setup_disk_read(d->bio, e->start, 1, setup_sec)) {
            if (setup_fat32_label(setup_sec, p->label, sizeof p->label)) {
                p->fat32 = 1;
                plasma_snprintf(p->fs, sizeof p->fs, "FAT32");
            }
        }
    }
    g.bs->FreePool(ents);
    return n;
}

/* Update GPThdr + entries after changing one entry's end LBA. */
static EFI_STATUS setup_gpt_shrink_entry(SETUP_DISK *d, UINT32 entry_no, UINT64 new_end)
{
    EFI_BLOCK_IO_PROTOCOL *bio = d->bio;
    GPT_HEADER h;
    UINT8 *ents = NULL;
    UINT32 secs = 0;
    if (!setup_gpt_load(bio, &h, &ents, &secs)) return EFI_DEVICE_ERROR;
    if (entry_no == 0 || entry_no > h.num_entries) {
        g.bs->FreePool(ents); return EFI_INVALID_PARAMETER;
    }
    GPT_ENTRY *e = (GPT_ENTRY *)(ents + (UINT64)(entry_no - 1) * h.entry_size);
    if (mem_is_zero(&e->type_guid, sizeof e->type_guid) || new_end < e->start) {
        g.bs->FreePool(ents); return EFI_INVALID_PARAMETER;
    }
    e->end = new_end;

    UINT32 entries_bytes = h.num_entries * h.entry_size;
    UINT32 ecrc = 0;
    if (EFI_ERROR(g.bs->CalculateCrc32(ents, entries_bytes, &ecrc))) {
        g.bs->FreePool(ents); return EFI_DEVICE_ERROR;
    }
    h.entries_crc = ecrc;
    h.header_crc = 0;
    if (EFI_ERROR(g.bs->CalculateCrc32(&h, 92, &h.header_crc))) {
        g.bs->FreePool(ents); return EFI_DEVICE_ERROR;
    }
    UINT64 last_lba = h.alt_lba ? h.alt_lba : bio->Media->LastBlock;
    UINT64 backup_lba = last_lba - secs;
    GPT_HEADER bh = h;
    bh.my_lba = last_lba;
    bh.alt_lba = 1;
    bh.part_entry_lba = backup_lba;
    bh.header_crc = 0;
    UINT32 bcrc = 0;
    if (EFI_ERROR(g.bs->CalculateCrc32(&bh, 92, &bcrc))) {
        g.bs->FreePool(ents); return EFI_DEVICE_ERROR;
    }
    bh.header_crc = bcrc;

    int ok = setup_disk_write(bio, h.part_entry_lba, secs, ents);
    if (ok) ok = setup_disk_write(bio, h.my_lba, 1, &h);
    if (ok) ok = setup_disk_write(bio, backup_lba, secs, ents);
    if (ok) ok = setup_disk_write(bio, last_lba, 1, &bh);
    g.bs->FreePool(ents);
    if (!ok) return EFI_DEVICE_ERROR;
    if (bio->FlushBlocks) bio->FlushBlocks(bio);
    return EFI_SUCCESS;
}

/* Shrink FAT32 filesystem in place so the last shrink_sectors are freed.
 * Returns 1 ok, 0 not FAT32/unsupported, -1 data lives in the tail, -2 geometry. */
static int setup_shrink_fat32(SETUP_DISK *d, UINT64 part_start, UINT64 shrink_sectors)
{
    EFI_BLOCK_IO_PROTOCOL *bio = d->bio;
    if (!setup_disk_read(bio, part_start, 1, setup_sec)) return -2;
    UINT8 bs[512];
    memcpy(bs, setup_sec, 512);
    if (memcmp(bs + 82, "FAT32", 5) != 0) return 0;
    UINT16 bps = get16(bs + 11);
    UINT8 spc = bs[13];
    UINT16 reserved = get16(bs + 14);
    UINT8 nfats = bs[16];
    UINT32 total = get16(bs + 19);
    if (!total) total = get32(bs + 32);
    UINT32 fatsz = get16(bs + 22);
    if (!fatsz) fatsz = get32(bs + 36);
    if (bps != 512 || !spc || (spc & (spc - 1)) || !reserved || nfats < 1 || nfats > 4 ||
        !total || !fatsz) return 0;
    if (shrink_sectors >= total) return -2;
    UINT64 new_total = total - shrink_sectors;
    UINT64 meta = (UINT64)reserved + (UINT64)nfats * fatsz;
    if (new_total <= meta + 8) return -2;
    UINT64 old_clusters = ((UINT64)total - meta) / spc;
    UINT64 new_clusters = (new_total - meta) / spc;
    if (new_clusters < 65525) return 0;   /* too small to remain FAT32 */
    if (new_clusters >= old_clusters) return -2;

    UINT32 fat_bytes = fatsz * 512;
    UINT8 *fat = NULL;
    if (EFI_ERROR(g.bs->AllocatePool(EfiLoaderData, fat_bytes, (void **)&fat)) || !fat)
        return -2;
    if (!setup_disk_read(bio, part_start + reserved, fatsz, fat)) {
        g.bs->FreePool(fat); return -2;
    }
    UINT32 *fe = (UINT32 *)fat;
    /* clusters are 2..old_clusters+1; new filesystem keeps 2..new_clusters+1 */
    for (UINT64 c = new_clusters + 2; c <= old_clusters + 1; c++) {
        UINT32 v = fe[c] & 0x0FFFFFFFu;
        if (v != 0) {
            g.bs->FreePool(fat);
            return -1;
        }
    }
    g.bs->FreePool(fat);

    if (new_total <= 0xFFFFULL && get16(bs + 19) != 0) {
        put16(bs + 19, (UINT16)new_total);
        put32(bs + 32, 0);
    } else {
        put16(bs + 19, 0);
        put32(bs + 32, (UINT32)new_total);
    }
    if (!setup_disk_write(bio, part_start, 1, bs)) return -2;
    UINT16 backup = get16(bs + 50);
    if (backup > 0 && backup < new_total)
        if (!setup_disk_write(bio, part_start + backup, 1, bs)) return -2;
    if (bio->FlushBlocks) bio->FlushBlocks(bio);
    return 1;
}

static int setup_parse_part_choice(const CHAR16 *s, char disk_letter)
{
    UINTN i = 0;
    while (s[i] == ' ' || s[i] == '\t') i++;
    if (!s[i]) return -1;
    CHAR16 c = s[i];
    if (c >= 'a' && c <= 'z') c = (CHAR16)(c - 'a' + 'A');
    if (c == 'Q') return -1;
    if (c != disk_letter) return -2;
    i++;
    UINTN num = 0;
    int any = 0;
    while (s[i] >= '0' && s[i] <= '9') {
        num = num * 10 + (UINTN)(s[i] - '0');
        any = 1;
        i++;
    }
    if (!any || num == 0) return -2;
    return (int)num;
}

/* No free gap: offer to shrink a FAT32 partition on this disk by enough
 * sectors to make a 1 GiB aligned partition, then create it. */
static EFI_STATUS setup_shrink_and_create(SETUP_DISK *d, char letter, UINT64 need,
                                          UINT64 *out_start, int *out_partno, EFI_GUID *out_guid)
{
    static SETUP_PART parts[SETUP_MAX_PARTS];
    for (int attempt = 0; attempt < 6; attempt++) {
        int np = setup_list_partitions(d, parts, SETUP_MAX_PARTS);
        if (np <= 0) {
            kprintf("No partitions found to shrink.\n");
            return EFI_NOT_FOUND;
        }
        kprintf("No free space for a 1 GB partition on disk %c.\n", letter);
        kprintf("Partitions on disk %c:\n", letter);
        for (int i = 0; i < np; i++) {
            char sz[32];
            setup_fmt_size((parts[i].end - parts[i].start + 1) * d->bio->Media->BlockSize,
                           sz, sizeof sz);
            kprintf("  %c%u  %-28s %-12s", letter, (unsigned)parts[i].entry_no, parts[i].name, sz);
            if (parts[i].fat32 && parts[i].label[0])
                kprintf("  FAT32 \"%s\"", parts[i].label);
            else if (parts[i].fat32) kprintf("  FAT32");
            else kprintf("  %s", parts[i].type_name);
            kprintf("\n");
        }
        kprintf("\n");
        CHAR16 line[PLASMA_MAXPATH];
        char prompt[96];
        plasma_snprintf(prompt, sizeof prompt,
                        "Choose a partition to shrink (e.g. %c1, Q to cancel): ", letter);
        if (shell_read_line(prompt, line, PLASMA_MAXPATH) < 0) return EFI_ABORTED;
        setup_trim16(line);
        int chosen = setup_parse_part_choice(line, letter);
        if (chosen == -1) return EFI_ABORTED;
        if (chosen < 0) {
            kprintf("Invalid partition id. Use %c<number> or Q to cancel.\n", letter);
            continue;
        }
        SETUP_PART *p = NULL;
        for (int i = 0; i < np; i++) if ((int)parts[i].entry_no == chosen) p = &parts[i];
        if (!p) {
            kprintf("No such partition on disk %c (use the ids shown above).\n", letter);
            continue;
        }
        UINT64 count = p->end - p->start + 1;
        if (count <= need + 4096) {
            kprintf("Partition %c%u is too small to shrink by 1 GB.\n", letter, (unsigned)p->entry_no);
            continue;
        }
        /* pick aligned start for the new 1 GiB partition inside the freed tail */
        UINT64 new_start = (p->end - need + 1) / 2048 * 2048;
        if (new_start <= p->start) {
            kprintf("Partition %c%u is too small to shrink by 1 GB.\n", letter, (unsigned)p->entry_no);
            continue;
        }
        UINT64 new_end = new_start - 1;
        UINT64 shrink_sectors = p->end - new_end;
        if (shrink_sectors < need) {
            kprintf("Partition %c%u is too small to shrink by 1 GB.\n", letter, (unsigned)p->entry_no);
            continue;
        }
        char oldsz[32], newsz[32];
        setup_fmt_size(count * d->bio->Media->BlockSize, oldsz, sizeof oldsz);
        setup_fmt_size((count - shrink_sectors) * d->bio->Media->BlockSize, newsz, sizeof newsz);
        kprintf("Shrink %c%u \"%s\" from %s to %s? [y/N]: ",
                letter, (unsigned)p->entry_no, p->name, oldsz, newsz);
        if (!setup_confirm("")) {
            kprintf("Setup cancelled. Nothing changed.\n");
            return EFI_ABORTED;
        }
        int rc = setup_shrink_fat32(d, p->start, shrink_sectors);
        if (rc != 1) {
            if (rc == 0)
                kprintf("cannot shrink %c%u: only FAT32 partitions can be shrunk safely from setup; use Linux/Windows to shrink this filesystem first.\n",
                        letter, (unsigned)p->entry_no);
            else if (rc == -1)
                kprintf("cannot shrink %c%u: filesystem has allocated data in the tail; shrink it from Linux/Windows first.\n",
                        letter, (unsigned)p->entry_no);
            else
                kprintf("cannot shrink %c%u: filesystem geometry does not allow shrinking by 1 GB.\n",
                        letter, (unsigned)p->entry_no);
            continue;
        }
        EFI_STATUS st = setup_gpt_shrink_entry(d, p->entry_no, new_end);
        if (EFI_ERROR(st)) {
            kprintf("error: filesystem shortened but GPT update failed (0x%llx); disk partition table unchanged\n",
                    (UINT64)st);
            return st;
        }
        st = setup_create_gpt_partition(d, need, out_start, out_partno, out_guid);
        if (EFI_ERROR(st)) {
            kprintf("error: partition shrunk but new partition creation failed (0x%llx)\n",
                    (UINT64)st);
            return st;
        }
        {
            char shrunk[32];
            setup_fmt_size(shrink_sectors * d->bio->Media->BlockSize, shrunk, sizeof shrunk);
            kprintf("Shrunk %c%u by %s and created new partition.\n",
                    letter, (unsigned)p->entry_no, shrunk);
        }
        return EFI_SUCCESS;
    }
    kprintf("Too many invalid choices. Setup cancelled.\n");
    return EFI_ABORTED;
}

static int setup_confirm(const char *prompt)
{
    CHAR16 line[PLASMA_MAXPATH];
    if (shell_read_line(prompt, line, PLASMA_MAXPATH) < 0) return 0;
    setup_trim16(line);
    return line[0] == 'y' || line[0] == 'Y';
}

static int setup_parse_choice(const CHAR16 *s, int ndisks)
{
    for (UINTN i = 0; s[i]; i++) {
        if (s[i] == ' ' || s[i] == '\t') continue;
        CHAR16 c = s[i];
        if (c >= 'a' && c <= 'z') c = (CHAR16)(c - 'a' + 'A');
        if (c == 'Q' || c == 0) return -1;
        int idx = (int)(c - 'A');
        if (c >= 'A' && c <= 'Z' && idx < ndisks) return idx;
        return -2;
    }
    return -1;
}

int cmd_setup(UINTN argc, CHAR16 **argv)
{
    (void)argc;
    (void)argv;
    kprintf("\n");
    con_set_color(EFI_LIGHTCYAN, EFI_BLACK);
    kprintf("PlasmaOS setup\n");
    con_reset_color();
    kprintf("Scanning disks...\n");

    int n = setup_scan_disks(SETUP_MAX_DISKS);
    if (n < 0) return cmd_error(EFI_DEVICE_ERROR, U16("disk scan"));
    if (n == 0) {
        kprintf("No writable disks found.\n");
        return 1;
    }

    kprintf("  ID  Hardware                       Total        Used         Free\n");
    for (int i = 0; i < n; i++) {
        SETUP_DISK *d = &setup_disks[i];
        char ts[32], us[32], fs[32];
        setup_fmt_size(d->total, ts, sizeof ts);
        setup_fmt_size(d->used, us, sizeof us);
        setup_fmt_size(d->free_bytes, fs, sizeof fs);
        kprintf("  %c   %-28s %-12s %-12s %-12s", (char)('A' + i), d->model, ts, us, fs);
        if (setup_is_boot_disk(d)) kprintf(" [boot]");
        kprintf("\n");
    }
    kprintf("\n");

    int pick = -2;
    CHAR16 line[PLASMA_MAXPATH];
    for (int tries = 0; tries < 4; tries++) {
        char prompt[64];
        plasma_snprintf(prompt, sizeof prompt, "Choose disk (A-%c, Q to cancel): ",
                        (char)('A' + n - 1));
        if (shell_read_line(prompt, line, PLASMA_MAXPATH) < 0) return 1;
        setup_trim16(line);
        pick = setup_parse_choice(line, n);
        if (pick >= 0) break;
        if (pick == -1) {
            kprintf("Setup cancelled. Nothing changed.\n");
            return 0;
        }
        kprintf("Invalid disk. Enter A-%c or Q to cancel.\n", (char)('A' + n - 1));
        pick = -2;
    }
    if (pick < 0) {
        kprintf("Setup cancelled. Nothing changed.\n");
        return 1;
    }

    SETUP_DISK *d = &setup_disks[pick];
    if (setup_is_boot_disk(d) && !d->is_gpt) {
        kprintf("That is the superfloppy disk this shell is running from; choose another disk.\n");
        return 1;
    }
    if (d->bio->Media->ReadOnly) {
        kprintf("Disk %c is read-only.\n", (char)('A' + pick));
        return 1;
    }
    {
        char total_s[32];
        setup_fmt_size(d->total, total_s, sizeof total_s);
        kprintf("Selected %c: %s (%s total)\n", (char)('A' + pick), d->model, total_s);
    }

    if (!setup_confirm("Create a 1 GB partition for PlasmaOS? [y/N]: ")) {
        kprintf("Setup cancelled. Nothing changed.\n");
        return 0;
    }

    UINT8 *image = NULL;
    UINTN image_size = 0;
    if (!setup_read_self_image(&image, &image_size)) {
        kprintf("error: cannot read EFI/BOOT/BOOTX64.EFI from the boot volume\n");
        return 1;
    }
    kprintf("Found PlasmaOS image: %llu bytes\n", (UINT64)image_size);

    kprintf("Creating 1 GB GPT partition on disk %c...\n", (char)('A' + pick));
    UINT64 start = 0;
    int partno = 0;
    EFI_GUID pguid;
    memset(&pguid, 0, sizeof pguid);
    const UINT64 one_gib_sectors = 2097152ULL;
    EFI_STATUS st = setup_create_gpt_partition(d, one_gib_sectors, &start, &partno, &pguid);
    if (st == EFI_NOT_FOUND) {
        st = setup_shrink_and_create(d, (char)('A' + pick), one_gib_sectors,
                                     &start, &partno, &pguid);
        if (st == EFI_ABORTED) {
            kprintf("Setup cancelled. Nothing changed.\n");
            g.bs->FreePool(image);
            return 0;
        }
    }
    if (EFI_ERROR(st)) {
        kprintf("error: could not create partition (status 0x%llx)\n", (UINT64)st);
        if (st == EFI_UNSUPPORTED)
            kprintf("disk must be GPT or blank/unpartitioned (existing MBR is not touched)\n");
        else if (st == EFI_NOT_FOUND)
            kprintf("not enough free space for a 1 GB partition\n");
        g.bs->FreePool(image);
        return 1;
    }
    kprintf("Partition %d created at LBA %llu (%llu sectors)\n",
            partno, start, one_gib_sectors);

    kprintf("Formatting FAT32 + copying EFI/BOOT/BOOTX64.EFI...\n");
    if (!setup_format_fat32(d->bio, start, image, image_size)) {
        kprintf("error: FAT32 format failed\n");
        g.bs->FreePool(image);
        return 1;
    }
    g.bs->FreePool(image);
    kprintf("Filesystem written.\n");

    kprintf("Adding UEFI boot entry...\n");
    UINT16 bootnum = 0xFFFF;
    st = setup_add_boot_entry(d, start, one_gib_sectors, partno, pguid, &bootnum);
    if (EFI_ERROR(st)) {
        kprintf("error: partition created, but adding boot entry failed (0x%llx)\n", (UINT64)st);
        return 1;
    }
    kprintf("Boot entry Boot%04X added first in BootOrder.\n", (unsigned)bootnum);
    con_set_color(EFI_LIGHTGREEN, EFI_BLACK);
    kprintf("Setup complete! Reboot and select PlasmaOS if needed.\n");
    con_reset_color();
    return 0;
}
